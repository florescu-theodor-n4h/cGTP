/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Rendering tests: wrapping, Unicode width, sanitising and code blocks.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "input.h"
#include "blocks.h"
#include "editor.h"
#include "palette.h"
#include "render.h"
#include "snippet.h"
#include "text.h"

static int failures;

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
			failures++; \
		} \
	} while (0)

static size_t line_text(const cgtp_rendered *r, size_t idx, char *out, size_t cap)
{
	const cgtp_rline *line = &r->lines[idx];
	size_t n = 0;
	uint32_t i;

	for (i = 0; i < line->count; i++) {
		const cgtp_span *sp = &r->spans[line->first + i];

		if (n + sp->len + 1 > cap)
			break;
		memcpy(out + n, r->text + sp->off, sp->len);
		n += sp->len;
	}
	out[n] = '\0';
	return n;
}

static void dump(const cgtp_rendered *r)
{
	size_t i;
	char buf[1024];

	if (!getenv("CGTP_TEST_VERBOSE"))
		return;
	for (i = 0; i < r->nlines; i++) {
		line_text(r, i, buf, sizeof buf);
		printf("|%s\n", buf);
	}
}

static void check_widths(const cgtp_rendered *r, size_t width)
{
	size_t i;
	char buf[1024];

	for (i = 0; i < r->nlines; i++) {
		line_text(r, i, buf, sizeof buf);
		if (cgtp_text_width(buf, strlen(buf)) > width) {
			fprintf(stderr, "line %zu too wide: %s\n", i, buf);
			failures++;
		}
	}
}

static void test_wrapping(void)
{
	cgtp_rendered r;
	const char *src =
		"# Title\n\n"
		"This is a **bold** statement with `inline code`, a [link](https://example.com) and "
		"enough words to force the paragraph to wrap across several lines of output.\n\n"
		"- first item that is long enough to wrap around the available width of the terminal\n"
		"- second\n"
		"  - nested\n"
		"1. one\n2. two\n\n"
		"> quoted text that also needs wrapping because it is rather long for this width\n\n"
		"| Name | Value |\n|------|------:|\n| a | 1 |\n| longer name | 22 |\n";

	cgtp_rendered_init(&r);
	CHECK(cgtp_render_markdown(&r, src, strlen(src), 40) == CGTP_OK);
	CHECK(r.nlines > 10);
	check_widths(&r, 40);
	dump(&r);
	cgtp_rendered_free(&r);
}

static void test_code_block(void)
{
	cgtp_rendered r;
	const char *src = "Intro\n\n```c\nint main(void) {\n\treturn 0; // done\n}\n```\n\nOutro\n";
	char buf[256];
	size_t i;
	int found_label = 0;

	cgtp_rendered_init(&r);
	CHECK(cgtp_render_markdown(&r, src, strlen(src), 50) == CGTP_OK);
	CHECK(r.nblocks == 1);
	CHECK(r.nblocks == 1 && strcmp(r.blocks[0].lang, "c") == 0);
	CHECK(r.nblocks == 1 && strstr(r.blocks[0].code, "return 0;") != NULL);
	for (i = 0; i < r.nlines; i++) {
		line_text(&r, i, buf, sizeof buf);
		if (strcmp(buf, " c ") == 0)
			found_label = 1;
	}
	CHECK(found_label);
	check_widths(&r, 50);
	dump(&r);
	cgtp_rendered_free(&r);
}

static void test_unterminated_fence(void)
{
	cgtp_rendered r;
	const char *src = "```python\nprint('streaming')";

	cgtp_rendered_init(&r);
	CHECK(cgtp_render_markdown(&r, src, strlen(src), 30) == CGTP_OK);
	CHECK(r.nblocks == 1);
	cgtp_rendered_free(&r);
}

static void test_sanitize_and_unicode(void)
{
	cgtp_rendered r;
	const char *src = "evil \033[31mred\033]52;c;AAAA\a text and \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E wide chars wrap fine\n";
	char buf[512];
	size_t i;

	cgtp_rendered_init(&r);
	CHECK(cgtp_render_markdown(&r, src, strlen(src), 12) == CGTP_OK);
	check_widths(&r, 12);
	for (i = 0; i < r.nlines; i++) {
		line_text(&r, i, buf, sizeof buf);
		CHECK(strchr(buf, '\033') == NULL);
		CHECK(strchr(buf, '\a') == NULL);
	}
	dump(&r);
	cgtp_rendered_free(&r);
}

