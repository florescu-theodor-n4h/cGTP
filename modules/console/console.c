/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Tool module for background processes and their consoles: a UART bridge,
 * a logger, a simulator. The model can only use processes the user
 * registered; it never chooses a program or its arguments.
 *
 *   console.uart0=/opt/hw/uart-bridge uno 115200
 *   console.log=/opt/hw/logger
 *   console.require_isolation=true   (optional: each must run sandboxed)
 *
 * Tools: bg_list, bg_start and bg_stop, console_read, console_write, and
 * pipe, which feeds one process's output into another's input. Starting,
 * writing and piping need the user's approval. A pump thread moves the
 * data; every buffer is bounded and output is sanitised.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <threads.h>

#include "json.h"
#include "module.h"
#include "process.h"
#include "sandbox.h"
#include "toolhost.h"

#define MAX_PROCS 8
#define MAX_ARGS 8
#define RING 65536
#define MAX_LINE 512
#define PUMP_MS 30

struct bg {
	char name[24];
	char program[CGTP_SANDBOX_PATH_MAX];
	char *args[MAX_ARGS + 2]; /* argv, NULL terminated; args[0] is the program */
	char *argline;            /* storage for the arguments */
	cgtp_proc *proc;          /* NULL when not running */
	char ring[RING];
	size_t start, len;        /* ring buffer of recent output */
	int pipe_to;              /* index of the process fed with our output, -1 */
	int last_status;
	int checked;              /* isolation verified after first output */
};

struct console {
	cgtp_tool_host host; /* first member: the host pointer is the module state */
	mtx_t lock;
	thrd_t pump;
	int pump_started;
	int quit;
	int require_isolation;
	struct bg procs[MAX_PROCS];
	size_t nprocs;
	cgtp_tool_def defs[6];
};

static const char *const env_keep[] = { "PATH", "HOME", "LANG", "LC_ALL", "TMPDIR", NULL };

static const char name_schema[] =
	"{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"}},\"required\":[\"name\"]}";
static const char read_schema[] =
	"{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"},"
	"\"max_bytes\":{\"type\":\"integer\"},\"clear\":{\"type\":\"boolean\"}},\"required\":[\"name\"]}";
static const char write_schema[] =
	"{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"},"
	"\"line\":{\"type\":\"string\"}},\"required\":[\"name\",\"line\"]}";
static const char pipe_schema[] =
	"{\"type\":\"object\",\"properties\":{\"from\":{\"type\":\"string\"},"
	"\"to\":{\"type\":\"string\",\"description\":\"empty to disconnect\"}},\"required\":[\"from\"]}";
static const char empty_schema[] = "{\"type\":\"object\",\"properties\":{}}";

static void ring_add(struct bg *b, const char *data, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++) {
		b->ring[(b->start + b->len) % RING] = data[i];
		if (b->len < RING)
			b->len++;
		else
			b->start = (b->start + 1) % RING;
	}
}

static void stop(struct bg *b)
{
	if (!b->proc)
		return;
	cgtp_proc_free(b->proc);
	b->proc = NULL;
	ring_add(b, "\n[stopped]\n", 11);
}

/* Called with the lock held: moves available output, follows pipes. */
static void pump_once(struct console *c)
{
	size_t i;

	for (i = 0; i < c->nprocs; i++) {
		struct bg *b = &c->procs[i];
		char chunk[4096];
		size_t got = 0;
		int eof = 0;

		if (!b->proc)
			continue;
		if (cgtp_proc_read(b->proc, chunk, sizeof chunk, 0, &got, &eof) != CGTP_OK)
			eof = 1;
		if (got && c->require_isolation && !b->checked) {
			b->checked = 1;
			if (!cgtp_proc_isolated(b->proc)) {
				stop(b);
				ring_add(b, "[killed: not isolated]\n", 23);
				continue;
			}
		}
		if (got) {
			ring_add(b, chunk, got);
			if (b->pipe_to >= 0 && c->procs[b->pipe_to].proc)
				cgtp_proc_write(c->procs[b->pipe_to].proc, chunk, got, 100, NULL, NULL);
		}
		if (eof) {
			cgtp_proc_free(b->proc);
			b->proc = NULL;
			ring_add(b, "\n[exited]\n", 10);
		}
	}
}

