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

#include "blocks.h"
#include "clipboard.h"
#include "editor.h"
#include "help.h"
#include "palette.h"
#include "render.h"
#include "snippet.h"
#include "text.h"
#include "tui.h"
#include "viewer.h"
#include "process.h"
#include "i18n.h"
#include "match.h"

#define MAX_INPUT_ROWS 6
#define SIDEBAR_WIDTH 30
#define SIDEBAR_MIN_COLS 72
#define SPINNER_FRAMES 10
#define SPINNER_MS 90
#define FLASH_MS 3000
#define APPROVAL_GUARD_MS 500
#define GAP_REDRAW_MS 3000
#define LARGE_PASTE_BYTES 2000
#define LARGE_PASTE_LINES 40
#define MAX_PASTE (256 * 1024)
#define WHEEL_ROWS 3
/* Keys closer together than this were not typed by hand. */
#define BURST_MS 8
#define PASTE_WAIT_MS 20
#define LINE_CAP 4096

/* Sequences curses does not know, given codes of our own. */
#define KEY_PASTE_BEGIN (KEY_MAX + 1)
#define KEY_PASTE_END (KEY_MAX + 2)
#define KEY_PAUSE_PRESSED (KEY_MAX + 3)
#define KEY_ALT_ESC (KEY_MAX + 4)
#define KEY_CTRL_BACKSPACE (KEY_MAX + 5)
#define KEY_CTRL_INSERT (KEY_MAX + 6)
/* xterm modified keys: MOD_KEYS + direction * 8 + (modifier - 1). */
#define MOD_KEYS (KEY_MAX + 16)
#define MOD_DIRS 7
#define MOD_DELETE 6
#define MOD_SHIFT 1
#define MOD_ALT 2
#define MOD_CTRL 4

#define PALETTE_CAP 64
#define PALETTE_ROWS 10
#define ASK_ROWS 8

enum ui_mode { MODE_INSERT, MODE_NORMAL, MODE_PANEL, MODE_CMDLINE, MODE_VIEWER, MODE_APPROVAL,
               MODE_MENU, MODE_SNIPPET, MODE_PALETTE, MODE_ASK, MODE_HELP };

enum { MENU_COPY, MENU_COPY_CLEAR, MENU_CLEAR, MENU_TARGET, MENU_PALETTE, MENU_RUN, MENU_HELP };

static const char *const menu_items[] = {
	"Copy prompt", "Copy and clear", "Clear prompt  Ctrl+G", "Copy to: %s",
	"Command palette  Ctrl+P", "Run a command (:)", "Help"
};

#define MENU_COUNT ((int)(sizeof menu_items / sizeof menu_items[0]))

struct view_block {
	cgtp_block src;
	cgtp_rendered r;
	int marked;
};

struct view_msg {
	cgtp_ui_role role;
	char *text;
	size_t len, cap;
	time_t when;
	struct view_block *blocks;
	size_t nblocks;
	int width;
	int dirty;
};

struct conv_entry {
	int64_t id;
	char *title;
	time_t updated;
	size_t messages;
};

/* A block removal still to be handed to the application. */
struct removal {
	size_t message, off, len;
};

struct agent {
	char *name;
	cgtp_ui_agent_state state;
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

	cgtp_editor ed; /* the prompt, or the block being edited */
	int in_scroll;

	int rows, cols;
	int sidebar_w, main_x, main_w;
	int chat_h, input_rows;
	int status_y; /* below the chat and the agent row */

	int dirty;
	int pending_valid;
	wint_t pending_ch;
	int pending_rc;

	char *event_text;
	char *event_context;

	size_t sel_msg, sel_blk;
	int reveal;
	int pending_delete;

	cgtp_input cmd;
	char cmd_prefix;
	char *query;

	int editing;
	cgtp_editor draft; /* the prompt while a block is edited */
	size_t edit_msg, edit_off, edit_len;

	cgtp_viewer viewer;
	enum ui_mode return_mode;
	long long approval_at;
	long long last_poll;
	cgtp_clipboard clip;

	attr_t attrs[CGTP_ST_COUNT];
	short pairs[CGTP_ST_COUNT];

	cgtp_match *hl;   /* highlighted pattern */
	cgtp_match *live; /* pattern being typed, highlighted instead of hl */
	int locked;       /* scroll lock: new output does not move the view */
	int mouse;
	int menu_sel;
	int pasting;
	cgtp_buf paste;

	cgtp_commands commands;
	cgtp_input query_line; /* of the palette */
	size_t pal_sel;
	enum ui_mode pal_back;

	cgtp_snippet snip;
	int dragging;

	char *ask;
	cgtp_rendered ask_r;
	enum ui_mode ask_back;

	struct agent *agents;
	size_t nagents;

	/* A command was run: follow the output only if it adds any. */
	int command_wait;
	size_t msgs_at_submit;

	/* A selection of blocks from the anchor to the current one. */
	int visual;
	size_t anchor_msg, anchor_blk;
	int swallow_d; /* the second d of "dd" after a selection */
	int pressed;   /* the mouse went down on a block */
	size_t press_msg, press_blk;
	struct removal *removals; /* later messages first */
	size_t nremovals;

	size_t help_sel;
	size_t help_top;
	enum ui_mode help_back;

	long long last_key_at;
	int burst; /* keys in a row that arrived faster than typing */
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

	rows = cgtp_input_wrap(&tui->ed.in, tui->main_w - 2, NULL, NULL, starts_cap);
	{
		size_t max = tui->editing && tui->rows / 2 > MAX_INPUT_ROWS ? (size_t)tui->rows / 2 :
		             MAX_INPUT_ROWS;

		if (rows > max)
			rows = max;
	}
	tui->input_rows = (int)rows;
	if (tui->input_rows > tui->rows - 3)
		tui->input_rows = tui->rows - 3 > 1 ? tui->rows - 3 : 1;
	{
		int agents = tui->nagents && tui->rows > 6;

		tui->chat_h = tui->rows - 1 - tui->input_rows - agents;
		if (tui->chat_h < 1)
			tui->chat_h = 1;
		tui->status_y = tui->chat_h + agents;
	}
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

/* Marks every match in a drawn row. */
static void highlight_row(cgtp_tui *tui, int y, int x, int xmax, const cgtp_rendered *r,
                          const cgtp_rline *line)
{
	const cgtp_match *m = tui->live ? tui->live : tui->hl;
	char text[LINE_CAP];
	size_t n = 0;
	size_t pos = 0;
	size_t start;
	size_t end;
	uint32_t i;

	if (!m || y < 0 || y >= tui->rows)
		return;
	for (i = 0; i < line->count; i++) {
		const cgtp_span *sp = &r->spans[line->first + i];

		if (n + sp->len >= sizeof text)
			break;
		memcpy(text + n, r->text + sp->off, sp->len);
		n += sp->len;
	}
	while (cgtp_match_find(m, text, n, pos, &start, &end)) {
		int col = x + (int)cgtp_text_width(text, start);
		int width = (int)cgtp_text_width(text + start, end - start);

		if (col >= xmax)
			break;
		if (col + width > xmax)
			width = xmax - col;
		mvchgat(y, col, width, A_BOLD | A_REVERSE, tui->pairs[CGTP_ST_STATUS_BUSY], NULL);
		pos = end;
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
	highlight_row(tui, y, x, xmax, r, line);
}

/* ------------------------------------------------------------------ */
/* Message model                                                      */
/* ------------------------------------------------------------------ */

static int content_width(const cgtp_tui *tui)
{
	int w = tui->main_w - 3;

	return w < 8 ? 8 : w;
}

static void free_blocks(struct view_msg *m)
{
	size_t i;

	for (i = 0; i < m->nblocks; i++)
		cgtp_rendered_free(&m->blocks[i].r);
	free(m->blocks);
	m->blocks = NULL;
	m->nblocks = 0;
}

static void ensure_rendered(cgtp_tui *tui, struct view_msg *m)
{
	int w = content_width(tui);
	struct view_block *blocks;
	cgtp_block *src;
	size_t n;
	size_t i;

	if (!m->dirty && m->width == w)
		return;
	n = cgtp_blocks_split(m->text, m->len, NULL, 0);
	src = calloc(n ? n : 1, sizeof *src);
	blocks = calloc(n ? n : 1, sizeof *blocks);
	if (!src || !blocks) {
		free(src);
		free(blocks);
		return;
	}
	cgtp_blocks_split(m->text, m->len, src, n);
	for (i = 0; i < n; i++) {
		const char *s = m->text + src[i].off;

		blocks[i].src = src[i];
		blocks[i].marked = i < m->nblocks && m->blocks[i].marked;
		cgtp_rendered_init(&blocks[i].r);
		if (m->role != CGTP_UI_USER)
			cgtp_render_markdown(&blocks[i].r, s, src[i].len, w);
		else
			cgtp_render_plain(&blocks[i].r, s, src[i].len, w, CGTP_ST_TEXT);
	}
	free(src);
	free_blocks(m);
	m->blocks = blocks;
	m->nblocks = n;
	m->width = w;
	m->dirty = 0;
}

static long msg_rows(const struct view_msg *m)
{
	long rows = 2;
	size_t i;

	for (i = 0; i < m->nblocks; i++)
		rows += (long)m->blocks[i].r.nlines + (i > 0);
	return rows;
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
		total += msg_rows(&tui->msgs[i]);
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
	free_blocks(m);
}

static void format_time(time_t when, char *out, size_t cap)
{
	struct tm *tm = localtime(&when);

	if (!tm || strftime(out, cap, "%H:%M", tm) == 0)
		out[0] = '\0';
}

static int position_before(size_t m1, size_t b1, size_t m2, size_t b2)
{
	return m1 < m2 || (m1 == m2 && b1 < b2);
}

static int in_selection(const cgtp_tui *tui, size_t mi, size_t bi)
{
	int down = position_before(tui->anchor_msg, tui->anchor_blk, tui->sel_msg, tui->sel_blk);
	size_t fm = down ? tui->anchor_msg : tui->sel_msg;
	size_t fb = down ? tui->anchor_blk : tui->sel_blk;
	size_t tm = down ? tui->sel_msg : tui->anchor_msg;
	size_t tb = down ? tui->sel_blk : tui->anchor_blk;

	return !position_before(mi, bi, fm, fb) && !position_before(tm, tb, mi, bi);
}

static int selecting(const cgtp_tui *tui)
{
	return tui->mode == MODE_NORMAL || (tui->mode == MODE_CMDLINE && tui->return_mode == MODE_NORMAL);
}

static void draw_block_row(cgtp_tui *tui, size_t mi, size_t bi, size_t line, int y, int x, int xmax)
{
	const struct view_block *b = &tui->msgs[mi].blocks[bi];
	int current = (selecting(tui) && (tui->visual ? in_selection(tui, mi, bi) :
	                                  mi == tui->sel_msg && bi == tui->sel_blk)) ||
	              (tui->editing && mi == tui->edit_msg && b->src.off == tui->edit_off);

	draw_rline(tui, y, x + 2, xmax, &b->r, line);
	if (current) {
		put_text(tui, y, x, xmax, "\xE2\x96\xB6", 3, CGTP_ST_PROMPT);
		mvchgat(y, x + 2, xmax - x - 2, A_REVERSE, 0, NULL);
	} else if (b->marked) {
		put_text(tui, y, x, xmax, "\xE2\x97\x8F", 3, CGTP_ST_USER);
		mvchgat(y, x + 2, xmax - x - 2, A_BOLD | A_UNDERLINE, tui->pairs[CGTP_ST_USER], NULL);
	}
}

static void draw_message_row(cgtp_tui *tui, size_t mi, long k, int y, int x, int xmax)
{
	struct view_msg *m = &tui->msgs[mi];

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
	} else {
		long row = k - 1;
		size_t bi;

		for (bi = 0; bi < m->nblocks; bi++) {
			long n = (long)m->blocks[bi].r.nlines;

			if (row < n) {
				if (row >= 0)
					draw_block_row(tui, mi, bi, (size_t)row, y, x, xmax);
				return;
			}
			row -= n + 1;
		}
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
		"Ctrl+P        command palette",
		"Ctrl+G        clear the prompt (Ctrl+_ undoes)",
		"PgUp / PgDn   scroll history",
		"Esc           select blocks (vim keys)",
		": and /       commands and search in normal mode",
		"Ctrl+C        stop generation, or quit",
		"Ctrl+R        retry, or resume a cut-off reply",
		"F1            help: keys and commands"
	};
	int count = (int)(sizeof lines / sizeof lines[0]);
	int y = y0 + (tui->chat_h - count) / 2;
	int i;

	if (y < y0)
		y = y0;
	for (i = 0; i < count && y + i < y0 + tui->chat_h; i++)
		put_text(tui, y + i, x0 + 2, x1, T(lines[i]), strlen(T(lines[i])),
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

	if ((tui->scroll > 0 || tui->locked) && total > tui->last_total)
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
		long h = msg_rows(&tui->msgs[i]);
		long k;

		for (k = 0; k < h; k++) {
			long vrow = pos + k;

			if (vrow >= top && vrow < top + tui->chat_h)
				draw_message_row(tui, i, k, (int)(vrow - top), x0, x1);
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
		const char *hint = " Enter open  dd del  n new";

		put_text(tui, h - 1, 0, tui->sidebar_w, hint, strlen(hint), CGTP_ST_HINT);
	}
}

static size_t count_marked(const cgtp_tui *tui)
{
	size_t n = 0;
	size_t i;
	size_t j;

	for (i = 0; i < tui->nmsgs; i++) {
		for (j = 0; j < tui->msgs[i].nblocks; j++)
			n += tui->msgs[i].blocks[j].marked != 0;
	}
	return n;
}

static size_t match_total(const cgtp_tui *tui, const cgtp_match *m)
{
	size_t n = 0;
	size_t i;

	for (i = 0; m && i < tui->nmsgs; i++)
		n += cgtp_match_count(m, tui->msgs[i].text, tui->msgs[i].len);
	return n;
}

static void draw_status(cgtp_tui *tui)
{
	int y = tui->status_y;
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
		snprintf(hint, sizeof hint, "%s %s ", spinner_frames[tui->spinner % SPINNER_FRAMES],
		         T("generating  Ctrl+C to stop"));
	} else if (tui->editing) {
		snprintf(hint, sizeof hint, "%s ", T("EDIT  Enter save  Esc cancel"));
	} else if (tui->mode == MODE_NORMAL && tui->visual) {
		snprintf(hint, sizeof hint, "%s ", T("VISUAL  j/k extend  y copy  d delete"));
	} else if (tui->mode == MODE_NORMAL) {
		snprintf(hint, sizeof hint, "%s ", T("j/k V select e dd y Enter ? help"));
	} else if (tui->mode == MODE_PANEL) {
		snprintf(hint, sizeof hint, "%s ", T("CHATS  Enter open  or just type"));
	} else if (tui->ed.in.len) {
		snprintf(hint, sizeof hint, "%s ", T("Enter send  Ctrl+P commands  Ctrl+G clear"));
	} else {
		snprintf(hint, sizeof hint, "%s ", T("Enter send  Ctrl+P commands  Ctrl+B chats"));
	}
	if (tui->scroll > 0 || tui->locked)
		snprintf(right, sizeof right, "%s\xE2\x86\x91%ld  %s", tui->locked ? "[LOCK] " : "",
		         tui->scroll, hint);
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

	if (tui->mode == MODE_CMDLINE) {
		put_fill(tui, y, x0, x1, st);
		cx = put_text(tui, y, x0, x1, &tui->cmd_prefix, 1, st);
		cx = put_text(tui, y, cx, x1, tui->cmd.buf ? tui->cmd.buf : "", tui->cmd.len, st);
		if (tui->cmd_prefix == '/') {
			char found[160];

			if (tui->live)
				snprintf(found, sizeof found, "   %zu found   %s",
				         match_total(tui, tui->live), CGTP_MATCH_HELP);
			else
				snprintf(found, sizeof found, "   %s", CGTP_MATCH_HELP);
			put_text(tui, y, cx, x1, found, strlen(found), st);
		}
		return;
	}
	left = tui->flash_until > now_ms() ? tui->flash : (tui->status ? tui->status : "");
	cx = put_text(tui, y, x0, x1 - rwidth, " ", 1, st);
	if (count_marked(tui) > 0) {
		char pinned[48];

		snprintf(pinned, sizeof pinned, "[%zu pinned] ", count_marked(tui));
		cx = put_text(tui, y, cx, x1 - rwidth - 1, pinned, strlen(pinned), st);
	}
	put_text(tui, y, cx, x1 - rwidth - 1, left, strlen(left), st);
	if (rwidth)
		put_text(tui, y, x1 - rwidth, x1, right, strlen(right), st);
}

static void draw_agents(cgtp_tui *tui)
{
	int x0 = tui->main_x;
	int x1 = tui->main_x + tui->main_w;
	int y = tui->chat_h;
	int cx;
	size_t i;

	if (tui->status_y == tui->chat_h)
		return;
	put_fill(tui, y, x0, x1, CGTP_ST_HINT);
	cx = put_text(tui, y, x0, x1, " ", 1, CGTP_ST_HINT);
	for (i = 0; i < tui->nagents; i++) {
		const struct agent *a = &tui->agents[i];
		const char *mark = "\xC2\xB7";
		cgtp_style st = CGTP_ST_HINT;
		int need = (int)cgtp_text_width(a->name, strlen(a->name)) + 4;

		if (cx + need > x1 - 6 && i + 1 < tui->nagents) {
			char more[24];

			snprintf(more, sizeof more, "+%zu", tui->nagents - i);
			put_text(tui, y, cx, x1, more, strlen(more), CGTP_ST_HINT);
			break;
		}
		switch (a->state) {
		case CGTP_UI_AGENT_WORKING:
			mark = spinner_frames[tui->spinner % SPINNER_FRAMES];
			st = CGTP_ST_ASSISTANT;
			break;
		case CGTP_UI_AGENT_WAITING:
			mark = "?";
			st = CGTP_ST_H3;
			break;
		case CGTP_UI_AGENT_DONE:
			mark = "\xE2\x9C\x93";
			st = CGTP_ST_USER;
			break;
		case CGTP_UI_AGENT_FAILED:
			mark = "\xE2\x9C\x97";
			st = CGTP_ST_ERROR;
			break;
		case CGTP_UI_AGENT_IDLE: break;
		}
		cx = put_text(tui, y, cx, x1, mark, strlen(mark), st);
		cx = put_text(tui, y, cx, x1, a->name, strlen(a->name), st);
		cx = put_text(tui, y, cx, x1, "  ", 2, CGTP_ST_HINT);
	}
}

/* Reverses the selected part of one drawn prompt row. */
static void draw_input_selection(cgtp_tui *tui, int y, size_t start, size_t end)
{
	size_t from;
	size_t to;
	size_t a;
	size_t b;
	int col;
	int n;

	if (!cgtp_editor_selection(&tui->ed, &from, &to) || from > end || to <= start)
		return;
	a = from > start ? from : start;
	b = to < end ? to : end;
	col = tui->main_x + 2 + (int)cgtp_text_width(tui->ed.in.buf + start, a - start);
	n = (int)cgtp_text_width(tui->ed.in.buf + a, b - a);
	/* A selected line break shows as one cell. */
	if (to > end && end < tui->ed.in.len && tui->ed.in.buf[end] == '\n')
		n++;
	if (n > tui->main_x + tui->main_w - col)
		n = tui->main_x + tui->main_w - col;
	if (n > 0)
		mvchgat(y, col, n, A_REVERSE, 0, NULL);
}

static void draw_input(cgtp_tui *tui)
{
	int width = tui->main_w - 2;
	size_t cap = cgtp_input_wrap(&tui->ed.in, width, NULL, NULL, 0);
	size_t *starts = calloc(cap, 2 * sizeof *starts);
	size_t *ends = starts ? starts + cap : NULL;
	size_t rows = starts ? cgtp_input_wrap(&tui->ed.in, width, starts, ends, cap) : 0;
	int crow, ccol;
	int y0 = tui->status_y + 1;
	int r;
	int x0 = tui->main_x;
	int x1 = tui->main_x + tui->main_w;

	cgtp_input_cursor_pos(&tui->ed.in, width, &crow, &ccol);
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
		if ((size_t)vr < rows) {
			put_text(tui, y, x0 + 2, x1, tui->ed.in.buf + starts[vr], ends[vr] - starts[vr],
			         CGTP_ST_INPUT);
			draw_input_selection(tui, y, starts[vr], ends[vr]);
		}
	}
	free(starts);
	if (tui->mode == MODE_CMDLINE) {
		curs_set(1);
		move(tui->status_y, x0 + 1 + (int)cgtp_text_width(tui->cmd.buf ? tui->cmd.buf : "", tui->cmd.len));
	} else if (tui->mode == MODE_INSERT) {
		curs_set(1);
		move(y0 + crow - tui->in_scroll, x0 + 2 + ccol);
	} else {
		curs_set(0);
	}
}

