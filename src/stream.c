/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "stream.h"

#include <stdlib.h>
#include <string.h>
#include <threads.h>
#include <time.h>

#include "json.h"

#define MAX_LINE (4u * 1024u * 1024u)

/* ------------------------------------------------------------------ */
/* SSE                                                                */
/* ------------------------------------------------------------------ */

struct cgtp_sse {
	cgtp_sse_callback callback;
	void *userdata;
	cgtp_buf line;
	cgtp_buf data;
	cgtp_buf event;
	cgtp_buf id;
	int saw_cr;
	int at_start;
	int have_data;
};

cgtp_sse *cgtp_sse_new(cgtp_sse_callback callback, void *userdata)
{
	cgtp_sse *sse = calloc(1, sizeof *sse);

	if (!sse)
		return NULL;
	sse->callback = callback;
	sse->userdata = userdata;
	sse->at_start = 1;
	return sse;
}

void cgtp_sse_free(cgtp_sse *sse)
{
	if (!sse)
		return;
	cgtp_buf_free(&sse->line);
	cgtp_buf_free(&sse->data);
	cgtp_buf_free(&sse->event);
	cgtp_buf_free(&sse->id);
	free(sse);
}

int cgtp_sse_pending(const cgtp_sse *sse)
{
	return sse->have_data || sse->line.len > 0;
}

static cgtp_err dispatch(cgtp_sse *sse)
{
	cgtp_sse_event ev;
	int stop;

	if (!sse->have_data) {
		cgtp_buf_reset(&sse->event);
		return CGTP_OK;
	}
	/* Drop the trailing newline added after the last data line. */
	if (sse->data.len > 0)
		sse->data.data[--sse->data.len] = '\0';
	ev.event = sse->event.len ? sse->event.data : "message";
	ev.data = sse->data.data ? sse->data.data : "";
	ev.data_len = sse->data.len;
	ev.id = sse->id.len ? sse->id.data : "";
	stop = sse->callback ? sse->callback(sse->userdata, &ev) : 0;
	cgtp_buf_reset(&sse->data);
	cgtp_buf_reset(&sse->event);
	sse->have_data = 0;
	return stop ? CGTP_ERR_CANCELLED : CGTP_OK;
}

static cgtp_err process_line(cgtp_sse *sse)
{
	const char *line = sse->line.data ? sse->line.data : "";
	size_t len = sse->line.len;
	const char *colon;
	const char *value;
	size_t name_len;
	size_t value_len;
	cgtp_err err = CGTP_OK;

	if (sse->at_start) {
		sse->at_start = 0;
		if (len >= 3 && memcmp(line, "\xEF\xBB\xBF", 3) == 0) {
			line += 3;
			len -= 3;
		}
	}
	if (len == 0) {
		err = dispatch(sse);
		cgtp_buf_reset(&sse->line);
		return err;
	}
	if (line[0] == ':') {
		cgtp_buf_reset(&sse->line);
		return CGTP_OK;
	}
	colon = memchr(line, ':', len);
	if (colon) {
		name_len = (size_t)(colon - line);
		value = colon + 1;
		value_len = len - name_len - 1;
		if (value_len > 0 && *value == ' ') {
			value++;
			value_len--;
		}
	} else {
		name_len = len;
		value = "";
		value_len = 0;
	}

	if (name_len == 5 && memcmp(line, "event", 5) == 0) {
		cgtp_buf_reset(&sse->event);
		err = cgtp_buf_append(&sse->event, value, value_len);
	} else if (name_len == 4 && memcmp(line, "data", 4) == 0) {
		err = cgtp_buf_append(&sse->data, value, value_len);
		if (err == CGTP_OK)
			err = cgtp_buf_append(&sse->data, "\n", 1);
		sse->have_data = 1;
	} else if (name_len == 2 && memcmp(line, "id", 2) == 0) {
		if (memchr(value, '\0', value_len) == NULL) {
			cgtp_buf_reset(&sse->id);
			err = cgtp_buf_append(&sse->id, value, value_len);
		}
	}
	cgtp_buf_reset(&sse->line);
	return err;
}

