/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Text tools: grep, replace, wc, sort and uniq, cut, diff and comm.
 *
 * Patterns come from the model, so matching is bounded three ways: PCRE2's
 * match, depth and heap limits, and a callout that enforces a time budget
 * for the whole call, since the limits apply to each match anew.
 */
#define PCRE2_CODE_UNIT_WIDTH 8

#include <pcre2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coreutils_internal.h"
#include "diff.h"

#define MATCH_LIMIT 1000000
#define DEPTH_LIMIT 10000
#define HEAP_LIMIT_KIB 20000
#define BUDGET_SECONDS 5
#define SUBJECT_MAX 16384
#define MAX_HITS 200

struct regex {
	pcre2_code *code;
	pcre2_match_context *context;
	pcre2_match_data *data;
	struct cu_call *call;
	clock_t deadline;
	unsigned ticks;
	int literal;
};

int cu_load(struct cu_call *c, const char *rel, char **data, size_t *len, cgtp_err *err)
{
	char why[256] = "";

	*err = CGTP_OK;
	if (!rel) {
		*err = cu_refuse(c, "give a file path", NULL);
		return 0;
	}
	if (cgtp_project_read(c->cu->project, rel, data, len, why, sizeof why) != CGTP_OK) {
		*err = cu_refuse(c, why, NULL);
		return 0;
	}
	return 1;
}

/* ------------------------------------------------------------------ */
/* Regular expressions                                                 */
/* ------------------------------------------------------------------ */

static int budget(pcre2_callout_block *block, void *userdata)
{
	struct regex *re = userdata;

	(void)block;
	if (++re->ticks % 256)
		return 0;
	if (clock() > re->deadline)
		return PCRE2_ERROR_CALLOUT;
	if (re->call->cancelled && re->call->cancelled(re->call->cancel_data))
		return PCRE2_ERROR_CALLOUT;
	return 0;
}

static void regex_free(struct regex *re)
{
	pcre2_match_data_free(re->data);
	pcre2_match_context_free(re->context);
	pcre2_code_free(re->code);
}

/* Returns zero after reporting why the call's pattern cannot be used. */
static int regex_new(struct cu_call *c, struct regex *re, int multiline, cgtp_err *err)
{
	const char *pattern = cu_string(c->in, "pattern");
	uint32_t options = PCRE2_UTF | PCRE2_MATCH_INVALID_UTF | PCRE2_AUTO_CALLOUT;
	PCRE2_UCHAR message[200];
	PCRE2_SIZE offset = 0;
	int code = 0;

	memset(re, 0, sizeof *re);
	*err = CGTP_OK;
	if (!pattern || !*pattern || strlen(pattern) > 2000) {
		*err = cu_refuse(c, "give a pattern of at most 2000 bytes", NULL);
		return 0;
	}
	re->call = c;
	re->literal = cu_flag(c->in, "fixed", 0);
	if (re->literal)
		options |= PCRE2_LITERAL;
	else
		options |= PCRE2_UCP | PCRE2_NEVER_BACKSLASH_C | (multiline ? PCRE2_MULTILINE : 0);
	if (cu_flag(c->in, "ignore_case", 0))
		options |= PCRE2_CASELESS;
	re->code = pcre2_compile((PCRE2_SPTR)pattern, PCRE2_ZERO_TERMINATED, options, &code, &offset,
	                         NULL);
	if (!re->code) {
		pcre2_get_error_message(code, message, sizeof message);
		*c->is_error = 1;
		*err = cu_printf(c->out, "Invalid pattern at offset %zu: %s", (size_t)offset,
		                 (const char *)message);
		return 0;
	}
	re->context = pcre2_match_context_create(NULL);
	re->data = pcre2_match_data_create_from_pattern(re->code, NULL);
	if (!re->context || !re->data) {
		regex_free(re);
		*err = CGTP_ERR_NOMEM;
		return 0;
	}
	pcre2_set_match_limit(re->context, MATCH_LIMIT);
	pcre2_set_depth_limit(re->context, DEPTH_LIMIT);
	pcre2_set_heap_limit(re->context, HEAP_LIMIT_KIB);
	pcre2_set_callout(re->context, budget, re);
	re->deadline = clock() + (clock_t)BUDGET_SECONDS * CLOCKS_PER_SEC;
	return 1;
}