static void draw_viewer(cgtp_tui *tui)
{
	int approval = tui->mode == MODE_APPROVAL;
	int titled = approval || (tui->viewer.title && tui->viewer.title[0]);
	int top = titled ? 1 : 0;
	int height = tui->rows - top - 1 > 0 ? tui->rows - top - 1 : 1;
	char hint[160];
	int row;

	cgtp_viewer_layout(&tui->viewer, tui->cols > 8 ? tui->cols : 8, height);
	if (titled) {
		put_fill(tui, 0, 0, tui->cols, approval ? CGTP_ST_TEXT : CGTP_ST_STATUS_BUSY);
		put_text(tui, 0, 0, tui->cols, tui->viewer.title, strlen(tui->viewer.title),
		         approval ? CGTP_ST_ERROR : CGTP_ST_STATUS_BUSY);
	}
	for (row = 0; row < height; row++) {
		size_t idx = (size_t)(tui->viewer.scroll + row);

		if (idx < tui->viewer.r.nlines)
			draw_rline(tui, top + row, 0, tui->cols, &tui->viewer.r, idx);
	}
	if (tui->flash_until > now_ms())
		snprintf(hint, sizeof hint, "%s", tui->flash);
	else if (approval)
		snprintf(hint, sizeof hint, T("y run   n/Esc deny   j/k scroll   (%zu lines)"),
		         tui->viewer.r.nlines);
	else if (titled)
		snprintf(hint, sizeof hint, "%s", T("Enter or q: acknowledge"));
	else
		snprintf(hint, sizeof hint, T("y copy   j/k scroll   q/Esc close   (%zu lines)"),
		         tui->viewer.r.nlines);
	put_fill(tui, tui->rows - 1, 0, tui->cols, CGTP_ST_STATUS);
	put_text(tui, tui->rows - 1, 0, tui->cols, hint, strlen(hint), CGTP_ST_STATUS);
	curs_set(0);
}

static void menu_label(const cgtp_tui *tui, int i, char *out, size_t cap)
{
	if (i == MENU_TARGET)
		snprintf(out, cap, T(menu_items[i]), cgtp_clipboard_selection(&tui->clip));
	else
		snprintf(out, cap, "%s", T(menu_items[i]));
}

static void draw_menu(cgtp_tui *tui)
{
	int x0 = tui->main_x + 2;
	int x1 = x0 + 36 < tui->cols ? x0 + 36 : tui->cols;
	int y0 = tui->chat_h - MENU_COUNT;
	int i;

	if (y0 < 0)
		y0 = 0;
	for (i = 0; i < MENU_COUNT && y0 + i < tui->chat_h; i++) {
		cgtp_style st = i == tui->menu_sel ? CGTP_ST_SIDEBAR_SEL : CGTP_ST_STATUS;
		char label[80];
		char line[96];

		menu_label(tui, i, label, sizeof label);
		snprintf(line, sizeof line, " %d  %s", i + 1, label);
		put_fill(tui, y0 + i, x0, x1, st);
		put_text(tui, y0 + i, x0, x1, line, strlen(line), st);
	}
}

/* ------------------------------------------------------------------ */
/* Command palette, copy view and questions                           */
/* ------------------------------------------------------------------ */

/* Entries the front end adds itself; `line` is "\1" and the menu index. */
static size_t palette_items(cgtp_tui *tui, cgtp_palette_item *items)
{
	static const struct {
		int item;
		const char *help;
	} local[] = {
		{ MENU_CLEAR, "Empty the prompt; Ctrl+_ brings it back" },
		{ MENU_COPY, "Copy the selection or the whole prompt" },
		{ MENU_TARGET, "Cycle primary, clipboard, both" }
	};
	static char labels[sizeof local / sizeof local[0]][80];
	const char *q = tui->query_line.buf ? tui->query_line.buf : "";
	size_t n = cgtp_commands_match(&tui->commands, q, items, PALETTE_CAP);
	size_t i;

	if (strchr(q, ' ') || *q == '/')
		return n;
	for (i = 0; i < sizeof local / sizeof local[0] && n < PALETTE_CAP; i++) {
		cgtp_palette_item *it = &items[n];

		menu_label(tui, local[i].item, labels[i], sizeof labels[i]);
		if (!cgtp_commands_contains(labels[i], q) && !cgtp_commands_contains(T(local[i].help), q))
			continue;
		memset(it, 0, sizeof *it);
		it->line[0] = '\1';
		it->line[1] = (char)('0' + local[i].item);
		it->label = labels[i];
		it->help = T(local[i].help);
		n++;
	}
	return n;
}

static void draw_palette(cgtp_tui *tui)
{
	cgtp_palette_item items[PALETTE_CAP];
	size_t n = palette_items(tui, items);
	const char *q = tui->query_line.buf ? tui->query_line.buf : "";
	const char *title = T(" Commands> ");
	int x0 = tui->main_x;
	int x1 = tui->main_x + tui->main_w;
	int rows = n < PALETTE_ROWS ? (int)(n ? n : 1) : PALETTE_ROWS;
	int label_w = tui->main_w / 2 < 30 ? tui->main_w / 2 : 30;
	int y0;
	int cx;
	size_t first;
	int r;

	if (rows > tui->chat_h - 1)
		rows = tui->chat_h > 1 ? tui->chat_h - 1 : 0;
	y0 = tui->chat_h - rows - 1;
	if (y0 < 0)
		y0 = 0;
	if (tui->pal_sel >= n)
		tui->pal_sel = n ? n - 1 : 0;
	first = rows > 0 && tui->pal_sel >= (size_t)rows ? tui->pal_sel - (size_t)rows + 1 : 0;
	for (r = 0; r < rows; r++) {
		size_t i = first + (size_t)r;
		cgtp_style st = i == tui->pal_sel && n ? CGTP_ST_SIDEBAR_SEL : CGTP_ST_SIDEBAR;
		int y = y0 + 1 + r;

		put_fill(tui, y, x0, x1, st);
		if (i < n) {
			put_text(tui, y, x0 + 1, x0 + label_w, items[i].label, strlen(items[i].label), st);
			put_text(tui, y, x0 + label_w + 1, x1, items[i].help, strlen(items[i].help), st);
		} else if (!n) {
			const char *none = T(" No match: Enter runs it as typed");

			put_text(tui, y, x0, x1, none, strlen(none), CGTP_ST_HINT);
		}
	}
	put_fill(tui, y0, x0, x1, CGTP_ST_STATUS_BUSY);
	cx = put_text(tui, y0, x0, x1, title, strlen(title), CGTP_ST_STATUS_BUSY);
	cx = put_text(tui, y0, cx, x1, q, strlen(q), CGTP_ST_STATUS_BUSY);
	curs_set(1);
	move(y0, cx < x1 ? cx : x1 - 1);
}

static void draw_ask(cgtp_tui *tui)
{
	const char *keys = T(" y yes    n no (Esc)");
	int x0 = tui->main_x;
	int x1 = tui->main_x + tui->main_w;
	int rows;
	int y0;
	int r;

	if (!tui->ask || cgtp_render_plain(&tui->ask_r, tui->ask, strlen(tui->ask),
	                                   content_width(tui), CGTP_ST_TEXT) != CGTP_OK)
		return;
	rows = tui->ask_r.nlines < ASK_ROWS ? (int)tui->ask_r.nlines : ASK_ROWS;
	if (rows > tui->chat_h - 1)
		rows = tui->chat_h > 1 ? tui->chat_h - 1 : 0;
	y0 = tui->chat_h - rows - 1;
	if (y0 < 0)
		y0 = 0;
	for (r = 0; r < rows; r++) {
		put_fill(tui, y0 + r, x0, x1, CGTP_ST_TEXT);
		draw_rline(tui, y0 + r, x0 + 1, x1, &tui->ask_r, (size_t)r);
	}
	put_fill(tui, y0 + rows, x0, x1, CGTP_ST_STATUS_BUSY);
	put_text(tui, y0 + rows, x0, x1, keys, strlen(keys), CGTP_ST_STATUS_BUSY);
	curs_set(0);
}

/* One row of the copy view, with tabs and unsafe characters replaced. */
static void draw_snippet_row(cgtp_tui *tui, int y, size_t pos, size_t end, size_t from, size_t to)
{
	const char *buf = tui->snip.ed.in.buf;
	int x = 0;

	while (pos < end && x < tui->cols) {
		uint32_t cp;
		size_t n = cgtp_utf8_decode(buf + pos, end - pos, &cp);
		int w = cgtp_snippet_cell(cp);

		set_style(tui, CGTP_ST_TEXT);
		if (pos >= from && pos < to)
			attron(A_REVERSE);
		if (cp == '\t')
			mvaddnstr(y, x, "    ", w);
		else if (cp == 0xFFFD || cgtp_viewer_unsafe(cp))
			mvaddnstr(y, x, "?", 1);
		else
			mvaddnstr(y, x, buf + pos, (int)n);
		x += w;
		pos += n;
	}
	/* A selected line break shows as one cell. */
	if (end >= from && end < to && x < tui->cols && end < tui->snip.ed.in.len) {
		set_style(tui, CGTP_ST_TEXT);
		attron(A_REVERSE);
		mvaddnstr(y, x, " ", 1);
	}
}

static int snippet_height(const cgtp_tui *tui)
{
	return tui->rows > 3 ? tui->rows - 2 : 1;
}

static void draw_snippet(cgtp_tui *tui)
{
	cgtp_snippet *s = &tui->snip;
	int height = snippet_height(tui);
	size_t total = cgtp_snippet_rows(s, tui->cols, NULL, NULL, 0);
	size_t *starts = malloc(total * 2 * sizeof *starts);
	size_t *ends = starts ? starts + total : NULL;
	size_t from = 0;
	size_t to = 0;
	char line[256];
	long row;
	int col;
	int r;

	if (!starts)
		return;
	(void)cgtp_snippet_rows(s, tui->cols, starts, ends, total);
	cgtp_snippet_cursor_pos(s, tui->cols, &row, &col);
	if (s->top > row)
		s->top = row;
	if (row - s->top >= height)
		s->top = row - height + 1;
	if (s->top < 0)
		s->top = 0;
	if (!cgtp_snippet_selection(s, &from, &to))
		from = to = 0;
	snprintf(line, sizeof line, T(" Copy view   %zu range(s) collected"), s->npicked);
	put_fill(tui, 0, 0, tui->cols, CGTP_ST_STATUS_BUSY);
	put_text(tui, 0, 0, tui->cols, line, strlen(line), CGTP_ST_STATUS_BUSY);
	for (r = 0; r < height && (size_t)(s->top + r) < total; r++) {
		size_t i = (size_t)(s->top + r);

		draw_snippet_row(tui, 1 + r, starts[i], ends[i], from, to);
	}
	free(starts);
	if (s->command)
		snprintf(line, sizeof line, ":%s", s->cmd.buf ? s->cmd.buf : "");
	else if (tui->flash_until > now_ms())
		snprintf(line, sizeof line, "%s", tui->flash);
	else if (s->insert)
		snprintf(line, sizeof line, "%s", T("-- INSERT --   Esc done"));
	else
		snprintf(line, sizeof line, "%s",
		         T("v/V or drag select  y copy  s save  i o edit  dd cc  u undo  z reset  q close"));
	put_fill(tui, tui->rows - 1, 0, tui->cols, CGTP_ST_STATUS);
	put_text(tui, tui->rows - 1, 0, tui->cols, line, strlen(line), CGTP_ST_STATUS);
	if (s->command) {
		int cx = 1 + (int)cgtp_text_width(s->cmd.buf ? s->cmd.buf : "", s->cmd.len);

		curs_set(1);
		move(tui->rows - 1, cx < tui->cols ? cx : tui->cols - 1);
	} else {
		curs_set(1);
		move(1 + (int)(row - s->top), col < tui->cols ? col : tui->cols - 1);
	}
}

