/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Tool module for debugging with GDB over its machine interface. The model
 * gets a closed set of operations; no MI or CLI text of its own reaches GDB.
 *
 *   gdb.root=/home/u/firmware/build   (programs and core dumps live below it)
 *   gdb.target.board=192.168.1.20:3333    (gdbserver, OpenOCD; or /dev/ttyACM0)
 *   gdb.program=/usr/bin/gdb              (default)
 *
 * No program is ever started on this machine: code only runs on a configured
 * remote target, and connecting and resuming need the user's approval.
 * Without a target, symbols and core dumps can still be inspected.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "json.h"
#include "module.h"
#include "process.h"
#include "sandbox.h"
#include "toolhost.h"

#define MAX_TARGETS 8
#define NAME_CAP 24
#define MAX_EXPR 256
#define MAX_OUTPUT 16384
#define MAX_MI_LINE 65536
#define INTERRUPT_MS 5000
#define NDEFS 9

struct target {
	char name[NAME_CAP];
	char address[256];
};

struct gdb {
	cgtp_tool_host host; /* first member: the host pointer is the module state */
	char program[CGTP_SANDBOX_PATH_MAX];
	char root[CGTP_SANDBOX_PATH_MAX]; /* empty: no local files */
	struct target targets[MAX_TARGETS];
	size_t ntargets;
	int timeout_ms;
	cgtp_proc *proc;                /* NULL without a session */
	const struct target *connected; /* NULL: nothing can execute */
	char pending[4096];
	size_t pos;
	size_t len;
	unsigned long token;
	cgtp_tool_def defs[NDEFS];
};

struct call {
	cgtp_cancel_fn cancelled;
	void *cancel_data;
	cgtp_buf *out;
	int failed;
	int truncated;
};

static const char *const env_keep[] = { "PATH", "LANG", "LC_ALL", "TMPDIR", NULL };

static const char empty_schema[] = "{\"type\":\"object\",\"properties\":{}}";
static const char start_schema[] =
	"{\"type\":\"object\",\"properties\":{"
	"\"program\":{\"type\":\"string\",\"description\":\"ELF with symbols, below the root\"},"
	"\"core\":{\"type\":\"string\",\"description\":\"core dump below the root\"},"
	"\"target\":{\"type\":\"string\",\"description\":\"name of a configured target\"}}}";
static const char break_schema[] =
	"{\"type\":\"object\",\"properties\":{"
	"\"location\":{\"type\":\"string\",\"description\":\"function, file:line or *0xADDR\"},"
	"\"delete\":{\"type\":\"integer\",\"description\":\"breakpoint number to remove\"}}}";
static const char locals_schema[] =
	"{\"type\":\"object\",\"properties\":{\"frame\":{\"type\":\"integer\"}}}";
static const char print_schema[] =
	"{\"type\":\"object\",\"properties\":{\"expression\":{\"type\":\"string\"}},"
	"\"required\":[\"expression\"]}";