static cgtp_err regex_failed(struct cu_call *c, int rc)
{
	PCRE2_UCHAR message[200];

	if (c->cancelled && c->cancelled(c->cancel_data))
		return CGTP_ERR_CANCELLED;
	if (rc == PCRE2_ERROR_CALLOUT || rc == PCRE2_ERROR_MATCHLIMIT ||
	    rc == PCRE2_ERROR_DEPTHLIMIT || rc == PCRE2_ERROR_HEAPLIMIT)
		return cu_refuse(c, "the pattern is too expensive here; simplify it", NULL);
	pcre2_get_error_message(rc, message, sizeof message);
	return cu_refuse(c, "matching failed", (const char *)message);
}

int cu_replaced(struct cu_call *c, const char *before, size_t len, char **after,
                size_t *after_len, cgtp_err *err)
{
	const char *replacement = cu_string(c->in, "replacement");
	PCRE2_SIZE size = CGTP_PROJECT_FILE_MAX + 1;
	struct regex re;
	int rc;

	*after = NULL;
	if (!replacement) {
		*err = cu_refuse(c, "give a replacement", NULL);
		return 0;
	}
	if (!regex_new(c, &re, 1, err))
		return 0;
	*after = malloc(size);
	if (!*after) {
		regex_free(&re);
		*err = CGTP_ERR_NOMEM;
		return 0;
	}
	rc = pcre2_substitute(re.code, (PCRE2_SPTR)before, len, 0,
	                      PCRE2_SUBSTITUTE_GLOBAL |
	                      (re.literal ? PCRE2_SUBSTITUTE_LITERAL : 0), re.data, re.context,
	                      (PCRE2_SPTR)replacement, PCRE2_ZERO_TERMINATED, (PCRE2_UCHAR *)*after,
	                      &size);
	if (rc < 0) {
		*err = rc == PCRE2_ERROR_NOMEMORY ?
		       cu_refuse(c, "the result is larger than 256 KiB", NULL) : regex_failed(c, rc);
		free(*after);
		*after = NULL;
	}
	*after_len = rc < 0 ? 0 : (size_t)size;
	regex_free(&re);
	return rc >= 0;
}

static cgtp_err replace_preview(struct cu_call *c)
{
	const cgtp_json *paths = cgtp_json_get(c->in, "paths");
	size_t count = cgtp_json_size(paths);
	size_t i;
	cgtp_err err = CGTP_OK;

	if (!count || count > 20)
		return cu_refuse(c, "give 1 to 20 paths", NULL);
	for (i = 0; err == CGTP_OK && !*c->is_error && i < count; i++) {
		const char *rel = cgtp_json_string(cgtp_json_at(paths, i), NULL);
		char *before = NULL;
		char *after = NULL;
		size_t len = 0;
		size_t after_len = 0;

		if (cu_load(c, rel, &before, &len, &err) &&
		    cu_replaced(c, before, len, &after, &after_len, &err))
			err = cgtp_diff_unified(rel, before, len, after, after_len, c->out);
		free(before);
		free(after);
	}
	if (err == CGTP_OK && !c->out->len)
		err = cgtp_buf_append_str(c->out, "(no change)");
	return err;
}

/* ------------------------------------------------------------------ */
/* grep                                                                */
/* ------------------------------------------------------------------ */

struct grep {
	struct cu_call *call;
	struct regex re;
	long context;
	int invert, files_only, count, only;
	size_t hits;
	size_t skipped;
	int full;
};

struct line {
	const char *s;
	size_t n;
};

/* Splits into lines without their newlines; NULL when out of memory. */
static struct line *split(const char *data, size_t len, size_t *count)
{
	size_t n = 1;
	size_t pos = 0;
	size_t i;
	struct line *lines;

