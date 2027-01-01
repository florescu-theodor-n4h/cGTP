/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Secondary provider for OpenAI compatible chat completion servers
 * (OpenAI, Ollama and others). Text chat only: no tools.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <threads.h>

#include "http.h"
#include "json.h"
#include "provider.h"
#include "stream.h"

#define DEFAULT_URL "http://localhost:11434/v1/chat/completions"
#define DEFAULT_MODEL "llama3.2"
#define MAX_BODY (32u * 1024u * 1024u)

struct cgtp_provider {
	mtx_t lock;
	cgtp_http *http;
	char *api_key; /* local servers need none */
	char *model;
	char *system_prompt;
	char *url;
	int max_tokens;
	int streaming;
	cgtp_overrides *debug; /* NULL: no overrides, nothing recorded */
	cgtp_buf exchange;
};

struct reply {
	const cgtp_provider_callbacks *callbacks;
	cgtp_provider_result *result;
	cgtp_sse *sse;
	cgtp_buf body;
	int streaming;
	int finished;
};

static char *dup_string(const char *s)
{
	char *d = s ? malloc(strlen(s) + 1) : NULL;

	if (d)
		strcpy(d, s);
	return d;
}

static cgtp_err replace(cgtp_provider *p, char **field, const char *value)
{
	char *copy = dup_string(value);

	if (value && !copy)
		return CGTP_ERR_NOMEM;
	mtx_lock(&p->lock);
	free(*field);
	*field = copy;
	mtx_unlock(&p->lock);
	return CGTP_OK;
}

static cgtp_err set_api_key(cgtp_provider *p, const char *api_key)
{
	/* Line breaks would allow extra HTTP headers. */
	if (api_key && strpbrk(api_key, "\r\n "))
		return CGTP_ERR_AUTH;
	return replace(p, &p->api_key, api_key && *api_key ? api_key : NULL);
}

static cgtp_err set_model(cgtp_provider *p, const char *model)
{
	return model && *model ? replace(p, &p->model, model) : CGTP_ERR_INVALID;
}

static void destroy(cgtp_provider *p)
{
	if (!p)
		return;
	cgtp_http_free(p->http);
	free(p->api_key);
	free(p->model);
	free(p->system_prompt);
	free(p->url);
	free(p->debug);
	cgtp_buf_free(&p->exchange);
	mtx_destroy(&p->lock);
	free(p);
}

static cgtp_err create(const cgtp_provider_config *config, cgtp_provider **out)
{
	cgtp_provider *p;
	cgtp_err err;

	if (!config || !out || config->max_tokens <= 0)
		return CGTP_ERR_INVALID;
	*out = NULL;
	p = calloc(1, sizeof *p);
	if (!p)
		return CGTP_ERR_NOMEM;
	if (mtx_init(&p->lock, mtx_plain) != thrd_success) {
		free(p);
		return CGTP_ERR_INTERNAL;
	}
	p->max_tokens = config->max_tokens;
	p->streaming = config->streaming;
	p->http = cgtp_http_new();
	p->model = dup_string(config->model && *config->model ? config->model : DEFAULT_MODEL);
	p->url = dup_string(config->base_url && *config->base_url ? config->base_url : DEFAULT_URL);
	if (config->system_prompt && *config->system_prompt)
		p->system_prompt = dup_string(config->system_prompt);
	err = !p->http || !p->model || !p->url ||
	      (config->system_prompt && *config->system_prompt && !p->system_prompt) ?
	      CGTP_ERR_NOMEM : set_api_key(p, config->api_key);
	if (err != CGTP_OK) {
		destroy(p);
		return err;
	}
	*out = p;
	return CGTP_OK;
}

static cgtp_err append_message(cgtp_buf *out, const char *role, const char *text, size_t len,
                               const char *separator)
{
	cgtp_err err = cgtp_buf_append_str(out, separator);

	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, "{\"role\":");
	if (err == CGTP_OK)
		err = cgtp_json_write_string(out, role, strlen(role));
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, ",\"content\":");
	if (err == CGTP_OK)
		err = cgtp_json_write_string(out, text, len);
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, "}");
	return err;
}

