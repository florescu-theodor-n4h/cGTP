/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * A clangd client for /ide mode: diagnostics, definition, references, hover
 * and document symbols of project files. clangd runs on the host because it
 * only parses; so that a project cannot steer it into more than that, it is
 * started without project or user configuration, clang-tidy, a background
 * index (which would also write into the project) or --query-driver (which
 * would run compilers named by compile_commands.json).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <threads.h>
#include <time.h>

#include "expand.h"
#include "module.h"
#include "process.h"
#include "project.h"
#include "sandbox.h"
#include "toolhost.h"

#define DEFAULT_CLANGD "/usr/bin/clangd"
#define DEFAULT_TIMEOUT 60
#define SLICE_MS 100
#define MESSAGE_LIMIT (8u * 1024u * 1024u)
#define DB_LIMIT (8u * 1024u * 1024u)
#define RESULT_LIMIT (48u * 1024u)
#define MAX_DOCS 32
#define MAX_ITEMS 200
#define MAX_UNITS 16
#define MAX_ARGS 1024
#define URI_MAX (CGTP_PROJECT_PATH_MAX * 3 + 16)
/* The ide container mounts the project here, so builds record this path. */
#define CONTAINER_DIR "/work"

struct doc {
	char *path; /* relative to the project */
	unsigned long long hash;
};

struct lsp {
	cgtp_tool_host host;
	mtx_t lock; /* command() may run while the worker is inside call() */
	int on;
	int timeout_ms;
	char program[CGTP_SANDBOX_PATH_MAX]; /* empty: no usable clangd */
	char why[512];
	char project[CGTP_PROJECT_PATH_MAX];
	char db_dir[32]; /* "builddir", "build" or empty */
	cgtp_proc *proc;
	cgtp_buf pending;
	long next_id;
	long version;
	struct doc docs[MAX_DOCS];
	size_t ndocs;
};

/* One call, so every helper can be cancelled and time out. */
struct op {
	struct lsp *l;
	cgtp_cancel_fn cancelled;
	void *cancel_data;
	long long deadline;
};

#define POSITION_SCHEMA \
	"{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}," \
	"\"line\":{\"type\":\"integer\",\"description\":\"1 based\"}," \
	"\"symbol\":{\"type\":\"string\",\"description\":\"identifier on that line\"}," \
	"\"column\":{\"type\":\"integer\",\"description\":\"1 based, instead of symbol\"}}," \
	"\"required\":[\"path\",\"line\"]}"
#define PATH_SCHEMA \
	"{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}}," \
	"\"required\":[\"path\"]}"

static const cgtp_tool_def defs[] = {
	{ "lsp_diagnostics", "Compiler errors and warnings of one C or C++ project file, from "
	  "clangd. Much cheaper than a build.", PATH_SCHEMA },
	{ "lsp_definition", "Where the C or C++ symbol at this place is defined or declared.",
	  POSITION_SCHEMA },
	{ "lsp_references", "Uses of the C or C++ symbol at this place, in the file and in the "
	  "translation units of compile_commands.json that mention it.", POSITION_SCHEMA },
	{ "lsp_hover", "Type, signature and documentation of the symbol at this place.",
	  POSITION_SCHEMA },
	{ "lsp_symbols", "Symbols of one C or C++ file with line numbers.", PATH_SCHEMA }
};

/* ------------------------------------------------------------------ */
/* Text                                                               */
/* ------------------------------------------------------------------ */

