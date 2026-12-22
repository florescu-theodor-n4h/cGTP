/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Streaming helpers: an incremental Server-Sent Events parser and a
 * mutex/condition-variable protected queue (C11 threads) used to pass
 * events from the worker thread to the UI thread.
 */
#ifndef CGTP_STREAM_H
#define CGTP_STREAM_H

#include <stddef.h>

#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* SSE parser                                                         */
/* ------------------------------------------------------------------ */

typedef struct cgtp_sse_event {
	const char *event; /* event name, "message" when none was given */
	const char *data;  /* NUL terminated, lines joined with '\n' */
	size_t data_len;
	const char *id;    /* last event id or "" */
} cgtp_sse_event;

/* Return non-zero to stop parsing; cgtp_sse_feed then reports CGTP_ERR_CANCELLED. */
typedef int (*cgtp_sse_callback)(void *userdata, const cgtp_sse_event *event);

typedef struct cgtp_sse cgtp_sse;

CGTP_API cgtp_sse *cgtp_sse_new(cgtp_sse_callback callback, void *userdata);
CGTP_API void cgtp_sse_free(cgtp_sse *sse);

/*
 * Feeds raw bytes in arbitrary chunking. Events are dispatched as soon as
 * their terminating blank line has been seen, regardless of how the bytes
 * were split across reads. Handles LF, CR and CRLF line endings and a
 * leading UTF-8 byte order mark.
 */
CGTP_API cgtp_err cgtp_sse_feed(cgtp_sse *sse, const char *data, size_t len);

/* Non-zero when the stream ended in the middle of an event (it is dropped). */
CGTP_API int cgtp_sse_pending(const cgtp_sse *sse);

/* ------------------------------------------------------------------ */
/* Thread-safe queue                                                  */
/* ------------------------------------------------------------------ */

typedef struct cgtp_queue cgtp_queue;

CGTP_API cgtp_err cgtp_queue_new(cgtp_queue **out);
/* Frees remaining items with `free_item` (may be NULL). */
CGTP_API void cgtp_queue_free(cgtp_queue *queue, void (*free_item)(void *));
/* CGTP_ERR_INVALID once the queue has been closed. */
CGTP_API cgtp_err cgtp_queue_push(cgtp_queue *queue, void *item);
/* timeout_ms: 0 polls, <0 waits forever. NULL on timeout or closed-and-empty. */
CGTP_API void *cgtp_queue_pop(cgtp_queue *queue, int timeout_ms);
CGTP_API void cgtp_queue_close(cgtp_queue *queue);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_STREAM_H */
