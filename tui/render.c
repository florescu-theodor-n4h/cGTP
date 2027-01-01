/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "render.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <prettyprint.h>

#include "highlight.h"
#include "text.h"

#define MAX_QUOTE_DEPTH 8
#define MAX_COLS 12

enum { RUN_BOLD = 1, RUN_ITALIC = 2 };
enum { K_NONE, K_PARA, K_HEADING, K_LIST, K_CODE, K_TABLE, K_RULE, K_QUOTE };

struct ctx {
	cgtp_rendered *r;
	cgtp_err err;
	int width;
	size_t line_first;
	int last_kind;
};

struct prefix {
	int quote;
	char first[48];
	char cont[48];
};

struct run {
	const char *s;
	size_t len;
	uint8_t style;
};

struct runvec {
	struct run *v;
	size_t n, cap;
};

struct atom {
	const char *s;
	size_t len;
	size_t cols;
	uint8_t style;
};

struct sbuf {
	char *p;
	size_t n, cap;
};

struct line_slice {
	const char *s;
	size_t n;
};

/* ------------------------------------------------------------------ */
/* Container management                                               */
/* ------------------------------------------------------------------ */

void cgtp_rendered_init(cgtp_rendered *r)
{
	memset(r, 0, sizeof *r);
}

static void free_blocks(cgtp_rendered *r)
{
	size_t i;

	for (i = 0; i < r->nblocks; i++) {
		free(r->blocks[i].lang);
		free(r->blocks[i].code);
	}
	r->nblocks = 0;
}

void cgtp_rendered_reset(cgtp_rendered *r)
{
	r->text_len = 0;
	r->nspans = 0;
	r->nlines = 0;
	free_blocks(r);
}

void cgtp_rendered_free(cgtp_rendered *r)
{
	free_blocks(r);
	free(r->text);
	free(r->spans);
	free(r->lines);
	free(r->blocks);
	memset(r, 0, sizeof *r);
}

static int grow(void **ptr, size_t *cap, size_t need, size_t elem)
{
	size_t ncap;
	void *np;

	if (need <= *cap)
		return 0;
	ncap = *cap ? *cap : 16;
	while (ncap < need)
		ncap *= 2;
	np = realloc(*ptr, ncap * elem);
	if (!np)
		return -1;
	*ptr = np;
	*cap = ncap;
	return 0;
}

static void add_span(struct ctx *c, cgtp_style style, const char *s, size_t len)
{
	cgtp_rendered *r = c->r;

	if (c->err != CGTP_OK || len == 0)
		return;
	if (grow((void **)&r->text, &r->text_cap, r->text_len + len + 1, 1) ||
	    grow((void **)&r->spans, &r->spans_cap, r->nspans + 1, sizeof *r->spans)) {
		c->err = CGTP_ERR_NOMEM;
		return;
	}
	memcpy(r->text + r->text_len, s, len);
	r->spans[r->nspans].off = (uint32_t)r->text_len;
	r->spans[r->nspans].len = (uint32_t)len;
	r->spans[r->nspans].style = (uint8_t)style;
	r->nspans++;
	r->text_len += len;
}

static void end_line(struct ctx *c, cgtp_style fill)
{
	cgtp_rendered *r = c->r;

	if (c->err != CGTP_OK)
		return;
	if (grow((void **)&r->lines, &r->lines_cap, r->nlines + 1, sizeof *r->lines)) {
		c->err = CGTP_ERR_NOMEM;
		return;
	}
	r->lines[r->nlines].first = (uint32_t)c->line_first;
	r->lines[r->nlines].count = (uint32_t)(r->nspans - c->line_first);
	r->lines[r->nlines].fill = (uint8_t)fill;
	r->nlines++;
	c->line_first = r->nspans;
}

static int sb_append(struct sbuf *b, const char *s, size_t n)
{
	if (grow((void **)&b->p, &b->cap, b->n + n + 1, 1))
		return -1;
	memcpy(b->p + b->n, s, n);
	b->n += n;
	b->p[b->n] = '\0';
	return 0;
}

static int rv_push(struct runvec *v, cgtp_style style, const char *s, size_t len)
{
	if (len == 0)
		return 0;
	if (grow((void **)&v->v, &v->cap, v->n + 1, sizeof *v->v))
		return -1;
	v->v[v->n].s = s;
	v->v[v->n].len = len;
	v->v[v->n].style = (uint8_t)style;
	v->n++;
	return 0;
}

/* ------------------------------------------------------------------ */
/* Prefixes (blockquote bars, list bullets)                           */
/* ------------------------------------------------------------------ */

static size_t prefix_cols(const struct prefix *p)
{
	return (size_t)p->quote * 2 + cgtp_text_width(p->first, strlen(p->first));
}

static void emit_prefix(struct ctx *c, const struct prefix *p, int first)
{
	const char *lead = first ? p->first : p->cont;
	int i;

	for (i = 0; i < p->quote; i++)
		add_span(c, CGTP_ST_QUOTE, "\xE2\x94\x82 ", 4);
	if (*lead)
		add_span(c, first && strcmp(p->first, p->cont) != 0 ? CGTP_ST_BULLET : CGTP_ST_TEXT,
		         lead, strlen(lead));
}

static void emit_blank(struct ctx *c, const struct prefix *p)
{
	int i;

	for (i = 0; i < p->quote; i++)
		add_span(c, CGTP_ST_QUOTE, "\xE2\x94\x82", 3);
	end_line(c, CGTP_ST_TEXT);
}

static void block_gap(struct ctx *c, const struct prefix *p, int kind)
{
	if (c->r->nlines > 0 && c->last_kind != K_NONE &&
	    !(kind == K_LIST && c->last_kind == K_LIST))
		emit_blank(c, p);
	c->last_kind = kind;
}

/* ------------------------------------------------------------------ */
/* Inline Markdown                                                    */
/* ------------------------------------------------------------------ */

static cgtp_style style_for(cgtp_style base, unsigned flags)
{
	if (base != CGTP_ST_TEXT)
		return base;
	if ((flags & RUN_BOLD) && (flags & RUN_ITALIC))
		return CGTP_ST_BOLDITALIC;
	if (flags & RUN_BOLD)
		return CGTP_ST_BOLD;
	if (flags & RUN_ITALIC)
		return CGTP_ST_ITALIC;
	return CGTP_ST_TEXT;
}

