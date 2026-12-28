/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Markdown (practical subset) to styled terminal lines. The result is a
 * flat list of lines made of styled spans; the TUI maps styles to colors.
 */
#ifndef CGTP_TUI_RENDER_H
#define CGTP_TUI_RENDER_H

#include <stddef.h>
#include <stdint.h>

#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum cgtp_style {
	CGTP_ST_TEXT = 0,
	CGTP_ST_BOLD,
	CGTP_ST_ITALIC,
	CGTP_ST_BOLDITALIC,
	CGTP_ST_CODE,
	CGTP_ST_LINK,
	CGTP_ST_URL,
	CGTP_ST_H1,
	CGTP_ST_H2,
	CGTP_ST_H3,
	CGTP_ST_QUOTE,
	CGTP_ST_BULLET,
	CGTP_ST_RULE,
	CGTP_ST_BORDER,
	CGTP_ST_TABLE_HEAD,
	CGTP_ST_CB,
	CGTP_ST_CB_LABEL,
	CGTP_ST_CB_KEYWORD,
	CGTP_ST_CB_TYPE,
	CGTP_ST_CB_STRING,
	CGTP_ST_CB_NUMBER,
	CGTP_ST_CB_COMMENT,
	CGTP_ST_CB_ADDED,
	CGTP_ST_CB_REMOVED,
	CGTP_ST_USER,
	CGTP_ST_ASSISTANT,
	CGTP_ST_META,
	CGTP_ST_ERROR,
	CGTP_ST_STATUS,
	CGTP_ST_STATUS_BUSY,
	CGTP_ST_SIDEBAR,
	CGTP_ST_SIDEBAR_SEL,
	CGTP_ST_SIDEBAR_ACTIVE,
	CGTP_ST_INPUT,
	CGTP_ST_PROMPT,
	CGTP_ST_HINT,
	CGTP_ST_COUNT
} cgtp_style;

typedef struct cgtp_span {
	uint32_t off; /* offset into cgtp_rendered.text */
	uint32_t len;
	uint8_t style;
} cgtp_span;

typedef struct cgtp_rline {
	uint32_t first; /* index of the first span */
	uint32_t count;
	uint8_t fill;   /* style used to pad the rest of the row, 0 for none */
} cgtp_rline;

typedef struct cgtp_codeblock {
	char *lang;
	char *code;
	size_t code_len;
} cgtp_codeblock;

typedef struct cgtp_rendered {
	char *text;
	size_t text_len, text_cap;
	cgtp_span *spans;
	size_t nspans, spans_cap;
	cgtp_rline *lines;
	size_t nlines, lines_cap;
	cgtp_codeblock *blocks;
	size_t nblocks, blocks_cap;
} cgtp_rendered;

CGTP_API void cgtp_rendered_init(cgtp_rendered *r);
/* Drops content but keeps allocations for reuse. */
CGTP_API void cgtp_rendered_reset(cgtp_rendered *r);
CGTP_API void cgtp_rendered_free(cgtp_rendered *r);

/* Renders Markdown wrapped to `width` columns (replaces previous content). */
CGTP_API cgtp_err cgtp_render_markdown(cgtp_rendered *r, const char *src, size_t len, int width);

/* Renders text verbatim (whitespace preserved) wrapped to `width` columns. */
CGTP_API cgtp_err cgtp_render_plain(cgtp_rendered *r, const char *src, size_t len,
                                    int width, cgtp_style style);

/* Like cgtp_render_plain() for a unified diff: added and removed lines are
 * coloured. */
CGTP_API cgtp_err cgtp_render_diff(cgtp_rendered *r, const char *src, size_t len, int width);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_TUI_RENDER_H */
