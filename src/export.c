/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "export.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int ends_with(const char *s, const char *suffix)
{
	size_t n = strlen(s);
	size_t k = strlen(suffix);
	size_t i;

	if (n < k)
		return 0;
	for (i = 0; i < k; i++) {
		char c = s[n - k + i];

		if (c >= 'A' && c <= 'Z')
			c = (char)(c - 'A' + 'a');
		if (c != suffix[i])
			return 0;
	}
	return 1;
}

cgtp_export_format cgtp_export_format_for(const char *path)
{
	if (ends_with(path, ".md") || ends_with(path, ".markdown"))
		return CGTP_EXPORT_MARKDOWN;
	if (ends_with(path, ".rtf"))
		return CGTP_EXPORT_RTF;
	return CGTP_EXPORT_TEXT;
}

/* ------------------------------------------------------------------ */
/* RTF                                                                */
/* ------------------------------------------------------------------ */

static size_t utf8_next(const char *s, size_t len, unsigned long *cp)
{
	const unsigned char *u = (const unsigned char *)s;
	size_t n = u[0] < 0x80 ? 1 : u[0] >= 0xF0 ? 4 : u[0] >= 0xE0 ? 3 : u[0] >= 0xC0 ? 2 : 1;
	size_t i;

	if (n > len) {
		*cp = 0xFFFD;
		return 1;
	}
	*cp = n == 1 ? u[0] : u[0] & (0x7F >> n);
	for (i = 1; i < n; i++) {
		if ((u[i] & 0xC0) != 0x80) {
			*cp = 0xFFFD;
			return 1;
		}
		*cp = *cp << 6 | (u[i] & 0x3F);
	}
	return n;
}

/* Escapes text; non-ASCII becomes \uN? (UTF-16, signed as RTF wants). */
static cgtp_err rtf_text(cgtp_buf *out, const char *s, size_t len)
{
	cgtp_err err = CGTP_OK;
	size_t i = 0;

	while (err == CGTP_OK && i < len) {
		unsigned long cp;
		char tmp[32];

		i += utf8_next(s + i, len - i, &cp);
		if (cp == '\\' || cp == '{' || cp == '}') {
			tmp[0] = '\\';
			tmp[1] = (char)cp;
			err = cgtp_buf_append(out, tmp, 2);
		} else if (cp == '\t') {
			err = cgtp_buf_append_str(out, "\\tab ");
		} else if (cp < 0x20 || cp == 0x7F) {
			continue;
		} else if (cp < 0x80) {
			tmp[0] = (char)cp;
			err = cgtp_buf_append(out, tmp, 1);
		} else if (cp < 0x10000) {
			snprintf(tmp, sizeof tmp, "\\u%d?", cp > 32767 ? (int)cp - 65536 : (int)cp);
			err = cgtp_buf_append_str(out, tmp);
		} else {
			unsigned long v = cp - 0x10000;

			snprintf(tmp, sizeof tmp, "\\u%d?\\u%d?", (int)(0xD800 + (v >> 10)) - 65536,
			         (int)(0xDC00 + (v & 0x3FF)) - 65536);
			err = cgtp_buf_append_str(out, tmp);
		}
	}
	return err;
}

/* Inline Markdown: **bold**, *italic* / _italic_, `code`. */
static cgtp_err rtf_inline(cgtp_buf *out, const char *s, size_t len)
{
	cgtp_err err = CGTP_OK;
	size_t i = 0;
	size_t lit = 0;

	while (err == CGTP_OK && i < len) {
		const char *mark = NULL;
		size_t k = 0;

		if (s[i] == '`') {
			mark = "`";
			k = 1;
		} else if (i + 1 < len && s[i] == '*' && s[i + 1] == '*') {
			mark = "**";
			k = 2;
		} else if (s[i] == '*' || (s[i] == '_' && (i == 0 || s[i - 1] == ' '))) {
			mark = s[i] == '*' ? "*" : "_";
			k = 1;
		}
		if (mark) {
			const char *end = NULL;
			size_t j;

			for (j = i + k; j + k <= len; j++) {
				if (strncmp(s + j, mark, k) == 0 && j > i + k) {
					end = s + j;
					break;
				}
			}
			if (end) {
				const char *open = k == 2 ? "{\\b " : *mark == '`' ? "{\\f1 " : "{\\i ";

				err = rtf_text(out, s + lit, i - lit);
				if (err == CGTP_OK)
					err = cgtp_buf_append_str(out, open);
				if (err == CGTP_OK)
					err = rtf_text(out, s + i + k, (size_t)(end - s) - i - k);
				if (err == CGTP_OK)
					err = cgtp_buf_append_str(out, "}");
				i = (size_t)(end - s) + k;
				lit = i;
				continue;
			}
		}
		i++;
	}
	if (err == CGTP_OK)
		err = rtf_text(out, s + lit, len - lit);
	return err;
}

