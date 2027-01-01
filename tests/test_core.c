/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Core tests: message serialisation, SSE parsing, queue and provider
 * interface initialisation.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <threads.h>
#include <time.h>

#include "json.h"
#include "api.h"
#include "config.h"
#include "conversation.h"
#include "debug.h"
#include "diff.h"
#include "i18n.h"
#include "match.h"
#include "message.h"
#include "module.h"
#include "provider.h"
#include "stream.h"
#include "usage.h"

static int failures;

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
			failures++; \
		} \
	} while (0)

/* ------------------------------------------------------------------ */
/* Messages and JSON                                                  */
/* ------------------------------------------------------------------ */

static void test_message_roundtrip(void)
{
	const char *tricky = "line1\nline2 \"quoted\" \\ back\ttab \xE2\x82\xAC \xF0\x9F\x98\x80 \x01";
	cgtp_message *msg = cgtp_message_new(CGTP_ROLE_ASSISTANT, tricky, strlen(tricky), 1700000000);
	cgtp_message *back = NULL;
	cgtp_buf buf;

	CHECK(msg != NULL);
	cgtp_buf_init(&buf);
	CHECK(cgtp_message_to_json(msg, &buf) == CGTP_OK);
	CHECK(cgtp_message_from_json(buf.data, buf.len, &back) == CGTP_OK);
	CHECK(back && back->role == CGTP_ROLE_ASSISTANT);
	CHECK(back && back->len == msg->len && memcmp(back->text, msg->text, msg->len) == 0);
	CHECK(back && back->timestamp == 1700000000);

	cgtp_message_free(back);
	cgtp_message_free(msg);
	cgtp_buf_free(&buf);
}

static void test_message_rejects_bad_json(void)
{
	cgtp_message *msg = NULL;
	const char *bad[] = {
		"", "{", "{\"role\":\"user\"}", "{\"role\":\"robot\",\"content\":\"x\"}",
		"{\"role\":\"user\",\"content\":5}", "{\"role\":\"user\",\"content\":\"x\"} trailing",
		"{\"role\":\"user\",\"content\":\"\\ud800\"}", "[1,2"
	};
	size_t i;

	for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
		CHECK(cgtp_message_from_json(bad[i], strlen(bad[i]), &msg) != CGTP_OK);
		CHECK(msg == NULL);
	}
}

static void test_json_parse(void)
{
	const char *doc = "{\"a\":[1,2.5,-3e2,true,false,null],\"s\":\"caf\\u00e9 \\ud83d\\ude00\",\"o\":{\"k\":\"v\"}}";
	cgtp_json *root = NULL;
	const cgtp_json *a;
	size_t len = 0;
	const char *s;

	CHECK(cgtp_json_parse(doc, strlen(doc), &root) == CGTP_OK);
	a = cgtp_json_get(root, "a");
	CHECK(cgtp_json_size(a) == 6);
	CHECK(cgtp_json_number(cgtp_json_at(a, 1)) == 2.5);
	CHECK(cgtp_json_number(cgtp_json_at(a, 2)) == -300.0);
	CHECK(cgtp_json_bool(cgtp_json_at(a, 3)) == 1);
	CHECK(cgtp_json_typeof(cgtp_json_at(a, 5)) == CGTP_JSON_NULL);
	s = cgtp_json_string(cgtp_json_get(root, "s"), &len);
	CHECK(s && strcmp(s, "caf\xC3\xA9 \xF0\x9F\x98\x80") == 0);
	CHECK(strcmp(cgtp_json_string(cgtp_json_get(cgtp_json_get(root, "o"), "k"), NULL), "v") == 0);
	CHECK(cgtp_json_get(root, "missing") == NULL);
	cgtp_json_free(root);

	{
		char deep[200];

		memset(deep, '[', sizeof deep);
		CHECK(cgtp_json_parse(deep, sizeof deep, &root) == CGTP_ERR_PARSE);
	}
}

static void test_json_writer_repairs_utf8(void)
{
	cgtp_buf buf;

	cgtp_buf_init(&buf);
	CHECK(cgtp_json_write_string(&buf, "a\xFF" "b", 3) == CGTP_OK);
	CHECK(strcmp(buf.data, "\"a\xEF\xBF\xBD" "b\"") == 0);
	cgtp_buf_free(&buf);
}

/* ------------------------------------------------------------------ */
/* SSE                                                                */
/* ------------------------------------------------------------------ */

struct collected {
	char log[2048];
	int count;
	int stop_at;
};

