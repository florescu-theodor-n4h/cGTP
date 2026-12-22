/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * ncurses based implementation of the TUI module. Owns all terminal state.
 */
#include <locale.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <curses.h>

#include "input.h"
#include "render.h"
#include "text.h"
#include "tui.h"

#define MAX_INPUT_ROWS 6
#define SIDEBAR_WIDTH 30
#define SIDEBAR_MIN_COLS 72
#define SPINNER_FRAMES 10
#define SPINNER_MS 90
#define FLASH_MS 3000
#define OSC52_LIMIT 74000

enum ui_mode { MODE_INSERT, MODE_NORMAL, MODE_PANEL };

struct view_msg {
	cgtp_ui_role role;
	char *text;
	size_t len, cap;
	time_t when;
	cgtp_rendered r;
	int width;
	int dirty;
};

struct conv_entry {
	int64_t id;
	char *title;
	time_t updated;
	size_t messages;
};

struct style_def {
	short fg256, bg256, fg8, bg8;
	attr_t attrs;
};

struct cgtp_tui {
	SCREEN *screen;
	int dark;

	struct view_msg *msgs;
	size_t nmsgs, msgs_cap;

	char *notice;
	cgtp_rendered notice_r;
	int notice_width;
	int notice_dirty;

	char *status;
	char flash[160];
	long long flash_until;

	int busy;
	int spinner;
	long long spinner_at;

	struct conv_entry *convs;
	size_t nconvs;
	int64_t active;
	size_t sel;

	int sidebar;
	enum ui_mode mode;

	long scroll;
	long last_total;

	cgtp_input input;
	int in_scroll;

	int rows, cols;
	int sidebar_w, main_x, main_w;
	int chat_h, input_rows;

	int dirty;
	int pending_valid;
	wint_t pending_ch;
	int pending_rc;

	char *event_text;
	attr_t attrs[CGTP_ST_COUNT];
	short pairs[CGTP_ST_COUNT];
};

#define D (-1)
#ifdef A_ITALIC
#define ITAL A_ITALIC
#else
#define ITAL A_DIM
#endif

/* fg256, bg256, fg8, bg8, attrs */
static const struct style_def dark_theme[CGTP_ST_COUNT] = {
	[CGTP_ST_TEXT] = { D, D, D, D, 0 },
	[CGTP_ST_BOLD] = { D, D, D, D, A_BOLD },
	[CGTP_ST_ITALIC] = { D, D, D, D, ITAL },
	[CGTP_ST_BOLDITALIC] = { D, D, D, D, A_BOLD | ITAL },
	[CGTP_ST_CODE] = { 215, 237, COLOR_YELLOW, D, 0 },
	[CGTP_ST_LINK] = { 39, D, COLOR_CYAN, D, A_UNDERLINE },
	[CGTP_ST_URL] = { 244, D, COLOR_BLUE, D, A_DIM },
	[CGTP_ST_H1] = { 75, D, COLOR_BLUE, D, A_BOLD | A_UNDERLINE },
	[CGTP_ST_H2] = { 75, D, COLOR_BLUE, D, A_BOLD },
	[CGTP_ST_H3] = { 117, D, COLOR_CYAN, D, A_BOLD },
	[CGTP_ST_QUOTE] = { 245, D, COLOR_GREEN, D, ITAL },
	[CGTP_ST_BULLET] = { 75, D, COLOR_BLUE, D, A_BOLD },
	[CGTP_ST_RULE] = { 240, D, COLOR_BLUE, D, 0 },
	[CGTP_ST_BORDER] = { 240, D, COLOR_BLUE, D, 0 },
	[CGTP_ST_TABLE_HEAD] = { 75, D, COLOR_BLUE, D, A_BOLD },
	[CGTP_ST_CB] = { 252, 236, D, COLOR_BLACK, 0 },
	[CGTP_ST_CB_LABEL] = { 245, 238, COLOR_WHITE, COLOR_BLACK, A_BOLD },
	[CGTP_ST_CB_KEYWORD] = { 176, 236, COLOR_MAGENTA, COLOR_BLACK, A_BOLD },
	[CGTP_ST_CB_TYPE] = { 80, 236, COLOR_CYAN, COLOR_BLACK, 0 },
	[CGTP_ST_CB_STRING] = { 150, 236, COLOR_GREEN, COLOR_BLACK, 0 },
	[CGTP_ST_CB_NUMBER] = { 215, 236, COLOR_YELLOW, COLOR_BLACK, 0 },
	[CGTP_ST_CB_COMMENT] = { 244, 236, COLOR_BLUE, COLOR_BLACK, ITAL },
	[CGTP_ST_CB_ADDED] = { 114, 236, COLOR_GREEN, COLOR_BLACK, 0 },
	[CGTP_ST_CB_REMOVED] = { 203, 236, COLOR_RED, COLOR_BLACK, 0 },
	[CGTP_ST_USER] = { 114, D, COLOR_GREEN, D, A_BOLD },
	[CGTP_ST_ASSISTANT] = { 75, D, COLOR_BLUE, D, A_BOLD },
	[CGTP_ST_META] = { 244, D, COLOR_BLUE, D, A_DIM },
	[CGTP_ST_ERROR] = { 203, D, COLOR_RED, D, A_BOLD },
	[CGTP_ST_STATUS] = { 252, 238, COLOR_WHITE, COLOR_BLUE, 0 },
	[CGTP_ST_STATUS_BUSY] = { 16, 215, COLOR_BLACK, COLOR_YELLOW, A_BOLD },
	[CGTP_ST_SIDEBAR] = { D, D, D, D, 0 },
	[CGTP_ST_SIDEBAR_SEL] = { D, D, D, D, A_REVERSE },
	[CGTP_ST_SIDEBAR_ACTIVE] = { 75, D, COLOR_BLUE, D, A_BOLD },
	[CGTP_ST_INPUT] = { D, D, D, D, 0 },
	[CGTP_ST_PROMPT] = { 75, D, COLOR_BLUE, D, A_BOLD },
	[CGTP_ST_HINT] = { 244, D, COLOR_BLUE, D, A_DIM },
};