static int is_space(char ch)
{
	return ch == ' ' || ch == '\t' || ch == '\n';
}

static size_t marker_run(const char *t, size_t n, size_t i, char ch)
{
	size_t k = 0;

	while (i + k < n && t[i + k] == ch)
		k++;
	return k;
}

static int inline_parse(struct runvec *v, const char *t, size_t n, cgtp_style base,
                        unsigned flags, int depth);

static size_t find_closer(const char *t, size_t n, size_t from, char ch, size_t k)
{
	size_t j = from;

	while (j < n) {
		if (t[j] == '\\') {
			j += 2;
			continue;
		}
		if (t[j] == ch) {
			size_t run = marker_run(t, n, j, ch);

			if (run == k && j > from && !is_space(t[j - 1]) &&
			    (ch == '*' || j + k >= n || !isalnum((unsigned char)t[j + k])))
				return j;
			j += run;
			continue;
		}
		j++;
	}
	return (size_t)-1;
}

static int inline_parse(struct runvec *v, const char *t, size_t n, cgtp_style base,
                        unsigned flags, int depth)
{
	size_t i = 0;
	size_t lit = 0;

#define FLUSH(upto) \
	do { \
		if ((upto) > lit && rv_push(v, style_for(base, flags), t + lit, (upto) - lit)) \
			return -1; \
	} while (0)

	if (depth > 8)
		return rv_push(v, style_for(base, flags), t, n);

	while (i < n) {
		char ch = t[i];

		if (ch == '\\' && i + 1 < n && ispunct((unsigned char)t[i + 1])) {
			FLUSH(i);
			if (rv_push(v, style_for(base, flags), t + i + 1, 1))
				return -1;
			i += 2;
			lit = i;
			continue;
		}

		if (ch == '`') {
			size_t k = marker_run(t, n, i, '`');
			size_t j = i + k;
			size_t close = (size_t)-1;

			while (j < n) {
				if (t[j] == '`') {
					size_t run = marker_run(t, n, j, '`');

					if (run == k) {
						close = j;
						break;
					}
					j += run;
				} else {
					j++;
				}
			}
			if (close != (size_t)-1) {
				const char *s = t + i + k;
				size_t len = close - (i + k);

				FLUSH(i);
				if (len >= 2 && s[0] == ' ' && s[len - 1] == ' ') {
					s++;
					len -= 2;
				}
				if (rv_push(v, CGTP_ST_CODE, s, len))
					return -1;
				i = close + k;
				lit = i;
				continue;
			}
			i += k;
			continue;
		}

		if (ch == '*' || ch == '_') {
			size_t k = marker_run(t, n, i, ch);
			char prev = i > 0 ? t[i - 1] : ' ';
			char next = i + k < n ? t[i + k] : ' ';

			if (k > 3 || is_space(next) || (ch == '_' && isalnum((unsigned char)prev))) {
				i += k;
				continue;
			}
			{
				size_t close = find_closer(t, n, i + k, ch, k);

				if (close != (size_t)-1) {
					unsigned add = k == 1 ? RUN_ITALIC : k == 2 ? RUN_BOLD : (RUN_BOLD | RUN_ITALIC);

					FLUSH(i);
					if (inline_parse(v, t + i + k, close - (i + k), base, flags | add, depth + 1))
						return -1;
					i = close + k;
					lit = i;
					continue;
				}
			}
			i += k;
			continue;
		}

		if (ch == '[') {
			size_t j = i + 1;
			size_t close = (size_t)-1;

			while (j < n && t[j] != '\n') {
				if (t[j] == ']') {
					close = j;
					break;
				}
				j++;
			}
			if (close != (size_t)-1 && close + 1 < n && t[close + 1] == '(') {
				size_t paren = close + 2;

				while (paren < n && t[paren] != ')' && t[paren] != '\n')
					paren++;
				if (paren < n && t[paren] == ')') {
					FLUSH(i);
					if (inline_parse(v, t + i + 1, close - (i + 1), CGTP_ST_LINK, 0, depth + 1) ||
					    rv_push(v, CGTP_ST_TEXT, " ", 1) ||
					    rv_push(v, CGTP_ST_URL, t + close + 1, paren - close))
						return -1;
					i = paren + 1;
					lit = i;
					continue;
				}
			}
			i++;
			continue;
		}

		if (ch == 'h' && (i == 0 || !isalnum((unsigned char)t[i - 1])) &&
		    ((i + 7 <= n && memcmp(t + i, "http://", 7) == 0) ||
		     (i + 8 <= n && memcmp(t + i, "https://", 8) == 0))) {
			size_t j = i;

			while (j < n && !is_space(t[j]) && t[j] != '<' && t[j] != '>')
				j++;
			while (j > i && strchr(".,;:!?)", t[j - 1]))
				j--;
			if (j > i + 8) {
				FLUSH(i);
				if (rv_push(v, CGTP_ST_LINK, t + i, j - i))
					return -1;
				i = j;
				lit = i;
				continue;
			}
		}
		i++;
	}
	FLUSH(n);
#undef FLUSH
	return 0;
}

/* ------------------------------------------------------------------ */
/* Paragraph layout through the prettyprint library                   */
/* ------------------------------------------------------------------ */

struct wstate {
	struct ctx *c;
	const struct prefix *pfx;
	const struct atom *atoms;
	const size_t *wfirst;
	const size_t *wend;
	size_t nwords;
	uintptr_t pad_lo, pad_hi;
	size_t wi, atom_idx, byte_off, cols_done, target;
	int line_open, has_content, pending_space, first_line;
};

static void wconsume(struct wstate *w, size_t ncols)
{
	w->target += ncols;
	while (w->wi < w->nwords && w->atom_idx < w->wend[w->wi]) {
		const struct atom *a = &w->atoms[w->atom_idx];
		size_t start = w->byte_off;

		while (w->byte_off < a->len) {
			uint32_t cp;
			size_t n = cgtp_utf8_decode(a->s + w->byte_off, a->len - w->byte_off, &cp);
			int cw = cgtp_wcwidth(cp);

			if (cw != 0 && w->cols_done >= w->target)
				break;
			w->cols_done += (size_t)cw;
			w->byte_off += n;
		}
		if (w->byte_off > start)
			add_span(w->c, (cgtp_style)a->style, a->s + start, w->byte_off - start);
		if (w->byte_off >= a->len) {
			w->atom_idx++;
			w->byte_off = 0;
		} else {
			break;
		}
	}
	if (w->wi < w->nwords && w->atom_idx >= w->wend[w->wi]) {
		w->wi++;
		w->cols_done = 0;
		w->target = 0;
		if (w->wi < w->nwords)
			w->atom_idx = w->wfirst[w->wi];
	}
}

