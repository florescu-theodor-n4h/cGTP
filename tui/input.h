/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Multiline UTF-8 edit buffer used by the input area.
 */
#ifndef CGTP_TUI_INPUT_H
#define CGTP_TUI_INPUT_H

#include <stddef.h>
#include <stdint.h>

#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct cgtp_input {
	char *buf;
	size_t len;
	size_t cap;
	size_t cursor; /* byte offset, always on a character boundary */
} cgtp_input;

CGTP_API void cgtp_input_init(cgtp_input *in);
CGTP_API void cgtp_input_free(cgtp_input *in);
CGTP_API void cgtp_input_clear(cgtp_input *in);

CGTP_API cgtp_err cgtp_input_insert(cgtp_input *in, const char *s, size_t n);
CGTP_API cgtp_err cgtp_input_insert_cp(cgtp_input *in, uint32_t cp);
CGTP_API void cgtp_input_backspace(cgtp_input *in);
CGTP_API void cgtp_input_delete(cgtp_input *in);
CGTP_API void cgtp_input_left(cgtp_input *in);
CGTP_API void cgtp_input_right(cgtp_input *in);
CGTP_API void cgtp_input_home(cgtp_input *in);
CGTP_API void cgtp_input_end(cgtp_input *in);
CGTP_API void cgtp_input_kill_to_start(cgtp_input *in);
CGTP_API void cgtp_input_kill_to_end(cgtp_input *in);
CGTP_API void cgtp_input_delete_word(cgtp_input *in);

/* True when the buffer holds only whitespace. */
CGTP_API int cgtp_input_is_blank(const cgtp_input *in);

/*
 * Splits the buffer into visual rows of at most `width` cells. `starts` and
 * `ends` receive byte offsets (caller supplies `cap` entries). Returns the
 * number of rows (always >= 1); rows beyond `cap` are counted but not stored.
 */
CGTP_API size_t cgtp_input_wrap(const cgtp_input *in, int width, size_t *starts,
                                size_t *ends, size_t cap);

/* Visual cursor position for the given wrap width. */
CGTP_API void cgtp_input_cursor_pos(const cgtp_input *in, int width, int *row, int *col);

/* Moves the cursor one visual row up (dir < 0) or down (dir > 0). */
CGTP_API void cgtp_input_move_vertical(cgtp_input *in, int width, int dir);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_TUI_INPUT_H */
