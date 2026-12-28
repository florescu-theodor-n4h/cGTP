/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "diff.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CONTEXT 3
/* Beyond this edit distance the changed middle is shown as replaced; the
 * result is still a correct diff, only not the shortest one. */
#define MAX_DISTANCE 1500

struct line {
	const char *s;
	size_t n; /* with its newline, when it has one */
};

struct text {
	struct line *lines;
	size_t count;
};

static cgtp_err split(const char *s, size_t len, struct text *t)
{
	size_t i;
	size_t start = 0;
	size_t n = 0;

	for (i = 0; i < len; i++)
		n += s[i] == '\n';
	t->lines = malloc((n + 1) * sizeof *t->lines);
	t->count = 0;
	if (!t->lines)
		return CGTP_ERR_NOMEM;
	for (i = 0; i < len; i++) {
		if (s[i] == '\n' || i + 1 == len) {
			t->lines[t->count].s = s + start;
			t->lines[t->count++].n = i + 1 - start;
			start = i + 1;
		}
	}
	return CGTP_OK;
}

static int same(const struct line *a, const struct line *b)
{
	return a->n == b->n && memcmp(a->s, b->s, a->n) == 0;
}

/*
 * Myers' greedy shortest edit script. Marks the removed lines of `a` and the
 * added lines of `b`; CGTP_ERR_BUSY when the distance exceeds the limit.
 */
static cgtp_err myers(const struct line *a, long n, const struct line *b, long m,
                      char *removed, char *added)
{
	long max = n + m < MAX_DISTANCE ? n + m : MAX_DISTANCE;
	long *v = calloc((size_t)(2 * max + 3), sizeof *v);
	long **trace = calloc((size_t)(max + 1), sizeof *trace);
	cgtp_err err = v && trace ? CGTP_ERR_BUSY : CGTP_ERR_NOMEM;
	long offset = max + 1;
	long d;
	long x = 0;
	long y = 0;

	for (d = 0; err == CGTP_ERR_BUSY && d <= max; d++) {
		long k;

		/* The frontier before step d, needed to walk back. */
		trace[d] = malloc((size_t)(2 * d + 3) * sizeof **trace);
		if (!trace[d]) {
			err = CGTP_ERR_NOMEM;
			break;
		}
		memcpy(trace[d], v + offset - d - 1, (size_t)(2 * d + 3) * sizeof **trace);
		for (k = -d; k <= d; k += 2) {
			if (k == -d || (k != d && v[offset + k - 1] < v[offset + k + 1]))
				x = v[offset + k + 1];
			else
				x = v[offset + k - 1] + 1;
			y = x - k;
			while (x < n && y < m && same(&a[x], &b[y])) {
				x++;
				y++;
			}
			v[offset + k] = x;
			if (x >= n && y >= m) {
				err = CGTP_OK;
				break;
			}
		}
		if (err == CGTP_OK)
			break;
	}
	if (err == CGTP_OK) {
		x = n;
		y = m;
		for (; d > 0; d--) {
			const long *p = trace[d] + d + 1;
			long k = x - y;
			int down = k == -d || (k != d && p[k - 1] < p[k + 1]);
			long px = down ? p[k + 1] : p[k - 1];
			long py = px - (down ? k + 1 : k - 1);

			if (down)
				added[py] = 1;
			else
				removed[px] = 1;
			x = px;
			y = py;
		}
	}
	for (d = 0; trace && d <= max; d++)
		free(trace[d]);
	free(trace);
	free(v);
	return err;
}

struct op {
	char kind; /* ' ', '-' or '+' */
	const struct line *line;
};

static cgtp_err emit(cgtp_buf *out, const struct op *op)
{
	cgtp_err err = cgtp_buf_append(out, &op->kind, 1);

	if (err == CGTP_OK)
		err = cgtp_buf_append(out, op->line->s, op->line->n);
	if (err == CGTP_OK && op->line->s[op->line->n - 1] != '\n')
		err = cgtp_buf_append_str(out, "\n\\ No newline at end of file\n");
	return err;
}

