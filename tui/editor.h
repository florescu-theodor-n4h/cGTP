/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Editing on top of the input buffer: word motions, selection, a linear
 * undo stack and prompt history. It knows nothing about the terminal.
 */
#ifndef CGTP_TUI_EDITOR_H
#define CGTP_TUI_EDITOR_H

#include "input.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CGTP_EDITOR_UNDO 64
#define CGTP_EDITOR_HISTORY 200

typedef enum cgtp_motion {
	CGTP_MOVE_LEFT,
	CGTP_MOVE_RIGHT,
	CGTP_MOVE_WORD_LEFT,
	CGTP_MOVE_WORD_RIGHT,
	CGTP_MOVE_HOME,
	CGTP_MOVE_END,
	CGTP_MOVE_UP,
	CGTP_MOVE_DOWN
} cgtp_motion;

typedef struct cgtp_edit_state {
	char *text;
	size_t len, cursor;
} cgtp_edit_state;

typedef struct cgtp_editor {
	cgtp_input in; /* text and cursor, read freely */
	size_t anchor;
	int selecting;
	cgtp_edit_state undo[CGTP_EDITOR_UNDO];
	size_t nundo;
	int typing; /* a run of typed characters is one undo step */
	char **history;
	size_t nhistory;
	size_t at; /* nhistory while the live prompt is shown */
	char *stash;
} cgtp_editor;

CGTP_API void cgtp_editor_init(cgtp_editor *ed);
CGTP_API void cgtp_editor_free(cgtp_editor *ed);

/* Replaces the text and forgets undo steps; history is kept. */
CGTP_API cgtp_err cgtp_editor_set(cgtp_editor *ed, const char *text, size_t len);
/* Empties the buffer so that one undo brings it back. */
CGTP_API void cgtp_editor_clear(cgtp_editor *ed);
/* Replaces the selection, if any. */
CGTP_API cgtp_err cgtp_editor_insert(cgtp_editor *ed, const char *s, size_t n);
CGTP_API cgtp_err cgtp_editor_type(cgtp_editor *ed, uint32_t cp);
CGTP_API void cgtp_editor_backspace(cgtp_editor *ed);
CGTP_API void cgtp_editor_delete(cgtp_editor *ed);
CGTP_API void cgtp_editor_delete_word_left(cgtp_editor *ed);
CGTP_API void cgtp_editor_delete_word_right(cgtp_editor *ed);
/* Whitespace delimited, as Ctrl+W does in shells. */
CGTP_API void cgtp_editor_rubout(cgtp_editor *ed);
CGTP_API void cgtp_editor_kill_to_start(cgtp_editor *ed);
CGTP_API void cgtp_editor_kill_to_end(cgtp_editor *ed);
CGTP_API void cgtp_editor_erase(cgtp_editor *ed, size_t from, size_t to);
CGTP_API int cgtp_editor_undo(cgtp_editor *ed);

/* `width` is only used by up and down. Returns non-zero when moved. */
CGTP_API int cgtp_editor_move(cgtp_editor *ed, cgtp_motion motion, int extend, int width);
/* Non-zero when a non-empty selection exists; [*from, *to) in bytes. */
CGTP_API int cgtp_editor_selection(const cgtp_editor *ed, size_t *from, size_t *to);
CGTP_API void cgtp_editor_deselect(cgtp_editor *ed);
CGTP_API int cgtp_editor_on_first_row(const cgtp_editor *ed, int width);
CGTP_API int cgtp_editor_on_last_row(const cgtp_editor *ed, int width);

/* Oldest first; an entry equal to the newest one is not added again. */
CGTP_API cgtp_err cgtp_editor_history_add(cgtp_editor *ed, const char *text);
CGTP_API void cgtp_editor_history_clear(cgtp_editor *ed);
/* dir < 0 older, dir > 0 newer. Returns zero when there is no such entry. */
CGTP_API int cgtp_editor_history_step(cgtp_editor *ed, int dir);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_TUI_EDITOR_H */
