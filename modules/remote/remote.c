/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Tool module for remote access while developing firmware. The model names
 * entries the user registered; it never supplies an address, a program or an
 * option.
 *
 *   remote.host.board=root@192.168.1.20:22         (ssh)
 *   remote.telnet_host.uart=192.168.1.30:2000      (telnet or raw TCP)
 *   remote.service.tftp=/opt/hw/tftp-helper -q     (run as: PROGRAM ARGS ACTION)
 *   remote.lookup.nas=BUILDNAS                     (NetBIOS name)
 *   remote.ssh=/usr/bin/ssh                        (default)
 *   remote.telnet=/usr/bin/telnet                  (default)
 *   remote.nmblookup=/usr/bin/nmblookup            (needed for lookups)
 *
 * Every call that starts a program needs the user's approval.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <threads.h>
#include <time.h>

#include "json.h"
#include "module.h"
#include "process.h"
#include "sandbox.h"
#include "toolhost.h"

#define MAX_HOSTS 16
#define MAX_SERVICES 8
#define MAX_LOOKUPS 8
#define MAX_ARGS 8
#define MAX_COMMAND 1024
#define MAX_LINES 8
#define MAX_LINE 256
#define MAX_OUTPUT 16384
#define RECENT 8
#define NAME_CAP 24

enum kind { HOST_SSH, HOST_TELNET };
enum op { OP_NONE, OP_SSH, OP_TELNET, OP_SERVICE, OP_LOOKUP };

struct host {
	enum kind kind;
	char name[NAME_CAP];
	char user[64];
	char addr[256];
	char port[6];
};

struct service {
	char name[NAME_CAP];
	char program[CGTP_SANDBOX_PATH_MAX];
	char *line; /* storage for args */
	char *args[MAX_ARGS];
	size_t nargs;
};

struct lookup {
	char name[NAME_CAP];
	char netbios[64];
};

struct remote {
	cgtp_tool_host host; /* first member: the host pointer is the module state */
	struct host hosts[MAX_HOSTS];
	size_t nhosts;
	struct service services[MAX_SERVICES];
	size_t nservices;
	struct lookup lookups[MAX_LOOKUPS];
	size_t nlookups;
	char ssh[CGTP_SANDBOX_PATH_MAX];
	char telnet[CGTP_SANDBOX_PATH_MAX];
	char nmblookup[CGTP_SANDBOX_PATH_MAX];
	int timeout_ms;
	mtx_t lock; /* guards recent: /remote runs on the UI thread */
	char recent[RECENT][128];
	size_t nrecent;
	cgtp_tool_def defs[5];
	size_t ndefs;
};

/* One validated call. preview() and call() share it so they cannot differ. */
struct plan {
	enum op op;
	const struct host *host;
	const struct service *service;
	const struct lookup *lookup;
	const char *action;
	const char *command; /* ssh command or service data */
	const char *lines[MAX_LINES];
	size_t nlines;
	int wait_ms;
};

static const char *const env_keep[] = { "PATH", "HOME", "LANG", "LC_ALL", "TMPDIR", NULL };
static const char *const ssh_env[] = { "PATH", "HOME", "LANG", "LC_ALL", "TMPDIR",
	                               "SSH_AUTH_SOCK", NULL };

static const char empty_schema[] = "{\"type\":\"object\",\"properties\":{}}";
static const char ssh_schema[] =
	"{\"type\":\"object\",\"properties\":{\"host\":{\"type\":\"string\"},"
	"\"command\":{\"type\":\"string\"}},\"required\":[\"host\",\"command\"]}";
static const char telnet_schema[] =
	"{\"type\":\"object\",\"properties\":{\"host\":{\"type\":\"string\"},"
	"\"lines\":{\"type\":\"array\",\"items\":{\"type\":\"string\"}},"
	"\"wait_ms\":{\"type\":\"integer\",\"description\":\"quiet time that ends a reply\"}},"
	"\"required\":[\"host\"]}";
static const char service_schema[] =
	"{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"},"
	"\"action\":{\"type\":\"string\",\"enum\":[\"start\",\"stop\",\"status\",\"send\"]},"
	"\"data\":{\"type\":\"string\",\"description\":\"one line, for send\"}},"
	"\"required\":[\"name\",\"action\"]}";
static const char lookup_schema[] =
	"{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"}},\"required\":[\"name\"]}";