	for (i = 0; i < len; i++)
		n += data[i] == '\n';
	lines = malloc(n * sizeof *lines);
	*count = 0;
	while (lines && pos < len) {
		const char *nl = memchr(data + pos, '\n', len - pos);
		size_t size = nl ? (size_t)(nl - data) - pos : len - pos;

		lines[*count].s = data + pos;
		lines[(*count)++].n = size;
		pos += size + 1;
	}
	return lines;
}

static cgtp_err show(cgtp_buf *out, const char *path, size_t number, char sep, const char *s,
                     size_t n)
{
	cgtp_err err = cu_printf(out, "%s%c%zu%c ", path, sep, number, sep);

	if (err == CGTP_OK)
		err = cgtp_buf_append(out, s, n > 300 ? 300 : n);
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, "\n");
	return err;
}

static cgtp_err grep_file(struct grep *g, const char *path, const char *data, size_t len)
{
	struct cu_call *c = g->call;
	struct line *lines;
	size_t count = 0;
	size_t matched = 0;
	size_t shown = 0; /* lines already printed */
	size_t after = 0; /* context still owed up to this line */
	size_t i;
	cgtp_err err = CGTP_OK;

	lines = split(data, len, &count);
	if (!lines)
		return CGTP_ERR_NOMEM;
	for (i = 0; err == CGTP_OK && !*c->is_error && i < count && !g->full; i++) {
		size_t n = lines[i].n > SUBJECT_MAX ? SUBJECT_MAX : lines[i].n;
		int rc = pcre2_match(g->re.code, (PCRE2_SPTR)lines[i].s, n, 0, 0, g->re.data,
		                     g->re.context);
		int hit;
		size_t k;

		if (rc < 0 && rc != PCRE2_ERROR_NOMATCH) {
			err = regex_failed(c, rc);
			break;
		}
		hit = (rc >= 0) != g->invert;
		if (!hit) {
			if (i < after) {
				err = show(c->out, path, i + 1, '-', lines[i].s, lines[i].n);
				shown = i + 1;
			}
			continue;
		}
		matched++;
		if (g->files_only) {
			err = cu_printf(c->out, "%s\n", path);
			g->hits++;
			break;
		}
		if (g->count)
			continue;
		if (g->only && !g->invert) {
			while (err == CGTP_OK && rc >= 0 && g->hits < MAX_HITS) {
				PCRE2_SIZE *v = pcre2_get_ovector_pointer(g->re.data);
				size_t start = v[0];
				size_t end = v[1];

				if (end <= start)
					break;
				err = show(c->out, path, i + 1, ':', lines[i].s + start, end - start);
				g->hits++;
				rc = pcre2_match(g->re.code, (PCRE2_SPTR)lines[i].s, n, end, 0, g->re.data,
				                 g->re.context);
			}
			if (rc < 0 && rc != PCRE2_ERROR_NOMATCH)
				err = regex_failed(c, rc);
		} else {
			k = i > (size_t)g->context ? i - (size_t)g->context : 0;
			for (k = k < shown ? shown : k; err == CGTP_OK && k < i; k++)
				err = show(c->out, path, k + 1, '-', lines[k].s, lines[k].n);
			if (err == CGTP_OK)
				err = show(c->out, path, i + 1, ':', lines[i].s, lines[i].n);
			shown = i + 1;
			after = i + 1 + (size_t)g->context;
			g->hits++;
		}
		g->full = g->hits >= MAX_HITS || c->out->len >= CU_OUTPUT_LIMIT;
	}
	if (err == CGTP_OK && g->count && matched) {
		err = cu_printf(c->out, "%s:%zu\n", path, matched);
		g->hits++;
	}
	g->full = g->full || c->out->len >= CU_OUTPUT_LIMIT;
	free(lines);
	return err;
}

/* One file of a search; unreadable and binary ones are only counted. */
static cgtp_err grep_path(struct grep *g, const char *path)
{
	struct cu_call *c = g->call;
	char why[256];
	char *data = NULL;
	size_t len = 0;
	cgtp_err err;

	if (cgtp_project_read(c->cu->project, path, &data, &len, why, sizeof why) != CGTP_OK) {
		g->skipped++;
		return CGTP_OK;
	}
	err = grep_file(g, path, data, len);
	free(data);
	if (err == CGTP_OK && c->cancelled && c->cancelled(c->cancel_data))
		err = CGTP_ERR_CANCELLED;
	return err;
}

