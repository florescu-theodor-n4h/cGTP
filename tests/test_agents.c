/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Sub-agents, the rubber duck and the session subtask tool against a mock
 * model. Words in the last user message steer the mock: WAKE answers, HANG
 * blocks until cancelled, FAIL errors, BIG floods.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <threads.h>
#include <time.h>

#include "agents.h"
#include "session.h"

static int failures;

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
			failures++; \
		} \
	} while (0)

struct cgtp_provider {
	char model[CGTP_AGENT_MODEL_CAP];
};

static mtx_t lock;
static int live, created, sends, hanging, budget_on = 1;
static size_t last_count;
static char last_text[4096];
static char last_system[1024];

static int counter(const int *value)
{
	int v;

	mtx_lock(&lock);
	v = *value;
	mtx_unlock(&lock);
	return v;
}

static void nap(void)
{
	struct timespec ts = { 0, 5000000L };

	(void)thrd_sleep(&ts, NULL);
}

/* Up to 10 s, far more than valgrind needs. */
static int reaches(const int *value, int want)
{
	int i;

	for (i = 0; i < 2000 && counter(value) < want; i++)
		nap();
	return counter(value) >= want;
}

static void mock_destroy(cgtp_provider *p)
{
	mtx_lock(&lock);
	live--;
	mtx_unlock(&lock);
	free(p);
}

static void mock_cancel(cgtp_provider *p)
{
	(void)p;
}

static cgtp_err mock_send(cgtp_provider *p, const cgtp_chat_request *req,
                          const cgtp_provider_callbacks *cb, cgtp_provider_result *res)
{
	const char *text = req->messages[req->count - 1].text;
	char reply[640];

	mtx_lock(&lock);
	sends++;
	last_count = req->count;
	snprintf(last_text, sizeof last_text, "%s", text);
	snprintf(last_system, sizeof last_system, "%s",
	         req->system_prompt ? req->system_prompt : "");
	mtx_unlock(&lock);
	res->input_tokens = 10;
	res->output_tokens = 5;
	if (!strstr(text, "WAKE") && strstr(text, "HANG")) {
		cb->on_text(cb->userdata, "partial", 7);
		mtx_lock(&lock);
		hanging++;
		mtx_unlock(&lock);
		while (!cb->is_cancelled(cb->userdata))
			nap();
		return res->code = CGTP_ERR_CANCELLED;
	}
	if (strstr(text, "FAIL")) {
		snprintf(res->message, sizeof res->message, "mock failure");
		return res->code = CGTP_ERR_NETWORK;
	}
	if (strstr(text, "BIG")) {
		char chunk[1024];
		int i;

		memset(chunk, 'x', sizeof chunk);
		for (i = 0; i < 100 && !cb->is_cancelled(cb->userdata); i++)
			cb->on_text(cb->userdata, chunk, sizeof chunk);
		return res->code = i < 100 ? CGTP_ERR_CANCELLED : CGTP_OK;
	}
	snprintf(reply, sizeof reply, "%s says: %.400s", p->model, text);
	cb->on_text(cb->userdata, reply, strlen(reply));
	return CGTP_OK;
}

static const cgtp_provider_iface mock = {
	.display_name = "mock",
	.destroy = mock_destroy,
	.send = mock_send,
	.cancel = mock_cancel
};

static cgtp_err factory(void *userdata, const char *spec, cgtp_agent_instance *out, char *err,
                        size_t cap)
{
	cgtp_provider *p;

	(void)userdata;
	if (strstr(spec, "broken")) {
		snprintf(err, cap, "no key");
		return CGTP_ERR_AUTH;
	}
	p = calloc(1, sizeof *p);
	if (!p)
		return CGTP_ERR_NOMEM;
	snprintf(p->model, sizeof p->model, "%s", spec);
	out->iface = &mock;
	out->provider = p;
	mtx_lock(&lock);
	live++;
	created++;
	mtx_unlock(&lock);
	return CGTP_OK;
}

static int budget(void *userdata, const char *spec, long in, long out)
{
	(void)userdata;
	(void)spec;
	(void)in;
	(void)out;
	return budget_on;
}

static const char *const models[] = {
	"anthropic:claude-big", "openai:gpt-mock", "local:broken"
};

