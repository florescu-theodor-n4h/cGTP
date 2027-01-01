/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Provider module ABI. A provider turns a conversation into a streamed
 * model response. Providers are loaded at runtime and never touch the
 * terminal or the conversation storage.
 *
 * Threading contract
 *  - create/destroy/set_* are called from the UI thread while no request
 *    is in flight.
 *  - send() blocks and runs on the API worker thread; its callbacks are
 *    invoked on that same thread and must be quick.
 *  - cancel() may be called from any thread at any time. It is only a hint
 *    that wakes blocking waits; the authoritative cancellation state is
 *    callbacks->is_cancelled(), which send() must poll regularly (at least
 *    every few hundred milliseconds) and honour by returning
 *    CGTP_ERR_CANCELLED. Providers must not latch cancel() themselves, so a
 *    late cancel can never abort the next request.
 */
#ifndef CGTP_PROVIDER_H
#define CGTP_PROVIDER_H

#include <stddef.h>

#include "debug.h"
#include "module.h"
#include "toolhost.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CGTP_PROVIDER_IFACE_VERSION 5u

typedef struct cgtp_provider cgtp_provider;

typedef struct cgtp_provider_config {
	const char *api_key;       /* may be NULL; can be set later */
	const char *model;
	int max_tokens;
	const char *system_prompt; /* may be NULL or empty */
	const char *base_url;      /* NULL selects the provider default */
	int streaming;             /* non-zero: use server-sent events */
	int thinking_budget;       /* tokens for extended thinking, 0: off */
} cgtp_provider_config;

typedef struct cgtp_chat_message {
	const char *role; /* "user" or "assistant" */
	const char *text;
	size_t len;
	/* When set, a JSON array of content blocks sent instead of `text`. */
	const char *content_json;
} cgtp_chat_message;

typedef struct cgtp_chat_request {
	const cgtp_chat_message *messages;
	size_t count;
	const char *system_prompt; /* NULL: use the configured one */
	const cgtp_tool_def *tools;
	size_t tool_count;
} cgtp_chat_request;

typedef struct cgtp_provider_callbacks {
	void *userdata;
	/* Incremental assistant text (UTF-8, may split characters never). */
	void (*on_text)(void *userdata, const char *text, size_t len);
	/* Optional progress message, e.g. "rate limited, retrying in 5s". */
	void (*on_notice)(void *userdata, const char *message);
	/* Returns non-zero once the user asked to stop this request. May be NULL. */
	int (*is_cancelled)(void *userdata);
	/* The model stopped to use tools: `content_json` is the complete
	 * content array of its turn, to be replayed with the results. May be
	 * NULL when the request offered no tools. */
	void (*on_tool_turn)(void *userdata, const char *content_json, size_t len);
	/* Incremental extended thinking text. May be NULL. */
	void (*on_thinking)(void *userdata, const char *text, size_t len);
} cgtp_provider_callbacks;

typedef struct cgtp_provider_result {
	cgtp_err code;         /* same value send() returns */
	int http_status;       /* 0 when no response was received */
	int retry_after;       /* seconds suggested by the server, 0 if unknown */
	long input_tokens;
	long output_tokens;
	/* Prompt caching, priced differently; not part of input_tokens. */
	long cache_read_tokens;
	long cache_write_tokens;
	char stop_reason[32];  /* e.g. "end_turn", "max_tokens" */
	char message[512];     /* human readable error, empty on success */
} cgtp_provider_result;

typedef struct cgtp_provider_iface {
	const char *display_name;
	cgtp_err (*create)(const cgtp_provider_config *config, cgtp_provider **out);
	void (*destroy)(cgtp_provider *provider);
	cgtp_err (*set_api_key)(cgtp_provider *provider, const char *api_key);
	cgtp_err (*set_model)(cgtp_provider *provider, const char *model);
	cgtp_err (*send)(cgtp_provider *provider, const cgtp_chat_request *request,
	                 const cgtp_provider_callbacks *callbacks, cgtp_provider_result *result);
	void (*cancel)(cgtp_provider *provider);
	int supports_tools; /* handles request tools and on_tool_turn */
	/* 0 turns thinking off; CGTP_ERR_UNSUPPORTED if the provider has none.
	 * A provider may switch it off itself when the server rejects it. */
	cgtp_err (*set_thinking)(cgtp_provider *provider, int budget);
	/* Copies the overrides and records each exchange; NULL turns both off. */
	cgtp_err (*set_debug)(cgtp_provider *provider, const cgtp_overrides *overrides);
	/* Appends the last exchange; CGTP_ERR_NOT_FOUND when none was recorded.
	 * May be called from any thread. */
	cgtp_err (*describe_exchange)(cgtp_provider *provider, cgtp_buf *out);
	/* Appends the ids of the models the server offers, one per line.
	 * Blocks; called while no request is in flight. May be NULL. */
	cgtp_err (*list_models)(cgtp_provider *provider, cgtp_cancel_fn cancelled, void *cancel_data,
	                        cgtp_buf *out);
} cgtp_provider_iface;

#ifdef __cplusplus
}
#endif

#endif /* CGTP_PROVIDER_H */