/* Called with the provider lock held. */
static cgtp_err build_body(const cgtp_provider *p, const cgtp_chat_request *req, cgtp_buf *out)
{
	const char *system = req->system_prompt ? req->system_prompt : p->system_prompt;
	const char *separator = "";
	char num[96];
	size_t i;
	cgtp_err err;

	err = cgtp_buf_append_str(out, "{\"model\":");
	if (err == CGTP_OK)
		err = cgtp_json_write_string(out, p->model, strlen(p->model));
	if (err == CGTP_OK && !cgtp_override_get(p->debug, 1, "max_tokens") &&
	    !cgtp_override_get(p->debug, 1, "max_completion_tokens")) {
		snprintf(num, sizeof num, ",\"%s\":%d",
		         strstr(p->url, "api.openai.com") ? "max_completion_tokens" : "max_tokens",
		         p->max_tokens);
		err = cgtp_buf_append_str(out, num);
	}
	snprintf(num, sizeof num, ",\"stream\":%s,\"messages\":[", p->streaming ? "true" : "false");
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, num);
	if (err == CGTP_OK && system && *system) {
		err = append_message(out, "system", system, strlen(system), separator);
		separator = ",";
	}
	for (i = 0; err == CGTP_OK && i < req->count; i++) {
		const cgtp_chat_message *m = &req->messages[i];

		if (m->len == 0 || m->content_json)
			continue;
		err = append_message(out, m->role, m->text, m->len, separator);
		separator = ",";
	}
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, "]}");
	if (err == CGTP_OK)
		err = cgtp_override_body(p->debug, out);
	return err;
}

/* Reads one choice, which carries "delta" when streamed, "message" if not. */
static void take_choice(struct reply *r, const cgtp_json *root, const char *key)
{
	const cgtp_json *choice = cgtp_json_at(cgtp_json_get(root, "choices"), 0);
	const char *reason = cgtp_json_string(cgtp_json_get(choice, "finish_reason"), NULL);
	const cgtp_json *usage = cgtp_json_get(root, "usage");
	size_t len = 0;
	const char *text = cgtp_json_string(cgtp_json_get(cgtp_json_get(choice, key), "content"), &len);

	if (text && len > 0)
		r->callbacks->on_text(r->callbacks->userdata, text, len);
	if (reason) {
		r->finished = 1;
		snprintf(r->result->stop_reason, sizeof r->result->stop_reason, "%s",
		         strcmp(reason, "length") == 0 ? "max_tokens" : "end_turn");
	}
	if (cgtp_json_typeof(usage) == CGTP_JSON_OBJECT) {
		r->result->input_tokens = (long)cgtp_json_number(cgtp_json_get(usage, "prompt_tokens"));
		r->result->output_tokens = (long)cgtp_json_number(cgtp_json_get(usage, "completion_tokens"));
	}
}

static int on_event(void *userdata, const cgtp_sse_event *ev)
{
	struct reply *r = userdata;
	cgtp_json *root = NULL;
	const char *error;

	if (strcmp(ev->data, "[DONE]") == 0) {
		r->finished = 1;
		return 0;
	}
	if (cgtp_json_parse(ev->data, ev->data_len, &root) != CGTP_OK) {
		snprintf(r->result->message, sizeof r->result->message,
		         "Malformed event received from the server");
		return 1;
	}
	error = cgtp_json_string(cgtp_json_get(cgtp_json_get(root, "error"), "message"), NULL);
	if (error)
		snprintf(r->result->message, sizeof r->result->message, "API error: %s", error);
	else
		take_choice(r, root, "delta");
	cgtp_json_free(root);
	return error != NULL;
}