static cgtp_agents *make(const char *main_model, const char *duck, int max_agents, int max_turns)
{
	cgtp_agents_config cfg;
	cgtp_agents *a = NULL;

	memset(&cfg, 0, sizeof cfg);
	cfg.create = factory;
	cfg.budget = budget;
	cfg.main_model = main_model;
	cfg.duck_model = duck;
	cfg.models = models;
	cfg.model_count = sizeof models / sizeof models[0];
	cfg.max_agents = max_agents;
	cfg.max_turns = max_turns;
	CHECK(cgtp_agents_new(&cfg, &a) == CGTP_OK);
	return a;
}

static int cancel_now(void *userdata)
{
	(void)userdata;
	return 1;
}

static cgtp_err tool(const cgtp_tool_host *h, const char *name, const char *input, cgtp_buf *out,
                     int *is_error)
{
	cgtp_buf_reset(out);
	*is_error = -1;
	return h->call(h->self, name, input, NULL, NULL, out, is_error);
}

static int has(const cgtp_buf *b, const char *what)
{
	return b->data && strstr(b->data, what) != NULL;
}

static cgtp_err on_agent(const cgtp_tool_host *h, const char *name, const char *agent,
                         const char *extra, cgtp_buf *out, int *is_error)
{
	char input[256];

	snprintf(input, sizeof input, "{\"name\":\"%s\"%s}", agent, extra);
	return tool(h, name, input, out, is_error);
}

static cgtp_agent_info info_of(cgtp_agents *a, const char *name)
{
	cgtp_agent_info info;
	cgtp_buf b;

	memset(&info, 0, sizeof info);
	cgtp_buf_init(&b);
	CHECK(cgtp_agents_answer(a, name, &info, &b) == CGTP_OK);
	cgtp_buf_free(&b);
	return info;
}

static void test_start_wait(void)
{
	cgtp_agents *a = make("anthropic:claude-main", NULL, 4, 8);
	const cgtp_tool_host *h = cgtp_agents_host(a);
	cgtp_agent_info roster[CGTP_AGENTS_MAX];
	cgtp_agent_usage use;
	const cgtp_tool_def *defs;
	size_t count = 0;
	cgtp_buf out;
	long in = 0, requests = 0;
	int is_error;

	cgtp_buf_init(&out);
	defs = h->prepare(h->self, NULL, NULL, NULL, NULL, &count);
	CHECK(count == 6);
	CHECK(strstr(defs[0].schema_json, "openai:gpt-mock") != NULL);

	CHECK(tool(h, "agent_start", "{\"task\":\"count things\"}", &out, &is_error) == CGTP_OK);
	CHECK(!is_error && has(&out, "Started agent Ada"));
	CHECK(tool(h, "agent_start", "{\"task\":\"other\",\"model\":\"openai:gpt-mock\"}", &out,
	           &is_error) == CGTP_OK);
	CHECK(!is_error && has(&out, "Bruno"));
	CHECK(on_agent(h, "agent_wait", "Ada", ",\"seconds\":20", &out, &is_error) == CGTP_OK);
	CHECK(!is_error && has(&out, "done") &&
	      has(&out, "anthropic:claude-main says: count things"));
	CHECK(on_agent(h, "agent_wait", "bruno", "", &out, &is_error) == CGTP_OK);
	CHECK(has(&out, "openai:gpt-mock says: other"));
	CHECK(tool(h, "agent_status", "{}", &out, &is_error) == CGTP_OK);
	CHECK(!is_error && has(&out, "Ada: done") && has(&out, "Bruno: done"));
	CHECK(cgtp_agents_roster(a, roster, CGTP_AGENTS_MAX) == 2);
	CHECK(strcmp(roster[0].name, "Ada") == 0 && roster[1].state == CGTP_AGENT_DONE);
	while (cgtp_agents_poll_usage(a, &use)) {
		in += use.input_tokens;
		requests += use.requests;
		CHECK(use.model[0] != '\0');
	}
	CHECK(in == 20 && requests == 2);

	CHECK(tool(h, "agent_start", "{\"task\":\"x\",\"model\":\"openai:other\"}", &out,
	           &is_error) == CGTP_OK);
	CHECK(is_error && has(&out, "not in the list"));
	CHECK(tool(h, "agent_start", "{\"task\":\"x\",\"model\":\"local:broken\"}", &out,
	           &is_error) == CGTP_OK);
	CHECK(is_error && has(&out, "no key"));
	CHECK(tool(h, "agent_start", "{}", &out, &is_error) == CGTP_OK && is_error);
	CHECK(tool(h, "agent_start", "nonsense", &out, &is_error) == CGTP_OK && is_error);
	CHECK(on_agent(h, "agent_wait", "Nobody", "", &out, &is_error) == CGTP_OK && is_error);

	CHECK(tool(h, "agent_start", "{\"task\":\"please FAIL\"}", &out, &is_error) == CGTP_OK);
	CHECK(on_agent(h, "agent_wait", "Cleo", "", &out, &is_error) == CGTP_OK);
	CHECK(has(&out, "failed") && has(&out, "mock failure"));
	CHECK(tool(h, "agent_start", "{\"task\":\"BIG\"}", &out, &is_error) == CGTP_OK);
	CHECK(on_agent(h, "agent_wait", "Dora", "", &out, &is_error) == CGTP_OK);
	CHECK(has(&out, "[answer truncated]") && out.len < 70000);

	budget_on = 0;
	CHECK(tool(h, "agent_start", "{\"task\":\"x\"}", &out, &is_error) == CGTP_OK);
	CHECK(is_error && has(&out, "budget"));
	CHECK(on_agent(h, "agent_steer", "Ada", ",\"message\":\"more\"", &out, &is_error) ==
	      CGTP_OK);
	CHECK(is_error && has(&out, "budget"));
	budget_on = 1;

	cgtp_buf_free(&out);
	cgtp_agents_free(a);
	CHECK(counter(&live) == 0);
}

