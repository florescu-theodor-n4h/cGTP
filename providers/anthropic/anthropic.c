/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "anthropic.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <threads.h>
#include <time.h>

#include "http.h"
#include "json.h"
#include "provider.h"
#include "stream.h"
#include "turn.h"

#define MAX_ERROR_BODY (256u * 1024u)
#define MAX_BODY (32u * 1024u * 1024u)

struct cgtp_provider {
	mtx_t lock;
	cgtp_http *http;
	char *api_key;
	char *model;
	char *system_prompt;
	char *base_url;
	int max_tokens;
	int streaming;
	int thinking; /* budget in tokens, 0: off */
	cgtp_overrides *debug; /* NULL: no overrides, nothing recorded */
	cgtp_buf exchange;
};

struct send_ctx {
	const cgtp_provider_callbacks *callbacks;
	cgtp_provider_result *result;
	cgtp_sse *sse;
	cgtp_buf body;
	int streaming;
	long status;
	int retry_after;
	int got_stop;
	int emitted_text;
	cgtp_err stream_code;
	cgtp_err feed_error;
	cgtp_turn *turn; /* NULL when the request offers no tools */
};

static char *dup_string(const char *s)
{
	size_t n = strlen(s);
	char *d = malloc(n + 1);

	if (d)
		memcpy(d, s, n + 1);
	return d;
}

/* ------------------------------------------------------------------ */
/* Configuration                                                      */
/* ------------------------------------------------------------------ */

static char *clean_key(const char *key)
{
	size_t start = 0;
	size_t end = strlen(key);
	size_t i;
	char *out;

	while (start < end && isspace((unsigned char)key[start]))
		start++;
	while (end > start && isspace((unsigned char)key[end - 1]))
		end--;
	for (i = start; i < end; i++) {
		if (!isprint((unsigned char)key[i]) || key[i] == ' ')
			return NULL;
	}
	out = malloc(end - start + 1);
	if (out) {
		memcpy(out, key + start, end - start);
		out[end - start] = '\0';
	}
	return out;
}

static void provider_free_strings(cgtp_provider *p)
{
	free(p->api_key);
	free(p->model);
	free(p->system_prompt);
	free(p->base_url);
	free(p->debug);
	cgtp_buf_free(&p->exchange);
}

static cgtp_err anthropic_set_debug(cgtp_provider *p, const cgtp_overrides *overrides)
{
	cgtp_overrides *copy = NULL;

	if (overrides) {
		copy = malloc(sizeof *copy);
		if (!copy)
			return CGTP_ERR_NOMEM;
		*copy = *overrides;
	}
	mtx_lock(&p->lock);
	free(p->debug);
	p->debug = copy;
	if (!copy)
		cgtp_buf_free(&p->exchange);
	mtx_unlock(&p->lock);
	return CGTP_OK;
}

static cgtp_err anthropic_describe(cgtp_provider *p, cgtp_buf *out)
{
	cgtp_err err = CGTP_ERR_NOT_FOUND;

	mtx_lock(&p->lock);
	if (p->exchange.len)
		err = cgtp_buf_append(out, p->exchange.data, p->exchange.len);
	mtx_unlock(&p->lock);
	return err;
}

static cgtp_err anthropic_set_api_key(cgtp_provider *p, const char *api_key)
{
	char *key = NULL;

	if (api_key && *api_key) {
		key = clean_key(api_key);
		if (!key)
			return CGTP_ERR_AUTH;
	}
	mtx_lock(&p->lock);
	free(p->api_key);
	p->api_key = key;
	mtx_unlock(&p->lock);
	return CGTP_OK;
}

static cgtp_err anthropic_set_model(cgtp_provider *p, const char *model)
{
	char *copy;

	if (!model || !*model)
		return CGTP_ERR_INVALID;
	copy = dup_string(model);
	if (!copy)
		return CGTP_ERR_NOMEM;
	mtx_lock(&p->lock);
	free(p->model);
	p->model = copy;
	mtx_unlock(&p->lock);
	return CGTP_OK;
}

static cgtp_err anthropic_set_thinking(cgtp_provider *p, int budget)
{
	if (budget < 0)
		return CGTP_ERR_INVALID;
	mtx_lock(&p->lock);
	p->thinking = budget;
	mtx_unlock(&p->lock);
	return CGTP_OK;
}

