/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Conversation persistence on SQLite (dynamically linked).
 *
 * Every logical update is a single transaction: it either commits
 * completely or leaves both the database and the in-memory objects
 * untouched. Foreign keys and CHECK constraints enforce structural
 * consistency; the rollback journal is synchronous (durable on commit).
 */
#ifndef CGTP_STORAGE_H
#define CGTP_STORAGE_H

#include "conversation.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CGTP_STORAGE_SCHEMA_VERSION 5

#define CGTP_PIN_NAME_MAX 64
#define CGTP_PIN_TEXT_MAX (16 * 1024)
#define CGTP_PIN_MAX 32

typedef struct cgtp_storage cgtp_storage;

typedef struct cgtp_conv_summary {
	int64_t id;
	char *title;
	time_t updated;
	size_t messages;
} cgtp_conv_summary;

/* Opens (creating and migrating when needed) the database file. On failure
 * the reason is copied into `errbuf` (may be NULL). */
CGTP_API cgtp_err cgtp_storage_open(const char *path, cgtp_storage **out, char *errbuf, size_t errcap);
CGTP_API void cgtp_storage_close(cgtp_storage *storage);
/* Last database error message for diagnostics, never NULL. */
CGTP_API const char *cgtp_storage_errmsg(const cgtp_storage *storage);

/*
 * Atomically persists the conversation: creates its row when id == 0,
 * updates its metadata, and appends every message whose id is 0 (in
 * order). On success ids are written back into `conv`; on failure nothing
 * is changed, in the database or in `conv`.
 */
CGTP_API cgtp_err cgtp_storage_save(cgtp_storage *storage, cgtp_conversation *conv);

CGTP_API cgtp_err cgtp_storage_load(cgtp_storage *storage, int64_t id, cgtp_conversation **out);
/*
 * Atomically replaces the content of one stored message, or deletes it when
 * `text` is NULL, and stamps the conversation with `now`.
 */
CGTP_API cgtp_err cgtp_storage_edit_message(cgtp_storage *storage, int64_t conv_id, int64_t msg_id,
                                            const char *text, size_t len, time_t now);
/* Atomically deletes all messages of a stored conversation. */
CGTP_API cgtp_err cgtp_storage_clear_messages(cgtp_storage *storage, int64_t id, time_t now);
CGTP_API cgtp_err cgtp_storage_delete(cgtp_storage *storage, int64_t id);

/* Most recently updated first. */
CGTP_API cgtp_err cgtp_storage_list(cgtp_storage *storage, cgtp_conv_summary **out, size_t *count);
CGTP_API void cgtp_storage_free_list(cgtp_conv_summary *list, size_t count);

/*
 * Small key/value settings for application state (open chat, scroll
 * positions, panel). `*value` is malloc'd; CGTP_ERR_NOT_FOUND when unset.
 * Keys "scroll.<id>" are removed together with their conversation.
 */
CGTP_API cgtp_err cgtp_storage_get_setting(cgtp_storage *storage, const char *key, char **value);
CGTP_API cgtp_err cgtp_storage_set_setting(cgtp_storage *storage, const char *key, const char *value);

typedef struct cgtp_pin {
	char name[CGTP_PIN_NAME_MAX];
	char *text;
	int by_user; /* written by the user; the model may not overwrite it */
	int project; /* conversation 0: shared by every chat of the database */
} cgtp_pin;

/*
 * Creates or replaces the pin `name` of a conversation (0: project wide).
 * CGTP_ERR_BUSY when the chat already holds CGTP_PIN_MAX pins.
 */
CGTP_API cgtp_err cgtp_storage_pin_set(cgtp_storage *storage, int64_t conv_id, const char *name,
                                       const char *text, int by_user);
CGTP_API cgtp_err cgtp_storage_pin_remove(cgtp_storage *storage, int64_t conv_id,
                                          const char *name);
/* Project pins first, then by name: a stable order keeps prompt caches. */
CGTP_API cgtp_err cgtp_storage_pin_list(cgtp_storage *storage, int64_t conv_id, cgtp_pin **out,
                                        size_t *count);
CGTP_API void cgtp_storage_free_pins(cgtp_pin *pins, size_t count);

/* Records what one request used; `cost` is 0 when the model has no price. */
CGTP_API cgtp_err cgtp_storage_usage_add(cgtp_storage *storage, int64_t conv_id, time_t when,
                                         const char *model, long input, long output,
                                         long cache_read, long cache_write, double cost);
typedef struct cgtp_usage_total {
	long requests, input, output, cache_read, cache_write;
	double cost;
} cgtp_usage_total;
/* conv_id < 0: every conversation; `since` 0: all time. */
CGTP_API cgtp_err cgtp_storage_usage_total(cgtp_storage *storage, int64_t conv_id, time_t since,
                                           cgtp_usage_total *out);

/* Large pasted texts, kept until sent so a saved draft can find them. */
CGTP_API cgtp_err cgtp_storage_paste_add(cgtp_storage *storage, const char *text, size_t len,
                                         int64_t *id);
CGTP_API cgtp_err cgtp_storage_paste_get(cgtp_storage *storage, int64_t id, char **text,
                                         size_t *len);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_STORAGE_H */
