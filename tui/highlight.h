/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Small table driven syntax highlighter for fenced code blocks. It is a
 * lexical colorizer only (comments, strings, numbers, keywords, types).
 */
#ifndef CGTP_TUI_HIGHLIGHT_H
#define CGTP_TUI_HIGHLIGHT_H

#include <stddef.h>
#include <stdint.h>

#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum cgtp_hl_class {
	CGTP_HL_NONE = 0,
	CGTP_HL_KEYWORD,
	CGTP_HL_TYPE,
	CGTP_HL_STRING,
	CGTP_HL_NUMBER,
	CGTP_HL_COMMENT,
	CGTP_HL_ADDED,
	CGTP_HL_REMOVED
} cgtp_hl_class;

typedef struct cgtp_hl_lang cgtp_hl_lang;

/* Multi-line lexer state carried from one line to the next. */
typedef struct cgtp_hl_state {
	int in_block_comment;
	int in_triple_quote; /* 0, or the quote character of an open triple string */
} cgtp_hl_state;

/* Case-insensitive lookup by name or alias ("c", "py", "bash", ...). */
CGTP_API const cgtp_hl_lang *cgtp_hl_find(const char *name, size_t len);

/* Classifies every byte of `line` into `classes` (same length as `line`). */
CGTP_API void cgtp_hl_line(const cgtp_hl_lang *lang, cgtp_hl_state *state,
                           const char *line, size_t len, uint8_t *classes);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_TUI_HIGHLIGHT_H */
