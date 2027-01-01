/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "config.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *dup_range(const char *s, size_t n)
{
	char *d = malloc(n + 1);

	if (d) {
		memcpy(d, s, n);
		d[n] = '\0';
	}
	return d;
}

static cgtp_err set_string(char **field, const char *s, size_t n)
{
	char *copy = dup_range(s, n);

	if (!copy)
		return CGTP_ERR_NOMEM;
	free(*field);
	*field = copy;
	return CGTP_OK;
}

static void fail(char *errbuf, size_t cap, const char *fmt, const char *a, int line)
{
	if (!errbuf || cap == 0)
		return;
	if (line > 0)
		snprintf(errbuf, cap, "line %d: ", line);
	else
		errbuf[0] = '\0';
	{
		size_t used = strlen(errbuf);

		snprintf(errbuf + used, cap - used, fmt, a ? a : "");
	}
}

cgtp_err cgtp_config_defaults(cgtp_config *cfg)
{
	memset(cfg, 0, sizeof *cfg);
	cfg->max_tokens = CGTP_DEFAULT_MAX_TOKENS;
	cfg->streaming = 1;
	cfg->sidebar = 0;
	cfg->tool_timeout = CGTP_DEFAULT_TOOL_TIMEOUT;
	cfg->session_tools = 1;
	cfg->allow_subtasks = 1;
	cfg->mcp_lazy = 1;
	cfg->mouse = 1;
	cfg->web_port = 8737;
	if (set_string(&cfg->provider, "anthropic", 9) != CGTP_OK ||
	    set_string(&cfg->model, CGTP_DEFAULT_MODEL, strlen(CGTP_DEFAULT_MODEL)) != CGTP_OK ||
	    set_string(&cfg->theme, "dark", 4) != CGTP_OK ||
	    set_string(&cfg->clipboard, "auto", 4) != CGTP_OK ||
	    set_string(&cfg->frontend, "tui", 3) != CGTP_OK ||
	    set_string(&cfg->language, "auto", 4) != CGTP_OK) {
		cgtp_config_free(cfg);
		return CGTP_ERR_NOMEM;
	}
	return CGTP_OK;
}

void cgtp_config_free(cgtp_config *cfg)
{
	if (cfg->api_key) {
		memset(cfg->api_key, 0, strlen(cfg->api_key));
		free(cfg->api_key);
	}
	free(cfg->provider);
	free(cfg->model);
	free(cfg->theme);
	free(cfg->base_url);
	free(cfg->system_prompt);
	free(cfg->database);
	if (cfg->brave_api_key) {
		memset(cfg->brave_api_key, 0, strlen(cfg->brave_api_key));
		free(cfg->brave_api_key);
	}
	free(cfg->clipboard);
	free(cfg->selection);
	free(cfg->frontend);
	free(cfg->language);
	free(cfg->npx_path);
	free(cfg->mcp_brave_package);
	free(cfg->mcp_brave_tools);
	free(cfg->tool_interp_python);
	free(cfg->tool_interp_perl);
	free(cfg->tool_shell);
	free(cfg->tool_modules);
	{
		size_t i;

		for (i = 0; i < cfg->extra_count; i++) {
			free(cfg->extra_keys[i]);
			free(cfg->extra_values[i]);
		}
	}
	free(cfg->extra_keys);
	free(cfg->extra_values);
	memset(cfg, 0, sizeof *cfg);
}

static int parse_bool(const char *v, size_t n, int *out)
{
	static const char *const yes[] = { "true", "yes", "on", "1" };
	static const char *const no[] = { "false", "no", "off", "0" };
	size_t i;

	for (i = 0; i < 4; i++) {
		if (strlen(yes[i]) == n && strncmp(v, yes[i], n) == 0) {
			*out = 1;
			return 0;
		}
		if (strlen(no[i]) == n && strncmp(v, no[i], n) == 0) {
			*out = 0;
			return 0;
		}
	}
	return -1;
}

static int parse_tokens(const char *v, size_t n, int *out)
{
	char tmp[16];
	char *end;
	long value;

	if (n == 0 || n >= sizeof tmp)
		return -1;
	memcpy(tmp, v, n);
	tmp[n] = '\0';
	errno = 0;
	value = strtol(tmp, &end, 10);
	if (errno != 0 || *end != '\0' || value < 1 || value > CGTP_MAX_TOKENS_LIMIT)
		return -1;
	*out = (int)value;
	return 0;
}

