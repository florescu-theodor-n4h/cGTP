/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Tool support: block splicing, JSON writing, the MCP client against a fake
 * server and the worker's tool loop with approval.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <threads.h>
#include <time.h>

#include "api.h"
#include "mcp.h"
#include "message.h"
#include "sandbox.h"
#include "session.h"
#include "tools.h"

static int failures;

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
			failures++; \
		} \
	} while (0)

static int spliced(const char *text, size_t off, size_t len, const char *repl, const char *want)
{
	cgtp_message *m = cgtp_message_new(CGTP_ROLE_USER, text, strlen(text), 0);
	size_t n = 0;
	char *out = cgtp_message_splice(m, off, len, repl, repl ? strlen(repl) : 0, &n);
	int ok = out && n == strlen(want) && strcmp(out, want) == 0;

	free(out);
	cgtp_message_free(m);
	return ok;
}

static void test_splice_and_json(void)
{
	static const char doc[] = "{\"a\":[1,2.5,true,null,\"x\\n\"],\"b\":{}}";
	cgtp_json *root = NULL;
	cgtp_buf out;

	CHECK(spliced("one\n\ntwo\n\nthree", 5, 3, "2", "one\n\n2\n\nthree"));
	CHECK(spliced("one\n\ntwo\n\nthree", 5, 3, NULL, "one\n\nthree"));
	CHECK(spliced("one\n\ntwo", 5, 3, NULL, "one"));
	CHECK(spliced("one", 0, 3, NULL, ""));

	cgtp_buf_init(&out);
	CHECK(cgtp_json_parse(doc, strlen(doc), &root) == CGTP_OK);
	CHECK(cgtp_json_write(&out, root) == CGTP_OK);
	CHECK(out.data && strcmp(out.data, doc) == 0);
	cgtp_json_free(root);
	cgtp_buf_free(&out);
}

static void test_policy(void)
{
	CHECK(cgtp_mcp_allowed("a_search, b", "b"));
	CHECK(!cgtp_mcp_allowed("a_search,b", "a"));
	CHECK(!cgtp_mcp_allowed("a_search,b", ""));
	CHECK(cgtp_sandbox_answer_ok("Sandbox enabled w/ namespaces (bwrap)\n"));
	CHECK(!cgtp_sandbox_answer_ok("Sandbox enabled w/ good intentions"));
	CHECK(!cgtp_sandbox_answer_ok("no sandbox, bwrap missing"));
}

static void test_mcp(const char *server)
{
	const char *argv[] = { "python3", server, NULL };
	static const char *const keep[] = { "PATH", NULL };
	cgtp_mcp_options o = { { 0 }, "echo,missing", 10000, 10000, 0 };
	cgtp_mcp *mcp = NULL;
	const cgtp_tool_def *tools;
	size_t count = 0;
	char err[128];
	cgtp_buf out;
	int is_error = 1;

	o.spawn.argv = argv;
	o.spawn.search_path = 1;
	o.spawn.env_keep = keep;
	CHECK(cgtp_mcp_start(&o, NULL, NULL, &mcp, err, sizeof err) == CGTP_OK);
	if (!mcp) {
		fprintf(stderr, "mcp: %s\n", err);
		return;
	}
	tools = cgtp_mcp_tools(mcp, &count);
	CHECK(count == 1 && strcmp(tools[0].name, "echo") == 0);
	cgtp_buf_init(&out);
	CHECK(cgtp_mcp_call(mcp, "echo", "{\"text\":\"hi\"}", NULL, NULL, &out, &is_error) == CGTP_OK);
	CHECK(!is_error && out.data && strcmp(out.data, "hi") == 0);
	/* Offered by the server but not allow listed. */
	CHECK(cgtp_mcp_call(mcp, "danger", "{}", NULL, NULL, &out, &is_error) == CGTP_ERR_NOT_FOUND);
	cgtp_buf_free(&out);
	cgtp_mcp_free(mcp);

	o.require_isolation = 1;
	CHECK(cgtp_mcp_start(&o, NULL, NULL, &mcp, err, sizeof err) == CGTP_ERR_UNSUPPORTED);
}