static cgtp_err anthropic_create(const cgtp_provider_config *config, cgtp_provider **out)
{
	cgtp_provider *p;
	cgtp_err err;

	if (!config || !out)
		return CGTP_ERR_INVALID;
	*out = NULL;
	if (config->max_tokens <= 0)
		return CGTP_ERR_INVALID;
	p = calloc(1, sizeof *p);
	if (!p)
		return CGTP_ERR_NOMEM;
	if (mtx_init(&p->lock, mtx_plain) != thrd_success) {
		free(p);
		return CGTP_ERR_INTERNAL;
	}
	p->http = cgtp_http_new();
	if (!p->http) {
		mtx_destroy(&p->lock);
		free(p);
		return CGTP_ERR_NOMEM;
	}
	p->max_tokens = config->max_tokens;
	p->streaming = config->streaming;
	p->thinking = config->thinking_budget;
	p->model = dup_string(config->model && *config->model ? config->model : CGTP_ANTHROPIC_DEFAULT_MODEL);
	p->base_url = dup_string(config->base_url && *config->base_url ? config->base_url :
	                         CGTP_ANTHROPIC_DEFAULT_URL);
	p->system_prompt = config->system_prompt && *config->system_prompt ?
	                   dup_string(config->system_prompt) : NULL;
	if (!p->model || !p->base_url || (config->system_prompt && *config->system_prompt && !p->system_prompt)) {
		provider_free_strings(p);
		cgtp_http_free(p->http);
		mtx_destroy(&p->lock);
		free(p);
		return CGTP_ERR_NOMEM;
	}
	if (config->api_key && *config->api_key) {
		err = anthropic_set_api_key(p, config->api_key);
		if (err != CGTP_OK) {
			provider_free_strings(p);
			cgtp_http_free(p->http);
			mtx_destroy(&p->lock);
			free(p);
			return err;
		}
	}
	*out = p;
	return CGTP_OK;
}

static void anthropic_destroy(cgtp_provider *p)
{
	if (!p)
		return;
	provider_free_strings(p);
	cgtp_http_free(p->http);
	mtx_destroy(&p->lock);
	free(p);
}

/*
 * Cancellation state lives with the caller (callbacks->is_cancelled), so
 * a late cancel can never leak into the next request. This only wakes the
 * transfer loop so the abort is noticed immediately.
 */
static void anthropic_cancel(cgtp_provider *p)
{
	cgtp_http_wake(p->http);
}

static int is_cancelled(const cgtp_provider_callbacks *callbacks)
{
	return callbacks->is_cancelled && callbacks->is_cancelled(callbacks->userdata);
}

/* ------------------------------------------------------------------ */
/* Request body                                                       */
/* ------------------------------------------------------------------ */

/* How a rejected request is reshaped before it is sent again. */
struct shape {
	int adaptive; /* the model sizes its own thinking */
	int strip;    /* leave earlier thinking blocks out */
	int follow;   /* no prefill: ask for the rest in a user message */
};

static int is_prefill(const cgtp_chat_request *req)
{
	return req->count > 0 && !req->messages[req->count - 1].content_json &&
	       strcmp(req->messages[req->count - 1].role, "assistant") == 0;
}

static cgtp_err append_without_thinking(cgtp_buf *out, const char *content_json)
{
	cgtp_json *content = NULL;
	size_t used = 0;
	size_t i;
	cgtp_err err = cgtp_json_parse(content_json, strlen(content_json), &content);

	if (err != CGTP_OK)
		return err;
	if (cgtp_json_typeof(content) != CGTP_JSON_ARRAY) {
		cgtp_json_free(content);
		return cgtp_buf_append_str(out, content_json);
	}
	err = cgtp_buf_append_str(out, "[");
	for (i = 0; err == CGTP_OK && i < cgtp_json_size(content); i++) {
		const cgtp_json *block = cgtp_json_at(content, i);
		const char *type = cgtp_json_string(cgtp_json_get(block, "type"), NULL);

		if (type && (strcmp(type, "thinking") == 0 || strcmp(type, "redacted_thinking") == 0))
			continue;
		if (used++)
			err = cgtp_buf_append_str(out, ",");
		if (err == CGTP_OK)
			err = cgtp_json_write(out, block);
	}
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, "]");
	cgtp_json_free(content);
	return err;
}