static int valid_name(const char *v, size_t n)
{
	size_t i;

	if (n == 0 || n > 32)
		return 0;
	for (i = 0; i < n; i++) {
		if (!isalnum((unsigned char)v[i]) && v[i] != '_')
			return 0;
	}
	return 1;
}

static int is_word(const char *v, size_t n, const char *word)
{
	return strlen(word) == n && strncmp(v, word, n) == 0;
}

static cgtp_err apply_tool_key(cgtp_config *cfg, const char *key, size_t klen, const char *val,
                               size_t vlen, int line, char *errbuf, size_t errcap)
{
	char **field = NULL;
	int absolute = 0;
	int n;
	int b;

	if (is_word(key, klen, "clipboard")) {
		if (!is_word(val, vlen, "auto") && !is_word(val, vlen, "osc52") &&
		    !is_word(val, vlen, "xterm") && !is_word(val, vlen, "wayland") &&
		    !is_word(val, vlen, "x11")) {
			fail(errbuf, errcap, "clipboard must be auto, osc52, xterm, wayland or x11", NULL, line);
			return CGTP_ERR_PARSE;
		}
		return set_string(&cfg->clipboard, val, vlen);
	}
	if (is_word(key, klen, "selection")) {
		if (!is_word(val, vlen, "primary") && !is_word(val, vlen, "clipboard") &&
		    !is_word(val, vlen, "both")) {
			fail(errbuf, errcap, "selection must be primary, clipboard or both", NULL, line);
			return CGTP_ERR_PARSE;
		}
		return set_string(&cfg->selection, val, vlen);
	}
	if (is_word(key, klen, "language")) {
		size_t i;

		for (i = 0; i < vlen; i++) {
			if (!((val[i] >= 'a' && val[i] <= 'z') || (val[i] >= 'A' && val[i] <= 'Z')))
				break;
		}
		if (vlen == 0 || vlen > 10 || i != vlen) {
			fail(errbuf, errcap, "language must be auto, en or a catalog name like ro", NULL, line);
			return CGTP_ERR_PARSE;
		}
		return set_string(&cfg->language, val, vlen);
	}
	if (is_word(key, klen, "frontend")) {
		if (!is_word(val, vlen, "tui") && !is_word(val, vlen, "x11") &&
		    !is_word(val, vlen, "web")) {
			fail(errbuf, errcap, "frontend must be tui, x11 or web", NULL, line);
			return CGTP_ERR_PARSE;
		}
		return set_string(&cfg->frontend, val, vlen);
	}
	if (is_word(key, klen, "mcp_brave") || is_word(key, klen, "mcp_require_sandbox") ||
	    is_word(key, klen, "session_tools")) {
		if (parse_bool(val, vlen, &b) != 0) {
			fail(errbuf, errcap, "expected true or false", NULL, line);
			return CGTP_ERR_PARSE;
		}
		if (is_word(key, klen, "mcp_brave"))
			cfg->mcp_brave = b;
		else if (is_word(key, klen, "session_tools"))
			cfg->session_tools = b;
		else
			cfg->mcp_require_sandbox = b;
		return CGTP_OK;
	}
	if (is_word(key, klen, "thinking_budget")) {
		if (!(vlen == 1 && val[0] == '0') && (parse_tokens(val, vlen, &n) != 0 || n < 1024)) {
			fail(errbuf, errcap, "thinking_budget must be 0 or 1024..200000 (and below max_tokens)",
			     NULL, line);
			return CGTP_ERR_PARSE;
		}
		cfg->thinking_budget = vlen == 1 && val[0] == '0' ? 0 : n;
		return CGTP_OK;
	}
	if (is_word(key, klen, "mcp_lazy") || is_word(key, klen, "mouse") ||
	    is_word(key, klen, "enterprise")) {
		if (parse_bool(val, vlen, &b) != 0) {
			fail(errbuf, errcap, "expected true or false", NULL, line);
			return CGTP_ERR_PARSE;
		}
		if (is_word(key, klen, "mouse"))
			cfg->mouse = b;
		else if (is_word(key, klen, "enterprise"))
			cfg->enterprise = b;
		else
			cfg->mcp_lazy = b;
		return CGTP_OK;
	}
	if (is_word(key, klen, "web_port")) {
		if (parse_tokens(val, vlen, &n) != 0 || n < 1024 || n > 65535) {
			fail(errbuf, errcap, "web_port must be between 1024 and 65535", NULL, line);
			return CGTP_ERR_PARSE;
		}
		cfg->web_port = n;
		return CGTP_OK;
	}
	if (is_word(key, klen, "tool_timeout")) {
		if (parse_tokens(val, vlen, &n) != 0 || n > 3600) {
			fail(errbuf, errcap, "tool_timeout must be between 1 and 3600 seconds", NULL, line);
			return CGTP_ERR_PARSE;
		}
		cfg->tool_timeout = n;
		return CGTP_OK;
	}
	if (is_word(key, klen, "brave_api_key")) {
		field = &cfg->brave_api_key;
	} else if (is_word(key, klen, "npx_path")) {
		field = &cfg->npx_path;
	} else if (is_word(key, klen, "mcp_brave_package")) {
		if (vlen > 0 && val[0] == '-') {
			fail(errbuf, errcap, "mcp_brave_package must be a package name", NULL, line);
			return CGTP_ERR_PARSE;
		}
		field = &cfg->mcp_brave_package;
	} else if (is_word(key, klen, "mcp_brave_tools")) {
		field = &cfg->mcp_brave_tools;
	} else if (is_word(key, klen, "tool_interp_python")) {
		field = &cfg->tool_interp_python;
		absolute = 1;
	} else if (is_word(key, klen, "tool_interp_perl")) {
		field = &cfg->tool_interp_perl;
		absolute = 1;
	} else if (is_word(key, klen, "tool_shell")) {
		field = &cfg->tool_shell;
		absolute = 1;
	} else if (is_word(key, klen, "tool_modules")) {
		field = &cfg->tool_modules;
	} else {
		return CGTP_ERR_NOT_FOUND;
	}
	if (absolute && vlen > 0 && val[0] != '/') {
		fail(errbuf, errcap, "sandboxed launchers need an absolute path", NULL, line);
		return CGTP_ERR_PARSE;
	}
	return set_string(field, val, vlen);
}