static const struct style_def light_theme[CGTP_ST_COUNT] = {
	[CGTP_ST_TEXT] = { D, D, D, D, 0 },
	[CGTP_ST_BOLD] = { D, D, D, D, A_BOLD },
	[CGTP_ST_ITALIC] = { D, D, D, D, ITAL },
	[CGTP_ST_BOLDITALIC] = { D, D, D, D, A_BOLD | ITAL },
	[CGTP_ST_CODE] = { 124, 254, COLOR_RED, D, 0 },
	[CGTP_ST_LINK] = { 26, D, COLOR_BLUE, D, A_UNDERLINE },
	[CGTP_ST_URL] = { 244, D, COLOR_BLUE, D, A_DIM },
	[CGTP_ST_H1] = { 25, D, COLOR_BLUE, D, A_BOLD | A_UNDERLINE },
	[CGTP_ST_H2] = { 25, D, COLOR_BLUE, D, A_BOLD },
	[CGTP_ST_H3] = { 31, D, COLOR_CYAN, D, A_BOLD },
	[CGTP_ST_QUOTE] = { 242, D, COLOR_GREEN, D, ITAL },
	[CGTP_ST_BULLET] = { 25, D, COLOR_BLUE, D, A_BOLD },
	[CGTP_ST_RULE] = { 248, D, COLOR_BLUE, D, 0 },
	[CGTP_ST_BORDER] = { 248, D, COLOR_BLUE, D, 0 },
	[CGTP_ST_TABLE_HEAD] = { 25, D, COLOR_BLUE, D, A_BOLD },
	[CGTP_ST_CB] = { 236, 254, D, COLOR_WHITE, 0 },
	[CGTP_ST_CB_LABEL] = { 240, 252, COLOR_BLACK, COLOR_WHITE, A_BOLD },
	[CGTP_ST_CB_KEYWORD] = { 125, 254, COLOR_MAGENTA, COLOR_WHITE, A_BOLD },
	[CGTP_ST_CB_TYPE] = { 30, 254, COLOR_CYAN, COLOR_WHITE, 0 },
	[CGTP_ST_CB_STRING] = { 28, 254, COLOR_GREEN, COLOR_WHITE, 0 },
	[CGTP_ST_CB_NUMBER] = { 130, 254, COLOR_YELLOW, COLOR_WHITE, 0 },
	[CGTP_ST_CB_COMMENT] = { 244, 254, COLOR_BLUE, COLOR_WHITE, ITAL },
	[CGTP_ST_CB_ADDED] = { 22, 254, COLOR_GREEN, COLOR_WHITE, 0 },
	[CGTP_ST_CB_REMOVED] = { 124, 254, COLOR_RED, COLOR_WHITE, 0 },
	[CGTP_ST_USER] = { 28, D, COLOR_GREEN, D, A_BOLD },
	[CGTP_ST_ASSISTANT] = { 25, D, COLOR_BLUE, D, A_BOLD },
	[CGTP_ST_META] = { 244, D, COLOR_BLUE, D, A_DIM },
	[CGTP_ST_ERROR] = { 160, D, COLOR_RED, D, A_BOLD },
	[CGTP_ST_STATUS] = { 236, 252, COLOR_BLACK, COLOR_CYAN, 0 },
	[CGTP_ST_STATUS_BUSY] = { 16, 220, COLOR_BLACK, COLOR_YELLOW, A_BOLD },
	[CGTP_ST_SIDEBAR] = { D, D, D, D, 0 },
	[CGTP_ST_SIDEBAR_SEL] = { D, D, D, D, A_REVERSE },
	[CGTP_ST_SIDEBAR_ACTIVE] = { 25, D, COLOR_BLUE, D, A_BOLD },
	[CGTP_ST_INPUT] = { D, D, D, D, 0 },
	[CGTP_ST_PROMPT] = { 25, D, COLOR_BLUE, D, A_BOLD },
	[CGTP_ST_HINT] = { 244, D, COLOR_BLUE, D, A_DIM },
};

static const char *const spinner_frames[SPINNER_FRAMES] = {
	"\xE2\xA0\x8B", "\xE2\xA0\x99", "\xE2\xA0\xB9", "\xE2\xA0\xB8", "\xE2\xA0\xBC",
	"\xE2\xA0\xB4", "\xE2\xA0\xA6", "\xE2\xA0\xA7", "\xE2\xA0\x87", "\xE2\xA0\x8F"
};

