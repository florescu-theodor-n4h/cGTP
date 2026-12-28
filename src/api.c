/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "api.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <threads.h>

#include "stream.h"

#define MAX_TOOL_TURNS 12

struct job {
	cgtp_chat_message *messages;
	size_t count;
	char *system_prompt;
	unsigned generation;
};

struct cgtp_api {
	const cgtp_provider_iface *iface;
	cgtp_provider *provider;
	mtx_t lock;
	cnd_t wake;
	thrd_t thread;
	int thread_started;
	int shutdown;
	int busy;
	unsigned generation;
	int cancelled;
	struct job *job;
	cgtp_queue *events;
	const cgtp_tool_host *tools;
	int answer; /* -1 while an approval is pending */
};

struct cb_ctx {
	cgtp_api *api;
	unsigned generation;
	cgtp_err failure;
	char *turn; /* assistant content that asked for tools */
};

static void job_free(struct job *job)
{
	size_t i;

	if (!job)
		return;
	for (i = 0; i < job->count; i++) {
		free((char *)job->messages[i].role);
		free((char *)job->messages[i].text);
		free((char *)job->messages[i].content_json);
	}
	free(job->messages);
	free(job->system_prompt);
	free(job);
}

static char *copy_bytes(const char *s, size_t len)
{
	char *d = malloc(len + 1);

	if (d) {
		if (len)
			memcpy(d, s, len);
		d[len] = '\0';
	}
	return d;
}

void cgtp_api_event_free(cgtp_api_event *event)
{
	if (!event)
		return;
	free(event->text);
	free(event);
}

static void free_event_item(void *item)
{
	cgtp_api_event_free(item);
}

static cgtp_err post_event(cgtp_api *api, cgtp_api_event_type type, unsigned generation,
                           const char *text, size_t len, const cgtp_provider_result *result)
{
	cgtp_api_event *ev = calloc(1, sizeof *ev);
	cgtp_err err;

	if (!ev)
		return CGTP_ERR_NOMEM;
	ev->type = type;
	ev->generation = generation;
	if (text) {
		ev->text = copy_bytes(text, len);
		if (!ev->text) {
			free(ev);
			return CGTP_ERR_NOMEM;
		}
		ev->len = len;
	}
	if (result)
		ev->result = *result;
	err = cgtp_queue_push(api->events, ev);
	if (err != CGTP_OK)
		cgtp_api_event_free(ev);
	return err;
}

static void on_text(void *userdata, const char *text, size_t len)
{
	struct cb_ctx *ctx = userdata;
	cgtp_err err = post_event(ctx->api, CGTP_API_EV_TEXT, ctx->generation, text, len, NULL);

	if (err != CGTP_OK && ctx->failure == CGTP_OK)
		ctx->failure = err;
}

static void on_thinking(void *userdata, const char *text, size_t len)
{
	struct cb_ctx *ctx = userdata;

	(void)post_event(ctx->api, CGTP_API_EV_THINKING, ctx->generation, text, len, NULL);
}

static void on_notice(void *userdata, const char *message)
{
	struct cb_ctx *ctx = userdata;

	(void)post_event(ctx->api, CGTP_API_EV_NOTICE, ctx->generation, message, strlen(message), NULL);
}

static int on_is_cancelled(void *userdata)
{
	struct cb_ctx *ctx = userdata;
	int value;

	mtx_lock(&ctx->api->lock);
	value = ctx->api->cancelled;
	mtx_unlock(&ctx->api->lock);
	return value;
}

static void on_tool_turn(void *userdata, const char *content_json, size_t len)
{
	struct cb_ctx *ctx = userdata;

	free(ctx->turn);
	ctx->turn = copy_bytes(content_json, len);
	if (!ctx->turn && ctx->failure == CGTP_OK)
		ctx->failure = CGTP_ERR_NOMEM;
}

static cgtp_err push_content(struct job *job, const char *role, char *content_json)
{
	cgtp_chat_message *m = realloc(job->messages, (job->count + 1) * sizeof *m);

	if (!m) {
		free(content_json);
		return CGTP_ERR_NOMEM;
	}
	job->messages = m;
	m += job->count;
	memset(m, 0, sizeof *m);
	m->role = copy_bytes(role, strlen(role));
	m->content_json = content_json;
	job->count++;
	return m->role ? CGTP_OK : CGTP_ERR_NOMEM;
}