/*
 * "<module>.<key>" settings belong to tool modules; they are kept verbatim
 * (a later line replaces an earlier one) and checked by the module itself.
 */
static cgtp_err apply_module_key(cgtp_config *cfg, const char *key, size_t klen, const char *val,
                                 size_t vlen, int line, char *errbuf, size_t errcap)
{
	const char *dot = memchr(key, '.', klen);
	char **keys;
	char **values;
	char *k;
	char *v;
	size_t i;

	if (!dot)
		return CGTP_ERR_NOT_FOUND;
	if (!valid_name(key, (size_t)(dot - key)) || dot + 1 == key + klen) {
		fail(errbuf, errcap, "invalid module setting name", NULL, line);
		return CGTP_ERR_PARSE;
	}
	v = dup_range(val, vlen);
	if (!v)
		return CGTP_ERR_NOMEM;
	for (i = 0; i < cfg->extra_count; i++) {
		if (strlen(cfg->extra_keys[i]) == klen && strncmp(cfg->extra_keys[i], key, klen) == 0) {
			free(cfg->extra_values[i]);
			cfg->extra_values[i] = v;
			return CGTP_OK;
		}
	}
	k = dup_range(key, klen);
	keys = realloc(cfg->extra_keys, (cfg->extra_count + 1) * sizeof *keys);
	if (keys)
		cfg->extra_keys = keys;
	values = realloc(cfg->extra_values, (cfg->extra_count + 1) * sizeof *values);
	if (values)
		cfg->extra_values = values;
	if (!k || !keys || !values) {
		free(k);
		free(v);
		return CGTP_ERR_NOMEM;
	}
	cfg->extra_keys[cfg->extra_count] = k;
	cfg->extra_values[cfg->extra_count] = v;
	cfg->extra_count++;
	return CGTP_OK;
}