static void pp_write(void *data, const char *text, size_t length)
{
	struct wstate *w = data;
	uintptr_t p = (uintptr_t)text;

	if (w->c->err != CGTP_OK)
		return;
	if (p >= w->pad_lo && p < w->pad_hi) {
		if (length == 0)
			return;
		if (!w->line_open) {
			emit_prefix(w->c, w->pfx, w->first_line);
			w->line_open = 1;
			w->has_content = 0;
		}
		if (w->pending_space && w->has_content)
			add_span(w->c, CGTP_ST_TEXT, " ", 1);
		w->pending_space = 0;
		wconsume(w, length);
		w->has_content = 1;
	} else if (length >= 1 && text[0] == '\n') {
		if (w->line_open) {
			end_line(w->c, CGTP_ST_TEXT);
			w->line_open = 0;
			w->first_line = 0;
		}
		w->pending_space = 0;
	} else if (length == 1 && text[0] == ' ') {
		w->pending_space = 1;
	}
}

struct docs {
	pp_doc_text *words;
	pp_doc_append *nodes;
	size_t next_node;
};

static const pp_doc *build_tree(struct docs *d, size_t lo, size_t hi)
{
	size_t mid;
	const pp_doc *left;
	const pp_doc *right;
	pp_doc_append *sep;
	pp_doc_append *join;

	if (hi - lo == 1)
		return (const pp_doc *)&d->words[lo];
	mid = lo + (hi - lo) / 2;
	left = build_tree(d, lo, mid);
	right = build_tree(d, mid, hi);
	sep = &d->nodes[d->next_node++];
	join = &d->nodes[d->next_node++];
	_pp_append(sep, pp_softbreak(), right);
	_pp_append(join, left, (const pp_doc *)sep);
	return (const pp_doc *)join;
}

static void layout_atoms(struct ctx *c, const struct prefix *pfx, const struct atom *atoms,
                         size_t natoms, const unsigned char *space_before)
{
	size_t *wfirst = NULL;
	size_t *wend = NULL;
	size_t *wcols = NULL;
	size_t nwords = 0;
	size_t maxcols = 1;
	size_t i;
	char *pad = NULL;
	struct docs docs = { NULL, NULL, 0 };
	struct wstate w;
	pp_settings settings;
	pp_writer writer;
	size_t avail;
	const pp_doc *root;

	if (natoms == 0)
		return;
	wfirst = malloc(natoms * sizeof *wfirst);
	wend = malloc(natoms * sizeof *wend);
	wcols = malloc(natoms * sizeof *wcols);
	if (!wfirst || !wend || !wcols) {
		c->err = CGTP_ERR_NOMEM;
		goto out;
	}

	for (i = 0; i < natoms;) {
		size_t j = i + 1;
		size_t cols = atoms[i].cols;

		while (j < natoms && !space_before[j]) {
			cols += atoms[j].cols;
			j++;
		}
		if (cols > 0) {
			wfirst[nwords] = i;
			wend[nwords] = j;
			wcols[nwords] = cols;
			if (cols > maxcols)
				maxcols = cols;
			nwords++;
		}
		i = j;
	}
	if (nwords == 0)
		goto out;

	pad = malloc(maxcols);
	docs.words = malloc(nwords * sizeof *docs.words);
	docs.nodes = malloc(2 * nwords * sizeof *docs.nodes);
	if (!pad || !docs.words || !docs.nodes) {
		c->err = CGTP_ERR_NOMEM;
		goto out;
	}
	memset(pad, 'x', maxcols);
	for (i = 0; i < nwords; i++)
		_pp_text(&docs.words[i], pad, wcols[i]);
	root = build_tree(&docs, 0, nwords);

	avail = (size_t)c->width > prefix_cols(pfx) ? (size_t)c->width - prefix_cols(pfx) : 1;
	memset(&settings, 0, sizeof settings);
	settings.width = avail;
	settings.max_indent = avail;
	settings.evaluate_extension = NULL;

	memset(&w, 0, sizeof w);
	w.c = c;
	w.pfx = pfx;
	w.atoms = atoms;
	w.wfirst = wfirst;
	w.wend = wend;
	w.nwords = nwords;
	w.pad_lo = (uintptr_t)pad;
	w.pad_hi = (uintptr_t)pad + maxcols;
	w.atom_idx = wfirst[0];
	w.first_line = 1;

	writer.write = pp_write;
	writer.data = &w;
	_pp_pretty(&writer, &settings, root);

	if (w.line_open)
		end_line(c, CGTP_ST_TEXT);

out:
	free(wfirst);
	free(wend);
	free(wcols);
	free(pad);
	free(docs.words);
	free(docs.nodes);
}

static void emit_runs_paragraph(struct ctx *c, const struct prefix *pfx, const struct runvec *runs)
{
	struct atom *atoms = NULL;
	unsigned char *space_before = NULL;
	size_t natoms = 0;
	size_t cap = 0;
	size_t i;
	int pending = 0;

	for (i = 0; i < runs->n; i++) {
		const struct run *run = &runs->v[i];
		size_t pos = 0;

		while (pos < run->len) {
			size_t start;

			while (pos < run->len && is_space(run->s[pos])) {
				pending = 1;
				pos++;
			}
			start = pos;
			while (pos < run->len && !is_space(run->s[pos]))
				pos++;
			if (pos > start) {
				if (natoms == cap) {
					size_t ncap = cap ? cap * 2 : 64;
					struct atom *na = realloc(atoms, ncap * sizeof *atoms);
					unsigned char *ns = realloc(space_before, ncap);

					if (na)
						atoms = na;
					if (ns)
						space_before = ns;
					if (!na || !ns) {
						c->err = CGTP_ERR_NOMEM;
						goto out;
					}
					cap = ncap;
				}
				atoms[natoms].s = run->s + start;
				atoms[natoms].len = pos - start;
				atoms[natoms].cols = cgtp_text_width(run->s + start, pos - start);
				atoms[natoms].style = run->style;
				space_before[natoms] = (unsigned char)(pending || natoms == 0);
				natoms++;
				pending = 0;
			}
		}
	}
	layout_atoms(c, pfx, atoms, natoms, space_before);
out:
	free(atoms);
	free(space_before);
}