static cgtp_err ask_user(struct cb_ctx *ctx, const char *preview, int *allow)
{
	cgtp_api *api = ctx->api;
	cgtp_err err;

	mtx_lock(&api->lock);
	api->answer = -1;
	mtx_unlock(&api->lock);
	err = post_event(api, CGTP_API_EV_APPROVAL, ctx->generation, preview, strlen(preview), NULL);
	if (err != CGTP_OK)
		return err;
	mtx_lock(&api->lock);
	while (api->answer < 0 && !api->cancelled)
		cnd_wait(&api->wake, &api->lock);
	*allow = api->answer == 1;
	err = api->cancelled ? CGTP_ERR_CANCELLED : CGTP_OK;
	mtx_unlock(&api->lock);
	return err;
}

static cgtp_err run_tool(struct cb_ctx *ctx, const cgtp_json *use, cgtp_buf *results)
{
	const cgtp_tool_host *host = ctx->api->tools;
	const char *id = cgtp_json_string(cgtp_json_get(use, "id"), NULL);
	const char *name = cgtp_json_string(cgtp_json_get(use, "name"), NULL);
	char *preview = NULL;
	cgtp_buf input;
	cgtp_buf output;
	char line[160];
	int is_error = 0;
	int allow = 1;
	cgtp_err err;

	if (!id || !name)
		return CGTP_ERR_PROTOCOL;
	cgtp_buf_init(&input);
	cgtp_buf_init(&output);
	err = cgtp_json_write(&input, cgtp_json_get(use, "input"));
	if (err == CGTP_OK) {
		err = host->preview(host->self, name, input.data, &preview);
		if (err == CGTP_ERR_PARSE) {
			is_error = 1;
			allow = 0;
			err = cgtp_buf_append_str(&output, "Invalid tool input");
		}
	}
	if (err == CGTP_OK && preview) {
		err = ask_user(ctx, preview, &allow);
		if (err == CGTP_OK && !allow) {
			is_error = 1;
			err = cgtp_buf_append_str(&output, "The user declined to run this");
		}
	}
	if (err == CGTP_OK && allow) {
		snprintf(line, sizeof line, "Using tool %.64s...", name);
		on_notice(ctx, line);
		err = host->call(host->self, name, input.data, on_is_cancelled, ctx, &output, &is_error);
		if (err != CGTP_OK && err != CGTP_ERR_CANCELLED && err != CGTP_ERR_NOMEM) {
			is_error = 1;
			cgtp_buf_reset(&output);
			snprintf(line, sizeof line, "Tool failed: %s", cgtp_strerror(err));
			err = cgtp_buf_append_str(&output, line);
		}
	}
	if (err == CGTP_OK && output.len == 0)
		err = cgtp_buf_append_str(&output, "(no output)");
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(results, results->len > 1 ? "," : "");
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(results, "{\"type\":\"tool_result\",\"tool_use_id\":");
	if (err == CGTP_OK)
		err = cgtp_json_write_string(results, id, strlen(id));
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(results, ",\"content\":");
	if (err == CGTP_OK)
		err = cgtp_json_write_string(results, output.data, output.len);
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(results, is_error ? ",\"is_error\":true}" : "}");
	free(preview);
	cgtp_buf_free(&input);
	cgtp_buf_free(&output);
	return err;
}

/* Runs every tool the turn asked for and extends the conversation. */
static cgtp_err run_tools(struct cb_ctx *ctx, struct job *job)
{
	cgtp_json *content = NULL;
	cgtp_buf results;
	size_t i;
	size_t used = 0;
	cgtp_err err;

	err = cgtp_json_parse(ctx->turn, strlen(ctx->turn), &content);
	if (err != CGTP_OK)
		return CGTP_ERR_PROTOCOL;
	cgtp_buf_init(&results);
	err = cgtp_buf_append_str(&results, "[");
	for (i = 0; err == CGTP_OK && i < cgtp_json_size(content); i++) {
		const cgtp_json *block = cgtp_json_at(content, i);
		const char *type = cgtp_json_string(cgtp_json_get(block, "type"), NULL);

		if (type && strcmp(type, "tool_use") == 0) {
			err = run_tool(ctx, block, &results);
			used++;
		}
	}
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(&results, "]");
	if (err == CGTP_OK && used == 0)
		err = CGTP_ERR_PROTOCOL;
	if (err == CGTP_OK) {
		err = push_content(job, "assistant", ctx->turn);
		ctx->turn = NULL;
	}
	if (err == CGTP_OK)
		err = push_content(job, "user", cgtp_buf_steal(&results, NULL));
	cgtp_buf_free(&results);
	cgtp_json_free(content);
	return err;
}