static int collect(void *userdata, const cgtp_sse_event *ev)
{
	struct collected *c = userdata;
	size_t used = strlen(c->log);

	snprintf(c->log + used, sizeof c->log - used, "[%s|%s|%s]", ev->event, ev->data, ev->id);
	c->count++;
	return c->stop_at && c->count >= c->stop_at;
}

static const char sse_stream[] =
	"\xEF\xBB\xBF: comment\r\n"
	"event: message_start\r\n"
	"data: {\"a\":1}\r\n"
	"\r\n"
	"data: line one\n"
	"data: line two\n"
	"id: 42\n"
	"\n"
	"event: ping\r"
	"data:no-space\r"
	"\r"
	"data\n"
	"\n"
	"event: dropped\n"
	"data: never finished";

static void run_sse(size_t chunk, struct collected *out)
{
	cgtp_sse *sse = cgtp_sse_new(collect, out);
	size_t total = sizeof sse_stream - 1;
	size_t pos = 0;

	memset(out, 0, sizeof *out);
	CHECK(sse != NULL);
	while (pos < total) {
		size_t n = total - pos < chunk ? total - pos : chunk;

		CHECK(cgtp_sse_feed(sse, sse_stream + pos, n) == CGTP_OK);
		pos += n;
	}
	CHECK(cgtp_sse_pending(sse) == 1);
	cgtp_sse_free(sse);
}

static void test_sse_chunking(void)
{
	struct collected whole;
	struct collected piece;
	size_t chunk;

	run_sse(sizeof sse_stream, &whole);
	CHECK(whole.count == 4);
	CHECK(strstr(whole.log, "[message_start|{\"a\":1}|]") != NULL);
	CHECK(strstr(whole.log, "[message|line one\nline two|42]") != NULL);
	CHECK(strstr(whole.log, "[ping|no-space|42]") != NULL);
	CHECK(strstr(whole.log, "[message||42]") != NULL);
	CHECK(strstr(whole.log, "dropped") == NULL);

	for (chunk = 1; chunk <= 7; chunk++) {
		run_sse(chunk, &piece);
		CHECK(strcmp(piece.log, whole.log) == 0);
	}
}

static void test_sse_stop(void)
{
	struct collected c;
	cgtp_sse *sse;
	const char *two = "data: 1\n\ndata: 2\n\n";

	memset(&c, 0, sizeof c);
	c.stop_at = 1;
	sse = cgtp_sse_new(collect, &c);
	CHECK(cgtp_sse_feed(sse, two, strlen(two)) == CGTP_ERR_CANCELLED);
	CHECK(c.count == 1);
	cgtp_sse_free(sse);
}

/* ------------------------------------------------------------------ */
/* Queue                                                              */
/* ------------------------------------------------------------------ */

#define QUEUE_ITEMS 1000

static int producer(void *arg)
{
	cgtp_queue *q = arg;
	int i;

	for (i = 1; i <= QUEUE_ITEMS; i++) {
		int *value = malloc(sizeof *value);

		*value = i;
		if (cgtp_queue_push(q, value) != CGTP_OK)
			return 1;
	}
	return 0;
}

static void test_queue(void)
{
	cgtp_queue *q = NULL;
	thrd_t thread;
	int expected = 1;
	int res = 0;
	int *item;

	CHECK(cgtp_queue_new(&q) == CGTP_OK);
	CHECK(cgtp_queue_pop(q, 0) == NULL);
	CHECK(cgtp_queue_pop(q, 20) == NULL);
	CHECK(thrd_create(&thread, producer, q) == thrd_success);
	while (expected <= QUEUE_ITEMS) {
		item = cgtp_queue_pop(q, 1000);
		CHECK(item != NULL);
		if (!item)
			break;
		CHECK(*item == expected);
		expected++;
		free(item);
	}
	thrd_join(thread, &res);
	CHECK(res == 0);
	cgtp_queue_close(q);
	CHECK(cgtp_queue_push(q, &res) == CGTP_ERR_INVALID);
	cgtp_queue_free(q, free);
}

/* ------------------------------------------------------------------ */
/* Provider interface                                                 */
/* ------------------------------------------------------------------ */

struct sink {
	int texts;
	int cancelled;
};

static int is_cancelled_cb(void *userdata)
{
	return ((struct sink *)userdata)->cancelled;
}

static void on_text(void *userdata, const char *text, size_t len)
{
	(void)text;
	(void)len;
	((struct sink *)userdata)->texts++;
}