static int pump_main(void *arg)
{
	struct console *c = arg;
	struct timespec tick = { 0, PUMP_MS * 1000000L };

	for (;;) {
		mtx_lock(&c->lock);
		if (c->quit) {
			mtx_unlock(&c->lock);
			return 0;
		}
		pump_once(c);
		mtx_unlock(&c->lock);
		thrd_sleep(&tick, NULL);
	}
}

static struct bg *find(struct console *c, const char *name)
{
	size_t i;

	for (i = 0; name && i < c->nprocs; i++) {
		if (strcmp(c->procs[i].name, name) == 0)
			return &c->procs[i];
	}
	return NULL;
}

/* Copies up to `max` recent bytes with control characters removed. */
static cgtp_err ring_text(const struct bg *b, size_t max, cgtp_buf *out)
{
	size_t n = b->len < max ? b->len : max;
	size_t first = (b->start + b->len - n) % RING;
	size_t i;
	cgtp_err err = CGTP_OK;

	for (i = 0; err == CGTP_OK && i < n; i++) {
		char ch = b->ring[(first + i) % RING];
		unsigned char u = (unsigned char)ch;

		if (u < 0x20 && ch != '\n' && ch != '\t')
			ch = ' ';
		else if (u == 0x7F)
			ch = ' ';
		err = cgtp_buf_append(out, &ch, 1);
	}
	return err;
}

static int printable(const char *s, size_t len)
{
	size_t i;

	if (len == 0 || len > MAX_LINE)
		return 0;
	for (i = 0; i < len; i++) {
		if ((unsigned char)s[i] < 0x20 || (unsigned char)s[i] >= 0x7F)
			return 0;
	}
	return 1;
}

/* A pipe from `from` to `to` must not lead back to `from`. */
static int makes_cycle(struct console *c, int from, int to)
{
	int steps = 0;

	while (to >= 0 && steps++ <= MAX_PROCS) {
		if (to == from)
			return 1;
		to = c->procs[to].pipe_to;
	}
	return 0;
}

static const cgtp_tool_def *console_prepare(void *self, cgtp_cancel_fn cancelled, void *cancel_data,
                                            cgtp_notice_fn notice, void *notice_data, size_t *count)
{
	struct console *c = self;

	(void)cancelled;
	(void)cancel_data;
	(void)notice;
	(void)notice_data;
	*count = sizeof c->defs / sizeof c->defs[0];
	return c->defs;
}

static void command_line(const struct bg *b, char *out, size_t cap)
{
	size_t used = 0;
	size_t i;

	out[0] = '\0';
	for (i = 0; b->args[i] && used < cap; i++)
		used += (size_t)snprintf(out + used, cap - used, "%s%s", i ? " " : "", b->args[i]);
}

static cgtp_err console_preview(void *self, const char *name, const char *input, char **text)
{
	struct console *c = self;
	cgtp_json *in = NULL;
	struct bg *b;
	struct bg *to;
	char line[CGTP_SANDBOX_PATH_MAX + 1024];
	const char *s;
	size_t len = 0;

	*text = NULL;
	if (strcmp(name, "bg_start") != 0 && strcmp(name, "console_write") != 0 &&
	    strcmp(name, "pipe") != 0)
		return CGTP_OK;
	if (cgtp_json_parse(input, strlen(input), &in) != CGTP_OK)
		return CGTP_OK;
	mtx_lock(&c->lock);
	b = find(c, cgtp_json_string(cgtp_json_get(in, strcmp(name, "pipe") ? "name" : "from"), NULL));
	line[0] = '\0';
	if (b && strcmp(name, "bg_start") == 0) {
		char cmd[CGTP_SANDBOX_PATH_MAX + 512];

		command_line(b, cmd, sizeof cmd);
		snprintf(line, sizeof line, "Start background process '%s':\n\n%s", b->name, cmd);
	} else if (b && strcmp(name, "console_write") == 0 &&
	           (s = cgtp_json_string(cgtp_json_get(in, "line"), &len)) && printable(s, len)) {
		snprintf(line, sizeof line, "Write to the console of '%s':\n\n%s", b->name, s);
	} else if (b && strcmp(name, "pipe") == 0) {
		s = cgtp_json_string(cgtp_json_get(in, "to"), NULL);
		to = find(c, s);
		if (to && to != b)
			snprintf(line, sizeof line, "Feed the output of '%s' into '%s'", b->name, to->name);
	}
	mtx_unlock(&c->lock);
	cgtp_json_free(in);
	/* Without a preview call() refuses, so nothing happens unapproved. */
	if (!line[0])
		return CGTP_OK;
	*text = malloc(strlen(line) + 1);
	if (!*text)
		return CGTP_ERR_NOMEM;
	strcpy(*text, line);
	return CGTP_OK;
}

