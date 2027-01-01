/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Background request worker. Runs provider->send() on a dedicated C11
 * thread and hands results to the UI thread through a thread-safe queue.
 *
 * Ownership: the API object borrows the provider interface and instance;
 * the caller destroys the provider only after cgtp_api_free() returned.
 * Every event returned by cgtp_api_poll() must be released with
 * cgtp_api_event_free().
 */
#ifndef CGTP_API_H
#define CGTP_API_H

#include "provider.h"
#include "toolhost.h"
#include "usage.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum cgtp_api_event_type {
	CGTP_API_EV_TEXT = 1,   /* text: assistant text chunk */
	CGTP_API_EV_NOTICE,     /* text: progress message (e.g. retrying) */
	CGTP_API_EV_THINKING,   /* text: extended thinking chunk */
	CGTP_API_EV_APPROVAL,   /* text: what the user must allow or deny */
	CGTP_API_EV_TOOL,       /* text: "name\tinput JSON" of a tool call */
	CGTP_API_EV_DONE,       /* result: finished successfully */
	CGTP_API_EV_ERROR,      /* result: failed or cancelled (terminal) */
	CGTP_API_EV_SPEND       /* the reply passed limits.warn; it goes on */
} cgtp_api_event_type;

typedef struct cgtp_api_event {
	cgtp_api_event_type type;
	unsigned generation;
	char *text;
	size_t len;
	cgtp_provider_result result;
} cgtp_api_event;

typedef struct cgtp_api cgtp_api;

CGTP_API cgtp_err cgtp_api_new(const cgtp_provider_iface *iface, cgtp_provider *provider,
                               cgtp_api **out);

/* Cancels a running request, joins the worker and releases everything. */
CGTP_API void cgtp_api_free(cgtp_api *api);

/*
 * Starts a request. Messages are copied. Exactly one terminal event
 * (DONE or ERROR) is delivered per accepted request. Returns CGTP_ERR_BUSY
 * while a previous request has not finished.
 */
CGTP_API cgtp_err cgtp_api_submit(cgtp_api *api, const cgtp_chat_message *messages, size_t count,
                                  const char *system_prompt, unsigned *generation);

/*
 * Offers tools to the model. `host` is borrowed until cgtp_api_free(); call
 * only while no request is running.
 */
CGTP_API void cgtp_api_set_tools(cgtp_api *api, const cgtp_tool_host *host);

#define CGTP_API_DEFAULT_TOOL_ROUNDS 12

/* Checked between the requests of one reply. */
typedef struct cgtp_api_limits {
	int tool_rounds;
	int seconds;      /* 0: no time limit */
	double money;     /* 0: no spending limit */
	cgtp_price price; /* used with `money` */
	double warn;      /* cost of one reply worth reporting, 0: none */
} cgtp_api_limits;

/* Applies to requests submitted afterwards. */
CGTP_API void cgtp_api_set_limits(cgtp_api *api, const cgtp_api_limits *limits);

/* Answers a pending CGTP_API_EV_APPROVAL. */
CGTP_API void cgtp_api_answer(cgtp_api *api, int allow);

/* Thread-safe; asks the provider to abort the running request. */
CGTP_API void cgtp_api_cancel(cgtp_api *api);

CGTP_API int cgtp_api_busy(cgtp_api *api);

/* Non-blocking. Returns NULL when no event is waiting. */
CGTP_API cgtp_api_event *cgtp_api_poll(cgtp_api *api);
CGTP_API void cgtp_api_event_free(cgtp_api_event *event);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_API_H */