static void test_provider_interface(void)
{
	cgtp_loader *loader = NULL;
	cgtp_module *module = NULL;
	const cgtp_provider_iface *iface;
	cgtp_provider_config config = { NULL, "test-model", 128, "be brief", NULL, 1, 0 };
	cgtp_provider *provider = NULL;
	cgtp_chat_message message = { "user", "hello", 5, NULL };
	cgtp_chat_request request = { &message, 1, NULL, NULL, 0 };
	struct sink sink = { 0, 0 };
	cgtp_provider_callbacks callbacks = { &sink, on_text, NULL, is_cancelled_cb, NULL, NULL };
	cgtp_provider_result result;

	CHECK(cgtp_loader_new(NULL, &loader) == CGTP_OK);
	if (!loader)
		return;
	CHECK(cgtp_loader_open(loader, "provider_anthropic", CGTP_MODULE_PROVIDER,
	                       CGTP_PROVIDER_IFACE_VERSION + 1, &module) == CGTP_ERR_ABI);
	CHECK(cgtp_loader_open(loader, "provider_anthropic", CGTP_MODULE_TUI,
	                       CGTP_PROVIDER_IFACE_VERSION, &module) == CGTP_ERR_ABI);
	CHECK(cgtp_loader_open(loader, "no_such_module", CGTP_MODULE_PROVIDER,
	                       CGTP_PROVIDER_IFACE_VERSION, &module) == CGTP_ERR_MODULE);
	CHECK(cgtp_loader_open(loader, "provider_anthropic", CGTP_MODULE_PROVIDER,
	                       CGTP_PROVIDER_IFACE_VERSION, &module) == CGTP_OK);
	if (!module) {
		fprintf(stderr, "loader: %s (path %s)\n", cgtp_loader_last_error(loader),
		        cgtp_loader_search_path(loader));
		cgtp_loader_free(loader);
		return;
	}
	iface = cgtp_module_iface(module);
	CHECK(iface && iface->create && iface->destroy && iface->send && iface->cancel &&
	      iface->set_api_key && iface->set_model);

	config.max_tokens = 0;
	CHECK(iface->create(&config, &provider) == CGTP_ERR_INVALID);
	config.max_tokens = 128;
	CHECK(iface->create(&config, &provider) == CGTP_OK);
	CHECK(provider != NULL);

	CHECK(iface->set_model(provider, "") == CGTP_ERR_INVALID);
	CHECK(iface->set_model(provider, "another-model") == CGTP_OK);
	CHECK(iface->set_api_key(provider, "bad key\nwith newline") == CGTP_ERR_AUTH);

	/* No key configured: must fail locally without touching the network. */
	CHECK(iface->send(provider, &request, &callbacks, &result) == CGTP_ERR_AUTH);
	CHECK(result.code == CGTP_ERR_AUTH && result.message[0] != '\0');
	CHECK(sink.texts == 0);

	/* A cancelled request aborts before touching the network. */
	CHECK(iface->set_api_key(provider, "sk-test-not-a-real-key") == CGTP_OK);
	sink.cancelled = 1;
	iface->cancel(provider);
	CHECK(iface->send(provider, &request, &callbacks, &result) == CGTP_ERR_CANCELLED);
	sink.cancelled = 0;

	iface->destroy(provider);
	cgtp_loader_free(loader);
}

/* ------------------------------------------------------------------ */
/* API worker with a fake provider                                    */
/* ------------------------------------------------------------------ */

static int fake_mode; /* 0: answer, 1: block until cancelled */

static cgtp_err fake_create(const cgtp_provider_config *c, cgtp_provider **out)
{
	(void)c;
	*out = (cgtp_provider *)&fake_mode;
	return CGTP_OK;
}

static void fake_destroy(cgtp_provider *p)
{
	(void)p;
}

static cgtp_err fake_set(cgtp_provider *p, const char *v)
{
	(void)p;
	(void)v;
	return CGTP_OK;
}

static cgtp_err fake_send(cgtp_provider *p, const cgtp_chat_request *req,
                          const cgtp_provider_callbacks *cb, cgtp_provider_result *res)
{
	struct timespec tick = { 0, 5000000L };

	(void)p;
	memset(res, 0, sizeof *res);
	if (fake_mode == 0) {
		cb->on_text(cb->userdata, "Hel", 3);
		cb->on_text(cb->userdata, "lo ", 3);
		cb->on_text(cb->userdata, req->messages[req->count - 1].text,
		            req->messages[req->count - 1].len);
		snprintf(res->stop_reason, sizeof res->stop_reason, "end_turn");
		return CGTP_OK;
	}
	while (!cb->is_cancelled(cb->userdata))
		thrd_sleep(&tick, NULL);
	snprintf(res->message, sizeof res->message, "stopped");
	return CGTP_ERR_CANCELLED;
}

