/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Growable byte buffer and a small JSON reader/writer. Only what the chat
 * client needs: parsing provider responses and serialising requests.
 */
#ifndef CGTP_JSON_H
#define CGTP_JSON_H

#include <stddef.h>

#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct cgtp_buf {
	char *data; /* always NUL terminated once non-NULL */
	size_t len;
	size_t cap;
} cgtp_buf;

CGTP_API void cgtp_buf_init(cgtp_buf *buf);
CGTP_API void cgtp_buf_free(cgtp_buf *buf);
CGTP_API void cgtp_buf_reset(cgtp_buf *buf);
CGTP_API cgtp_err cgtp_buf_append(cgtp_buf *buf, const char *data, size_t len);
CGTP_API cgtp_err cgtp_buf_append_str(cgtp_buf *buf, const char *str);
/* Hands the memory to the caller (free() it); the buffer becomes empty. */
CGTP_API char *cgtp_buf_steal(cgtp_buf *buf, size_t *len);

typedef enum cgtp_json_type {
	CGTP_JSON_NULL,
	CGTP_JSON_BOOL,
	CGTP_JSON_NUMBER,
	CGTP_JSON_STRING,
	CGTP_JSON_ARRAY,
	CGTP_JSON_OBJECT
} cgtp_json_type;

typedef struct cgtp_json cgtp_json;

/* Parses a complete JSON document. Nesting is limited to 64 levels. */
CGTP_API cgtp_err cgtp_json_parse(const char *text, size_t len, cgtp_json **out);
CGTP_API void cgtp_json_free(cgtp_json *node);

CGTP_API cgtp_json_type cgtp_json_typeof(const cgtp_json *node);
/* Object member lookup; NULL when node is not an object or the key is absent. */
CGTP_API const cgtp_json *cgtp_json_get(const cgtp_json *node, const char *key);
CGTP_API size_t cgtp_json_size(const cgtp_json *node);
CGTP_API const cgtp_json *cgtp_json_at(const cgtp_json *node, size_t index);
/* NULL unless node is a string; *len (optional) receives the byte length. */
CGTP_API const char *cgtp_json_string(const cgtp_json *node, size_t *len);
CGTP_API double cgtp_json_number(const cgtp_json *node);
CGTP_API int cgtp_json_bool(const cgtp_json *node);

/* Appends `node` as compact JSON. */
CGTP_API cgtp_err cgtp_json_write(cgtp_buf *out, const cgtp_json *node);

/* Appends `text` as a quoted JSON string; invalid UTF-8 becomes U+FFFD. */
CGTP_API cgtp_err cgtp_json_write_string(cgtp_buf *out, const char *text, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_JSON_H */