/* Groups the edit script into hunks with their line numbers. */
static cgtp_err hunks(const char *name, int created, const struct op *ops, size_t n,
                      cgtp_buf *out)
{
	cgtp_err err = CGTP_OK;
	size_t old_line = 0; /* lines of each side before position i */
	size_t new_line = 0;
	size_t i = 0;
	int header = 0;
	char line[96];

	while (err == CGTP_OK && i < n) {
		size_t start;
		size_t end;
		size_t last;
		size_t olds = 0;
		size_t news = 0;
		size_t back;
		size_t k;

		if (ops[i].kind == ' ') {
			old_line++;
			new_line++;
			i++;
			continue;
		}
		start = i > CONTEXT ? i - CONTEXT : 0;
		/* Changes closer than two contexts share a hunk. */
		last = i;
		for (k = i + 1; k < n && k <= last + 2 * CONTEXT + 1; k++) {
			if (ops[k].kind != ' ')
				last = k;
		}
		end = last + CONTEXT + 1 < n ? last + CONTEXT + 1 : n;
		back = i - start;
		for (k = start; k < end; k++) {
			olds += ops[k].kind != '+';
			news += ops[k].kind != '-';
		}
		if (!header) {
			err = cgtp_buf_append_str(out, created ? "--- /dev/null" : "--- a/");
			if (err == CGTP_OK && !created)
				err = cgtp_buf_append_str(out, name);
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(out, "\n+++ b/");
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(out, name);
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(out, "\n");
			header = 1;
		}
		/* An empty side is numbered by the line it follows. */
		snprintf(line, sizeof line, "@@ -%zu,%zu +%zu,%zu @@\n",
		         old_line - back + (olds ? 1 : 0), olds,
		         new_line - back + (news ? 1 : 0), news);
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(out, line);
		for (k = start; err == CGTP_OK && k < end; k++)
			err = emit(out, &ops[k]);
		for (k = i; k < end; k++) {
			old_line += ops[k].kind != '+';
			new_line += ops[k].kind != '-';
		}
		i = end;
	}
	return err;
}

cgtp_err cgtp_diff_unified(const char *name, const char *before, size_t before_len,
                           const char *after, size_t after_len, cgtp_buf *out)
{
	struct text a = { NULL, 0 };
	struct text b = { NULL, 0 };
	char *removed = NULL;
	char *added = NULL;
	struct op *ops = NULL;
	size_t head = 0;
	size_t tail = 0;
	size_t i;
	size_t j;
	size_t n = 0;
	cgtp_err err;

	if (!name || !after || !out)
		return CGTP_ERR_INVALID;
	err = split(before ? before : "", before ? before_len : 0, &a);
	if (err == CGTP_OK)
		err = split(after, after_len, &b);
	if (err != CGTP_OK)
		goto done;
	removed = calloc(a.count + 1, 1);
	added = calloc(b.count + 1, 1);
	ops = malloc((a.count + b.count + 1) * sizeof *ops);
	if (!removed || !added || !ops) {
		err = CGTP_ERR_NOMEM;
		goto done;
	}
	while (head < a.count && head < b.count && same(&a.lines[head], &b.lines[head]))
		head++;
	while (tail < a.count - head && tail < b.count - head &&
	       same(&a.lines[a.count - 1 - tail], &b.lines[b.count - 1 - tail]))
		tail++;
	err = myers(a.lines + head, (long)(a.count - head - tail), b.lines + head,
	            (long)(b.count - head - tail), removed + head, added + head);
	if (err == CGTP_ERR_BUSY) {
		memset(removed + head, 1, a.count - head - tail);
		memset(added + head, 1, b.count - head - tail);
		err = CGTP_OK;
	}
	if (err != CGTP_OK)
		goto done;
	for (i = 0, j = 0; i < a.count || j < b.count;) {
		if (i < a.count && removed[i]) {
			ops[n].kind = '-';
			ops[n++].line = &a.lines[i++];
		} else if (j < b.count && added[j]) {
			ops[n].kind = '+';
			ops[n++].line = &b.lines[j++];
		} else {
			ops[n].kind = ' ';
			ops[n++].line = &a.lines[i++];
			j++;
		}
	}
	err = hunks(name, !before, ops, n, out);

done:
	free(a.lines);
	free(b.lines);
	free(removed);
	free(added);
	free(ops);
	return err;
}