static int printable(const char *s, size_t len, size_t max)
{
	size_t i;

	if (!s || len > max)
		return 0;
	for (i = 0; i < len; i++) {
		if ((unsigned char)s[i] < 0x20 || (unsigned char)s[i] >= 0x7F)
			return 0;
	}
	return 1;
}

static int only(const char *s, size_t len, const char *extra)
{
	size_t i;

	for (i = 0; i < len; i++) {
		char c = s[i];

		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
		      (c && strchr(extra, c))))
			return 0;
	}
	return 1;
}

static int valid_entry_name(const char *s)
{
	size_t i;

	for (i = 0; s[i]; i++) {
		if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_'))
			return 0;
	}
	return i > 0 && i < NAME_CAP;
}

static const struct host *find_host(const struct remote *r, const char *name, enum kind kind)
{
	size_t i;

	for (i = 0; name && i < r->nhosts; i++) {
		if (r->hosts[i].kind == kind && strcmp(r->hosts[i].name, name) == 0)
			return &r->hosts[i];
	}
	return NULL;
}

static const struct service *find_service(const struct remote *r, const char *name)
{
	size_t i;

	for (i = 0; name && i < r->nservices; i++) {
		if (strcmp(r->services[i].name, name) == 0)
			return &r->services[i];
	}
	return NULL;
}

static const struct lookup *find_lookup(const struct remote *r, const char *name)
{
	size_t i;

	for (i = 0; name && i < r->nlookups; i++) {
		if (strcmp(r->lookups[i].name, name) == 0)
			return &r->lookups[i];
	}
	return NULL;
}

/* A printable string member of at most `max` bytes, else NULL. */
static const char *text_of(const cgtp_json *node, size_t max)
{
	size_t len = 0;
	const char *s = cgtp_json_string(node, &len);

	return s && printable(s, len, max) ? s : NULL;
}

/* Returns NULL when the call is acceptable, else the reason. */
static const char *make_plan(const struct remote *r, const char *tool, const cgtp_json *in,
                             struct plan *p)
{
	const char *host = cgtp_json_string(cgtp_json_get(in, "host"), NULL);
	const char *name = cgtp_json_string(cgtp_json_get(in, "name"), NULL);
	size_t i;

	memset(p, 0, sizeof *p);
	if (strcmp(tool, "ssh_run") == 0) {
		p->host = find_host(r, host, HOST_SSH);
		if (!p->host)
			return "unknown ssh host (see remote_list)";
		p->command = text_of(cgtp_json_get(in, "command"), MAX_COMMAND);
		if (!p->command || !p->command[0])
			return "command must be one line of printable ASCII, at most 1024";
		p->op = OP_SSH;
	} else if (strcmp(tool, "telnet_send") == 0) {
		const cgtp_json *lines = cgtp_json_get(in, "lines");
		const cgtp_json *wait = cgtp_json_get(in, "wait_ms");
		double ms = wait ? cgtp_json_number(wait) : 1000;

		p->host = find_host(r, host, HOST_TELNET);
		if (!p->host)
			return "unknown telnet host (see remote_list)";
		if (lines && (cgtp_json_typeof(lines) != CGTP_JSON_ARRAY ||
		              cgtp_json_size(lines) > MAX_LINES))
			return "lines must be an array of at most 8 strings";
		p->nlines = lines ? cgtp_json_size(lines) : 0;
		for (i = 0; i < p->nlines; i++) {
			p->lines[i] = text_of(cgtp_json_at(lines, i), MAX_LINE);
			if (!p->lines[i])
				return "each line must be printable ASCII, at most 256";
		}
		if (!(ms >= 100 && ms <= 10000))
			return "wait_ms must be 100..10000";
		p->wait_ms = (int)ms;
		p->op = OP_TELNET;
	} else if (strcmp(tool, "remote_service") == 0) {
		static const char *const actions[] = { "start", "stop", "status", "send" };
		const char *action = cgtp_json_string(cgtp_json_get(in, "action"), NULL);
		const cgtp_json *data = cgtp_json_get(in, "data");

		p->service = find_service(r, name);
		if (!p->service)
			return "unknown service (see remote_list)";
		for (i = 0; action && i < 4; i++) {
			if (strcmp(action, actions[i]) == 0)
				p->action = actions[i];
		}
		if (!p->action)
			return "action must be start, stop, status or send";
		if (strcmp(p->action, "send") == 0) {
			p->command = text_of(data, MAX_COMMAND);
			if (!p->command)
				return "send needs data: one line of printable ASCII, at most 1024";
		} else if (data) {
			return "data is only for send";
		}
		p->op = OP_SERVICE;
	} else if (strcmp(tool, "netbios_lookup") == 0) {
		p->lookup = find_lookup(r, name);
		if (!p->lookup)
			return "unknown lookup name (see remote_list)";
		p->op = OP_LOOKUP;
	} else {
		return "unknown tool";
	}
	return NULL;
}

