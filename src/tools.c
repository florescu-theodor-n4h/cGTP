/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "tools.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mcp.h"
#include "sandbox.h"

#define MAX_DEFS 128
#define MAX_EXTRA 20
#define MAX_CACHED 64
#define OUTPUT_LIMIT 65536
#define MCP_START_TIMEOUT_MS 120000

#define CODE_SCHEMA \
	"{\"type\":\"object\",\"properties\":{\"code\":{\"type\":\"string\"," \
	"\"description\":\"Complete program, passed on standard input\"}},\"required\":[\"code\"]}"

static const cgtp_tool_def interp_defs[CGTP_INTERP_COUNT] = {
	{ "run_python",
	  "Run a Python program in the user's sandbox. The user must approve each run.", CODE_SCHEMA },
	{ "run_perl",
	  "Run a Perl program in the user's sandbox. The user must approve each run.", CODE_SCHEMA },
	{ "run_shell",
	  "Run a shell script in the user's sandbox. The user must approve each run.", CODE_SCHEMA }
};

struct cgtp_tools {
	cgtp_tool_host host;
	char *launcher[CGTP_INTERP_COUNT];
	int refused[CGTP_INTERP_COUNT];
	int brave;
	char *brave_env; /* "BRAVE_API_KEY=..." or NULL */
	char *npx;
	char *package;
	char *allow;
	int require_sandbox;
	int timeout_ms;
	cgtp_mcp *mcp;
	int mcp_failed;
	/* Lazy start: names split from `allow`, offered before the server runs. */
	int lazy;
	char *names;
	int listed; /* the allow list comes from the configuration */
	cgtp_json *cached;
	cgtp_tool_def known[MAX_CACHED]; /* point into `cached` */
	size_t nknown;
	char *catalog; /* fresh listing for the caller to keep */
	int kept;      /* it was handed out */
	cgtp_notice_fn notice;
	void *notice_data;
	cgtp_tool_def defs[MAX_DEFS];
	/* Hosts added by tool modules, and which host owns each offered tool. */
	const cgtp_tool_host *extra[MAX_EXTRA];
	size_t nextra;
	const cgtp_tool_host *owner[MAX_DEFS];
	size_t ndefs;
};

static char *dup_string(const char *s)
{
	char *d = s ? malloc(strlen(s) + 1) : NULL;

	if (d)
		strcpy(d, s);
	return d;
}

static void say(cgtp_notice_fn notice, void *data, const char *fmt, const char *a, const char *b)
{
	char buf[768];

	if (!notice)
		return;
	snprintf(buf, sizeof buf, fmt, a ? a : "", b ? b : "");
	notice(data, buf);
}

static int interp_of(const char *name)
{
	int i;

	for (i = 0; i < CGTP_INTERP_COUNT; i++) {
		if (strcmp(name, interp_defs[i].name) == 0)
			return i;
	}
	return -1;
}

static void start_mcp(cgtp_tools *t, cgtp_cancel_fn cancelled, void *cancel_data,
                      cgtp_notice_fn notice, void *notice_data)
{
	static const char *const keep[] = {
		"PATH", "HOME", "LANG", "LC_ALL", "TMPDIR", "HTTP_PROXY", "HTTPS_PROXY", "NO_PROXY",
		"http_proxy", "https_proxy", "no_proxy", "NODE_EXTRA_CA_CERTS", NULL
	};
	const char *argv[6];
	const char *set[2];
	cgtp_mcp_options o = { { 0 }, NULL, 0, 0, 0 };
	char reason[256];
	cgtp_err err;

	if (t->mcp && cgtp_mcp_dead(t->mcp)) {
		cgtp_mcp_free(t->mcp);
		t->mcp = NULL;
	}
	if (!t->brave || t->mcp || t->mcp_failed)
		return;
	if (!t->brave_env) {
		say(notice, notice_data, "Brave search is off: set BRAVE_API_KEY%s%s", NULL, NULL);
		t->mcp_failed = 1;
		return;
	}
	argv[0] = t->npx;
	argv[1] = "-y";
	argv[2] = t->package;
	argv[3] = "--transport";
	argv[4] = "stdio";
	argv[5] = NULL;
	set[0] = t->brave_env;
	set[1] = NULL;
	o.spawn.argv = argv;
	o.spawn.search_path = strchr(t->npx, '/') == NULL;
	o.spawn.env_keep = keep;
	o.spawn.env_set = set;
	o.allow = t->allow;
	o.start_timeout_ms = MCP_START_TIMEOUT_MS;
	o.call_timeout_ms = t->timeout_ms;
	o.require_isolation = t->require_sandbox;
	say(notice, notice_data, "Starting the Brave search server...%s%s", NULL, NULL);
	err = cgtp_mcp_start(&o, cancelled, cancel_data, &t->mcp, reason, sizeof reason);
	if (err != CGTP_OK && err != CGTP_ERR_CANCELLED) {
		say(notice, notice_data, "Brave search is unavailable: %s%s", reason, NULL);
		t->mcp_failed = 1;
	}
}