/* A lazy set offers stubs and starts the server on the first call only. */
static void test_lazy_mcp(const char *npx)
{
	cgtp_tools_options o = { 0 };
	cgtp_tools *t = NULL;
	const cgtp_tool_host *h;
	const cgtp_tool_def *defs;
	cgtp_buf out;
	size_t count = 0;
	int is_error = 1;

	o.mcp_brave = 1;
	o.brave_api_key = "not-a-key";
	o.npx_path = npx;
	o.brave_tools = "echo";
	o.lazy_mcp = 1;
	CHECK(cgtp_tools_new(&o, &t) == CGTP_OK && t);
	if (!t)
		return;
	h = cgtp_tools_host(t);
	defs = h->prepare(h->self, NULL, NULL, NULL, NULL, &count);
	CHECK(count == 1 && strcmp(defs[0].name, "echo") == 0 &&
	      strstr(defs[0].description, "first use"));
	cgtp_buf_init(&out);
	CHECK(h->call(h->self, "echo", "{\"text\":\"hi\"}", NULL, NULL, &out, &is_error) == CGTP_OK);
	CHECK(!is_error && out.data && strcmp(out.data, "hi") == 0);
	/* Once running, the server's own description is offered. */
	defs = h->prepare(h->self, NULL, NULL, NULL, NULL, &count);
	CHECK(count == 1 && !strstr(defs[0].description, "first use"));
	cgtp_buf_free(&out);
	{
		/* A kept listing is offered without starting anything. */
		char *catalog = cgtp_tools_take_catalog(t);
		cgtp_tools *again = NULL;

		CHECK(catalog && !cgtp_tools_take_catalog(t));
		o.npx_path = "/nonexistent/npx";
		o.brave_tools = NULL;
		CHECK(cgtp_tools_new(&o, &again) == CGTP_OK && again);
		if (again && catalog) {
			free(catalog);
			catalog = NULL;
			o.brave_tools = "echo";
			cgtp_tools_free(again);
			CHECK(cgtp_tools_new(&o, &again) == CGTP_OK && again);
			cgtp_tools_set_catalog(again,
				"[{\"name\":\"echo\",\"description\":\"kept\",\"schema\":\"{}\"},"
				"{\"name\":\"other\",\"description\":\"x\",\"schema\":\"{}\"}]");
			h = cgtp_tools_host(again);
			defs = h->prepare(h->self, NULL, NULL, NULL, NULL, &count);
			CHECK(count == 1 && strcmp(defs[0].description, "kept") == 0);
		}
		free(catalog);
		cgtp_tools_free(again);
	}
	cgtp_tools_free(t);
}

/* A provider that asks for one tool, then reports what came back. */
static cgtp_err send_tools(cgtp_provider *p, const cgtp_chat_request *req,
                           const cgtp_provider_callbacks *cb, cgtp_provider_result *res)
{
	static const char turn[] = "[{\"type\":\"tool_use\",\"id\":\"t1\",\"name\":\"echo\",\"input\":{}}]";

	(void)p;
	memset(res, 0, sizeof *res);
	if (req->count == 1) {
		CHECK(req->tool_count == 1);
		cb->on_tool_turn(cb->userdata, turn, strlen(turn));
	} else {
		CHECK(req->count == 3);
		cb->on_text(cb->userdata, req->messages[2].content_json,
		            strlen(req->messages[2].content_json));
	}
	return CGTP_OK;
}

static void no_cancel(cgtp_provider *p)
{
	(void)p;
}

static const cgtp_tool_def echo_def = { "echo", "d", "{\"type\":\"object\"}" };
static int calls;

static const cgtp_tool_def *host_prepare(void *self, cgtp_cancel_fn c, void *cd, cgtp_notice_fn n,
                                         void *nd, size_t *count)
{
	(void)self;
	(void)c;
	(void)cd;
	(void)n;
	(void)nd;
	*count = 1;
	return &echo_def;
}