static cgtp_err start(struct bg *b, cgtp_buf *out, int *is_error)
{
	cgtp_spawn_options o = { 0 };
	char reason[256];
	char resolved[CGTP_SANDBOX_PATH_MAX];
	cgtp_err err;

	if (b->proc)
		return cgtp_buf_append_str(out, "Already running");
	/* The program may have been swapped since start-up. */
	if (cgtp_sandbox_trusted_program(b->program, resolved, sizeof resolved, reason,
	                                 sizeof reason) != CGTP_OK) {
		err = cgtp_buf_append_str(out, "Refused: ");
		return err == CGTP_OK ? cgtp_buf_append_str(out, reason) : err;
	}
	o.program = resolved;
	o.argv = (const char *const *)b->args;
	o.env_keep = env_keep;
	o.merge_stderr = 1;
	err = cgtp_proc_spawn(&o, &b->proc);
	if (err != CGTP_OK) {
		b->proc = NULL;
		return cgtp_buf_append_str(out, "Could not start the process");
	}
	b->checked = 0;
	ring_add(b, "[started]\n", 10);
	*is_error = 0;
	return cgtp_buf_append_str(out, "Started");
}

static cgtp_err console_call(void *self, const char *name, const char *input,
                             cgtp_cancel_fn cancelled, void *cancel_data, cgtp_buf *out,
                             int *is_error)
{
	struct console *c = self;
	cgtp_json *in = NULL;
	struct bg *b;
	cgtp_err err = CGTP_OK;
	size_t i;

	(void)cancelled;
	(void)cancel_data;
	*is_error = 1;
	if (cgtp_json_parse(input, strlen(input), &in) != CGTP_OK)
		return cgtp_buf_append_str(out, "Refused: invalid input");
	mtx_lock(&c->lock);
	b = find(c, cgtp_json_string(cgtp_json_get(in, strcmp(name, "pipe") ? "name" : "from"), NULL));
	if (strcmp(name, "bg_list") == 0) {
		*is_error = 0;
		for (i = 0; err == CGTP_OK && i < c->nprocs; i++) {
			char line[128];

			snprintf(line, sizeof line, "%s: %s%s%s\n", c->procs[i].name,
			         c->procs[i].proc ? "running" : "stopped",
			         c->procs[i].pipe_to >= 0 ? ", piped to " : "",
			         c->procs[i].pipe_to >= 0 ? c->procs[c->procs[i].pipe_to].name : "");
			err = cgtp_buf_append_str(out, line);
		}
	} else if (!b) {
		err = cgtp_buf_append_str(out, "Refused: unknown process (see bg_list)");
	} else if (strcmp(name, "bg_start") == 0) {
		err = start(b, out, is_error);
	} else if (strcmp(name, "bg_stop") == 0) {
		stop(b);
		*is_error = 0;
		err = cgtp_buf_append_str(out, "Stopped");
	} else if (strcmp(name, "console_read") == 0) {
		long max = 4096;
		const cgtp_json *m = cgtp_json_get(in, "max_bytes");

		if (m)
			max = (long)cgtp_json_number(m);
		if (max < 1 || max > 16384) {
			err = cgtp_buf_append_str(out, "Refused: max_bytes must be 1..16384");
		} else {
			pump_once(c);
			*is_error = 0;
			err = ring_text(b, (size_t)max, out);
			if (err == CGTP_OK && out->len == 0)
				err = cgtp_buf_append_str(out, "(no output yet)");
			if (cgtp_json_bool(cgtp_json_get(in, "clear")))
				b->start = b->len = 0;
		}
	} else if (strcmp(name, "console_write") == 0) {
		size_t len = 0;
		const char *line = cgtp_json_string(cgtp_json_get(in, "line"), &len);

		if (!line || !printable(line, len))
			err = cgtp_buf_append_str(out, "Refused: one line of printable ASCII, at most 512");
		else if (!b->proc)
			err = cgtp_buf_append_str(out, "Refused: the process is not running");
		else if (cgtp_proc_write(b->proc, line, len, 1000, NULL, NULL) != CGTP_OK ||
		         cgtp_proc_write(b->proc, "\n", 1, 1000, NULL, NULL) != CGTP_OK)
			err = cgtp_buf_append_str(out, "The process did not accept the input");
		else {
			*is_error = 0;
			err = cgtp_buf_append_str(out, "Written");
		}
	} else if (strcmp(name, "pipe") == 0) {
		const char *to_name = cgtp_json_string(cgtp_json_get(in, "to"), NULL);
		struct bg *to = to_name && *to_name ? find(c, to_name) : NULL;

		if (to_name && *to_name && (!to || to == b ||
		                            makes_cycle(c, (int)(b - c->procs), (int)(to - c->procs)))) {
			err = cgtp_buf_append_str(out, "Refused: unknown target, or the pipe would loop");
		} else {
			b->pipe_to = to ? (int)(to - c->procs) : -1;
			*is_error = 0;
			err = cgtp_buf_append_str(out, to ? "Connected" : "Disconnected");
		}
	} else {
		err = cgtp_buf_append_str(out, "Refused: unknown tool");
	}
	mtx_unlock(&c->lock);
	cgtp_json_free(in);
	return err;
}