static void reveal_selection(cgtp_tui *tui, int dir);

static size_t help_rows(cgtp_tui *tui, cgtp_help_row *rows)
{
	return cgtp_help_rows(&tui->commands, tui->query_line.buf ? tui->query_line.buf : "",
	                      rows, CGTP_HELP_MAX);
}

/* Keeps the selection on a row that is not a heading. */
static void help_settle(cgtp_tui *tui, const cgtp_help_row *rows, size_t n, int dir)
{
	if (!n) {
		tui->help_sel = 0;
		return;
	}
	if (tui->help_sel >= n)
		tui->help_sel = n - 1;
	while (!rows[tui->help_sel].keys) {
		if (dir < 0 && tui->help_sel > 0)
			tui->help_sel--;
		else if (tui->help_sel + 1 < n)
			tui->help_sel++;
		else
			break;
		if (tui->help_sel == 0)
			dir = 1;
	}
}

static void draw_help(cgtp_tui *tui)
{
	cgtp_help_row rows[CGTP_HELP_MAX];
	size_t n = help_rows(tui, rows);
	const char *q = tui->query_line.buf ? tui->query_line.buf : "";
	const char *title = T(" Help  type to filter, Enter inserts a command, Esc closes  ");
	int height = tui->rows - 1;
	int key_w = tui->cols / 2 < 30 ? tui->cols / 2 : 30;
	int cx;
	int r;

	help_settle(tui, rows, n, 1);
	if (tui->help_sel < tui->help_top)
		tui->help_top = tui->help_sel ? tui->help_sel - 1 : 0;
	if (height > 0 && tui->help_sel >= tui->help_top + (size_t)height)
		tui->help_top = tui->help_sel - (size_t)height + 1;
	if (tui->help_top >= n)
		tui->help_top = 0;
	for (r = 0; r < height; r++) {
		size_t i = tui->help_top + (size_t)r;
		cgtp_style st = i == tui->help_sel ? CGTP_ST_SIDEBAR_SEL : CGTP_ST_SIDEBAR;

		if (i >= n)
			break;
		if (!rows[i].keys) {
			put_text(tui, r + 1, 1, tui->cols, rows[i].text, strlen(rows[i].text),
			         CGTP_ST_ASSISTANT);
			continue;
		}
		put_fill(tui, r + 1, 0, tui->cols, st);
		put_text(tui, r + 1, 3, key_w + 2, rows[i].keys, strlen(rows[i].keys), st);
		put_text(tui, r + 1, key_w + 4, tui->cols, rows[i].text, strlen(rows[i].text), st);
	}
	put_fill(tui, 0, 0, tui->cols, CGTP_ST_STATUS_BUSY);
	cx = put_text(tui, 0, 0, tui->cols, title, strlen(title), CGTP_ST_STATUS_BUSY);
	cx = put_text(tui, 0, cx, tui->cols, q, strlen(q), CGTP_ST_STATUS_BUSY);
	curs_set(1);
	move(0, cx < tui->cols ? cx : tui->cols - 1);
}

static void draw(cgtp_tui *tui)
{
	relayout(tui);
	erase();
	if (tui->mode == MODE_VIEWER || tui->mode == MODE_APPROVAL) {
		draw_viewer(tui);
		wnoutrefresh(stdscr);
		doupdate();
		tui->dirty = 0;
		return;
	}
	if (tui->mode == MODE_HELP) {
		draw_help(tui);
		wnoutrefresh(stdscr);
		doupdate();
		tui->dirty = 0;
		return;
	}
	if (tui->mode == MODE_SNIPPET) {
		draw_snippet(tui);
		wnoutrefresh(stdscr);
		doupdate();
		tui->dirty = 0;
		return;
	}
	if (tui->reveal && selecting(tui))
		reveal_selection(tui, 1);
	tui->reveal = 0;
	draw_sidebar(tui);
	draw_chat(tui);
	draw_agents(tui);
	draw_status(tui);
	if (tui->mode == MODE_MENU)
		draw_menu(tui);
	draw_input(tui);
	if (tui->mode == MODE_PALETTE)
		draw_palette(tui);
	else if (tui->mode == MODE_ASK)
		draw_ask(tui);
	wnoutrefresh(stdscr);
	doupdate();
	tui->dirty = 0;
}

/* ------------------------------------------------------------------ */
/* Clipboard                                                          */
/* ------------------------------------------------------------------ */

static void copy_text(cgtp_tui *tui, const char *text, size_t len)
{
	const char *used = "clipboard";
	cgtp_err err;

	if (len == 0) {
		flash_msg(tui, T("Nothing to copy"));
		return;
	}
	err = cgtp_clipboard_copy(&tui->clip, text, len, &used);
	if (err == CGTP_OK)
		flash_msg(tui, T("Copied %zu bytes (%s)"), len, used);
	else if (err == CGTP_ERR_INVALID)
		flash_msg(tui, "Too large to copy through the terminal (%zu bytes)", len);
	else
		flash_msg(tui, "Copy failed (%s): %s", used, cgtp_strerror(err));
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
		flash_msg(tui, T("Nothing to copy"));
		return;
	}
	ensure_rendered(tui, m);
	{
		size_t i = m->nblocks;

		while (i > 0) {
			const cgtp_rendered *r = &m->blocks[--i].r;

			if (r->nblocks > 0) {
				copy_text(tui, r->blocks[r->nblocks - 1].code,
				          r->blocks[r->nblocks - 1].code_len);
				return;
			}
		}
	}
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

static void scroll_to_end(cgtp_tui *tui, int bottom)
{
	/* The draw clamps what is past the top. */
	tui->scroll = bottom ? 0 : total_rows(tui);
	tui->dirty = 1;
}

/*
 * Without bracketed paste an Enter inside a paste looks like any other, so
 * one that follows or precedes input faster than typing is a new line.
 */
static int looks_pasted(cgtp_tui *tui)
{
	if (tui->burst >= 2 || tui->pending_valid)
		return 1;
	wtimeout(stdscr, PASTE_WAIT_MS);
	tui->pending_rc = get_wch(&tui->pending_ch);
	tui->pending_valid = tui->pending_rc != ERR;
	return tui->pending_valid;
}

static void set_event(cgtp_tui *tui, cgtp_ui_event *ev, cgtp_ui_event_type type, int64_t id)
{
	ev->type = type;
	ev->id = id;
	ev->text = tui->event_text;
	ev->context = tui->event_context;
}

static void command_started(cgtp_tui *tui)
{
	tui->command_wait = 1;
	tui->msgs_at_submit = tui->nmsgs;
}

/* The command produced output, so show it unless the view is locked. */
static void follow_output(cgtp_tui *tui)
{
	if (!tui->command_wait)
		return;
	tui->command_wait = 0;
	if (!tui->locked)
		tui->scroll = 0;
}

/* Raises a SUBMIT event for a command line. */
static void submit_command(cgtp_tui *tui, const char *line, cgtp_ui_event *ev)
{
	size_t n = strlen(line);
	char *copy = malloc(n + 1);

	if (!copy) {
		flash_msg(tui, T("Out of memory"));
		return;
	}
	memcpy(copy, line, n + 1);
	free(tui->event_text);
	tui->event_text = copy;
	free(tui->event_context);
	tui->event_context = NULL;
	command_started(tui);
	set_event(tui, ev, CGTP_UI_EV_SUBMIT, 0);
}

/* ------------------------------------------------------------------ */
/* Block selection                                                    */
/* ------------------------------------------------------------------ */

static struct view_block *current_block(cgtp_tui *tui)
{
	struct view_msg *m;

	if (tui->sel_msg >= tui->nmsgs)
		return NULL;
	m = &tui->msgs[tui->sel_msg];
	ensure_rendered(tui, m);
	return tui->sel_blk < m->nblocks ? &m->blocks[tui->sel_blk] : NULL;
}

/* Moves to the neighbouring block; returns 0 at either end. */
static int step_selection(cgtp_tui *tui, int dir)
{
	size_t mi = tui->sel_msg;
	size_t bi = tui->sel_blk;

	if (mi >= tui->nmsgs)
		return 0;
	ensure_rendered(tui, &tui->msgs[mi]);
	if (dir > 0 && bi + 1 < tui->msgs[mi].nblocks) {
		tui->sel_blk = bi + 1;
		return 1;
	}
	if (dir < 0 && bi > 0 && tui->msgs[mi].nblocks > 0) {
		tui->sel_blk = bi - 1;
		return 1;
	}
	while (dir > 0 ? mi + 1 < tui->nmsgs : mi > 0) {
		mi = dir > 0 ? mi + 1 : mi - 1;
		ensure_rendered(tui, &tui->msgs[mi]);
		if (tui->msgs[mi].nblocks > 0) {
			tui->sel_msg = mi;
			tui->sel_blk = dir > 0 ? 0 : tui->msgs[mi].nblocks - 1;
			return 1;
		}
	}
	return 0;
}

static void clamp_selection(cgtp_tui *tui)
{
	if (tui->nmsgs == 0) {
		tui->sel_msg = 0;
		tui->sel_blk = 0;
		return;
	}
	if (tui->sel_msg >= tui->nmsgs) {
		tui->sel_msg = tui->nmsgs - 1;
		tui->sel_blk = (size_t)-1;
	}
	ensure_rendered(tui, &tui->msgs[tui->sel_msg]);
	if (tui->sel_blk >= tui->msgs[tui->sel_msg].nblocks)
		tui->sel_blk = tui->msgs[tui->sel_msg].nblocks ? tui->msgs[tui->sel_msg].nblocks - 1 : 0;
}

/* Absolute first row and height of the selected block. */
static int selection_rows(cgtp_tui *tui, long *first, long *height)
{
	long pos = 0;
	size_t i;

	if (!current_block(tui))
		return 0;
	for (i = 0; i < tui->sel_msg; i++) {
		ensure_rendered(tui, &tui->msgs[i]);
		pos += msg_rows(&tui->msgs[i]);
	}
	pos++;
	for (i = 0; i < tui->sel_blk; i++)
		pos += (long)tui->msgs[tui->sel_msg].blocks[i].r.nlines + 1;
	*first = pos;
	*height = (long)tui->msgs[tui->sel_msg].blocks[tui->sel_blk].r.nlines;
	return 1;
}

static long view_top(cgtp_tui *tui, long total)
{
	long top = total - tui->chat_h - tui->scroll;

	return top > 0 ? top : 0;
}

static void reveal_selection(cgtp_tui *tui, int dir)
{
	long total;
	long first;
	long h;
	long top;

	clamp_selection(tui);
	if (!selection_rows(tui, &first, &h))
		return;
	total = total_rows(tui);
	top = view_top(tui, total);
	if (tui->sel_blk == 0) {
		first--;
		h++;
	}
	if (h > tui->chat_h)
		top = dir > 0 ? first : first + h - tui->chat_h;
	else if (first < top)
		top = first;
	else if (first + h > top + tui->chat_h)
		top = first + h - tui->chat_h;
	tui->scroll = total - tui->chat_h - top;
	if (tui->scroll < 0)
		tui->scroll = 0;
	tui->last_total = total;
	tui->dirty = 1;
}

/* Scrolls through a tall block before moving on to the next one. */
static void move_selection(cgtp_tui *tui, int dir)
{
	long first;
	long h;
	long top;

	if (selection_rows(tui, &first, &h)) {
		top = view_top(tui, total_rows(tui));
		if (dir > 0 && h > tui->chat_h && first + h > top + tui->chat_h) {
			scroll_by(tui, -1);
			return;
		}
		if (dir < 0 && h > tui->chat_h && first < top) {
			scroll_by(tui, 1);
			return;
		}
	}
	if (step_selection(tui, dir))
		reveal_selection(tui, dir);
	else
		scroll_by(tui, -dir);
}

/* Enters normal mode with the lowest block on screen selected. */
static void enter_normal(cgtp_tui *tui)
{
	long total = total_rows(tui);
	long bottom = view_top(tui, total) + tui->chat_h;
	long pos = 0;
	size_t i;
	size_t j;

	tui->mode = MODE_NORMAL;
	tui->dirty = 1;
	for (i = 0; i < tui->nmsgs; i++) {
		long row = pos + 1;

		for (j = 0; j < tui->msgs[i].nblocks; j++) {
			if (row < bottom) {
				tui->sel_msg = i;
				tui->sel_blk = j;
			}
			row += (long)tui->msgs[i].blocks[j].r.nlines + 1;
		}
		pos += msg_rows(&tui->msgs[i]);
	}
}

static void clear_marks(cgtp_tui *tui)
{
	size_t i;
	size_t j;

	for (i = 0; i < tui->nmsgs; i++) {
		for (j = 0; j < tui->msgs[i].nblocks; j++)
			tui->msgs[i].blocks[j].marked = 0;
	}
	tui->dirty = 1;
}

static void toggle_mark(cgtp_tui *tui)
{
	struct view_block *b = current_block(tui);

	if (!b)
		return;
	if (tui->msgs[tui->sel_msg].role == CGTP_UI_INFO) {
		flash_msg(tui, "Local messages cannot be pinned");
		return;
	}
	b->marked = !b->marked;
	tui->dirty = 1;
}

enum gather_mode {
	GATHER_COPY,    /* code blocks lose their fences so they paste cleanly */
	GATHER_CONTEXT, /* source labelled by speaker, pinned blocks only */
	GATHER_SOURCE   /* Markdown source as written */
};

/* Joins the pinned blocks, or the current one when nothing is pinned. */
static char *gather_blocks(cgtp_tui *tui, enum gather_mode mode, size_t *len)
{
	size_t marked = count_marked(tui);
	size_t cap = 1;
	size_t n = 0;
	size_t i;
	size_t j;
	char *out;

	if (!marked && (mode == GATHER_CONTEXT || !current_block(tui)))
		return NULL;
	for (i = 0; i < tui->nmsgs; i++)
		cap += tui->msgs[i].len + tui->msgs[i].nblocks * 20;
	out = malloc(cap);
	if (!out)
		return NULL;
	for (i = 0; i < tui->nmsgs; i++) {
		const struct view_msg *m = &tui->msgs[i];

		for (j = 0; j < m->nblocks; j++) {
			size_t off = m->blocks[j].src.off;
			size_t l = m->blocks[j].src.len;

			if (tui->visual && mode != GATHER_CONTEXT ? !in_selection(tui, i, j) :
			    marked ? !m->blocks[j].marked : (i != tui->sel_msg || j != tui->sel_blk))
				continue;
			if (mode == GATHER_COPY)
				cgtp_block_body(m->text, &m->blocks[j].src, &off, &l);
			if (n > 0) {
				memcpy(out + n, "\n\n", 2);
				n += 2;
			}
			if (mode == GATHER_CONTEXT) {
				const char *who = m->role == CGTP_UI_USER ? "[user]\n" : "[assistant]\n";

				memcpy(out + n, who, strlen(who));
				n += strlen(who);
			}
			memcpy(out + n, m->text + off, l);
			n += l;
		}
	}
	out[n] = '\0';
	if (len)
		*len = n;
	return out;
}

static void copy_selection(cgtp_tui *tui)
{
	size_t len = 0;
	char *text = gather_blocks(tui, GATHER_COPY, &len);

	if (text)
		copy_text(tui, text, len);
	else
		flash_msg(tui, T("Nothing to copy"));
	free(text);
}

/* Button-motion reports, needed to drag in the copy view. The tracking modes
 * replace each other, so plain button reports must be asked for again. */
static void track_motion(const cgtp_tui *tui, int on)
{
	if (!tui->mouse)
		return;
	(void)putp(on ? "\033[?1002h" : "\033[?1002l\033[?1000h");
	(void)fflush(stdout);
}

static void open_viewer(cgtp_tui *tui)
{
	size_t len = 0;
	char *text = gather_blocks(tui, GATHER_COPY, &len);

	if (!text || cgtp_snippet_open(&tui->snip, text, len) != CGTP_OK) {
		flash_msg(tui, T("Nothing to show"));
	} else {
		tui->mode = MODE_SNIPPET;
		tui->dragging = 0;
		tui->flash_until = 0;
		track_motion(tui, 1);
	}
	free(text);
	tui->dirty = 1;
}

static void close_snippet(cgtp_tui *tui)
{
	track_motion(tui, 0);
	cgtp_snippet_free(&tui->snip);
	tui->mode = MODE_NORMAL;
	tui->reveal = 1;
	tui->dirty = 1;
}

