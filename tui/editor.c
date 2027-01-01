/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "editor.h"

#include <stdlib.h>
#include <string.h>

#include "text.h"

static char *copy_bytes(const char *s, size_t n)
{
	char *out = malloc(n + 1);

	if (out) {
		if (n)
			memcpy(out, s, n);
		out[n] = '\0';
	}
	return out;
}

void cgtp_editor_init(cgtp_editor *ed)
{
	memset(ed, 0, sizeof *ed);
	cgtp_input_init(&ed->in);
}

static void forget_undo(cgtp_editor *ed)
{
	while (ed->nundo)
		free(ed->undo[--ed->nundo].text);
	ed->typing = 0;
}

void cgtp_editor_history_clear(cgtp_editor *ed)
{
	size_t i;

	for (i = 0; i < ed->nhistory; i++)
		free(ed->history[i]);
	free(ed->history);
	free(ed->stash);
	ed->history = NULL;
	ed->stash = NULL;
	ed->nhistory = 0;
	ed->at = 0;
}

void cgtp_editor_free(cgtp_editor *ed)
{
	forget_undo(ed);
	cgtp_editor_history_clear(ed);
	cgtp_input_free(&ed->in);
}

/* Undo is a convenience: without memory the edit still happens. */
static void snapshot(cgtp_editor *ed)
{
	cgtp_edit_state s;

	s.text = copy_bytes(ed->in.buf, ed->in.len);
	if (!s.text)
		return;
	s.len = ed->in.len;
	s.cursor = ed->in.cursor;
	if (ed->nundo == CGTP_EDITOR_UNDO) {
		free(ed->undo[0].text);
		memmove(ed->undo, ed->undo + 1, (CGTP_EDITOR_UNDO - 1) * sizeof ed->undo[0]);
		ed->nundo--;
	}
	ed->undo[ed->nundo++] = s;
}

static void remove_range(cgtp_editor *ed, size_t from, size_t to)
{
	memmove(ed->in.buf + from, ed->in.buf + to, ed->in.len - to);
	ed->in.len -= to - from;
	ed->in.buf[ed->in.len] = '\0';
	ed->in.cursor = from;
	ed->selecting = 0;
}

void cgtp_editor_erase(cgtp_editor *ed, size_t from, size_t to)
{
	ed->selecting = 0;
	if (to > ed->in.len)
		to = ed->in.len;
	if (from >= to)
		return;
	snapshot(ed);
	ed->typing = 0;
	remove_range(ed, from, to);
}

int cgtp_editor_selection(const cgtp_editor *ed, size_t *from, size_t *to)
{
	size_t a = ed->anchor < ed->in.len ? ed->anchor : ed->in.len;
	size_t c = ed->in.cursor;

	if (!ed->selecting || a == c)
		return 0;
	if (from)
		*from = a < c ? a : c;
	if (to)
		*to = a < c ? c : a;
	return 1;
}

void cgtp_editor_deselect(cgtp_editor *ed)
{
	ed->selecting = 0;
}

static int cut_selection(cgtp_editor *ed)
{
	size_t from;
	size_t to;

	if (!cgtp_editor_selection(ed, &from, &to)) {
		ed->selecting = 0;
		return 0;
	}
	cgtp_editor_erase(ed, from, to);
	return 1;
}

cgtp_err cgtp_editor_set(cgtp_editor *ed, const char *text, size_t len)
{
	forget_undo(ed);
	ed->selecting = 0;
	ed->at = ed->nhistory;
	cgtp_input_clear(&ed->in);
	return len ? cgtp_input_insert(&ed->in, text, len) : CGTP_OK;
}

void cgtp_editor_clear(cgtp_editor *ed)
{
	cgtp_editor_erase(ed, 0, ed->in.len);
	ed->at = ed->nhistory;
}

cgtp_err cgtp_editor_insert(cgtp_editor *ed, const char *s, size_t n)
{
	size_t from;
	size_t to;

	ed->typing = 0;
	snapshot(ed);
	if (cgtp_editor_selection(ed, &from, &to))
		remove_range(ed, from, to);
	ed->selecting = 0;
	return cgtp_input_insert(&ed->in, s, n);
}