static long long now_ms(void)
{
	struct timespec ts;

	if (timespec_get(&ts, TIME_UTC) == 0)
		return 0;
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static char *dup_string(const char *s)
{
	char *d = malloc(strlen(s) + 1);

	if (d)
		strcpy(d, s);
	return d;
}

static int word_char(char c)
{
	return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
	       (unsigned char)c >= 0x80;
}

static unsigned long long hash(const char *s, size_t len)
{
	unsigned long long h = 14695981039346656037ULL;
	size_t i;

	for (i = 0; i < len; i++)
		h = (h ^ (unsigned char)s[i]) * 1099511628211ULL;
	return h;
}

static cgtp_err add(cgtp_buf *b, const char *s)
{
	return cgtp_buf_append_str(b, s);
}

static cgtp_err add_string(cgtp_buf *b, const char *s)
{
	return cgtp_json_write_string(b, s, strlen(s));
}

static cgtp_err add_uri(cgtp_buf *b, const char *path)
{
	static const char hex[] = "0123456789ABCDEF";
	cgtp_err err = add(b, "\"file://");

	for (; err == CGTP_OK && *path; path++) {
		unsigned char c = (unsigned char)*path;

		if (c < 0x80 && (word_char((char)c) || strchr("/.-~", c))) {
			err = cgtp_buf_append(b, path, 1);
		} else {
			char enc[3] = { '%', hex[c >> 4], hex[c & 15] };

			err = cgtp_buf_append(b, enc, 3);
		}
	}
	return err == CGTP_OK ? add(b, "\"") : err;
}

static int hex_digit(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	return c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static int uri_path(const char *uri, char *out, size_t cap)
{
	size_t n = 0;

	if (!uri || strncmp(uri, "file://", 7) != 0)
		return 0;
	for (uri += 7; *uri && n + 1 < cap; uri++) {
		if (*uri == '%' && hex_digit(uri[1]) >= 0 && hex_digit(uri[2]) >= 0) {
			out[n++] = (char)(hex_digit(uri[1]) * 16 + hex_digit(uri[2]));
			uri += 2;
		} else {
			out[n++] = *uri;
		}
	}
	out[n] = '\0';
	return *uri == '\0';
}

/* The name below the project, or NULL. */
static const char *inside(const struct lsp *l, const char *path)
{
	size_t n = strlen(l->project);

	return strncmp(path, l->project, n) == 0 && path[n] == '/' ? path + n + 1 : NULL;
}

/*
 * Free text from clangd: project paths become relative, other absolute paths
 * lose their directories and control characters are dropped.
 */
static cgtp_err add_text(const struct lsp *l, cgtp_buf *out, const char *s, int one_line)
{
	size_t root = strlen(l->project);
	const char *p = s;
	cgtp_err err = CGTP_OK;

	while (err == CGTP_OK && *p && out->len < RESULT_LIMIT) {
		int start = p == s || strchr(" \t\n\"'`(<[{=:", p[-1]) != NULL;

		if (strncmp(p, "file://", 7) == 0) {
			p += 7;
			continue;
		}
		if (strncmp(p, l->project, root) == 0 && p[root] == '/') {
			p += root + 1;
			continue;
		}
		if (start && *p == '/' && (word_char(p[1]) || p[1] == '.')) {
			size_t n = strcspn(p, " \t\n\"'`)>]}:,;");
			size_t slash = n;

			while (slash > 0 && p[slash - 1] != '/')
				slash--;
			if (slash > 1) {
				err = add(out, ".../");
				p += slash;
				continue;
			}
		}
		if ((unsigned char)*p >= 0x20 && *p != 0x7F)
			err = cgtp_buf_append(out, p, 1);
		else if (*p == '\n' || *p == '\t')
			err = add(out, one_line ? " " : *p == '\n' ? "\n" : "\t");
		p++;
	}
	return err;
}

/* ------------------------------------------------------------------ */
/* JSON-RPC with Content-Length framing                               */
/* ------------------------------------------------------------------ */

static void stop_server(struct lsp *l)
{
	while (l->ndocs > 0)
		free(l->docs[--l->ndocs].path);
	cgtp_proc_free(l->proc);
	l->proc = NULL;
	cgtp_buf_free(&l->pending);
}

static cgtp_err send_message(struct op *op, const cgtp_buf *body)
{
	char head[48];
	cgtp_err err;

	snprintf(head, sizeof head, "Content-Length: %zu\r\n\r\n", body->len);
	err = cgtp_proc_write(op->l->proc, head, strlen(head), op->l->timeout_ms, op->cancelled,
	                      op->cancel_data);
	if (err == CGTP_OK)
		err = cgtp_proc_write(op->l->proc, body->data, body->len, op->l->timeout_ms,
		                      op->cancelled, op->cancel_data);
	/* Half a message would garble everything after it. */
	if (err != CGTP_OK)
		stop_server(op->l);
	return err;
}

/* Takes the next whole message out of `pending`, when there is one. */
static cgtp_err take_message(cgtp_buf *pending, cgtp_json **out)
{
	static const char field[] = "Content-Length:";
	const char *body;
	unsigned long len;
	size_t head;
	cgtp_err err;

	*out = NULL;
	if (!pending->len)
		return CGTP_OK;
	body = strstr(pending->data, "\r\n\r\n");
	if (!body)
		return pending->len > 4096 ? CGTP_ERR_PROTOCOL : CGTP_OK;
	head = (size_t)(body - pending->data) + 4;
	body = strstr(pending->data, field);
	if (!body || body >= pending->data + head)
		return CGTP_ERR_PROTOCOL;
	len = strtoul(body + sizeof field - 1, NULL, 10);
	if (len > MESSAGE_LIMIT)
		return CGTP_ERR_PROTOCOL;
	if (pending->len - head < len)
		return CGTP_OK;
	err = cgtp_json_parse(pending->data + head, len, out);
	pending->len -= head + len;
	memmove(pending->data, pending->data + head + len, pending->len);
	pending->data[pending->len] = '\0';
	return err;
}

static cgtp_err next_message(struct op *op, cgtp_json **out)
{
	struct lsp *l = op->l;

	for (;;) {
		char chunk[8192];
		size_t got = 0;
		int eof = 0;
		cgtp_err err = take_message(&l->pending, out);

		if (err == CGTP_OK && *out)
			return CGTP_OK;
		if (err == CGTP_OK) {
			if (op->cancelled && op->cancelled(op->cancel_data))
				return CGTP_ERR_CANCELLED;
			if (now_ms() >= op->deadline)
				return CGTP_ERR_IO;
			err = cgtp_proc_read(l->proc, chunk, sizeof chunk, SLICE_MS, &got, &eof);
		}
		if (err == CGTP_OK && eof)
			err = CGTP_ERR_IO;
		if (err == CGTP_OK && got)
			err = cgtp_buf_append(&l->pending, chunk, got);
		if (err != CGTP_OK) {
			stop_server(l);
			return err;
		}
	}
}

static cgtp_err notify(struct op *op, const char *method, const char *params)
{
	cgtp_buf msg;
	cgtp_err err;

	cgtp_buf_init(&msg);
	err = add(&msg, "{\"jsonrpc\":\"2.0\",\"method\":");
	if (err == CGTP_OK)
		err = add_string(&msg, method);
	if (err == CGTP_OK)
		err = add(&msg, ",\"params\":");
	if (err == CGTP_OK)
		err = add(&msg, params);
	if (err == CGTP_OK)
		err = add(&msg, "}");
	if (err == CGTP_OK)
		err = send_message(op, &msg);
	cgtp_buf_free(&msg);
	return err;
}

/* We offer clangd no client features. */
static cgtp_err refuse_request(struct op *op, const cgtp_json *id)
{
	cgtp_buf msg;
	cgtp_err err;

	cgtp_buf_init(&msg);
	err = add(&msg, "{\"jsonrpc\":\"2.0\",\"id\":");
	if (err == CGTP_OK)
		err = cgtp_json_write(&msg, id);
	if (err == CGTP_OK)
		err = add(&msg, ",\"error\":{\"code\":-32601,\"message\":\"unsupported\"}}");
	if (err == CGTP_OK)
		err = send_message(op, &msg);
	cgtp_buf_free(&msg);
	return err;
}

/*
 * Waits for the response to `id`, or, with `id` zero, for the diagnostics of
 * `path` at `version`. `*root` owns the message.
 */
static cgtp_err wait_for(struct op *op, long id, const char *path, long version, cgtp_json **root)
{
	*root = NULL;
	for (;;) {
		cgtp_json *in = NULL;
		const cgtp_json *in_id;
		const char *method;
		cgtp_err err = next_message(op, &in);

		if (err != CGTP_OK)
			return err;
		in_id = cgtp_json_get(in, "id");
		method = cgtp_json_string(cgtp_json_get(in, "method"), NULL);
		if (method && in_id) {
			err = refuse_request(op, in_id);
		} else if (method && !id && strcmp(method, "textDocument/publishDiagnostics") == 0) {
			const cgtp_json *params = cgtp_json_get(in, "params");
			char got[CGTP_PROJECT_PATH_MAX];

			if (cgtp_json_number(cgtp_json_get(params, "version")) == (double)version &&
			    uri_path(cgtp_json_string(cgtp_json_get(params, "uri"), NULL), got, sizeof got) &&
			    strcmp(got, path) == 0) {
				*root = in;
				return CGTP_OK;
			}
		} else if (!method && id && in_id && cgtp_json_number(in_id) == (double)id) {
			*root = in;
			return CGTP_OK;
		}
		cgtp_json_free(in);
		if (err != CGTP_OK)
			return err;
	}
}

/* `*root` owns the response, `*result` points into it. */
static cgtp_err request(struct op *op, const char *method, const char *params, cgtp_json **root,
                        const cgtp_json **result)
{
	cgtp_buf msg;
	char head[64];
	long id = ++op->l->next_id;
	cgtp_err err;

	*root = NULL;
	*result = NULL;
	cgtp_buf_init(&msg);
	snprintf(head, sizeof head, "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"method\":", id);
	err = add(&msg, head);
	if (err == CGTP_OK)
		err = add_string(&msg, method);
	if (err == CGTP_OK)
		err = add(&msg, ",\"params\":");
	if (err == CGTP_OK)
		err = add(&msg, params);
	if (err == CGTP_OK)
		err = add(&msg, "}");
	if (err == CGTP_OK)
		err = send_message(op, &msg);
	cgtp_buf_free(&msg);
	if (err == CGTP_OK)
		err = wait_for(op, id, NULL, 0, root);
	if (err == CGTP_OK) {
		*result = cgtp_json_get(*root, "result");
		if (!*result) {
			cgtp_json_free(*root);
			*root = NULL;
			err = CGTP_ERR_PROTOCOL;
		}
	}
	return err;
}

/* ------------------------------------------------------------------ */
/* compile_commands.json                                              */
/* ------------------------------------------------------------------ */

static const char *find_db(const struct lsp *l)
{
	static const char *const dirs[] = { "builddir", "build" };
	size_t i;

	for (i = 0; i < sizeof dirs / sizeof dirs[0]; i++) {
		char path[CGTP_PROJECT_PATH_MAX + 64];
		char resolved[CGTP_PROJECT_PATH_MAX];

		snprintf(path, sizeof path, "%s/%s/compile_commands.json", l->project, dirs[i]);
		if (cgtp_sandbox_file_under(l->project, path, resolved, sizeof resolved))
			return dirs[i];
	}
	return "";
}

static cgtp_json *load_db(const struct lsp *l)
{
	char path[CGTP_PROJECT_PATH_MAX + 64];
	char resolved[CGTP_PROJECT_PATH_MAX];
	char *data = NULL;
	size_t len = 0;
	cgtp_json *db = NULL;

	if (!l->db_dir[0])
		return NULL;
	snprintf(path, sizeof path, "%s/%s/compile_commands.json", l->project, l->db_dir);
	if (!cgtp_sandbox_file_under(l->project, path, resolved, sizeof resolved) ||
	    cgtp_expand_read_file(resolved, DB_LIMIT, &data, &len) != CGTP_OK)
		return NULL;
	if (cgtp_json_parse(data, len, &db) != CGTP_OK)
		db = NULL;
	free(data);
	return db;
}

/* Replaces the container's mount point by the project directory. */
static cgtp_err to_host(const struct lsp *l, const char *s, cgtp_buf *out)
{
	size_t n = strlen(CONTAINER_DIR);
	const char *p;
	cgtp_err err = CGTP_OK;

	cgtp_buf_reset(out);
	err = add(out, "");
	for (p = s; err == CGTP_OK && *p;) {
		if (strncmp(p, CONTAINER_DIR, n) == 0 && (p[n] == '/' || !p[n]) &&
		    (p == s || (p - s >= 2 && p[-2] == '-') || p[-1] == '=')) {
			err = add(out, l->project);
			p += n;
		} else {
			err = cgtp_buf_append(out, p++, 1);
		}
	}
	return err;
}

/* The absolute file of an entry, "." and ".." resolved by name. */
static int entry_file(const struct lsp *l, const cgtp_json *entry, char *out, size_t cap)
{
	const char *dir = cgtp_json_string(cgtp_json_get(entry, "directory"), NULL);
	const char *file = cgtp_json_string(cgtp_json_get(entry, "file"), NULL);
	char joined[CGTP_PROJECT_PATH_MAX * 2];
	cgtp_buf host;
	const char *p;
	size_t n = 0;
	int ok = 0;

	if (!dir || !file)
		return 0;
	if (file[0] == '/')
		snprintf(joined, sizeof joined, "%s", file);
	else
		snprintf(joined, sizeof joined, "%s/%s", dir, file);
	cgtp_buf_init(&host);
	if (to_host(l, joined, &host) == CGTP_OK) {
		for (p = host.data; *p;) {
			size_t m;

			p += strspn(p, "/");
			m = strcspn(p, "/");
			if (m == 2 && strncmp(p, "..", 2) == 0) {
				while (n > 0 && out[--n] != '/')
					;
			} else if (m > 0 && !(m == 1 && *p == '.')) {
				if (n + m + 2 > cap)
					break;
				out[n++] = '/';
				memcpy(out + n, p, m);
				n += m;
			}
			p += m;
		}
		out[n] = '\0';
		ok = *p == '\0' && n > 0;
	}
	cgtp_buf_free(&host);
	return ok;
}

/* Splits a database "command" as a POSIX shell would quote it. Modifies `s`. */
static size_t split_command(char *s, char **argv, size_t cap)
{
	size_t argc = 0;
	char *r = s;
	char *w = s;

	while (argc < cap) {
		char quote = 0;

		while (*r == ' ' || *r == '\t' || *r == '\n')
			r++;
		if (!*r)
			break;
		argv[argc++] = w;
		while (*r && (quote || (*r != ' ' && *r != '\t' && *r != '\n'))) {
			if (quote && *r == quote) {
				quote = 0;
				r++;
			} else if (!quote && (*r == '\'' || *r == '"')) {
				quote = *r++;
			} else if (*r == '\\' && quote != '\'' && r[1]) {
				r++;
				*w++ = *r++;
			} else {
				*w++ = *r++;
			}
		}
		if (*r)
			r++;
		*w++ = '\0';
	}
	return argc;
}

/* A database written inside the container is useless on the host, so the
 * entry of `full` is handed to clangd with the paths translated. */
static cgtp_err send_translation(struct op *op, const char *full)
{
	cgtp_json *db = load_db(op->l);
	const cgtp_json *entry = NULL;
	const char *dir = NULL;
	char file[CGTP_PROJECT_PATH_MAX];
	char *command = NULL;
	char **argv = NULL;
	const char *text;
	const cgtp_json *list;
	cgtp_buf msg;
	cgtp_buf word;
	size_t argc = 0;
	size_t i;
	cgtp_err err = CGTP_OK;

	cgtp_buf_init(&msg);
	cgtp_buf_init(&word);
	for (i = 0; i < cgtp_json_size(db); i++) {
		const cgtp_json *e = cgtp_json_at(db, i);
		const char *d = cgtp_json_string(cgtp_json_get(e, "directory"), NULL);

		if (d && strncmp(d, CONTAINER_DIR, strlen(CONTAINER_DIR)) == 0 &&
		    (d[strlen(CONTAINER_DIR)] == '/' || !d[strlen(CONTAINER_DIR)]) &&
		    entry_file(op->l, e, file, sizeof file) && strcmp(file, full) == 0) {
			entry = e;
			dir = d;
			break;
		}
	}
	if (!entry)
		goto out;
	argv = calloc(MAX_ARGS, sizeof *argv);
	if (!argv) {
		err = CGTP_ERR_NOMEM;
		goto out;
	}
	text = cgtp_json_string(cgtp_json_get(entry, "command"), NULL);
	list = cgtp_json_get(entry, "arguments");
	if (text) {
		command = dup_string(text);
		if (!command) {
			err = CGTP_ERR_NOMEM;
			goto out;
		}
		argc = split_command(command, argv, MAX_ARGS);
	} else {
		for (i = 0; i < cgtp_json_size(list) && argc < MAX_ARGS; i++) {
			const char *a = cgtp_json_string(cgtp_json_at(list, i), NULL);

			if (a)
				argv[argc++] = (char *)a;
		}
	}
	err = add(&msg, "{\"settings\":{\"compilationDatabaseChanges\":{");
	if (err == CGTP_OK)
		err = add_string(&msg, full);
	if (err == CGTP_OK)
		err = add(&msg, ":{\"workingDirectory\":");
	if (err == CGTP_OK)
		err = to_host(op->l, dir, &word);
	if (err == CGTP_OK)
		err = add_string(&msg, word.data);
	if (err == CGTP_OK)
		err = add(&msg, ",\"compilationCommand\":[");
	for (i = 0; err == CGTP_OK && i < argc; i++) {
		err = to_host(op->l, argv[i], &word);
		if (err == CGTP_OK && i)
			err = add(&msg, ",");
		if (err == CGTP_OK)
			err = add_string(&msg, word.data);
	}
	if (err == CGTP_OK)
		err = add(&msg, "]}}}}");
	if (err == CGTP_OK)
		err = notify(op, "workspace/didChangeConfiguration", msg.data);
out:
	free(argv);
	free(command);
	cgtp_buf_free(&msg);
	cgtp_buf_free(&word);
	cgtp_json_free(db);
	return err;
}

/* ------------------------------------------------------------------ */
/* Server and documents                                               */
/* ------------------------------------------------------------------ */

static cgtp_err start_server(struct op *op)
{
	static const char *const keep[] = { "PATH", "HOME", "LANG", "LC_ALL", NULL };
	struct lsp *l = op->l;
	char db[CGTP_PROJECT_PATH_MAX + 64];
	const char *argv[10];
	cgtp_spawn_options o = { 0 };
	const char *dir = find_db(l);
	cgtp_json *root = NULL;
	const cgtp_json *result = NULL;
	cgtp_buf msg;
	size_t n = 0;
	cgtp_err err;

	/* A build set up after the start changes where the database is. */
	if (l->proc && strcmp(dir, l->db_dir) != 0)
		stop_server(l);
	if (l->proc)
		return CGTP_OK;
	snprintf(l->db_dir, sizeof l->db_dir, "%s", dir);
	snprintf(db, sizeof db, "--compile-commands-dir=%s%s%s", l->project, dir[0] ? "/" : "", dir);
	argv[n++] = l->program;
	argv[n++] = "--background-index=false";
	argv[n++] = "--clang-tidy=false";
	argv[n++] = "--enable-config=false";
	argv[n++] = "--header-insertion=never";
	argv[n++] = "--pch-storage=memory";
	argv[n++] = "--log=error";
	argv[n++] = db;
	argv[n] = NULL;
	o.argv = argv;
	o.env_keep = keep;
	err = cgtp_proc_spawn(&o, &l->proc);
	if (err != CGTP_OK)
		return err;

	cgtp_buf_init(&msg);
	err = add(&msg, "{\"processId\":null,\"rootUri\":");
	if (err == CGTP_OK)
		err = add_uri(&msg, l->project);
	if (err == CGTP_OK)
		err = add(&msg, ",\"offsetEncoding\":[\"utf-8\"],\"capabilities\":{"
		          "\"general\":{\"positionEncodings\":[\"utf-8\"]},"
		          "\"offsetEncoding\":[\"utf-8\"],\"textDocument\":{"
		          "\"hover\":{\"contentFormat\":[\"plaintext\"]},"
		          "\"publishDiagnostics\":{\"versionSupport\":true},"
		          "\"documentSymbol\":{\"hierarchicalDocumentSymbolSupport\":true}}}}");
	if (err == CGTP_OK)
		err = request(op, "initialize", msg.data, &root, &result);
	cgtp_json_free(root);
	cgtp_buf_free(&msg);
	if (err == CGTP_OK)
		err = notify(op, "initialized", "{}");
	if (err != CGTP_OK)
		stop_server(l);
	return err;
}

static int c_family(const char *path)
{
	static const char *const ext[] = {
		".c", ".h", ".cc", ".cpp", ".cxx", ".hh", ".hpp", ".hxx", ".inl", ".ipp", ".m", ".mm"
	};
	const char *dot = strrchr(path, '.');
	size_t i;

	for (i = 0; dot && i < sizeof ext / sizeof ext[0]; i++) {
		if (strcmp(dot, ext[i]) == 0)
			return 1;
	}
	return 0;
}

static cgtp_err close_doc(struct op *op, size_t i)
{
	struct lsp *l = op->l;
	char full[CGTP_PROJECT_PATH_MAX * 2];
	cgtp_buf msg;
	cgtp_err err;

	snprintf(full, sizeof full, "%s/%s", l->project, l->docs[i].path);
	free(l->docs[i].path);
	l->docs[i] = l->docs[--l->ndocs];
	cgtp_buf_init(&msg);
	err = add(&msg, "{\"textDocument\":{\"uri\":");
	if (err == CGTP_OK)
		err = add_uri(&msg, full);
	if (err == CGTP_OK)
		err = add(&msg, "}}");
	if (err == CGTP_OK)
		err = notify(op, "textDocument/didClose", msg.data);
	cgtp_buf_free(&msg);
	return err;
}

/*
 * Makes clangd hold the current content of `path`. With `diagnostics`, the
 * file is always opened afresh (so changed headers count) and they are
 * returned.
 */
static cgtp_err open_doc(struct op *op, const char *path, const char *text, size_t len,
                         cgtp_json **diagnostics)
{
	struct lsp *l = op->l;
	const char *dot = strrchr(path, '.');
	char full[CGTP_PROJECT_PATH_MAX * 2];
	char version[64];
	unsigned long long h = hash(text, len);
	cgtp_buf msg;
	size_t i;
	cgtp_err err = CGTP_OK;

	for (i = 0; i < l->ndocs && strcmp(l->docs[i].path, path) != 0; i++)
		;
	if (i < l->ndocs) {
		if (l->docs[i].hash == h && !diagnostics)
			return CGTP_OK;
		err = close_doc(op, i);
	} else if (l->ndocs == MAX_DOCS) {
		err = close_doc(op, 0);
	}
	if (err != CGTP_OK)
		return err;
	snprintf(full, sizeof full, "%s/%s", l->project, path);
	err = send_translation(op, full);
	if (err != CGTP_OK)
		return err;
	l->docs[l->ndocs].path = dup_string(path);
	if (!l->docs[l->ndocs].path)
		return CGTP_ERR_NOMEM;
	l->docs[l->ndocs++].hash = h;

	cgtp_buf_init(&msg);
	err = add(&msg, "{\"textDocument\":{\"uri\":");
	if (err == CGTP_OK)
		err = add_uri(&msg, full);
	snprintf(version, sizeof version, ",\"version\":%ld,\"languageId\":\"%s\",\"text\":",
	         ++l->version, dot && strcmp(dot, ".c") == 0 ? "c" : "cpp");
	if (err == CGTP_OK)
		err = add(&msg, version);
	if (err == CGTP_OK)
		err = cgtp_json_write_string(&msg, text, len);
	if (err == CGTP_OK)
		err = add(&msg, "}}");
	if (err == CGTP_OK)
		err = notify(op, "textDocument/didOpen", msg.data);
	cgtp_buf_free(&msg);
	if (err == CGTP_OK && diagnostics)
		err = wait_for(op, 0, full, l->version, diagnostics);
	return err;
}

/* ------------------------------------------------------------------ */
/* Results                                                            */
/* ------------------------------------------------------------------ */

static long line_of(const cgtp_json *range, const char *member)
{
	const cgtp_json *start = cgtp_json_get(range, "start");

	return (long)cgtp_json_number(cgtp_json_get(start, member));
}

/* Project locations come with their source line, others stay bare. */
static cgtp_err add_location(const struct lsp *l, cgtp_buf *out, const cgtp_json *location)
{
	const cgtp_json *range = cgtp_json_get(location, "range");
	char path[CGTP_PROJECT_PATH_MAX];
	char tail[64];
	char reason[256];
	const char *name;
	char *data = NULL;
	size_t len = 0;
	long line = line_of(range, "line");
	cgtp_err err;

	if (!uri_path(cgtp_json_string(cgtp_json_get(location, "uri"), NULL), path, sizeof path))
		return CGTP_OK;
	name = inside(l, path);
	err = add(out, name ? name : path);
	snprintf(tail, sizeof tail, ":%ld:%ld", line + 1, line_of(range, "character") + 1);
	if (err == CGTP_OK)
		err = add(out, tail);
	if (err == CGTP_OK && name &&
	    cgtp_project_read(l->project, name, &data, &len, reason, sizeof reason) == CGTP_OK) {
		const char *s = data;
		long i;

		for (i = 0; s && i < line; i++) {
			s = strchr(s, '\n');
			if (s)
				s++;
		}
		if (s) {
			size_t n = strcspn(s, "\r\n");
			char shown[201];

			while (n > 0 && (*s == ' ' || *s == '\t')) {
				s++;
				n--;
			}
			if (n > 200)
				n = 200;
			memcpy(shown, s, n);
			shown[n] = '\0';
			err = add(out, ": ");
			if (err == CGTP_OK)
				err = add_text(l, out, shown, 1);
		}
	}
	free(data);
	return err == CGTP_OK ? add(out, "\n") : err;
}

static cgtp_err add_locations(const struct lsp *l, cgtp_buf *out, const cgtp_json *result)
{
	size_t i;
	cgtp_err err = CGTP_OK;

	if (cgtp_json_typeof(result) == CGTP_JSON_OBJECT)
		return add_location(l, out, result);
	for (i = 0; err == CGTP_OK && i < cgtp_json_size(result); i++) {
		if (i == MAX_ITEMS || out->len >= RESULT_LIMIT)
			return add(out, "[more results cut off]\n");
		err = add_location(l, out, cgtp_json_at(result, i));
	}
	return err;
}

static cgtp_err add_diagnostics(const struct lsp *l, cgtp_buf *out, const char *path,
                                const cgtp_json *message)
{
	static const char *const severity[] = { "error", "error", "warning", "info", "hint" };
	const cgtp_json *list = cgtp_json_get(cgtp_json_get(message, "params"), "diagnostics");
	size_t i;
	cgtp_err err = CGTP_OK;

	for (i = 0; err == CGTP_OK && i < cgtp_json_size(list); i++) {
		const cgtp_json *d = cgtp_json_at(list, i);
		const cgtp_json *range = cgtp_json_get(d, "range");
		const char *text = cgtp_json_string(cgtp_json_get(d, "message"), NULL);
		const char *code = cgtp_json_string(cgtp_json_get(d, "code"), NULL);
		int s = (int)cgtp_json_number(cgtp_json_get(d, "severity"));
		char head[96];

		if (i == MAX_ITEMS || out->len >= RESULT_LIMIT)
			return add(out, "[more diagnostics cut off]\n");
		snprintf(head, sizeof head, ":%ld:%ld: %s: ", line_of(range, "line") + 1,
		         line_of(range, "character") + 1, severity[s >= 0 && s <= 4 ? s : 0]);
		err = add(out, path);
		if (err == CGTP_OK)
			err = add(out, head);
		if (err == CGTP_OK)
			err = add_text(l, out, text ? text : "", 1);
		if (err == CGTP_OK && code) {
			err = add(out, " [");
			if (err == CGTP_OK)
				err = add_text(l, out, code, 1);
			if (err == CGTP_OK)
				err = add(out, "]");
		}
		if (err == CGTP_OK)
			err = add(out, "\n");
	}
	if (err == CGTP_OK && !out->len)
		err = add(out, "No errors or warnings.");
	return err;
}

static cgtp_err add_symbols(const struct lsp *l, cgtp_buf *out, const cgtp_json *list, int depth)
{
	static const char *const kinds[] = {
		"symbol", "file", "module", "namespace", "package", "class", "method", "property",
		"field", "constructor", "enum", "interface", "function", "variable", "constant",
		"string", "number", "boolean", "array", "object", "key", "null", "enumerator",
		"struct", "event", "operator", "type parameter"
	};
	size_t i;
	cgtp_err err = CGTP_OK;

	for (i = 0; err == CGTP_OK && i < cgtp_json_size(list) && out->len < RESULT_LIMIT; i++) {
		const cgtp_json *s = cgtp_json_at(list, i);
		const cgtp_json *range = cgtp_json_get(s, "selectionRange");
		const char *name = cgtp_json_string(cgtp_json_get(s, "name"), NULL);
		const char *detail = cgtp_json_string(cgtp_json_get(s, "detail"), NULL);
		int k = (int)cgtp_json_number(cgtp_json_get(s, "kind"));
		char head[96];

		if (!range)
			range = cgtp_json_get(cgtp_json_get(s, "location"), "range");
		snprintf(head, sizeof head, "%*s%ld: %s ", depth < 8 ? depth * 2 : 16, "",
		         line_of(range, "line") + 1,
		         kinds[k > 0 && k < (int)(sizeof kinds / sizeof kinds[0]) ? k : 0]);
		err = add(out, head);
		if (err == CGTP_OK)
			err = add_text(l, out, name ? name : "?", 1);
		if (err == CGTP_OK && detail && *detail) {
			err = add(out, "  ");
			if (err == CGTP_OK)
				err = add_text(l, out, detail, 1);
		}
		if (err == CGTP_OK)
			err = add(out, "\n");
		if (err == CGTP_OK)
			err = add_symbols(l, out, cgtp_json_get(s, "children"), depth + 1);
	}
	return err;
}

/* ------------------------------------------------------------------ */
/* Calls                                                              */
/* ------------------------------------------------------------------ */

/* The zero based character of the place and the identifier there. */
static int locate(const char *text, long line, const char *symbol, long column, long *character,
                  char *name, size_t cap)
{
	const char *s = text;
	size_t len;
	size_t at = 0;
	size_t end;
	long i;

	for (i = 1; s && i < line; i++) {
		s = strchr(s, '\n');
		if (s)
			s++;
	}
	if (!s || line < 1)
		return 0;
	len = strcspn(s, "\n");
	if (symbol && *symbol) {
		size_t m = strlen(symbol);
		int found = 0;

		for (at = 0; m <= len && at <= len - m; at++) {
			if (strncmp(s + at, symbol, m) == 0 &&
			    (at == 0 || !word_char(s[at - 1]) || !word_char(symbol[0])) &&
			    (at + m == len || !word_char(s[at + m]) || !word_char(symbol[m - 1]))) {
				found = 1;
				break;
			}
		}
		if (!found)
			return 0;
		/* In "ns::name" or "a.b" the last part is meant. */
		end = at + m;
		while (end > at && !word_char(s[end - 1]))
			end--;
		while (end > at && word_char(s[end - 1]))
			end--;
		at = end;
	} else {
		if (column < 1 || (size_t)column > len + 1)
			return 0;
		at = (size_t)column - 1;
	}
	*character = (long)at;
	while (at > 0 && word_char(s[at - 1]))
		at--;
	for (end = at; end < len && word_char(s[end]); end++)
		;
	if (end - at >= cap)
		end = at;
	memcpy(name, s + at, end - at);
	name[end - at] = '\0';
	return 1;
}

/* clangd indexes only open files, so the other users of `name` are opened. */
static cgtp_err open_users(struct op *op, const char *path, const char *name, size_t *opened)
{
	cgtp_json *db = load_db(op->l);
	size_t i;
	cgtp_err err = CGTP_OK;

	for (i = 0; err == CGTP_OK && *name && i < cgtp_json_size(db) && *opened < MAX_UNITS; i++) {
		char full[CGTP_PROJECT_PATH_MAX];
		char reason[256];
		const char *file;
		char *data = NULL;
		size_t len = 0;

		if (!entry_file(op->l, cgtp_json_at(db, i), full, sizeof full))
			continue;
		file = inside(op->l, full);
		if (!file || strcmp(file, path) == 0 || !c_family(file) ||
		    cgtp_project_read(op->l->project, file, &data, &len, reason, sizeof reason) != CGTP_OK)
			continue;
		if (strstr(data, name)) {
			cgtp_json *diagnostics = NULL;

			err = open_doc(op, file, data, len, &diagnostics);
			cgtp_json_free(diagnostics);
			(*opened)++;
		}
		free(data);
	}
	cgtp_json_free(db);
	return err;
}

static cgtp_err positional(struct op *op, const char *tool, const cgtp_json *in,
                           const char *path, const char *text, cgtp_buf *out, int *is_error)
{
	struct lsp *l = op->l;
	const char *symbol = cgtp_json_string(cgtp_json_get(in, "symbol"), NULL);
	long line = (long)cgtp_json_number(cgtp_json_get(in, "line"));
	long column = (long)cgtp_json_number(cgtp_json_get(in, "column"));
	int references = strcmp(tool, "lsp_references") == 0;
	int hover = strcmp(tool, "lsp_hover") == 0;
	char full[CGTP_PROJECT_PATH_MAX * 2];
	char name[256];
	char where[96];
	cgtp_json *root = NULL;
	const cgtp_json *result = NULL;
	cgtp_buf msg;
	long character = 0;
	size_t opened = 0;
	cgtp_err err = CGTP_OK;

	if (!locate(text, line, symbol, column, &character, name, sizeof name)) {
		*is_error = 1;
		return add(out, "Refused: give a line and a symbol on it (or a column)");
	}
	if (references)
		err = open_users(op, path, name, &opened);
	/* Opening many users may have pushed this one out. */
	if (err == CGTP_OK && references)
		err = open_doc(op, path, text, strlen(text), NULL);
	if (err != CGTP_OK)
		return err;
	snprintf(full, sizeof full, "%s/%s", l->project, path);
	snprintf(where, sizeof where, ",\"position\":{\"line\":%ld,\"character\":%ld}%s}", line - 1,
	         character, references ? ",\"context\":{\"includeDeclaration\":true}" : "");
	cgtp_buf_init(&msg);
	err = add(&msg, "{\"textDocument\":{\"uri\":");
	if (err == CGTP_OK)
		err = add_uri(&msg, full);
	if (err == CGTP_OK)
		err = add(&msg, "}");
	if (err == CGTP_OK)
		err = add(&msg, where);
	if (err == CGTP_OK)
		err = request(op, references ? "textDocument/references" :
		              hover ? "textDocument/hover" : "textDocument/definition",
		              msg.data, &root, &result);
	cgtp_buf_free(&msg);
	if (err == CGTP_OK && hover) {
		const char *value = cgtp_json_string(
			cgtp_json_get(cgtp_json_get(result, "contents"), "value"), NULL);

		if (value)
			err = add_text(l, out, value, 0);
	} else if (err == CGTP_OK) {
		err = add_locations(l, out, result);
	}
	if (err == CGTP_OK && !out->len)
		err = add(out, "(nothing found)");
	if (err == CGTP_OK && references) {
		snprintf(where, sizeof where, "[also searched %zu other translation units%s]", opened,
		         opened == MAX_UNITS ? ", the limit" : "");
		err = add(out, where);
	}
	cgtp_json_free(root);
	return err;
}

static cgtp_err symbols(struct op *op, const char *path, cgtp_buf *out)
{
	char full[CGTP_PROJECT_PATH_MAX * 2];
	cgtp_json *root = NULL;
	const cgtp_json *result = NULL;
	cgtp_buf msg;
	cgtp_err err;

	snprintf(full, sizeof full, "%s/%s", op->l->project, path);
	cgtp_buf_init(&msg);
	err = add(&msg, "{\"textDocument\":{\"uri\":");
	if (err == CGTP_OK)
		err = add_uri(&msg, full);
	if (err == CGTP_OK)
		err = add(&msg, "}}");
	if (err == CGTP_OK)
		err = request(op, "textDocument/documentSymbol", msg.data, &root, &result);
	cgtp_buf_free(&msg);
	if (err == CGTP_OK)
		err = add_symbols(op->l, out, result, 0);
	if (err == CGTP_OK && !out->len)
		err = add(out, "(no symbols)");
	cgtp_json_free(root);
	return err;
}

static cgtp_err run_tool(struct op *op, const char *tool, const cgtp_json *in, cgtp_buf *out,
                         int *is_error)
{
	const char *path = cgtp_json_string(cgtp_json_get(in, "path"), NULL);
	char reason[512] = "Refused: give a C or C++ project file";
	char *text = NULL;
	size_t len = 0;
	int diagnose = strcmp(tool, "lsp_diagnostics") == 0;
	cgtp_json *diagnostics = NULL;
	cgtp_err err;

	if (!path || !c_family(path) ||
	    cgtp_project_read(op->l->project, path, &text, &len, reason, sizeof reason) != CGTP_OK) {
		*is_error = 1;
		return add(out, reason);
	}
	err = start_server(op);
	if (err == CGTP_OK)
		err = open_doc(op, path, text, len, diagnose ? &diagnostics : NULL);
	if (err != CGTP_OK)
		goto out;
	if (diagnose)
		err = add_diagnostics(op->l, out, path, diagnostics);
	else if (strcmp(tool, "lsp_symbols") == 0)
		err = symbols(op, path, out);
	else
		err = positional(op, tool, in, path, text, out, is_error);
out:
	cgtp_json_free(diagnostics);
	free(text);
	return err;
}

static int known(const char *name)
{
	size_t i;

	for (i = 0; i < sizeof defs / sizeof defs[0]; i++) {
		if (strcmp(defs[i].name, name) == 0)
			return 1;
	}
	return 0;
}

static cgtp_err lsp_call(void *self, const char *name, const char *input,
                         cgtp_cancel_fn cancelled, void *cancel_data, cgtp_buf *out,
                         int *is_error)
{
	struct lsp *l = self;
	struct op op;
	cgtp_json *in = NULL;
	cgtp_err err;

	*is_error = 0;
	mtx_lock(&l->lock);
	if (!l->on || !l->program[0] || !known(name) ||
	    cgtp_json_parse(input, strlen(input), &in) != CGTP_OK) {
		*is_error = 1;
		err = add(out, "Refused: invalid input, or IDE mode or clangd is unavailable");
		goto out;
	}
	op.l = l;
	op.cancelled = cancelled;
	op.cancel_data = cancel_data;
	op.deadline = now_ms() + l->timeout_ms;
	err = run_tool(&op, name, in, out, is_error);
	if (err != CGTP_OK && err != CGTP_ERR_CANCELLED && err != CGTP_ERR_NOMEM) {
		/* A server in an unknown state is replaced on the next call. */
		stop_server(l);
		cgtp_buf_reset(out);
		*is_error = 1;
		err = add(out, "clangd failed or did not answer in time; it will be restarted");
	}
out:
	if (!l->on)
		stop_server(l);
	mtx_unlock(&l->lock);
	cgtp_json_free(in);
	return err;
}

static const cgtp_tool_def *lsp_prepare(void *self, cgtp_cancel_fn cancelled, void *cancel_data,
                                        cgtp_notice_fn notice, void *notice_data, size_t *count)
{
	struct lsp *l = self;

	(void)cancelled;
	(void)cancel_data;
	mtx_lock(&l->lock);
	*count = 0;
	if (!l->on)
		stop_server(l);
	else if (l->program[0])
		*count = sizeof defs / sizeof defs[0];
	else if (notice)
		notice(notice_data, l->why);
	mtx_unlock(&l->lock);
	return defs;
}

static cgtp_err lsp_preview(void *self, const char *name, const char *input, char **text)
{
	(void)self;
	(void)name;
	(void)input;
	*text = NULL;
	return CGTP_OK;
}

/* "on", "off" and "status"; the UI thread never waits for a running call. */
static cgtp_err lsp_command(cgtp_tool_host *host, const char *args, cgtp_buf *reply)
{
	struct lsp *l = (struct lsp *)host;
	char line[CGTP_PROJECT_PATH_MAX + CGTP_SANDBOX_PATH_MAX + 128];
	char why[256] = "";
	int locked = mtx_trylock(&l->lock) == thrd_success;
	cgtp_err err;

	if (strcmp(args, "off") == 0) {
		/* A running call notices and stops the server itself. */
		l->on = 0;
		if (locked)
			stop_server(l);
		err = add(reply, "off");
	} else if (!locked) {
		err = add(reply, "clangd is busy");
	} else if (strcmp(args, "on") == 0) {
		stop_server(l);
		l->on = cgtp_project_root(".", l->project, sizeof l->project, why, sizeof why) == CGTP_OK;
		err = add(reply, l->on ? "on" : why);
		if (!l->on && err == CGTP_OK)
			err = CGTP_ERR_INVALID;
	} else if (!l->on) {
		err = add(reply, "clangd works in IDE mode: /ide on");
	} else if (!l->program[0]) {
		err = add(reply, l->why);
	} else {
		const char *db = find_db(l);

		snprintf(line, sizeof line, "%s: %s; compile_commands.json: %s", l->program,
		         l->proc ? "running" : "starts on first use",
		         db[0] ? db : "none in builddir/ or build/");
		err = add(reply, line);
	}
	if (locked)
		mtx_unlock(&l->lock);
	return err;
}

static cgtp_err lsp_create(const cgtp_toolset_env *env, cgtp_tool_host **out)
{
	struct lsp *l;
	const char *program = NULL;
	char reason[256] = "";
	long timeout = DEFAULT_TIMEOUT;
	size_t i;

	*out = NULL;
	for (i = 0; i < env->count; i++) {
		if (strcmp(env->keys[i], "clangd") == 0) {
			program = env->values[i];
		} else if (strcmp(env->keys[i], "timeout") == 0) {
			timeout = strtol(env->values[i], NULL, 10);
			if (timeout < 1 || timeout > 600) {
				snprintf(env->errbuf, env->errcap, "lsp.timeout must be 1 to 600 seconds");
				return CGTP_ERR_INVALID;
			}
		} else {
			snprintf(env->errbuf, env->errcap, "unknown setting lsp.%s", env->keys[i]);
			return CGTP_ERR_INVALID;
		}
	}
	l = calloc(1, sizeof *l);
	if (!l)
		return CGTP_ERR_NOMEM;
	l->timeout_ms = (int)timeout * 1000;
	if (cgtp_sandbox_trusted_program(program ? program : DEFAULT_CLANGD, l->program,
	                                 sizeof l->program, reason, sizeof reason) != CGTP_OK) {
		l->program[0] = '\0';
		snprintf(l->why, sizeof l->why, "clangd is unavailable: %s", reason);
		/* Only a setting the user wrote is an error: clangd is optional. */
		if (program) {
			snprintf(env->errbuf, env->errcap, "lsp.clangd: %s", reason);
			free(l);
			return CGTP_ERR_INVALID;
		}
	}
	if (mtx_init(&l->lock, mtx_plain) != thrd_success) {
		free(l);
		return CGTP_ERR_INTERNAL;
	}
	l->host.self = l;
	l->host.prepare = lsp_prepare;
	l->host.preview = lsp_preview;
	l->host.call = lsp_call;
	*out = &l->host;
	return CGTP_OK;
}

static void lsp_destroy(cgtp_tool_host *host)
{
	struct lsp *l = (struct lsp *)host;

	if (!l)
		return;
	stop_server(l);
	mtx_destroy(&l->lock);
	free(l);
}

static const cgtp_toolset_iface lsp_iface = { "lsp", lsp_create, lsp_destroy, lsp_command };

static const cgtp_module_info lsp_info = {
	CGTP_MODULE_ABI_VERSION,
	CGTP_MODULE_TOOLS,
	"tools_lsp",
	CGTP_TOOLSET_IFACE_VERSION,
	NULL,
	NULL,
	&lsp_iface
};

CGTP_MODULE_ENTRY(&lsp_info)
