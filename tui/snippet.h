/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * The copy view: a small vi-like editor over a snippet that collects ranges
 * for the clipboard. Drawing and the clipboard belong to the caller.
 */
#ifndef CGTP_TUI_SNIPPET_H
#define CGTP_TUI_SNIPPET_H

#include "editor.h"
#include "json.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CGTP_SNIPPET_TAB 4

typedef enum cgtp_snip_action {
	CGTP_SNIP_NONE = 0,
	CGTP_SNIP_CLOSE,
	CGTP_SNIP_COPY, /* out: what to put on the clipboard */
	CGTP_SNIP_SAVE  /* path, force, out: the content */
} cgtp_snip_action;

typedef struct cgtp_snippet {
	cgtp_editor ed;
	int insert; /* insert mode */
	int visual; /* 0 none, 1 characters, 2 whole lines */
	char pending; /* first key of dd or cc */
	cgtp_buf picked;
	size_t npicked;
	int command; /* the ':' line is open */
	cgtp_input cmd;
	cgtp_buf out;
	const char *path;
	int force;
	long top; /* first visual row shown */
} cgtp_snippet;

CGTP_API void cgtp_snippet_init(cgtp_snippet *s);
CGTP_API void cgtp_snippet_free(cgtp_snippet *s);
CGTP_API cgtp_err cgtp_snippet_open(cgtp_snippet *s, const char *text, size_t len);

/* A typed character, including Enter, Backspace (8 or 127) and Tab. */
CGTP_API cgtp_snip_action cgtp_snippet_key(cgtp_snippet *s, uint32_t ch);
CGTP_API cgtp_snip_action cgtp_snippet_escape(cgtp_snippet *s);
CGTP_API void cgtp_snippet_move(cgtp_snippet *s, cgtp_motion motion, int extend, int width);
/* Mouse: a press places the cursor, a drag selects up to it. */
CGTP_API void cgtp_snippet_point(cgtp_snippet *s, long row, int col, int drag, int width);
/* Appends the selection to the collected ranges. */
CGTP_API cgtp_snip_action cgtp_snippet_pick(cgtp_snippet *s);
CGTP_API int cgtp_snippet_selection(const cgtp_snippet *s, size_t *from, size_t *to);

/* Cells used by a code point; tabs and unsafe characters are replaced. */
CGTP_API int cgtp_snippet_cell(uint32_t cp);
/* Like cgtp_input_wrap(), with the widths of cgtp_snippet_cell(). */
CGTP_API size_t cgtp_snippet_rows(const cgtp_snippet *s, int width, size_t *starts, size_t *ends,
                                  size_t cap);
CGTP_API void cgtp_snippet_cursor_pos(const cgtp_snippet *s, int width, long *row, int *col);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_TUI_SNIPPET_H */