static cgtp_err remote_preview(void *self, const char *name, const char *input, char **text)
{
	struct remote *r = self;
	cgtp_json *in = NULL;
	struct plan p;
	cgtp_buf out;
	char line[CGTP_SANDBOX_PATH_MAX + 512];
	cgtp_err err = CGTP_OK;
	size_t i;

	*text = NULL;
	if (cgtp_json_parse(input, strlen(input), &in) != CGTP_OK)
		return CGTP_OK;
	/* Without a plan call() refuses, so nothing happens unapproved. */
	if (make_plan(r, name, in, &p) != NULL) {
		cgtp_json_free(in);
		return CGTP_OK;
	}
	cgtp_buf_init(&out);
	switch (p.op) {
	case OP_SSH:
		snprintf(line, sizeof line, "Run over ssh on '%s' (%s%s%s port %s):\n\n", p.host->name,
		         p.host->user, p.host->user[0] ? "@" : "", p.host->addr, p.host->port);
		err = cgtp_buf_append_str(&out, line);
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(&out, p.command);
		break;
	case OP_TELNET:
		snprintf(line, sizeof line, "Connect with telnet to '%s' (%s port %s)%s", p.host->name,
		         p.host->addr, p.host->port, p.nlines ? " and send:\n" : " and read");
		err = cgtp_buf_append_str(&out, line);
		for (i = 0; err == CGTP_OK && i < p.nlines; i++) {
			err = cgtp_buf_append_str(&out, "\n");
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(&out, p.lines[i]);
		}
		break;
	case OP_SERVICE:
		snprintf(line, sizeof line, "Service '%s': %s\n\n%s", p.service->name, p.action,
		         p.service->program);
		err = cgtp_buf_append_str(&out, line);
		for (i = 0; err == CGTP_OK && i < p.service->nargs; i++) {
			err = cgtp_buf_append_str(&out, " ");
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(&out, p.service->args[i]);
		}
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(&out, " ");
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(&out, p.action);
		if (err == CGTP_OK && p.command) {
			err = cgtp_buf_append_str(&out, "\n\nInput:\n");
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(&out, p.command);
		}
		break;
	default:
		snprintf(line, sizeof line, "Look up the NetBIOS name %s ('%s') on the network",
		         p.lookup->netbios, p.lookup->name);
		err = cgtp_buf_append_str(&out, line);
		break;
	}
	cgtp_json_free(in);
	if (err == CGTP_OK)
		*text = cgtp_buf_steal(&out, NULL);
	cgtp_buf_free(&out);
	return err;
}

/* Drops telnet negotiation, then everything a terminal could act on. */
static cgtp_err clean(const char *data, size_t len, cgtp_buf *out)
{
	const unsigned char *s = (const unsigned char *)data;
	cgtp_err err = CGTP_OK;
	size_t i;

	for (i = 0; err == CGTP_OK && i < len; i++) {
		char c;

		if (s[i] == 0xFF && i + 1 < len) {
			unsigned char cmd = s[++i];

			if (cmd >= 251 && cmd <= 254) {
				i++;
			} else if (cmd == 250) {
				while (i + 2 < len && !(s[i + 1] == 0xFF && s[i + 2] == 240))
					i++;
				i += 2;
			}
			continue;
		}
		if (s[i] == '\r' || s[i] == '\0')
			continue;
		c = (char)s[i];
		if ((s[i] < 0x20 && c != '\n' && c != '\t') || s[i] >= 0x7F)
			c = '?';
		err = cgtp_buf_append(out, &c, 1);
	}
	return err;
}

static void note(struct remote *r, const char *what, const char *name, const char *result)
{
	mtx_lock(&r->lock);
	snprintf(r->recent[r->nrecent % RECENT], sizeof r->recent[0], "%s %s: %s", what, name, result);
	r->nrecent++;
	mtx_unlock(&r->lock);
}

static cgtp_err refused(cgtp_buf *out, const char *why)
{
	cgtp_err err = cgtp_buf_append_str(out, "Refused: ");

	return err == CGTP_OK ? cgtp_buf_append_str(out, why) : err;
}