/* policy.<key> settings; everything else with a dot belongs to a module. */
static cgtp_err apply_policy_key(cgtp_config *cfg, const char *key, size_t klen, const char *val,
                                 size_t vlen, int line, char *errbuf, size_t errcap)
{
	int b;

	if (klen < 7 || strncmp(key, "policy.", 7) != 0)
		return CGTP_ERR_NOT_FOUND;
	key += 7;
	klen -= 7;
	if (is_word(key, klen, "mode")) {
		if (!is_word(val, vlen, "normal") && !is_word(val, vlen, "restricted")) {
			fail(errbuf, errcap, "policy.mode must be normal or restricted", NULL, line);
			return CGTP_ERR_PARSE;
		}
		cfg->policy_restricted = is_word(val, vlen, "restricted");
		return CGTP_OK;
	}
	if (is_word(key, klen, "age_rating")) {
		if (is_word(val, vlen, "none"))
			cfg->policy_age = 0;
		else if (is_word(val, vlen, "all"))
			cfg->policy_age = 1;
		else if (is_word(val, vlen, "13") || is_word(val, vlen, "16") || is_word(val, vlen, "18"))
			cfg->policy_age = (val[0] - '0') * 10 + (val[1] - '0');
		else {
			fail(errbuf, errcap, "policy.age_rating must be none, all, 13, 16 or 18", NULL, line);
			return CGTP_ERR_PARSE;
		}
		return CGTP_OK;
	}
	if (is_word(key, klen, "lock_model") || is_word(key, klen, "lock_thinking")) {
		if (parse_bool(val, vlen, &b) != 0) {
			fail(errbuf, errcap, "expected true or false", NULL, line);
			return CGTP_ERR_PARSE;
		}
		if (is_word(key, klen, "lock_model"))
			cfg->policy_lock_model = b;
		else
			cfg->policy_lock_thinking = b;
		return CGTP_OK;
	}
	fail(errbuf, errcap, "unknown policy setting", NULL, line);
	return CGTP_ERR_PARSE;
}

static cgtp_err apply_key(cgtp_config *cfg, const char *key, size_t klen, const char *val, size_t vlen,
                          int line, char *errbuf, size_t errcap)
{
	int b;
	int n;

#define IS(name) (klen == strlen(name) && strncmp(key, name, klen) == 0)
	if (IS("provider")) {
		if (!valid_name(val, vlen)) {
			fail(errbuf, errcap, "invalid provider name", NULL, line);
			return CGTP_ERR_PARSE;
		}
		return set_string(&cfg->provider, val, vlen);
	}
	if (IS("model")) {
		if (vlen == 0) {
			fail(errbuf, errcap, "model must not be empty", NULL, line);
			return CGTP_ERR_PARSE;
		}
		return set_string(&cfg->model, val, vlen);
	}
	if (IS("max_tokens")) {
		if (parse_tokens(val, vlen, &n) != 0) {
			fail(errbuf, errcap, "max_tokens must be an integer between 1 and 200000", NULL, line);
			return CGTP_ERR_PARSE;
		}
		cfg->max_tokens = n;
		return CGTP_OK;
	}
	if (IS("theme")) {
		if (!((vlen == 4 && strncmp(val, "dark", 4) == 0) || (vlen == 5 && strncmp(val, "light", 5) == 0))) {
			fail(errbuf, errcap, "theme must be 'dark' or 'light'", NULL, line);
			return CGTP_ERR_PARSE;
		}
		return set_string(&cfg->theme, val, vlen);
	}
	if (IS("streaming") || IS("sidebar")) {
		if (parse_bool(val, vlen, &b) != 0) {
			fail(errbuf, errcap, "expected true or false", NULL, line);
			return CGTP_ERR_PARSE;
		}
		if (IS("streaming"))
			cfg->streaming = b;
		else
			cfg->sidebar = b;
		return CGTP_OK;
	}
	if (IS("api_key"))
		return set_string(&cfg->api_key, val, vlen);
	if (IS("base_url"))
		return set_string(&cfg->base_url, val, vlen);
	if (IS("system_prompt"))
		return set_string(&cfg->system_prompt, val, vlen);
	if (IS("database"))
		return set_string(&cfg->database, val, vlen);
#undef IS

	{
		cgtp_err err = apply_tool_key(cfg, key, klen, val, vlen, line, errbuf, errcap);

		if (err == CGTP_ERR_NOT_FOUND)
			err = apply_policy_key(cfg, key, klen, val, vlen, line, errbuf, errcap);
		if (err == CGTP_ERR_NOT_FOUND)
			err = apply_module_key(cfg, key, klen, val, vlen, line, errbuf, errcap);
		if (err != CGTP_ERR_NOT_FOUND)
			return err;
	}

	{
		char name[64];

		snprintf(name, sizeof name, "%.*s", (int)(klen < 40 ? klen : 40), key);
		fail(errbuf, errcap, "unknown setting '%s'", name, line);
	}
	return CGTP_ERR_PARSE;
}