static void run_job(cgtp_api *api, struct job *job)
{
	cgtp_chat_request request;
	cgtp_provider_result result;
	cgtp_provider_callbacks callbacks;
	struct cb_ctx ctx;
	cgtp_err err;
	long input_tokens = 0;
	long output_tokens = 0;
	int turn;

	request.messages = job->messages;
	request.count = job->count;
	request.system_prompt = job->system_prompt;
	request.tools = NULL;
	request.tool_count = 0;
	ctx.api = api;
	ctx.generation = job->generation;
	ctx.failure = CGTP_OK;
	ctx.turn = NULL;
	callbacks.userdata = &ctx;
	callbacks.on_text = on_text;
	callbacks.on_notice = on_notice;
	callbacks.is_cancelled = on_is_cancelled;
	callbacks.on_tool_turn = on_tool_turn;
	callbacks.on_thinking = on_thinking;
	memset(&result, 0, sizeof result);

	if (api->tools && api->iface->supports_tools)
		request.tools = api->tools->prepare(api->tools->self, on_is_cancelled, &ctx, on_notice, &ctx,
		                                    &request.tool_count);

	for (turn = 0;; turn++) {
		err = api->iface->send(api->provider, &request, &callbacks, &result);
		if (err == CGTP_OK && ctx.failure != CGTP_OK) {
			err = ctx.failure;
			snprintf(result.message, sizeof result.message, "Could not deliver the response: %s",
			         cgtp_strerror(err));
		}
		input_tokens += result.input_tokens;
		output_tokens += result.output_tokens;
		if (err != CGTP_OK || !ctx.turn)
			break;
		if (turn >= MAX_TOOL_TURNS) {
			on_notice(&ctx, "Stopped: too many tool calls in one reply");
			break;
		}
		err = run_tools(&ctx, job);
		if (err != CGTP_OK) {
			snprintf(result.message, sizeof result.message, "Tool use failed: %s",
			         cgtp_strerror(err));
			break;
		}
		request.messages = job->messages;
		request.count = job->count;
		on_text(&ctx, "\n\n", 2);
	}
	free(ctx.turn);
	result.input_tokens = input_tokens;
	result.output_tokens = output_tokens;
	result.code = err;

	mtx_lock(&api->lock);
	api->busy = 0;
	mtx_unlock(&api->lock);

	(void)post_event(api, err == CGTP_OK ? CGTP_API_EV_DONE : CGTP_API_EV_ERROR, job->generation,
	                 NULL, 0, &result);
}

static int worker_main(void *arg)
{
	cgtp_api *api = arg;

	for (;;) {
		struct job *job;

		mtx_lock(&api->lock);
		while (!api->job && !api->shutdown)
			cnd_wait(&api->wake, &api->lock);
		if (api->shutdown && !api->job) {
			mtx_unlock(&api->lock);
			break;
		}
		job = api->job;
		api->job = NULL;
		mtx_unlock(&api->lock);

		run_job(api, job);
		job_free(job);
	}
	return 0;
}