/* The program may have been swapped since start-up. */
static int still_trusted(const char *program, char *resolved, cgtp_buf *out, cgtp_err *err)
{
	char reason[256];

	if (cgtp_sandbox_trusted_program(program, resolved, CGTP_SANDBOX_PATH_MAX, reason,
	                                 sizeof reason) == CGTP_OK)
		return 1;
	*err = refused(out, reason);
	return 0;
}

static cgtp_err run(struct remote *r, const cgtp_spawn_options *o, const char *input,
                    const char *what, const char *name, cgtp_cancel_fn cancelled, void *cancel_data,
                    cgtp_buf *out, int *is_error)
{
	cgtp_run_result res;
	cgtp_buf raw;
	char status[64];
	cgtp_err err;

	cgtp_buf_init(&raw);
	err = cgtp_proc_run(o, input, strlen(input), &raw, MAX_OUTPUT, r->timeout_ms, cancelled,
	                    cancel_data, &res);
	if (err == CGTP_ERR_NOMEM || err == CGTP_ERR_CANCELLED) {
		cgtp_buf_free(&raw);
		return err;
	}
	if (err != CGTP_OK) {
		cgtp_buf_free(&raw);
		note(r, what, name, "could not start");
		return cgtp_buf_append_str(out, "Could not run the program");
	}
	if (res.timed_out)
		snprintf(status, sizeof status, "timed out");
	else
		snprintf(status, sizeof status, "exit status %d", res.exit_status);
	note(r, what, name, status);
	*is_error = res.timed_out || res.exit_status != 0;
	err = cgtp_buf_append_str(out, status);
	if (err == CGTP_OK && res.truncated)
		err = cgtp_buf_append_str(out, " (output truncated)");
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, "\n");
	if (err == CGTP_OK && raw.len)
		err = clean(raw.data, raw.len, out);
	cgtp_buf_free(&raw);
	return err;
}