static cgtp_err host_preview(void *self, const char *name, const char *input, char **text)
{
	(void)self;
	(void)name;
	(void)input;
	*text = malloc(8);
	if (!*text)
		return CGTP_ERR_NOMEM;
	strcpy(*text, "code");
	return CGTP_OK;
}

static cgtp_err host_call(void *self, const char *name, const char *input, cgtp_cancel_fn c, void *cd,
                          cgtp_buf *out, int *is_error)
{
	(void)self;
	(void)name;
	(void)input;
	(void)c;
	(void)cd;
	*is_error = 0;
	calls++;
	return cgtp_buf_append_str(out, "ran");
}

/* Runs one request, answering the approval; returns the reply text. */
static void run_request(cgtp_api *api, int allow, char *text, size_t cap)
{
	cgtp_chat_message msg = { "user", "go", 2, NULL };
	struct timespec tick = { 0, 2000000L };
	int i;

	text[0] = '\0';
	CHECK(cgtp_api_submit(api, &msg, 1, NULL, NULL) == CGTP_OK);
	for (i = 0; i < 3000; i++) {
		cgtp_api_event *ev = cgtp_api_poll(api);
		int done = 0;

		if (!ev) {
			thrd_sleep(&tick, NULL);
			continue;
		}
		if (ev->type == CGTP_API_EV_APPROVAL) {
			if (allow < 0)
				cgtp_api_cancel(api);
			else
				cgtp_api_answer(api, allow);
		} else if (ev->type == CGTP_API_EV_TEXT) {
			snprintf(text + strlen(text), cap - strlen(text), "%s", ev->text);
		} else if (ev->type == CGTP_API_EV_DONE || ev->type == CGTP_API_EV_ERROR) {
			done = 1;
		}
		cgtp_api_event_free(ev);
		if (done)
			return;
	}
	CHECK(!"request did not finish");
}

static void test_tool_loop(void)
{
	cgtp_provider_iface iface = { 0 };
	cgtp_tool_host host = { NULL, host_prepare, host_preview, host_call };
	cgtp_api *api = NULL;
	char text[512];
	int dummy = 0;

	iface.send = send_tools;
	iface.cancel = no_cancel;
	iface.supports_tools = 1;
	CHECK(cgtp_api_new(&iface, (cgtp_provider *)&dummy, &api) == CGTP_OK);
	cgtp_api_set_tools(api, &host);

	run_request(api, 1, text, sizeof text);
	CHECK(calls == 1 && strstr(text, "\"content\":\"ran\"") != NULL);
	run_request(api, 0, text, sizeof text);
	CHECK(calls == 1 && strstr(text, "declined") != NULL && strstr(text, "is_error") != NULL);
	run_request(api, -1, text, sizeof text);
	CHECK(calls == 1);
	cgtp_api_free(api);
}

static cgtp_err send_helper(cgtp_provider *p, const cgtp_chat_request *req,
                            const cgtp_provider_callbacks *cb, cgtp_provider_result *res)
{
	(void)p;
	memset(res, 0, sizeof *res);
	CHECK(req->count == 1 && req->tool_count == 0 && req->system_prompt);
	cb->on_text(cb->userdata, "helper says: ", 13);
	cb->on_text(cb->userdata, req->messages[0].text, req->messages[0].len);
	return CGTP_OK;
}

static int session_call(const cgtp_tool_host *h, const char *name, const char *input, char *out,
                        size_t cap)
{
	cgtp_buf buf;
	int is_error = 1;

	cgtp_buf_init(&buf);
	CHECK(h->call(h->self, name, input, NULL, NULL, &buf, &is_error) == CGTP_OK);
	snprintf(out, cap, "%s", buf.data ? buf.data : "");
	cgtp_buf_free(&buf);
	return is_error;
}