static void console_destroy(cgtp_tool_host *host)
{
	struct console *c = (struct console *)host;
	size_t i;

	if (!c)
		return;
	if (c->pump_started) {
		mtx_lock(&c->lock);
		c->quit = 1;
		mtx_unlock(&c->lock);
		thrd_join(c->pump, NULL);
	}
	for (i = 0; i < c->nprocs; i++) {
		stop(&c->procs[i]);
		free(c->procs[i].argline);
	}
	mtx_destroy(&c->lock);
	free(c);
}

/* "/path/prog arg arg" with plain printable arguments. */
static int parse_process(struct bg *b, const char *value, char *why, size_t cap)
{
	char reason[256];
	size_t n = 0;
	char *p;

	b->argline = malloc(strlen(value) + 1);
	if (!b->argline)
		return 0;
	strcpy(b->argline, value);
	for (p = b->argline; *p; p++) {
		if ((unsigned char)*p < 0x20 || (unsigned char)*p >= 0x7F) {
			snprintf(why, cap, "console.%s: only printable ASCII", b->name);
			return 0;
		}
	}
	p = b->argline;
	while (*p && n < MAX_ARGS + 1) {
		while (*p == ' ')
			*p++ = '\0';
		if (!*p)
			break;
		b->args[n++] = p;
		while (*p && *p != ' ')
			p++;
	}
	b->args[n] = NULL;
	if (n == 0 || *p) {
		snprintf(why, cap, "console.%s: a program and at most %d arguments", b->name, MAX_ARGS);
		return 0;
	}
	if (cgtp_sandbox_trusted_program(b->args[0], b->program, sizeof b->program, reason,
	                                 sizeof reason) != CGTP_OK) {
		snprintf(why, cap, "console.%s: %s", b->name, reason);
		return 0;
	}
	return 1;
}