static void fake_cancel(cgtp_provider *p)
{
	(void)p;
}

static const cgtp_provider_iface fake_iface = {
	"fake", fake_create, fake_destroy, fake_set, fake_set, fake_send, fake_cancel, 0, NULL, NULL, NULL, NULL
};

static cgtp_api_event *wait_event(cgtp_api *api)
{
	struct timespec tick = { 0, 2000000L };
	int i;

	for (i = 0; i < 2000; i++) {
		cgtp_api_event *ev = cgtp_api_poll(api);

		if (ev)
			return ev;
		thrd_sleep(&tick, NULL);
	}
	return NULL;
}

static void test_api_worker(void)
{
	cgtp_provider *provider = NULL;
	cgtp_api *api = NULL;
	cgtp_chat_message msg = { "user", "world", 5, NULL };
	cgtp_api_event *ev;
	char text[64] = "";
	unsigned gen = 0;
	unsigned gen2 = 0;

	CHECK(fake_iface.create(NULL, &provider) == CGTP_OK);
	CHECK(cgtp_api_new(&fake_iface, provider, &api) == CGTP_OK);

	fake_mode = 0;
	CHECK(cgtp_api_submit(api, &msg, 1, NULL, &gen) == CGTP_OK);
	while ((ev = wait_event(api)) != NULL) {
		int terminal = ev->type == CGTP_API_EV_DONE || ev->type == CGTP_API_EV_ERROR;

		CHECK(ev->generation == gen);
		if (ev->type == CGTP_API_EV_TEXT)
			strncat(text, ev->text, ev->len);
		if (ev->type == CGTP_API_EV_DONE)
			CHECK(strcmp(ev->result.stop_reason, "end_turn") == 0);
		cgtp_api_event_free(ev);
		if (terminal)
			break;
	}
	CHECK(strcmp(text, "Hello world") == 0);
	CHECK(cgtp_api_busy(api) == 0);

	fake_mode = 1;
	CHECK(cgtp_api_submit(api, &msg, 1, "sys", &gen2) == CGTP_OK);
	CHECK(gen2 == gen + 1);
	CHECK(cgtp_api_submit(api, &msg, 1, NULL, NULL) == CGTP_ERR_BUSY);
	cgtp_api_cancel(api);
	ev = wait_event(api);
	CHECK(ev && ev->type == CGTP_API_EV_ERROR && ev->result.code == CGTP_ERR_CANCELLED);
	cgtp_api_event_free(ev);

	/* Freeing while a request is running must cancel it and join the worker. */
	CHECK(cgtp_api_submit(api, &msg, 1, NULL, NULL) == CGTP_OK);
	cgtp_api_free(api);
}

/* ------------------------------------------------------------------ */
/* Configuration and conversations                                    */
/* ------------------------------------------------------------------ */