static long long now_ms(void)
{
	struct timespec ts;

	timespec_get(&ts, TIME_UTC);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/*
 * Reads until the peer has been quiet for `quiet_ms`; before the first byte
 * it waits up to `first_ms`.
 */
static cgtp_err drain(cgtp_proc *proc, cgtp_buf *raw, int first_ms, int quiet_ms, long long deadline,
                      cgtp_cancel_fn cancelled, void *cancel_data, int *eof)
{
	long long last = now_ms();
	int seen = 0;

	while (!*eof && raw->len < MAX_OUTPUT) {
		char chunk[1024];
		size_t got = 0;
		long long now;
		cgtp_err err;

		if (cancelled && cancelled(cancel_data))
			return CGTP_ERR_CANCELLED;
		err = cgtp_proc_read(proc, chunk, sizeof chunk, 50, &got, eof);
		if (err != CGTP_OK) {
			*eof = 1;
			break;
		}
		now = now_ms();
		if (got) {
			if (got > MAX_OUTPUT - raw->len)
				got = MAX_OUTPUT - raw->len;
			err = cgtp_buf_append(raw, chunk, got);
			if (err != CGTP_OK)
				return err;
			seen = 1;
			last = now;
		}
		if (now >= deadline || now - last >= (seen ? quiet_ms : first_ms))
			break;
	}
	return CGTP_OK;
}

static cgtp_err telnet_exchange(struct remote *r, const struct plan *p, cgtp_cancel_fn cancelled,
                                void *cancel_data, cgtp_buf *out, int *is_error)
{
	char program[CGTP_SANDBOX_PATH_MAX];
	const char *argv[7];
	cgtp_spawn_options o = { 0 };
	cgtp_proc *proc = NULL;
	cgtp_buf raw;
	cgtp_err err = CGTP_OK;
	long long deadline;
	int eof = 0;
	int failed = 0;
	size_t i;

	if (!still_trusted(r->telnet, program, out, &err))
		return err;
	argv[0] = program;
	argv[1] = "-E"; /* no escape character, so data cannot reach telnet's own commands */
	argv[2] = "-K";
	argv[3] = "--";
	argv[4] = p->host->addr;
	argv[5] = p->host->port;
	argv[6] = NULL;
	o.argv = argv;
	o.env_keep = env_keep;
	o.merge_stderr = 1;
	if (cgtp_proc_spawn(&o, &proc) != CGTP_OK) {
		note(r, "telnet", p->host->name, "could not start");
		return cgtp_buf_append_str(out, "Could not run telnet");
	}
	cgtp_buf_init(&raw);
	deadline = now_ms() + r->timeout_ms;
	err = drain(proc, &raw, 3000, 500, deadline, cancelled, cancel_data, &eof);
	for (i = 0; err == CGTP_OK && i < p->nlines; i++) {
		char line[MAX_LINE + 2];

		snprintf(line, sizeof line, "%s\n", p->lines[i]);
		if (eof || now_ms() >= deadline ||
		    cgtp_proc_write(proc, line, strlen(line), 1000, cancelled, cancel_data) != CGTP_OK) {
			failed = 1;
			break;
		}
		err = drain(proc, &raw, p->wait_ms, p->wait_ms, deadline, cancelled, cancel_data, &eof);
	}
	cgtp_proc_free(proc);
	if (err == CGTP_OK) {
		*is_error = failed;
		note(r, "telnet", p->host->name, failed ? "not all lines sent" : "done");
		if (failed)
			err = cgtp_buf_append_str(out, "Not all lines were sent (closed or timed out)\n");
		if (err == CGTP_OK && raw.len >= MAX_OUTPUT)
			err = cgtp_buf_append_str(out, "(output truncated)\n");
		if (err == CGTP_OK)
			err = raw.len ? clean(raw.data, raw.len, out) : cgtp_buf_append_str(out, "(no output)");
	}
	cgtp_buf_free(&raw);
	return err;
}

static cgtp_err ssh_run(struct remote *r, const struct plan *p, cgtp_cancel_fn cancelled,
                        void *cancel_data, cgtp_buf *out, int *is_error)
{
	static const char *const fixed[] = {
		"-T", "-a", "-x",
		"-oBatchMode=yes", "-oStrictHostKeyChecking=yes", "-oClearAllForwardings=yes",
		"-oForwardAgent=no", "-oForwardX11=no", "-oPermitLocalCommand=no",
		"-oRequestTTY=no", "-oControlPath=none", "-oConnectTimeout=10"
	};
	char program[CGTP_SANDBOX_PATH_MAX];
	const char *argv[sizeof fixed / sizeof fixed[0] + 9];
	cgtp_spawn_options o = { 0 };
	cgtp_err err = CGTP_OK;
	size_t n = 0;
	size_t i;

	if (!still_trusted(r->ssh, program, out, &err))
		return err;
	argv[n++] = program;
	for (i = 0; i < sizeof fixed / sizeof fixed[0]; i++)
		argv[n++] = fixed[i];
	argv[n++] = "-p";
	argv[n++] = p->host->port;
	if (p->host->user[0]) {
		argv[n++] = "-l";
		argv[n++] = p->host->user;
	}
	argv[n++] = "--";
	argv[n++] = p->host->addr;
	argv[n++] = p->command;
	argv[n] = NULL;
	o.argv = argv;
	o.env_keep = ssh_env;
	o.merge_stderr = 1;
	return run(r, &o, "", "ssh", p->host->name, cancelled, cancel_data, out, is_error);
}

static cgtp_err service_run(struct remote *r, const struct plan *p, cgtp_cancel_fn cancelled,
                            void *cancel_data, cgtp_buf *out, int *is_error)
{
	char program[CGTP_SANDBOX_PATH_MAX];
	char input[MAX_COMMAND + 2] = "";
	const char *argv[MAX_ARGS + 3];
	cgtp_spawn_options o = { 0 };
	cgtp_err err = CGTP_OK;
	size_t n = 0;
	size_t i;

	if (!still_trusted(p->service->program, program, out, &err))
		return err;
	argv[n++] = program;
	for (i = 0; i < p->service->nargs; i++)
		argv[n++] = p->service->args[i];
	argv[n++] = p->action;
	argv[n] = NULL;
	if (p->command)
		snprintf(input, sizeof input, "%s\n", p->command);
	o.argv = argv;
	o.env_keep = env_keep;
	o.merge_stderr = 1;
	return run(r, &o, input, p->action, p->service->name, cancelled, cancel_data, out, is_error);
}

static cgtp_err lookup_run(struct remote *r, const struct plan *p, cgtp_cancel_fn cancelled,
                           void *cancel_data, cgtp_buf *out, int *is_error)
{
	char program[CGTP_SANDBOX_PATH_MAX];
	const char *argv[4];
	cgtp_spawn_options o = { 0 };
	cgtp_err err = CGTP_OK;

	if (!still_trusted(r->nmblookup, program, out, &err))
		return err;
	argv[0] = program;
	argv[1] = "--";
	argv[2] = p->lookup->netbios;
	argv[3] = NULL;
	o.argv = argv;
	o.env_keep = env_keep;
	o.merge_stderr = 1;
	return run(r, &o, "", "lookup", p->lookup->name, cancelled, cancel_data, out, is_error);
}

/* The registry, for both remote_list and /remote. */
static cgtp_err describe(const struct remote *r, cgtp_buf *out)
{
	char line[CGTP_SANDBOX_PATH_MAX + 128];
	cgtp_err err = CGTP_OK;
	size_t i;

	for (i = 0; err == CGTP_OK && i < r->nhosts; i++) {
		const struct host *h = &r->hosts[i];

		snprintf(line, sizeof line, "- %s host %s: %s%s%s port %s\n",
		         h->kind == HOST_SSH ? "ssh" : "telnet", h->name, h->user, h->user[0] ? "@" : "",
		         h->addr, h->port);
		err = cgtp_buf_append_str(out, line);
	}
	for (i = 0; err == CGTP_OK && i < r->nservices; i++) {
		snprintf(line, sizeof line, "- service %s: %s\n", r->services[i].name,
		         r->services[i].program);
		err = cgtp_buf_append_str(out, line);
	}
	for (i = 0; err == CGTP_OK && i < r->nlookups; i++) {
		snprintf(line, sizeof line, "- lookup %s: %s\n", r->lookups[i].name,
		         r->lookups[i].netbios);
		err = cgtp_buf_append_str(out, line);
	}
	return err;
}

static cgtp_err remote_call(void *self, const char *name, const char *input,
                            cgtp_cancel_fn cancelled, void *cancel_data, cgtp_buf *out,
                            int *is_error)
{
	struct remote *r = self;
	cgtp_json *in = NULL;
	struct plan p;
	const char *why;
	cgtp_err err;

	*is_error = 1;
	if (cgtp_json_parse(input, strlen(input), &in) != CGTP_OK)
		return refused(out, "invalid input");
	if (strcmp(name, "remote_list") == 0) {
		*is_error = 0;
		err = describe(r, out);
	} else if ((why = make_plan(r, name, in, &p)) != NULL) {
		err = refused(out, why);
	} else if (p.op == OP_SSH) {
		err = ssh_run(r, &p, cancelled, cancel_data, out, is_error);
	} else if (p.op == OP_TELNET) {
		err = telnet_exchange(r, &p, cancelled, cancel_data, out, is_error);
	} else if (p.op == OP_SERVICE) {
		err = service_run(r, &p, cancelled, cancel_data, out, is_error);
	} else {
		err = lookup_run(r, &p, cancelled, cancel_data, out, is_error);
	}
	cgtp_json_free(in);
	return err;
}

static const cgtp_tool_def *remote_prepare(void *self, cgtp_cancel_fn cancelled, void *cancel_data,
                                           cgtp_notice_fn notice, void *notice_data, size_t *count)
{
	struct remote *r = self;

	(void)cancelled;
	(void)cancel_data;
	(void)notice;
	(void)notice_data;
	*count = r->ndefs;
	return r->defs;
}

/* "/remote" shows the registry and the latest results. */
static cgtp_err remote_command(cgtp_tool_host *host, const char *args, cgtp_buf *reply)
{
	struct remote *r = (struct remote *)host;
	cgtp_err err;
	size_t first;
	size_t i;

	if (args && *args)
		return cgtp_buf_append_str(reply, "usage: /remote");
	err = describe(r, reply);
	mtx_lock(&r->lock);
	first = r->nrecent > RECENT ? r->nrecent - RECENT : 0;
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(reply, r->nrecent ? "\nRecent:\n" : "\nNothing run yet.\n");
	for (i = first; err == CGTP_OK && i < r->nrecent; i++) {
		err = cgtp_buf_append_str(reply, "- ");
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(reply, r->recent[i % RECENT]);
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(reply, "\n");
	}
	mtx_unlock(&r->lock);
	return err;
}

static void remote_destroy(cgtp_tool_host *host)
{
	struct remote *r = (struct remote *)host;
	size_t i;

	if (!r)
		return;
	for (i = 0; i < r->nservices; i++)
		free(r->services[i].line);
	mtx_destroy(&r->lock);
	free(r);
}

static int parse_port(const char *s, char *port)
{
	size_t n = strlen(s);
	long v;

	if (n == 0 || n > 5 || strspn(s, "0123456789") != n)
		return 0;
	v = strtol(s, NULL, 10);
	if (v < 1 || v > 65535)
		return 0;
	snprintf(port, 6, "%ld", v);
	return 1;
}

/* [user@]address[:port]; an IPv6 address goes in brackets. */
static int parse_host(struct host *h, const char *value)
{
	const char *at = strchr(value, '@');
	const char *addr = value;
	const char *end;
	const char *rest;
	size_t n;

	if (at) {
		n = (size_t)(at - value);
		if (h->kind == HOST_TELNET || n == 0 || n >= sizeof h->user || value[0] == '-' ||
		    !only(value, n, "._-"))
			return 0;
		memcpy(h->user, value, n);
		h->user[n] = '\0';
		addr = at + 1;
	}
	if (*addr == '[') {
		addr++;
		end = strchr(addr, ']');
		if (!end)
			return 0;
		n = (size_t)(end - addr);
		rest = end + 1;
		if (!only(addr, n, ":.%"))
			return 0;
	} else {
		n = strcspn(addr, ":");
		rest = addr + n;
		if (!only(addr, n, ".-_"))
			return 0;
	}
	if (n == 0 || n >= sizeof h->addr || addr[0] == '-')
		return 0;
	memcpy(h->addr, addr, n);
	h->addr[n] = '\0';
	if (*rest == ':')
		return parse_port(rest + 1, h->port);
	if (*rest)
		return 0;
	strcpy(h->port, h->kind == HOST_SSH ? "22" : "23");
	return 1;
}

static int parse_service(struct service *s, const char *value, char *why, size_t cap)
{
	char reason[256];
	char *words[MAX_ARGS + 1];
	size_t n = 0;
	char *p;

	if (!printable(value, strlen(value), CGTP_SANDBOX_PATH_MAX)) {
		snprintf(why, cap, "remote.service.%s: only printable ASCII", s->name);
		return 0;
	}
	s->line = malloc(strlen(value) + 1);
	if (!s->line) {
		snprintf(why, cap, "out of memory");
		return 0;
	}
	strcpy(s->line, value);
	p = s->line;
	while (*p && n < MAX_ARGS + 1) {
		while (*p == ' ')
			*p++ = '\0';
		if (!*p)
			break;
		words[n++] = p;
		while (*p && *p != ' ')
			p++;
	}
	if (n == 0 || *p) {
		snprintf(why, cap, "remote.service.%s: a program and at most %d arguments", s->name,
		         MAX_ARGS);
		return 0;
	}
	s->nargs = n - 1;
	memcpy(s->args, words + 1, s->nargs * sizeof words[0]);
	if (cgtp_sandbox_trusted_program(words[0], s->program, sizeof s->program, reason,
	                                 sizeof reason) != CGTP_OK) {
		snprintf(why, cap, "remote.service.%s: %s", s->name, reason);
		return 0;
	}
	return 1;
}

static int add_entry(struct remote *r, const char *key, const char *value, char *why, size_t cap)
{
	const char *dot = strchr(key, '.');
	const char *name = dot ? dot + 1 : "";
	size_t group = dot ? (size_t)(dot - key) : 0;

	if (!dot || !valid_entry_name(name))
		goto unknown;
	if ((group == 4 && strncmp(key, "host", 4) == 0) ||
	    (group == 11 && strncmp(key, "telnet_host", 11) == 0)) {
		struct host *h = &r->hosts[r->nhosts];

		if (r->nhosts >= MAX_HOSTS)
			goto full;
		h->kind = group == 4 ? HOST_SSH : HOST_TELNET;
		strcpy(h->name, name);
		if (!parse_host(h, value)) {
			snprintf(why, cap, "remote.%s: expected %saddress[:port]", key,
			         h->kind == HOST_SSH ? "[user@]" : "");
			return 0;
		}
		r->nhosts++;
		return 1;
	}
	if (group == 7 && strncmp(key, "service", 7) == 0) {
		if (r->nservices >= MAX_SERVICES)
			goto full;
		strcpy(r->services[r->nservices].name, name);
		/* Counted first so that destroy() frees its storage on failure too. */
		return parse_service(&r->services[r->nservices++], value, why, cap);
	}
	if (group == 6 && strncmp(key, "lookup", 6) == 0) {
		struct lookup *l = &r->lookups[r->nlookups];
		size_t n = strlen(value);

		if (r->nlookups >= MAX_LOOKUPS)
			goto full;
		if (n == 0 || n >= sizeof l->netbios || value[0] == '-' || !only(value, n, ".-_#$")) {
			snprintf(why, cap, "remote.%s: not a NetBIOS name", key);
			return 0;
		}
		strcpy(l->name, name);
		strcpy(l->netbios, value);
		r->nlookups++;
		return 1;
	}
unknown:
	snprintf(why, cap, "unknown setting remote.%s", key);
	return 0;
full:
	snprintf(why, cap, "remote.%s: too many entries", key);
	return 0;
}

static int program_setting(char *out, const char *key, const char *value, char *why, size_t cap)
{
	char reason[256];

	if (cgtp_sandbox_trusted_program(value, out, CGTP_SANDBOX_PATH_MAX, reason,
	                                 sizeof reason) == CGTP_OK)
		return 1;
	snprintf(why, cap, "remote.%s: %s", key, reason);
	return 0;
}

static void add_def(struct remote *r, const char *name, const char *description, const char *schema)
{
	r->defs[r->ndefs++] = (cgtp_tool_def){ name, description, schema };
}

static cgtp_err remote_create(const cgtp_toolset_env *env, cgtp_tool_host **out)
{
	struct remote *r = calloc(1, sizeof *r);
	const char *ssh = "/usr/bin/ssh";
	const char *telnet = "/usr/bin/telnet";
	const char *nmblookup = NULL;
	char why[512] = "";
	int has_ssh = 0;
	int has_telnet = 0;
	size_t i;

	*out = NULL;
	if (!r)
		return CGTP_ERR_NOMEM;
	if (mtx_init(&r->lock, mtx_plain) != thrd_success) {
		free(r);
		return CGTP_ERR_INTERNAL;
	}
	r->timeout_ms = (env->timeout_seconds > 0 ? env->timeout_seconds : 30) * 1000;
	for (i = 0; i < env->count && !why[0]; i++) {
		const char *key = env->keys[i];

		if (strcmp(key, "ssh") == 0)
			ssh = env->values[i];
		else if (strcmp(key, "telnet") == 0)
			telnet = env->values[i];
		else if (strcmp(key, "nmblookup") == 0)
			nmblookup = env->values[i];
		else
			add_entry(r, key, env->values[i], why, sizeof why);
	}
	for (i = 0; i < r->nhosts; i++) {
		if (r->hosts[i].kind == HOST_SSH)
			has_ssh = 1;
		else
			has_telnet = 1;
	}
	if (!why[0] && !r->nhosts && !r->nservices && !r->nlookups)
		snprintf(why, sizeof why, "register a remote.host, telnet_host, service or lookup entry");
	/* Programs are only demanded when an entry needs them. */
	if (!why[0] && has_ssh)
		program_setting(r->ssh, "ssh", ssh, why, sizeof why);
	if (!why[0] && has_telnet)
		program_setting(r->telnet, "telnet", telnet, why, sizeof why);
	if (!why[0] && r->nlookups) {
		if (!nmblookup)
			snprintf(why, sizeof why, "remote.lookup entries need remote.nmblookup");
		else
			program_setting(r->nmblookup, "nmblookup", nmblookup, why, sizeof why);
	}
	if (why[0]) {
		if (env->errbuf && env->errcap)
			snprintf(env->errbuf, env->errcap, "%s", why);
		remote_destroy(&r->host);
		return CGTP_ERR_PARSE;
	}
	add_def(r, "remote_list", "List the registered remote hosts, services and lookup names.",
	        empty_schema);
	if (has_ssh)
		add_def(r, "ssh_run", "Run one command on a registered ssh host; the user approves. "
		        "No terminal and no interactive input.", ssh_schema);
	if (has_telnet)
		add_def(r, "telnet_send", "Connect to a registered telnet or raw TCP port, send lines "
		        "and return the replies, then disconnect; the user approves.", telnet_schema);
	if (r->nservices)
		add_def(r, "remote_service", "Start, stop, query or send one line to a registered "
		        "target board service; the user approves.", service_schema);
	if (r->nlookups)
		add_def(r, "netbios_lookup", "Resolve a registered NetBIOS name; the user approves.",
		        lookup_schema);
	r->host.self = r;
	r->host.prepare = remote_prepare;
	r->host.preview = remote_preview;
	r->host.call = remote_call;
	*out = &r->host;
	return CGTP_OK;
}

static const cgtp_toolset_iface remote_iface = {
	"remote", remote_create, remote_destroy, remote_command
};

static const cgtp_module_info remote_info = {
	CGTP_MODULE_ABI_VERSION,
	CGTP_MODULE_TOOLS,
	"tools_remote",
	CGTP_TOOLSET_IFACE_VERSION,
	NULL,
	NULL,
	&remote_iface
};

CGTP_MODULE_ENTRY(&remote_info)
