/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Puts the content of files and pastes the user refers to straight into the
 * request, so the model never needs a second step to read them:
 *
 *   @src/main.c          a file below one of the allowed roots
 *   @"with space.txt"    the same, quoted
 *   @paste:3.txt         a large paste kept by the input area
 *   @paste:notes.md      a file, sent as a paste
 *   \@word               a literal '@'
 *
 * An '@' that names nothing is ordinary text. This applies to what the user
 * types only, never to model output.
 */
#ifndef CGTP_EXPAND_H
#define CGTP_EXPAND_H

#include <stddef.h>

#include "common.h"
#include "json.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CGTP_EXPAND_FILE_MAX (256u * 1024u)
#define CGTP_EXPAND_TOTAL_MAX (1024u * 1024u)

typedef struct cgtp_expand_options {
	const char *roots; /* comma separated directories; NULL means "." */
	/* Returns the text of paste `id`; `*text` is malloc'd. May be NULL. */
	cgtp_err (*paste)(void *userdata, long long id, char **text, size_t *len);
	void *userdata;
} cgtp_expand_options;

/*
 * Appends to `out` the text followed by everything it refers to. `*count` is
 * the number of inclusions (0: `out` is left empty). `report` receives one
 * line per inclusion, or why it failed; a failure returns
 * CGTP_ERR_INVALID so nothing half complete is sent.
 */
CGTP_API cgtp_err cgtp_expand(const cgtp_expand_options *options, const char *text, size_t len,
                              cgtp_buf *out, cgtp_buf *report, int *count);

/* True for names that usually hold secrets; such files are never read. */
CGTP_API int cgtp_expand_is_secret(const char *path);

/* True for valid UTF-8 without NUL bytes. */
CGTP_API int cgtp_expand_is_text(const char *data, size_t len);

/* Reads a regular file of at most `max` bytes; `*data` is malloc'd and NUL
 * terminated. CGTP_ERR_UNSUPPORTED when it is larger. */
CGTP_API cgtp_err cgtp_expand_read_file(const char *path, size_t max, char **data, size_t *len);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_EXPAND_H */