static void emit_paragraph(struct ctx *c, const struct prefix *pfx, const char *text, size_t len,
                           cgtp_style base)
{
	struct runvec runs = { NULL, 0, 0 };

	if (inline_parse(&runs, text, len, base, 0, 0))
		c->err = CGTP_ERR_NOMEM;
	else
		emit_runs_paragraph(c, pfx, &runs);
	free(runs.v);
}

/* ------------------------------------------------------------------ */
/* Code blocks                                                        */
/* ------------------------------------------------------------------ */

static cgtp_style class_style(uint8_t cls)
{
	switch (cls) {
	case CGTP_HL_KEYWORD: return CGTP_ST_CB_KEYWORD;
	case CGTP_HL_TYPE: return CGTP_ST_CB_TYPE;
	case CGTP_HL_STRING: return CGTP_ST_CB_STRING;
	case CGTP_HL_NUMBER: return CGTP_ST_CB_NUMBER;
	case CGTP_HL_COMMENT: return CGTP_ST_CB_COMMENT;
	case CGTP_HL_ADDED: return CGTP_ST_CB_ADDED;
	case CGTP_HL_REMOVED: return CGTP_ST_CB_REMOVED;
	default: return CGTP_ST_CB;
	}
}

static char *dup_range(const char *s, size_t n)
{
	char *d = malloc(n + 1);

	if (d) {
		memcpy(d, s, n);
		d[n] = '\0';
	}
	return d;
}

static void record_block(struct ctx *c, const char *lang, size_t langlen, const struct sbuf *code)
{
	cgtp_rendered *r = c->r;
	cgtp_codeblock *b;

	if (c->err != CGTP_OK)
		return;
	if (grow((void **)&r->blocks, &r->blocks_cap, r->nblocks + 1, sizeof *r->blocks)) {
		c->err = CGTP_ERR_NOMEM;
		return;
	}
	b = &r->blocks[r->nblocks];
	b->lang = dup_range(lang, langlen);
	b->code = dup_range(code->p ? code->p : "", code->n);
	b->code_len = code->n;
	if (!b->lang || !b->code) {
		free(b->lang);
		free(b->code);
		c->err = CGTP_ERR_NOMEM;
		return;
	}
	r->nblocks++;
}

static void emit_code_row(struct ctx *c, const struct prefix *pfx, const char *text,
                          const uint8_t *cls, size_t from, size_t to)
{
	size_t i = from;

	emit_prefix(c, pfx, 0);
	add_span(c, CGTP_ST_CB, " ", 1);
	while (i < to) {
		size_t j = i + 1;

		while (j < to && cls[j] == cls[i])
			j++;
		add_span(c, class_style(cls[i]), text + i, j - i);
		i = j;
	}
	end_line(c, CGTP_ST_CB);
}

static void emit_code_line(struct ctx *c, const struct prefix *pfx, const cgtp_hl_lang *lang,
                           cgtp_hl_state *state, const char *line, size_t n, size_t inner)
{
	char *text = malloc(n * 4 + 1);
	uint8_t *cls = NULL;
	size_t len = 0;
	size_t i = 0;
	size_t col = 0;
	size_t start;
	size_t cols;

	if (!text) {
		c->err = CGTP_ERR_NOMEM;
		return;
	}
	while (i < n) {
		if (line[i] == '\t') {
			size_t pad = 4 - (col % 4);

			memset(text + len, ' ', pad);
			len += pad;
			col += pad;
			i++;
		} else {
			uint32_t cp;
			size_t k = cgtp_utf8_decode(line + i, n - i, &cp);

			memcpy(text + len, line + i, k);
			len += k;
			col += (size_t)cgtp_wcwidth(cp);
			i += k;
		}
	}
	cls = malloc(len + 1);
	if (!cls) {
		free(text);
		c->err = CGTP_ERR_NOMEM;
		return;
	}
	cgtp_hl_line(lang, state, text, len, cls);

	if (len == 0) {
		emit_code_row(c, pfx, text, cls, 0, 0);
		goto out;
	}
	start = 0;
	while (start < len && c->err == CGTP_OK) {
		size_t fit = cgtp_text_clip(text + start, len - start, inner, &cols);

		if (fit == 0)
			fit = cgtp_utf8_decode(text + start, len - start, &(uint32_t){ 0 });
		emit_code_row(c, pfx, text, cls, start, start + fit);
		start += fit;
	}
out:
	free(cls);
	free(text);
}

static void render_code(struct ctx *c, const struct prefix *pfx, const char *lang, size_t langlen,
                        const struct line_slice *lines, size_t count)
{
	const cgtp_hl_lang *hl = cgtp_hl_find(lang, langlen);
	cgtp_hl_state state = { 0, 0 };
	struct sbuf code = { NULL, 0, 0 };
	size_t inner;
	size_t i;

	inner = (size_t)c->width > prefix_cols(pfx) + 2 ? (size_t)c->width - prefix_cols(pfx) - 2 : 1;

	for (i = 0; i < count; i++) {
		if (sb_append(&code, lines[i].s, lines[i].n) || sb_append(&code, "\n", 1)) {
			c->err = CGTP_ERR_NOMEM;
			free(code.p);
			return;
		}
	}
	record_block(c, lang, langlen, &code);
	free(code.p);

	emit_prefix(c, pfx, 0);
	add_span(c, CGTP_ST_CB_LABEL, " ", 1);
	if (langlen > 0)
		add_span(c, CGTP_ST_CB_LABEL, lang, langlen);
	else
		add_span(c, CGTP_ST_CB_LABEL, "code", 4);
	add_span(c, CGTP_ST_CB_LABEL, " ", 1);
	end_line(c, CGTP_ST_CB);

	for (i = 0; i < count && c->err == CGTP_OK; i++)
		emit_code_line(c, pfx, hl, &state, lines[i].s, lines[i].n, inner);

	emit_prefix(c, pfx, 0);
	end_line(c, CGTP_ST_CB);
}