cgtp_err cgtp_editor_type(cgtp_editor *ed, uint32_t cp)
{
	size_t from;
	size_t to;
	int selected = cgtp_editor_selection(ed, &from, &to);

	/* Each word is its own step. */
	if (!ed->typing || selected || cp == ' ' || cp == '\n')
		snapshot(ed);
	ed->typing = 1;
	if (selected)
		remove_range(ed, from, to);
	ed->selecting = 0;
	return cgtp_input_insert_cp(&ed->in, cp);
}

void cgtp_editor_backspace(cgtp_editor *ed)
{
	if (!cut_selection(ed) && ed->in.cursor > 0)
		cgtp_editor_erase(ed, cgtp_utf8_prev(ed->in.buf, ed->in.cursor), ed->in.cursor);
}

static size_t next_char(const cgtp_editor *ed, size_t pos)
{
	uint32_t cp;

	return pos < ed->in.len ? pos + cgtp_utf8_decode(ed->in.buf + pos, ed->in.len - pos, &cp) : pos;
}

void cgtp_editor_delete(cgtp_editor *ed)
{
	if (!cut_selection(ed))
		cgtp_editor_erase(ed, ed->in.cursor, next_char(ed, ed->in.cursor));
}

/* 0 space, 1 word, 2 punctuation; bytes of non-ASCII characters are words. */
static int byte_class(unsigned char c)
{
	if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
		return 0;
	if (c >= 0x80 || c == '_' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
	    (c >= 'A' && c <= 'Z'))
		return 1;
	return 2;
}

static size_t word_left(const cgtp_editor *ed, size_t pos)
{
	int cls;

	while (pos > 0 && byte_class((unsigned char)ed->in.buf[pos - 1]) == 0)
		pos--;
	if (pos == 0)
		return 0;
	cls = byte_class((unsigned char)ed->in.buf[pos - 1]);
	while (pos > 0 && byte_class((unsigned char)ed->in.buf[pos - 1]) == cls)
		pos--;
	return pos;
}

static size_t word_right(const cgtp_editor *ed, size_t pos)
{
	int cls;

	while (pos < ed->in.len && byte_class((unsigned char)ed->in.buf[pos]) == 0)
		pos++;
	if (pos >= ed->in.len)
		return pos;
	cls = byte_class((unsigned char)ed->in.buf[pos]);
	while (pos < ed->in.len && byte_class((unsigned char)ed->in.buf[pos]) == cls)
		pos++;
	return pos;
}

void cgtp_editor_delete_word_left(cgtp_editor *ed)
{
	if (!cut_selection(ed))
		cgtp_editor_erase(ed, word_left(ed, ed->in.cursor), ed->in.cursor);
}

void cgtp_editor_delete_word_right(cgtp_editor *ed)
{
	if (!cut_selection(ed))
		cgtp_editor_erase(ed, ed->in.cursor, word_right(ed, ed->in.cursor));
}

void cgtp_editor_rubout(cgtp_editor *ed)
{
	size_t pos = ed->in.cursor;

	if (cut_selection(ed))
		return;
	while (pos > 0 && (ed->in.buf[pos - 1] == ' ' || ed->in.buf[pos - 1] == '\t'))
		pos--;
	while (pos > 0 && ed->in.buf[pos - 1] != ' ' && ed->in.buf[pos - 1] != '\t' &&
	       ed->in.buf[pos - 1] != '\n')
		pos--;
	cgtp_editor_erase(ed, pos, ed->in.cursor);
}

void cgtp_editor_kill_to_start(cgtp_editor *ed)
{
	size_t start = ed->in.cursor;

	if (cut_selection(ed))
		return;
	while (start > 0 && ed->in.buf[start - 1] != '\n')
		start--;
	if (start == ed->in.cursor && start > 0)
		start--;
	cgtp_editor_erase(ed, start, ed->in.cursor);
}

void cgtp_editor_kill_to_end(cgtp_editor *ed)
{
	size_t end = ed->in.cursor;

	if (cut_selection(ed))
		return;
	while (end < ed->in.len && ed->in.buf[end] != '\n')
		end++;
	if (end == ed->in.cursor && end < ed->in.len)
		end++;
	cgtp_editor_erase(ed, ed->in.cursor, end);
}

int cgtp_editor_undo(cgtp_editor *ed)
{
	cgtp_edit_state *s;

	ed->selecting = 0;
	ed->typing = 0;
	if (!ed->nundo)
		return 0;
	s = &ed->undo[--ed->nundo];
	cgtp_input_clear(&ed->in);
	if (s->len && cgtp_input_insert(&ed->in, s->text, s->len) != CGTP_OK) {
		ed->nundo++;
		return 0;
	}
	ed->in.cursor = s->cursor;
	free(s->text);
	return 1;
}

