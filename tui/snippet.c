/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "snippet.h"

#include <stdlib.h>
#include <string.h>

#include "text.h"
#include "viewer.h"

void cgtp_snippet_init(cgtp_snippet *s)
{
	memset(s, 0, sizeof *s);
	cgtp_editor_init(&s->ed);
	cgtp_input_init(&s->cmd);
	cgtp_buf_init(&s->picked);
	cgtp_buf_init(&s->out);
}

void cgtp_snippet_free(cgtp_snippet *s)
{
	cgtp_editor_free(&s->ed);
	cgtp_input_free(&s->cmd);
	cgtp_buf_free(&s->picked);
	cgtp_buf_free(&s->out);
	cgtp_snippet_init(s);
}

cgtp_err cgtp_snippet_open(cgtp_snippet *s, const char *text, size_t len)
{
	cgtp_err err;

	cgtp_snippet_free(s);
	err = cgtp_editor_set(&s->ed, text, len);
	s->ed.in.cursor = 0;
	return err;
}

int cgtp_snippet_cell(uint32_t cp)
{
	if (cp == '\t')
		return CGTP_SNIPPET_TAB;
	if (cp == 0xFFFD || cgtp_viewer_unsafe(cp))
		return 1;
	return cgtp_wcwidth(cp);
}

size_t cgtp_snippet_rows(const cgtp_snippet *s, int width, size_t *starts, size_t *ends, size_t cap)
{
	const cgtp_input *in = &s->ed.in;
	size_t rows = 0;
	size_t start = 0;
	size_t i = 0;
	size_t col = 0;
	size_t w = width > 0 ? (size_t)width : 1;

#define PUSH_ROW(a, b) \
	do { \
		if (rows < cap) { \
			starts[rows] = (a); \
			ends[rows] = (b); \
		} \
		rows++; \
	} while (0)

	while (i < in->len) {
		uint32_t cp;
		size_t n;
		size_t cw;

		if (in->buf[i] == '\n') {
			PUSH_ROW(start, i);
			start = ++i;
			col = 0;
			continue;
		}
		n = cgtp_utf8_decode(in->buf + i, in->len - i, &cp);
		cw = (size_t)cgtp_snippet_cell(cp);
		if (col + cw > w && i > start) {
			PUSH_ROW(start, i);
			start = i;
			col = 0;
		}
		col += cw;
		i += n;
	}
	PUSH_ROW(start, in->len);
#undef PUSH_ROW
	return rows;
}

/* All rows; the caller frees `*starts`, which also holds `*ends`. */
static size_t layout(const cgtp_snippet *s, int width, size_t **starts, size_t **ends)
{
	size_t rows = cgtp_snippet_rows(s, width, NULL, NULL, 0);

	*starts = malloc(rows * 2 * sizeof **starts);
	if (!*starts)
		return 0;
	*ends = *starts + rows;
	return cgtp_snippet_rows(s, width, *starts, *ends, rows);
}

static int cells(const cgtp_snippet *s, size_t from, size_t to)
{
	int n = 0;

	while (from < to) {
		uint32_t cp;

		from += cgtp_utf8_decode(s->ed.in.buf + from, to - from, &cp);
		n += cgtp_snippet_cell(cp);
	}
	return n;
}

static size_t offset_at(const cgtp_snippet *s, size_t start, size_t end, int col)
{
	int used = 0;

	while (start < end) {
		uint32_t cp;
		size_t n = cgtp_utf8_decode(s->ed.in.buf + start, end - start, &cp);

		used += cgtp_snippet_cell(cp);
		if (used > col)
			break;
		start += n;
	}
	return start;
}

static size_t cursor_row(const size_t *starts, size_t rows, size_t cursor)
{
	size_t r = 0;

	while (r + 1 < rows && starts[r + 1] <= cursor)
		r++;
	return r;
}

void cgtp_snippet_cursor_pos(const cgtp_snippet *s, int width, long *row, int *col)
{
	size_t *starts;
	size_t *ends;
	size_t rows = layout(s, width, &starts, &ends);
	size_t r;

	*row = 0;
	*col = 0;
	if (!rows)
		return;
	r = cursor_row(starts, rows, s->ed.in.cursor);
	*row = (long)r;
	*col = cells(s, starts[r], s->ed.in.cursor);
	free(starts);
}

void cgtp_snippet_move(cgtp_snippet *s, cgtp_motion motion, int extend, int width)
{
	s->pending = 0;
	if (motion != CGTP_MOVE_UP && motion != CGTP_MOVE_DOWN) {
		(void)cgtp_editor_move(&s->ed, motion, extend, width);
		return;
	}
	if (extend && !s->ed.selecting) {
		s->ed.anchor = s->ed.in.cursor;
		s->ed.selecting = 1;
	} else if (!extend) {
		s->ed.selecting = 0;
	}
	s->ed.typing = 0;
	{
		long row;
		int col;
		size_t *starts;
		size_t *ends;
		size_t rows;

		cgtp_snippet_cursor_pos(s, width, &row, &col);
		row += motion == CGTP_MOVE_UP ? -1 : 1;
		rows = layout(s, width, &starts, &ends);
		if (!rows)
			return;
		if (row >= 0 && (size_t)row < rows)
			s->ed.in.cursor = offset_at(s, starts[row], ends[row], col);
		free(starts);
	}
}