static long long now_ms(void)
{
	struct timespec ts;

	timespec_get(&ts, TIME_UTC);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int is_alnum(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

static int is_ident(char c)
{
	return is_alnum(c) || c == '_';
}

static void session_end(struct gdb *g)
{
	cgtp_proc_free(g->proc);
	g->proc = NULL;
	g->connected = NULL;
	g->pos = g->len = 0;
}

/* Keeps the reply bounded and free of anything a terminal could act on. */
static cgtp_err emit(struct call *c, char ch)
{
	unsigned char u = (unsigned char)ch;

	if (c->out->len >= MAX_OUTPUT) {
		c->truncated = 1;
		return CGTP_OK;
	}
	if ((u < 0x20 && ch != '\n' && ch != '\t') || u >= 0x7F)
		ch = '?';
	return cgtp_buf_append(c->out, &ch, 1);
}

static cgtp_err emit_line(struct call *c, const char *s)
{
	cgtp_err err = CGTP_OK;

	while (err == CGTP_OK && *s)
		err = emit(c, *s++);
	return err == CGTP_OK ? emit(c, '\n') : err;
}

/* The quoted C string of an MI stream record. */
static cgtp_err emit_stream(struct call *c, const char *s)
{
	cgtp_err err = CGTP_OK;

	if (*s == '"')
		s++;
	while (err == CGTP_OK && *s && *s != '"') {
		char ch = *s++;

		if (ch == '\\' && *s) {
			ch = *s++;
			if (ch == 'n') {
				ch = '\n';
			} else if (ch == 't') {
				ch = '\t';
			} else if (ch >= '0' && ch <= '7') {
				int v = ch - '0';

				while (*s >= '0' && *s <= '7')
					v = v * 8 + (*s++ - '0');
				ch = (char)v;
			}
		}
		err = emit(c, ch);
	}
	return err;
}

/*
 * One line of MI output without its newline. Returns CGTP_ERR_IO when GDB is
 * gone; `*timed_out` is set when `deadline` passed first.
 */
static cgtp_err read_line(struct gdb *g, struct call *c, cgtp_buf *line, long long deadline,
                          int *timed_out)
{
	*timed_out = 0;
	for (;;) {
		int eof = 0;
		cgtp_err err;

		while (g->pos < g->len) {
			char ch = g->pending[g->pos++];

			if (ch == '\n')
				return CGTP_OK;
			if (ch != '\r' && line->len < MAX_MI_LINE) {
				err = cgtp_buf_append(line, &ch, 1);
				if (err != CGTP_OK)
					return err;
			}
		}
		if (c->cancelled && c->cancelled(c->cancel_data))
			return CGTP_ERR_CANCELLED;
		if (now_ms() >= deadline) {
			*timed_out = 1;
			return CGTP_OK;
		}
		g->pos = g->len = 0;
		err = cgtp_proc_read(g->proc, g->pending, sizeof g->pending, 50, &g->len, &eof);
		if (err != CGTP_OK || (eof && !g->len))
			return CGTP_ERR_IO;
	}
}

/*
 * Sends one MI command and collects its answer; with `wait_stop`, also waits
 * for the target to stop again. A GDB error sets c->failed. Any other failure
 * ends the session, since the protocol state is then unknown.
 */
static cgtp_err mi(struct gdb *g, struct call *c, const char *command, int wait_stop)
{
	char request[CGTP_SANDBOX_PATH_MAX + 128];
	char token[24];
	cgtp_buf line;
	long long deadline = now_ms() + g->timeout_ms;
	int running = 0;
	int interrupted = 0;
	cgtp_err err = CGTP_OK;
	size_t tlen;

	if (!g->proc)
		return CGTP_ERR_IO;
	snprintf(token, sizeof token, "%lu", ++g->token);
	tlen = strlen(token);
	snprintf(request, sizeof request, "%s%s\n", token, command);
	err = cgtp_proc_write(g->proc, request, strlen(request), 2000, c->cancelled, c->cancel_data);
	cgtp_buf_init(&line);
	while (err == CGTP_OK) {
		int timed_out;
		const char *s;

		cgtp_buf_reset(&line);
		err = read_line(g, c, &line, deadline, &timed_out);
		if (err != CGTP_OK)
			break;
		if (timed_out) {
			if (!running || interrupted) {
				err = CGTP_ERR_IO;
				break;
			}
			interrupted = 1;
			deadline = now_ms() + INTERRUPT_MS;
			err = cgtp_proc_write(g->proc, "-exec-interrupt\n", 16, 2000, NULL, NULL);
			if (err == CGTP_OK)
				err = emit_line(c, "[time limit: interrupting the target]");
			continue;
		}
		s = line.data ? line.data : "";
		if (s[0] == '~' || s[0] == '@') {
			err = emit_stream(c, s + 1);
		} else if (strncmp(s, token, tlen) == 0 && s[tlen] == '^') {
			s += tlen + 1;
			if (strncmp(s, "error", 5) == 0) {
				c->failed = 1;
				err = emit_line(c, s);
				break;
			}
			if (strncmp(s, "running", 7) == 0) {
				running = 1;
			} else {
				const char *rest = strchr(s, ',');

				if (rest)
					err = emit_line(c, rest + 1);
			}
			/* Without ^running nothing resumed, so nothing will stop. */
			if (!wait_stop || !running)
				break;
		} else if (running && strncmp(s, "*stopped", 8) == 0) {
			err = emit_line(c, s + 1);
			break;
		}
	}
	cgtp_buf_free(&line);
	if (err != CGTP_OK)
		session_end(g);
	return err;
}

/* Turns a lost session into a message the model can act on. */
static cgtp_err report(struct call *c, cgtp_err err)
{
	if (err == CGTP_ERR_IO) {
		c->failed = 1;
		return emit_line(c, "GDB stopped answering; the session was closed");
	}
	if (err == CGTP_OK && c->truncated)
		return cgtp_buf_append_str(c->out, "\n(output truncated)");
	return err;
}

static cgtp_err refused(struct call *c, const char *why)
{
	cgtp_err err = cgtp_buf_append_str(c->out, "Refused: ");

	c->failed = 1;
	return err == CGTP_OK ? cgtp_buf_append_str(c->out, why) : err;
}

/*
 * Expressions may read, never write or call. "may-call-functions off" backs
 * this up where the syntax alone cannot tell a cast from a call.
 */
static int expression_ok(const char *s, size_t len)
{
	size_t i;

	if (len == 0 || len > MAX_EXPR)
		return 0;
	for (i = 0; i < len; i++) {
		char c = s[i];
		char next = i + 1 < len ? s[i + 1] : '\0';
		char prev = i > 0 ? s[i - 1] : '\0';

		if (!is_ident(c) && (!c || !strchr(" .->[]()*&+/%<=!|^~?:,@", c)))
			return 0;
		if ((c == '+' && next == '+') || (c == '-' && next == '-') ||
		    (c == '/' && (next == '/' || next == '*')))
			return 0;
		if (c == '=') {
			if (next == '=') {
				if (prev && strchr("+-*/%&|^<>=!:~", prev))
					return 0;
				i++;
			} else if (!(prev == '!' || ((prev == '<' || prev == '>') &&
			                             (i < 2 || s[i - 2] != prev)))) {
				return 0;
			}
		}
		if (c == '(') {
			size_t j = i;

			while (j > 0 && s[j - 1] == ' ')
				j--;
			if (j > 0 && s[j - 1] == ']')
				return 0;
			if (j > 0 && is_ident(s[j - 1]) &&
			    !(j >= 6 && strncmp(s + j - 6, "sizeof", 6) == 0 &&
			      (j == 6 || !is_ident(s[j - 7]))))
				return 0;
		}
	}
	return 1;
}

static int location_ok(const char *s, size_t len)
{
	size_t i;

	if (len == 0 || len > MAX_EXPR || s[0] == '-')
		return 0;
	if (s[0] == '*') {
		if (len < 4 || len > 19 || s[1] != '0' || s[2] != 'x')
			return 0;
		return strspn(s + 3, "0123456789abcdefABCDEF") == len - 3;
	}
	for (i = 0; i < len; i++) {
		if (!is_ident(s[i]) && (!s[i] || !strchr(".:/+~-", s[i])))
			return 0;
	}
	return 1;
}

static const struct target *find_target(const struct gdb *g, const char *name)
{
	size_t i;

	for (i = 0; name && i < g->ntargets; i++) {
		if (strcmp(g->targets[i].name, name) == 0)
			return &g->targets[i];
	}
	return NULL;
}

/* The file named by the model, resolved below the root and safe to quote. */
static int root_file(const struct gdb *g, const char *name, char *resolved)
{
	char path[CGTP_SANDBOX_PATH_MAX];
	int n;
	size_t i;

	if (!g->root[0] || !name || !name[0])
		return 0;
	if (name[0] == '/')
		n = snprintf(path, sizeof path, "%s", name);
	else
		n = snprintf(path, sizeof path, "%s/%s", g->root, name);
	if (n < 0 || (size_t)n >= sizeof path ||
	    !cgtp_sandbox_file_under(g->root, path, resolved, CGTP_SANDBOX_PATH_MAX))
		return 0;
	for (i = 0; resolved[i]; i++) {
		unsigned char u = (unsigned char)resolved[i];

		if (u < 0x20 || u == '"' || u == '\\')
			return 0;
	}
	return 1;
}

struct start {
	const struct target *target;
	char program[CGTP_SANDBOX_PATH_MAX];
	char core[CGTP_SANDBOX_PATH_MAX];
};

/* Returns NULL when gdb_start may proceed, else the reason. */
static const char *plan_start(const struct gdb *g, const cgtp_json *in, struct start *s)
{
	const cgtp_json *program = cgtp_json_get(in, "program");
	const cgtp_json *core = cgtp_json_get(in, "core");
	const cgtp_json *target = cgtp_json_get(in, "target");

	memset(s, 0, sizeof *s);
	if (!program && !core && !target)
		return "give a program, a core dump or a target";
	if (core && target)
		return "a core dump and a target exclude each other";
	if (program && !root_file(g, cgtp_json_string(program, NULL), s->program))
		return "program must be a file below gdb.root";
	/* GDB takes this one argument verbatim, so it cannot be quoted. */
	if (core && (!root_file(g, cgtp_json_string(core, NULL), s->core) || strchr(s->core, ' ')))
		return "core must be a file below gdb.root, without spaces in its path";
	if (target) {
		s->target = find_target(g, cgtp_json_string(target, NULL));
		if (!s->target)
			return "unknown target";
	}
	return NULL;
}

static const char *exec_command(const char *tool)
{
	if (strcmp(tool, "gdb_continue") == 0)
		return "-exec-continue";
	if (strcmp(tool, "gdb_step") == 0)
		return "-exec-step";
	if (strcmp(tool, "gdb_next") == 0)
		return "-exec-next";
	return NULL;
}

static cgtp_err gdb_preview(void *self, const char *name, const char *input, char **text)
{
	struct gdb *g = self;
	struct start s;
	cgtp_json *in = NULL;
	char line[CGTP_SANDBOX_PATH_MAX + 512];

	*text = NULL;
	line[0] = '\0';
	if (exec_command(name)) {
		if (g->proc && g->connected)
			snprintf(line, sizeof line, "Run code on target '%s' (%s): %s", g->connected->name,
			         g->connected->address, name + 4);
	} else if (strcmp(name, "gdb_start") == 0 &&
	           cgtp_json_parse(input, strlen(input), &in) == CGTP_OK) {
		if (plan_start(g, in, &s) == NULL && s.target)
			snprintf(line, sizeof line, "Connect GDB to target '%s' (%s)%s%s", s.target->name,
			         s.target->address, s.program[0] ? " with symbols from\n" : "", s.program);
		cgtp_json_free(in);
	}
	/* Without a preview call() refuses, so nothing happens unapproved. */
	if (!line[0])
		return CGTP_OK;
	*text = malloc(strlen(line) + 1);
	if (!*text)
		return CGTP_ERR_NOMEM;
	strcpy(*text, line);
	return CGTP_OK;
}

static cgtp_err spawn(struct gdb *g, struct call *c)
{
	static const char *const options[] = {
		"--interpreter=mi3", "-q", "-nx", "-nh",
		"-iex", "set auto-load off",
		"-iex", "set debuginfod enabled off",
		"-iex", "set history save off"
	};
	/* Sent as commands so that a GDB without them is refused. */
	static const char *const required[] = {
		"-gdb-set confirm off", "-gdb-set auto-load off", "-gdb-set may-call-functions off"
	};
	const char *argv[sizeof options / sizeof options[0] + 2];
	char program[CGTP_SANDBOX_PATH_MAX];
	char reason[256];
	cgtp_spawn_options o = { 0 };
	cgtp_err err = CGTP_OK;
	size_t i;

	if (cgtp_sandbox_trusted_program(g->program, program, sizeof program, reason, sizeof reason) !=
	    CGTP_OK)
		return refused(c, reason);
	argv[0] = program;
	for (i = 0; i < sizeof options / sizeof options[0]; i++)
		argv[i + 1] = options[i];
	argv[i + 1] = NULL;
	o.argv = argv;
	o.env_keep = env_keep;
	if (cgtp_proc_spawn(&o, &g->proc) != CGTP_OK) {
		g->proc = NULL;
		c->failed = 1;
		return emit_line(c, "Could not run GDB");
	}
	for (i = 0; err == CGTP_OK && !c->failed && i < sizeof required / sizeof required[0]; i++)
		err = mi(g, c, required[i], 0);
	return err;
}

static cgtp_err start_session(struct gdb *g, struct call *c, const cgtp_json *in)
{
	struct start s;
	char command[CGTP_SANDBOX_PATH_MAX + 64];
	const char *why = plan_start(g, in, &s);
	cgtp_err err;

	if (why)
		return refused(c, why);
	session_end(g);
	err = spawn(g, c);
	if (err == CGTP_OK && !c->failed && s.program[0]) {
		snprintf(command, sizeof command, "-file-exec-and-symbols \"%s\"", s.program);
		err = mi(g, c, command, 0);
	}
	if (err == CGTP_OK && !c->failed && s.core[0]) {
		snprintf(command, sizeof command, "-target-select core %s", s.core);
		err = mi(g, c, command, 0);
	}
	if (err == CGTP_OK && !c->failed && s.target) {
		/* Async, so that a running target can be interrupted. */
		err = mi(g, c, "-gdb-set mi-async on", 0);
		if (err == CGTP_OK && !c->failed) {
			snprintf(command, sizeof command, "-target-select remote %s", s.target->address);
			err = mi(g, c, command, 0);
		}
		if (err == CGTP_OK && !c->failed)
			g->connected = s.target;
	}
	if (c->failed)
		session_end(g);
	else if (err == CGTP_OK)
		err = emit_line(c, "Session ready");
	return err;
}

static cgtp_err session_call(struct gdb *g, struct call *c, const char *name, const cgtp_json *in)
{
	const char *exec = exec_command(name);
	char command[MAX_EXPR + 64];
	cgtp_err err;

	if (exec) {
		if (!g->connected)
			return refused(c, "nothing can run: start a session with a remote target");
		return mi(g, c, exec, 1);
	}
	if (strcmp(name, "gdb_break") == 0) {
		const cgtp_json *location = cgtp_json_get(in, "location");
		const cgtp_json *del = cgtp_json_get(in, "delete");
		size_t len = 0;
		const char *s = cgtp_json_string(location, &len);

		if (del && !location) {
			double n = cgtp_json_number(del);

			if (!(n >= 1 && n <= 9999))
				return refused(c, "delete needs a breakpoint number");
			snprintf(command, sizeof command, "-break-delete %d", (int)n);
		} else if (!del && s && location_ok(s, len)) {
			snprintf(command, sizeof command, "-break-insert \"%s\"", s);
		} else {
			return refused(c, "give either delete, or a location: function, file:line or *0xADDR");
		}
		return mi(g, c, command, 0);
	}
	if (strcmp(name, "gdb_backtrace") == 0)
		return mi(g, c, "-stack-list-frames 0 31", 0);
	if (strcmp(name, "gdb_locals") == 0) {
		const cgtp_json *frame = cgtp_json_get(in, "frame");
		double n = frame ? cgtp_json_number(frame) : 0;

		if (!(n >= 0 && n <= 255))
			return refused(c, "frame must be 0..255");
		snprintf(command, sizeof command, "-stack-select-frame %d", (int)n);
		err = mi(g, c, command, 0);
		if (err == CGTP_OK && !c->failed)
			err = mi(g, c, "-stack-list-variables --all-values", 0);
		return err;
	}
	if (strcmp(name, "gdb_print") == 0) {
		size_t len = 0;
		const char *s = cgtp_json_string(cgtp_json_get(in, "expression"), &len);

		if (!s || !expression_ok(s, len))
			return refused(c, "only reading expressions: no calls, assignment, ++, --, "
			                  "quotes or $ variables");
		snprintf(command, sizeof command, "-data-evaluate-expression \"%s\"", s);
		return mi(g, c, command, 0);
	}
	return refused(c, "unknown tool");
}

static cgtp_err gdb_call(void *self, const char *name, const char *input, cgtp_cancel_fn cancelled,
                         void *cancel_data, cgtp_buf *out, int *is_error)
{
	struct gdb *g = self;
	struct call c = { 0 };
	cgtp_json *in = NULL;
	cgtp_err err;

	c.cancelled = cancelled;
	c.cancel_data = cancel_data;
	c.out = out;
	*is_error = 1;
	if (cgtp_json_parse(input, strlen(input), &in) != CGTP_OK)
		return refused(&c, "invalid input");
	if (strcmp(name, "gdb_start") == 0) {
		err = start_session(g, &c, in);
	} else if (strcmp(name, "gdb_stop") == 0) {
		session_end(g);
		err = cgtp_buf_append_str(out, "Session closed");
	} else if (!g->proc) {
		err = refused(&c, "no session: call gdb_start first");
	} else {
		err = session_call(g, &c, name, in);
	}
	cgtp_json_free(in);
	err = report(&c, err);
	*is_error = c.failed;
	return err;
}

static const cgtp_tool_def *gdb_prepare(void *self, cgtp_cancel_fn cancelled, void *cancel_data,
                                        cgtp_notice_fn notice, void *notice_data, size_t *count)
{
	struct gdb *g = self;

	(void)cancelled;
	(void)cancel_data;
	(void)notice;
	(void)notice_data;
	*count = NDEFS;
	return g->defs;
}

static void gdb_destroy(cgtp_tool_host *host)
{
	struct gdb *g = (struct gdb *)host;

	if (!g)
		return;
	session_end(g);
	free(g);
}

/* host:port, [v6]:port or a serial device; never GDB's "| command" form. */
static int target_ok(const char *s)
{
	static const char host_chars[] = ".-_";
	const char *colon = strrchr(s, ':');
	size_t len = strlen(s);
	size_t n;
	size_t i;
	long port;

	if (len >= sizeof ((struct target *)0)->address)
		return 0;
	if (strncmp(s, "/dev/", 5) == 0) {
		for (i = 5; i < len; i++) {
			if (!is_alnum(s[i]) && !strchr("/_.:-", s[i]))
				return 0;
		}
		return len > 5 && !strstr(s, "..");
	}
	if (!colon || colon == s || s[0] == '-')
		return 0;
	n = strlen(colon + 1);
	if (n == 0 || n > 5 || strspn(colon + 1, "0123456789") != n)
		return 0;
	port = strtol(colon + 1, NULL, 10);
	if (port < 1 || port > 65535)
		return 0;
	n = (size_t)(colon - s);
	if (s[0] == '[') {
		if (n < 3 || s[n - 1] != ']')
			return 0;
		for (i = 1; i + 1 < n; i++) {
			if (!is_alnum(s[i]) && s[i] != ':')
				return 0;
		}
		return 1;
	}
	for (i = 0; i < n; i++) {
		if (!is_alnum(s[i]) && !strchr(host_chars, s[i]))
			return 0;
	}
	return 1;
}

static int add_target(struct gdb *g, const char *name, const char *address)
{
	struct target *t = &g->targets[g->ntargets];
	size_t i;

	for (i = 0; name[i]; i++) {
		if (!((name[i] >= 'a' && name[i] <= 'z') || (name[i] >= '0' && name[i] <= '9') ||
		      name[i] == '_'))
			return 0;
	}
	if (i == 0 || i >= sizeof t->name || g->ntargets >= MAX_TARGETS || !target_ok(address))
		return 0;
	strcpy(t->name, name);
	strcpy(t->address, address);
	g->ntargets++;
	return 1;
}

static cgtp_err gdb_create(const cgtp_toolset_env *env, cgtp_tool_host **out)
{
	struct gdb *g = calloc(1, sizeof *g);
	const char *program = "/usr/bin/gdb";
	char why[512] = "";
	char reason[256];
	size_t i;

	*out = NULL;
	if (!g)
		return CGTP_ERR_NOMEM;
	g->timeout_ms = (env->timeout_seconds > 0 ? env->timeout_seconds : 30) * 1000;
	for (i = 0; i < env->count && !why[0]; i++) {
		const char *key = env->keys[i];

		if (strcmp(key, "program") == 0) {
			program = env->values[i];
		} else if (strcmp(key, "root") == 0) {
			if (cgtp_sandbox_canonical_dir(env->values[i], g->root, sizeof g->root) != CGTP_OK ||
			    strcmp(g->root, "/") == 0)
				snprintf(why, sizeof why, "gdb.root must be an existing directory other than /");
		} else if (strncmp(key, "target.", 7) == 0) {
			if (!add_target(g, key + 7, env->values[i]))
				snprintf(why, sizeof why, "gdb.%.64s: expected host:port or /dev/NAME, at most %d",
				         key, MAX_TARGETS);
		} else {
			snprintf(why, sizeof why, "unknown setting gdb.%.64s", key);
		}
	}
	if (!why[0] && !g->root[0] && !g->ntargets)
		snprintf(why, sizeof why, "set gdb.root or at least one gdb.target.<name>");
	if (!why[0] && cgtp_sandbox_trusted_program(program, g->program, sizeof g->program, reason,
	                                            sizeof reason) != CGTP_OK)
		snprintf(why, sizeof why, "gdb.program: %s", reason);
	if (why[0]) {
		if (env->errbuf && env->errcap)
			snprintf(env->errbuf, env->errcap, "%s", why);
		gdb_destroy(&g->host);
		return CGTP_ERR_PARSE;
	}
	g->defs[0] = (cgtp_tool_def){ "gdb_start", "Start a GDB session on a program's symbols, a core "
	                              "dump or a configured remote target (the user approves that). "
	                              "Nothing is ever run on this machine.", start_schema };
	g->defs[1] = (cgtp_tool_def){ "gdb_break", "Set or delete a breakpoint.", break_schema };
	g->defs[2] = (cgtp_tool_def){ "gdb_continue", "Resume the remote target until it stops; the "
	                              "user approves.", empty_schema };
	g->defs[3] = (cgtp_tool_def){ "gdb_step", "Step one source line, into calls, on the remote "
	                              "target; the user approves.", empty_schema };
	g->defs[4] = (cgtp_tool_def){ "gdb_next", "Step one source line, over calls, on the remote "
	                              "target; the user approves.", empty_schema };
	g->defs[5] = (cgtp_tool_def){ "gdb_backtrace", "Show the call stack.", empty_schema };
	g->defs[6] = (cgtp_tool_def){ "gdb_locals", "Show the variables of a stack frame.",
	                              locals_schema };
	g->defs[7] = (cgtp_tool_def){ "gdb_print", "Evaluate an expression that only reads: no calls "
	                              "or assignment.", print_schema };
	g->defs[8] = (cgtp_tool_def){ "gdb_stop", "Close the GDB session.", empty_schema };
	g->host.self = g;
	g->host.prepare = gdb_prepare;
	g->host.preview = gdb_preview;
	g->host.call = gdb_call;
	*out = &g->host;
	return CGTP_OK;
}

static const cgtp_toolset_iface gdb_iface = {
	"gdb", gdb_create, gdb_destroy, NULL
};

static const cgtp_module_info gdb_info = {
	CGTP_MODULE_ABI_VERSION,
	CGTP_MODULE_TOOLS,
	"tools_gdb",
	CGTP_TOOLSET_IFACE_VERSION,
	NULL,
	NULL,
	&gdb_iface
};

CGTP_MODULE_ENTRY(&gdb_info)