static cgtp_err grep(struct cu_call *c)
{
	const char *path = cu_string(c->in, "path");
	const char *glob = cu_string(c->in, "name");
	const char *expr[6];
	char full[CGTP_PROJECT_PATH_MAX];
	struct cu_walk w;
	struct grep g;
	int truncated = 0;
	size_t i;
	size_t n = 0;
	cgtp_err err;

	memset(&g, 0, sizeof g);
	g.call = c;
	g.context = cu_number(c->in, "context", 0, 0, 10);
	g.invert = cu_flag(c->in, "invert", 0);
	g.files_only = cu_flag(c->in, "files_only", 0);
	g.count = cu_flag(c->in, "count", 0);
	g.only = cu_flag(c->in, "only_matching", 0);
	if (!regex_new(c, &g.re, 0, &err))
		return err;
	if (path && cu_file(c->cu, path, full, sizeof full)) {
		err = grep_path(&g, path);
		if (err == CGTP_OK && g.skipped)
			err = cu_refuse(c, "not a readable text file (at most 256 KiB)", path);
	} else {
		expr[n++] = "-type";
		expr[n++] = "f";
		if (glob && *glob) {
			expr[n++] = "-name";
			expr[n++] = glob;
		}
		expr[n] = NULL;
		err = cu_walk(c, path, 64, expr, &w);
		if (err == CGTP_ERR_NOT_FOUND)
			err = cu_refuse(c, "no such project file or directory", path);
		else if (err == CGTP_ERR_UNSUPPORTED || err == CGTP_ERR_IO)
			err = cu_refuse(c, "the directory cannot be listed", path);
		truncated = w.truncated;
		for (i = 0; err == CGTP_OK && !*c->is_error && !g.full && i < w.count; i++) {
			char name[CGTP_PROJECT_PATH_MAX];

			if (cu_entry_name(&w, &w.entries[i], name, sizeof name))
				err = grep_path(&g, name);
		}
		cu_walk_free(&w);
	}
	if (err == CGTP_OK && !*c->is_error) {
		if (!g.hits)
			err = cgtp_buf_append_str(c->out, "(no match)\n");
		if (err == CGTP_OK && g.skipped)
			err = cu_printf(c->out, "[%zu binary or large files skipped]\n", g.skipped);
		if (err == CGTP_OK && (g.full || truncated))
			err = cgtp_buf_append_str(c->out, "[cut off; narrow the search]");
	}
	regex_free(&g.re);
	return err;
}

/* ------------------------------------------------------------------ */
/* wc, sort, cut, diff, comm                                           */
/* ------------------------------------------------------------------ */

static cgtp_err wc(struct cu_call *c)
{
	const cgtp_json *paths = cgtp_json_get(c->in, "paths");
	size_t count = cgtp_json_size(paths);
	size_t total[3] = { 0, 0, 0 };
	size_t i;
	cgtp_err err = CGTP_OK;

	if (!count || count > 20)
		return cu_refuse(c, "give 1 to 20 paths", NULL);
	err = cgtp_buf_append_str(c->out, "   lines    words    bytes\n");
	for (i = 0; err == CGTP_OK && i < count; i++) {
		const char *rel = cgtp_json_string(cgtp_json_at(paths, i), NULL);
		char *data = NULL;
		size_t len = 0;
		size_t lines = 0;
		size_t words = 0;
		size_t k;
		int in_word = 0;

		if (!cu_load(c, rel, &data, &len, &err))
			continue;
		for (k = 0; k < len; k++) {
			int space = data[k] && strchr(" \t\r\n\v\f", data[k]);

			lines += data[k] == '\n';
			words += !space && !in_word;
			in_word = !space;
		}
		err = cu_printf(c->out, "%8zu %8zu %8zu %s\n", lines, words, len, rel);
		total[0] += lines;
		total[1] += words;
		total[2] += len;
		free(data);
	}
	if (err == CGTP_OK && count > 1)
		err = cu_printf(c->out, "%8zu %8zu %8zu total\n", total[0], total[1], total[2]);
	return err;
}