void cgtp_snippet_point(cgtp_snippet *s, long row, int col, int drag, int width)
{
	size_t *starts;
	size_t *ends;
	size_t rows = layout(s, width, &starts, &ends);

	s->pending = 0;
	if (!rows)
		return;
	if (row < 0)
		row = 0;
	if ((size_t)row >= rows)
		row = (long)rows - 1;
	s->ed.in.cursor = offset_at(s, starts[row], ends[row], col);
	free(starts);
	if (!drag) {
		s->ed.selecting = 0;
		s->visual = 0;
		s->ed.anchor = s->ed.in.cursor;
	} else if (s->ed.in.cursor != s->ed.anchor) {
		s->visual = 1;
	}
}

int cgtp_snippet_selection(const cgtp_snippet *s, size_t *from, size_t *to)
{
	const cgtp_input *in = &s->ed.in;
	size_t a = s->ed.anchor < in->len ? s->ed.anchor : in->len;
	size_t lo = a < in->cursor ? a : in->cursor;
	size_t hi = a < in->cursor ? in->cursor : a;

	if (!s->visual)
		return cgtp_editor_selection(&s->ed, from, to);
	if (s->visual == 2) {
		while (lo > 0 && in->buf[lo - 1] != '\n')
			lo--;
		while (hi < in->len && in->buf[hi] != '\n')
			hi++;
	}
	/* The character (or newline) under the far end belongs to it. */
	if (hi < in->len) {
		uint32_t cp;

		hi += cgtp_utf8_decode(in->buf + hi, in->len - hi, &cp);
	}
	*from = lo;
	*to = hi;
	return hi > lo;
}

static void unselect(cgtp_snippet *s)
{
	s->visual = 0;
	s->ed.selecting = 0;
}

static cgtp_snip_action output(cgtp_snippet *s, cgtp_snip_action action, const char *text, size_t n)
{
	cgtp_buf_reset(&s->out);
	return cgtp_buf_append(&s->out, text ? text : "", n) == CGTP_OK ? action : CGTP_SNIP_NONE;
}

cgtp_snip_action cgtp_snippet_pick(cgtp_snippet *s)
{
	size_t from;
	size_t to;

	if (!cgtp_snippet_selection(s, &from, &to))
		return CGTP_SNIP_NONE;
	if (s->picked.len && s->picked.data[s->picked.len - 1] != '\n' &&
	    cgtp_buf_append(&s->picked, "\n", 1) != CGTP_OK)
		return CGTP_SNIP_NONE;
	if (cgtp_buf_append(&s->picked, s->ed.in.buf + from, to - from) != CGTP_OK)
		return CGTP_SNIP_NONE;
	s->npicked++;
	unselect(s);
	return output(s, CGTP_SNIP_COPY, s->picked.data, s->picked.len);
}

static cgtp_snip_action save(cgtp_snippet *s, const char *path, int force, int picked)
{
	size_t from;
	size_t to;

	s->path = path;
	s->force = force;
	if (picked)
		return s->npicked ? output(s, CGTP_SNIP_SAVE, s->picked.data, s->picked.len) :
		       CGTP_SNIP_NONE;
	if (cgtp_snippet_selection(s, &from, &to))
		return output(s, CGTP_SNIP_SAVE, s->ed.in.buf + from, to - from);
	return output(s, CGTP_SNIP_SAVE, s->ed.in.buf, s->ed.in.len);
}

/* w FILE: the selection or the snippet; wp FILE: the collected ranges. */
static cgtp_snip_action run_command(cgtp_snippet *s)
{
	const char *line = s->cmd.buf ? s->cmd.buf : "";
	const char *p = line + 1;
	int picked = 0;
	int force = 0;

	s->command = 0;
	if (strcmp(line, "q") == 0)
		return CGTP_SNIP_CLOSE;
	if (*line != 'w')
		return CGTP_SNIP_NONE;
	if (*p == 'p') {
		picked = 1;
		p++;
	}
	if (*p == '!') {
		force = 1;
		p++;
	}
	if (*p != ' ')
		return CGTP_SNIP_NONE;
	p += strspn(p, " ");
	return *p ? save(s, p, force, picked) : CGTP_SNIP_NONE;
}

static cgtp_snip_action command_key(cgtp_snippet *s, uint32_t ch)
{
	if (ch == '\r' || ch == '\n')
		return run_command(s);
	if (ch == 8 || ch == 127) {
		if (!s->cmd.len)
			s->command = 0;
		cgtp_input_backspace(&s->cmd);
	} else if (ch >= 32) {
		(void)cgtp_input_insert_cp(&s->cmd, ch);
	}
	return CGTP_SNIP_NONE;
}