static void test_steer_stop(void)
{
	cgtp_agents *a = make("anthropic:claude-main", NULL, 4, 3);
	const cgtp_tool_host *h = cgtp_agents_host(a);
	cgtp_buf out;
	int is_error;
	int before;

	cgtp_buf_init(&out);
	before = counter(&hanging);
	CHECK(tool(h, "agent_start", "{\"task\":\"HANG on\"}", &out, &is_error) == CGTP_OK);
	CHECK(reaches(&hanging, before + 1));
	CHECK(on_agent(h, "agent_wait", "Ada", ",\"seconds\":1", &out, &is_error) == CGTP_OK);
	CHECK(!is_error && has(&out, "running") && has(&out, "7 bytes"));
	CHECK(h->call(h->self, "agent_wait", "{\"name\":\"Ada\"}", cancel_now, NULL, &out,
	              &is_error) == CGTP_ERR_CANCELLED);

	/* Steering while running interrupts; the guidance joins the open request. */
	CHECK(on_agent(h, "agent_steer", "Ada", ",\"message\":\"WAKE up\"", &out, &is_error) ==
	      CGTP_OK);
	CHECK(!is_error);
	CHECK(on_agent(h, "agent_wait", "Ada", "", &out, &is_error) == CGTP_OK);
	CHECK(has(&out, "done") && has(&out, "HANG on") && has(&out, "WAKE up"));
	mtx_lock(&lock);
	CHECK(last_count == 1);
	mtx_unlock(&lock);

	/* Waking a finished agent keeps the history. */
	CHECK(cgtp_agents_steer(a, "Ada", "WAKE again", 0, NULL) == CGTP_OK);
	CHECK(on_agent(h, "agent_wait", "Ada", "", &out, &is_error) == CGTP_OK);
	mtx_lock(&lock);
	CHECK(last_count == 3 && strcmp(last_text, "WAKE again") == 0);
	mtx_unlock(&lock);
	CHECK(on_agent(h, "agent_steer", "Ada", ",\"message\":\"more\"", &out, &is_error) ==
	      CGTP_OK);
	CHECK(is_error && has(&out, "all its turns"));

	/* A stuck agent is reset: task plus the new instruction only. */
	before = counter(&hanging);
	CHECK(tool(h, "agent_start", "{\"task\":\"HANG forever\"}", &out, &is_error) == CGTP_OK);
	CHECK(reaches(&hanging, before + 1));
	CHECK(on_agent(h, "agent_steer", "Bruno", ",\"message\":\"try harder\"", &out, &is_error) ==
	      CGTP_OK);
	CHECK(reaches(&hanging, before + 2));
	CHECK(on_agent(h, "agent_steer", "Bruno", ",\"message\":\"WAKE fresh\",\"reset\":true",
	               &out, &is_error) == CGTP_OK);
	CHECK(on_agent(h, "agent_wait", "Bruno", "", &out, &is_error) == CGTP_OK);
	CHECK(has(&out, "done") && has(&out, "WAKE fresh") && !has(&out, "try harder"));
	mtx_lock(&lock);
	CHECK(last_count == 1);
	mtx_unlock(&lock);

	before = counter(&hanging);
	CHECK(tool(h, "agent_start", "{\"task\":\"HANG too\"}", &out, &is_error) == CGTP_OK);
	CHECK(reaches(&hanging, before + 1));
	CHECK(on_agent(h, "agent_stop", "Cleo", "", &out, &is_error) == CGTP_OK && !is_error);
	CHECK(info_of(a, "Cleo").state == CGTP_AGENT_STOPPED);
	CHECK(cgtp_agents_steer(a, "Cleo", "WAKE", 0, NULL) == CGTP_OK);
	CHECK(on_agent(h, "agent_wait", "Cleo", "", &out, &is_error) == CGTP_OK);
	CHECK(has(&out, "done"));
	CHECK(cgtp_agents_stop(a, "Zed", NULL) == CGTP_ERR_NOT_FOUND);

	cgtp_buf_free(&out);
	cgtp_agents_free(a);
	CHECK(counter(&live) == 0);
}