/* ------------------------------------------------------------------ */
/* Tables                                                             */
/* ------------------------------------------------------------------ */

struct trow {
	struct line_slice cell[MAX_COLS];
	int n;
};

static struct line_slice trim_slice(const char *s, size_t n)
{
	struct line_slice out;

	while (n > 0 && is_space(*s)) {
		s++;
		n--;
	}
	while (n > 0 && is_space(s[n - 1]))
		n--;
	out.s = s;
	out.n = n;
	return out;
}

static void split_row(const char *s, size_t n, struct trow *row)
{
	struct line_slice t = trim_slice(s, n);
	size_t i;
	size_t start;

	row->n = 0;
	if (t.n > 0 && t.s[0] == '|') {
		t.s++;
		t.n--;
	}
	if (t.n > 0 && t.s[t.n - 1] == '|' && !(t.n > 1 && t.s[t.n - 2] == '\\'))
		t.n--;
	start = 0;
	for (i = 0; i <= t.n; i++) {
		if (i == t.n || (t.s[i] == '|' && (i == 0 || t.s[i - 1] != '\\'))) {
			if (row->n < MAX_COLS)
				row->cell[row->n++] = trim_slice(t.s + start, i - start);
			start = i + 1;
		}
	}
}

static int is_table_sep(const char *s, size_t n)
{
	int dashes = 0;
	int pipes = 0;
	size_t i;

	for (i = 0; i < n; i++) {
		if (s[i] == '-')
			dashes++;
		else if (s[i] == '|')
			pipes++;
		else if (s[i] != ':' && s[i] != ' ' && s[i] != '\t')
			return 0;
	}
	return dashes > 0 && pipes > 0;
}

static size_t runs_width(const struct runvec *v)
{
	size_t total = 0;
	size_t i;

	for (i = 0; i < v->n; i++)
		total += cgtp_text_width(v->v[i].s, v->v[i].len);
	return total;
}

static size_t cell_width(struct ctx *c, struct line_slice cell, cgtp_style base)
{
	struct runvec runs = { NULL, 0, 0 };
	size_t w = 0;

	if (inline_parse(&runs, cell.s, cell.n, base, 0, 0))
		c->err = CGTP_ERR_NOMEM;
	else
		w = runs_width(&runs);
	free(runs.v);
	return w;
}

static void emit_spaces(struct ctx *c, cgtp_style style, size_t n)
{
	static const char blanks[] = "                ";

	while (n > 0) {
		size_t k = n < sizeof blanks - 1 ? n : sizeof blanks - 1;

		add_span(c, style, blanks, k);
		n -= k;
	}
}

static void emit_cell(struct ctx *c, struct line_slice cell, cgtp_style base, size_t colw, char align)
{
	struct runvec runs = { NULL, 0, 0 };
	size_t total;
	size_t left = 0;
	size_t i;

	if (inline_parse(&runs, cell.s, cell.n, base, 0, 0)) {
		c->err = CGTP_ERR_NOMEM;
		free(runs.v);
		return;
	}
	total = runs_width(&runs);
	if (total <= colw) {
		size_t spare = colw - total;

		left = align == 'r' ? spare : align == 'c' ? spare / 2 : 0;
		emit_spaces(c, CGTP_ST_TEXT, left);
		for (i = 0; i < runs.n; i++)
			add_span(c, (cgtp_style)runs.v[i].style, runs.v[i].s, runs.v[i].len);
		emit_spaces(c, CGTP_ST_TEXT, spare - left);
	} else {
		size_t budget = colw > 0 ? colw - 1 : 0;
		size_t used = 0;

		for (i = 0; i < runs.n && used < budget; i++) {
			size_t cols;
			size_t fit = cgtp_text_clip(runs.v[i].s, runs.v[i].len, budget - used, &cols);

			add_span(c, (cgtp_style)runs.v[i].style, runs.v[i].s, fit);
			used += cols;
		}
		emit_spaces(c, CGTP_ST_TEXT, budget - used);
		add_span(c, CGTP_ST_META, "\xE2\x80\xA6", 3);
	}
	free(runs.v);
}

static void emit_hline(struct ctx *c, const struct prefix *pfx, const size_t *colw, int ncols,
                       const char *left, const char *mid, const char *right)
{
	int i;
	size_t k;

	emit_prefix(c, pfx, 0);
	add_span(c, CGTP_ST_BORDER, left, strlen(left));
	for (i = 0; i < ncols; i++) {
		for (k = 0; k < colw[i] + 2; k++)
			add_span(c, CGTP_ST_BORDER, "\xE2\x94\x80", 3);
		add_span(c, CGTP_ST_BORDER, i + 1 < ncols ? mid : right, strlen(i + 1 < ncols ? mid : right));
	}
	end_line(c, CGTP_ST_TEXT);
}

