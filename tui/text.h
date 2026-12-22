/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * UTF-8 helpers and terminal cell width computation. Implemented in plain
 * C so the TUI does not depend on locale dependent wcwidth().
 */
#ifndef CGTP_TUI_TEXT_H
#define CGTP_TUI_TEXT_H

#include <stddef.h>
#include <stdint.h>

#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Decodes one code point. Always consumes at least one byte; malformed
 * input yields U+FFFD. Returns the number of bytes consumed (0 if len==0). */
CGTP_API size_t cgtp_utf8_decode(const char *s, size_t len, uint32_t *cp);

/* Encodes a code point; returns the number of bytes written (1..4). */
CGTP_API size_t cgtp_utf8_encode(uint32_t cp, char out[4]);

/* Byte offset of the character preceding `pos` (0 if pos is 0). */
CGTP_API size_t cgtp_utf8_prev(const char *s, size_t pos);

/* Number of terminal cells used by a code point (0, 1 or 2). */
CGTP_API int cgtp_wcwidth(uint32_t cp);

/* Number of terminal cells used by a UTF-8 string. */
CGTP_API size_t cgtp_text_width(const char *s, size_t len);

/*
 * Largest prefix of `s` that fits in `maxcols` cells. Returns its byte
 * length and stores its width in `cols` (may be NULL).
 */
CGTP_API size_t cgtp_text_clip(const char *s, size_t len, size_t maxcols, size_t *cols);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_TUI_TEXT_H */