static cgtp_err build_body(const char *model, int max_tokens, int streaming, int thinking,
                           const struct shape *shape, const char *system,
                           const cgtp_chat_request *req, const cgtp_overrides *debug,
                           cgtp_buf *out)
{
	char num[32];
	size_t i;
	size_t used = 0;
	cgtp_err err;

	err = cgtp_buf_append_str(out, "{\"model\":");
	if (err == CGTP_OK)
		err = cgtp_json_write_string(out, model, strlen(model));
	if (err == CGTP_OK && !cgtp_override_get(debug, 1, "max_tokens")) {
		snprintf(num, sizeof num, ",\"max_tokens\":%d", max_tokens);
		err = cgtp_buf_append_str(out, num);
	}
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, streaming ? ",\"stream\":true" : ",\"stream\":false");
	/* The API wants at least 1024 thinking tokens, and fewer than max_tokens.
	 * It refuses thinking on a reply that is prefilled. */
	if (err == CGTP_OK && thinking >= 1024 && thinking < max_tokens &&
	    !(is_prefill(req) && !shape->follow) && !cgtp_override_get(debug, 1, "thinking")) {
		char think[96];

		if (shape->adaptive)
			snprintf(think, sizeof think, ",\"thinking\":{\"type\":\"adaptive\"}");
		else
			snprintf(think, sizeof think,
			         ",\"thinking\":{\"type\":\"enabled\",\"budget_tokens\":%d}", thinking);
		err = cgtp_buf_append_str(out, think);
	}
	if (err == CGTP_OK && system && *system) {
		err = cgtp_buf_append_str(out, ",\"system\":");
		if (err == CGTP_OK)
			err = cgtp_json_write_string(out, system, strlen(system));
	}
	if (err == CGTP_OK && req->tool_count > 0) {
		err = cgtp_buf_append_str(out, ",\"tools\":[");
		for (i = 0; err == CGTP_OK && i < req->tool_count; i++) {
			const cgtp_tool_def *t = &req->tools[i];

			err = cgtp_buf_append_str(out, i ? ",{\"name\":" : "{\"name\":");
			if (err == CGTP_OK)
				err = cgtp_json_write_string(out, t->name, strlen(t->name));
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(out, ",\"description\":");
			if (err == CGTP_OK)
				err = cgtp_json_write_string(out, t->description, strlen(t->description));
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(out, ",\"input_schema\":");
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(out, t->schema_json);
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(out, "}");
		}
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(out, "]");
	}
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, ",\"messages\":[");
	for (i = 0; err == CGTP_OK && i < req->count; i++) {
		const cgtp_chat_message *m = &req->messages[i];

		if (m->len == 0 && !m->content_json)
			continue;
		if (used++ > 0)
			err = cgtp_buf_append_str(out, ",");
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(out, "{\"role\":");
		if (err == CGTP_OK)
			err = cgtp_json_write_string(out, m->role, strlen(m->role));
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(out, ",\"content\":");
		if (err == CGTP_OK && m->content_json && shape->strip)
			err = append_without_thinking(out, m->content_json);
		else if (err == CGTP_OK && m->content_json)
			err = cgtp_buf_append_str(out, m->content_json);
		else if (err == CGTP_OK)
			err = cgtp_json_write_string(out, m->text, m->len);
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(out, "}");
	}
	if (err == CGTP_OK && shape->follow && is_prefill(req))
		err = cgtp_buf_append_str(out, ",{\"role\":\"user\",\"content\":\"Continue your "
		                               "previous reply exactly where it stopped, without "
		                               "repeating anything.\"}");
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, "]}");
	if (err == CGTP_OK && used == 0)
		err = CGTP_ERR_INVALID;
	if (err == CGTP_OK)
		err = cgtp_override_body(debug, out);
	return err;
}

/* ------------------------------------------------------------------ */
/* Response handling                                                  */
/* ------------------------------------------------------------------ */

static void set_message(cgtp_provider_result *res, const char *fmt, const char *a, const char *b)
{
	snprintf(res->message, sizeof res->message, fmt, a ? a : "", b ? b : "");
}

static void copy_stop_reason(cgtp_provider_result *res, const cgtp_json *value)
{
	const char *s = cgtp_json_string(value, NULL);

	if (s)
		snprintf(res->stop_reason, sizeof res->stop_reason, "%s", s);
}

