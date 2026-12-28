/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Saving conversations, replies or blocks as files: Markdown, plain text
 * or a small RTF subset (paragraphs, headings, bold, italic, inline and
 * fenced code, lists), written by hand in ISO C.
 */
#ifndef CGTP_EXPORT_H
#define CGTP_EXPORT_H

#include "conversation.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum cgtp_export_format {
	CGTP_EXPORT_TEXT = 0,
	CGTP_EXPORT_MARKDOWN,
	CGTP_EXPORT_RTF
} cgtp_export_format;

/* By extension: .md/.markdown, .rtf, anything else is text. */
CGTP_API cgtp_export_format cgtp_export_format_for(const char *path);

/* Converts Markdown source to RTF, appending to `out`. */
CGTP_API cgtp_err cgtp_export_rtf(const char *markdown, size_t len, cgtp_buf *out);

/* A whole conversation, with a heading per speaker. */
CGTP_API cgtp_err cgtp_export_conversation(const cgtp_conversation *conv, cgtp_export_format fmt,
                                           cgtp_buf *out);
/* A single piece of Markdown text. */
CGTP_API cgtp_err cgtp_export_text(const char *text, size_t len, cgtp_export_format fmt,
                                   cgtp_buf *out);

/*
 * Writes `data` to `path` (a leading "~/" means $HOME) through a temporary
 * file, so a failure never leaves a half written file. An existing file is
 * kept unless `overwrite`; then CGTP_ERR_BUSY is returned.
 */
CGTP_API cgtp_err cgtp_export_write(const char *path, const char *data, size_t len, int overwrite,
                                    char *resolved, size_t resolved_cap);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_EXPORT_H */