static void test_limits_and_shutdown(void)
{
	cgtp_agents *a = make("anthropic:claude-main", NULL, 2, 8);
	char first[CGTP_AGENT_NAME_CAP], second[CGTP_AGENT_NAME_CAP], third[CGTP_AGENT_NAME_CAP];
	cgtp_agent_info roster[CGTP_AGENTS_MAX];
	cgtp_buf why;
	int before = counter(&hanging);

	cgtp_buf_init(&why);
	CHECK(cgtp_agents_start(a, "HANG 1", NULL, first, NULL) == CGTP_OK);
	CHECK(cgtp_agents_start(a, "HANG 2", NULL, second, NULL) == CGTP_OK);
	CHECK(cgtp_agents_start(a, "no room", NULL, third, &why) == CGTP_ERR_BUSY);
	CHECK(has(&why, "limit") && third[0] == '\0');
	CHECK(counter(&live) == 2);
	CHECK(reaches(&hanging, before + 2));

	/* A stopped agent makes room; its name is not handed out again at once. */
	CHECK(cgtp_agents_stop(a, first, NULL) == CGTP_OK);
	CHECK(cgtp_agents_start(a, "HANG 3", NULL, third, NULL) == CGTP_OK);
	CHECK(strcmp(third, first) != 0 && strcmp(third, second) != 0);
	CHECK(cgtp_agents_roster(a, roster, CGTP_AGENTS_MAX) == 2);
	CHECK(strcmp(roster[0].name, second) == 0 && strcmp(roster[1].name, third) == 0);
	CHECK(counter(&live) == 2);
	CHECK(reaches(&hanging, before + 3));

	cgtp_agents_stop_all(a);
	CHECK(cgtp_agents_roster(a, roster, CGTP_AGENTS_MAX) == 2);
	CHECK(roster[0].state == CGTP_AGENT_STOPPED && roster[1].state == CGTP_AGENT_STOPPED);

	CHECK(cgtp_agents_steer(a, second, "HANG again", 0, NULL) == CGTP_OK);
	CHECK(cgtp_agents_steer(a, third, "HANG again", 0, NULL) == CGTP_OK);
	CHECK(reaches(&hanging, before + 5));
	cgtp_agents_free(a);
	CHECK(counter(&live) == 0);
	cgtp_buf_free(&why);
}

struct blocked {
	const cgtp_tool_host *host;
	cgtp_agents *agents;
	cgtp_err err;
};

static int wait_thread(void *arg)
{
	struct blocked *b = arg;
	cgtp_buf out;
	int is_error = 0;

	cgtp_buf_init(&out);
	b->err = b->host->call(b->host->self, "agent_wait", "{\"name\":\"Ada\",\"seconds\":500}",
	                       NULL, NULL, &out, &is_error);
	cgtp_buf_free(&out);
	return 0;
}

static int duck_thread(void *arg)
{
	struct blocked *b = arg;
	cgtp_buf out;

	cgtp_buf_init(&out);
	b->err = cgtp_agents_duck(b->agents, "HANG review", NULL, NULL, &out);
	cgtp_buf_free(&out);
	return 0;
}