static void test_long_word_and_plain(void)
{
	cgtp_rendered r;
	const char *word = "supercalifragilisticexpialidocious_and_more_characters";
	char buf[128];

	cgtp_rendered_init(&r);
	CHECK(cgtp_render_markdown(&r, word, strlen(word), 10) == CGTP_OK);
	CHECK(r.nlines >= 5);
	check_widths(&r, 10);
	CHECK(r.nlines > 0 && line_text(&r, 0, buf, sizeof buf) > 0);
	CHECK(cgtp_render_plain(&r, "  indented\n\nline two is longer than ten", 38, 10, CGTP_ST_TEXT) == CGTP_OK);
	check_widths(&r, 10);
	dump(&r);
	cgtp_rendered_free(&r);
}

static void test_input_buffer(void)
{
	cgtp_input in;
	int row;
	int col;

	cgtp_input_init(&in);
	CHECK(cgtp_input_insert(&in, "h\xC3\xA9llo", 6) == CGTP_OK);
	cgtp_input_left(&in);
	cgtp_input_backspace(&in);
	CHECK(strcmp(in.buf, "h\xC3\xA9lo") == 0);
	cgtp_input_insert(&in, "\nsecond line", 12);
	cgtp_input_cursor_pos(&in, 20, &row, &col);
	CHECK(row == 1 && col == 11);
	cgtp_input_move_vertical(&in, 20, -1);
	CHECK(in.cursor <= 5);
	CHECK(cgtp_input_wrap(&in, 4, NULL, NULL, 0) >= 4);
	cgtp_input_free(&in);
}

static int text_is(const cgtp_editor *ed, const char *want)
{
	return strcmp(ed->in.buf ? ed->in.buf : "", want) == 0;
}

static void test_editor(void)
{
	cgtp_editor ed;
	size_t from;
	size_t to;

	cgtp_editor_init(&ed);
	CHECK(cgtp_editor_set(&ed, "one two.three", 13) == CGTP_OK);
	cgtp_editor_delete_word_left(&ed);
	CHECK(text_is(&ed, "one two."));
	(void)cgtp_editor_move(&ed, CGTP_MOVE_WORD_LEFT, 0, 80);
	(void)cgtp_editor_move(&ed, CGTP_MOVE_WORD_LEFT, 0, 80);
	CHECK(ed.in.cursor == 4);
	cgtp_editor_delete_word_right(&ed);
	CHECK(text_is(&ed, "one ."));
	(void)cgtp_editor_move(&ed, CGTP_MOVE_HOME, 0, 80);
	(void)cgtp_editor_move(&ed, CGTP_MOVE_WORD_RIGHT, 1, 80);
	CHECK(cgtp_editor_selection(&ed, &from, &to) && from == 0 && to == 3);
	CHECK(cgtp_editor_type(&ed, 'X') == CGTP_OK);
	CHECK(text_is(&ed, "X .") && !cgtp_editor_selection(&ed, NULL, NULL));
	cgtp_editor_clear(&ed);
	CHECK(ed.in.len == 0);
	CHECK(cgtp_editor_undo(&ed) && text_is(&ed, "X ."));

	CHECK(cgtp_editor_set(&ed, "", 0) == CGTP_OK);
	CHECK(cgtp_editor_history_add(&ed, "first") == CGTP_OK);
	CHECK(cgtp_editor_history_add(&ed, "second\nline") == CGTP_OK);
	(void)cgtp_editor_type(&ed, 'd');
	CHECK(cgtp_editor_history_step(&ed, -1) && text_is(&ed, "second\nline"));
	CHECK(!cgtp_editor_on_first_row(&ed, 80) && cgtp_editor_on_last_row(&ed, 80));
	CHECK(cgtp_editor_history_step(&ed, -1) && text_is(&ed, "first"));
	CHECK(!cgtp_editor_history_step(&ed, -1));
	CHECK(cgtp_editor_history_step(&ed, 1));
	CHECK(cgtp_editor_history_step(&ed, 1) && text_is(&ed, "d"));
	cgtp_editor_free(&ed);
}