static void snippet_action(cgtp_tui *tui, cgtp_snip_action action, cgtp_ui_event *ev)
{
	cgtp_snippet *s = &tui->snip;

	tui->dirty = 1;
	if (action == CGTP_SNIP_CLOSE) {
		close_snippet(tui);
	} else if (action == CGTP_SNIP_COPY) {
		copy_text(tui, s->out.data ? s->out.data : "", s->out.len);
	} else if (action == CGTP_SNIP_SAVE) {
		char *path = malloc(strlen(s->path) + 1);
		char *content = malloc(s->out.len + 1);

		if (!path || !content) {
			free(path);
			free(content);
			flash_msg(tui, T("Out of memory"));
			return;
		}
		strcpy(path, s->path);
		memcpy(content, s->out.data ? s->out.data : "", s->out.len);
		content[s->out.len] = '\0';
		free(tui->event_text);
		tui->event_text = path;
		free(tui->event_context);
		tui->event_context = content;
		set_event(tui, ev, CGTP_UI_EV_SAVE, s->force);
	}
}

static void close_viewer(cgtp_tui *tui)
{
	tui->mode = tui->return_mode;
	cgtp_viewer_free(&tui->viewer);
	tui->reveal = 1;
	tui->dirty = 1;
}

/* ------------------------------------------------------------------ */
/* Editing and deleting                                               */
/* ------------------------------------------------------------------ */

/* Index of the selected message as the application counts them. */
static size_t conversation_index(const cgtp_tui *tui, size_t mi)
{
	size_t n = 0;
	size_t i;

	for (i = 0; i < mi; i++)
		n += tui->msgs[i].role != CGTP_UI_INFO;
	return n;
}

static struct view_block *editable_block(cgtp_tui *tui)
{
	struct view_block *b = current_block(tui);

	if (!b)
		flash_msg(tui, T("No block selected"));
	else if (tui->busy)
		flash_msg(tui, T("Still generating, press Ctrl+C to stop"));
	else if (tui->msgs[tui->sel_msg].role == CGTP_UI_INFO)
		flash_msg(tui, "Local messages cannot be changed");
	else
		return b;
	return NULL;
}

static void begin_edit(cgtp_tui *tui)
{
	struct view_block *b = editable_block(tui);
	cgtp_editor fresh;

	if (!b)
		return;
	cgtp_editor_init(&fresh);
	if (cgtp_editor_set(&fresh, tui->msgs[tui->sel_msg].text + b->src.off, b->src.len) != CGTP_OK) {
		cgtp_editor_free(&fresh);
		flash_msg(tui, "Out of memory");
		return;
	}
	tui->draft = tui->ed;
	tui->ed = fresh;
	tui->editing = 1;
	tui->edit_msg = tui->sel_msg;
	tui->edit_off = b->src.off;
	tui->edit_len = b->src.len;
	tui->mode = MODE_INSERT;
	tui->in_scroll = 0;
	tui->dirty = 1;
}

static void end_edit(cgtp_tui *tui)
{
	if (!tui->editing)
		return;
	cgtp_editor_free(&tui->ed);
	tui->ed = tui->draft;
	cgtp_editor_init(&tui->draft);
	tui->editing = 0;
	tui->in_scroll = 0;
	tui->mode = MODE_NORMAL;
	tui->reveal = 1;
	tui->dirty = 1;
}

static void emit_block_change(cgtp_tui *tui, cgtp_ui_event *ev, size_t mi, size_t off, size_t len,
                              const char *text)
{
	free(tui->event_text);
	tui->event_text = NULL;
	if (text) {
		tui->event_text = malloc(strlen(text) + 1);
		if (!tui->event_text) {
			flash_msg(tui, "Out of memory");
			return;
		}
		strcpy(tui->event_text, text);
	}
	ev->message = conversation_index(tui, mi);
	ev->offset = off;
	ev->length = len;
	clear_marks(tui);
	set_event(tui, ev, CGTP_UI_EV_EDIT_BLOCK, 0);
}

static void save_edit(cgtp_tui *tui, cgtp_ui_event *ev)
{
	if (cgtp_input_is_blank(&tui->ed.in)) {
		flash_msg(tui, "Empty block: Esc to cancel, then dd to delete");
		return;
	}
	emit_block_change(tui, ev, tui->edit_msg, tui->edit_off, tui->edit_len, tui->ed.in.buf);
	if (ev->type == CGTP_UI_EV_EDIT_BLOCK)
		end_edit(tui);
}

static void delete_block(cgtp_tui *tui, cgtp_ui_event *ev)
{
	struct view_block *b = editable_block(tui);

	if (b) {
		tui->reveal = 1;
		emit_block_change(tui, ev, tui->sel_msg, b->src.off, b->src.len, NULL);
	}
}

/* ------------------------------------------------------------------ */
/* Command line and search                                            */
/* ------------------------------------------------------------------ */

static void open_cmdline(cgtp_tui *tui, char prefix)
{
	tui->return_mode = tui->mode == MODE_MENU || tui->mode == MODE_CMDLINE ? MODE_INSERT :
	                   tui->mode;
	tui->mode = MODE_CMDLINE;
	tui->cmd_prefix = prefix;
	cgtp_input_clear(&tui->cmd);
	tui->dirty = 1;
}

/* Highlights what is typed so far, so the user sees what a pattern does. */
static void update_live(cgtp_tui *tui)
{
	cgtp_match_free(tui->live);
	tui->live = NULL;
	if (tui->mode == MODE_CMDLINE && tui->cmd_prefix == '/' && tui->cmd.len)
		(void)cgtp_match_new(tui->cmd.buf, &tui->live);
	tui->dirty = 1;
}

static void set_highlight(cgtp_tui *tui, const char *pattern)
{
	cgtp_match_free(tui->hl);
	tui->hl = NULL;
	if (pattern)
		(void)cgtp_match_new(pattern, &tui->hl);
	tui->dirty = 1;
}

static void search(cgtp_tui *tui, int dir)
{
	size_t mi = tui->sel_msg;
	size_t bi = tui->sel_blk;
	int wrapped = 0;
	cgtp_match *m = NULL;

	if (!tui->query || !current_block(tui) || cgtp_match_new(tui->query, &m) != CGTP_OK) {
		flash_msg(tui, "Nothing to search for");
		return;
	}
	for (;;) {
		struct view_block *b;

		if (!step_selection(tui, dir)) {
			if (wrapped++)
				break;
			tui->sel_msg = dir > 0 ? 0 : tui->nmsgs - 1;
			tui->sel_blk = dir > 0 ? 0 : (size_t)-1;
			clamp_selection(tui);
		}
		b = current_block(tui);
		if (b && cgtp_match_count(m, tui->msgs[tui->sel_msg].text + b->src.off, b->src.len)) {
			cgtp_match_free(m);
			reveal_selection(tui, dir);
			return;
		}
		if (wrapped && tui->sel_msg == mi && tui->sel_blk == bi)
			break;
	}
	cgtp_match_free(m);
	tui->sel_msg = mi;
	tui->sel_blk = bi;
	flash_msg(tui, T("Not found: %s"), tui->query);
}

/*
 * :w FILE   the pinned or current blocks (one code block: just the code)
 * :wr FILE  the last reply
 * :wa FILE  the whole conversation
 * A '!' after the command allows overwriting an existing file.
 */
static void save_command(cgtp_tui *tui, const char *line, cgtp_ui_event *ev)
{
	const char *space = strchr(line, ' ');
	const char *path = space + strspn(space, " ");
	size_t cmd_len = (size_t)(space - line);
	int force = line[cmd_len - 1] == '!';
	size_t base = cmd_len - (size_t)force;
	char *content = NULL;

	if (!*path || base > 2 || (base == 2 && line[1] != 'a' && line[1] != 'r')) {
		flash_msg(tui, "Use :w FILE, :wr FILE or :wa FILE (add ! to overwrite)");
		return;
	}
	if (base == 1) {
		size_t len = 0;
		struct view_block *b = current_block(tui);
		int one_code = count_marked(tui) == 0 && b && b->src.code;

		content = gather_blocks(tui, one_code ? GATHER_COPY : GATHER_SOURCE, &len);
		if (!content) {
			flash_msg(tui, "No block selected (Esc, then j/k)");
			return;
		}
	} else if (line[1] == 'r') {
		struct view_msg *m = last_assistant(tui);

		if (!m || !(content = malloc(m->len + 1))) {
			flash_msg(tui, "No reply to save");
			return;
		}
		memcpy(content, m->text, m->len + 1);
	}
	free(tui->event_text);
	tui->event_text = malloc(strlen(path) + 1);
	if (!tui->event_text) {
		free(content);
		return;
	}
	strcpy(tui->event_text, path);
	free(tui->event_context);
	tui->event_context = content;
	set_event(tui, ev, CGTP_UI_EV_SAVE, force);
}

static void open_help(cgtp_tui *tui)
{
	if (tui->mode != MODE_HELP)
		tui->help_back = tui->mode == MODE_NORMAL || tui->mode == MODE_PANEL ||
		                 tui->mode == MODE_SNIPPET || tui->mode == MODE_VIEWER ?
		                 tui->mode : MODE_INSERT;
	tui->mode = MODE_HELP;
	tui->help_sel = 0;
	tui->help_top = 0;
	cgtp_input_clear(&tui->query_line);
	tui->dirty = 1;
}

static void close_help(cgtp_tui *tui)
{
	tui->mode = tui->help_back;
	tui->dirty = 1;
}

/* A command row goes into the prompt; one undo brings the old text back. */
static void help_accept(cgtp_tui *tui)
{
	cgtp_help_row rows[CGTP_HELP_MAX];
	size_t n = help_rows(tui, rows);
	char line[128];

	if (tui->help_sel >= n || !rows[tui->help_sel].command || tui->editing) {
		close_help(tui);
		return;
	}
	snprintf(line, sizeof line, "%s ", rows[tui->help_sel].command);
	tui->mode = MODE_INSERT;
	tui->ed.anchor = 0;
	tui->ed.in.cursor = tui->ed.in.len;
	tui->ed.selecting = 1;
	(void)cgtp_editor_insert(&tui->ed, line, strlen(line));
}

static void handle_help_key(cgtp_tui *tui, wint_t ch, int is_code)
{
	cgtp_help_row rows[CGTP_HELP_MAX];
	size_t n = help_rows(tui, rows);
	size_t page = tui->rows > 3 ? (size_t)tui->rows - 2 : 1;
	int dir = 1;

	tui->dirty = 1;
	if (is_code && ch == KEY_UP) {
		tui->help_sel -= tui->help_sel > 0;
		dir = -1;
	} else if (is_code && ch == KEY_DOWN) {
		tui->help_sel++;
	} else if (is_code && ch == KEY_PPAGE) {
		tui->help_sel = tui->help_sel > page ? tui->help_sel - page : 0;
		dir = -1;
	} else if (is_code && ch == KEY_NPAGE) {
		tui->help_sel += page;
	} else if (is_code && ch == KEY_HOME) {
		tui->help_sel = 0;
		tui->help_top = 0;
	} else if (is_code && ch == KEY_END) {
		tui->help_sel = n;
		dir = -1;
	} else if (!is_code && ch == '\t') {
		while (tui->help_sel + 1 < n && rows[++tui->help_sel].keys)
			;
		if (tui->help_sel + 1 >= n)
			tui->help_sel = 0;
	} else if ((is_code && ch == KEY_ENTER) || (!is_code && (ch == '\r' || ch == '\n'))) {
		help_accept(tui);
		return;
	} else if ((is_code && ch == KEY_BACKSPACE) || (!is_code && (ch == 127 || ch == 8))) {
		cgtp_input_backspace(&tui->query_line);
		tui->help_sel = 0;
	} else if (!is_code && ch == 21) {
		cgtp_input_clear(&tui->query_line);
		tui->help_sel = 0;
	} else if (!is_code && ch == 3) {
		close_help(tui);
		return;
	} else if (!is_code && ch >= 32 && ch <= 0x10FFFF && !(ch >= 0xD800 && ch <= 0xDFFF)) {
		(void)cgtp_input_insert_cp(&tui->query_line, (uint32_t)ch);
		tui->help_sel = 0;
		tui->help_top = 0;
	}
	n = help_rows(tui, rows);
	help_settle(tui, rows, n, dir);
}

static void run_cmdline(cgtp_tui *tui, cgtp_ui_event *ev)
{
	const char *line = tui->cmd.buf ? tui->cmd.buf : "";

	tui->mode = tui->return_mode == MODE_PANEL ? MODE_INSERT : tui->return_mode;
	tui->dirty = 1;
	if (tui->cmd.len == 0)
		return;
	if (tui->cmd_prefix == '/') {
		free(tui->query);
		tui->query = malloc(tui->cmd.len + 1);
		if (!tui->query)
			return;
		strcpy(tui->query, line);
		set_highlight(tui, line);
		if (tui->mode != MODE_NORMAL)
			enter_normal(tui);
		search(tui, 1);
		return;
	}
	if (strcmp(line, "q") == 0 || strcmp(line, "quit") == 0) {
		set_event(tui, ev, CGTP_UI_EV_QUIT, 0);
	} else if (strcmp(line, "h") == 0 || strcmp(line, "help") == 0) {
		open_help(tui);
	} else if (strcmp(line, "y") == 0 || strcmp(line, "yank") == 0) {
		copy_selection(tui);
	} else if (strcmp(line, "v") == 0 || strcmp(line, "view") == 0) {
		open_viewer(tui);
	} else if (strcmp(line, "e") == 0 || strcmp(line, "edit") == 0) {
		begin_edit(tui);
	} else if (strcmp(line, "d") == 0) {
		delete_block(tui, ev);
	} else if (strcmp(line, "noh") == 0) {
		clear_marks(tui);
		set_highlight(tui, NULL);
	} else if (line[0] == 'w' && strchr(line, ' ')) {
		save_command(tui, line, ev);
	} else {
		free(tui->event_text);
		tui->event_text = malloc(tui->cmd.len + 2);
		if (!tui->event_text)
			return;
		snprintf(tui->event_text, tui->cmd.len + 2, "/%s", line);
		command_started(tui);
		set_event(tui, ev, CGTP_UI_EV_SUBMIT, 0);
	}
}

static void handle_cmdline_key(cgtp_tui *tui, wint_t ch, int is_code, cgtp_ui_event *ev)
{
	tui->dirty = 1;
	if ((is_code && ch == KEY_ENTER) || (!is_code && (ch == '\r' || ch == '\n'))) {
		if (looks_pasted(tui))
			(void)cgtp_input_insert_cp(&tui->cmd, ' ');
		else
			run_cmdline(tui, ev);
	} else if ((is_code && ch == KEY_BACKSPACE) || (!is_code && (ch == 127 || ch == 8))) {
		if (tui->cmd.len == 0)
			tui->mode = tui->return_mode;
		else
			cgtp_input_backspace(&tui->cmd);
	} else if (!is_code && ch == 3) {
		tui->mode = tui->return_mode;
	} else if (!is_code && ch >= 32 && ch <= 0x10FFFF && !(ch >= 0xD800 && ch <= 0xDFFF)) {
		cgtp_input_insert_cp(&tui->cmd, (uint32_t)ch);
	}
	update_live(tui);
}

/* Copies the selection, or the whole prompt without one. */
static void copy_prompt(cgtp_tui *tui, int clear)
{
	size_t from = 0;
	size_t to = tui->ed.in.len;

	if (!cgtp_editor_selection(&tui->ed, &from, &to)) {
		from = 0;
		to = tui->ed.in.len;
	}
	if (from == to) {
		flash_msg(tui, T("Nothing to copy"));
		return;
	}
	copy_text(tui, tui->ed.in.buf + from, to - from);
	if (clear) {
		cgtp_editor_clear(&tui->ed);
		tui->in_scroll = 0;
	}
}

static void clear_prompt(cgtp_tui *tui)
{
	if (!tui->ed.in.len)
		return;
	cgtp_editor_clear(&tui->ed);
	tui->in_scroll = 0;
	flash_msg(tui, T("Prompt cleared, Ctrl+_ restores it"));
}

static void cycle_copy_target(cgtp_tui *tui)
{
	const char *now = cgtp_clipboard_selection(&tui->clip);

	cgtp_clipboard_set_selection(&tui->clip, strcmp(now, "both") == 0 ? "primary" :
	                             strcmp(now, "primary") == 0 ? "clipboard" : "both");
	flash_msg(tui, T("Copying to: %s"), cgtp_clipboard_selection(&tui->clip));
}

