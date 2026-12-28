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
#include "render.h"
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
	if (failures) {
		fprintf(stderr, "%d check(s) failed\n", failures);
		return 1;
	}
	printf("render tests passed\n");
	return 0;
}