static void test_i18n(void)
{
	static const char catalog[] =
		"# test\nmsgid \"\"\nmsgstr \"header\"\n\n"
		"msgid \"Hello %s\"\nmsgstr \"Salut %s\"\n\n"
		"msgid \"Count %zu\"\nmsgstr \"Numar %d\"\n\n"
		"msgid \"Name %s\"\nmsgstr \"Nume %s%n\"\n\n"
		"msgid \"Plain\"\nmsgstr \"Simplu %\"\n\n"
		"msgid \"\"\n\"Two \"\n\"lines\"\nmsgstr \"Doua \"\n\"randuri\\n\"\n";
	const char *path = "cgtp-test-catalog.po";
	size_t rejected = 0;
	FILE *fp = fopen(path, "wb");

	CHECK(fp && fwrite(catalog, 1, sizeof catalog - 1, fp) == sizeof catalog - 1);
	if (fp)
		fclose(fp);
	CHECK(cgtp_i18n_same_formats("a %s %zu %%", "b %s %% %zu"));
	CHECK(!cgtp_i18n_same_formats("%s", "%d"));
	CHECK(!cgtp_i18n_same_formats("%s", "%s %s"));
	CHECK(!cgtp_i18n_same_formats("%*d", "%*d"));
	CHECK(cgtp_i18n_load(path, &rejected) == CGTP_OK);
	CHECK(rejected == 3);
	CHECK(strcmp(cgtp_tr("Hello %s"), "Salut %s") == 0);
	CHECK(strcmp(cgtp_tr("Count %zu"), "Count %zu") == 0);
	CHECK(strcmp(cgtp_tr("Name %s"), "Name %s") == 0);
	CHECK(strcmp(cgtp_tr("Plain"), "Plain") == 0);
	CHECK(strcmp(cgtp_tr("Two lines"), "Doua randuri\n") == 0);
	CHECK(strcmp(cgtp_tr("unknown"), "unknown") == 0);
	CHECK(cgtp_i18n_set_language("en", NULL) == CGTP_OK);
	CHECK(strcmp(cgtp_tr("Hello %s"), "Hello %s") == 0);
	remove(path);

	/* The shipped catalog must load completely. */
	if (getenv("CGTP_LOCALE_DIR")) {
		CHECK(cgtp_i18n_set_language("ro", &rejected) == CGTP_OK && rejected == 0);
		CHECK(strcmp(cgtp_tr("Nothing to copy"), "Nimic de copiat") == 0);
		CHECK(strstr(cgtp_tr("%s\nNothing is lost: your message and the partial reply are saved. "
		                     "Press Ctrl+R (or /retry) to continue the reply when the network "
		                     "is back."), "Nu s-a pierdut") != NULL);
		CHECK(cgtp_i18n_set_language("../../etc/passwd", NULL) == CGTP_OK);
		cgtp_i18n_unload();
	}
}

static void test_config_policy(void)
{
	cgtp_config cfg;
	char err[256];
	const char *text =
		"system_prompt=Be nice.\n"
		"tool_interp_python=/jail/python\n"
		"mcp_brave=true\n"
		"tool_modules=gpio\n"
		"gpio.helper=/bin/x\n"
		"policy.mode=restricted\n"
		"policy.age_rating=13\n"
		"policy.lock_model=true\n";

	CHECK(cgtp_config_defaults(&cfg) == CGTP_OK);
	CHECK(cgtp_config_parse(&cfg, text, strlen(text), err, sizeof err) == CGTP_OK);
	CHECK(cfg.extra_count == 1 && cfg.policy_lock_model && cfg.policy_age == 13);
	CHECK(cgtp_config_apply_policy(&cfg) == CGTP_OK);
	CHECK(!cfg.tool_interp_python && !cfg.mcp_brave && !cfg.tool_modules && cfg.extra_count == 0);
	CHECK(!cfg.allow_subtasks && cfg.session_tools);
	CHECK(cfg.system_prompt && strstr(cfg.system_prompt, "teenager") &&
	      strstr(cfg.system_prompt, "restricted") && strstr(cfg.system_prompt, "Be nice."));
	CHECK(cfg.system_prompt && strstr(cfg.system_prompt, "Policy:") == cfg.system_prompt);
	cgtp_config_free(&cfg);

	CHECK(cgtp_config_defaults(&cfg) == CGTP_OK);
	CHECK(cgtp_config_parse(&cfg, "policy.mode=lax\n", 16, err, sizeof err) == CGTP_ERR_PARSE);
	CHECK(cgtp_config_parse(&cfg, "policy.nope=1\n", 14, err, sizeof err) == CGTP_ERR_PARSE);
	CHECK(cgtp_config_parse(&cfg, "thinking_budget=500\n", 20, err, sizeof err) == CGTP_ERR_PARSE);
	CHECK(cgtp_config_apply_policy(&cfg) == CGTP_OK && cfg.system_prompt == NULL);
	cgtp_config_free(&cfg);
}