static void open_palette(cgtp_tui *tui, const char *query)
{
	if (tui->editing)
		return;
	tui->pal_back = tui->mode == MODE_NORMAL ? MODE_NORMAL : MODE_INSERT;
	tui->mode = MODE_PALETTE;
	tui->pal_sel = 0;
	cgtp_input_clear(&tui->query_line);
	(void)cgtp_input_insert(&tui->query_line, query, strlen(query));
	tui->dirty = 1;
}

static void run_menu(cgtp_tui *tui, int item)
{
	tui->mode = MODE_INSERT;
	tui->dirty = 1;
	switch (item) {
	case MENU_COPY: copy_prompt(tui, 0); break;
	case MENU_COPY_CLEAR: copy_prompt(tui, 1); break;
	case MENU_CLEAR: clear_prompt(tui); break;
	case MENU_TARGET: cycle_copy_target(tui); break;
	case MENU_PALETTE: open_palette(tui, ""); break;
	case MENU_RUN: open_cmdline(tui, ':'); break;
	case MENU_HELP: open_help(tui); break;
	default: break;
	}
}

static void close_palette(cgtp_tui *tui)
{
	tui->mode = tui->pal_back;
	tui->dirty = 1;
}

static void palette_accept(cgtp_tui *tui, cgtp_ui_event *ev)
{
	cgtp_palette_item items[PALETTE_CAP];
	size_t n = palette_items(tui, items);
	const char *q = tui->query_line.buf ? tui->query_line.buf : "";
	const cgtp_palette_item *it;
	char line[512];

	if (!n) {
		close_palette(tui);
		if (*q) {
			snprintf(line, sizeof line, "%s%s", *q == '/' ? "" : "/", q);
			(void)cgtp_editor_history_add(&tui->ed, line);
			submit_command(tui, line, ev);
		}
		return;
	}
	it = &items[tui->pal_sel < n ? tui->pal_sel : n - 1];
	if (it->line[0] == '\1') {
		int item = it->line[1] - '0';

		close_palette(tui);
		run_menu(tui, item);
	} else if (it->has_words) {
		snprintf(line, sizeof line, "%s ", it->line + (it->line[0] == '/'));
		cgtp_input_clear(&tui->query_line);
		(void)cgtp_input_insert(&tui->query_line, line, strlen(line));
		tui->pal_sel = 0;
	} else if (it->needs_args) {
		snprintf(line, sizeof line, "%s ", it->line);
		close_palette(tui);
		tui->mode = MODE_INSERT;
		/* Replaced as a selection, so one undo restores the old prompt. */
		tui->ed.anchor = 0;
		tui->ed.in.cursor = tui->ed.in.len;
		tui->ed.selecting = 1;
		(void)cgtp_editor_insert(&tui->ed, line, strlen(line));
	} else {
		close_palette(tui);
		(void)cgtp_editor_history_add(&tui->ed, it->line);
		submit_command(tui, it->line, ev);
	}
}

static void handle_palette_key(cgtp_tui *tui, wint_t ch, int is_code, cgtp_ui_event *ev)
{
	cgtp_palette_item items[PALETTE_CAP];
	size_t n = palette_items(tui, items);

	tui->dirty = 1;
	if ((is_code && ch == KEY_UP) || (is_code && ch == KEY_BTAB)) {
		tui->pal_sel = tui->pal_sel ? tui->pal_sel - 1 : n ? n - 1 : 0;
	} else if ((is_code && ch == KEY_DOWN) || (!is_code && ch == '\t')) {
		tui->pal_sel = tui->pal_sel + 1 < n ? tui->pal_sel + 1 : 0;
	} else if ((is_code && ch == KEY_ENTER) || (!is_code && (ch == '\r' || ch == '\n'))) {
		if (!looks_pasted(tui))
			palette_accept(tui, ev);
	} else if ((is_code && ch == KEY_BACKSPACE) || (!is_code && (ch == 127 || ch == 8))) {
		cgtp_input_backspace(&tui->query_line);
		tui->pal_sel = 0;
	} else if (!is_code && (ch == 3 || ch == 16)) {
		close_palette(tui);
	} else if (!is_code && ch == 21) {
		cgtp_input_clear(&tui->query_line);
		tui->pal_sel = 0;
	} else if (!is_code && ch >= 32 && ch <= 0x10FFFF && !(ch >= 0xD800 && ch <= 0xDFFF)) {
		(void)cgtp_input_insert_cp(&tui->query_line, (uint32_t)ch);
		tui->pal_sel = 0;
	}
}

static void answer_ask(cgtp_tui *tui, int yes, cgtp_ui_event *ev)
{
	free(tui->ask);
	tui->ask = NULL;
	tui->mode = tui->ask_back;
	tui->dirty = 1;
	set_event(tui, ev, CGTP_UI_EV_ANSWER, yes);
}

/* Only explicit keys answer: a stray Enter must not decide. */
static void handle_ask_key(cgtp_tui *tui, wint_t ch, int is_code, cgtp_ui_event *ev)
{
	if (is_code)
		return;
	if (ch == 'y' || ch == 'Y')
		answer_ask(tui, 1, ev);
	else if (ch == 'n' || ch == 'N' || ch == 3)
		answer_ask(tui, 0, ev);
}

/* Cursor keys, plain or modified. Returns zero for other keys. */
static int motion_key(wint_t ch, cgtp_motion *motion, int *extend)
{
	static const cgtp_motion plain[] = {
		CGTP_MOVE_UP, CGTP_MOVE_DOWN, CGTP_MOVE_RIGHT, CGTP_MOVE_LEFT, CGTP_MOVE_HOME,
		CGTP_MOVE_END
	};

	*extend = 0;
	switch (ch) {
	case KEY_UP: *motion = CGTP_MOVE_UP; return 1;
	case KEY_DOWN: *motion = CGTP_MOVE_DOWN; return 1;
	case KEY_LEFT: *motion = CGTP_MOVE_LEFT; return 1;
	case KEY_RIGHT: *motion = CGTP_MOVE_RIGHT; return 1;
	case KEY_HOME: *motion = CGTP_MOVE_HOME; return 1;
	case KEY_END: *motion = CGTP_MOVE_END; return 1;
	default: break;
	}
	*extend = 1;
	switch (ch) {
	case KEY_SR: *motion = CGTP_MOVE_UP; return 1;
	case KEY_SF: *motion = CGTP_MOVE_DOWN; return 1;
	case KEY_SLEFT: *motion = CGTP_MOVE_LEFT; return 1;
	case KEY_SRIGHT: *motion = CGTP_MOVE_RIGHT; return 1;
	case KEY_SHOME: *motion = CGTP_MOVE_HOME; return 1;
	case KEY_SEND: *motion = CGTP_MOVE_END; return 1;
	default: break;
	}
	if (ch >= MOD_KEYS && ch < MOD_KEYS + MOD_DELETE * 8) {
		int dir = (int)(ch - MOD_KEYS) / 8;
		int mods = (int)(ch - MOD_KEYS) % 8;

		*motion = plain[dir];
		*extend = (mods & MOD_SHIFT) != 0;
		if (mods & (MOD_CTRL | MOD_ALT)) {
			if (*motion == CGTP_MOVE_LEFT)
				*motion = CGTP_MOVE_WORD_LEFT;
			else if (*motion == CGTP_MOVE_RIGHT)
				*motion = CGTP_MOVE_WORD_RIGHT;
		}
		return 1;
	}
	return 0;
}

static void handle_snippet_key(cgtp_tui *tui, wint_t ch, int is_code, cgtp_ui_event *ev)
{
	cgtp_snippet *s = &tui->snip;
	cgtp_snip_action action = CGTP_SNIP_NONE;
	cgtp_motion motion;
	int extend;

	tui->dirty = 1;
	tui->flash_until = 0;
	if (is_code && s->command) {
		if (ch == KEY_ENTER)
			action = cgtp_snippet_key(s, '\r');
		else if (ch == KEY_BACKSPACE)
			action = cgtp_snippet_key(s, 127);
	} else if (is_code && motion_key(ch, &motion, &extend)) {
		cgtp_snippet_move(s, motion, extend, tui->cols);
	} else if (is_code && (ch == KEY_PPAGE || ch == KEY_NPAGE)) {
		int i;

		for (i = 1; i < snippet_height(tui); i++)
			cgtp_snippet_move(s, ch == KEY_PPAGE ? CGTP_MOVE_UP : CGTP_MOVE_DOWN, 0, tui->cols);
	} else if (is_code && ch == KEY_ENTER) {
		action = cgtp_snippet_key(s, '\r');
	} else if (is_code && ch == KEY_BACKSPACE) {
		action = cgtp_snippet_key(s, 127);
	} else if (is_code && ch == KEY_DC) {
		if (s->insert)
			cgtp_editor_delete(&s->ed);
		else
			action = cgtp_snippet_key(s, 'x');
	} else if (!is_code && !s->command && (ch == 'j' || ch == 'k') && !s->insert) {
		cgtp_snippet_move(s, ch == 'k' ? CGTP_MOVE_UP : CGTP_MOVE_DOWN, 0, tui->cols);
	} else if (!is_code && ch == 3) {
		action = cgtp_snippet_pick(s);
		if (action == CGTP_SNIP_NONE)
			action = CGTP_SNIP_CLOSE;
	} else if (!is_code && ch == 31) {
		(void)cgtp_editor_undo(&s->ed);
		s->visual = 0;
	} else if (!is_code) {
		action = cgtp_snippet_key(s, (uint32_t)ch);
	}
	snippet_action(tui, action, ev);
}

/* Tab completes commands and their arguments, otherwise it indents. */
static void tab_key(cgtp_tui *tui)
{
	const char *text = tui->ed.in.buf ? tui->ed.in.buf : "";
	cgtp_buf out;
	int found = 0;

	cgtp_buf_init(&out);
	if (!tui->editing && text[0] == '/' && tui->ed.in.cursor == tui->ed.in.len)
		found = cgtp_commands_complete(&tui->commands, text, &out);
	if (found == 1) {
		tui->ed.anchor = 0;
		tui->ed.selecting = 1;
		(void)cgtp_editor_insert(&tui->ed, out.data, out.len);
	} else if (found == 2) {
		open_palette(tui, text + 1);
	} else {
		(void)cgtp_editor_insert(&tui->ed, "    ", 4);
	}
	cgtp_buf_free(&out);
}

static void toggle_fullscreen(cgtp_tui *tui)
{
	const char *term = getenv("TERM");

	if (getenv("XTERM_VERSION") || (term && strncmp(term, "xterm", 5) == 0)) {
		(void)putp("\033[10;2t");
		(void)fflush(stdout);
	} else {
		flash_msg(tui, T("Fullscreen needs an xterm-like terminal"));
	}
}

static void handle_menu_key(cgtp_tui *tui, wint_t ch, int is_code)
{
	tui->dirty = 1;
	if ((is_code && ch == KEY_UP) || (!is_code && ch == 'k'))
		tui->menu_sel = (tui->menu_sel + MENU_COUNT - 1) % MENU_COUNT;
	else if ((is_code && ch == KEY_DOWN) || (!is_code && ch == 'j'))
		tui->menu_sel = (tui->menu_sel + 1) % MENU_COUNT;
	else if ((is_code && ch == KEY_ENTER) || (!is_code && (ch == '\r' || ch == '\n')))
		run_menu(tui, tui->menu_sel);
	else if (!is_code && ch >= '1' && ch < '1' + MENU_COUNT)
		run_menu(tui, (int)(ch - '1'));
	else
		tui->mode = MODE_INSERT;
}

static void toggle_lock(cgtp_tui *tui)
{
	tui->locked = !tui->locked;
	flash_msg(tui, tui->locked ? "Scroll lock on: the view stays where it is" :
	                             "Scroll lock off");
	if (!tui->locked)
		tui->scroll = 0;
}

/* The message and block shown at screen row `y`, as draw_chat placed them. */
static int block_at(cgtp_tui *tui, int y, size_t *mi, size_t *bi)
{
	long total = total_rows(tui);
	long row = view_top(tui, total) + y;
	long pos = 0;
	size_t i;
	size_t j;

	for (i = 0; i < tui->nmsgs; i++) {
		long at = pos + 1;

		for (j = 0; j < tui->msgs[i].nblocks; j++) {
			long n = (long)tui->msgs[i].blocks[j].r.nlines;

			if (row >= at && row < at + n) {
				*mi = i;
				*bi = j;
				return 1;
			}
			at += n + 1;
		}
		pos += msg_rows(&tui->msgs[i]);
	}
	return 0;
}

/* Press places the cursor, dragging selects, release collects the range. */
static void snippet_mouse(cgtp_tui *tui, const MEVENT *m, long wheel, cgtp_ui_event *ev)
{
	cgtp_snippet *s = &tui->snip;
	long row = s->top + m->y - 1;

	if (wheel) {
		long i;

		for (i = 0; i < WHEEL_ROWS; i++)
			cgtp_snippet_move(s, wheel > 0 ? CGTP_MOVE_UP : CGTP_MOVE_DOWN, 0, tui->cols);
		return;
	}
	if (s->insert || s->command) {
		if (m->bstate & (BUTTON1_PRESSED | BUTTON1_CLICKED))
			cgtp_snippet_point(s, row, m->x, 0, tui->cols);
		return;
	}
	if (m->bstate & BUTTON1_RELEASED) {
		if (!tui->dragging)
			return;
		tui->dragging = 0;
		cgtp_snippet_point(s, row, m->x, 1, tui->cols);
		if (s->visual) {
			tui->flash_until = 0;
			snippet_action(tui, cgtp_snippet_pick(s), ev);
		}
	} else if (tui->dragging && (m->bstate & (BUTTON1_PRESSED | REPORT_MOUSE_POSITION))) {
		cgtp_snippet_point(s, row, m->x, 1, tui->cols);
	} else if (m->bstate & BUTTON1_PRESSED) {
		tui->dragging = 1;
		cgtp_snippet_point(s, row, m->x, 0, tui->cols);
	} else if (m->bstate & BUTTON1_CLICKED) {
		cgtp_snippet_point(s, row, m->x, 0, tui->cols);
	}
}

static void start_visual(cgtp_tui *tui)
{
	if (!current_block(tui))
		return;
	tui->visual = 1;
	tui->anchor_msg = tui->sel_msg;
	tui->anchor_blk = tui->sel_blk;
	tui->dirty = 1;
}

/* Dragging from one block to another selects everything between them. */
static void release_in_chat(cgtp_tui *tui, int y)
{
	size_t mi;
	size_t bi;

	if (!tui->pressed)
		return;
	tui->pressed = 0;
	if (y < tui->chat_h && block_at(tui, y, &mi, &bi) &&
	    (mi != tui->press_msg || bi != tui->press_blk)) {
		tui->mode = MODE_NORMAL;
		tui->visual = 1;
		tui->anchor_msg = tui->press_msg;
		tui->anchor_blk = tui->press_blk;
		tui->sel_msg = mi;
		tui->sel_blk = bi;
	}
}