static void open_command(cgtp_snippet *s, const char *start)
{
	s->command = 1;
	cgtp_input_clear(&s->cmd);
	(void)cgtp_input_insert(&s->cmd, start, strlen(start));
}

static void delete_line(cgtp_snippet *s, int keep_line)
{
	cgtp_input *in = &s->ed.in;
	size_t from = in->cursor;
	size_t to = in->cursor;

	while (from > 0 && in->buf[from - 1] != '\n')
		from--;
	while (to < in->len && in->buf[to] != '\n')
		to++;
	if (!keep_line) {
		if (to < in->len)
			to++;
		else if (from > 0)
			from--;
	}
	cgtp_editor_erase(&s->ed, from, to);
	in->cursor = from < in->len ? from : in->len;
}

static void insert_key(cgtp_snippet *s, uint32_t ch)
{
	if (ch == 8 || ch == 127)
		cgtp_editor_backspace(&s->ed);
	else if (ch == '\r' || ch == '\n')
		(void)cgtp_editor_type(&s->ed, '\n');
	else if (ch == '\t' || ch >= 32)
		(void)cgtp_editor_type(&s->ed, ch);
}

static void start_insert(cgtp_snippet *s)
{
	unselect(s);
	s->insert = 1;
}

cgtp_snip_action cgtp_snippet_key(cgtp_snippet *s, uint32_t ch)
{
	char pending = s->pending;

	s->pending = 0;
	if (s->command)
		return command_key(s, ch);
	if (s->insert) {
		insert_key(s, ch);
		return CGTP_SNIP_NONE;
	}
	switch (ch) {
	case 'h': cgtp_snippet_move(s, CGTP_MOVE_LEFT, 0, 0); break;
	case 'l': cgtp_snippet_move(s, CGTP_MOVE_RIGHT, 0, 0); break;
	case 'b': cgtp_snippet_move(s, CGTP_MOVE_WORD_LEFT, 0, 0); break;
	case 'w': cgtp_snippet_move(s, CGTP_MOVE_WORD_RIGHT, 0, 0); break;
	case '0': cgtp_snippet_move(s, CGTP_MOVE_HOME, 0, 0); break;
	case '$': cgtp_snippet_move(s, CGTP_MOVE_END, 0, 0); break;
	case 'g': s->ed.in.cursor = 0; break;
	case 'G': s->ed.in.cursor = s->ed.in.len; break;
	case 'v':
	case 'V':
		if (s->visual) {
			unselect(s);
		} else {
			s->ed.selecting = 0;
			s->ed.anchor = s->ed.in.cursor;
			s->visual = ch == 'V' ? 2 : 1;
		}
		break;
	case 'y': {
		cgtp_snip_action action = cgtp_snippet_pick(s);

		if (action != CGTP_SNIP_NONE)
			return action;
		return output(s, CGTP_SNIP_COPY, s->ed.in.buf, s->ed.in.len);
	}
	case 'z':
		cgtp_buf_reset(&s->picked);
		s->npicked = 0;
		unselect(s);
		break;
	case 'i': start_insert(s); break;
	case 'a':
		cgtp_snippet_move(s, CGTP_MOVE_RIGHT, 0, 0);
		start_insert(s);
		break;
	case 'o':
		cgtp_snippet_move(s, CGTP_MOVE_END, 0, 0);
		start_insert(s);
		(void)cgtp_editor_type(&s->ed, '\n');
		break;
	case 'O':
		cgtp_snippet_move(s, CGTP_MOVE_HOME, 0, 0);
		start_insert(s);
		(void)cgtp_editor_type(&s->ed, '\n');
		cgtp_input_left(&s->ed.in);
		break;
	case 'x': {
		size_t from;
		size_t to;

		if (cgtp_snippet_selection(s, &from, &to)) {
			cgtp_editor_erase(&s->ed, from, to);
			unselect(s);
		} else {
			cgtp_editor_delete(&s->ed);
		}
		break;
	}
	case 'D': cgtp_editor_kill_to_end(&s->ed); break;
	case 'd':
	case 'c':
		if ((uint32_t)(unsigned char)pending != ch) {
			s->pending = (char)ch;
			break;
		}
		unselect(s);
		delete_line(s, ch == 'c');
		if (ch == 'c')
			s->insert = 1;
		break;
	case 'u':
		unselect(s);
		(void)cgtp_editor_undo(&s->ed);
		break;
	case ':': open_command(s, ""); break;
	case 's': open_command(s, "w "); break;
	case 'q':
	case '\r':
	case '\n':
	case 3: return CGTP_SNIP_CLOSE;
	default: break;
	}
	return CGTP_SNIP_NONE;
}

cgtp_snip_action cgtp_snippet_escape(cgtp_snippet *s)
{
	size_t from;
	size_t to;

	s->pending = 0;
	if (s->command)
		s->command = 0;
	else if (s->insert)
		s->insert = 0;
	else if (s->visual || cgtp_editor_selection(&s->ed, &from, &to))
		unselect(s);
	else
		return CGTP_SNIP_CLOSE;
	return CGTP_SNIP_NONE;
}
