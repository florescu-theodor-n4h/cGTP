/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "input.h"

#include <stdlib.h>
#include <string.h>

#include "text.h"

void cgtp_input_init(cgtp_input *in)
{
	memset(in, 0, sizeof *in);
}

void cgtp_input_free(cgtp_input *in)
{
	free(in->buf);
	memset(in, 0, sizeof *in);
}

void cgtp_input_clear(cgtp_input *in)
{
	in->len = 0;
	in->cursor = 0;
	if (in->buf)
		in->buf[0] = '\0';
}

static cgtp_err reserve(cgtp_input *in, size_t extra)
{
	size_t need = in->len + extra + 1;
	size_t ncap;
	char *nb;

	if (need <= in->cap)
		return CGTP_OK;
	ncap = in->cap ? in->cap : 128;
	while (ncap < need)
		ncap *= 2;
	nb = realloc(in->buf, ncap);
	if (!nb)
		return CGTP_ERR_NOMEM;
	in->buf = nb;
	in->cap = ncap;
	return CGTP_OK;
}

cgtp_err cgtp_input_insert(cgtp_input *in, const char *s, size_t n)
{
	cgtp_err err = reserve(in, n);

	if (err != CGTP_OK)
		return err;
	memmove(in->buf + in->cursor + n, in->buf + in->cursor, in->len - in->cursor);
	memcpy(in->buf + in->cursor, s, n);
	in->len += n;
	in->cursor += n;
	in->buf[in->len] = '\0';
	return CGTP_OK;
}

cgtp_err cgtp_input_insert_cp(cgtp_input *in, uint32_t cp)
{
	char tmp[4];
	size_t n = cgtp_utf8_encode(cp, tmp);

	return cgtp_input_insert(in, tmp, n);
}

static void erase(cgtp_input *in, size_t from, size_t to)
{
	memmove(in->buf + from, in->buf + to, in->len - to);
	in->len -= to - from;
	in->buf[in->len] = '\0';
	in->cursor = from;
}

void cgtp_input_backspace(cgtp_input *in)
{
	if (in->cursor == 0)
		return;
	erase(in, cgtp_utf8_prev(in->buf, in->cursor), in->cursor);
}

void cgtp_input_delete(cgtp_input *in)
{
	uint32_t cp;
	size_t n;

	if (in->cursor >= in->len)
		return;
	n = cgtp_utf8_decode(in->buf + in->cursor, in->len - in->cursor, &cp);
	erase(in, in->cursor, in->cursor + n);
}

void cgtp_input_left(cgtp_input *in)
{
	in->cursor = cgtp_utf8_prev(in->buf, in->cursor);
}

void cgtp_input_right(cgtp_input *in)
{
	uint32_t cp;

	if (in->cursor < in->len)
		in->cursor += cgtp_utf8_decode(in->buf + in->cursor, in->len - in->cursor, &cp);
}

static size_t line_start(const cgtp_input *in, size_t pos)
{
	while (pos > 0 && in->buf[pos - 1] != '\n')
		pos--;
	return pos;
}

static size_t line_end(const cgtp_input *in, size_t pos)
{
	while (pos < in->len && in->buf[pos] != '\n')
		pos++;
	return pos;
}

void cgtp_input_home(cgtp_input *in)
{
	in->cursor = line_start(in, in->cursor);
}

void cgtp_input_end(cgtp_input *in)
{
	in->cursor = line_end(in, in->cursor);
}

void cgtp_input_kill_to_start(cgtp_input *in)
{
	size_t start = line_start(in, in->cursor);

	if (start == in->cursor && start > 0)
		start--;
	erase(in, start, in->cursor);
}

void cgtp_input_kill_to_end(cgtp_input *in)
{
	size_t end = line_end(in, in->cursor);

	if (end == in->cursor && end < in->len)
		end++;
	erase(in, in->cursor, end);
}

void cgtp_input_delete_word(cgtp_input *in)
{
	size_t pos = in->cursor;

	while (pos > 0 && (in->buf[pos - 1] == ' ' || in->buf[pos - 1] == '\t'))
		pos--;
	while (pos > 0 && in->buf[pos - 1] != ' ' && in->buf[pos - 1] != '\t' && in->buf[pos - 1] != '\n')
		pos--;
	erase(in, pos, in->cursor);
}