static void render_table(struct ctx *c, const struct prefix *pfx, const struct line_slice *lines,
                         size_t count)
{
	struct trow *rows;
	struct trow sep;
	char aligns[MAX_COLS];
	size_t colw[MAX_COLS];
	int ncols = 0;
	size_t nrows = 0;
	size_t i;
	int j;
	size_t budget;
	size_t total;

	rows = malloc(count * sizeof *rows);
	if (!rows) {
		c->err = CGTP_ERR_NOMEM;
		return;
	}
	split_row(lines[1].s, lines[1].n, &sep);
	for (j = 0; j < MAX_COLS; j++) {
		aligns[j] = 'l';
		if (j < sep.n && sep.cell[j].n > 0) {
			int lead = sep.cell[j].s[0] == ':';
			int trail = sep.cell[j].s[sep.cell[j].n - 1] == ':';

			aligns[j] = lead && trail ? 'c' : trail ? 'r' : 'l';
		}
	}
	for (i = 0; i < count; i++) {
		if (i == 1)
			continue;
		split_row(lines[i].s, lines[i].n, &rows[nrows]);
		if (rows[nrows].n > ncols)
			ncols = rows[nrows].n;
		nrows++;
	}
	for (j = 0; j < ncols; j++)
		colw[j] = 1;
	for (i = 0; i < nrows; i++) {
		for (j = 0; j < rows[i].n; j++) {
			size_t w = cell_width(c, rows[i].cell[j], i == 0 ? CGTP_ST_TABLE_HEAD : CGTP_ST_TEXT);

			if (w > colw[j])
				colw[j] = w;
		}
	}

	budget = (size_t)c->width > prefix_cols(pfx) + (size_t)ncols * 3 + 1 ?
	         (size_t)c->width - prefix_cols(pfx) - (size_t)ncols * 3 - 1 : (size_t)ncols;
	for (;;) {
		size_t widest = 0;

		total = 0;
		for (j = 0; j < ncols; j++) {
			total += colw[j];
			if (colw[j] > colw[widest])
				widest = (size_t)j;
		}
		if (total <= budget || colw[widest] <= 3)
			break;
		colw[widest]--;
	}

	emit_hline(c, pfx, colw, ncols, "\xE2\x94\x8C", "\xE2\x94\xAC", "\xE2\x94\x90");
	for (i = 0; i < nrows && c->err == CGTP_OK; i++) {
		cgtp_style base = i == 0 ? CGTP_ST_TABLE_HEAD : CGTP_ST_TEXT;
		struct line_slice empty = { "", 0 };

		emit_prefix(c, pfx, 0);
		add_span(c, CGTP_ST_BORDER, "\xE2\x94\x82", 3);
		for (j = 0; j < ncols; j++) {
			add_span(c, CGTP_ST_TEXT, " ", 1);
			emit_cell(c, j < rows[i].n ? rows[i].cell[j] : empty, base, colw[j], aligns[j]);
			add_span(c, CGTP_ST_TEXT, " ", 1);
			add_span(c, CGTP_ST_BORDER, "\xE2\x94\x82", 3);
		}
		end_line(c, CGTP_ST_TEXT);
		if (i == 0)
			emit_hline(c, pfx, colw, ncols, "\xE2\x94\x9C", "\xE2\x94\xBC", "\xE2\x94\xA4");
	}
	emit_hline(c, pfx, colw, ncols, "\xE2\x94\x94", "\xE2\x94\xB4", "\xE2\x94\x98");
	free(rows);
}

/* ------------------------------------------------------------------ */
/* Block structure                                                    */
/* ------------------------------------------------------------------ */

static size_t line_indent(const char *s, size_t n, size_t *content)
{
	size_t cols = 0;
	size_t i = 0;

	while (i < n && (s[i] == ' ' || s[i] == '\t')) {
		cols += s[i] == '\t' ? 4 : 1;
		i++;
	}
	*content = i;
	return cols;
}

static int is_fence(const char *s, size_t n, char *ch, size_t *count, size_t *info)
{
	size_t off;
	size_t k = 0;

	if (line_indent(s, n, &off) > 3 + 8)
		return 0;
	if (off >= n || (s[off] != '`' && s[off] != '~'))
		return 0;
	*ch = s[off];
	while (off + k < n && s[off + k] == *ch)
		k++;
	if (k < 3)
		return 0;
	if (*ch == '`' && memchr(s + off + k, '`', n - off - k))
		return 0;
	*count = k;
	*info = off + k;
	return 1;
}

static int is_rule(const char *s, size_t n)
{
	char ch = 0;
	int count = 0;
	size_t i;

	for (i = 0; i < n; i++) {
		if (s[i] == ' ' || s[i] == '\t')
			continue;
		if (s[i] != '-' && s[i] != '*' && s[i] != '_')
			return 0;
		if (ch && s[i] != ch)
			return 0;
		ch = s[i];
		count++;
	}
	return count >= 3;
}

static int heading_level(const char *s, size_t n, size_t *text_off)
{
	size_t off;
	size_t k = 0;

	if (line_indent(s, n, &off) > 3)
		return 0;
	while (off + k < n && s[off + k] == '#')
		k++;
	if (k == 0 || k > 6 || (off + k < n && s[off + k] != ' ' && s[off + k] != '\t'))
		return 0;
	*text_off = off + k;
	return (int)k;
}

static int quote_start(const char *s, size_t n, size_t *off)
{
	size_t content;

	if (line_indent(s, n, &content) > 3 || content >= n || s[content] != '>')
		return 0;
	*off = content + 1;
	if (*off < n && s[*off] == ' ')
		(*off)++;
	return 1;
}

/* Detects "- ", "* ", "+ ", "1. " and "1) ". */
static int list_item(const char *s, size_t n, size_t *indent, size_t *marker_len, size_t *text_off,
                     int *ordered)
{
	size_t content;
	size_t i;

	*indent = line_indent(s, n, &content);
	i = content;
	if (i >= n)
		return 0;
	if ((s[i] == '-' || s[i] == '*' || s[i] == '+') && i + 1 < n && (s[i + 1] == ' ' || s[i + 1] == '\t')) {
		*ordered = 0;
		*marker_len = 1;
		*text_off = i + 2;
		return !is_rule(s, n);
	}
	while (i < n && isdigit((unsigned char)s[i]) && i - content < 9)
		i++;
	if (i > content && i + 1 < n && (s[i] == '.' || s[i] == ')') && (s[i + 1] == ' ' || s[i + 1] == '\t')) {
		*ordered = 1;
		*marker_len = i + 1 - content;
		*text_off = i + 2;
		return 1;
	}
	return 0;
}

static int table_start(const struct line_slice *lines, size_t i, size_t count)
{
	return i + 1 < count && memchr(lines[i].s, '|', lines[i].n) &&
	       is_table_sep(lines[i + 1].s, lines[i + 1].n);
}

static int starts_block(const struct line_slice *lines, size_t i, size_t count)
{
	const char *s = lines[i].s;
	size_t n = lines[i].n;
	char ch;
	size_t k, off, indent, mlen, toff;
	int ordered;

	return is_fence(s, n, &ch, &k, &off) || heading_level(s, n, &off) || is_rule(s, n) ||
	       quote_start(s, n, &off) || list_item(s, n, &indent, &mlen, &toff, &ordered) ||
	       table_start(lines, i, count);
}

static void render_blocks(struct ctx *c, const struct line_slice *lines, size_t count, int quote);

static void flush_paragraph(struct ctx *c, const struct prefix *pfx, struct sbuf *para)
{
	if (para->n > 0) {
		block_gap(c, pfx, K_PARA);
		emit_paragraph(c, pfx, para->p, para->n, CGTP_ST_TEXT);
		para->n = 0;
	}
}

