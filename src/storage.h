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

#define CGTP_STORAGE_SCHEMA_VERSION 4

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

#ifdef __cplusplus
}
#endif

#endif /* CGTP_STORAGE_H */