/* Wheel scrolls, a click selects, the right button opens the prompt menu. */
static void handle_mouse(cgtp_tui *tui, cgtp_ui_event *ev)
{
	MEVENT m;
	int viewer = tui->mode == MODE_VIEWER || tui->mode == MODE_APPROVAL;
	long wheel = 0;

	if (getmouse(&m) != OK)
		return;
	tui->dirty = 1;
	if (m.bstate & BUTTON4_PRESSED)
		wheel = WHEEL_ROWS;
#if NCURSES_MOUSE_VERSION > 1
	if (m.bstate & BUTTON5_PRESSED)
		wheel = -WHEEL_ROWS;
#endif
	if (tui->mode == MODE_SNIPPET) {
		snippet_mouse(tui, &m, wheel, ev);
		return;
	}
	if (tui->mode == MODE_PALETTE && wheel) {
		handle_palette_key(tui, wheel > 0 ? KEY_UP : KEY_DOWN, 1, ev);
		return;
	}
	if (tui->mode == MODE_HELP) {
		if (wheel)
			handle_help_key(tui, wheel > 0 ? KEY_UP : KEY_DOWN, 1);
		return;
	}
	if (wheel) {
		if (viewer)
			tui->viewer.scroll -= wheel;
		else
			scroll_by(tui, wheel);
		return;
	}
	if (viewer || tui->mode == MODE_CMDLINE || tui->mode == MODE_PALETTE || tui->mode == MODE_ASK)
		return;
	if (m.bstate & (BUTTON3_PRESSED | BUTTON3_CLICKED)) {
		tui->mode = MODE_MENU;
		tui->menu_sel = 0;
		return;
	}
	if (m.bstate & BUTTON1_RELEASED) {
		release_in_chat(tui, m.y);
		return;
	}
	if (!(m.bstate & (BUTTON1_PRESSED | BUTTON1_CLICKED)))
		return;
	if (tui->mode == MODE_MENU) {
		int item = m.y - (tui->chat_h - MENU_COUNT);

		if (item >= 0 && item < MENU_COUNT)
			run_menu(tui, item);
		else
			tui->mode = MODE_INSERT;
	} else if (tui->sidebar_w && m.x < tui->sidebar_w) {
		int list_h = tui->rows - 2;
		int first = (int)tui->sel >= list_h ? (int)tui->sel - list_h + 1 : 0;
		size_t index = (size_t)(first + m.y - 1);

		if (m.y >= 1 && index < tui->nconvs) {
			tui->sel = index;
			set_event(tui, ev, CGTP_UI_EV_SWITCH, tui->convs[index].id);
		}
	} else if (m.y > tui->status_y) {
		tui->mode = MODE_INSERT;
	} else if (m.y < tui->chat_h) {
		size_t mi;
		size_t bi;

		if (block_at(tui, m.y, &mi, &bi)) {
			tui->mode = MODE_NORMAL;
			tui->sel_msg = mi;
			tui->sel_blk = bi;
			tui->visual = 0;
			tui->pressed = (m.bstate & BUTTON1_PRESSED) != 0;
			tui->press_msg = mi;
			tui->press_blk = bi;
		}
	}
}

/* Large pastes become attachments; small ones are typed as they are. */
static void end_paste(cgtp_tui *tui, cgtp_ui_event *ev)
{
	size_t lines = 0;
	size_t i;
	char *text;

	tui->pasting = 0;
	tui->dirty = 1;
	if (!tui->paste.len)
		return;
	for (i = 0; i < tui->paste.len; i++)
		lines += tui->paste.data[i] == '\n';
	if (tui->mode == MODE_ASK)
		; /* Pasted text must not answer. */
	else if (tui->mode == MODE_SNIPPET) {
		if (tui->snip.command)
			(void)cgtp_input_insert(&tui->snip.cmd, tui->paste.data,
			                        strcspn(tui->paste.data, "\n"));
		else if (tui->snip.insert)
			(void)cgtp_editor_insert(&tui->snip.ed, tui->paste.data, tui->paste.len);
	} else if (tui->mode == MODE_PALETTE) {
		(void)cgtp_input_insert(&tui->query_line, tui->paste.data,
		                        strcspn(tui->paste.data, "\n"));
		tui->pal_sel = 0;
	} else if (tui->mode == MODE_CMDLINE) {
		for (i = 0; i < tui->paste.len; i++) {
			if (tui->paste.data[i] == '\n')
				tui->paste.data[i] = ' ';
		}
		cgtp_input_insert(&tui->cmd, tui->paste.data, tui->paste.len);
		update_live(tui);
	} else if (tui->mode != MODE_VIEWER && tui->mode != MODE_APPROVAL) {
		tui->mode = MODE_INSERT;
		if (!tui->editing &&
		    (tui->paste.len > LARGE_PASTE_BYTES || lines >= LARGE_PASTE_LINES) &&
		    (text = cgtp_buf_steal(&tui->paste, NULL)) != NULL) {
			free(tui->event_text);
			tui->event_text = text;
			set_event(tui, ev, CGTP_UI_EV_PASTE, 0);
		} else if (tui->paste.len) {
			(void)cgtp_editor_insert(&tui->ed, tui->paste.data, tui->paste.len);
		}
	}
	cgtp_buf_reset(&tui->paste);
}

static void collect_paste(cgtp_tui *tui, wint_t ch)
{
	char utf8[4];
	size_t n;

	if (ch == '\r')
		ch = '\n';
	if ((ch < 32 && ch != '\n' && ch != '\t') || ch == 127 || ch > 0x10FFFF ||
	    (ch >= 0xD800 && ch <= 0xDFFF))
		return;
	if (ch < 0x80) {
		utf8[0] = (char)ch;
		n = 1;
	} else if (ch < 0x800) {
		utf8[0] = (char)(0xC0 | (ch >> 6));
		utf8[1] = (char)(0x80 | (ch & 0x3F));
		n = 2;
	} else if (ch < 0x10000) {
		utf8[0] = (char)(0xE0 | (ch >> 12));
		utf8[1] = (char)(0x80 | ((ch >> 6) & 0x3F));
		utf8[2] = (char)(0x80 | (ch & 0x3F));
		n = 3;
	} else {
		utf8[0] = (char)(0xF0 | (ch >> 18));
		utf8[1] = (char)(0x80 | ((ch >> 12) & 0x3F));
		utf8[2] = (char)(0x80 | ((ch >> 6) & 0x3F));
		utf8[3] = (char)(0x80 | (ch & 0x3F));
		n = 4;
	}
	if (tui->paste.len + n <= MAX_PASTE)
		(void)cgtp_buf_append(&tui->paste, utf8, n);
}

static void handle_viewer_key(cgtp_tui *tui, wint_t ch, int is_code, cgtp_ui_event *ev)
{
	long page = tui->rows > 3 ? tui->rows - 2 : 1;
	int approval = tui->mode == MODE_APPROVAL;

	tui->dirty = 1;
	if ((is_code && ch == KEY_UP) || (!is_code && ch == 'k')) {
		tui->viewer.scroll--;
	} else if ((is_code && ch == KEY_DOWN) || (!is_code && ch == 'j')) {
		tui->viewer.scroll++;
	} else if (is_code && ch == KEY_PPAGE) {
		tui->viewer.scroll -= page;
	} else if (is_code && ch == KEY_NPAGE) {
		tui->viewer.scroll += page;
	} else if (is_code && (ch == KEY_HOME || ch == KEY_END)) {
		tui->viewer.scroll = ch == KEY_HOME ? 0 : (long)tui->viewer.r.nlines;
	} else if (!is_code && ch == 'g') {
		tui->viewer.scroll = 0;
	} else if (!is_code && ch == 'G') {
		tui->viewer.scroll = (long)tui->viewer.r.nlines;
	} else if (approval) {
		if (!is_code && ch == 'y' && now_ms() - tui->approval_at >= APPROVAL_GUARD_MS) {
			close_viewer(tui);
			set_event(tui, ev, CGTP_UI_EV_APPROVAL, 1);
		} else if (!is_code && (ch == 'n' || ch == 'q')) {
			close_viewer(tui);
			set_event(tui, ev, CGTP_UI_EV_APPROVAL, 0);
		} else if (!is_code && ch == 3) {
			close_viewer(tui);
			set_event(tui, ev, CGTP_UI_EV_CANCEL, 0);
		}
	} else if (!is_code && ch == 'y') {
		copy_text(tui, tui->viewer.text, tui->viewer.len);
	} else if (!is_code && (ch == 'q' || ch == '\r' || ch == '\n' || ch == 3)) {
		close_viewer(tui);
	}
}

/* Printable input outside the prompt goes straight to the prompt. */
static void type_through(cgtp_tui *tui, wint_t ch)
{
	if (ch < 32 || ch == 127 || ch > 0x10FFFF || (ch >= 0xD800 && ch <= 0xDFFF))
		return;
	tui->mode = MODE_INSERT;
	tui->scroll = 0;
	cgtp_editor_deselect(&tui->ed);
	(void)cgtp_editor_type(&tui->ed, (uint32_t)ch);
	tui->dirty = 1;
}

static void do_submit(cgtp_tui *tui, cgtp_ui_event *ev)
{
	size_t len = tui->ed.in.len;

	if (tui->editing) {
		save_edit(tui, ev);
		return;
	}
	while (len > 0 && (tui->ed.in.buf[len - 1] == ' ' || tui->ed.in.buf[len - 1] == '\n' ||
	                   tui->ed.in.buf[len - 1] == '\t'))
		len--;
	free(tui->event_text);
	tui->event_text = malloc(len + 1);
	if (!tui->event_text) {
		flash_msg(tui, "Out of memory");
		return;
	}
	memcpy(tui->event_text, tui->ed.in.buf, len);
	tui->event_text[len] = '\0';
	free(tui->event_context);
	tui->event_context = NULL;
	if (tui->event_text[0] != '/' && tui->event_text[0] != '!' && count_marked(tui) > 0) {
		tui->event_context = gather_blocks(tui, GATHER_CONTEXT, NULL);
		if (!tui->event_context) {
			flash_msg(tui, "Out of memory");
			return;
		}
		/* Pins are spent on the question they were sent with. */
		clear_marks(tui);
	}
	(void)cgtp_editor_history_add(&tui->ed, tui->event_text);
	(void)cgtp_editor_set(&tui->ed, "", 0);
	tui->in_scroll = 0;
	/* A command leaves the view alone until it prints something. */
	if (tui->event_text[0] == '/' || tui->event_text[0] == '!') {
		command_started(tui);
	} else {
		tui->command_wait = 0;
		tui->scroll = 0;
	}
	tui->dirty = 1;
	set_event(tui, ev, CGTP_UI_EV_SUBMIT, 0);
}

static void handle_escape(cgtp_tui *tui, cgtp_ui_event *ev)
{
	tui->dirty = 1;
	tui->pending_delete = 0;
	if (tui->mode == MODE_SNIPPET) {
		tui->flash_until = 0;
		snippet_action(tui, cgtp_snippet_escape(&tui->snip), ev);
	} else if (tui->mode == MODE_HELP) {
		close_help(tui);
	} else if (tui->mode == MODE_NORMAL && tui->visual) {
		tui->visual = 0;
	} else if (tui->mode == MODE_PALETTE) {
		close_palette(tui);
	} else if (tui->mode == MODE_ASK) {
		answer_ask(tui, 0, ev);
	} else if (tui->mode == MODE_APPROVAL) {
		close_viewer(tui);
		set_event(tui, ev, CGTP_UI_EV_APPROVAL, 0);
	} else if (tui->mode == MODE_VIEWER) {
		close_viewer(tui);
	} else if (tui->mode == MODE_CMDLINE) {
		tui->mode = tui->return_mode;
		update_live(tui);
	} else if (tui->mode == MODE_MENU) {
		tui->mode = MODE_INSERT;
	} else if (tui->busy && tui->mode != MODE_INSERT) {
		/* Esc in the prompt must not throw away a running reply. */
		set_event(tui, ev, CGTP_UI_EV_CANCEL, 0);
	} else if (tui->mode == MODE_INSERT && cgtp_editor_selection(&tui->ed, NULL, NULL)) {
		cgtp_editor_deselect(&tui->ed);
	} else if (tui->editing) {
		end_edit(tui);
	} else if (tui->mode == MODE_INSERT) {
		enter_normal(tui);
	} else {
		tui->mode = MODE_INSERT;
	}
}

static void open_cmdline(cgtp_tui *tui, char prefix);
static void type_through(cgtp_tui *tui, wint_t ch);

/* Opening or creating a chat hands the keyboard back to the prompt. */
static void panel_open(cgtp_tui *tui, cgtp_ui_event *ev)
{
	if (tui->sel < tui->nconvs) {
		set_event(tui, ev, CGTP_UI_EV_SWITCH, tui->convs[tui->sel].id);
		tui->mode = MODE_INSERT;
	}
}