static int offered(const cgtp_tools *t, size_t n, const char *name)
{
	size_t i;

	for (i = 0; i < n; i++) {
		if (strcmp(t->defs[i].name, name) == 0)
			return 1;
	}
	return 0;
}

/* Owner of a tool offered by the last prepare(), NULL for built-in ones. */
static const cgtp_tool_host *owner_of(const cgtp_tools *t, const char *name)
{
	size_t i;

	for (i = 0; i < t->ndefs; i++) {
		if (strcmp(t->defs[i].name, name) == 0)
			return t->owner[i];
	}
	return NULL;
}

/* Takes over a catalog of an earlier run; a damaged one is ignored. */
static void load_catalog(cgtp_tools *t, const char *text)
{
	size_t i;

	if (!text || cgtp_json_parse(text, strlen(text), &t->cached) != CGTP_OK)
		return;
	for (i = 0; i < cgtp_json_size(t->cached) && t->nknown < MAX_CACHED; i++) {
		const cgtp_json *item = cgtp_json_at(t->cached, i);
		cgtp_tool_def *d = &t->known[t->nknown];

		d->name = cgtp_json_string(cgtp_json_get(item, "name"), NULL);
		d->description = cgtp_json_string(cgtp_json_get(item, "description"), NULL);
		d->schema_json = cgtp_json_string(cgtp_json_get(item, "schema"), NULL);
		if (d->name && d->description && d->schema_json && interp_of(d->name) < 0 &&
		    cgtp_mcp_allowed(t->allow, d->name))
			t->nknown++;
	}
}

static cgtp_err catalog_field(cgtp_buf *b, const char *prefix, const char *value)
{
	cgtp_err err = cgtp_buf_append_str(b, prefix);

	return err == CGTP_OK ? cgtp_json_write_string(b, value, strlen(value)) : err;
}

static void save_catalog(cgtp_tools *t, const cgtp_tool_def *defs, size_t n)
{
	cgtp_buf b;
	size_t i;
	cgtp_err err;

	if (!n)
		return;
	cgtp_buf_init(&b);
	err = cgtp_buf_append_str(&b, "[");
	for (i = 0; err == CGTP_OK && i < n; i++) {
		err = catalog_field(&b, i ? ",{\"name\":" : "{\"name\":", defs[i].name);
		if (err == CGTP_OK)
			err = catalog_field(&b, ",\"description\":", defs[i].description);
		if (err == CGTP_OK)
			err = catalog_field(&b, ",\"schema\":", defs[i].schema_json);
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(&b, "}");
	}
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(&b, "]");
	if (err == CGTP_OK) {
		free(t->catalog);
		t->catalog = cgtp_buf_steal(&b, NULL);
	}
	cgtp_buf_free(&b);
}

void cgtp_tools_set_catalog(cgtp_tools *t, const char *catalog)
{
	if (t && t->lazy && !t->cached)
		load_catalog(t, catalog);
}

char *cgtp_tools_take_catalog(cgtp_tools *t)
{
	const cgtp_tool_def *remote;
	char *catalog;
	size_t n = 0;

	if (!t || !t->mcp || t->kept)
		return NULL;
	remote = cgtp_mcp_tools(t->mcp, &n);
	save_catalog(t, remote, n);
	catalog = t->catalog;
	t->catalog = NULL;
	t->kept = catalog != NULL;
	return catalog;
}