static cgtp_err error_type_to_code(const char *type)
{
	if (!type)
		return CGTP_ERR_HTTP;
	if (strcmp(type, "authentication_error") == 0 || strcmp(type, "permission_error") == 0)
		return CGTP_ERR_AUTH;
	if (strcmp(type, "rate_limit_error") == 0 || strcmp(type, "overloaded_error") == 0)
		return CGTP_ERR_RATE_LIMIT;
	return CGTP_ERR_HTTP;
}

static void read_input_usage(cgtp_provider_result *res, const cgtp_json *usage)
{
	res->input_tokens = (long)cgtp_json_number(cgtp_json_get(usage, "input_tokens"));
	res->cache_read_tokens =
		(long)cgtp_json_number(cgtp_json_get(usage, "cache_read_input_tokens"));
	res->cache_write_tokens =
		(long)cgtp_json_number(cgtp_json_get(usage, "cache_creation_input_tokens"));
}

static int on_sse_event(void *userdata, const cgtp_sse_event *ev)
{
	struct send_ctx *ctx = userdata;
	cgtp_provider_result *res = ctx->result;
	cgtp_json *root = NULL;
	const char *type;

	if (cgtp_json_parse(ev->data, ev->data_len, &root) != CGTP_OK) {
		if (strcmp(ev->event, "ping") == 0)
			return 0;
		set_message(res, "Malformed event received from the server", NULL, NULL);
		ctx->feed_error = CGTP_ERR_PROTOCOL;
		return 1;
	}
	type = cgtp_json_string(cgtp_json_get(root, "type"), NULL);
	if (!type)
		type = ev->event;

	if (ctx->turn && (strcmp(type, "content_block_start") == 0 ||
	                  strcmp(type, "content_block_delta") == 0)) {
		cgtp_err err = strcmp(type, "content_block_start") == 0 ? cgtp_turn_start(ctx->turn, root) :
		                                                          cgtp_turn_delta(ctx->turn, root);

		if (err != CGTP_OK) {
			set_message(res, "Could not collect the response", NULL, NULL);
			ctx->feed_error = err;
			cgtp_json_free(root);
			return 1;
		}
	}
	if (strcmp(type, "content_block_delta") == 0) {
		const cgtp_json *delta = cgtp_json_get(root, "delta");
		const char *dtype = cgtp_json_string(cgtp_json_get(delta, "type"), NULL);
		size_t len = 0;
		const char *text = cgtp_json_string(cgtp_json_get(delta, "text"), &len);

		if (dtype && strcmp(dtype, "text_delta") == 0 && text && len > 0) {
			ctx->emitted_text = 1;
			ctx->callbacks->on_text(ctx->callbacks->userdata, text, len);
		} else if (dtype && strcmp(dtype, "thinking_delta") == 0 && ctx->callbacks->on_thinking) {
			text = cgtp_json_string(cgtp_json_get(delta, "thinking"), &len);
			if (text && len > 0)
				ctx->callbacks->on_thinking(ctx->callbacks->userdata, text, len);
		}
	} else if (strcmp(type, "message_start") == 0) {
		const cgtp_json *usage = cgtp_json_get(cgtp_json_get(root, "message"), "usage");

		read_input_usage(res, usage);
	} else if (strcmp(type, "message_delta") == 0) {
		copy_stop_reason(res, cgtp_json_get(cgtp_json_get(root, "delta"), "stop_reason"));
		res->output_tokens = (long)cgtp_json_number(cgtp_json_get(cgtp_json_get(root, "usage"), "output_tokens"));
	} else if (strcmp(type, "message_stop") == 0) {
		ctx->got_stop = 1;
	} else if (strcmp(type, "error") == 0) {
		const cgtp_json *err = cgtp_json_get(root, "error");
		const char *etype = cgtp_json_string(cgtp_json_get(err, "type"), NULL);
		const char *emsg = cgtp_json_string(cgtp_json_get(err, "message"), NULL);

		ctx->stream_code = error_type_to_code(etype);
		set_message(res, "Anthropic API error (%s): %s", etype ? etype : "unknown",
		            emsg ? emsg : "no details provided");
		cgtp_json_free(root);
		return 1;
	}
	cgtp_json_free(root);
	return 0;
}