static void handle_panel_key(cgtp_tui *tui, wint_t ch, int is_code, cgtp_ui_event *ev)
{
	int confirm = tui->pending_delete;

	tui->pending_delete = 0;
	if (is_code && (ch == KEY_UP)) {
		if (tui->sel > 0)
			tui->sel--;
	} else if (is_code && (ch == KEY_HOME || ch == KEY_END)) {
		tui->sel = ch == KEY_HOME || !tui->nconvs ? 0 : tui->nconvs - 1;
	} else if (is_code && ch == KEY_DOWN) {
		if (tui->sel + 1 < tui->nconvs)
			tui->sel++;
	} else if (!is_code && ch == 'k') {
		if (tui->sel > 0)
			tui->sel--;
	} else if (!is_code && ch == 'j') {
		if (tui->sel + 1 < tui->nconvs)
			tui->sel++;
	} else if ((!is_code && (ch == '\r' || ch == '\n')) || (is_code && ch == KEY_ENTER)) {
		panel_open(tui, ev);
	} else if ((is_code && ch == KEY_RIGHT) || (!is_code && ch == '\t')) {
		tui->mode = MODE_INSERT;
	} else if ((!is_code && ch == 'd') || (is_code && ch == KEY_DC)) {
		if (tui->sel < tui->nconvs && confirm) {
			set_event(tui, ev, CGTP_UI_EV_DELETE, tui->convs[tui->sel].id);
		} else if (tui->sel < tui->nconvs) {
			tui->pending_delete = 1;
			flash_msg(tui, T("Press d again to delete this chat"));
		}
	} else if (!is_code && ch == 'n') {
		set_event(tui, ev, CGTP_UI_EV_NEW, 0);
		tui->mode = MODE_INSERT;
	} else if (!is_code && (ch == ':' || ch == '/')) {
		open_cmdline(tui, (char)ch);
	} else if (!is_code) {
		type_through(tui, ch);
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

static void next_removal(cgtp_tui *tui, cgtp_ui_event *ev)
{
	struct removal r = tui->removals[0];

	tui->nremovals--;
	memmove(tui->removals, tui->removals + 1, tui->nremovals * sizeof r);
	free(tui->event_text);
	tui->event_text = NULL;
	ev->message = r.message;
	ev->offset = r.off;
	ev->length = r.len;
	set_event(tui, ev, CGTP_UI_EV_EDIT_BLOCK, 0);
}

/*
 * One removal per message, the last first, so the positions of the others
 * stay right while the application carries them out.
 */
static void delete_selection(cgtp_tui *tui, cgtp_ui_event *ev)
{
	int down = position_before(tui->anchor_msg, tui->anchor_blk, tui->sel_msg, tui->sel_blk);
	size_t fm = down ? tui->anchor_msg : tui->sel_msg;
	size_t fb = down ? tui->anchor_blk : tui->sel_blk;
	size_t tm = down ? tui->sel_msg : tui->anchor_msg;
	size_t tb = down ? tui->sel_blk : tui->anchor_blk;
	struct removal *list;
	size_t n = 0;
	size_t mi;

	if (tui->busy) {
		flash_msg(tui, T("Still generating, press Ctrl+C to stop"));
		return;
	}
	if (tm >= tui->nmsgs)
		return;
	list = realloc(tui->removals, (tm - fm + 1) * sizeof *list);
	if (!list) {
		flash_msg(tui, T("Out of memory"));
		return;
	}
	tui->removals = list;
	for (mi = tm + 1; mi-- > fm;) {
		struct view_msg *m = &tui->msgs[mi];
		size_t first;
		size_t last;

		if (m->role == CGTP_UI_INFO)
			continue;
		ensure_rendered(tui, m);
		first = mi == fm ? fb : 0;
		last = mi == tm ? tb : m->nblocks - 1;
		if (!m->nblocks || first >= m->nblocks || last >= m->nblocks)
			continue;
		list[n].message = conversation_index(tui, mi);
		list[n].off = m->blocks[first].src.off;
		list[n].len = m->blocks[last].src.off + m->blocks[last].src.len - list[n].off;
		n++;
	}
	tui->visual = 0;
	if (!n) {
		flash_msg(tui, T("Local messages cannot be changed"));
		return;
	}
	tui->nremovals = n;
	tui->swallow_d = 1;
	tui->sel_msg = fm;
	tui->sel_blk = fb;
	tui->reveal = 1;
	clear_marks(tui);
	next_removal(tui, ev);
}

/* Ctrl+Up and Ctrl+Down go from message to message. */
static void jump_message(cgtp_tui *tui, int dir)
{
	size_t mi = tui->mode == MODE_INSERT ? tui->nmsgs : tui->sel_msg;

	if (tui->mode == MODE_INSERT && dir > 0) {
		scroll_to_end(tui, 1);
		return;
	}
	while (dir < 0 ? mi > 0 : mi + 1 < tui->nmsgs) {
		mi = dir < 0 ? mi - 1 : mi + 1;
		ensure_rendered(tui, &tui->msgs[mi]);
		if (tui->msgs[mi].nblocks) {
			tui->mode = MODE_NORMAL;
			tui->visual = 0;
			tui->sel_msg = mi;
			tui->sel_blk = 0;
			reveal_selection(tui, 1);
			return;
		}
	}
	if (dir > 0) {
		tui->mode = MODE_INSERT;
		tui->visual = 0;
		scroll_to_end(tui, 1);
	}
}

static void handle_normal_key(cgtp_tui *tui, wint_t ch, int is_code, cgtp_ui_event *ev)
{
	long half = tui->chat_h / 2 > 0 ? tui->chat_h / 2 : 1;
	int confirm = tui->pending_delete;
	int swallow = tui->swallow_d;
	cgtp_motion motion;
	int extend = 0;

	tui->pending_delete = 0;
	tui->swallow_d = 0;
	tui->dirty = 1;
	if (is_code && motion_key(ch, &motion, &extend) && extend &&
	    (motion == CGTP_MOVE_UP || motion == CGTP_MOVE_DOWN)) {
		if (!tui->visual)
			start_visual(tui);
		move_selection(tui, motion == CGTP_MOVE_UP ? -1 : 1);
		return;
	}
	if (is_code && (ch == KEY_HOME || ch == KEY_END)) {
		ch = ch == KEY_HOME ? 'g' : 'G';
		is_code = 0;
	}
	if (is_code) {
		if (ch == KEY_UP)
			move_selection(tui, -1);
		else if (ch == KEY_DOWN)
			move_selection(tui, 1);
		else if (ch == KEY_ENTER)
			open_viewer(tui);
		else if (ch == KEY_BACKSPACE)
			tui->mode = MODE_INSERT;
		return;
	}
	switch (ch) {
	case 'k': move_selection(tui, -1); break;
	case 'j': move_selection(tui, 1); break;
	case 4: scroll_by(tui, -half); break;
	case 21: scroll_by(tui, half); break;
	case 'g':
		tui->sel_msg = 0;
		tui->sel_blk = 0;
		reveal_selection(tui, 1);
		break;
	case 'G':
		tui->sel_msg = tui->nmsgs;
		reveal_selection(tui, 1);
		tui->scroll = 0;
		break;
	case 'i':
	case 'a':
		tui->mode = MODE_INSERT;
		break;
	case '\r':
	case '\n':
		open_viewer(tui);
		tui->visual = 0;
		break;
	case 'V':
		if (tui->visual)
			tui->visual = 0;
		else
			start_visual(tui);
		break;
	case 'v':
	case ' ': toggle_mark(tui); break;
	case 'e': begin_edit(tui); break;
	case 'd':
		if (tui->visual) {
			delete_selection(tui, ev);
		} else if (swallow) {
			break;
		} else if (confirm) {
			tui->flash_until = 0;
			delete_block(tui, ev);
		} else {
			tui->pending_delete = 1;
			flash_msg(tui, T("Press d again to delete this block"));
		}
		break;
	case ':':
	case '/': open_cmdline(tui, (char)ch); break;
	case 'n': search(tui, 1); break;
	case 'N': search(tui, -1); break;
	case 'y':
		copy_selection(tui);
		tui->visual = 0;
		break;
	case 'Y': {
		struct view_msg *m = last_assistant(tui);

		if (m)
			copy_text(tui, m->text, m->len);
		else
			flash_msg(tui, T("Nothing to copy"));
		break;
	}
	case '[': switch_adjacent(tui, -1, ev); break;
	case ']': switch_adjacent(tui, 1, ev); break;
	case 'q': set_event(tui, ev, CGTP_UI_EV_QUIT, 0); break;
	default: type_through(tui, ch); break;
	}
}

static void cut_prompt(cgtp_tui *tui)
{
	size_t from;
	size_t to;

	if (!cgtp_editor_selection(&tui->ed, &from, &to)) {
		flash_msg(tui, T("Nothing selected"));
		return;
	}
	copy_text(tui, tui->ed.in.buf + from, to - from);
	cgtp_editor_erase(&tui->ed, from, to);
}

/* Up and down leave the first and last row for the history. */
static void prompt_motion(cgtp_tui *tui, cgtp_motion motion, int extend, int width)
{
	int vertical = motion == CGTP_MOVE_UP || motion == CGTP_MOVE_DOWN;
	int dir = motion == CGTP_MOVE_UP ? -1 : 1;

	if (vertical && !extend &&
	    (dir < 0 ? cgtp_editor_on_first_row(&tui->ed, width) :
	               cgtp_editor_on_last_row(&tui->ed, width))) {
		cgtp_editor_deselect(&tui->ed);
		if (!cgtp_editor_history_step(&tui->ed, dir))
			scroll_by(tui, -dir);
		return;
	}
	(void)cgtp_editor_move(&tui->ed, motion, extend, width);
}

static void handle_insert_key(cgtp_tui *tui, wint_t ch, int is_code, cgtp_ui_event *ev)
{
	int width = tui->main_w - 2;
	cgtp_motion motion;
	int extend;

	if (is_code) {
		switch (ch) {
		case KEY_ENTER:
			if (tui->busy)
				flash_msg(tui, T("Still generating, press Ctrl+C to stop"));
			else if (looks_pasted(tui))
				(void)cgtp_editor_insert(&tui->ed, "\n", 1);
			else if (tui->editing || !cgtp_input_is_blank(&tui->ed.in))
				do_submit(tui, ev);
			break;
		case KEY_BACKSPACE: cgtp_editor_backspace(&tui->ed); break;
		case KEY_DC: cgtp_editor_delete(&tui->ed); break;
		case KEY_CTRL_BACKSPACE: cgtp_editor_delete_word_left(&tui->ed); break;
		case KEY_CTRL_INSERT: copy_prompt(tui, 0); break;
		case KEY_SDC: cut_prompt(tui); break;
		default:
			if (ch >= MOD_KEYS + MOD_DELETE * 8 && ch < MOD_KEYS + MOD_DIRS * 8) {
				int mods = (int)(ch - MOD_KEYS) % 8;

				if (mods & (MOD_CTRL | MOD_ALT))
					cgtp_editor_delete_word_right(&tui->ed);
				else if (mods & MOD_SHIFT)
					cut_prompt(tui);
			} else if (motion_key(ch, &motion, &extend)) {
				prompt_motion(tui, motion, extend, width);
			}
			break;
		}
		tui->dirty = 1;
		return;
	}

	switch (ch) {
	case '\r':
		if (looks_pasted(tui)) {
			(void)cgtp_editor_insert(&tui->ed, "\n", 1);
		} else if (tui->busy) {
			flash_msg(tui, T("Still generating, press Ctrl+C to stop"));
		} else if (tui->editing || !cgtp_input_is_blank(&tui->ed.in)) {
			do_submit(tui, ev);
		}
		break;
	case '\n': (void)cgtp_editor_insert(&tui->ed, "\n", 1); break;
	case 127: cgtp_editor_backspace(&tui->ed); break;
	/* Backspace itself arrives as 127 or KEY_BACKSPACE, so ^H is Ctrl+Backspace. */
	case 8: cgtp_editor_delete_word_left(&tui->ed); break;
	case 1: (void)cgtp_editor_move(&tui->ed, CGTP_MOVE_HOME, 0, width); break;
	case 5: (void)cgtp_editor_move(&tui->ed, CGTP_MOVE_END, 0, width); break;
	case 7: clear_prompt(tui); break;
	case 11: cgtp_editor_kill_to_end(&tui->ed); break;
	case 21: cgtp_editor_kill_to_start(&tui->ed); break;
	case 23: cgtp_editor_rubout(&tui->ed); break;
	case 24: cut_prompt(tui); break;
	case 31:
		if (!cgtp_editor_undo(&tui->ed))
			flash_msg(tui, T("Nothing to undo"));
		break;
	case '\t': tab_key(tui); break;
	default:
		if (ch >= 32 && ch != 127 && !(ch >= 0xD800 && ch <= 0xDFFF) && ch <= 0x10FFFF)
			(void)cgtp_editor_type(&tui->ed, (uint32_t)ch);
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
	if (is_code && ch == KEY_PASTE_BEGIN) {
		tui->pasting = 1;
		cgtp_buf_reset(&tui->paste);
		return;
	}
	if (is_code && ch == KEY_PASTE_END) {
		if (tui->pasting)
			end_paste(tui, ev);
		return;
	}
	if (tui->pasting) {
		if (!is_code)
			collect_paste(tui, ch);
		return;
	}
	if (is_code && ch == KEY_MOUSE) {
		handle_mouse(tui, ev);
		return;
	}
	{
		long long now = now_ms();

		tui->burst = now - tui->last_key_at <= BURST_MS ? tui->burst + 1 : 0;
		tui->last_key_at = now;
	}
	if (is_code && (ch == KEY_F(1) || ch == KEY_HELP) && tui->mode != MODE_APPROVAL &&
	    tui->mode != MODE_ASK) {
		if (tui->mode == MODE_HELP)
			close_help(tui);
		else
			open_help(tui);
		return;
	}
	if (tui->mode == MODE_HELP && !(!is_code && ch == 27)) {
		handle_help_key(tui, ch, is_code);
		return;
	}
	if (!is_code && ch == '?' && (tui->mode == MODE_NORMAL || tui->mode == MODE_PANEL)) {
		open_help(tui);
		return;
	}
	/* Terminals send no scroll lock, and Pause only on the console. */
	if (is_code && (ch == KEY_PAUSE_PRESSED || ch == KEY_F(8))) {
		set_event(tui, ev, CGTP_UI_EV_PAUSE, 0);
		return;
	}
	if (is_code && ch == KEY_F(9)) {
		toggle_lock(tui);
		return;
	}
	if (is_code && ch == KEY_F(3) && tui->mode != MODE_APPROVAL && tui->mode != MODE_VIEWER &&
	    tui->mode != MODE_SNIPPET && tui->mode != MODE_PALETTE && tui->mode != MODE_ASK) {
		if (tui->mode != MODE_NORMAL)
			enter_normal(tui);
		search(tui, 1);
		return;
	}
	if (tui->mode == MODE_MENU && !(!is_code && ch == 27)) {
		handle_menu_key(tui, ch, is_code);
		return;
	}
	if (is_code && ch == KEY_ALT_ESC) {
		toggle_fullscreen(tui);
		return;
	}
	if (!(!is_code && ch == 27)) {
		if (tui->mode == MODE_SNIPPET) {
			handle_snippet_key(tui, ch, is_code, ev);
			return;
		}
		if (tui->mode == MODE_PALETTE) {
			handle_palette_key(tui, ch, is_code, ev);
			return;
		}
		if (tui->mode == MODE_ASK) {
			handle_ask_key(tui, ch, is_code, ev);
			return;
		}
	}
	if (!is_code && ch == 16 &&
	    (tui->mode == MODE_INSERT || tui->mode == MODE_NORMAL || tui->mode == MODE_PANEL)) {
		open_palette(tui, "");
		return;
	}
	if (!is_code && (ch == 6 || ch == 15) &&
	    (tui->mode == MODE_INSERT || tui->mode == MODE_NORMAL || tui->mode == MODE_PANEL)) {
		/* Ctrl+F searches as you type, Ctrl+O opens the prompt menu. */
		if (ch == 6) {
			open_cmdline(tui, '/');
		} else {
			tui->mode = MODE_MENU;
			tui->menu_sel = 0;
			tui->dirty = 1;
		}
		return;
	}
	if (!is_code && ch != 27) {
		if (tui->mode == MODE_VIEWER || tui->mode == MODE_APPROVAL) {
			handle_viewer_key(tui, ch, is_code, ev);
			return;
		}
		if (tui->mode == MODE_CMDLINE) {
			handle_cmdline_key(tui, ch, is_code, ev);
			return;
		}
	}
	if (is_code && (tui->mode == MODE_VIEWER || tui->mode == MODE_APPROVAL)) {
		handle_viewer_key(tui, ch, is_code, ev);
		return;
	}
	if (is_code && tui->mode == MODE_CMDLINE) {
		handle_cmdline_key(tui, ch, is_code, ev);
		return;
	}
	/* With a selection Ctrl+C copies, as everywhere else. */
	if (!is_code && ch == 3 && tui->mode == MODE_INSERT &&
	    cgtp_editor_selection(&tui->ed, NULL, NULL)) {
		copy_prompt(tui, 0);
		tui->dirty = 1;
		return;
	}
	if (!is_code && ch == 3) {		set_event(tui, ev, tui->busy ? CGTP_UI_EV_CANCEL : CGTP_UI_EV_QUIT, 0);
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
		if (tui->mode == MODE_PANEL) {
			tui->sidebar = 0;
			tui->mode = MODE_INSERT;
		} else {
			end_edit(tui);
			tui->sidebar = 1;
			tui->mode = MODE_PANEL;
		}
		tui->dirty = 1;
		return;
	}
	if (!is_code && ch == 25) {
		copy_code_block(tui);
		return;
	}
	if (!is_code && ch == 26) {
		set_event(tui, ev, CGTP_UI_EV_SUSPEND, 0);
		return;
	}
	if (!is_code && ch == 18) {
		/* Ctrl+R: retry or resume, decided by the application. */
		submit_command(tui, "/retry", ev);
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
				(void)cgtp_editor_insert(&tui->ed, "\n", 1);
				tui->dirty = 1;
				return;
			}
			if (rc == OK && next == 27) {
				toggle_fullscreen(tui);
				return;
			}
			/* Alt+Backspace also deletes a word. */
			if (((rc == OK && next == 127) || (rc == KEY_CODE_YES && next == KEY_BACKSPACE)) &&
			    tui->mode == MODE_INSERT) {
				cgtp_editor_delete_word_left(&tui->ed);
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

	if (is_code && !tui->editing && (tui->mode == MODE_INSERT || tui->mode == MODE_NORMAL)) {
		if (ch >= MOD_KEYS && ch < MOD_KEYS + MOD_DELETE * 8) {
			int dir = (int)(ch - MOD_KEYS) / 8;
			int mods = (int)(ch - MOD_KEYS) % 8;

			if ((mods & MOD_CTRL) && !(mods & MOD_SHIFT) && (dir == 0 || dir == 1)) {
				jump_message(tui, dir ? 1 : -1);
				return;
			}
			if ((mods & MOD_CTRL) && (dir == 4 || dir == 5)) {
				scroll_to_end(tui, dir == 5);
				return;
			}
		}
		/* With nothing typed Home and End have no line to move in. */
		if ((ch == KEY_HOME || ch == KEY_END) && tui->mode == MODE_INSERT && !tui->ed.in.len) {
			scroll_to_end(tui, ch == KEY_END);
			return;
		}
	}

	switch (tui->mode) {
	case MODE_INSERT: handle_insert_key(tui, ch, is_code, ev); break;
	case MODE_NORMAL: handle_normal_key(tui, ch, is_code, ev); break;
	case MODE_PANEL: handle_panel_key(tui, ch, is_code, ev); break;
	case MODE_CMDLINE:
	case MODE_VIEWER:
	case MODE_APPROVAL:
	case MODE_MENU:
	case MODE_SNIPPET:
	case MODE_PALETTE:
	case MODE_ASK:
	case MODE_HELP: break;
	}
	if (tui->mode != MODE_NORMAL && tui->mode != MODE_CMDLINE && tui->mode != MODE_SNIPPET &&
	    tui->mode != MODE_HELP)
		tui->visual = 0;
}

/* ------------------------------------------------------------------ */
/* Interface implementation                                           */
/* ------------------------------------------------------------------ */

static void define_keys(void)
{
	static const char finals[] = "ABCDHF";
	char seq[16];
	int dir;
	int m;

	for (m = 2; m <= 8; m++) {
		for (dir = 0; dir < MOD_DELETE; dir++) {
			snprintf(seq, sizeof seq, "\033[1;%d%c", m, finals[dir]);
			define_key(seq, MOD_KEYS + dir * 8 + m - 1);
		}
		snprintf(seq, sizeof seq, "\033[3;%d~", m);
		define_key(seq, MOD_KEYS + MOD_DELETE * 8 + m - 1);
	}
	define_key("\033[2;5~", KEY_CTRL_INSERT);
	/* Modified keys some terminals send without a terminfo entry. */
	define_key("\033[H", KEY_HOME);
	define_key("\033[F", KEY_END);
	define_key("\033OH", KEY_HOME);
	define_key("\033OF", KEY_END);
	define_key("\033[1~", KEY_HOME);
	define_key("\033[4~", KEY_END);
	define_key("\033[7~", KEY_HOME);
	define_key("\033[8~", KEY_END);
	define_key("\033[11~", KEY_F(1));
	/* CSI u and modifyOtherKeys forms, where the terminal sends them. */
	define_key("\033[127;5u", KEY_CTRL_BACKSPACE);
	define_key("\033[27;5;8~", KEY_CTRL_BACKSPACE);
	define_key("\033[27;3;27~", KEY_ALT_ESC);
}

static cgtp_err tui_open(const cgtp_tui_options *options, cgtp_tui **out)
{
	cgtp_tui *tui;

	*out = NULL;
	tui = calloc(1, sizeof *tui);
	if (!tui)
		return CGTP_ERR_NOMEM;
	cgtp_editor_init(&tui->ed);
	cgtp_input_init(&tui->cmd);
	cgtp_editor_init(&tui->draft);
	cgtp_input_init(&tui->query_line);
	cgtp_snippet_init(&tui->snip);
	cgtp_rendered_init(&tui->ask_r);
	cgtp_viewer_init(&tui->viewer);
	cgtp_clipboard_init(&tui->clip, options ? options->clipboard : NULL,
	                    options ? options->x11_clipboard : NULL);
	cgtp_clipboard_set_selection(&tui->clip, options ? options->selection : NULL);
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
	define_key("\033[200~", KEY_PASTE_BEGIN);
	define_key("\033[201~", KEY_PASTE_END);
	define_key("\033[P", KEY_PAUSE_PRESSED);
	define_keys();
	tui->mouse = options && options->mouse;
	if (tui->mouse) {
		mousemask(ALL_MOUSE_EVENTS | REPORT_MOUSE_POSITION, NULL);
		mouseinterval(0);
	}
	(void)putp("\033[?2004h");
	(void)fflush(stdout);
	if (has_colors()) {
		start_color();
		use_default_colors();
	}
	apply_theme(tui);
	relayout(tui);
	*out = tui;
	return CGTP_OK;
}

static void free_agents(cgtp_tui *tui)
{
	size_t i;

	for (i = 0; i < tui->nagents; i++)
		free(tui->agents[i].name);
	free(tui->agents);
	tui->agents = NULL;
	tui->nagents = 0;
}

static int agents_working(const cgtp_tui *tui)
{
	size_t i;

	for (i = 0; i < tui->nagents; i++) {
		if (tui->agents[i].state == CGTP_UI_AGENT_WORKING)
			return 1;
	}
	return 0;
}

static void tui_close(cgtp_tui *tui)
{
	size_t i;

	if (!tui)
		return;
	if (tui->screen) {
		if (tui->mode == MODE_SNIPPET)
			track_motion(tui, 0);
		curs_set(1);
		(void)putp("\033[?2004l");
		endwin();
		delscreen(tui->screen);
	}
	free(tui->removals);
	cgtp_match_free(tui->hl);
	cgtp_match_free(tui->live);
	cgtp_buf_free(&tui->paste);
	for (i = 0; i < tui->nmsgs; i++)
		free_msg(&tui->msgs[i]);
	free(tui->msgs);
	for (i = 0; i < tui->nconvs; i++)
		free(tui->convs[i].title);
	free(tui->convs);
	cgtp_rendered_free(&tui->notice_r);
	cgtp_editor_free(&tui->ed);
	cgtp_input_free(&tui->cmd);
	cgtp_editor_free(&tui->draft);
	cgtp_input_free(&tui->query_line);
	cgtp_snippet_free(&tui->snip);
	cgtp_commands_free(&tui->commands);
	cgtp_rendered_free(&tui->ask_r);
	free(tui->ask);
	free_agents(tui);
	cgtp_viewer_free(&tui->viewer);
	cgtp_clipboard_free(&tui->clip);
	free(tui->query);
	free(tui->event_context);
	free(tui->notice);
	free(tui->status);
	free(tui->event_text);
	free(tui);
}

static void tick(cgtp_tui *tui)
{
	long long now = now_ms();

	if ((tui->busy || agents_working(tui)) && now - tui->spinner_at >= SPINNER_MS) {
		tui->spinner = (tui->spinner + 1) % SPINNER_FRAMES;
		tui->spinner_at = now;
		tui->dirty = 1;
	}
	if (tui->flash_until != 0 && now >= tui->flash_until) {
		tui->pending_delete = 0;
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
	ev->context = NULL;
	ev->message = 0;
	ev->offset = 0;
	ev->length = 0;
	free(tui->event_text);
	tui->event_text = NULL;
	free(tui->event_context);
	tui->event_context = NULL;

	/*
	 * A long gap between polls means the process was stopped (SIGSTOP
	 * cannot be caught) or the machine slept: the terminal may have been
	 * used meanwhile, so repaint everything.
	 */
	{
		long long now = now_ms();

		if (tui->last_poll && now - tui->last_poll > GAP_REDRAW_MS) {
			clearok(stdscr, TRUE);
			tui->dirty = 1;
		}
		tui->last_poll = now;
	}
	tick(tui);
	if (tui->nremovals) {
		if (!tui->busy) {
			next_removal(tui, ev);
			return 1;
		}
		tui->nremovals = 0;
	}
	if (tui->dirty && !tui->pasting && !peek_key(tui))
		draw(tui);

	if (tui->pending_valid) {
		ch = tui->pending_ch;
		rc = tui->pending_rc;
		tui->pending_valid = 0;
	} else {
		if ((tui->busy || agents_working(tui)) && (timeout_ms > SPINNER_MS || timeout_ms < 0))
			timeout_ms = SPINNER_MS;
		wtimeout(stdscr, timeout_ms);
		rc = get_wch(&ch);
	}
	if (rc == ERR) {
		tick(tui);
		return 0;
	}
	handle_key(tui, ch, rc == KEY_CODE_YES, ev);
	/* A paste arrives as a flood of keys; take it in one go. */
	while (tui->pasting && ev->type == CGTP_UI_EV_NONE) {
		wtimeout(stdscr, 200);
		rc = get_wch(&ch);
		if (rc == ERR)
			break;
		handle_key(tui, ch, rc == KEY_CODE_YES, ev);
	}
	return ev->type != CGTP_UI_EV_NONE;
}

static void tui_set_search(cgtp_tui *tui, const char *pattern)
{
	set_highlight(tui, pattern);
	free(tui->query);
	tui->query = pattern ? malloc(strlen(pattern) + 1) : NULL;
	if (tui->query)
		strcpy(tui->query, pattern);
}

/* Modes that take over the keyboard keep it when text arrives. */
static int plain_mode(enum ui_mode mode)
{
	return mode == MODE_INSERT || mode == MODE_NORMAL || mode == MODE_PANEL ||
	       mode == MODE_CMDLINE || mode == MODE_MENU;
}

static cgtp_err tui_insert_input(cgtp_tui *tui, const char *text)
{
	if (plain_mode(tui->mode))
		tui->mode = MODE_INSERT;
	tui->dirty = 1;
	return cgtp_editor_insert(&tui->ed, text, strlen(text));
}

static void tui_clear_messages(cgtp_tui *tui)
{
	size_t i;

	end_edit(tui);
	for (i = 0; i < tui->nmsgs; i++)
		free_msg(&tui->msgs[i]);
	tui->nmsgs = 0;
	tui->reveal = 1;
	/* A command that reloads the chat keeps the view until it adds output. */
	if (!tui->command_wait) {
		tui->scroll = 0;
		tui->last_total = 0;
	}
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
	if (tui->nmsgs > tui->msgs_at_submit)
		follow_output(tui);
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
	follow_output(tui);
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
	else
		follow_output(tui);
	/* The copy view covers the chat, where this would be shown. */
	if (tui->notice && tui->mode == MODE_SNIPPET)
		flash_msg(tui, "%s", tui->notice);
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
	if (busy)
		end_edit(tui);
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

/* Modes a dialog can give the keyboard back to. */
static int returnable(enum ui_mode mode)
{
	return mode == MODE_INSERT || mode == MODE_NORMAL || mode == MODE_PANEL ||
	       mode == MODE_SNIPPET || mode == MODE_PALETTE || mode == MODE_ASK;
}

static cgtp_err tui_ask_approval(cgtp_tui *tui, const char *title, const char *body)
{
	cgtp_err err;

	tui->dirty = 1;
	if (!body) {
		if (tui->mode == MODE_APPROVAL)
			close_viewer(tui);
		return CGTP_OK;
	}
	err = cgtp_viewer_set(&tui->viewer, title ? title : "", body, strlen(body));
	if (err != CGTP_OK)
		return err;
	if (returnable(tui->mode))
		tui->return_mode = tui->mode;
	else
		tui->return_mode = MODE_INSERT;
	tui->mode = MODE_APPROVAL;
	/* Keys typed before the dialog appeared must not answer it. */
	flushinp();
	tui->pending_valid = 0;
	tui->approval_at = now_ms();
	return CGTP_OK;
}

static const char *tui_get_draft(cgtp_tui *tui)
{
	const cgtp_input *in = tui->editing ? &tui->draft.in : &tui->ed.in;

	return in->buf ? in->buf : "";
}

static cgtp_err tui_set_draft(cgtp_tui *tui, const char *text)
{
	end_edit(tui);
	tui->in_scroll = 0;
	tui->dirty = 1;
	if (tui->mode == MODE_NORMAL || tui->mode == MODE_CMDLINE)
		tui->mode = MODE_INSERT;
	return cgtp_editor_set(&tui->ed, text ? text : "", text ? strlen(text) : 0);
}

static void tui_get_view(cgtp_tui *tui, cgtp_ui_view *view)
{
	view->scroll = tui->scroll;
	view->sidebar = tui->sidebar;
}

static void tui_set_view(cgtp_tui *tui, const cgtp_ui_view *view)
{
	tui->sidebar = view->sidebar != 0;
	if (!tui->sidebar && tui->mode == MODE_PANEL)
		tui->mode = MODE_INSERT;
	relayout(tui);
	/* Without this the first draw would treat every row as new output. */
	tui->last_total = total_rows(tui);
	tui->scroll = view->scroll > 0 ? view->scroll : 0;
	tui->command_wait = 0;
	tui->dirty = 1;
}

static void tui_suspend(cgtp_tui *tui)
{
	def_prog_mode();
	if (tui->mode == MODE_SNIPPET)
		track_motion(tui, 0);
	(void)putp("\033[?2004l");
	endwin();
	cgtp_proc_suspend_self();
	reset_prog_mode();
	(void)putp("\033[?2004h");
	if (tui->mode == MODE_SNIPPET)
		track_motion(tui, 1);
	clearok(stdscr, TRUE);
	tui->last_poll = now_ms();
	tui->dirty = 1;
}

/* The sound library is the terminal's own bell and flash. */
static void play(const char *sound)
{
	int times = 0;
	int i;

	if (!sound || strcmp(sound, "none") == 0)
		return;
	times = strcmp(sound, "alarm") == 0 ? 5 : strcmp(sound, "chime") == 0 ? 2 : 1;
	for (i = 0; i < times; i++) {
		if (i > 0)
			napms(160);
		beep();
		if (times == 5)
			flash();
	}
}

static void tui_alert(cgtp_tui *tui, int level, const char *sound, const char *text)
{
	play(sound);
	tui->dirty = 1;
	/* An open approval waits on the worker; it must not be covered. */
	if (level >= 2 && tui->mode != MODE_APPROVAL &&
	    cgtp_viewer_set(&tui->viewer, "  EMERGENCY  ", text, strlen(text)) == CGTP_OK) {
		if (returnable(tui->mode))
			tui->return_mode = tui->mode;
		else if (tui->mode != MODE_VIEWER)
			tui->return_mode = MODE_INSERT;
		tui->mode = MODE_VIEWER;
		flushinp();
		tui->pending_valid = 0;
		return;
	}
	tui_set_notice(tui, text);
	if (level == 0)
		flash_msg(tui, "%s", "The assistant left you a note");
}

static cgtp_err tui_set_commands(cgtp_tui *tui, const cgtp_ui_command *list, size_t count)
{
	tui->dirty = 1;
	return cgtp_commands_set(&tui->commands, list, count);
}

static cgtp_err tui_set_completions(cgtp_tui *tui, const char *command, const char *const *words,
                                    size_t count)
{
	if (!command)
		return CGTP_ERR_INVALID;
	tui->dirty = 1;
	return cgtp_commands_set_words(&tui->commands, command, words, count);
}

/* History belongs to the prompt, also while a block is being edited. */
static cgtp_editor *prompt_editor(cgtp_tui *tui)
{
	return tui->editing ? &tui->draft : &tui->ed;
}

static cgtp_err tui_history_add(cgtp_tui *tui, const char *text)
{
	return cgtp_editor_history_add(prompt_editor(tui), text);
}

static void tui_history_clear(cgtp_tui *tui)
{
	cgtp_editor_history_clear(prompt_editor(tui));
}

static cgtp_err tui_ask_yes_no(cgtp_tui *tui, const char *question)
{
	char *copy = NULL;

	tui->dirty = 1;
	if (question && !(copy = dup_clean(question, 1)))
		return CGTP_ERR_NOMEM;
	if (!copy) {
		if (tui->mode == MODE_ASK)
			tui->mode = tui->ask_back;
		else if (tui->ask && tui->return_mode == MODE_ASK)
			tui->return_mode = tui->ask_back;
	} else if (!tui->ask) {
		if (tui->mode == MODE_VIEWER || tui->mode == MODE_APPROVAL) {
			/* Ask once the dialog on top is answered. */
			tui->ask_back = tui->return_mode;
			tui->return_mode = MODE_ASK;
		} else {
			tui->ask_back = returnable(tui->mode) ? tui->mode : MODE_INSERT;
			tui->mode = MODE_ASK;
		}
		/* Keys typed before the question appeared must not answer it. */
		flushinp();
		tui->pending_valid = 0;
	}
	free(tui->ask);
	tui->ask = copy;
	return CGTP_OK;
}

static cgtp_err tui_set_agents(cgtp_tui *tui, const cgtp_ui_agent *list, size_t count)
{
	struct agent *agents = count ? calloc(count, sizeof *agents) : NULL;
	size_t i;

	if (count && !agents)
		return CGTP_ERR_NOMEM;
	for (i = 0; i < count; i++) {
		agents[i].state = list[i].state;
		agents[i].name = dup_clean(list[i].name ? list[i].name : "", 0);
		if (!agents[i].name) {
			while (i > 0)
				free(agents[--i].name);
			free(agents);
			return CGTP_ERR_NOMEM;
		}
	}
	free_agents(tui);
	tui->agents = agents;
	tui->nagents = count;
	tui->dirty = 1;
	return CGTP_OK;
}

/* Hands the terminal to another program, then waits until it was read. */
static cgtp_err tui_run_foreground(cgtp_tui *tui, cgtp_ui_foreground_fn fn, void *userdata)
{
	WINDOW *pad;
	int status;
	int c;

	def_prog_mode();
	if (tui->mode == MODE_SNIPPET)
		track_motion(tui, 0);
	if (tui->mouse)
		mousemask(0, NULL);
	(void)putp("\033[?2004l");
	endwin();
	(void)fflush(stdout);
	status = fn(userdata);
	printf("\r\n[exit status %d] %s\r\n", status, T("Press Enter to return"));
	(void)fflush(stdout);
	reset_prog_mode();
	flushinp();
	/* A pad is read without repainting over what the program printed. */
	pad = newpad(1, 1);
	if (pad) {
		do {
			c = wgetch(pad);
		} while (c != '\r' && c != '\n' && c != 3 && c != ERR);
		delwin(pad);
	}
	(void)putp("\033[?2004h");
	if (tui->mouse)
		mousemask(ALL_MOUSE_EVENTS | REPORT_MOUSE_POSITION, NULL);
	if (tui->mode == MODE_SNIPPET)
		track_motion(tui, 1);
	clearok(stdscr, TRUE);
	tui->pending_valid = 0;
	tui->last_poll = now_ms();
	tui->dirty = 1;
	return CGTP_OK;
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
	tui_redraw,
	tui_ask_approval,
	tui_get_draft,
	tui_set_draft,
	tui_get_view,
	tui_set_view,
	tui_suspend,
	tui_alert,
	tui_set_search,
	tui_insert_input,
	tui_set_commands,
	tui_set_completions,
	tui_history_add,
	tui_history_clear,
	tui_ask_yes_no,
	tui_set_agents,
	tui_run_foreground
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