static size_t offer_stubs(cgtp_tools *t, size_t n)
{
	char *p = t->names;
	const char *end;

	if (!p)
		return n;
	end = p + strlen(t->allow);
	while (p < end && n < MAX_DEFS) {
		if (*p && interp_of(p) < 0) {
			t->defs[n].name = p;
			t->defs[n].description = "Brave Search tool; the search server starts on first "
			                         "use. Pass the search words as query.";
			t->defs[n++].schema_json =
				"{\"type\":\"object\",\"properties\":{\"query\":{\"type\":\"string\"}},"
				"\"required\":[\"query\"]}";
		}
		p += strlen(p) + 1;
	}
	return n;
}

static const cgtp_tool_def *prepare(void *self, cgtp_cancel_fn cancelled, void *cancel_data,
                                    cgtp_notice_fn notice, void *notice_data, size_t *count)
{
	cgtp_tools *t = self;
	const cgtp_tool_def *remote;
	size_t nremote = 0;
	size_t n = 0;
	size_t i;

	for (i = 0; i < CGTP_INTERP_COUNT; i++) {
		char resolved[CGTP_SANDBOX_PATH_MAX];
		char reason[512];
		cgtp_err err;

		if (!t->launcher[i] || t->refused[i])
			continue;
		err = cgtp_sandbox_verify(t->launcher[i], (cgtp_interp)i, cancelled, cancel_data, resolved,
		                          sizeof resolved, reason, sizeof reason);
		if (err == CGTP_OK) {
			t->defs[n++] = interp_defs[i];
		} else if (err != CGTP_ERR_CANCELLED) {
			say(notice, notice_data, "%s disabled: %s", interp_defs[i].name, reason);
			t->refused[i] = 1;
		}
	}
	t->notice = notice;
	t->notice_data = notice_data;
	if (t->lazy && t->brave && t->brave_env && !t->mcp_failed && (!t->mcp || cgtp_mcp_dead(t->mcp)) &&
	    (t->nknown || t->listed)) {
		for (i = 0; i < t->nknown && n < MAX_DEFS; i++)
			t->defs[n++] = t->known[i];
		if (!t->nknown)
			n = offer_stubs(t, n);
	} else {
		start_mcp(t, cancelled, cancel_data, notice, notice_data);
		remote = cgtp_mcp_tools(t->mcp, &nremote);
		for (i = 0; i < nremote && n < MAX_DEFS; i++) {
			/* A server must not impersonate the sandboxed interpreters. */
			if (interp_of(remote[i].name) < 0)
				t->defs[n++] = remote[i];
		}
	}
	for (i = 0; i < n; i++)
		t->owner[i] = NULL;
	for (i = 0; i < t->nextra; i++) {
		const cgtp_tool_host *h = t->extra[i];
		size_t got = 0;
		const cgtp_tool_def *defs = h->prepare(h->self, cancelled, cancel_data, notice,
		                                       notice_data, &got);
		size_t k;

		for (k = 0; defs && k < got && n < MAX_DEFS; k++) {
			/* First come keeps the name; nothing may shadow a built-in tool. */
			if (interp_of(defs[k].name) >= 0 || offered(t, n, defs[k].name)) {
				say(notice, notice_data, "Tool %s ignored: the name is taken%s", defs[k].name,
				    NULL);
				continue;
			}
			t->defs[n] = defs[k];
			t->owner[n++] = h;
		}
	}
	t->ndefs = n;
	*count = n;
	return t->defs;
}

static cgtp_err program_of(const char *input_json, cgtp_json **root, const char **code, size_t *len)
{
	cgtp_err err = cgtp_json_parse(input_json, strlen(input_json), root);

	if (err != CGTP_OK)
		return err;
	*code = cgtp_json_string(cgtp_json_get(*root, "code"), len);
	if (!*code || *len == 0 || strlen(*code) != *len) {
		cgtp_json_free(*root);
		*root = NULL;
		return CGTP_ERR_PARSE;
	}
	return CGTP_OK;
}

