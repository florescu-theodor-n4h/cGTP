/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Chat message value type and its JSON serialisation.
 */
#ifndef CGTP_MESSAGE_H
#define CGTP_MESSAGE_H

#include <stdint.h>
#include <time.h>

#include "common.h"
#include "json.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum cgtp_role {
	CGTP_ROLE_USER = 1,
	CGTP_ROLE_ASSISTANT = 2
} cgtp_role;

typedef struct cgtp_message {
	int64_t id;       /* storage row id, 0 while not persisted */
	cgtp_role role;
	char *text;       /* NUL terminated UTF-8 */
	size_t len;
	size_t cap;
	time_t timestamp;
	/* What the model receives when it differs from `text` (inlined @files
	 * and pastes), else NULL. */
	char *expanded;
} cgtp_message;

CGTP_API const char *cgtp_role_name(cgtp_role role);
CGTP_API cgtp_err cgtp_role_parse(const char *name, cgtp_role *role);

CGTP_API cgtp_message *cgtp_message_new(cgtp_role role, const char *text, size_t len, time_t timestamp);
CGTP_API void cgtp_message_free(cgtp_message *msg);
CGTP_API cgtp_err cgtp_message_append(cgtp_message *msg, const char *text, size_t len);

/*
 * Returns a new string (free() it) equal to the message text with the range
 * [off, off+len) replaced by `repl`. A NULL `repl` deletes the range along
 * with the blank lines that separated it. NULL on bad range or no memory.
 */
CGTP_API char *cgtp_message_splice(const cgtp_message *msg, size_t off, size_t len,
                                   const char *repl, size_t repl_len, size_t *out_len);
/* Adopts `text` (malloc'd, NUL terminated) as the message text. */
CGTP_API void cgtp_message_take_text(cgtp_message *msg, char *text, size_t len);

/* {"role":"user","content":"...","timestamp":1700000000} */
CGTP_API cgtp_err cgtp_message_to_json(const cgtp_message *msg, cgtp_buf *out);
CGTP_API cgtp_err cgtp_message_from_json(const char *json, size_t len, cgtp_message **out);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_MESSAGE_H */