int cgtp_editor_move(cgtp_editor *ed, cgtp_motion motion, int extend, int width)
{
	size_t before = ed->in.cursor;
	size_t from;
	size_t to;

	ed->typing = 0;
	/* A plain arrow leaves a selection at its near edge. */
	if (!extend && (motion == CGTP_MOVE_LEFT || motion == CGTP_MOVE_RIGHT) &&
	    cgtp_editor_selection(ed, &from, &to)) {
		ed->in.cursor = motion == CGTP_MOVE_LEFT ? from : to;
		ed->selecting = 0;
		return 1;
	}
	if (extend && !ed->selecting) {
		ed->anchor = before;
		ed->selecting = 1;
	} else if (!extend) {
		ed->selecting = 0;
	}
	switch (motion) {
	case CGTP_MOVE_LEFT: cgtp_input_left(&ed->in); break;
	case CGTP_MOVE_RIGHT: cgtp_input_right(&ed->in); break;
	case CGTP_MOVE_WORD_LEFT: ed->in.cursor = word_left(ed, before); break;
	case CGTP_MOVE_WORD_RIGHT: ed->in.cursor = word_right(ed, before); break;
	case CGTP_MOVE_HOME: cgtp_input_home(&ed->in); break;
	case CGTP_MOVE_END: cgtp_input_end(&ed->in); break;
	case CGTP_MOVE_UP: cgtp_input_move_vertical(&ed->in, width, -1); break;
	case CGTP_MOVE_DOWN: cgtp_input_move_vertical(&ed->in, width, 1); break;
	}
	return ed->in.cursor != before;
}

int cgtp_editor_on_first_row(const cgtp_editor *ed, int width)
{
	int row;
	int col;

	cgtp_input_cursor_pos(&ed->in, width, &row, &col);
	return row == 0;
}

int cgtp_editor_on_last_row(const cgtp_editor *ed, int width)
{
	int row;
	int col;

	cgtp_input_cursor_pos(&ed->in, width, &row, &col);
	return (size_t)row + 1 >= cgtp_input_wrap(&ed->in, width, NULL, NULL, 0);
}

cgtp_err cgtp_editor_history_add(cgtp_editor *ed, const char *text)
{
	char **grown;
	char *copy;
	size_t len = text ? strlen(text) : 0;

	if (!len || (ed->nhistory && strcmp(ed->history[ed->nhistory - 1], text) == 0)) {
		ed->at = ed->nhistory;
		return CGTP_OK;
	}
	copy = copy_bytes(text, len);
	if (!copy)
		return CGTP_ERR_NOMEM;
	if (ed->nhistory == CGTP_EDITOR_HISTORY) {
		free(ed->history[0]);
		memmove(ed->history, ed->history + 1, (ed->nhistory - 1) * sizeof *ed->history);
		ed->nhistory--;
	}
	grown = realloc(ed->history, (ed->nhistory + 1) * sizeof *grown);
	if (!grown) {
		free(copy);
		return CGTP_ERR_NOMEM;
	}
	ed->history = grown;
	ed->history[ed->nhistory++] = copy;
	ed->at = ed->nhistory;
	return CGTP_OK;
}

int cgtp_editor_history_step(cgtp_editor *ed, int dir)
{
	const char *text;
	size_t len;

	if ((dir < 0 && ed->at == 0) || (dir > 0 && ed->at >= ed->nhistory))
		return 0;
	if (ed->at >= ed->nhistory) {
		char *stash = copy_bytes(ed->in.buf, ed->in.len);

		if (!stash)
			return 0;
		free(ed->stash);
		ed->stash = stash;
		ed->at = ed->nhistory;
	}
	ed->at = dir < 0 ? ed->at - 1 : ed->at + 1;
	text = ed->at < ed->nhistory ? ed->history[ed->at] : ed->stash ? ed->stash : "";
	len = strlen(text);
	snapshot(ed);
	ed->typing = 0;
	ed->selecting = 0;
	cgtp_input_clear(&ed->in);
	if (len)
		(void)cgtp_input_insert(&ed->in, text, len);
	return 1;
}
