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

#include <curl/curl.h>

#include "json.h"
#include "provider.h"
#include "stream.h"

#define MAX_ERROR_BODY (256u * 1024u)
#define MAX_BODY (32u * 1024u * 1024u)

struct cgtp_provider {
	mtx_t lock;
	CURLM *active; /* multi handle of the request in flight, for wake-ups */
	char *api_key;
	char *model;
	char *system_prompt;
	char *base_url;
	int max_tokens;
	int streaming;
};

struct send_ctx {
	CURL *easy;
	const cgtp_provider_callbacks *callbacks;
	cgtp_provider_result *result;
	cgtp_sse *sse;
	cgtp_buf body;
	int streaming;
	long status;
	int retry_after;
	int got_stop;
	int emitted_text;
	int abort;
	cgtp_err stream_code;
	cgtp_err feed_error;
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
	p->max_tokens = config->max_tokens;
	p->streaming = config->streaming;
	p->model = dup_string(config->model && *config->model ? config->model : CGTP_ANTHROPIC_DEFAULT_MODEL);
	p->base_url = dup_string(config->base_url && *config->base_url ? config->base_url :
	                         CGTP_ANTHROPIC_DEFAULT_URL);
	p->system_prompt = config->system_prompt && *config->system_prompt ?
	                   dup_string(config->system_prompt) : NULL;
	if (!p->model || !p->base_url || (config->system_prompt && *config->system_prompt && !p->system_prompt)) {
		provider_free_strings(p);
		mtx_destroy(&p->lock);
		free(p);
		return CGTP_ERR_NOMEM;
	}
	if (config->api_key && *config->api_key) {
		err = anthropic_set_api_key(p, config->api_key);
		if (err != CGTP_OK) {
			provider_free_strings(p);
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
	mtx_lock(&p->lock);
	if (p->active)
		curl_multi_wakeup(p->active);
	mtx_unlock(&p->lock);
}

static int is_cancelled(const cgtp_provider_callbacks *callbacks)
{
	return callbacks->is_cancelled && callbacks->is_cancelled(callbacks->userdata);
}

/* ------------------------------------------------------------------ */
/* Request body                                                       */
/* ------------------------------------------------------------------ */

static cgtp_err build_body(const char *model, int max_tokens, int streaming, const char *system,
                           const cgtp_chat_request *req, cgtp_buf *out)
{
	char num[32];
	size_t i;
	size_t used = 0;
	cgtp_err err;

	err = cgtp_buf_append_str(out, "{\"model\":");
	if (err == CGTP_OK)
		err = cgtp_json_write_string(out, model, strlen(model));
	if (err == CGTP_OK) {
		snprintf(num, sizeof num, ",\"max_tokens\":%d", max_tokens);
		err = cgtp_buf_append_str(out, num);
	}
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, streaming ? ",\"stream\":true" : ",\"stream\":false");
	if (err == CGTP_OK && system && *system) {
		err = cgtp_buf_append_str(out, ",\"system\":");
		if (err == CGTP_OK)
			err = cgtp_json_write_string(out, system, strlen(system));
	}
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, ",\"messages\":[");
	for (i = 0; err == CGTP_OK && i < req->count; i++) {
		const cgtp_chat_message *m = &req->messages[i];

		if (m->len == 0)
			continue;
		if (used++ > 0)
			err = cgtp_buf_append_str(out, ",");
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(out, "{\"role\":");
		if (err == CGTP_OK)
			err = cgtp_json_write_string(out, m->role, strlen(m->role));
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(out, ",\"content\":");
		if (err == CGTP_OK)
			err = cgtp_json_write_string(out, m->text, m->len);
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(out, "}");
	}
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, "]}");
	if (err == CGTP_OK && used == 0)
		err = CGTP_ERR_INVALID;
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

	if (strcmp(type, "content_block_delta") == 0) {
		const cgtp_json *delta = cgtp_json_get(root, "delta");
		const char *dtype = cgtp_json_string(cgtp_json_get(delta, "type"), NULL);
		size_t len = 0;
		const char *text = cgtp_json_string(cgtp_json_get(delta, "text"), &len);

		if (dtype && strcmp(dtype, "text_delta") == 0 && text && len > 0) {
			ctx->emitted_text = 1;
			ctx->callbacks->on_text(ctx->callbacks->userdata, text, len);
		}
	} else if (strcmp(type, "message_start") == 0) {
		const cgtp_json *usage = cgtp_json_get(cgtp_json_get(root, "message"), "usage");

		res->input_tokens = (long)cgtp_json_number(cgtp_json_get(usage, "input_tokens"));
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

static size_t on_write(char *ptr, size_t size, size_t nmemb, void *userdata)
{
	struct send_ctx *ctx = userdata;
	size_t n = size * nmemb;

	if (ctx->status == 0)
		curl_easy_getinfo(ctx->easy, CURLINFO_RESPONSE_CODE, &ctx->status);

	if (ctx->status >= 400 || !ctx->streaming) {
		size_t limit = ctx->status >= 400 ? MAX_ERROR_BODY : MAX_BODY;

		if (ctx->body.len + n > limit) {
			ctx->abort = 1;
			ctx->feed_error = CGTP_ERR_PROTOCOL;
			return 0;
		}
		if (cgtp_buf_append(&ctx->body, ptr, n) != CGTP_OK) {
			ctx->abort = 1;
			ctx->feed_error = CGTP_ERR_NOMEM;
			return 0;
		}
		return n;
	}
	{
		cgtp_err err = cgtp_sse_feed(ctx->sse, ptr, n);

		if (err != CGTP_OK) {
			ctx->abort = 1;
			if (ctx->feed_error == CGTP_OK)
				ctx->feed_error = err == CGTP_ERR_CANCELLED ? CGTP_ERR_PROTOCOL : err;
			return 0;
		}
	}
	return n;
}

static int header_is(const char *line, size_t n, const char *lowercase_name)
{
	size_t len = strlen(lowercase_name);
	size_t i;

	if (n <= len || line[len] != ':')
		return 0;
	for (i = 0; i < len; i++) {
		if (tolower((unsigned char)line[i]) != lowercase_name[i])
			return 0;
	}
	return 1;
}

static size_t on_header(char *buffer, size_t size, size_t nitems, void *userdata)
{
	struct send_ctx *ctx = userdata;
	size_t n = size * nitems;

	if (header_is(buffer, n, "retry-after")) {
		char tmp[32];
		size_t start = 12;
		size_t len;
		char *end;
		long secs;

		while (start < n && isspace((unsigned char)buffer[start]))
			start++;
		len = n - start < sizeof tmp - 1 ? n - start : sizeof tmp - 1;
		memcpy(tmp, buffer + start, len);
		tmp[len] = '\0';
		secs = strtol(tmp, &end, 10);
		if (end != tmp && secs > 0 && secs < 86400)
			ctx->retry_after = (int)secs;
	}
	return n;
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
	res->input_tokens = (long)cgtp_json_number(cgtp_json_get(cgtp_json_get(root, "usage"), "input_tokens"));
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
                             const cgtp_buf *body, int streaming,
                             const cgtp_provider_callbacks *callbacks,
                             cgtp_provider_result *res, int *emitted_text)
{
	struct send_ctx ctx;
	char errbuf[CURL_ERROR_SIZE];
	struct curl_slist *headers = NULL;
	char header[512];
	CURL *easy = NULL;
	CURLM *multi = NULL;
	CURLMcode mc = CURLM_OK;
	CURLcode rc = CURLE_OK;
	int found = 0;
	int cancelled = 0;
	int running = 1;

	memset(&ctx, 0, sizeof ctx);
	memset(res, 0, sizeof *res);
	cgtp_buf_init(&ctx.body);
	ctx.callbacks = callbacks;
	ctx.result = res;
	ctx.streaming = streaming;
	errbuf[0] = '\0';

	if (streaming) {
		ctx.sse = cgtp_sse_new(on_sse_event, &ctx);
		if (!ctx.sse) {
			res->code = CGTP_ERR_NOMEM;
			set_message(res, "Out of memory", NULL, NULL);
			return res->code;
		}
	}

	easy = curl_easy_init();
	multi = curl_multi_init();
	if (!easy || !multi) {
		res->code = CGTP_ERR_NETWORK;
		set_message(res, "Could not initialise the HTTP client", NULL, NULL);
		goto out;
	}
	ctx.easy = easy;

	snprintf(header, sizeof header, "x-api-key: %s", api_key);
	headers = curl_slist_append(headers, header);
	snprintf(header, sizeof header, "anthropic-version: %s", CGTP_ANTHROPIC_VERSION);
	headers = curl_slist_append(headers, header);
	headers = curl_slist_append(headers, "content-type: application/json");
	headers = curl_slist_append(headers, streaming ? "accept: text/event-stream" : "accept: application/json");
	if (!headers) {
		res->code = CGTP_ERR_NOMEM;
		set_message(res, "Out of memory", NULL, NULL);
		goto out;
	}

	curl_easy_setopt(easy, CURLOPT_URL, url);
	curl_easy_setopt(easy, CURLOPT_POST, 1L);
	curl_easy_setopt(easy, CURLOPT_POSTFIELDS, body->data);
	curl_easy_setopt(easy, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)body->len);
	curl_easy_setopt(easy, CURLOPT_HTTPHEADER, headers);
	curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, on_write);
	curl_easy_setopt(easy, CURLOPT_WRITEDATA, &ctx);
	curl_easy_setopt(easy, CURLOPT_HEADERFUNCTION, on_header);
	curl_easy_setopt(easy, CURLOPT_HEADERDATA, &ctx);
	curl_easy_setopt(easy, CURLOPT_ERRORBUFFER, errbuf);
	curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(easy, CURLOPT_USERAGENT, "cgtp/0.1");
	curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT, 30L);
	curl_easy_setopt(easy, CURLOPT_LOW_SPEED_LIMIT, 1L);
	curl_easy_setopt(easy, CURLOPT_LOW_SPEED_TIME, 120L);
	curl_easy_setopt(easy, CURLOPT_PROTOCOLS_STR, "http,https");
	curl_multi_add_handle(multi, easy);
	mtx_lock(&p->lock);
	p->active = multi;
	mtx_unlock(&p->lock);

	while (running) {
		mc = curl_multi_perform(multi, &running);
		if (mc != CURLM_OK || ctx.abort)
			break;
		if (is_cancelled(callbacks)) {
			cancelled = 1;
			break;
		}
		if (running) {
			mc = curl_multi_poll(multi, NULL, 0, 100, NULL);
			if (mc != CURLM_OK)
				break;
		}
	}
	if (!cancelled && is_cancelled(callbacks))
		cancelled = 1;

	{
		int pending;
		CURLMsg *msg;

		while ((msg = curl_multi_info_read(multi, &pending)) != NULL) {
			if (msg->msg == CURLMSG_DONE && msg->easy_handle == easy) {
				rc = msg->data.result;
				found = 1;
			}
		}
	}
	if (ctx.status == 0)
		curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &ctx.status);
	res->http_status = (int)ctx.status;
	res->retry_after = ctx.retry_after;
	*emitted_text = ctx.emitted_text;

	if (cancelled) {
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
	} else if (mc != CURLM_OK || !found || rc != CURLE_OK) {
		const char *why = errbuf[0] ? errbuf : (rc != CURLE_OK ? curl_easy_strerror(rc) :
		                                        curl_multi_strerror(mc));

		res->code = CGTP_ERR_NETWORK;
		snprintf(res->message, sizeof res->message, "%s: %s",
		         ctx.emitted_text ? "Connection interrupted" : "Network error", why);
	} else if (streaming) {
		if (!ctx.got_stop) {
			res->code = CGTP_ERR_NETWORK;
			set_message(res, "Connection interrupted: the stream ended before the response was complete",
			            NULL, NULL);
		}
	} else {
		parse_plain_response(&ctx, res);
	}
	*emitted_text = ctx.emitted_text;