static int on_data(void *userdata, long status, const char *ptr, size_t n)
{
	struct send_ctx *ctx = userdata;

	ctx->status = status;
	if (status >= 400 || !ctx->streaming) {
		size_t limit = status >= 400 ? MAX_ERROR_BODY : MAX_BODY;

		if (ctx->body.len + n > limit) {
			ctx->feed_error = CGTP_ERR_PROTOCOL;
			return 1;
		}
		if (cgtp_buf_append(&ctx->body, ptr, n) != CGTP_OK) {
			ctx->feed_error = CGTP_ERR_NOMEM;
			return 1;
		}
		return 0;
	}
	{
		cgtp_err err = cgtp_sse_feed(ctx->sse, ptr, n);

		if (err != CGTP_OK) {
			if (ctx->feed_error == CGTP_OK)
				ctx->feed_error = err == CGTP_ERR_CANCELLED ? CGTP_ERR_PROTOCOL : err;
			return 1;
		}
	}
	return 0;
}

static void describe_http_error(struct send_ctx *ctx, cgtp_provider_result *res)
{
	cgtp_json *root = NULL;
	const char *type = NULL;
	const char *msg = NULL;
	char snippet[160];

	if (ctx->body.len > 0 &&
	    cgtp_json_parse(ctx->body.data, ctx->body.len, &root) == CGTP_OK) {
		const cgtp_json *err = cgtp_json_get(root, "error");

		type = cgtp_json_string(cgtp_json_get(err, "type"), NULL);
		msg = cgtp_json_string(cgtp_json_get(err, "message"), NULL);
	}
	if (!msg) {
		size_t n = ctx->body.len < sizeof snippet - 1 ? ctx->body.len : sizeof snippet - 1;

		memcpy(snippet, ctx->body.data ? ctx->body.data : "", n);
		snippet[n] = '\0';
		msg = snippet[0] ? snippet : "no details provided";
	}
	snprintf(res->message, sizeof res->message, "Anthropic API error (HTTP %ld%s%s): %s",
	         ctx->status, type ? ", " : "", type ? type : "", msg);

	if (ctx->status == 401 || ctx->status == 403)
		res->code = CGTP_ERR_AUTH;
	else if (ctx->status == 429 || ctx->status == 529)
		res->code = CGTP_ERR_RATE_LIMIT;
	else
		res->code = CGTP_ERR_HTTP;
	if (ctx->status == 429 && res->retry_after > 0) {
		size_t used = strlen(res->message);

		snprintf(res->message + used, sizeof res->message - used, " (retry after %ds)",
		         res->retry_after);
	}
	cgtp_json_free(root);
}

static void parse_plain_response(struct send_ctx *ctx, cgtp_provider_result *res)
{
	cgtp_json *root = NULL;
	const cgtp_json *content;
	size_t i;

	if (cgtp_json_parse(ctx->body.data ? ctx->body.data : "", ctx->body.len, &root) != CGTP_OK) {
		res->code = CGTP_ERR_PROTOCOL;
		set_message(res, "Malformed response received from the server", NULL, NULL);
		return;
	}
	content = cgtp_json_get(root, "content");
	if (cgtp_json_typeof(content) != CGTP_JSON_ARRAY) {
		res->code = CGTP_ERR_PROTOCOL;
		set_message(res, "Response contained no content", NULL, NULL);
		cgtp_json_free(root);
		return;
	}
	for (i = 0; i < cgtp_json_size(content); i++) {
		const cgtp_json *block = cgtp_json_at(content, i);
		const char *type = cgtp_json_string(cgtp_json_get(block, "type"), NULL);
		size_t len = 0;
		const char *text = cgtp_json_string(cgtp_json_get(block, "text"), &len);

		if (type && strcmp(type, "text") == 0 && text && len > 0) {
			ctx->emitted_text = 1;
			ctx->callbacks->on_text(ctx->callbacks->userdata, text, len);
		}
	}
	copy_stop_reason(res, cgtp_json_get(root, "stop_reason"));
	if (ctx->turn && strcmp(res->stop_reason, "tool_use") == 0) {
		cgtp_buf turn;

		cgtp_buf_init(&turn);
		if (cgtp_json_write(&turn, content) == CGTP_OK)
			ctx->callbacks->on_tool_turn(ctx->callbacks->userdata, turn.data, turn.len);
		else
			res->code = CGTP_ERR_NOMEM;
		cgtp_buf_free(&turn);
	}
	read_input_usage(res, cgtp_json_get(root, "usage"));
	res->output_tokens = (long)cgtp_json_number(cgtp_json_get(cgtp_json_get(root, "usage"), "output_tokens"));
	cgtp_json_free(root);
}