static cgtp_err console_create(const cgtp_toolset_env *env, cgtp_tool_host **out)
{
	struct console *c = calloc(1, sizeof *c);
	char why[512] = "";
	size_t i;

	*out = NULL;
	if (!c)
		return CGTP_ERR_NOMEM;
	if (mtx_init(&c->lock, mtx_plain) != thrd_success) {
		free(c);
		return CGTP_ERR_INTERNAL;
	}
	for (i = 0; i < env->count && !why[0]; i++) {
		const char *key = env->keys[i];
		size_t k;

		if (strcmp(key, "require_isolation") == 0) {
			c->require_isolation = strcmp(env->values[i], "true") == 0;
			continue;
		}
		for (k = 0; key[k] && ((key[k] >= 'a' && key[k] <= 'z') || (key[k] >= '0' && key[k] <= '9') ||
		                       key[k] == '_'); k++)
			;
		if (key[k] || k == 0 || k >= sizeof c->procs[0].name || c->nprocs >= MAX_PROCS) {
			snprintf(why, sizeof why, "console.%s: process names are [a-z0-9_], at most %d",
			         key, MAX_PROCS);
			break;
		}
		strcpy(c->procs[c->nprocs].name, key);
		c->procs[c->nprocs].pipe_to = -1;
		if (!parse_process(&c->procs[c->nprocs], env->values[i], why, sizeof why) && !why[0])
			snprintf(why, sizeof why, "out of memory");
		c->nprocs++;
	}
	if (!why[0] && c->nprocs == 0)
		snprintf(why, sizeof why, "register at least one process as console.<name>=/path/program");
	if (!why[0] && thrd_create(&c->pump, pump_main, c) != thrd_success)
		snprintf(why, sizeof why, "cannot start the pump thread");
	else if (!why[0])
		c->pump_started = 1;
	if (why[0]) {
		if (env->errbuf && env->errcap)
			snprintf(env->errbuf, env->errcap, "%s", why);
		console_destroy(&c->host);
		return CGTP_ERR_PARSE;
	}
	c->defs[0] = (cgtp_tool_def){ "bg_list", "List the registered background processes and pipes.",
	                              empty_schema };
	c->defs[1] = (cgtp_tool_def){ "bg_start", "Start a registered background process; the user "
	                              "approves. Its output is kept for console_read.", name_schema };
	c->defs[2] = (cgtp_tool_def){ "bg_stop", "Stop a background process.", name_schema };
	c->defs[3] = (cgtp_tool_def){ "console_read", "Read the recent output (console) of a process.",
	                              read_schema };
	c->defs[4] = (cgtp_tool_def){ "console_write", "Send one line to a running process, e.g. a UART "
	                              "console; the user approves.", write_schema };
	c->defs[5] = (cgtp_tool_def){ "pipe", "Feed the output of one process into the input of another "
	                              "(empty 'to' disconnects); the user approves.", pipe_schema };
	c->host.self = c;
	c->host.prepare = console_prepare;
	c->host.preview = console_preview;
	c->host.call = console_call;
	*out = &c->host;
	return CGTP_OK;
}

/* "/console" lists, "/console show NAME" prints recent output, "/console stop NAME". */
static cgtp_err console_command(cgtp_tool_host *host, const char *args, cgtp_buf *reply)
{
	struct console *c = (struct console *)host;
	struct bg *b;
	cgtp_err err = CGTP_OK;
	size_t i;

	mtx_lock(&c->lock);
	if (strncmp(args, "show ", 5) == 0 && (b = find(c, args + 5)) != NULL) {
		err = cgtp_buf_append_str(reply, "```\n");
		if (err == CGTP_OK)
			err = ring_text(b, 4096, reply);
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(reply, "\n```");
	} else if (strncmp(args, "stop ", 5) == 0 && (b = find(c, args + 5)) != NULL) {
		stop(b);
		err = cgtp_buf_append_str(reply, "stopped");
	} else {
		for (i = 0; err == CGTP_OK && i < c->nprocs; i++) {
			char line[CGTP_SANDBOX_PATH_MAX + 64];

			snprintf(line, sizeof line, "- %s (%s): %s\n", c->procs[i].name,
			         c->procs[i].proc ? "running" : "stopped", c->procs[i].program);
			err = cgtp_buf_append_str(reply, line);
		}
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(reply, "\n/console show NAME, /console stop NAME");
	}
	mtx_unlock(&c->lock);
	return err;
}

static const cgtp_toolset_iface console_iface = {
	"console", console_create, console_destroy, console_command
};

static const cgtp_module_info console_info = {
	CGTP_MODULE_ABI_VERSION,
	CGTP_MODULE_TOOLS,
	"tools_console",
	CGTP_TOOLSET_IFACE_VERSION,
	NULL,
	NULL,
	&console_iface
};

CGTP_MODULE_ENTRY(&console_info)
