/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * The HTTP transport shared by the providers: one cancellable POST with a
 * streamed response, on libcurl. Knows nothing about any API.
 */
#ifndef CGTP_HTTP_H
#define CGTP_HTTP_H

#include <stddef.h>

#include "common.h"
#include "json.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct cgtp_http cgtp_http;

typedef struct cgtp_http_response {
	long status;      /* 0 when no response was received */
	int retry_after;  /* seconds, 0 if not sent */
	char error[256];  /* transport failure description */
	char headers[2048]; /* response header lines, cut when longer */
} cgtp_http_response;

/* Receives the body as it arrives; return non-zero to abort. */
typedef int (*cgtp_http_data_fn)(void *userdata, long status, const char *data, size_t len);

/* Call once around the lifetime of all clients, from the UI thread. */
CGTP_API cgtp_err cgtp_http_global_init(void);
CGTP_API void cgtp_http_global_cleanup(void);

CGTP_API cgtp_http *cgtp_http_new(void);
CGTP_API void cgtp_http_free(cgtp_http *http);
/* Thread safe: makes a waiting transfer check for cancellation now. */
CGTP_API void cgtp_http_wake(cgtp_http *http);

/*
 * GETs a model list of the {"data":[{"id":...}]} form and appends the ids,
 * one per line; ids with unexpected characters are left out.
 */
CGTP_API cgtp_err cgtp_http_list_ids(cgtp_http *http, const char *url, const char *const *headers,
                                     cgtp_cancel_fn cancelled, void *cancel_data, cgtp_buf *out);

/*
 * `headers` is NULL terminated; a NULL `body` makes a GET. CGTP_OK means the exchange completed,
 * whatever the status; CGTP_ERR_PROTOCOL that `on_data` aborted it.
 */
CGTP_API cgtp_err cgtp_http_post(cgtp_http *http, const char *url, const char *const *headers,
                                 const char *body, size_t len, cgtp_http_data_fn on_data,
                                 void *userdata, cgtp_cancel_fn cancelled, void *cancel_data,
                                 cgtp_http_response *response);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_HTTP_H */
