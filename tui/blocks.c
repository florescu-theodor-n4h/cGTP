/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "blocks.h"

static size_t line_end(const char *text, size_t len, size_t pos)
{
	while (pos < len && text[pos] != '\n')
		pos++;
	return pos;
}

static int blank(const char *s, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++) {
		if (s[i] != ' ' && s[i] != '\t' && s[i] != '\r')
			return 0;
	}
	return 1;
}

/* Length of the fence opening this line, 0 when there is none. */
static size_t fence(const char *s, size_t n, char *mark, size_t *after)
{
	size_t i = 0;
	size_t k = 0;

	while (i < n && s[i] == ' ')
		i++;
	if (i >= n || (s[i] != '`' && s[i] != '~'))
		return 0;
	*mark = s[i];
	while (i + k < n && s[i + k] == *mark)
		k++;
	if (after)
		*after = i + k;
	return k >= 3 ? k : 0;
}

static int closes(const char *s, size_t n, char mark, size_t open)
{
	char got = 0;
	size_t after = 0;
	size_t k = fence(s, n, &got, &after);

	return k >= open && got == mark && blank(s + after, n - after);
}

size_t cgtp_blocks_split(const char *text, size_t len, cgtp_block *out, size_t cap)
{
	size_t pos = 0;
	size_t count = 0;

	while (pos < len) {
		size_t end = line_end(text, len, pos);
		size_t start = pos;
		size_t last = end;
		size_t open;
		char mark = 0;

		if (blank(text + pos, end - pos)) {
			pos = end + 1;
			continue;
		}
		open = fence(text + pos, end - pos, &mark, NULL);
		pos = end + 1;
		while (pos < len) {
			char next_mark = 0;

			end = line_end(text, len, pos);
			if (open) {
				last = end;
				if (closes(text + pos, end - pos, mark, open)) {
					pos = end + 1;
					break;
				}
			} else {
				if (blank(text + pos, end - pos) ||
				    fence(text + pos, end - pos, &next_mark, NULL))
					break;
				last = end;
			}
			pos = end + 1;
		}
		if (count < cap) {
			out[count].off = start;
			out[count].len = last - start;
			out[count].code = open != 0;
		}
		count++;
	}
	return count;
}

void cgtp_block_body(const char *text, const cgtp_block *block, size_t *off, size_t *len)
{
	size_t end = block->off + block->len;
	size_t first;
	size_t last;
	size_t open;
	char mark = 0;

	*off = block->off;
	*len = block->len;
	if (!block->code)
		return;
	first = line_end(text, end, block->off);
	open = fence(text + block->off, first - block->off, &mark, NULL);
	if (first >= end) {
		*len = 0;
		return;
	}
	first++;
	last = end;
	while (last > first && text[last - 1] != '\n')
		last--;
	if (!closes(text + last, end - last, mark, open))
		last = end;
	else if (last > first)
		last--;
	*off = first;
	*len = last - first;
}
