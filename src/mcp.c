/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "mcp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PROTOCOL_VERSION "2025-06-18"
#define MAX_LINE (4u * 1024u * 1024u)
#define MAX_TOOLS 64
#define MAX_PAGES 8
#define SLICE_MS 100

struct cgtp_mcp {
	cgtp_proc *proc;
	cgtp_tool_def tools[MAX_TOOLS];
	size_t ntools;
	cgtp_buf pending; /* bytes received after the last complete line */
	long next_id;
	int call_timeout_ms;
	int dead;
};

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

int cgtp_mcp_allowed(const char *list, const char *name)
{
	size_t n = name ? strlen(name) : 0;

	while (list && n > 0 && *list) {
		size_t len;

		list += strspn(list, ", ");
		len = strcspn(list, ", ");
		if (len == n && memcmp(list, name, n) == 0)
			return 1;
		list += len;
	}
	return 0;
}

static cgtp_err send_line(cgtp_mcp *mcp, const cgtp_buf *msg, cgtp_cancel_fn cancelled, void *userdata)
{
	cgtp_err err = cgtp_proc_write(mcp->proc, msg->data, msg->len, mcp->call_timeout_ms, cancelled,
	                               userdata);

	if (err == CGTP_OK)
		err = cgtp_proc_write(mcp->proc, "\n", 1, mcp->call_timeout_ms, cancelled, userdata);
	if (err != CGTP_OK)
		mcp->dead = 1;
	return err;
}

/* Moves the next complete line into `line`. */
static cgtp_err read_line(cgtp_mcp *mcp, long long deadline, cgtp_cancel_fn cancelled, void *userdata,
                          cgtp_buf *line)
{
	for (;;) {
		char chunk[4096];
		size_t got = 0;
		int eof = 0;
		char *nl = mcp->pending.len ? memchr(mcp->pending.data, '\n', mcp->pending.len) : NULL;
		cgtp_err err;

		if (nl) {
			size_t n = (size_t)(nl - mcp->pending.data);

			cgtp_buf_reset(line);
			err = cgtp_buf_append(line, mcp->pending.data, n);
			if (err != CGTP_OK)
				return err;
			mcp->pending.len -= n + 1;
			memmove(mcp->pending.data, nl + 1, mcp->pending.len);
			return CGTP_OK;
		}
		if (cancelled && cancelled(userdata))
			return CGTP_ERR_CANCELLED;
		if (now_ms() >= deadline || mcp->pending.len > MAX_LINE)
			return CGTP_ERR_PROTOCOL;
		err = cgtp_proc_read(mcp->proc, chunk, sizeof chunk, SLICE_MS, &got, &eof);
		if (err == CGTP_OK && eof)
			err = CGTP_ERR_IO;
		if (err == CGTP_OK && got)
			err = cgtp_buf_append(&mcp->pending, chunk, got);
		if (err != CGTP_OK)
			return err;
	}
}

/* Answers requests the server sends us; we offer no capabilities. */
static cgtp_err answer(cgtp_mcp *mcp, const cgtp_json *id, const char *method,
                       cgtp_cancel_fn cancelled, void *userdata)
{
	cgtp_buf msg;
	cgtp_err err;

	cgtp_buf_init(&msg);
	err = cgtp_buf_append_str(&msg, "{\"jsonrpc\":\"2.0\",\"id\":");
	if (err == CGTP_OK)
		err = cgtp_json_write(&msg, id);
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(&msg, strcmp(method, "ping") == 0 ? ",\"result\":{}}" :
		                          ",\"error\":{\"code\":-32601,\"message\":\"unsupported\"}}");
	if (err == CGTP_OK)
		err = send_line(mcp, &msg, cancelled, userdata);
	cgtp_buf_free(&msg);
	return err;
}

/*
 * Sends a request and waits for its response. On success `*root` owns the
 * message and `*result` points into it.
 */