/* Expands \n, \t, \\ and \" inside a quoted value. */
static char *unescape(const char *s, size_t n, size_t *out_len)
{
	char *out = malloc(n + 1);
	size_t o = 0;
	size_t i;

	if (!out)
		return NULL;
	for (i = 0; i < n; i++) {
		if (s[i] == '\\' && i + 1 < n) {
			i++;
			out[o++] = s[i] == 'n' ? '\n' : s[i] == 't' ? '\t' : s[i];
		} else {
			out[o++] = s[i];
		}
	}
	out[o] = '\0';
	*out_len = o;
	return out;
}

cgtp_err cgtp_config_parse(cgtp_config *cfg, const char *text, size_t len, char *errbuf, size_t errcap)
{
	size_t pos = 0;
	int line_no = 0;

	if (errbuf && errcap)
		errbuf[0] = '\0';
	while (pos < len) {
		size_t end = pos;
		const char *line;
		size_t n;
		const char *eq;
		const char *key;
		size_t klen;
		const char *val;
		size_t vlen;
		cgtp_err err;

		while (end < len && text[end] != '\n')
			end++;
		line = text + pos;
		n = end - pos;
		pos = end + 1;
		line_no++;

		while (n > 0 && isspace((unsigned char)*line)) {
			line++;
			n--;
		}
		while (n > 0 && isspace((unsigned char)line[n - 1]))
			n--;
		if (n == 0 || line[0] == '#' || line[0] == ';' || line[0] == '[')
			continue;
		eq = memchr(line, '=', n);
		if (!eq) {
			fail(errbuf, errcap, "expected key=value", NULL, line_no);
			return CGTP_ERR_PARSE;
		}
		key = line;
		klen = (size_t)(eq - line);
		while (klen > 0 && isspace((unsigned char)key[klen - 1]))
			klen--;
		val = eq + 1;
		vlen = n - (size_t)(val - line);
		while (vlen > 0 && isspace((unsigned char)*val)) {
			val++;
			vlen--;
		}
		if (klen == 0) {
			fail(errbuf, errcap, "missing setting name", NULL, line_no);
			return CGTP_ERR_PARSE;
		}
		if (vlen >= 2 && val[0] == '"' && val[vlen - 1] == '"') {
			size_t ulen;
			char *plain = unescape(val + 1, vlen - 2, &ulen);

			if (!plain)
				return CGTP_ERR_NOMEM;
			err = apply_key(cfg, key, klen, plain, ulen, line_no, errbuf, errcap);
			free(plain);
		} else {
			err = apply_key(cfg, key, klen, val, vlen, line_no, errbuf, errcap);
		}
		if (err != CGTP_OK)
			return err;
	}
	return CGTP_OK;
}

static const char *home_dir(void)
{
	const char *home = getenv("HOME");

	if (!home || !*home)
		home = getenv("USERPROFILE");
	return home && *home ? home : NULL;
}

cgtp_err cgtp_config_default_path(char *out, size_t cap)
{
	const char *env = getenv("CGTP_CONFIG");
	const char *home;
	int n;

	if (env && *env)
		n = snprintf(out, cap, "%s", env);
	else if ((home = home_dir()) != NULL)
		n = snprintf(out, cap, "%s/.cgtp.conf", home);
	else
		n = snprintf(out, cap, "cgtp.conf");
	return n >= 0 && (size_t)n < cap ? CGTP_OK : CGTP_ERR_INVALID;
}