static void sleep_cancellable(const cgtp_provider_callbacks *callbacks, int seconds)
{
	struct timespec tick = { 0, 100000000L };
	int i;

	for (i = 0; i < seconds * 10 && !is_cancelled(callbacks); i++)
		thrd_sleep(&tick, NULL);
}

/* One HTTP exchange. Fills `res`; returns res->code. */
static cgtp_err attempt_once(cgtp_provider *p, const char *url, const char *api_key,
                             const cgtp_buf *body, int streaming, int with_tools,
                             const cgtp_provider_callbacks *callbacks,
                             const cgtp_overrides *debug, cgtp_provider_result *res,
                             int *emitted_text)
{
	struct send_ctx ctx;
	char key_header[512];
	char version_header[64];
	const char *builtin[5];
	const char *headers[5 + CGTP_OVERRIDE_MAX];
	char lines[CGTP_OVERRIDE_MAX][CGTP_HEADER_LINE];
	cgtp_buf record;
	cgtp_http_response response;
	cgtp_err err;

	memset(&ctx, 0, sizeof ctx);
	memset(res, 0, sizeof *res);
	cgtp_buf_init(&ctx.body);
	ctx.callbacks = callbacks;
	ctx.result = res;
	ctx.streaming = streaming;
	if (with_tools) {
		ctx.turn = calloc(1, sizeof *ctx.turn);
		if (!ctx.turn) {
			res->code = CGTP_ERR_NOMEM;
			set_message(res, "Out of memory", NULL, NULL);
			return res->code;
		}
	}

	if (streaming) {
		ctx.sse = cgtp_sse_new(on_sse_event, &ctx);
		if (!ctx.sse) {
			free(ctx.turn);
			res->code = CGTP_ERR_NOMEM;
			set_message(res, "Out of memory", NULL, NULL);
			return res->code;
		}
	}

	snprintf(key_header, sizeof key_header, "x-api-key: %s", api_key);
	snprintf(version_header, sizeof version_header, "anthropic-version: %s", CGTP_ANTHROPIC_VERSION);
	builtin[0] = key_header;
	builtin[1] = version_header;
	builtin[2] = "content-type: application/json";
	builtin[3] = streaming ? "accept: text/event-stream" : "accept: application/json";
	builtin[4] = NULL;
	cgtp_override_headers(debug, builtin, headers, lines);
	cgtp_buf_init(&record);
	/* The record is a convenience: running out of memory only loses it. */
	if (debug)
		(void)cgtp_debug_request(&record, url, headers, body->data, body->len);
	err = cgtp_http_post(p->http, url, headers, body->data, body->len, on_data, &ctx,
	                     callbacks->is_cancelled, callbacks->userdata, &response);
	memset(key_header, 0, sizeof key_header);
	ctx.status = response.status;
	res->http_status = (int)response.status;
	res->retry_after = response.retry_after;
	*emitted_text = ctx.emitted_text;
	if (debug) {
		(void)cgtp_debug_response(&record, response.status, response.headers, ctx.body.data,
		                          ctx.body.len);
		mtx_lock(&p->lock);
		cgtp_buf_free(&p->exchange);
		p->exchange = record;
		mtx_unlock(&p->lock);
	}

	if (err == CGTP_ERR_CANCELLED) {
		res->code = CGTP_ERR_CANCELLED;
		set_message(res, "Generation stopped", NULL, NULL);
	} else if (ctx.stream_code != CGTP_OK) {
		res->code = ctx.stream_code;
	} else if (ctx.feed_error != CGTP_OK) {
		res->code = ctx.feed_error == CGTP_ERR_NOMEM ? CGTP_ERR_NOMEM : CGTP_ERR_PROTOCOL;
		if (res->message[0] == '\0')
			set_message(res, "Malformed or oversized response received from the server", NULL, NULL);
	} else if (ctx.status >= 400) {
		describe_http_error(&ctx, res);
	} else if (err != CGTP_OK) {
		res->code = err;
		snprintf(res->message, sizeof res->message, "%s: %s",
		         ctx.emitted_text ? "Connection interrupted" : "Network error", response.error);
	} else if (streaming) {
		if (!ctx.got_stop) {
			res->code = CGTP_ERR_NETWORK;
			set_message(res, "Connection interrupted: the stream ended before the response was complete",
			            NULL, NULL);
		} else if (ctx.turn && strcmp(res->stop_reason, "tool_use") == 0) {
			cgtp_buf turn;

			cgtp_buf_init(&turn);
			res->code = cgtp_turn_write(ctx.turn, &turn);
			if (res->code == CGTP_OK)
				callbacks->on_tool_turn(callbacks->userdata, turn.data, turn.len);
			else
				set_message(res, "Malformed tool request received from the server", NULL, NULL);
			cgtp_buf_free(&turn);
		}
	} else {
		parse_plain_response(&ctx, res);
	}
	*emitted_text = ctx.emitted_text;

	cgtp_sse_free(ctx.sse);
	if (ctx.turn)
		cgtp_turn_free(ctx.turn);
	free(ctx.turn);
	cgtp_buf_free(&ctx.body);
	return res->code;
}