static cgtp_err request(cgtp_mcp *mcp, const char *method, const char *params, int timeout_ms,
                        cgtp_cancel_fn cancelled, void *userdata, cgtp_json **root,
                        const cgtp_json **result)
{
	cgtp_buf msg;
	long id = ++mcp->next_id;
	long long deadline = now_ms() + timeout_ms;
	char head[96];
	cgtp_err err;

	*root = NULL;
	cgtp_buf_init(&msg);
	snprintf(head, sizeof head, "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"method\":\"%s\",\"params\":", id,
	         method);
	err = cgtp_buf_append_str(&msg, head);
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(&msg, params);
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(&msg, "}");
	if (err == CGTP_OK)
		err = send_line(mcp, &msg, cancelled, userdata);

	while (err == CGTP_OK) {
		cgtp_json *in = NULL;
		const cgtp_json *in_id;
		const char *in_method;

		err = read_line(mcp, deadline, cancelled, userdata, &msg);
		if (err != CGTP_OK)
			break;
		/* Stray non-protocol output is ignored. */
		if (cgtp_json_parse(msg.data ? msg.data : "", msg.len, &in) != CGTP_OK)
			continue;
		in_id = cgtp_json_get(in, "id");
		in_method = cgtp_json_string(cgtp_json_get(in, "method"), NULL);
		if (in_method) {
			if (in_id)
				err = answer(mcp, in_id, in_method, cancelled, userdata);
		} else if (in_id && cgtp_json_number(in_id) == (double)id) {
			*result = cgtp_json_get(in, "result");
			if (*result) {
				*root = in;
				in = NULL;
			} else {
				err = CGTP_ERR_PROTOCOL;
			}
			cgtp_json_free(in);
			break;
		}
		cgtp_json_free(in);
	}
	/* A late response would be mistaken for noise, but a broken pipe is final. */
	if (err == CGTP_ERR_IO)
		mcp->dead = 1;
	cgtp_buf_free(&msg);
	return err;
}

static int valid_tool_name(const char *s)
{
	size_t i;

	for (i = 0; s[i]; i++) {
		char c = s[i];

		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
		      c == '_' || c == '-'))
			return 0;
	}
	return i > 0 && i <= 64;
}

static cgtp_err add_tool(cgtp_mcp *mcp, const cgtp_json *tool, const char *allow)
{
	const char *name = cgtp_json_string(cgtp_json_get(tool, "name"), NULL);
	const char *desc = cgtp_json_string(cgtp_json_get(tool, "description"), NULL);
	const cgtp_json *schema = cgtp_json_get(tool, "inputSchema");
	cgtp_tool_def *def;
	cgtp_buf buf;
	cgtp_err err;

	if (!name || !valid_tool_name(name) || !cgtp_mcp_allowed(allow, name) ||
	    cgtp_json_typeof(schema) != CGTP_JSON_OBJECT || mcp->ntools >= MAX_TOOLS)
		return CGTP_OK;
	cgtp_buf_init(&buf);
	err = cgtp_json_write(&buf, schema);
	if (err != CGTP_OK) {
		cgtp_buf_free(&buf);
		return err;
	}
	def = &mcp->tools[mcp->ntools];
	def->name = dup_string(name);
	def->description = dup_string(desc ? desc : "");
	def->schema_json = cgtp_buf_steal(&buf, NULL);
	mcp->ntools++;
	return def->name && def->description ? CGTP_OK : CGTP_ERR_NOMEM;
}

static cgtp_err list_tools(cgtp_mcp *mcp, const char *allow, int timeout_ms, cgtp_cancel_fn cancelled,
                           void *userdata)
{
	cgtp_buf params;
	cgtp_err err;
	int page;

	cgtp_buf_init(&params);
	err = cgtp_buf_append_str(&params, "{}");
	for (page = 0; err == CGTP_OK && page < MAX_PAGES; page++) {
		cgtp_json *root = NULL;
		const cgtp_json *result = NULL;
		const cgtp_json *tools;
		const char *cursor;
		size_t len = 0;
		size_t i;

		err = request(mcp, "tools/list", params.data, timeout_ms, cancelled, userdata, &root,
		              &result);
		if (err != CGTP_OK)
			break;
		tools = cgtp_json_get(result, "tools");
		for (i = 0; err == CGTP_OK && i < cgtp_json_size(tools); i++)
			err = add_tool(mcp, cgtp_json_at(tools, i), allow);
		cursor = cgtp_json_string(cgtp_json_get(result, "nextCursor"), &len);
		if (!cursor) {
			cgtp_json_free(root);
			break;
		}
		cgtp_buf_reset(&params);
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(&params, "{\"cursor\":");
		if (err == CGTP_OK)
			err = cgtp_json_write_string(&params, cursor, len);
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(&params, "}");
		cgtp_json_free(root);
	}
	cgtp_buf_free(&params);
	return err;
}