static void test_config_parse(void)
{
	cgtp_config cfg;
	char err[256];
	const char *good =
		"# comment\n"
		"provider = anthropic\n"
		"model=claude-test\r\n"
		"\n"
		"[ignored section]\n"
		"max_tokens=2048\n"
		"theme=light\n"
		"streaming=off\n"
		"system_prompt=\"Be brief.\\nBe kind.\"\n"
		"api_key=sk-abc\n";

	CHECK(cgtp_config_defaults(&cfg) == CGTP_OK);
	CHECK(cfg.max_tokens == 4096 && cfg.streaming == 1 && strcmp(cfg.theme, "dark") == 0);
	CHECK(cgtp_config_parse(&cfg, good, strlen(good), err, sizeof err) == CGTP_OK);
	CHECK(strcmp(cfg.model, "claude-test") == 0);
	CHECK(cfg.max_tokens == 2048 && cfg.streaming == 0 && strcmp(cfg.theme, "light") == 0);
	CHECK(cfg.system_prompt && strcmp(cfg.system_prompt, "Be brief.\nBe kind.") == 0);
	CHECK(cfg.api_key && strcmp(cfg.api_key, "sk-abc") == 0);

	CHECK(cgtp_config_parse(&cfg, "max_tokens=abc\n", 15, err, sizeof err) == CGTP_ERR_PARSE);
	CHECK(strstr(err, "line 1") != NULL);
	CHECK(cgtp_config_parse(&cfg, "model=x\nmax_tokens=0\n", 21, err, sizeof err) == CGTP_ERR_PARSE);
	CHECK(strstr(err, "line 2") != NULL);
	CHECK(cgtp_config_parse(&cfg, "bogus=1\n", 8, err, sizeof err) == CGTP_ERR_PARSE);
	CHECK(cgtp_config_parse(&cfg, "novalue\n", 8, err, sizeof err) == CGTP_ERR_PARSE);
	CHECK(cgtp_config_parse(&cfg, "theme=purple\n", 13, err, sizeof err) == CGTP_ERR_PARSE);
	CHECK(cgtp_config_parse(&cfg, "provider=../evil\n", 17, err, sizeof err) == CGTP_ERR_PARSE);
	cgtp_config_free(&cfg);

	if (getenv("CGTP_EXAMPLE_CONFIG")) {
		cgtp_config example;

		CHECK(cgtp_config_defaults(&example) == CGTP_OK);
		CHECK(cgtp_config_load(&example, getenv("CGTP_EXAMPLE_CONFIG"), err, sizeof err) == CGTP_OK);
		CHECK(strcmp(example.provider, "anthropic") == 0 && example.max_tokens == 4096);
		cgtp_config_free(&example);
	}
}

static void test_conversation(void)
{
	cgtp_conversation *conv = cgtp_conversation_new("m");
	const char *long_text = "  # How do I reverse a linked list in a language that has no pointers at all?\nsecond";

	CHECK(conv != NULL);
	CHECK(strcmp(conv->title, CGTP_DEFAULT_TITLE) == 0);
	CHECK(cgtp_conversation_auto_title(conv, long_text, strlen(long_text)) == CGTP_OK);
	CHECK(strncmp(conv->title, "How do I reverse", 16) == 0);
	CHECK(strstr(conv->title, "\xE2\x80\xA6") != NULL);
	CHECK(strchr(conv->title, '\n') == NULL);
	CHECK(cgtp_conversation_auto_title(conv, "other", 5) == CGTP_OK);
	CHECK(strncmp(conv->title, "How do I", 8) == 0);

	CHECK(cgtp_conversation_add(conv, cgtp_message_new(CGTP_ROLE_USER, "a", 1, 10)) == CGTP_OK);
	CHECK(cgtp_conversation_add(conv, cgtp_message_new(CGTP_ROLE_ASSISTANT, "b", 1, 20)) == CGTP_OK);
	CHECK(conv->count == 2 && conv->messages[1]->text[0] == 'b');
	CHECK(cgtp_conversation_last(conv)->role == CGTP_ROLE_ASSISTANT);
	cgtp_conversation_clear(conv);
	CHECK(conv->count == 0 && cgtp_conversation_last(conv) == NULL);
	cgtp_conversation_free(conv);
}

/* The first match of `pattern` in `text` as a string, "-" when none. */
static const char *first_match(const char *pattern, const char *text)
{
	static char out[128];
	cgtp_match *m = NULL;
	size_t start;
	size_t end;

	if (cgtp_match_new(pattern, &m) != CGTP_OK)
		return "!";
	if (cgtp_match_find(m, text, strlen(text), 0, &start, &end))
		snprintf(out, sizeof out, "%.*s", (int)(end - start), text + start);
	else
		snprintf(out, sizeof out, "-");
	cgtp_match_free(m);
	return out;
}

#define MATCHES(pattern, text, want) CHECK(strcmp(first_match(pattern, text), want) == 0)