static int on_data(void *userdata, long status, const char *data, size_t len)
{
	struct reply *r = userdata;

	if (status < 400 && r->streaming)
		return cgtp_sse_feed(r->sse, data, len) != CGTP_OK;
	return r->body.len + len > MAX_BODY || cgtp_buf_append(&r->body, data, len) != CGTP_OK;
}

static void finish(struct reply *r, cgtp_err err, const cgtp_http_response *http)
{
	cgtp_provider_result *res = r->result;
	cgtp_json *root = NULL;

	res->code = err;
	if (err == CGTP_ERR_CANCELLED) {
		snprintf(res->message, sizeof res->message, "Generation stopped");
	} else if (http->status >= 400) {
		const char *why = NULL;

		if (r->body.len && cgtp_json_parse(r->body.data, r->body.len, &root) == CGTP_OK)
			why = cgtp_json_string(cgtp_json_get(cgtp_json_get(root, "error"), "message"), NULL);
		res->code = http->status == 401 || http->status == 403 ? CGTP_ERR_AUTH :
		            http->status == 429 ? CGTP_ERR_RATE_LIMIT : CGTP_ERR_HTTP;
		snprintf(res->message, sizeof res->message, "API error (HTTP %ld): %s", http->status,
		         why ? why : r->body.data ? r->body.data : "no details provided");
	} else if (err == CGTP_ERR_NETWORK) {
		snprintf(res->message, sizeof res->message, "Network error: %s", http->error);
	} else if (err == CGTP_OK && !r->streaming) {
		if (r->body.len && cgtp_json_parse(r->body.data, r->body.len, &root) == CGTP_OK) {
			take_choice(r, root, "message");
		} else {
			res->code = CGTP_ERR_PROTOCOL;
			snprintf(res->message, sizeof res->message, "Malformed response received from the server");
		}
	} else if (err == CGTP_OK && !r->finished) {
		res->code = CGTP_ERR_NETWORK;
		snprintf(res->message, sizeof res->message, "Connection interrupted before the reply ended");
	}
	cgtp_json_free(root);
}

static cgtp_err send_request(cgtp_provider *p, const cgtp_chat_request *req,
                             const cgtp_provider_callbacks *callbacks, cgtp_provider_result *res)
{
	const char *builtin[3];
	const char *headers[3 + CGTP_OVERRIDE_MAX];
	char lines[CGTP_OVERRIDE_MAX][CGTP_HEADER_LINE];
	cgtp_overrides *debug = NULL;
	cgtp_buf record;
	cgtp_http_response http;
	struct reply r = { 0 };
	cgtp_buf body;
	cgtp_buf auth;
	char *url;
	cgtp_err err;

	if (!p || !req || !callbacks || !callbacks->on_text || !res)
		return CGTP_ERR_INVALID;
	memset(res, 0, sizeof *res);
	memset(&http, 0, sizeof http);
	cgtp_buf_init(&body);
	cgtp_buf_init(&auth);
	cgtp_buf_init(&record);
	r.callbacks = callbacks;
	r.result = res;

	mtx_lock(&p->lock);
	r.streaming = p->streaming;
	url = dup_string(p->url);
	err = url ? build_body(p, req, &body) : CGTP_ERR_NOMEM;
	if (err == CGTP_OK && p->debug) {
		debug = malloc(sizeof *debug);
		if (debug)
			*debug = *p->debug;
		else
			err = CGTP_ERR_NOMEM;
	}
	if (err == CGTP_OK && p->api_key) {
		err = cgtp_buf_append_str(&auth, "authorization: Bearer ");
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(&auth, p->api_key);
	}
	mtx_unlock(&p->lock);

	if (err == CGTP_OK && r.streaming) {
		r.sse = cgtp_sse_new(on_event, &r);
		if (!r.sse)
			err = CGTP_ERR_NOMEM;
	}
	if (err == CGTP_OK) {
		builtin[0] = "content-type: application/json";
		builtin[1] = auth.len ? auth.data : NULL;
		builtin[2] = NULL;
		cgtp_override_headers(debug, builtin, headers, lines);
		if (debug)
			(void)cgtp_debug_request(&record, url, headers, body.data, body.len);
		err = cgtp_http_post(p->http, url, headers, body.data, body.len, on_data, &r,
		                     callbacks->is_cancelled, callbacks->userdata, &http);
		res->http_status = (int)http.status;
		res->retry_after = http.retry_after;
		finish(&r, err, &http);
		err = res->code;
		if (debug) {
			(void)cgtp_debug_response(&record, http.status, http.headers, r.body.data,
			                          r.body.len);
			mtx_lock(&p->lock);
			cgtp_buf_free(&p->exchange);
			p->exchange = record;
			cgtp_buf_init(&record);
			mtx_unlock(&p->lock);
		}
	} else {
		res->code = err;
		snprintf(res->message, sizeof res->message, "Could not build the request");
	}
	cgtp_sse_free(r.sse);
	cgtp_buf_free(&r.body);
	cgtp_buf_free(&body);
	if (auth.data)
		memset(auth.data, 0, auth.len);
	cgtp_buf_free(&auth);
	cgtp_buf_free(&record);
	free(debug);
	free(url);
	return err;
}