static cgtp_err anthropic_send(cgtp_provider *p, const cgtp_chat_request *req,
                               const cgtp_provider_callbacks *callbacks, cgtp_provider_result *res)
{
	char *api_key = NULL;
	char *model = NULL;
	char *url = NULL;
	char *system = NULL;
	cgtp_overrides *debug = NULL;
	int debug_lost = 0;
	int max_tokens;
	int streaming;
	int thinking;
	struct shape shape = { 0, 0, 0 };
	cgtp_buf body;
	cgtp_err err;
	int attempt;
	int emitted = 0;

	if (!p || !req || !callbacks || !callbacks->on_text || !res)
		return CGTP_ERR_INVALID;
	memset(res, 0, sizeof *res);
	cgtp_buf_init(&body);

	mtx_lock(&p->lock);
	api_key = p->api_key ? dup_string(p->api_key) : NULL;
	model = dup_string(p->model);
	url = dup_string(p->base_url);
	system = req->system_prompt ? dup_string(req->system_prompt) :
	         (p->system_prompt ? dup_string(p->system_prompt) : NULL);
	max_tokens = p->max_tokens;
	streaming = p->streaming;
	thinking = p->thinking;
	if (p->debug) {
		debug = malloc(sizeof *debug);
		if (debug)
			*debug = *p->debug;
		else
			debug_lost = 1;
	}
	mtx_unlock(&p->lock);
	/* An overridden value is the user's own; never "fix" it by retrying. */
	if (cgtp_override_get(debug, 1, "thinking"))
		thinking = 0;

	if (!model || !url || debug_lost) {
		err = CGTP_ERR_NOMEM;
		set_message(res, "Out of memory", NULL, NULL);
		goto out;
	}
	if (!api_key) {
		err = CGTP_ERR_AUTH;
		set_message(res, "No API key configured. Set the ANTHROPIC_API_KEY environment variable.",
		            NULL, NULL);
		goto out;
	}
	err = build_body(model, max_tokens, streaming, thinking, &shape, system, req, debug, &body);
	if (err != CGTP_OK) {
		set_message(res, err == CGTP_ERR_INVALID ? "There is no message to send" :
		            "Could not build the request", NULL, NULL);
		goto out;
	}

	for (attempt = 0;; attempt++) {
		if (is_cancelled(callbacks)) {
			err = CGTP_ERR_CANCELLED;
			set_message(res, "Generation stopped", NULL, NULL);
			break;
		}
		err = attempt_once(p, url, api_key, &body, streaming,
		                   req->tool_count > 0 && callbacks->on_tool_turn != NULL, callbacks, debug,
		                   res, &emitted);
		/* Before any text arrived a retry loses nothing; chat requests have no side effects. */
		if ((err == CGTP_ERR_RATE_LIMIT || err == CGTP_ERR_NETWORK) && !emitted &&
		    attempt < CGTP_ANTHROPIC_MAX_RETRIES) {
			int wait = res->retry_after > 0 ? (res->retry_after > 30 ? 30 : res->retry_after) : 2 << attempt;
			char notice[160];

			if (callbacks->on_notice) {
				snprintf(notice, sizeof notice,
				         err == CGTP_ERR_NETWORK ?
				         "Network problem, retrying in %ds (attempt %d of %d). Your message is saved." :
				         "Rate limited or overloaded, retrying in %ds (attempt %d of %d)",
				         wait, attempt + 2, CGTP_ANTHROPIC_MAX_RETRIES + 1);
				callbacks->on_notice(callbacks->userdata, notice);
			}
			sleep_cancellable(callbacks, wait);
			continue;
		}
		if (err == CGTP_ERR_HTTP && res->http_status == 400 && !emitted) {
			if (!shape.follow && is_prefill(req) &&
			    (strstr(res->message, "prefill") || strstr(res->message, "end with a user"))) {
				shape.follow = 1;
			} else if (!shape.strip && (strstr(res->message, "signature") ||
			                            strstr(res->message, "redacted_thinking"))) {
				/* A block the server no longer accepts, e.g. after its model or tools
				 * changed. Without it the turn cannot think either. */
				shape.strip = 1;
				thinking = 0;
			} else if (thinking && !shape.adaptive && strstr(res->message, "adaptive")) {
				shape.adaptive = 1;
			} else if (thinking && strstr(res->message, "thinking")) {
				char notice[700];

				/* Thinking is optional: a model without it must not block chat. */
				thinking = 0;
				shape.strip = 1;
				mtx_lock(&p->lock);
				p->thinking = 0;
				mtx_unlock(&p->lock);
				if (callbacks->on_notice) {
					snprintf(notice, sizeof notice,
					         "Extended thinking was rejected and is now off (/think on to "
					         "retry). %s", res->message);
					callbacks->on_notice(callbacks->userdata, notice);
				}
			} else {
				break;
			}
			cgtp_buf_reset(&body);
			err = build_body(model, max_tokens, streaming, thinking, &shape, system, req, debug,
			                 &body);
			if (err != CGTP_OK)
				break;
			continue;
		}
		break;
	}

out:
	res->code = err;
	cgtp_buf_free(&body);
	if (api_key) {
		memset(api_key, 0, strlen(api_key));
		free(api_key);
	}
	free(model);
	free(url);
	free(system);
	free(debug);
	return err;
}