out:
	mtx_lock(&p->lock);
	p->active = NULL;
	mtx_unlock(&p->lock);
	if (multi && easy)
		curl_multi_remove_handle(multi, easy);
	if (easy)
		curl_easy_cleanup(easy);
	if (multi)
		curl_multi_cleanup(multi);
	curl_slist_free_all(headers);
	cgtp_sse_free(ctx.sse);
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
	int max_tokens;
	int streaming;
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
	mtx_unlock(&p->lock);

	if (!model || !url) {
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
	err = build_body(model, max_tokens, streaming, system, req, &body);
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
		err = attempt_once(p, url, api_key, &body, streaming, callbacks, res, &emitted);
		if (err == CGTP_ERR_RATE_LIMIT && !emitted && attempt < CGTP_ANTHROPIC_MAX_RETRIES) {
			int wait = res->retry_after > 0 ? (res->retry_after > 30 ? 30 : res->retry_after) : 2 << attempt;
			char notice[160];

			if (callbacks->on_notice) {
				snprintf(notice, sizeof notice,
				         "Rate limited or overloaded, retrying in %ds (attempt %d of %d)",
				         wait, attempt + 2, CGTP_ANTHROPIC_MAX_RETRIES + 1);
				callbacks->on_notice(callbacks->userdata, notice);
			}
			sleep_cancellable(callbacks, wait);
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
	return err;
}

/* ------------------------------------------------------------------ */
/* Module                                                             */
/* ------------------------------------------------------------------ */

static cgtp_err anthropic_init(cgtp_loader *host)
{
	(void)host;
	return curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK ? CGTP_OK : CGTP_ERR_MODULE;
}

static void anthropic_shutdown(void)
{
	curl_global_cleanup();
}

static const cgtp_provider_iface anthropic_iface = {
	"Anthropic",
	anthropic_create,
	anthropic_destroy,
	anthropic_set_api_key,
	anthropic_set_model,
	anthropic_send,
	anthropic_cancel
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