static void test_match(void)
{
	cgtp_match *m = NULL;

	MATCHES("error", "an ERROR here", "ERROR");
	MATCHES("Error", "an error here", "-");
	MATCHES("foo(", "call foo(x)", "foo(");
	MATCHES("a.b", "axb a.b", "a.b");
	MATCHES("line #", "at line 4217: x", "line 4217");
	MATCHES("#ms", "took 15ms", "15ms");
	MATCHES("cgtp_@(", "x = cgtp_buf_init(&b);", "cgtp_buf_init(");
	MATCHES("be?t", "a bet best", "best");
	MATCHES("?", "\xC3\xA9t", "\xC3\xA9");
	MATCHES("foo*bar", "foo 1 bar 2 bar", "foo 1 bar");
	MATCHES("foo*", "say foo and more\nnext", "foo and more");
	MATCHES("*bar", "a bar", "bar");
	MATCHES("a*b", "a\nb", "-");
	MATCHES("cat|dog", "hot dog", "dog");
	MATCHES("^int", "print\nint x", "int");
	MATCHES("^int", "print", "-");
	MATCHES(";$", "a; b;\n", ";");
	MATCHES("\\*p", "int *p;", "*p");
	MATCHES("*", "\nsome", "some");
	CHECK(cgtp_match_new("", &m) == CGTP_ERR_INVALID);
	CHECK(cgtp_match_new("|", &m) == CGTP_ERR_INVALID);
	CHECK(cgtp_match_new("a|", &m) == CGTP_OK);
	CHECK(cgtp_match_count(m, "banana", 6) == 3);
	cgtp_match_free(m);
}

static void test_diff(void)
{
	static const char before[] = "a\nb\nc\nd\ne\nf\ng\nh\ni\nj\nk\nl\n";
	static const char after[] = "a\nB\nc\nd\ne\nf\ng\nh\ni\nj\nk\nl\nm";
	cgtp_buf out;

	cgtp_buf_init(&out);
	CHECK(cgtp_diff_unified("x", before, strlen(before), after, strlen(after), &out) ==
	      CGTP_OK);
	/* Exactly what diff -u prints: two hunks, three lines of context. */
	CHECK(out.data && strcmp(out.data,
	      "--- a/x\n+++ b/x\n"
	      "@@ -1,5 +1,5 @@\n a\n-b\n+B\n c\n d\n e\n"
	      "@@ -10,3 +10,4 @@\n j\n k\n l\n+m\n\\ No newline at end of file\n") == 0);
	cgtp_buf_reset(&out);
	CHECK(cgtp_diff_unified("n", NULL, 0, "1\n2\n", 4, &out) == CGTP_OK);
	CHECK(strcmp(out.data, "--- /dev/null\n+++ b/n\n@@ -0,0 +1,2 @@\n+1\n+2\n") == 0);
	cgtp_buf_reset(&out);
	CHECK(cgtp_diff_unified("e", "1\n2\n", 4, "", 0, &out) == CGTP_OK);
	CHECK(strcmp(out.data, "--- a/e\n+++ b/e\n@@ -1,2 +0,0 @@\n-1\n-2\n") == 0);
	cgtp_buf_reset(&out);
	CHECK(cgtp_diff_unified("s", "same\n", 5, "same\n", 5, &out) == CGTP_OK && out.len == 0);
	cgtp_buf_free(&out);
}