static void render_blocks(struct ctx *c, const struct line_slice *lines, size_t count, int quote)
{
	struct prefix base;
	struct sbuf para = { NULL, 0, 0 };
	size_t i = 0;

	memset(&base, 0, sizeof base);
	base.quote = quote > MAX_QUOTE_DEPTH ? MAX_QUOTE_DEPTH : quote;

	while (i < count && c->err == CGTP_OK) {
		const char *s = lines[i].s;
		size_t n = lines[i].n;
		struct line_slice t = trim_slice(s, n);
		char fch;
		size_t fcount, finfo, off, level, indent, mlen, toff;
		int ordered;

		if (t.n == 0) {
			flush_paragraph(c, &base, &para);
			i++;
			continue;
		}

		if (is_fence(s, n, &fch, &fcount, &finfo)) {
			struct line_slice info = trim_slice(s + finfo, n - finfo);
			size_t langlen = 0;
			size_t fence_indent;
			size_t first = i + 1;
			size_t last = first;

			(void)line_indent(s, n, &fence_indent);
			while (langlen < info.n && !is_space(info.s[langlen]) && info.s[langlen] != '{')
				langlen++;
			while (last < count) {
				char ch2;
				size_t k2, i2;

				if (is_fence(lines[last].s, lines[last].n, &ch2, &k2, &i2) && ch2 == fch &&
				    k2 >= fcount && trim_slice(lines[last].s + i2, lines[last].n - i2).n == 0)
					break;
				last++;
			}
			flush_paragraph(c, &base, &para);
			block_gap(c, &base, K_CODE);
			{
				struct line_slice *body = malloc((last - first + 1) * sizeof *body);
				size_t b;

				if (!body) {
					c->err = CGTP_ERR_NOMEM;
					break;
				}
				for (b = first; b < last; b++) {
					size_t strip = 0;
					size_t skipped = 0;

					while (strip < lines[b].n && skipped < fence_indent && lines[b].s[strip] == ' ') {
						strip++;
						skipped++;
					}
					body[b - first].s = lines[b].s + strip;
					body[b - first].n = lines[b].n - strip;
				}
				render_code(c, &base, info.s, langlen, body, last - first);
				free(body);
			}
			i = last < count ? last + 1 : count;
			continue;
		}

		level = (size_t)heading_level(s, n, &off);
		if (level) {
			struct line_slice text = trim_slice(s + off, n - off);

			while (text.n > 0 && text.s[text.n - 1] == '#')
				text.n--;
			text = trim_slice(text.s, text.n);
			flush_paragraph(c, &base, &para);
			block_gap(c, &base, K_HEADING);
			emit_paragraph(c, &base, text.s, text.n,
			               level == 1 ? CGTP_ST_H1 : level == 2 ? CGTP_ST_H2 : CGTP_ST_H3);
			i++;
			continue;
		}

		if (is_rule(s, n)) {
			size_t w = (size_t)c->width > prefix_cols(&base) ? (size_t)c->width - prefix_cols(&base) : 1;
			size_t k;

			flush_paragraph(c, &base, &para);
			block_gap(c, &base, K_RULE);
			emit_prefix(c, &base, 0);
			for (k = 0; k < w; k++)
				add_span(c, CGTP_ST_RULE, "\xE2\x94\x80", 3);
			end_line(c, CGTP_ST_TEXT);
			i++;
			continue;
		}

		if (quote_start(s, n, &off)) {
			size_t j = i;
			struct line_slice *inner;
			size_t k = 0;

			flush_paragraph(c, &base, &para);
			while (j < count && quote_start(lines[j].s, lines[j].n, &off))
				j++;
			inner = malloc((j - i) * sizeof *inner);
			if (!inner) {
				c->err = CGTP_ERR_NOMEM;
				break;
			}
			for (; i < j; i++) {
				quote_start(lines[i].s, lines[i].n, &off);
				inner[k].s = lines[i].s + off;
				inner[k].n = lines[i].n - off;
				k++;
			}
			block_gap(c, &base, K_QUOTE);
			c->last_kind = K_NONE;
			render_blocks(c, inner, k, quote + 1);
			c->last_kind = K_QUOTE;
			free(inner);
			continue;
		}

		if (list_item(s, n, &indent, &mlen, &toff, &ordered)) {
			struct prefix pfx = base;
			struct sbuf item = { NULL, 0, 0 };
			size_t levels = indent / 2 > 8 ? 8 : indent / 2;
			size_t lead = levels * 2;
			char marker[24];
			size_t mcols;
			size_t content;

			flush_paragraph(c, &base, &para);
			block_gap(c, &pfx, K_LIST);

			if (ordered) {
				size_t digits;

				(void)line_indent(s, n, &content);
				digits = mlen < sizeof marker - 2 ? mlen : sizeof marker - 3;
				memcpy(marker, s + content, digits);
				marker[digits] = '\0';
			} else {
				const char *bullets[] = { "\xE2\x80\xA2", "\xE2\x97\xA6", "\xE2\x96\xAA" };

				snprintf(marker, sizeof marker, "%s", bullets[levels % 3]);
			}
			mcols = cgtp_text_width(marker, strlen(marker));
			if (lead + mcols + 1 + 1 >= sizeof pfx.first - 4)
				lead = 0;
			memset(pfx.first, ' ', lead);
			snprintf(pfx.first + lead, sizeof pfx.first - lead, "%s ", marker);
			memset(pfx.cont, ' ', lead + mcols + 1);
			pfx.cont[lead + mcols + 1] = '\0';

			if (toff < n && (sb_append(&item, s + toff, n - toff))) {
				c->err = CGTP_ERR_NOMEM;
				break;
			}
			i++;
			while (i < count) {
				struct line_slice lt = trim_slice(lines[i].s, lines[i].n);

				if (lt.n == 0 || starts_block(lines, i, count))
					break;
				if (sb_append(&item, "\n", 1) || sb_append(&item, lt.s, lt.n)) {
					c->err = CGTP_ERR_NOMEM;
					break;
				}
				i++;
			}
			if (c->err == CGTP_OK)
				emit_paragraph(c, &pfx, item.p ? item.p : "", item.n, CGTP_ST_TEXT);
			free(item.p);
			continue;
		}

		if (table_start(lines, i, count)) {
			size_t j = i + 2;

			while (j < count && trim_slice(lines[j].s, lines[j].n).n > 0 &&
			       memchr(lines[j].s, '|', lines[j].n))
				j++;
			flush_paragraph(c, &base, &para);
			block_gap(c, &base, K_TABLE);
			render_table(c, &base, lines + i, j - i);
			i = j;
			continue;
		}

		if (para.n > 0 && sb_append(&para, "\n", 1)) {
			c->err = CGTP_ERR_NOMEM;
			break;
		}
		if (sb_append(&para, t.s, t.n)) {
			c->err = CGTP_ERR_NOMEM;
			break;
		}
		i++;
	}
	flush_paragraph(c, &base, &para);
	free(para.p);
}