int cgtp_input_is_blank(const cgtp_input *in)
{
	size_t i;

	for (i = 0; i < in->len; i++) {
		if (in->buf[i] != ' ' && in->buf[i] != '\t' && in->buf[i] != '\n')
			return 0;
	}
	return 1;
}

size_t cgtp_input_wrap(const cgtp_input *in, int width, size_t *starts, size_t *ends, size_t cap)
{
	size_t rows = 0;
	size_t start = 0;
	size_t i = 0;
	size_t col = 0;
	size_t w = width > 0 ? (size_t)width : 1;

#define PUSH_ROW(s, e) \
	do { \
		if (rows < cap) { \
			starts[rows] = (s); \
			ends[rows] = (e); \
		} \
		rows++; \
	} while (0)

	while (i < in->len) {
		uint32_t cp;
		size_t n;
		size_t cw;

		if (in->buf[i] == '\n') {
			PUSH_ROW(start, i);
			i++;
			start = i;
			col = 0;
			continue;
		}
		n = cgtp_utf8_decode(in->buf + i, in->len - i, &cp);
		cw = (size_t)cgtp_wcwidth(cp);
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

static size_t row_for_cursor(const cgtp_input *in, const size_t *starts, size_t rows)
{
	size_t r = 0;
	size_t i;

	for (i = 0; i < rows; i++) {
		if (starts[i] <= in->cursor)
			r = i;
	}
	return r;
}

void cgtp_input_cursor_pos(const cgtp_input *in, int width, int *row, int *col)
{
	size_t cap = 64;
	size_t *starts = malloc(cap * 2 * sizeof *starts);
	size_t *ends;
	size_t rows;
	size_t r;

	*row = 0;
	*col = 0;
	if (!starts)
		return;
	ends = starts + cap;
	rows = cgtp_input_wrap(in, width, starts, ends, cap);
	if (rows > cap) {
		size_t *bigger;

		cap = rows;
		bigger = realloc(starts, cap * 2 * sizeof *starts);
		if (!bigger) {
			free(starts);
			return;
		}
		starts = bigger;
		ends = starts + cap;
		rows = cgtp_input_wrap(in, width, starts, ends, cap);
	}
	r = row_for_cursor(in, starts, rows);
	*row = (int)r;
	*col = (int)cgtp_text_width(in->buf + starts[r], in->cursor - starts[r]);
	if (width > 0 && *col >= width) {
		*row += 1;
		*col = 0;
	}
	free(starts);
}

void cgtp_input_move_vertical(cgtp_input *in, int width, int dir)
{
	size_t cap = 64;
	size_t *starts = malloc(cap * 2 * sizeof *starts);
	size_t *ends;
	size_t rows;
	size_t r;
	size_t target;
	size_t want_col;
	size_t pos;
	size_t cols = 0;

	if (!starts)
		return;
	ends = starts + cap;
	rows = cgtp_input_wrap(in, width, starts, ends, cap);
	if (rows > cap) {
		size_t *bigger;

		cap = rows;
		bigger = realloc(starts, cap * 2 * sizeof *starts);
		if (!bigger) {
			free(starts);
			return;
		}
		starts = bigger;
		ends = starts + cap;
		rows = cgtp_input_wrap(in, width, starts, ends, cap);
	}
	r = row_for_cursor(in, starts, rows);
	want_col = cgtp_text_width(in->buf + starts[r], in->cursor - starts[r]);
	if ((dir < 0 && r == 0) || (dir > 0 && r + 1 >= rows)) {
		free(starts);
		return;
	}
	target = dir < 0 ? r - 1 : r + 1;
	pos = starts[target];
	while (pos < ends[target]) {
		uint32_t cp;
		size_t n = cgtp_utf8_decode(in->buf + pos, ends[target] - pos, &cp);
		size_t cw = (size_t)cgtp_wcwidth(cp);

		if (cols + cw > want_col)
			break;
		cols += cw;
		pos += n;
	}
	in->cursor = pos;
	free(starts);
}