static void test_debug(void)
{
	static cgtp_overrides o;
	const char *builtin[] = { "x-api-key: secret", "accept: a/b", NULL };
	const char *headers[2 + CGTP_OVERRIDE_MAX + 1];
	static char lines[CGTP_OVERRIDE_MAX][CGTP_HEADER_LINE];
	char why[160];
	char fix[128];
	cgtp_buf b;
	cgtp_config cfg;

	CHECK(cgtp_override_set(&o, 0, "Authorization", "x", why, sizeof why) != CGTP_OK);
	CHECK(cgtp_override_set(&o, 0, "a", "b\r\nc: d", why, sizeof why) != CGTP_OK);
	CHECK(cgtp_override_set(&o, 0, "a: b", "c", why, sizeof why) != CGTP_OK);
	CHECK(cgtp_override_set(&o, 1, "system", "\"x\"", why, sizeof why) != CGTP_OK);
	CHECK(cgtp_override_set(&o, 1, "mcp_servers", "[]", why, sizeof why) != CGTP_OK);
	CHECK(cgtp_override_set(&o, 1, "top_k", "5,\"tools\":[]", why, sizeof why) != CGTP_OK);
	CHECK(cgtp_override_set(&o, 0, "Accept", "c/d", why, sizeof why) == CGTP_OK);
	CHECK(cgtp_override_set(&o, 1, "top_k", "5", why, sizeof why) == CGTP_OK);
	CHECK(o.count == 2 && strcmp(cgtp_override_get(&o, 0, "ACCEPT"), "c/d") == 0);

	cgtp_override_headers(&o, builtin, headers, lines);
	CHECK(headers[0] == builtin[0] && strcmp(headers[1], "accept: c/d") == 0 && !headers[2]);

	cgtp_buf_init(&b);
	CHECK(cgtp_buf_append_str(&b, "{\"a\":1}") == CGTP_OK);
	CHECK(cgtp_override_body(&o, &b) == CGTP_OK && strcmp(b.data, "{\"a\":1,\"top_k\":5}") == 0);
	cgtp_buf_reset(&b);
	CHECK(cgtp_debug_request(&b, "u", headers, "{}", 2) == CGTP_OK);
	CHECK(strstr(b.data, "x-api-key: [redacted]") && !strstr(b.data, "secret"));

	CHECK(cgtp_debug_suggest("top_k: nope", &o, fix, sizeof fix) &&
	      strcmp(fix, "unset body top_k") == 0);
	CHECK(cgtp_debug_suggest("max_tokens: 9000 > 8192, which is", NULL, fix, sizeof fix) &&
	      strcmp(fix, "body max_tokens 8192") == 0);
	CHECK(!cgtp_debug_suggest("overloaded", &o, fix, sizeof fix));

	/* A saved line reads back as the same value. */
	cgtp_buf_reset(&b);
	CHECK(cgtp_debug_config_line(&b, 1, "metadata", "{\"k\":\"a\\\\b\"}") == CGTP_OK);
	CHECK(cgtp_config_defaults(&cfg) == CGTP_OK);
	CHECK(cgtp_config_parse(&cfg, b.data, b.len, why, sizeof why) == CGTP_OK);
	CHECK(strcmp(cgtp_config_extra(&cfg, "debug.body.metadata"), "{\"k\":\"a\\\\b\"}") == 0);
	cgtp_config_free(&cfg);
	cgtp_buf_free(&b);
}

static void test_usage(void)
{
	cgtp_price p;
	cgtp_tokens t = { 1000000, 500000, 0, 0 };
	cgtp_budget b;
	cgtp_budget tighter;
	const char *which = NULL;

	CHECK(cgtp_price_parse("3:15", &p) == CGTP_OK);
	CHECK(cgtp_price_cost(&p, &t) > 10.49 && cgtp_price_cost(&p, &t) < 10.51);
	CHECK(cgtp_price_parse("3", &p) == CGTP_ERR_PARSE);
	CHECK(cgtp_price_parse("3:-1", &p) == CGTP_ERR_PARSE);
	CHECK(cgtp_price_parse("nan:1", &p) == CGTP_ERR_PARSE);
	CHECK(cgtp_price_parse("1:2:3", &p) == CGTP_ERR_PARSE);
	cgtp_budget_defaults(&b);
	CHECK(cgtp_budget_check(&b, 1e6, 1e6, 1e6, &which) == CGTP_BUDGET_OK);
	CHECK(cgtp_budget_set(&b, "day", "2") == CGTP_OK);
	CHECK(cgtp_budget_set(&b, "tool_rounds", "1.5") == CGTP_ERR_PARSE);
	CHECK(cgtp_budget_set(&b, "nothing", "1") == CGTP_ERR_NOT_FOUND);
	CHECK(cgtp_budget_check(&b, 0, 0, 1.7, &which) == CGTP_BUDGET_WARN);
	CHECK(cgtp_budget_check(&b, 0, 0, 2, &which) == CGTP_BUDGET_STOP);
	CHECK(which && strcmp(which, "day") == 0);
	cgtp_budget_defaults(&tighter);
	tighter.day = 5;
	tighter.request = 1;
	cgtp_budget_tighten(&b, &tighter);
	CHECK(b.day == 2 && b.request == 1);
}

int main(void)
{
	test_diff();
	test_match();
	test_usage();
	test_debug();
	test_message_roundtrip();
	test_message_rejects_bad_json();
	test_json_parse();
	test_json_writer_repairs_utf8();
	test_sse_chunking();
	test_sse_stop();
	test_queue();
	test_provider_interface();
	test_api_worker();
	test_config_parse();
	test_config_policy();
	test_i18n();
	test_conversation();
	if (failures) {
		fprintf(stderr, "%d check(s) failed\n", failures);
		return 1;
	}
	printf("core tests passed\n");
	return 0;
}