static void test_session(void)
{
	cgtp_provider_iface iface = { 0 };
	cgtp_session *s = NULL;
	const cgtp_tool_host *h;
	cgtp_session_action a;
	size_t count = 0;
	char out[256];
	int dummy = 0;

	iface.send = send_helper;
	CHECK(cgtp_session_new(&iface, (cgtp_provider *)&dummy, &s) == CGTP_OK);
	if (!s)
		return;
	h = cgtp_session_host(s);
	CHECK(h->prepare(h->self, NULL, NULL, NULL, NULL, &count) && count == 8);

	CHECK(!session_call(h, "alert_user",
	                    "{\"level\":\"emergency\",\"preset\":\"crisis\",\"sound\":\"alarm\","
	                    "\"message\":\"Gas\\u001b[2J leak\"}", out, sizeof out));
	CHECK(cgtp_session_poll(s, &a) && a.kind == CGTP_SESSION_ALERT &&
	      a.level == CGTP_ALERT_EMERGENCY && strcmp(a.sound, "alarm") == 0);
	CHECK(strstr(a.text, "emergency services") && strstr(a.text, "Gas [2J leak"));
	CHECK(session_call(h, "alert_user", "{\"level\":\"emergency\",\"message\":\"again\"}", out,
	                   sizeof out) && strstr(out, "too many"));
	CHECK(session_call(h, "alert_user", "{\"level\":\"info\"}", out, sizeof out));
	CHECK(!session_call(h, "alert_user", "{\"level\":\"info\",\"message\":\"x\",\"sound\":\"rm\"}",
	                    out, sizeof out));
	CHECK(cgtp_session_poll(s, &a) && strcmp(a.sound, "none") == 0);
	CHECK(session_call(h, "alert_user", "{\"level\":\"info\",\"message\":\"y\"}", out, sizeof out));

	CHECK(!session_call(h, "suggest_delete", "{\"reason\":\"secrets\"}", out, sizeof out) &&
	      strstr(out, "only they"));
	CHECK(cgtp_session_poll(s, &a) && a.kind == CGTP_SESSION_DELETE && strcmp(a.text, "secrets") == 0);
	CHECK(!session_call(h, "request_summary", "{}", out, sizeof out));
	CHECK(cgtp_session_poll(s, &a) && a.kind == CGTP_SESSION_SUMMARY);
	CHECK(!cgtp_session_poll(s, &a));

	CHECK(!session_call(h, "subtask", "{\"instructions\":\"add 2+2\"}", out, sizeof out) &&
	      strcmp(out, "helper says: add 2+2") == 0);
	CHECK(session_call(h, "subtask", "{}", out, sizeof out));
	CHECK(cgtp_session_preset("break") && !cgtp_session_preset("nope"));

	{
		cgtp_session_pin pin = { "rules", "use tabs", 1, 0 };

		CHECK(cgtp_session_set_pins(s, &pin, 1) == CGTP_OK);
		CHECK(!session_call(h, "pin_list", "{}", out, sizeof out) && strstr(out, "use tabs"));
		CHECK(session_call(h, "pin_set", "{\"name\":\"rules\",\"text\":\"spaces\"}", out,
		                   sizeof out) && strstr(out, "user wrote"));
		/* Without a reviewing model a user pin always stays. */
		CHECK(session_call(h, "pin_remove", "{\"name\":\"rules\"}", out, sizeof out));
		CHECK(!cgtp_session_poll(s, &a));
		CHECK(!session_call(h, "pin_set", "{\"name\":\"todo\",\"text\":\"fix it\"}", out,
		                    sizeof out));
		CHECK(cgtp_session_poll(s, &a) && a.kind == CGTP_SESSION_PIN_SET &&
		      strcmp(a.name, "todo") == 0 && a.body && strcmp(a.body, "fix it") == 0);
		free(a.body);
	}
	cgtp_session_free(s);
}

int main(int argc, char **argv)
{
	test_splice_and_json();
	test_policy();
	if (argc > 1)
		test_mcp(argv[1]);
	if (argc > 2)
		test_lazy_mcp(argv[2]);
	test_tool_loop();
	test_session();
	return failures ? 1 : 0;
}