static cgtp_err preview(void *self, const char *name, const char *input_json, char **text)
{
	cgtp_tools *t = self;
	int interp = interp_of(name);
	cgtp_json *root = NULL;
	const char *code = NULL;
	size_t len = 0;
	size_t size;
	cgtp_err err;

	*text = NULL;
	if (owner_of(t, name))
		return owner_of(t, name)->preview(owner_of(t, name)->self, name, input_json, text);
	if (interp < 0 || !t->launcher[interp] || t->refused[interp])
		return CGTP_OK;
	err = program_of(input_json, &root, &code, &len);
	if (err != CGTP_OK)
		return err;
	size = len + strlen(t->launcher[interp]) + 32;
	*text = malloc(size);
	if (*text)
		snprintf(*text, size, "Launcher: %s\n\n%s", t->launcher[interp], code);
	cgtp_json_free(root);
	return *text ? CGTP_OK : CGTP_ERR_NOMEM;
}

static cgtp_err run_interp(cgtp_tools *t, int interp, const char *input_json, cgtp_cancel_fn cancelled,
                           void *cancel_data, cgtp_buf *out, int *is_error)
{
	static const char *const keep[] = { "PATH", "HOME", "LANG", "LC_ALL", "TMPDIR", NULL };
	char resolved[CGTP_SANDBOX_PATH_MAX];
	char reason[512];
	char tail[96];
	const char *argv[2];
	cgtp_spawn_options o = { 0 };
	cgtp_run_result res;
	cgtp_json *root = NULL;
	const char *code = NULL;
	size_t len = 0;
	cgtp_err err;

	err = program_of(input_json, &root, &code, &len);
	if (err != CGTP_OK)
		return err;
	/* The sandbox may have changed since the tool was offered. */
	err = cgtp_sandbox_verify(t->launcher[interp], (cgtp_interp)interp, cancelled, cancel_data,
	                          resolved, sizeof resolved, reason, sizeof reason);
	if (err == CGTP_OK) {
		argv[0] = resolved;
		argv[1] = NULL;
		o.argv = argv;
		o.env_keep = keep;
		o.merge_stderr = 1;
		o.require_isolation = 1;
		err = cgtp_proc_run(&o, code, len, out, OUTPUT_LIMIT, t->timeout_ms, cancelled,
		                    cancel_data, &res);
	} else if (err != CGTP_ERR_CANCELLED) {
		*is_error = 1;
		err = cgtp_buf_append_str(out, "Refused: ");
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(out, reason);
		cgtp_json_free(root);
		return err;
	}
	cgtp_json_free(root);
	if (err != CGTP_OK)
		return err;
	*is_error = res.exit_status != 0 || res.timed_out || res.unisolated;
	if (res.unisolated)
		return cgtp_buf_append_str(out, "Killed: the program was not isolated");
	snprintf(tail, sizeof tail, "\n[exit status %d%s%s]", res.exit_status,
	         res.timed_out ? ", timed out" : "", res.truncated ? ", output truncated" : "");
	return cgtp_buf_append_str(out, tail);
}

static cgtp_err call(void *self, const char *name, const char *input_json, cgtp_cancel_fn cancelled,
                     void *cancel_data, cgtp_buf *out, int *is_error)
{
	cgtp_tools *t = self;
	int interp = interp_of(name);
	cgtp_err err;

	*is_error = 0;
	if (owner_of(t, name))
		return owner_of(t, name)->call(owner_of(t, name)->self, name, input_json, cancelled,
		                               cancel_data, out, is_error);
	if (interp >= 0 && t->launcher[interp] && !t->refused[interp])
		return run_interp(t, interp, input_json, cancelled, cancel_data, out, is_error);
	if (interp < 0 && t->lazy && t->brave && cgtp_mcp_allowed(t->allow, name))
		start_mcp(t, cancelled, cancel_data, t->notice, t->notice_data);
	if (interp < 0 && t->mcp && cgtp_mcp_allowed(t->allow, name)) {
		err = cgtp_mcp_call(t->mcp, name, input_json, cancelled, cancel_data, out, is_error);
		if (err != CGTP_ERR_NOT_FOUND)
			return err;
	}
	*is_error = 1;
	return cgtp_buf_append_str(out, "Refused: this tool is not available");
}