static void test_snippet(void)
{
	cgtp_snippet s;

	cgtp_snippet_init(&s);
	CHECK(cgtp_snippet_open(&s, "alpha\n\tbeta\ngamma", 17) == CGTP_OK);
	(void)cgtp_snippet_key(&s, 'V');
	CHECK(cgtp_snippet_key(&s, 'y') == CGTP_SNIP_COPY);
	CHECK(strcmp(s.out.data, "alpha\n") == 0);
	/* A drag over "beta", past the tab that shows as four cells. */
	cgtp_snippet_point(&s, 1, 4, 0, 80);
	cgtp_snippet_point(&s, 1, 7, 1, 80);
	CHECK(cgtp_snippet_pick(&s) == CGTP_SNIP_COPY);
	CHECK(strcmp(s.out.data, "alpha\nbeta") == 0 && s.npicked == 2);
	(void)cgtp_snippet_key(&s, 'd');
	(void)cgtp_snippet_key(&s, 'd');
	CHECK(strcmp(s.ed.in.buf, "alpha\ngamma") == 0);
	(void)cgtp_snippet_key(&s, 'c');
	(void)cgtp_snippet_key(&s, 'c');
	(void)cgtp_snippet_key(&s, 'z');
	CHECK(strcmp(s.ed.in.buf, "alpha\nz") == 0);
	CHECK(cgtp_snippet_escape(&s) == CGTP_SNIP_NONE);
	(void)cgtp_snippet_key(&s, 's');
	(void)cgtp_snippet_key(&s, 'f');
	(void)cgtp_snippet_key(&s, 'z');
	CHECK(cgtp_snippet_key(&s, '\r') == CGTP_SNIP_SAVE);
	CHECK(strcmp(s.path, "fz") == 0 && !s.force);
	CHECK(cgtp_snippet_escape(&s) == CGTP_SNIP_CLOSE);
	cgtp_snippet_free(&s);
}

static void test_palette(void)
{
	static const cgtp_ui_command list[] = {
		{ "/model", "/model NAME", "change the model" },
		{ "/memory", "/memory", "show notes" },
		{ "/help", "/help [TOPIC]", "list commands" }
	};
	static const char *const models[] = { "claude-opus", "claude-sonnet" };
	cgtp_commands c = { 0 };
	cgtp_palette_item items[8];
	cgtp_buf out = { 0 };

	CHECK(cgtp_commands_set(&c, list, 3) == CGTP_OK);
	CHECK(cgtp_commands_set_words(&c, "/model", models, 2) == CGTP_OK);
	CHECK(cgtp_commands_match(&c, "mo", items, 8) == 2);
	CHECK(strcmp(items[0].line, "/model") == 0 && items[0].needs_args && items[0].has_words);
	CHECK(cgtp_commands_match(&c, "help", items, 8) == 1 && !items[0].needs_args);
	CHECK(cgtp_commands_match(&c, "model son", items, 8) == 1);
	CHECK(strcmp(items[0].line, "/model claude-sonnet") == 0);
	CHECK(cgtp_commands_complete(&c, "/mod", &out) == 1 && strcmp(out.data, "/model ") == 0);
	CHECK(cgtp_commands_complete(&c, "/m", &out) == 2);
	CHECK(cgtp_commands_complete(&c, "/model cl", &out) == 1);
	CHECK(strcmp(out.data, "/model claude-") == 0);
	CHECK(cgtp_commands_complete(&c, "/usr/lib: error", &out) == 0);
	free(out.data);
	cgtp_commands_free(&c);
}

static void test_blocks(void)
{
	const char *src = "para one\nstill one\n\n```c\nint a;\n\nint b;\n```\ntail";
	cgtp_block b[4];
	size_t off;
	size_t len;

	CHECK(cgtp_blocks_split(src, strlen(src), b, 4) == 3);
	CHECK(b[0].len == 18 && !b[0].code);
	CHECK(b[1].code);
	cgtp_block_body(src, &b[1], &off, &len);
	CHECK(len == 14 && memcmp(src + off, "int a;\n\nint b;", len) == 0);
	CHECK(b[2].off == strlen(src) - 4);
	CHECK(cgtp_blocks_split("```\nopen", 8, b, 4) == 1);
	cgtp_block_body("```\nopen", &b[0], &off, &len);
	CHECK(len == 4 && off == 4);
}

int main(void)
{
	test_blocks();
	test_wrapping();
	test_code_block();
	test_unterminated_fence();
	test_sanitize_and_unicode();
	test_long_word_and_plain();
	test_input_buffer();
	test_editor();
	test_snippet();
	test_palette();
	if (failures) {
		fprintf(stderr, "%d check(s) failed\n", failures);
		return 1;
	}
	printf("render tests passed\n");
	return 0;
}