cgtp_err cgtp_api_new(const cgtp_provider_iface *iface, cgtp_provider *provider, cgtp_api **out)
{
	cgtp_api *api;
	cgtp_err err;

	if (!iface || !provider || !out || !iface->send || !iface->cancel)
		return CGTP_ERR_INVALID;
	*out = NULL;
	api = calloc(1, sizeof *api);
	if (!api)
		return CGTP_ERR_NOMEM;
	api->iface = iface;
	api->provider = provider;
	err = cgtp_queue_new(&api->events);
	if (err != CGTP_OK) {
		free(api);
		return err;
	}
	if (mtx_init(&api->lock, mtx_plain) != thrd_success) {
		cgtp_queue_free(api->events, free_event_item);
		free(api);
		return CGTP_ERR_INTERNAL;
	}
	if (cnd_init(&api->wake) != thrd_success) {
		mtx_destroy(&api->lock);
		cgtp_queue_free(api->events, free_event_item);
		free(api);
		return CGTP_ERR_INTERNAL;
	}
	if (thrd_create(&api->thread, worker_main, api) != thrd_success) {
		cnd_destroy(&api->wake);
		mtx_destroy(&api->lock);
		cgtp_queue_free(api->events, free_event_item);
		free(api);
		return CGTP_ERR_INTERNAL;
	}
	api->thread_started = 1;
	*out = api;
	return CGTP_OK;
}

void cgtp_api_free(cgtp_api *api)
{
	if (!api)
		return;
	mtx_lock(&api->lock);
	api->shutdown = 1;
	api->cancelled = 1;
	cnd_signal(&api->wake);
	mtx_unlock(&api->lock);
	api->iface->cancel(api->provider);
	mtx_lock(&api->lock);
	cnd_signal(&api->wake);
	mtx_unlock(&api->lock);

	if (api->thread_started)
		thrd_join(api->thread, NULL);
	job_free(api->job);
	cgtp_queue_close(api->events);
	cgtp_queue_free(api->events, free_event_item);
	cnd_destroy(&api->wake);
	mtx_destroy(&api->lock);
	free(api);
}

cgtp_err cgtp_api_submit(cgtp_api *api, const cgtp_chat_message *messages, size_t count,
                         const char *system_prompt, unsigned *generation)
{
	struct job *job;
	size_t i;

	if (!api || !messages || count == 0)
		return CGTP_ERR_INVALID;
	job = calloc(1, sizeof *job);
	if (!job)
		return CGTP_ERR_NOMEM;
	job->messages = calloc(count, sizeof *job->messages);
	if (!job->messages) {
		free(job);
		return CGTP_ERR_NOMEM;
	}
	for (i = 0; i < count; i++) {
		char *role = copy_bytes(messages[i].role, strlen(messages[i].role));
		char *text = copy_bytes(messages[i].text, messages[i].len);

		job->messages[i].role = role;
		job->messages[i].text = text;
		job->messages[i].len = messages[i].len;
		job->count = i + 1;
		if (!role || !text) {
			job_free(job);
			return CGTP_ERR_NOMEM;
		}
	}
	if (system_prompt && *system_prompt) {
		job->system_prompt = copy_bytes(system_prompt, strlen(system_prompt));
		if (!job->system_prompt) {
			job_free(job);
			return CGTP_ERR_NOMEM;
		}
	}

	mtx_lock(&api->lock);
	if (api->busy || api->shutdown) {
		mtx_unlock(&api->lock);
		job_free(job);
		return CGTP_ERR_BUSY;
	}
	api->busy = 1;
	api->cancelled = 0;
	job->generation = ++api->generation;
	if (generation)
		*generation = job->generation;
	api->job = job;
	cnd_signal(&api->wake);
	mtx_unlock(&api->lock);
	return CGTP_OK;
}

void cgtp_api_set_tools(cgtp_api *api, const cgtp_tool_host *host)
{
	mtx_lock(&api->lock);
	api->tools = host;
	mtx_unlock(&api->lock);
}

void cgtp_api_answer(cgtp_api *api, int allow)
{
	mtx_lock(&api->lock);
	if (api->answer < 0) {
		api->answer = allow != 0;
		cnd_signal(&api->wake);
	}
	mtx_unlock(&api->lock);
}

void cgtp_api_cancel(cgtp_api *api)
{
	int busy;

	mtx_lock(&api->lock);
	busy = api->busy;
	if (busy) {
		api->cancelled = 1;
		cnd_signal(&api->wake);
	}
	mtx_unlock(&api->lock);
	if (busy)
		api->iface->cancel(api->provider);
}

int cgtp_api_busy(cgtp_api *api)
{
	int busy;

	mtx_lock(&api->lock);
	busy = api->busy;
	mtx_unlock(&api->lock);
	return busy;
}

cgtp_api_event *cgtp_api_poll(cgtp_api *api)
{
	return cgtp_queue_pop(api->events, 0);
}