cgtp_err cgtp_sse_feed(cgtp_sse *sse, const char *data, size_t len)
{
	size_t i;

	for (i = 0; i < len; i++) {
		char c = data[i];
		cgtp_err err;

		if (sse->saw_cr) {
			sse->saw_cr = 0;
			if (c == '\n')
				continue;
		}
		if (c == '\r' || c == '\n') {
			sse->saw_cr = c == '\r';
			err = process_line(sse);
			if (err != CGTP_OK)
				return err;
			continue;
		}
		if (sse->line.len >= MAX_LINE)
			return CGTP_ERR_PROTOCOL;
		err = cgtp_buf_append(&sse->line, &c, 1);
		if (err != CGTP_OK)
			return err;
	}
	return CGTP_OK;
}

/* ------------------------------------------------------------------ */
/* Queue                                                              */
/* ------------------------------------------------------------------ */

struct node {
	void *item;
	struct node *next;
};

struct cgtp_queue {
	mtx_t lock;
	cnd_t ready;
	struct node *head;
	struct node *tail;
	int closed;
};

cgtp_err cgtp_queue_new(cgtp_queue **out)
{
	cgtp_queue *q = calloc(1, sizeof *q);

	if (!q)
		return CGTP_ERR_NOMEM;
	if (mtx_init(&q->lock, mtx_plain) != thrd_success) {
		free(q);
		return CGTP_ERR_INTERNAL;
	}
	if (cnd_init(&q->ready) != thrd_success) {
		mtx_destroy(&q->lock);
		free(q);
		return CGTP_ERR_INTERNAL;
	}
	*out = q;
	return CGTP_OK;
}

void cgtp_queue_free(cgtp_queue *q, void (*free_item)(void *))
{
	struct node *n;

	if (!q)
		return;
	n = q->head;
	while (n) {
		struct node *next = n->next;

		if (free_item)
			free_item(n->item);
		free(n);
		n = next;
	}
	cnd_destroy(&q->ready);
	mtx_destroy(&q->lock);
	free(q);
}

cgtp_err cgtp_queue_push(cgtp_queue *q, void *item)
{
	struct node *n = malloc(sizeof *n);

	if (!n)
		return CGTP_ERR_NOMEM;
	n->item = item;
	n->next = NULL;
	mtx_lock(&q->lock);
	if (q->closed) {
		mtx_unlock(&q->lock);
		free(n);
		return CGTP_ERR_INVALID;
	}
	if (q->tail)
		q->tail->next = n;
	else
		q->head = n;
	q->tail = n;
	cnd_signal(&q->ready);
	mtx_unlock(&q->lock);
	return CGTP_OK;
}

void *cgtp_queue_pop(cgtp_queue *q, int timeout_ms)
{
	struct timespec deadline;
	void *item = NULL;

	if (timeout_ms > 0) {
		timespec_get(&deadline, TIME_UTC);
		deadline.tv_sec += timeout_ms / 1000;
		deadline.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
		if (deadline.tv_nsec >= 1000000000L) {
			deadline.tv_sec++;
			deadline.tv_nsec -= 1000000000L;
		}
	}
	mtx_lock(&q->lock);
	while (!q->head && !q->closed && timeout_ms != 0) {
		if (timeout_ms < 0) {
			cnd_wait(&q->ready, &q->lock);
		} else if (cnd_timedwait(&q->ready, &q->lock, &deadline) != thrd_success) {
			break;
		}
	}
	if (q->head) {
		struct node *n = q->head;

		q->head = n->next;
		if (!q->head)
			q->tail = NULL;
		item = n->item;
		free(n);
	}
	mtx_unlock(&q->lock);
	return item;
}

void cgtp_queue_close(cgtp_queue *q)
{
	mtx_lock(&q->lock);
	q->closed = 1;
	cnd_broadcast(&q->ready);
	mtx_unlock(&q->lock);
}