cgtp_err cgtp_tools_new(const cgtp_tools_options *cfg, cgtp_tools **out)
{
	const char *launchers[CGTP_INTERP_COUNT];
	cgtp_tools *t;
	int enabled;
	int failed = 0;
	int i;

	if (!cfg || !out)
		return CGTP_ERR_INVALID;
	*out = NULL;
	launchers[CGTP_INTERP_PYTHON] = cfg->interp_python;
	launchers[CGTP_INTERP_PERL] = cfg->interp_perl;
	launchers[CGTP_INTERP_SHELL] = cfg->shell;
	enabled = cfg->mcp_brave || cfg->keep_empty;
	for (i = 0; i < CGTP_INTERP_COUNT; i++)
		enabled |= launchers[i] && *launchers[i];
	if (!enabled)
		return CGTP_OK;

	t = calloc(1, sizeof *t);
	if (!t)
		return CGTP_ERR_NOMEM;
	for (i = 0; i < CGTP_INTERP_COUNT; i++) {
		if (launchers[i] && *launchers[i]) {
			t->launcher[i] = dup_string(launchers[i]);
			failed |= !t->launcher[i];
		}
	}
	t->brave = cfg->mcp_brave;
	t->require_sandbox = cfg->mcp_require_sandbox;
	t->timeout_ms = (cfg->timeout_seconds > 0 ? cfg->timeout_seconds : 60) * 1000;
	t->npx = dup_string(cfg->npx_path ? cfg->npx_path : "npx");
	t->package = dup_string(cfg->brave_package ? cfg->brave_package : CGTP_DEFAULT_BRAVE_PACKAGE);
	t->allow = dup_string(cfg->brave_tools ? cfg->brave_tools : CGTP_DEFAULT_BRAVE_TOOLS);
	if (cfg->brave_api_key && *cfg->brave_api_key) {
		size_t size = strlen(cfg->brave_api_key) + 16;

		t->brave_env = malloc(size);
		if (t->brave_env)
			snprintf(t->brave_env, size, "BRAVE_API_KEY=%s", cfg->brave_api_key);
		failed |= !t->brave_env;
	}
	t->lazy = cfg->lazy_mcp;
	t->listed = cfg->brave_tools != NULL;
	if (t->lazy && t->allow) {
		t->names = dup_string(t->allow);
		if (t->names) {
			char *p;

			for (p = t->names; *p; p++) {
				if (*p == ',' || *p == ' ')
					*p = '\0';
			}
		}
		failed |= !t->names;
	}
	if (failed || !t->npx || !t->package || !t->allow) {
		cgtp_tools_free(t);
		return CGTP_ERR_NOMEM;
	}
	t->host.self = t;
	t->host.prepare = prepare;
	t->host.preview = preview;
	t->host.call = call;
	*out = t;
	return CGTP_OK;
}

void cgtp_tools_free(cgtp_tools *t)
{
	int i;

	if (!t)
		return;
	cgtp_mcp_free(t->mcp);
	for (i = 0; i < CGTP_INTERP_COUNT; i++)
		free(t->launcher[i]);
	if (t->brave_env) {
		memset(t->brave_env, 0, strlen(t->brave_env));
		free(t->brave_env);
	}
	free(t->npx);
	free(t->package);
	free(t->allow);
	free(t->names);
	cgtp_json_free(t->cached);
	free(t->catalog);
	free(t);
}

const cgtp_tool_host *cgtp_tools_host(cgtp_tools *t)
{
	return t ? &t->host : NULL;
}

cgtp_err cgtp_tools_add_host(cgtp_tools *t, const cgtp_tool_host *host)
{
	if (!t || !host || !host->prepare || !host->preview || !host->call)
		return CGTP_ERR_INVALID;
	if (t->nextra >= MAX_EXTRA)
		return CGTP_ERR_BUSY;
	t->extra[t->nextra++] = host;
	return CGTP_OK;
}