struct record {
	struct line line;
	const char *key;
	size_t key_len;
	double number;
	size_t index;
};

static int numeric_order;

static int compare_lines(const struct line *a, const struct line *b)
{
	int r = memcmp(a->s, b->s, a->n < b->n ? a->n : b->n);

	return r ? r : a->n < b->n ? -1 : a->n > b->n;
}

static int compare_records(const void *a, const void *b)
{
	const struct record *x = a;
	const struct record *y = b;
	struct line p;
	struct line q;
	int r = 0;

	if (numeric_order) {
		r = x->number < y->number ? -1 : x->number > y->number;
	} else {
		p.s = x->key;
		p.n = x->key_len;
		q.s = y->key;
		q.n = y->key_len;
		r = compare_lines(&p, &q);
	}
	/* The whole line breaks ties, so equal lines end up together. */
	return r ? r : compare_lines(&x->line, &y->line);
}

/* Fields are split at the delimiter, or at runs of blanks without one. */
static void field_of(const struct line *line, const char *delimiter, long field, const char **key,
                     size_t *len)
{
	const char *s = line->s;
	const char *end = s + line->n;
	size_t d = delimiter ? strlen(delimiter) : 0;
	long i;

	for (i = 1; ; i++) {
		const char *p = s;

		if (!d) {
			while (p < end && (*p == ' ' || *p == '\t'))
				p++;
			s = p;
			while (p < end && *p != ' ' && *p != '\t')
				p++;
		} else {
			while (p < end && !((size_t)(end - p) >= d && memcmp(p, delimiter, d) == 0))
				p++;
		}
		if (i == field) {
			*key = s;
			*len = (size_t)(p - s);
			return;
		}
		if (p >= end) {
			*key = end;
			*len = 0;
			return;
		}
		s = p + d;
	}
}

static cgtp_err sort(struct cu_call *c)
{
	const char *delimiter = cu_string(c->in, "delimiter");
	long field = cu_number(c->in, "field", 0, 0, 1000);
	int unique = cu_flag(c->in, "unique", 0);
	int counted = cu_flag(c->in, "count", 0);
	int adjacent = cu_flag(c->in, "adjacent", 0);
	int reverse = cu_flag(c->in, "reverse", 0);
	struct record *r = NULL;
	struct line *lines;
	char *data = NULL;
	size_t len = 0;
	size_t n = 0;
	size_t i;
	cgtp_err err;

	if (!cu_load(c, cu_string(c->in, "path"), &data, &len, &err))
		return err;
	lines = split(data, len, &n);
	r = malloc((n + 1) * sizeof *r);
	if (!lines || !r) {
		err = CGTP_ERR_NOMEM;
		goto done;
	}
	for (i = 0; i < n; i++) {
		r[i].line = lines[i];
		r[i].index = i;
		r[i].key = lines[i].s;
		r[i].key_len = lines[i].n;
		if (field)
			field_of(&lines[i], delimiter && *delimiter ? delimiter : NULL, field, &r[i].key,
			         &r[i].key_len);
		/* strtod() would skip a blank line's newline and read the next. */
		{
			const char *p = r[i].key;
			const char *end = p + r[i].key_len;

			while (p < end && (*p == ' ' || *p == '\t' || *p == '\r'))
				p++;
			r[i].number = p < end ? strtod(p, NULL) : 0;
		}
		if (r[i].number != r[i].number)
			r[i].number = 0;
	}
	if (!adjacent && n) {
		numeric_order = cu_flag(c->in, "numeric", 0);
		qsort(r, n, sizeof *r, compare_records);
	}
	for (i = 0; err == CGTP_OK && i < n && c->out->len < CU_OUTPUT_LIMIT;) {
		size_t at = reverse && !adjacent ? n - 1 - i : i;
		size_t same = 1;

		while ((unique || counted || adjacent) && i + same < n &&
		       compare_lines(&r[at].line,
		                     &r[reverse && !adjacent ? at - same : at + same].line) == 0)
			same++;
		if (counted)
			err = cu_printf(c->out, "%7zu ", same);
		if (err == CGTP_OK)
			err = cgtp_buf_append(c->out, r[at].line.s,
			                      r[at].line.n < CU_OUTPUT_LIMIT ? r[at].line.n :
			                      CU_OUTPUT_LIMIT);
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(c->out, "\n");
		i += same;
	}
	if (err == CGTP_OK && i < n)
		err = cgtp_buf_append_str(c->out, "[cut off]");
	else if (err == CGTP_OK && !n)
		err = cgtp_buf_append_str(c->out, "(empty file)");
done:
	free(r);
	free(lines);
	free(data);
	return err;
}