static void test_shutdown_with_callers(void)
{
	cgtp_agents *a = make("anthropic:claude-main", NULL, 2, 8);
	struct blocked waiter = { cgtp_agents_host(a), a, CGTP_OK };
	struct blocked duck = { cgtp_agents_host(a), a, CGTP_OK };
	int before = counter(&hanging);
	thrd_t t1, t2;
	struct timespec ts = { 0, 200000000L };

	CHECK(cgtp_agents_start(a, "HANG", NULL, NULL, NULL) == CGTP_OK);
	CHECK(thrd_create(&t1, wait_thread, &waiter) == thrd_success);
	CHECK(thrd_create(&t2, duck_thread, &duck) == thrd_success);
	CHECK(reaches(&hanging, before + 2));
	/* Lets the waiter get into the library before it is torn down. */
	(void)thrd_sleep(&ts, NULL);
	cgtp_agents_free(a);
	thrd_join(t1, NULL);
	thrd_join(t2, NULL);
	CHECK(waiter.err == CGTP_ERR_CANCELLED);
	CHECK(duck.err == CGTP_ERR_CANCELLED);
	CHECK(counter(&live) == 0);
}

static void refuses(const char *main_model, const char *duck, const char *only,
                    const char *why)
{
	cgtp_agents_config cfg;
	cgtp_agents *a = NULL;
	cgtp_buf out;
	int before = counter(&created);

	memset(&cfg, 0, sizeof cfg);
	cfg.create = factory;
	cfg.main_model = main_model;
	cfg.duck_model = duck;
	cfg.models = &only;
	cfg.model_count = only ? 1 : 0;
	cgtp_buf_init(&out);
	CHECK(cgtp_agents_new(&cfg, &a) == CGTP_OK);
	CHECK(cgtp_agents_duck(a, "q", NULL, NULL, &out) == CGTP_ERR_UNSUPPORTED);
	CHECK(has(&out, why));
	cgtp_buf_reset(&out);
	CHECK(cgtp_agents_duck_start(a, "q", NULL, &out) == CGTP_ERR_UNSUPPORTED);
	CHECK(counter(&created) == before);
	cgtp_agents_free(a);
	cgtp_buf_free(&out);
}

static void test_duck(void)
{
	cgtp_agents *a;
	const cgtp_tool_host *h;
	char name[CGTP_AGENT_NAME_CAP];
	cgtp_buf out;
	size_t count;
	int is_error;
	int i;

	CHECK(cgtp_agents_is_claude("x:Claude-1") && cgtp_agents_is_claude("ANTHROPIC:m"));
	CHECK(!cgtp_agents_is_claude("openai:gpt") && !cgtp_agents_is_claude(NULL));
	refuses("anthropic:claude-main", "anthropic:claude-big", "bedrock:CLAUDE", "Claude");
	refuses("anthropic:x", NULL, "proxy:claude", "Claude");
	refuses("openai:gpt-mock", "openai:gpt-mock", "OPENAI:GPT-MOCK", "other than");
	refuses("openai:gpt-mock", NULL, NULL, "other than");
	refuses(NULL, "openai:gpt-mock", NULL, "unknown");

	cgtp_buf_init(&out);
	/* An ineligible preference falls back to the first eligible model. */
	a = make("anthropic:claude-main", "anthropic:claude-big", 4, 8);
	h = cgtp_agents_host(a);
	(void)h->prepare(h->self, NULL, NULL, NULL, NULL, &count);
	CHECK(tool(h, "rubber_duck", "{\"question\":\"is it right?\"}", &out, &is_error) ==
	      CGTP_OK);
	CHECK(!is_error && has(&out, "Review by openai:gpt-mock") &&
	      has(&out, "openai:gpt-mock says: is it right?"));
	mtx_lock(&lock);
	CHECK(strstr(last_system, "rubber duck") != NULL);
	mtx_unlock(&lock);
	CHECK(counter(&live) == 0);
	for (i = 0; i < 3; i++)
		CHECK(tool(h, "rubber_duck", "{\"question\":\"q\"}", &out, &is_error) == CGTP_OK);
	CHECK(is_error && has(&out, "too many"));
	CHECK(cgtp_agents_duck_start(a, "check", name, NULL) == CGTP_OK);
	CHECK(on_agent(h, "agent_wait", name, "", &out, &is_error) == CGTP_OK);
	CHECK(has(&out, "openai:gpt-mock says: check") && info_of(a, name).is_duck);

	/* The rule follows the main model when the user changes it. */
	CHECK(cgtp_agents_set_main_model(a, "openai:gpt-mock") == CGTP_OK);
	cgtp_buf_reset(&out);
	CHECK(cgtp_agents_duck(a, "q", NULL, NULL, &out) == CGTP_OK);
	CHECK(has(&out, "Review by anthropic:claude-big"));
	cgtp_buf_reset(&out);
	CHECK(cgtp_agents_duck(a, "HANG", cancel_now, NULL, &out) == CGTP_ERR_CANCELLED);
	cgtp_buf_reset(&out);
	CHECK(cgtp_agents_duck(a, "FAIL", NULL, NULL, &out) == CGTP_ERR_NETWORK);
	CHECK(has(&out, "mock failure"));
	cgtp_agents_free(a);
	CHECK(counter(&live) == 0);
	cgtp_buf_free(&out);
}

