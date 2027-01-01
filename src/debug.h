/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Request debugging: headers and body fields the user adds to or replaces in
 * provider requests, a readable record of an exchange with secrets removed,
 * and fixes suggested for errors. Only offered when no policy restricts the
 * installation. No state of its own.
 */
#ifndef CGTP_DEBUG_H
#define CGTP_DEBUG_H

#include <stddef.h>

#include "common.h"
#include "json.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CGTP_OVERRIDE_MAX 16
#define CGTP_OVERRIDE_NAME 64
#define CGTP_OVERRIDE_VALUE 1024
#define CGTP_HEADER_LINE (CGTP_OVERRIDE_NAME + CGTP_OVERRIDE_VALUE + 4)
#define CGTP_DEBUG_BODY_SHOWN 16384

typedef struct cgtp_override {
	int body; /* a top level JSON field, else an HTTP header */
	char name[CGTP_OVERRIDE_NAME];
	char value[CGTP_OVERRIDE_VALUE]; /* JSON text for body fields */
} cgtp_override;

typedef struct cgtp_overrides {
	cgtp_override item[CGTP_OVERRIDE_MAX];
	size_t count;
} cgtp_overrides;

/*
 * Sets one override, replacing an earlier one; an empty or NULL value removes
 * it. Credentials and fields that would widen what the model can do or break
 * the reply parser are refused, with the reason in `why`.
 */
CGTP_API cgtp_err cgtp_override_set(cgtp_overrides *o, int body, const char *name,
                                    const char *value, char *why, size_t cap);
CGTP_API const char *cgtp_override_get(const cgtp_overrides *o, int body, const char *name);

/*
 * Fills `out` with the NULL terminated header list: `builtin` without the
 * overridden names, then the overrides formatted into `lines`. `out` needs
 * room for every builtin header plus CGTP_OVERRIDE_MAX and the NULL.
 */
CGTP_API void cgtp_override_headers(const cgtp_overrides *o, const char *const *builtin,
                                    const char **out, char lines[][CGTP_HEADER_LINE]);
/* Adds the body overrides to a complete, non empty JSON object. */
CGTP_API cgtp_err cgtp_override_body(const cgtp_overrides *o, cgtp_buf *body);

/* Appends the request as text; credential headers are redacted. */
CGTP_API cgtp_err cgtp_debug_request(cgtp_buf *out, const char *url, const char *const *headers,
                                     const char *body, size_t len);
/* Appends status, response headers and, when given, the response body. */
CGTP_API cgtp_err cgtp_debug_response(cgtp_buf *out, long status, const char *headers,
                                      const char *body, size_t len);

/*
 * Non-zero when the error suggests a change: `command` receives the /debug
 * arguments that make it. Server text is never copied into it.
 */
CGTP_API int cgtp_debug_suggest(const char *message, const cgtp_overrides *o, char *command,
                                size_t cap);

/* One config line, "debug.header.NAME=..." or "debug.body.NAME=...". */
CGTP_API cgtp_err cgtp_debug_config_line(cgtp_buf *out, int body, const char *name,
                                         const char *value);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_DEBUG_H */
