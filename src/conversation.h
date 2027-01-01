/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * A conversation owns its messages. Messages are appended in order and
 * never reordered.
 */
#ifndef CGTP_CONVERSATION_H
#define CGTP_CONVERSATION_H

#include "message.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CGTP_TITLE_MAX_COLS 48
#define CGTP_DEFAULT_TITLE "New conversation"

typedef struct cgtp_conversation {
	int64_t id;       /* storage row id, 0 while not persisted */
	char *title;
	char *model;      /* model of this chat, empty: the configured one */
	char *draft;      /* unsent prompt text, may be empty */
	char *summary;    /* summary of the first `summary_upto` messages, may be empty */
	size_t summary_upto;
	time_t created;
	time_t updated;
	cgtp_message **messages;
	size_t count;
	size_t cap;
	int title_set;    /* non-zero once a real title was derived */
} cgtp_conversation;

CGTP_API cgtp_conversation *cgtp_conversation_new(const char *model);
CGTP_API void cgtp_conversation_free(cgtp_conversation *conv);

/* Appends a message; takes ownership only on success. */
CGTP_API cgtp_err cgtp_conversation_add(cgtp_conversation *conv, cgtp_message *msg);
/* Removes and frees one message. */
CGTP_API void cgtp_conversation_remove(cgtp_conversation *conv, size_t index);
/* Removes and frees every message (metadata is kept). */
CGTP_API void cgtp_conversation_clear(cgtp_conversation *conv);
CGTP_API cgtp_err cgtp_conversation_set_title(cgtp_conversation *conv, const char *title);
CGTP_API cgtp_err cgtp_conversation_set_model(cgtp_conversation *conv, const char *model);
CGTP_API cgtp_err cgtp_conversation_set_draft(cgtp_conversation *conv, const char *draft);
/* Replaces the summary that stands in for the first `upto` messages. */
CGTP_API cgtp_err cgtp_conversation_set_summary(cgtp_conversation *conv, const char *summary,
                                                size_t upto);
/* Derives the title from the first line of `text` unless already titled. */
CGTP_API cgtp_err cgtp_conversation_auto_title(cgtp_conversation *conv, const char *text, size_t len);
CGTP_API cgtp_message *cgtp_conversation_last(const cgtp_conversation *conv);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_CONVERSATION_H */