static void test_subtask(void)
{
	struct cgtp_provider provider = { "sub" };
	cgtp_session *s = NULL;
	const cgtp_tool_host *h;
	const cgtp_tool_def *defs;
	cgtp_provider_result used;
	cgtp_buf out;
	size_t count = 0;
	size_t i;
	int is_error;
	int found = 0;
	int before;

	cgtp_buf_init(&out);
	CHECK(cgtp_session_new(&mock, &provider, &s) == CGTP_OK);
	h = cgtp_session_host(s);
	defs = h->prepare(h->self, NULL, NULL, NULL, NULL, &count);
	for (i = 0; i < count; i++)
		found += strcmp(defs[i].name, "subtask") == 0;
	CHECK(found == 1);

	CHECK(tool(h, "subtask", "{\"instructions\":\"add 1 and 1\"}", &out, &is_error) == CGTP_OK);
	CHECK(!is_error && out.data && strcmp(out.data, "sub says: add 1 and 1") == 0);
	mtx_lock(&lock);
	CHECK(last_count == 1 && strstr(last_system, "subtask") != NULL);
	mtx_unlock(&lock);
	CHECK(tool(h, "subtask", "{\"instructions\":\"FAIL\"}", &out, &is_error) == CGTP_OK);
	CHECK(is_error && has(&out, "Subtask failed: mock failure"));
	cgtp_buf_reset(&out);
	CHECK(h->call(h->self, "subtask", "{\"instructions\":\"HANG\"}", cancel_now, NULL, &out,
	              &is_error) == CGTP_ERR_CANCELLED);
	CHECK(tool(h, "subtask", "{\"instructions\":\"BIG\"}", &out, &is_error) == CGTP_OK);
	CHECK(!is_error && has(&out, "[subtask output truncated]") && out.len < 40000);

	before = counter(&sends);
	CHECK(tool(h, "subtask", "{\"instructions\":\"fifth\"}", &out, &is_error) == CGTP_OK);
	CHECK(is_error && has(&out, "too many") && counter(&sends) == before);
	(void)h->prepare(h->self, NULL, NULL, NULL, NULL, &count);
	CHECK(tool(h, "subtask", "{}", &out, &is_error) == CGTP_OK && is_error);
	CHECK(tool(h, "subtask", "{\"instructions\":\"again\"}", &out, &is_error) == CGTP_OK);
	CHECK(!is_error);
	cgtp_session_take_usage(s, &used);
	CHECK(used.input_tokens == 50 && used.output_tokens == 25);
	cgtp_session_free(s);

	CHECK(cgtp_session_new(&mock, NULL, &s) == CGTP_OK);
	h = cgtp_session_host(s);
	defs = h->prepare(h->self, NULL, NULL, NULL, NULL, &count);
	for (i = 0; i < count; i++)
		CHECK(strcmp(defs[i].name, "subtask") != 0);
	CHECK(tool(h, "subtask", "{\"instructions\":\"x\"}", &out, &is_error) == CGTP_OK);
	CHECK(is_error);
	cgtp_session_free(s);
	cgtp_buf_free(&out);
}

int main(void)
{
	if (mtx_init(&lock, mtx_plain) != thrd_success)
		return 1;
	test_start_wait();
	test_steer_stop();
	test_limits_and_shutdown();
	test_shutdown_with_callers();
	test_duck();
	test_subtask();
	mtx_destroy(&lock);
	if (failures) {
		fprintf(stderr, "%d check(s) failed\n", failures);
		return 1;
	}
	puts("agents: all tests passed");
	return 0;
}