cgtp_err cgtp_config_database_path(const cgtp_config *cfg, char *out, size_t cap)
{
	const char *home;
	int n;

	if (cfg->database && *cfg->database)
		n = snprintf(out, cap, "%s", cfg->database);
	else if ((home = home_dir()) != NULL)
		n = snprintf(out, cap, "%s/.cgtp.db", home);
	else
		n = snprintf(out, cap, "cgtp.db");
	return n >= 0 && (size_t)n < cap ? CGTP_OK : CGTP_ERR_INVALID;
}

cgtp_err cgtp_config_load(cgtp_config *cfg, const char *path, char *errbuf, size_t errcap)
{
	char fallback[1024];
	FILE *fp;
	char *data = NULL;
	size_t len = 0;
	size_t cap = 0;
	cgtp_err err;
	int explicit_path = path != NULL;

	if (!path) {
		if (cgtp_config_default_path(fallback, sizeof fallback) != CGTP_OK)
			return CGTP_ERR_INVALID;
		path = fallback;
		explicit_path = getenv("CGTP_CONFIG") != NULL && *getenv("CGTP_CONFIG");
	}
	fp = fopen(path, "rb");
	if (!fp) {
		if (!explicit_path)
			return CGTP_OK;
		fail(errbuf, errcap, "cannot open config file '%s'", path, 0);
		return CGTP_ERR_IO;
	}
	for (;;) {
		char chunk[4096];
		size_t got = fread(chunk, 1, sizeof chunk, fp);

		if (got == 0)
			break;
		if (len + got + 1 > cap) {
			char *nd;

			cap = (len + got + 1) * 2;
			nd = realloc(data, cap);
			if (!nd) {
				free(data);
				fclose(fp);
				return CGTP_ERR_NOMEM;
			}
			data = nd;
		}
		memcpy(data + len, chunk, got);
		len += got;
	}
	if (ferror(fp)) {
		free(data);
		fclose(fp);
		fail(errbuf, errcap, "error reading config file '%s'", path, 0);
		return CGTP_ERR_IO;
	}
	fclose(fp);
	err = cgtp_config_parse(cfg, data ? data : "", len, errbuf, errcap);
	free(data);
	return err;
}

int cgtp_config_is_core_key(const char *key)
{
	static const char *const spaces[] = { "price.", "budget.", "files.", "pins.", "ide.", "fleet.", "debug.",
		"provider.", "models.", "compact.", "prompt.", "coreutils.", "lsp.", "agents.", "duck." };
	size_t i;

	for (i = 0; i < sizeof spaces / sizeof spaces[0]; i++) {
		if (strncmp(key, spaces[i], strlen(spaces[i])) == 0)
			return 1;
	}
	return 0;
}

const char *cgtp_config_extra(const cgtp_config *cfg, const char *key)
{
	size_t i;

	for (i = 0; i < cfg->extra_count; i++) {
		if (strcmp(cfg->extra_keys[i], key) == 0)
			return cfg->extra_values[i];
	}
	return NULL;
}

static void drop(char **field)
{
	free(*field);
	*field = NULL;
}