/* Non-zero when `field` is in a list such as "1,3-5,7-". */
static int selected(const char *list, long field)
{
	while (*list) {
		char *end;
		long low = strtol(list, &end, 10);
		long high = low;

		if (*end == '-') {
			const char *p = end + 1;

			high = strtol(p, &end, 10);
			if (end == p)
				high = 1000000;
		}
		if (field >= low && field <= high)
			return 1;
		list = end + (*end == ',');
		if (end == list && *end)
			break;
	}
	return 0;
}

static int field_list_ok(const char *s)
{
	if (!s || *s < '1' || *s > '9')
		return 0;
	while (*s) {
		size_t n = strspn(s, "0123456789");

		if (!n || *s == '0')
			return 0;
		s += n;
		if (*s == '-') {
			s++;
			s += strspn(s, "0123456789");
		}
		if (*s == ',' && s[1])
			s++;
		else if (*s)
			return 0;
	}
	return 1;
}

static cgtp_err cut(struct cu_call *c)
{
	const char *delimiter = cu_string(c->in, "delimiter");
	const char *fields = cu_string(c->in, "fields");
	long from = cu_number(c->in, "from", 1, 1, 1000000000);
	long want = cu_number(c->in, "lines", 500, 1, 5000);
	struct line *lines;
	char *data = NULL;
	size_t len = 0;
	size_t n = 0;
	size_t i;
	cgtp_err err;

	if (!delimiter || !*delimiter)
		delimiter = "\t";
	if (!field_list_ok(fields))
		return cu_refuse(c, "fields must be a list such as 1,3-5", NULL);
	if (!cu_load(c, cu_string(c->in, "path"), &data, &len, &err))
		return err;
	lines = split(data, len, &n);
	if (!lines)
		err = CGTP_ERR_NOMEM;
	for (i = (size_t)from - 1; err == CGTP_OK && i < n && i < (size_t)(from - 1 + want) &&
	     c->out->len < CU_OUTPUT_LIMIT; i++) {
		const char *s = lines[i].s;
		const char *end = s + lines[i].n;
		size_t d = strlen(delimiter);
		long field = 1;
		int printed = 0;

		while (err == CGTP_OK && c->out->len < CU_OUTPUT_LIMIT) {
			const char *p = s;

			while (p < end && !((size_t)(end - p) >= d && memcmp(p, delimiter, d) == 0))
				p++;
			if (selected(fields, field)) {
				if (printed++)
					err = cgtp_buf_append_str(c->out, delimiter);
				if (err == CGTP_OK)
					err = cgtp_buf_append(c->out, s, (size_t)(p - s) < CU_OUTPUT_LIMIT ?
					                      (size_t)(p - s) : CU_OUTPUT_LIMIT);
			}
			if (p >= end)
				break;
			s = p + d;
			field++;
		}
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(c->out, "\n");
	}
	if (err == CGTP_OK && !c->out->len)
		err = cgtp_buf_append_str(c->out, "(no lines there)");
	else if (err == CGTP_OK && i < n)
		err = cu_printf(c->out, "[stopped before line %zu of %zu]", i + 1, n);
	free(lines);
	free(data);
	return err;
}