static void cancel(cgtp_provider *p)
{
	cgtp_http_wake(p->http);
}

static cgtp_err set_thinking(cgtp_provider *p, int budget)
{
	(void)p;
	return budget == 0 ? CGTP_OK : CGTP_ERR_UNSUPPORTED;
}

static cgtp_err set_debug(cgtp_provider *p, const cgtp_overrides *overrides)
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

static cgtp_err describe_exchange(cgtp_provider *p, cgtp_buf *out)
{
	cgtp_err err = CGTP_ERR_NOT_FOUND;

	mtx_lock(&p->lock);
	if (p->exchange.len)
		err = cgtp_buf_append(out, p->exchange.data, p->exchange.len);
	mtx_unlock(&p->lock);
	return err;
}

static cgtp_err list_models(cgtp_provider *p, cgtp_cancel_fn cancelled, void *cancel_data,
                            cgtp_buf *out)
{
	const char *headers[2];
	cgtp_buf auth;
	char *url;
	char *tail = NULL;
	cgtp_err err = CGTP_OK;

	cgtp_buf_init(&auth);
	mtx_lock(&p->lock);
	url = malloc(strlen(p->url) + 16);
	if (url)
		strcpy(url, p->url);
	if (p->api_key) {
		err = cgtp_buf_append_str(&auth, "authorization: Bearer ");
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(&auth, p->api_key);
	}
	mtx_unlock(&p->lock);
	if (url)
		tail = strstr(url, "/chat/completions");
	if (!url)
		err = CGTP_ERR_NOMEM;
	else if (err == CGTP_OK && !tail)
		err = CGTP_ERR_UNSUPPORTED;
	if (err == CGTP_OK) {
		strcpy(tail, "/models");
		headers[0] = auth.data;
		headers[1] = NULL;
		err = cgtp_http_list_ids(p->http, url, headers, cancelled, cancel_data, out);
	}
	if (auth.data)
		memset(auth.data, 0, auth.len);
	cgtp_buf_free(&auth);
	free(url);
	return err;
}

static cgtp_err module_init(cgtp_loader *host)
{
	(void)host;
	return cgtp_http_global_init();
}

static const cgtp_provider_iface openai_iface = {
	"OpenAI compatible",
	create,
	destroy,
	set_api_key,
	set_model,
	send_request,
	cancel,
	0,
	set_thinking,
	set_debug,
	describe_exchange,
	list_models
};

static const cgtp_module_info openai_info = {
	CGTP_MODULE_ABI_VERSION,
	CGTP_MODULE_PROVIDER,
	"provider_openai",
	CGTP_PROVIDER_IFACE_VERSION,
	module_init,
	cgtp_http_global_cleanup,
	&openai_iface
};

CGTP_MODULE_ENTRY(&openai_info)