/* ------------------------------------------------------------------ */
/* Module                                                             */
/* ------------------------------------------------------------------ */

static cgtp_err anthropic_list_models(cgtp_provider *p, cgtp_cancel_fn cancelled,
                                      void *cancel_data, cgtp_buf *out)
{
	char key_header[512];
	char version_header[64];
	const char *headers[3];
	char *url;
	char *tail;
	cgtp_err err;

	mtx_lock(&p->lock);
	url = p->api_key ? malloc(strlen(p->base_url) + 32) : NULL;
	if (url) {
		strcpy(url, p->base_url);
		snprintf(key_header, sizeof key_header, "x-api-key: %s", p->api_key);
	}
	err = p->api_key ? (url ? CGTP_OK : CGTP_ERR_NOMEM) : CGTP_ERR_AUTH;
	mtx_unlock(&p->lock);
	if (err != CGTP_OK)
		return err;
	tail = strstr(url, "/messages");
	if (tail)
		strcpy(tail, "/models?limit=100");
	snprintf(version_header, sizeof version_header, "anthropic-version: %s",
	         CGTP_ANTHROPIC_VERSION);
	headers[0] = key_header;
	headers[1] = version_header;
	headers[2] = NULL;
	err = tail ? cgtp_http_list_ids(p->http, url, headers, cancelled, cancel_data, out) :
	             CGTP_ERR_UNSUPPORTED;
	memset(key_header, 0, sizeof key_header);
	free(url);
	return err;
}

static cgtp_err anthropic_init(cgtp_loader *host)
{
	(void)host;
	return cgtp_http_global_init();
}

static void anthropic_shutdown(void)
{
	cgtp_http_global_cleanup();
}

static const cgtp_provider_iface anthropic_iface = {
	"Anthropic",
	anthropic_create,
	anthropic_destroy,
	anthropic_set_api_key,
	anthropic_set_model,
	anthropic_send,
	anthropic_cancel,
	1,
	anthropic_set_thinking,
	anthropic_set_debug,
	anthropic_describe,
	anthropic_list_models
};

static const cgtp_module_info anthropic_info = {
	CGTP_MODULE_ABI_VERSION,
	CGTP_MODULE_PROVIDER,
	CGTP_ANTHROPIC_MODULE_NAME,
	CGTP_PROVIDER_IFACE_VERSION,
	anthropic_init,
	anthropic_shutdown,
	&anthropic_iface
};

CGTP_MODULE_ENTRY(&anthropic_info)