static cgtp_err diff(struct cu_call *c)
{
	const char *a = cu_string(c->in, "a");
	const char *b = cu_string(c->in, "b");
	char *before = NULL;
	char *after = NULL;
	size_t before_len = 0;
	size_t after_len = 0;
	cgtp_err err;

	if (cu_load(c, a, &before, &before_len, &err) && cu_load(c, b, &after, &after_len, &err)) {
		err = cgtp_diff_unified(b, before, before_len, after, after_len, c->out);
		if (err == CGTP_OK && !c->out->len)
			err = cgtp_buf_append_str(c->out, "(the files are identical)");
	}
	free(before);
	free(after);
	return err;
}

static int by_line(const void *a, const void *b)
{
	return compare_lines(a, b);
}

/* 'a': only in the first, 'b': only in the second, '=': in both. */
static cgtp_err comm_section(struct cu_call *c, const struct line *a, size_t n,
                             const struct line *b, size_t m, int which, size_t *count)
{
	size_t i = 0;
	size_t j = 0;
	cgtp_err err = CGTP_OK;

	*count = 0;
	while (err == CGTP_OK && (i < n || j < m)) {
		int r = i == n ? 1 : j == m ? -1 : compare_lines(&a[i], &b[j]);
		const struct line *line = r <= 0 ? &a[i] : &b[j];
		int side = r < 0 ? 'a' : r > 0 ? 'b' : '=';

		i += r <= 0;
		j += r >= 0;
		if (side != which)
			continue;
		(*count)++;
		if (c->out->len < CU_OUTPUT_LIMIT) {
			err = cgtp_buf_append_str(c->out, "  ");
			if (err == CGTP_OK)
				err = cgtp_buf_append(c->out, line->s,
				                      line->n < 300 ? line->n : 300);
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(c->out, "\n");
		}
	}
	return err;
}

static cgtp_err comm(struct cu_call *c)
{
	const char *a = cu_string(c->in, "a");
	const char *b = cu_string(c->in, "b");
	int common = cu_flag(c->in, "show_common", 0);
	struct line *x = NULL;
	struct line *y = NULL;
	char *first = NULL;
	char *second = NULL;
	size_t first_len = 0;
	size_t second_len = 0;
	size_t n = 0;
	size_t m = 0;
	size_t count = 0;
	int which;
	cgtp_err err;

	if (!cu_load(c, a, &first, &first_len, &err) || !cu_load(c, b, &second, &second_len, &err))
		goto done;
	x = split(first, first_len, &n);
	y = split(second, second_len, &m);
	if (!x || !y) {
		err = CGTP_ERR_NOMEM;
		goto done;
	}
	qsort(x, n, sizeof *x, by_line);
	qsort(y, m, sizeof *y, by_line);
	for (which = 0; err == CGTP_OK && which < 3; which++) {
		if (which == 2 && !common)
			break;
		err = cu_printf(c->out, "%s%s:\n", which == 2 ? "in both" : "only in ",
		                which == 0 ? a : which == 1 ? b : "");
		if (err == CGTP_OK)
			err = comm_section(c, x, n, y, m, "ab="[which], &count);
		if (err == CGTP_OK)
			err = cu_printf(c->out, "(%zu lines)\n", count);
	}
done:
	free(x);
	free(y);
	free(first);
	free(second);
	return err;
}

cgtp_err cu_text_tool(struct cu_call *c, const char *name, int *handled)
{
	*handled = 1;
	if (strcmp(name, "text_grep") == 0)
		return grep(c);
	if (strcmp(name, "text_wc") == 0)
		return wc(c);
	if (strcmp(name, "text_sort") == 0)
		return sort(c);
	if (strcmp(name, "text_cut") == 0)
		return cut(c);
	if (strcmp(name, "text_diff") == 0)
		return diff(c);
	if (strcmp(name, "text_comm") == 0)
		return comm(c);
	if (strcmp(name, "text_replace_preview") == 0)
		return replace_preview(c);
	*handled = 0;
	return CGTP_OK;
}