/* ------------------------------------------------------------------ */
/* Entry points                                                       */
/* ------------------------------------------------------------------ */

/* Removes control characters (terminal escape injection) and repairs UTF-8. */
static char *sanitize(const char *src, size_t len, size_t *out_len)
{
	char *out = malloc(len * 3 + 1);
	size_t n = 0;
	size_t i = 0;

	if (!out)
		return NULL;
	while (i < len) {
		uint32_t cp;
		size_t k = cgtp_utf8_decode(src + i, len - i, &cp);

		if (cp == 0xFFFD && k == 1 && (unsigned char)src[i] != 0xEF) {
			memcpy(out + n, "\xEF\xBF\xBD", 3);
			n += 3;
		} else if ((cp < 0x20 && cp != '\n' && cp != '\t') || cp == 0x7F || (cp >= 0x80 && cp < 0xA0)) {
			/* dropped */
		} else {
			memcpy(out + n, src + i, k);
			n += k;
		}
		i += k;
	}
	out[n] = '\0';
	*out_len = n;
	return out;
}

static struct line_slice *split_lines(const char *text, size_t len, size_t *count)
{
	size_t cap = 16;
	size_t n = 0;
	size_t start = 0;
	size_t i;
	struct line_slice *lines = malloc(cap * sizeof *lines);

	if (!lines)
		return NULL;
	for (i = 0; i <= len; i++) {
		if (i == len || text[i] == '\n') {
			if (n == cap) {
				struct line_slice *nl;

				cap *= 2;
				nl = realloc(lines, cap * sizeof *lines);
				if (!nl) {
					free(lines);
					return NULL;
				}
				lines = nl;
			}
			lines[n].s = text + start;
			lines[n].n = i - start;
			n++;
			start = i + 1;
		}
	}
	*count = n;
	return lines;
}

cgtp_err cgtp_render_markdown(cgtp_rendered *r, const char *src, size_t len, int width)
{
	struct ctx c;
	char *clean;
	size_t clean_len;
	struct line_slice *lines;
	size_t count = 0;

	cgtp_rendered_reset(r);
	if (width < 1)
		width = 1;
	clean = sanitize(src ? src : "", src ? len : 0, &clean_len);
	if (!clean)
		return CGTP_ERR_NOMEM;
	lines = split_lines(clean, clean_len, &count);
	if (!lines) {
		free(clean);
		return CGTP_ERR_NOMEM;
	}
	memset(&c, 0, sizeof c);
	c.r = r;
	c.width = width;
	c.line_first = 0;
	render_blocks(&c, lines, count, 0);
	free(lines);
	free(clean);
	return c.err;
}

static cgtp_err render_lines(cgtp_rendered *r, const char *src, size_t len, int width,
                             cgtp_style style, int diff)
{
	struct ctx c;
	char *clean;
	size_t clean_len;
	struct line_slice *lines;
	size_t count = 0;
	size_t i;

	cgtp_rendered_reset(r);
	if (width < 1)
		width = 1;
	clean = sanitize(src ? src : "", src ? len : 0, &clean_len);
	if (!clean)
		return CGTP_ERR_NOMEM;
	lines = split_lines(clean, clean_len, &count);
	if (!lines) {
		free(clean);
		return CGTP_ERR_NOMEM;
	}
	memset(&c, 0, sizeof c);
	c.r = r;
	c.width = width;

	for (i = 0; i < count && c.err == CGTP_OK; i++) {
		const char *s = lines[i].s;
		size_t n = lines[i].n;
		size_t pos = 0;
		char *expanded = malloc(n * 4 + 1);
		size_t elen = 0;
		size_t col = 0;
		size_t k;
		cgtp_style row = style;

		/* The marker decides the colour, also of wrapped rows. */
		if (diff && n && s[0] == '+')
			row = CGTP_ST_CB_ADDED;
		else if (diff && n && s[0] == '-')
			row = CGTP_ST_CB_REMOVED;
		else if (diff && n && s[0] == '@')
			row = CGTP_ST_META;
		if (!expanded) {
			c.err = CGTP_ERR_NOMEM;
			break;
		}
		for (k = 0; k < n;) {
			if (s[k] == '\t') {
				size_t pad = 4 - (col % 4);

				memset(expanded + elen, ' ', pad);
				elen += pad;
				col += pad;
				k++;
			} else {
				uint32_t cp;
				size_t used = cgtp_utf8_decode(s + k, n - k, &cp);

				memcpy(expanded + elen, s + k, used);
				elen += used;
				col += (size_t)cgtp_wcwidth(cp);
				k += used;
			}
		}
		if (elen == 0)
			end_line(&c, CGTP_ST_TEXT);
		while (pos < elen && c.err == CGTP_OK) {
			size_t cols;
			size_t fit = cgtp_text_clip(expanded + pos, elen - pos, (size_t)width, &cols);
			size_t brk = fit;

			if (fit == 0) {
				uint32_t cp;

				fit = brk = cgtp_utf8_decode(expanded + pos, elen - pos, &cp);
			} else if (pos + fit < elen) {
				size_t b = fit;

				while (b > 0 && expanded[pos + b - 1] != ' ')
					b--;
				if (b > 0 && b > fit / 4)
					brk = b;
			}
			add_span(&c, row, expanded + pos, brk);
			end_line(&c, CGTP_ST_TEXT);
			pos += brk;
		}
		free(expanded);
	}
	free(lines);
	free(clean);
	return c.err;
}

cgtp_err cgtp_render_plain(cgtp_rendered *r, const char *src, size_t len, int width, cgtp_style style)
{
	return render_lines(r, src, len, width, style, 0);
}

cgtp_err cgtp_render_diff(cgtp_rendered *r, const char *src, size_t len, int width)
{
	return render_lines(r, src, len, width, CGTP_ST_TEXT, 1);
}