static long long now_ms(void)
{
	struct timespec ts;

	if (timespec_get(&ts, TIME_UTC) == 0)
		return 0;
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void flash_msg(cgtp_tui *tui, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(tui->flash, sizeof tui->flash, fmt, ap);
	va_end(ap);
	tui->flash_until = now_ms() + FLASH_MS;
	tui->dirty = 1;
}

/* ------------------------------------------------------------------ */
/* Theme                                                              */
/* ------------------------------------------------------------------ */

static void apply_theme(cgtp_tui *tui)
{
	const struct style_def *theme = tui->dark ? dark_theme : light_theme;
	int colors = has_colors();
	int i;

	for (i = 0; i < CGTP_ST_COUNT; i++) {
		tui->attrs[i] = theme[i].attrs;
		tui->pairs[i] = 0;
		if (colors && (theme[i].fg256 != D || theme[i].bg256 != D || theme[i].bg8 != D ||
		               theme[i].fg8 != D)) {
			int rich = COLORS >= 256;
			short fg = rich ? theme[i].fg256 : theme[i].fg8;
			short bg = rich ? theme[i].bg256 : theme[i].bg8;

			if (init_pair((short)(i + 1), fg, bg) == OK)
				tui->pairs[i] = (short)(i + 1);
		}
	}
}

static void set_style(cgtp_tui *tui, cgtp_style st)
{
	attr_set(tui->attrs[st], tui->pairs[st], NULL);
}

/* ------------------------------------------------------------------ */
/* Layout and drawing primitives                                      */
/* ------------------------------------------------------------------ */

static void relayout(cgtp_tui *tui)
{
	size_t starts_cap = 0;
	size_t rows;

	getmaxyx(stdscr, tui->rows, tui->cols);
	tui->sidebar_w = (tui->sidebar && tui->cols >= SIDEBAR_MIN_COLS) ? SIDEBAR_WIDTH : 0;
	tui->main_x = tui->sidebar_w ? tui->sidebar_w + 1 : 0;
	tui->main_w = tui->cols - tui->main_x;
	if (tui->main_w < 8)
		tui->main_w = 8;

	rows = cgtp_input_wrap(&tui->input, tui->main_w - 2, NULL, NULL, starts_cap);
	if (rows > MAX_INPUT_ROWS)
		rows = MAX_INPUT_ROWS;
	tui->input_rows = (int)rows;
	if (tui->input_rows > tui->rows - 3)
		tui->input_rows = tui->rows - 3 > 1 ? tui->rows - 3 : 1;
	tui->chat_h = tui->rows - 1 - tui->input_rows;
	if (tui->chat_h < 1)
		tui->chat_h = 1;
}

static int put_text(cgtp_tui *tui, int y, int x, int xmax, const char *s, size_t len, cgtp_style st)
{
	size_t cols = 0;
	size_t fit;

	if (x >= xmax || y < 0 || y >= tui->rows || len == 0)
		return x;
	fit = cgtp_text_clip(s, len, (size_t)(xmax - x), &cols);
	if (fit == 0)
		return x;
	set_style(tui, st);
	mvaddnstr(y, x, s, (int)fit);
	return x + (int)cols;
}

static void put_fill(cgtp_tui *tui, int y, int x, int xmax, cgtp_style st)
{
	static const char blanks[] = "                                                                ";

	if (y < 0 || y >= tui->rows)
		return;
	set_style(tui, st);
	while (x < xmax) {
		int n = xmax - x < (int)sizeof blanks - 1 ? xmax - x : (int)sizeof blanks - 1;

		mvaddnstr(y, x, blanks, n);
		x += n;
	}
}

static void draw_rline(cgtp_tui *tui, int y, int x, int xmax, const cgtp_rendered *r, size_t idx)
{
	const cgtp_rline *line = &r->lines[idx];
	uint32_t i;
	int cx = x;

	if (line->fill != CGTP_ST_TEXT)
		put_fill(tui, y, x, xmax, (cgtp_style)line->fill);
	for (i = 0; i < line->count; i++) {
		const cgtp_span *sp = &r->spans[line->first + i];

		cx = put_text(tui, y, cx, xmax, r->text + sp->off, sp->len, (cgtp_style)sp->style);
	}
}

/* ------------------------------------------------------------------ */
/* Message model                                                      */
/* ------------------------------------------------------------------ */

static int content_width(const cgtp_tui *tui)
{
	int w = tui->main_w - 3;

	return w < 8 ? 8 : w;
}

static void ensure_rendered(cgtp_tui *tui, struct view_msg *m)
{
	int w = content_width(tui);

	if (!m->dirty && m->width == w)
		return;
	if (m->role != CGTP_UI_USER)
		cgtp_render_markdown(&m->r, m->text ? m->text : "", m->len, w);
	else
		cgtp_render_plain(&m->r, m->text ? m->text : "", m->len, w, CGTP_ST_TEXT);
	m->width = w;
	m->dirty = 0;
}

static void ensure_notice(cgtp_tui *tui)
{
	int w = content_width(tui);

	if (!tui->notice || (!tui->notice_dirty && tui->notice_width == w))
		return;
	cgtp_render_plain(&tui->notice_r, tui->notice, strlen(tui->notice), w, CGTP_ST_ERROR);
	tui->notice_width = w;
	tui->notice_dirty = 0;
}

static long total_rows(cgtp_tui *tui)
{
	long total = 0;
	size_t i;

	for (i = 0; i < tui->nmsgs; i++) {
		ensure_rendered(tui, &tui->msgs[i]);
		total += (long)tui->msgs[i].r.nlines + 2;
	}
	if (tui->notice) {
		ensure_notice(tui);
		total += (long)tui->notice_r.nlines + 1;
	}
	return total;
}

static void free_msg(struct view_msg *m)
{
	free(m->text);
	cgtp_rendered_free(&m->r);
}

static void format_time(time_t when, char *out, size_t cap)
{
	struct tm *tm = localtime(&when);

	if (!tm || strftime(out, cap, "%H:%M", tm) == 0)
		out[0] = '\0';
}

static void draw_message_row(cgtp_tui *tui, struct view_msg *m, long k, int y, int x, int xmax)
{
	if (k == 0) {
		char stamp[16];
		cgtp_style st = m->role == CGTP_UI_USER ? CGTP_ST_USER :
		                m->role == CGTP_UI_INFO ? CGTP_ST_META : CGTP_ST_ASSISTANT;
		const char *label = m->role == CGTP_UI_USER ? "You" :
		                    m->role == CGTP_UI_INFO ? "cGTP" : "Assistant";
		int cx;

		format_time(m->when, stamp, sizeof stamp);
		cx = put_text(tui, y, x, xmax, "\xE2\x96\x8C ", 4, st);
		cx = put_text(tui, y, cx, xmax, label, strlen(label), st);
		if (stamp[0]) {
			cx = put_text(tui, y, cx, xmax, "  ", 2, CGTP_ST_META);
			put_text(tui, y, cx, xmax, stamp, strlen(stamp), CGTP_ST_META);
		}
	} else if ((size_t)k <= m->r.nlines) {
		draw_rline(tui, y, x + 2, xmax, &m->r, (size_t)(k - 1));
	}
}

static void draw_welcome(cgtp_tui *tui, int y0, int x0, int x1)
{
	static const char *const lines[] = {
		"cGTP",
		"A minimal terminal chat client",
		"",
		"Enter         send message",
		"Alt+Enter     new line (also Ctrl+J)",
		"Ctrl+N        new conversation",
		"Ctrl+B        conversation list",
		"Ctrl+Y        copy last code block",
		"PgUp / PgDn   scroll history",
		"Esc           stop generation / vim-style normal mode",
		"Ctrl+C        stop generation, or quit",
		"/help         more commands"
	};
	int count = (int)(sizeof lines / sizeof lines[0]);
	int y = y0 + (tui->chat_h - count) / 2;
	int i;

	if (y < y0)
		y = y0;
	for (i = 0; i < count && y + i < y0 + tui->chat_h; i++)
		put_text(tui, y + i, x0 + 2, x1, lines[i], strlen(lines[i]),
		         i == 0 ? CGTP_ST_ASSISTANT : CGTP_ST_HINT);
}

static void draw_chat(cgtp_tui *tui)
{
	long total = total_rows(tui);
	long maxscroll;
	long top;
	long pos = 0;
	int x0 = tui->main_x;
	int x1 = tui->main_x + tui->main_w;
	size_t i;

	if (tui->scroll > 0 && total > tui->last_total)
		tui->scroll += total - tui->last_total;
	tui->last_total = total;
	maxscroll = total > tui->chat_h ? total - tui->chat_h : 0;
	if (tui->scroll > maxscroll)
		tui->scroll = maxscroll;
	if (tui->scroll < 0)
		tui->scroll = 0;
	top = total > tui->chat_h ? total - tui->chat_h - tui->scroll : 0;

	if (tui->nmsgs == 0 && !tui->notice)
		draw_welcome(tui, 0, x0, x1);

	for (i = 0; i < tui->nmsgs; i++) {
		struct view_msg *m = &tui->msgs[i];
		long h = (long)m->r.nlines + 2;
		long k;

		for (k = 0; k < h; k++) {
			long vrow = pos + k;

			if (vrow >= top && vrow < top + tui->chat_h)
				draw_message_row(tui, m, k, (int)(vrow - top), x0, x1);
		}
		pos += h;
	}
	if (tui->notice) {
		long k;

		for (k = 0; k < (long)tui->notice_r.nlines; k++) {
			long vrow = pos + k;

			if (vrow >= top && vrow < top + tui->chat_h)
				draw_rline(tui, (int)(vrow - top), x0 + 2, x1, &tui->notice_r, (size_t)k);
		}
	}
}

static void draw_sidebar(cgtp_tui *tui)
{
	int h = tui->rows;
	int list_h = h - 2;
	int first = 0;
	int row;
	size_t i;
	const char *title = " Conversations";

	if (!tui->sidebar_w)
		return;
	put_fill(tui, 0, 0, tui->sidebar_w, CGTP_ST_SIDEBAR);
	put_text(tui, 0, 0, tui->sidebar_w, title, strlen(title),
	         tui->mode == MODE_PANEL ? CGTP_ST_ASSISTANT : CGTP_ST_SIDEBAR);
	for (row = 0; row < h; row++) {
		set_style(tui, CGTP_ST_BORDER);
		mvaddnstr(row, tui->sidebar_w, "\xE2\x94\x82", 3);
	}
	if (list_h < 1)
		return;
	if ((int)tui->sel >= list_h)
		first = (int)tui->sel - list_h + 1;
	for (i = (size_t)first; i < tui->nconvs && (int)(i - (size_t)first) < list_h; i++) {
		int y = 1 + (int)(i - (size_t)first);
		const struct conv_entry *c = &tui->convs[i];
		int selected = tui->mode == MODE_PANEL && i == tui->sel;
		cgtp_style st = selected ? CGTP_ST_SIDEBAR_SEL :
		                c->id == tui->active ? CGTP_ST_SIDEBAR_ACTIVE : CGTP_ST_SIDEBAR;
		int cx;

		put_fill(tui, y, 0, tui->sidebar_w, st);
		cx = put_text(tui, y, 0, tui->sidebar_w, c->id == tui->active ? " \xE2\x97\x8F " : "   ",
		              c->id == tui->active ? 5 : 3, st);
		put_text(tui, y, cx, tui->sidebar_w, c->title, strlen(c->title), st);
	}
	if (tui->nconvs == 0)
		put_text(tui, 2, 0, tui->sidebar_w, "  (no saved chats)", 18, CGTP_ST_HINT);
	if (tui->mode == MODE_PANEL) {
		const char *hint = " Enter open  d delete  n new";

		put_text(tui, h - 1, 0, tui->sidebar_w, hint, strlen(hint), CGTP_ST_HINT);
	}
}

static void draw_status(cgtp_tui *tui)
{
	int y = tui->chat_h;
	int x0 = tui->main_x;
	int x1 = tui->main_x + tui->main_w;
	cgtp_style st = tui->busy ? CGTP_ST_STATUS_BUSY : CGTP_ST_STATUS;
	char right[256];
	const char *left;
	int rwidth;
	int cx;

	put_fill(tui, y, x0, x1, st);

	char hint[128];

	if (tui->busy) {
		snprintf(hint, sizeof hint, "%s generating  Esc to stop ",
		         spinner_frames[tui->spinner % SPINNER_FRAMES]);
	} else if (tui->mode == MODE_NORMAL) {
		snprintf(hint, sizeof hint, "NORMAL  j/k g/G scroll  i insert  y copy  q quit ");
	} else if (tui->mode == MODE_PANEL) {
		snprintf(hint, sizeof hint, "CHATS  j/k move  Enter open  Esc back ");
	} else {
		snprintf(hint, sizeof hint, "Enter send  Alt+Enter newline  Ctrl+B chats ");
	}
	if (tui->scroll > 0)
		snprintf(right, sizeof right, "\xE2\x86\x91%ld  %s", tui->scroll, hint);
	else
		snprintf(right, sizeof right, "%s", hint);
	rwidth = (int)cgtp_text_width(right, strlen(right));
	if (rwidth > tui->main_w / 2) {
		right[0] = '\0';
		rwidth = 0;
		if (tui->busy) {
			snprintf(right, sizeof right, "%s ", spinner_frames[tui->spinner % SPINNER_FRAMES]);
			rwidth = (int)cgtp_text_width(right, strlen(right));
		}
	}

	left = tui->flash_until > now_ms() ? tui->flash : (tui->status ? tui->status : "");
	cx = put_text(tui, y, x0, x1 - rwidth, " ", 1, st);
	put_text(tui, y, cx, x1 - rwidth - 1, left, strlen(left), st);
	if (rwidth)
		put_text(tui, y, x1 - rwidth, x1, right, strlen(right), st);
}

static void draw_input(cgtp_tui *tui)
{
	int width = tui->main_w - 2;
	size_t cap = MAX_INPUT_ROWS * 4;
	size_t starts[MAX_INPUT_ROWS * 4];
	size_t ends[MAX_INPUT_ROWS * 4];
	size_t rows = cgtp_input_wrap(&tui->input, width, starts, ends, cap);
	int crow, ccol;
	int y0 = tui->chat_h + 1;
	int r;
	int x0 = tui->main_x;
	int x1 = tui->main_x + tui->main_w;

	cgtp_input_cursor_pos(&tui->input, width, &crow, &ccol);
	if (tui->in_scroll > crow)
		tui->in_scroll = crow;
	if (crow - tui->in_scroll >= tui->input_rows)
		tui->in_scroll = crow - tui->input_rows + 1;
	if (tui->in_scroll < 0)
		tui->in_scroll = 0;

	for (r = 0; r < tui->input_rows; r++) {
		int vr = r + tui->in_scroll;
		int y = y0 + r;

		put_fill(tui, y, x0, x1, CGTP_ST_INPUT);
		put_text(tui, y, x0, x1, r == 0 && tui->in_scroll == 0 ? "\xE2\x80\xBA " : "  ",
		         r == 0 && tui->in_scroll == 0 ? 4 : 2,
		         tui->mode == MODE_INSERT ? CGTP_ST_PROMPT : CGTP_ST_HINT);
		if ((size_t)vr < rows && (size_t)vr < cap)
			put_text(tui, y, x0 + 2, x1, tui->input.buf + starts[vr], ends[vr] - starts[vr],
			         CGTP_ST_INPUT);
	}
	if (tui->mode == MODE_INSERT) {
		curs_set(1);
		move(y0 + crow - tui->in_scroll, x0 + 2 + ccol);
	} else {
		curs_set(0);
	}
}

static void draw(cgtp_tui *tui)
{
	relayout(tui);
	erase();
	draw_sidebar(tui);
	draw_chat(tui);
	draw_status(tui);
	draw_input(tui);
	wnoutrefresh(stdscr);
	doupdate();
	tui->dirty = 0;
}

/* ------------------------------------------------------------------ */
/* Clipboard (OSC 52, no external tools)                              */
/* ------------------------------------------------------------------ */

static void copy_text(cgtp_tui *tui, const char *text, size_t len)
{
	static const char alphabet[] =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	size_t i;
	size_t o = 0;
	char *b64;

	if (len == 0) {
		flash_msg(tui, "Nothing to copy");
		return;
	}
	if (len > OSC52_LIMIT) {
		flash_msg(tui, "Too large to copy (%zu bytes)", len);
		return;
	}
	b64 = malloc((len + 2) / 3 * 4 + 1);
	if (!b64) {
		flash_msg(tui, "Out of memory while copying");
		return;
	}
	for (i = 0; i < len; i += 3) {
		unsigned long v = (unsigned char)text[i] << 16;
		size_t rem = len - i;

		if (rem > 1)
			v |= (unsigned long)(unsigned char)text[i + 1] << 8;
		if (rem > 2)
			v |= (unsigned char)text[i + 2];
		b64[o++] = alphabet[(v >> 18) & 63];
		b64[o++] = alphabet[(v >> 12) & 63];
		b64[o++] = rem > 1 ? alphabet[(v >> 6) & 63] : '=';
		b64[o++] = rem > 2 ? alphabet[v & 63] : '=';
	}
	b64[o] = '\0';
	fputs("\033]52;c;", stdout);
	fputs(b64, stdout);
	fputs("\a", stdout);
	fflush(stdout);
	free(b64);
	flash_msg(tui, "Copied %zu bytes to the clipboard", len);
}

static struct view_msg *last_assistant(cgtp_tui *tui)
{
	size_t i = tui->nmsgs;

	while (i > 0) {
		i--;
		if (tui->msgs[i].role == CGTP_UI_ASSISTANT)
			return &tui->msgs[i];
	}
	return NULL;
}

static void copy_code_block(cgtp_tui *tui)
{
	struct view_msg *m = last_assistant(tui);

	if (!m) {
		flash_msg(tui, "Nothing to copy");
		return;
	}
	ensure_rendered(tui, m);
	if (m->r.nblocks > 0)
		copy_text(tui, m->r.blocks[m->r.nblocks - 1].code, m->r.blocks[m->r.nblocks - 1].code_len);
	else
		copy_text(tui, m->text, m->len);
}

/* ------------------------------------------------------------------ */
/* Input handling                                                     */
/* ------------------------------------------------------------------ */

static int peek_key(cgtp_tui *tui)
{
	if (tui->pending_valid)
		return 1;
	wtimeout(stdscr, 0);
	tui->pending_rc = get_wch(&tui->pending_ch);
	tui->pending_valid = tui->pending_rc != ERR;
	return tui->pending_valid;
}

static void scroll_by(cgtp_tui *tui, long delta)
{
	tui->scroll += delta;
	if (tui->scroll < 0)
		tui->scroll = 0;
	tui->dirty = 1;
}

static void set_event(cgtp_tui *tui, cgtp_ui_event *ev, cgtp_ui_event_type type, int64_t id)
{
	ev->type = type;
	ev->id = id;
	ev->text = tui->event_text;
}

static void do_submit(cgtp_tui *tui, cgtp_ui_event *ev)
{
	size_t len = tui->input.len;

	while (len > 0 && (tui->input.buf[len - 1] == ' ' || tui->input.buf[len - 1] == '\n' ||
	                   tui->input.buf[len - 1] == '\t'))
		len--;
	free(tui->event_text);
	tui->event_text = malloc(len + 1);
	if (!tui->event_text) {
		flash_msg(tui, "Out of memory");
		return;
	}
	memcpy(tui->event_text, tui->input.buf, len);
	tui->event_text[len] = '\0';
	cgtp_input_clear(&tui->input);
	tui->in_scroll = 0;
	tui->scroll = 0;
	tui->dirty = 1;
	set_event(tui, ev, CGTP_UI_EV_SUBMIT, 0);
}

static void handle_escape(cgtp_tui *tui, cgtp_ui_event *ev)
{
	if (tui->busy) {
		set_event(tui, ev, CGTP_UI_EV_CANCEL, 0);
		return;
	}
	if (tui->mode == MODE_INSERT)
		tui->mode = MODE_NORMAL;
	else if (tui->mode == MODE_PANEL)
		tui->mode = MODE_INSERT;
	tui->dirty = 1;
}

static void handle_panel_key(cgtp_tui *tui, wint_t ch, int is_code, cgtp_ui_event *ev)
{
	if (is_code && (ch == KEY_UP)) {
		if (tui->sel > 0)
			tui->sel--;
	} else if (is_code && ch == KEY_DOWN) {
		if (tui->sel + 1 < tui->nconvs)
			tui->sel++;
	} else if (!is_code && ch == 'k') {
		if (tui->sel > 0)
			tui->sel--;
	} else if (!is_code && ch == 'j') {
		if (tui->sel + 1 < tui->nconvs)
			tui->sel++;
	} else if (!is_code && (ch == '\r' || ch == '\n')) {
		if (tui->sel < tui->nconvs)
			set_event(tui, ev, CGTP_UI_EV_SWITCH, tui->convs[tui->sel].id);
	} else if ((is_code && ch == KEY_ENTER)) {
		if (tui->sel < tui->nconvs)
			set_event(tui, ev, CGTP_UI_EV_SWITCH, tui->convs[tui->sel].id);
	} else if ((!is_code && ch == 'd') || (is_code && ch == KEY_DC)) {
		if (tui->sel < tui->nconvs)
			set_event(tui, ev, CGTP_UI_EV_DELETE, tui->convs[tui->sel].id);
	} else if (!is_code && ch == 'n') {
		set_event(tui, ev, CGTP_UI_EV_NEW, 0);
	}
	tui->dirty = 1;
}

static void switch_adjacent(cgtp_tui *tui, int dir, cgtp_ui_event *ev)
{
	size_t i;

	for (i = 0; i < tui->nconvs; i++) {
		if (tui->convs[i].id == tui->active) {
			if (dir < 0 && i > 0)
				set_event(tui, ev, CGTP_UI_EV_SWITCH, tui->convs[i - 1].id);
			else if (dir > 0 && i + 1 < tui->nconvs)
				set_event(tui, ev, CGTP_UI_EV_SWITCH, tui->convs[i + 1].id);
			return;
		}
	}
}

static void handle_normal_key(cgtp_tui *tui, wint_t ch, int is_code, cgtp_ui_event *ev)
{
	long half = tui->chat_h / 2 > 0 ? tui->chat_h / 2 : 1;

	if (is_code) {
		if (ch == KEY_UP)
			scroll_by(tui, 1);
		else if (ch == KEY_DOWN)
			scroll_by(tui, -1);
		else if (ch == KEY_ENTER)
			tui->mode = MODE_INSERT;
		return;
	}
	switch (ch) {
	case 'k': scroll_by(tui, 1); break;
	case 'j': scroll_by(tui, -1); break;
	case 4: scroll_by(tui, -half); break;
	case 21: scroll_by(tui, half); break;
	case 'g': scroll_by(tui, 1000000L); break;
	case 'G': tui->scroll = 0; tui->dirty = 1; break;
	case 'i':
	case 'a':
	case '\r':
	case '\n':
		tui->mode = MODE_INSERT;
		tui->dirty = 1;
		break;
	case '/':
		tui->mode = MODE_INSERT;
		cgtp_input_insert(&tui->input, "/", 1);
		tui->dirty = 1;
		break;
	case 'y': copy_code_block(tui); break;
	case 'Y': {
		struct view_msg *m = last_assistant(tui);

		if (m)
			copy_text(tui, m->text, m->len);
		else
			flash_msg(tui, "Nothing to copy");
		break;
	}
	case '[': switch_adjacent(tui, -1, ev); break;
	case ']': switch_adjacent(tui, 1, ev); break;
	case 'q': set_event(tui, ev, CGTP_UI_EV_QUIT, 0); break;
	default: break;
	}
}

static void handle_insert_key(cgtp_tui *tui, wint_t ch, int is_code, cgtp_ui_event *ev)
{
	int width = tui->main_w - 2;

	if (is_code) {
		switch (ch) {
		case KEY_ENTER:
			if (tui->busy)
				flash_msg(tui, "Still generating, press Esc to stop");
			else if (!cgtp_input_is_blank(&tui->input))
				do_submit(tui, ev);
			break;
		case KEY_BACKSPACE: cgtp_input_backspace(&tui->input); break;
		case KEY_DC: cgtp_input_delete(&tui->input); break;
		case KEY_LEFT: cgtp_input_left(&tui->input); break;
		case KEY_RIGHT: cgtp_input_right(&tui->input); break;
		case KEY_HOME: cgtp_input_home(&tui->input); break;
		case KEY_END: cgtp_input_end(&tui->input); break;
		case KEY_UP:
		case KEY_DOWN: {
			size_t before = tui->input.cursor;

			cgtp_input_move_vertical(&tui->input, width, ch == KEY_UP ? -1 : 1);
			if (tui->input.cursor == before)
				scroll_by(tui, ch == KEY_UP ? 1 : -1);
			break;
		}
		default: break;
		}
		tui->dirty = 1;
		return;
	}

	switch (ch) {
	case '\r':
		if (peek_key(tui)) {
			cgtp_input_insert(&tui->input, "\n", 1);
		} else if (tui->busy) {
			flash_msg(tui, "Still generating, press Esc to stop");
		} else if (!cgtp_input_is_blank(&tui->input)) {
			do_submit(tui, ev);
		}
		break;
	case '\n': cgtp_input_insert(&tui->input, "\n", 1); break;
	case 127:
	case 8: cgtp_input_backspace(&tui->input); break;
	case 1: cgtp_input_home(&tui->input); break;
	case 5: cgtp_input_end(&tui->input); break;
	case 11: cgtp_input_kill_to_end(&tui->input); break;
	case 21: cgtp_input_kill_to_start(&tui->input); break;
	case 23: cgtp_input_delete_word(&tui->input); break;
	case '\t': cgtp_input_insert(&tui->input, "    ", 4); break;
	default:
		if (ch >= 32 && ch != 127 && !(ch >= 0xD800 && ch <= 0xDFFF) && ch <= 0x10FFFF)
			cgtp_input_insert_cp(&tui->input, (uint32_t)ch);
		break;
	}
	tui->dirty = 1;
}

static void handle_key(cgtp_tui *tui, wint_t ch, int is_code, cgtp_ui_event *ev)
{
	if (is_code && ch == KEY_RESIZE) {
		tui->dirty = 1;
		return;
	}
	if (!is_code && ch == 3) {
		set_event(tui, ev, tui->busy ? CGTP_UI_EV_CANCEL : CGTP_UI_EV_QUIT, 0);
		return;
	}
	if (!is_code && ch == 14) {
		set_event(tui, ev, CGTP_UI_EV_NEW, 0);
		return;
	}
	if (!is_code && ch == 12) {
		clearok(stdscr, TRUE);
		tui->dirty = 1;
		return;
	}
	if (!is_code && ch == 2) {
		tui->sidebar = !tui->sidebar;
		tui->mode = tui->sidebar ? MODE_PANEL : MODE_INSERT;
		tui->dirty = 1;
		return;
	}
	if (!is_code && ch == 25) {
		copy_code_block(tui);
		return;
	}
	if (is_code && (ch == KEY_PPAGE || ch == KEY_NPAGE)) {
		long page = tui->chat_h > 2 ? tui->chat_h - 1 : 1;

		scroll_by(tui, ch == KEY_PPAGE ? page : -page);
		return;
	}
	if (!is_code && ch == 27) {
		wtimeout(stdscr, 30);
		{
			wint_t next;
			int rc = get_wch(&next);

			if (rc == OK && (next == '\r' || next == '\n') && tui->mode == MODE_INSERT) {
				cgtp_input_insert(&tui->input, "\n", 1);
				tui->dirty = 1;
				return;
			}
			if (rc != ERR) {
				tui->pending_ch = next;
				tui->pending_rc = rc;
				tui->pending_valid = 1;
			}
		}
		handle_escape(tui, ev);
		return;
	}

	switch (tui->mode) {
	case MODE_INSERT: handle_insert_key(tui, ch, is_code, ev); break;
	case MODE_NORMAL: handle_normal_key(tui, ch, is_code, ev); break;
	case MODE_PANEL: handle_panel_key(tui, ch, is_code, ev); break;
	}
}

/* ------------------------------------------------------------------ */
/* Interface implementation                                           */
/* ------------------------------------------------------------------ */

static cgtp_err tui_open(const cgtp_tui_options *options, cgtp_tui **out)
{
	cgtp_tui *tui;

	*out = NULL;
	tui = calloc(1, sizeof *tui);
	if (!tui)
		return CGTP_ERR_NOMEM;
	cgtp_input_init(&tui->input);
	cgtp_rendered_init(&tui->notice_r);
	tui->dark = !(options && options->theme && strcmp(options->theme, "light") == 0);
	tui->sidebar = options ? options->show_sidebar : 0;
	tui->mode = MODE_INSERT;
	tui->dirty = 1;

	setlocale(LC_ALL, "");
	tui->screen = newterm(NULL, stdout, stdin);
	if (!tui->screen) {
		free(tui);
		return CGTP_ERR_UNSUPPORTED;
	}
	set_term(tui->screen);
	raw();
	noecho();
	nonl();
	keypad(stdscr, TRUE);
	set_escdelay(25);
	if (has_colors()) {
		start_color();
		use_default_colors();
	}
	apply_theme(tui);
	relayout(tui);
	*out = tui;
	return CGTP_OK;
}

static void tui_close(cgtp_tui *tui)
{
	size_t i;

	if (!tui)
		return;
	if (tui->screen) {
		curs_set(1);
		endwin();
		delscreen(tui->screen);
	}
	for (i = 0; i < tui->nmsgs; i++)
		free_msg(&tui->msgs[i]);
	free(tui->msgs);
	for (i = 0; i < tui->nconvs; i++)
		free(tui->convs[i].title);
	free(tui->convs);
	cgtp_rendered_free(&tui->notice_r);
	cgtp_input_free(&tui->input);
	free(tui->notice);
	free(tui->status);
	free(tui->event_text);
	free(tui);
}

static void tick(cgtp_tui *tui)
{
	long long now = now_ms();

	if (tui->busy && now - tui->spinner_at >= SPINNER_MS) {
		tui->spinner = (tui->spinner + 1) % SPINNER_FRAMES;
		tui->spinner_at = now;
		tui->dirty = 1;
	}
	if (tui->flash_until != 0 && now >= tui->flash_until) {
		tui->flash_until = 0;
		tui->dirty = 1;
	}
}

static int tui_poll(cgtp_tui *tui, int timeout_ms, cgtp_ui_event *ev)
{
	wint_t ch;
	int rc;

	ev->type = CGTP_UI_EV_NONE;
	ev->id = 0;
	ev->text = NULL;
	free(tui->event_text);
	tui->event_text = NULL;

	tick(tui);
	if (tui->dirty && !peek_key(tui))
		draw(tui);

	if (tui->pending_valid) {
		ch = tui->pending_ch;
		rc = tui->pending_rc;
		tui->pending_valid = 0;
	} else {
		if (tui->busy && (timeout_ms > SPINNER_MS || timeout_ms < 0))
			timeout_ms = SPINNER_MS;
		wtimeout(stdscr, timeout_ms);
		rc = get_wch(&ch);
	}
	if (rc == ERR) {
		tick(tui);
		return 0;
	}
	handle_key(tui, ch, rc == KEY_CODE_YES, ev);
	return ev->type != CGTP_UI_EV_NONE;
}

static void tui_clear_messages(cgtp_tui *tui)
{
	size_t i;

	for (i = 0; i < tui->nmsgs; i++)
		free_msg(&tui->msgs[i]);
	tui->nmsgs = 0;
	tui->scroll = 0;
	tui->last_total = 0;
	tui->dirty = 1;
}

static cgtp_err tui_add_message(cgtp_tui *tui, cgtp_ui_role role, const char *text, size_t len,
                                time_t when)
{
	struct view_msg *m;

	if (tui->nmsgs == tui->msgs_cap) {
		size_t ncap = tui->msgs_cap ? tui->msgs_cap * 2 : 16;
		struct view_msg *nm = realloc(tui->msgs, ncap * sizeof *nm);

		if (!nm)
			return CGTP_ERR_NOMEM;
		tui->msgs = nm;
		tui->msgs_cap = ncap;
	}
	m = &tui->msgs[tui->nmsgs];
	memset(m, 0, sizeof *m);
	cgtp_rendered_init(&m->r);
	m->role = role;
	m->when = when;
	m->dirty = 1;
	m->cap = len + 64;
	m->text = malloc(m->cap);
	if (!m->text)
		return CGTP_ERR_NOMEM;
	if (len)
		memcpy(m->text, text, len);
	m->len = len;
	m->text[len] = '\0';
	tui->nmsgs++;
	tui->dirty = 1;
	return CGTP_OK;
}

static cgtp_err tui_append_to_last(cgtp_tui *tui, const char *text, size_t len)
{
	struct view_msg *m;

	if (tui->nmsgs == 0)
		return CGTP_ERR_INVALID;
	m = &tui->msgs[tui->nmsgs - 1];
	if (m->len + len + 1 > m->cap) {
		size_t ncap = (m->len + len + 1) * 2;
		char *nt = realloc(m->text, ncap);

		if (!nt)
			return CGTP_ERR_NOMEM;
		m->text = nt;
		m->cap = ncap;
	}
	memcpy(m->text + m->len, text, len);
	m->len += len;
	m->text[m->len] = '\0';
	m->dirty = 1;
	tui->dirty = 1;
	return CGTP_OK;
}

static char *dup_clean(const char *s, int keep_newlines)
{
	size_t n = strlen(s);
	char *out = malloc(n + 1);
	size_t i;

	if (!out)
		return NULL;
	for (i = 0; i < n; i++) {
		int control = (unsigned char)s[i] < 0x20 || s[i] == 0x7F;

		out[i] = control && !(keep_newlines && s[i] == '\n') ? ' ' : s[i];
	}
	out[n] = '\0';
	return out;
}

static void tui_set_notice(cgtp_tui *tui, const char *message)
{
	free(tui->notice);
	tui->notice = message ? dup_clean(message, 1) : NULL;
	tui->notice_dirty = 1;
	if (!message)
		cgtp_rendered_reset(&tui->notice_r);
	tui->dirty = 1;
}

static void tui_set_status(cgtp_tui *tui, const char *text)
{
	free(tui->status);
	tui->status = text ? dup_clean(text, 0) : NULL;
	tui->dirty = 1;
}

static void tui_set_busy(cgtp_tui *tui, int busy)
{
	tui->busy = busy != 0;
	tui->spinner = 0;
	tui->spinner_at = now_ms();
	if (tui->busy && tui->mode == MODE_PANEL)
		tui->mode = MODE_INSERT;
	tui->dirty = 1;
}

static cgtp_err tui_set_conversations(cgtp_tui *tui, const cgtp_ui_conv *list, size_t count,
                                      int64_t active)
{
	struct conv_entry *entries = NULL;
	size_t i;

	if (count > 0) {
		entries = calloc(count, sizeof *entries);
		if (!entries)
			return CGTP_ERR_NOMEM;
		for (i = 0; i < count; i++) {
			entries[i].id = list[i].id;
			entries[i].updated = list[i].updated;
			entries[i].messages = list[i].messages;
			entries[i].title = dup_clean(list[i].title ? list[i].title : "", 0);
			if (!entries[i].title) {
				while (i > 0)
					free(entries[--i].title);
				free(entries);
				return CGTP_ERR_NOMEM;
			}
		}
	}
	for (i = 0; i < tui->nconvs; i++)
		free(tui->convs[i].title);
	free(tui->convs);
	tui->convs = entries;
	tui->nconvs = count;
	tui->active = active;
	if (tui->sel >= count)
		tui->sel = count ? count - 1 : 0;
	for (i = 0; i < count; i++) {
		if (entries[i].id == active && tui->mode != MODE_PANEL)
			tui->sel = i;
	}
	tui->dirty = 1;
	return CGTP_OK;
}

static void tui_redraw(cgtp_tui *tui)
{
	clearok(stdscr, TRUE);
	tui->dirty = 1;
}

static const cgtp_tui_iface tui_iface = {
	tui_open,
	tui_close,
	tui_poll,
	tui_clear_messages,
	tui_add_message,
	tui_append_to_last,
	tui_set_notice,
	tui_set_status,
	tui_set_busy,
	tui_set_conversations,
	tui_redraw
};

static const cgtp_module_info tui_info = {
	CGTP_MODULE_ABI_VERSION,
	CGTP_MODULE_TUI,
	"tui",
	CGTP_TUI_IFACE_VERSION,
	NULL,
	NULL,
	&tui_iface
};

CGTP_MODULE_ENTRY(&tui_info)