static cgtp_err handshake(cgtp_mcp *mcp, const cgtp_mcp_options *o, cgtp_cancel_fn cancelled,
                          void *userdata, char *errbuf, size_t errcap)
{
	static const char init[] =
		"{\"protocolVersion\":\"" PROTOCOL_VERSION "\",\"capabilities\":{},"
		"\"clientInfo\":{\"name\":\"cgtp\",\"version\":\"0.1\"}}";
	static const char ready[] = "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}";
	cgtp_json *root = NULL;
	const cgtp_json *result = NULL;
	cgtp_buf msg;
	cgtp_err err;

	err = request(mcp, "initialize", init, o->start_timeout_ms, cancelled, userdata, &root, &result);
	cgtp_json_free(root);
	if (err != CGTP_OK)
		return err;
	if (o->require_isolation && !cgtp_proc_isolated(mcp->proc)) {
		if (errbuf && errcap)
			snprintf(errbuf, errcap, "the server is not running in a sandbox");
		return CGTP_ERR_UNSUPPORTED;
	}
	cgtp_buf_init(&msg);
	err = cgtp_buf_append_str(&msg, ready);
	if (err == CGTP_OK)
		err = send_line(mcp, &msg, cancelled, userdata);
	cgtp_buf_free(&msg);
	if (err == CGTP_OK)
		err = list_tools(mcp, o->allow, o->start_timeout_ms, cancelled, userdata);
	return err;
}

cgtp_err cgtp_mcp_start(const cgtp_mcp_options *o, cgtp_cancel_fn cancelled, void *userdata,
                        cgtp_mcp **out, char *errbuf, size_t errcap)
{
	cgtp_mcp *mcp;
	cgtp_err err;

	if (!o || !out)
		return CGTP_ERR_INVALID;
	*out = NULL;
	if (errbuf && errcap)
		errbuf[0] = '\0';
	mcp = calloc(1, sizeof *mcp);
	if (!mcp)
		return CGTP_ERR_NOMEM;
	mcp->call_timeout_ms = o->call_timeout_ms;
	err = cgtp_proc_spawn(&o->spawn, &mcp->proc);
	if (err == CGTP_OK)
		err = handshake(mcp, o, cancelled, userdata, errbuf, errcap);
	if (err != CGTP_OK) {
		if (errbuf && errcap && !errbuf[0])
			snprintf(errbuf, errcap, "%s", cgtp_strerror(err));
		cgtp_mcp_free(mcp);
		return err;
	}
	*out = mcp;
	return CGTP_OK;
}

void cgtp_mcp_free(cgtp_mcp *mcp)
{
	size_t i;

	if (!mcp)
		return;
	cgtp_proc_free(mcp->proc);
	for (i = 0; i < mcp->ntools; i++) {
		free((char *)mcp->tools[i].name);
		free((char *)mcp->tools[i].description);
		free((char *)mcp->tools[i].schema_json);
	}
	cgtp_buf_free(&mcp->pending);
	free(mcp);
}

const cgtp_tool_def *cgtp_mcp_tools(const cgtp_mcp *mcp, size_t *count)
{
	*count = mcp ? mcp->ntools : 0;
	return mcp ? mcp->tools : NULL;
}

int cgtp_mcp_dead(const cgtp_mcp *mcp)
{
	return !mcp || mcp->dead;
}

cgtp_err cgtp_mcp_call(cgtp_mcp *mcp, const char *name, const char *input_json,
                       cgtp_cancel_fn cancelled, void *userdata, cgtp_buf *out, int *is_error)
{
	cgtp_json *input = NULL;
	cgtp_json *root = NULL;
	const cgtp_json *result = NULL;
	const cgtp_json *content;
	cgtp_buf params;
	cgtp_err err;
	size_t i;

	if (!mcp || mcp->dead || !name || !out || !is_error)
		return CGTP_ERR_INVALID;
	for (i = 0; i < mcp->ntools && strcmp(mcp->tools[i].name, name) != 0; i++)
		;
	if (i == mcp->ntools)
		return CGTP_ERR_NOT_FOUND;
	err = cgtp_json_parse(input_json, strlen(input_json), &input);
	if (err != CGTP_OK)
		return err;

	cgtp_buf_init(&params);
	err = cgtp_buf_append_str(&params, "{\"name\":");
	if (err == CGTP_OK)
		err = cgtp_json_write_string(&params, name, strlen(name));
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(&params, ",\"arguments\":");
	if (err == CGTP_OK)
		err = cgtp_json_write(&params, input);
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(&params, "}");
	if (err == CGTP_OK)
		err = request(mcp, "tools/call", params.data, mcp->call_timeout_ms, cancelled, userdata,
		              &root, &result);
	cgtp_json_free(input);
	cgtp_buf_free(&params);
	if (err != CGTP_OK)
		return err;

	*is_error = cgtp_json_bool(cgtp_json_get(result, "isError"));
	content = cgtp_json_get(result, "content");
	for (i = 0; err == CGTP_OK && i < cgtp_json_size(content); i++) {
		size_t len = 0;
		const char *text = cgtp_json_string(cgtp_json_get(cgtp_json_at(content, i), "text"), &len);

		if (!text)
			continue;
		if (out->len)
			err = cgtp_buf_append_str(out, "\n");
		if (err == CGTP_OK)
			err = cgtp_buf_append(out, text, len);
	}
	cgtp_json_free(root);
	return err;
}