cgtp_err cgtp_export_rtf(const char *md, size_t len, cgtp_buf *out)
{
	size_t pos = 0;
	int in_code = 0;
	cgtp_err err = CGTP_OK;

	while (err == CGTP_OK && pos < len) {
		size_t end = pos;
		const char *line;
		size_t n;
		size_t lead = 0;

		while (end < len && md[end] != '\n')
			end++;
		line = md + pos;
		n = end - pos;
		pos = end + 1;
		if (n > 0 && line[n - 1] == '\r')
			n--;
		while (lead < n && line[lead] == ' ')
			lead++;
		if (n - lead >= 3 && (strncmp(line + lead, "```", 3) == 0 || strncmp(line + lead, "~~~", 3) == 0)) {
			in_code = !in_code;
			continue;
		}
		if (in_code) {
			err = cgtp_buf_append_str(out, "{\\pard\\li360\\f1\\fs18 ");
			if (err == CGTP_OK)
				err = rtf_text(out, line, n);
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(out, "\\par}\n");
		} else if (n == 0) {
			err = cgtp_buf_append_str(out, "{\\pard\\par}\n");
		} else if (line[0] == '#') {
			size_t level = 0;

			while (level < n && line[level] == '#')
				level++;
			err = cgtp_buf_append_str(out, level == 1 ? "{\\pard\\sb120\\b\\fs32 " :
			                          level == 2 ? "{\\pard\\sb120\\b\\fs28 " : "{\\pard\\sb120\\b\\fs24 ");
			while (level < n && line[level] == ' ')
				level++;
			if (err == CGTP_OK)
				err = rtf_inline(out, line + level, n - level);
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(out, "\\par}\n");
		} else if (n - lead >= 2 && strchr("-*+", line[lead]) && line[lead + 1] == ' ') {
			err = cgtp_buf_append_str(out, "{\\pard\\li360\\fi-200 \\bullet  ");
			if (err == CGTP_OK)
				err = rtf_inline(out, line + lead + 2, n - lead - 2);
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(out, "\\par}\n");
		} else if (line[0] == '>') {
			size_t skip = n > 1 && line[1] == ' ' ? 2 : 1;

			err = cgtp_buf_append_str(out, "{\\pard\\li360\\i ");
			if (err == CGTP_OK)
				err = rtf_inline(out, line + skip, n - skip);
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(out, "\\par}\n");
		} else {
			err = cgtp_buf_append_str(out, "{\\pard ");
			if (err == CGTP_OK)
				err = rtf_inline(out, line, n);
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(out, "\\par}\n");
		}
	}
	return err;
}

static const char rtf_head[] =
	"{\\rtf1\\ansi\\deff0\\uc1{\\fonttbl{\\f0\\fswiss Helvetica;}{\\f1\\fmodern Courier New;}}\n";

cgtp_err cgtp_export_text(const char *text, size_t len, cgtp_export_format fmt, cgtp_buf *out)
{
	cgtp_err err;

	if (fmt != CGTP_EXPORT_RTF)
		return cgtp_buf_append(out, text, len);
	err = cgtp_buf_append_str(out, rtf_head);
	if (err == CGTP_OK)
		err = cgtp_export_rtf(text, len, out);
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, "}\n");
	return err;
}

cgtp_err cgtp_export_conversation(const cgtp_conversation *conv, cgtp_export_format fmt,
                                  cgtp_buf *out)
{
	cgtp_buf md;
	size_t i;
	cgtp_err err;

	cgtp_buf_init(&md);
	err = cgtp_buf_append_str(&md, fmt == CGTP_EXPORT_TEXT ? "" : "# ");
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(&md, conv->title);
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(&md, "\n");
	for (i = 0; err == CGTP_OK && i < conv->count; i++) {
		const cgtp_message *m = conv->messages[i];
		char head[96];
		char when[32] = "";
		struct tm *tm = localtime(&m->timestamp);

		if (tm)
			strftime(when, sizeof when, "%Y-%m-%d %H:%M", tm);
		snprintf(head, sizeof head, fmt == CGTP_EXPORT_TEXT ? "\n--- %s, %s ---\n\n" : "\n## %s (%s)\n\n",
		         m->role == CGTP_ROLE_USER ? "You" : "Assistant", when);
		err = cgtp_buf_append_str(&md, head);
		if (err == CGTP_OK)
			err = cgtp_buf_append(&md, m->text, m->len);
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(&md, "\n");
	}
	if (err == CGTP_OK)
		err = cgtp_export_text(md.data, md.len, fmt, out);
	cgtp_buf_free(&md);
	return err;
}

cgtp_err cgtp_export_write(const char *path, const char *data, size_t len, int overwrite,
                           char *resolved, size_t cap)
{
	const char *home = getenv("HOME");
	char tmp[4096];
	FILE *fp;
	int n;
	int ok;

	if (!path || !*path)
		return CGTP_ERR_INVALID;
	if (path[0] == '~' && path[1] == '/' && home)
		n = snprintf(resolved, cap, "%s/%s", home, path + 2);
	else
		n = snprintf(resolved, cap, "%s", path);
	if (n < 0 || (size_t)n >= cap || (size_t)n + 16 >= sizeof tmp)
		return CGTP_ERR_INVALID;
	if (!overwrite && (fp = fopen(resolved, "rb")) != NULL) {
		fclose(fp);
		return CGTP_ERR_BUSY;
	}
	snprintf(tmp, sizeof tmp, "%s.cgtp-tmp", resolved);
	fp = fopen(tmp, "wb");
	if (!fp)
		return CGTP_ERR_IO;
	ok = fwrite(data, 1, len, fp) == len;
	ok = fclose(fp) == 0 && ok;
	if (!ok || rename(tmp, resolved) != 0) {
		remove(tmp);
		return CGTP_ERR_IO;
	}
	return CGTP_OK;
}
