/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Export: Markdown to RTF, whole conversations, safe file writing.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "export.h"

static int failures;

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
			failures++; \
		} \
	} while (0)

static char *slurp(const char *path)
{
	static char buf[4096];
	FILE *fp = fopen(path, "rb");
	size_t n = 0;

	if (!fp)
		return NULL;
	n = fread(buf, 1, sizeof buf - 1, fp);
	fclose(fp);
	buf[n] = '\0';
	return buf;
}

int main(void)
{
	static const char md[] =
		"# Title\n\nSome **bold**, *it* and `code` {braces} \\ caf\xC3\xA9 \xF0\x9F\x98\x80\n"
		"- item\n> quote\n```c\nint x;\n```\n";
	cgtp_conversation *conv = cgtp_conversation_new("m");
	char resolved[1024];
	cgtp_buf out;

	cgtp_buf_init(&out);
	CHECK(cgtp_export_format_for("a.MD") == CGTP_EXPORT_MARKDOWN);
	CHECK(cgtp_export_format_for("a.rtf") == CGTP_EXPORT_RTF);
	CHECK(cgtp_export_format_for("a.c") == CGTP_EXPORT_TEXT);

	CHECK(cgtp_export_text(md, strlen(md), CGTP_EXPORT_RTF, &out) == CGTP_OK);
	CHECK(out.data && strncmp(out.data, "{\\rtf1", 6) == 0);
	CHECK(out.data && strstr(out.data, "\\b\\fs32 Title\\par"));
	CHECK(out.data && strstr(out.data, "{\\b bold}") && strstr(out.data, "{\\i it}"));
	CHECK(out.data && strstr(out.data, "{\\f1 code}") && strstr(out.data, "\\{braces\\} \\\\"));
	CHECK(out.data && strstr(out.data, "caf\\u233?") && strstr(out.data, "\\u-10179?\\u-8704?"));
	CHECK(out.data && strstr(out.data, "\\bullet  item") && strstr(out.data, "\\f1\\fs18 int x;"));
	CHECK(out.data && !strstr(out.data, "```"));

	cgtp_conversation_set_title(conv, "Chat");
	cgtp_conversation_add(conv, cgtp_message_new(CGTP_ROLE_USER, "hello", 5, 0));
	cgtp_conversation_add(conv, cgtp_message_new(CGTP_ROLE_ASSISTANT, "hi **there**", 12, 0));
	cgtp_buf_reset(&out);
	CHECK(cgtp_export_conversation(conv, CGTP_EXPORT_MARKDOWN, &out) == CGTP_OK);
	CHECK(out.data && strncmp(out.data, "# Chat\n", 7) == 0 && strstr(out.data, "## You (") &&
	      strstr(out.data, "## Assistant (") && strstr(out.data, "hi **there**"));

	remove("cgtp-export-test.md");
	CHECK(cgtp_export_write("cgtp-export-test.md", "one", 3, 0, resolved, sizeof resolved) == CGTP_OK);
	CHECK(cgtp_export_write("cgtp-export-test.md", "two", 3, 0, resolved, sizeof resolved) ==
	      CGTP_ERR_BUSY);
	CHECK(slurp("cgtp-export-test.md") && strcmp(slurp("cgtp-export-test.md"), "one") == 0);
	CHECK(cgtp_export_write("cgtp-export-test.md", "two", 3, 1, resolved, sizeof resolved) == CGTP_OK);
	CHECK(slurp("cgtp-export-test.md") && strcmp(slurp("cgtp-export-test.md"), "two") == 0);
	CHECK(!slurp("cgtp-export-test.md.cgtp-tmp"));
	CHECK(cgtp_export_write("no-such-dir/x.md", "x", 1, 0, resolved, sizeof resolved) == CGTP_ERR_IO);
	remove("cgtp-export-test.md");

	cgtp_buf_free(&out);
	cgtp_conversation_free(conv);
	return failures ? 1 : 0;
}