cgtp_err cgtp_config_apply_policy(cgtp_config *cfg)
{
	static const char rules_all[] =
		"Policy: the user may be a child. Keep every answer suitable for all ages: no violence "
		"in detail, no sexual content, no profanity, no dangerous instructions. Encourage "
		"asking a trusted adult for help with serious problems.";
	static const char rules_13[] =
		"Policy: the user may be a teenager (13+). Avoid sexual content, graphic violence and "
		"instructions that could cause harm; point to trusted adults or professionals for "
		"serious problems.";
	static const char rules_16[] =
		"Policy: the user may be 16 or older but not an adult. Avoid sexual content and "
		"instructions that could cause harm.";
	static const char rules_18[] =
		"Policy: the user is an adult; normal content rules apply.";
	static const char rules_restricted[] =
		"Policy: this is a restricted installation. Do not try to run code, browse or control "
		"devices; those tools are not available.";
	const char *age = cfg->policy_age == 1 ? rules_all : cfg->policy_age == 13 ? rules_13 :
	                  cfg->policy_age == 16 ? rules_16 : cfg->policy_age == 18 ? rules_18 : NULL;
	size_t size;
	char *prompt;

	if (cfg->policy_restricted) {
		cfg->mcp_brave = 0;
		cfg->allow_subtasks = 0;
		drop(&cfg->tool_interp_python);
		drop(&cfg->tool_interp_perl);
		drop(&cfg->tool_shell);
		drop(&cfg->tool_modules);
		/* Module settings stay inert without their modules; prices and
		 * limits still apply. */
		{
			size_t i;
			size_t kept = 0;

			for (i = 0; i < cfg->extra_count; i++) {
				if (strncmp(cfg->extra_keys[i], "price.", 6) == 0 ||
				    strncmp(cfg->extra_keys[i], "provider.", 9) == 0 ||
				    strncmp(cfg->extra_keys[i], "models.", 7) == 0 ||
				    strncmp(cfg->extra_keys[i], "compact.", 8) == 0 ||
				    strncmp(cfg->extra_keys[i], "prompt.", 7) == 0 ||
				    strncmp(cfg->extra_keys[i], "agents.", 7) == 0 ||
				    strncmp(cfg->extra_keys[i], "duck.", 5) == 0 ||
				    strncmp(cfg->extra_keys[i], "budget.", 7) == 0) {
					cfg->extra_keys[kept] = cfg->extra_keys[i];
					cfg->extra_values[kept++] = cfg->extra_values[i];
				} else {
					free(cfg->extra_keys[i]);
					free(cfg->extra_values[i]);
				}
			}
			cfg->extra_count = kept;
		}
	}
	if (!age && !cfg->policy_restricted)
		return CGTP_OK;
	/* Policy rules come first so a configured prompt cannot override them. */
	size = (age ? strlen(age) : 0) + sizeof rules_restricted + 4 +
	       (cfg->system_prompt ? strlen(cfg->system_prompt) : 0);
	prompt = malloc(size);
	if (!prompt)
		return CGTP_ERR_NOMEM;
	snprintf(prompt, size, "%s%s%s%s%s", age ? age : "", age && cfg->policy_restricted ? "\n" : "",
	         cfg->policy_restricted ? rules_restricted : "",
	         cfg->system_prompt && *cfg->system_prompt ? "\n\n" : "",
	         cfg->system_prompt ? cfg->system_prompt : "");
	free(cfg->system_prompt);
	cfg->system_prompt = prompt;
	return CGTP_OK;
}

cgtp_err cgtp_config_apply_env(cgtp_config *cfg, char *errbuf, size_t errcap)
{
	const char *v;
	char line[2048];
	static const struct {
		const char *env;
		const char *key;
		const char *provider; /* NULL: applies to every provider */
	} map[] = {
		{ "CGTP_PROVIDER", "provider", NULL },
		{ "CGTP_MODEL", "model", NULL },
		{ "CGTP_MAX_TOKENS", "max_tokens", NULL },
		{ "CGTP_THEME", "theme", NULL },
		{ "CGTP_STREAMING", "streaming", NULL },
		{ "CGTP_DB", "database", NULL },
		{ "CGTP_FRONTEND", "frontend", NULL },
		{ "CGTP_LANGUAGE", "language", NULL },
		{ "ANTHROPIC_BASE_URL", "base_url", "anthropic" },
		{ "ANTHROPIC_API_KEY", "api_key", "anthropic" },
		{ "OPENAI_BASE_URL", "base_url", "openai" },
		{ "OPENAI_API_KEY", "api_key", "openai" },
		{ "BRAVE_API_KEY", "brave_api_key", NULL }
	};
	size_t i;

	for (i = 0; i < sizeof map / sizeof map[0]; i++) {
		cgtp_err err;

		/* A key must never reach a server it was not issued for. */
		if (map[i].provider && strcmp(cfg->provider, map[i].provider) != 0)
			continue;
		v = getenv(map[i].env);
		if (!v || !*v)
			continue;
		err = apply_key(cfg, map[i].key, strlen(map[i].key), v, strlen(v), 0, errbuf, errcap);
		if (err != CGTP_OK) {
			if (errbuf && errcap) {
				snprintf(line, sizeof line, "environment variable %s: %s", map[i].env, errbuf);
				snprintf(errbuf, errcap, "%s", line);
			}
			return err;
		}
	}
	return CGTP_OK;
}
