/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "match.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* One bit per state in the simulation, plus the accepting one. */
#define MAX_TOKENS 63
#define MAX_ALTERNATIVES 16

enum kind { LITERAL, ANY_ONE, STAR, NUMBER, WORD };

struct token {
	unsigned char kind;
	uint32_t ch;
};

struct alternative {
	struct token tok[MAX_TOKENS];
	int count;
	int at_start;
	int at_end;
};

struct cgtp_match {
	struct alternative alt[MAX_ALTERNATIVES];
	int count;
	int fold;
};

static size_t decode(const char *s, size_t len, uint32_t *cp)
{
	unsigned char c = (unsigned char)s[0];
	size_t n = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 :
	           (c & 0xF8) == 0xF0 ? 4 : 1;
	size_t i;

	if (n > len)
		n = 1;
	*cp = n == 1 ? c : c & (0x7Fu >> n);
	for (i = 1; i < n; i++) {
		if (((unsigned char)s[i] & 0xC0) != 0x80) {
			*cp = c;
			return 1;
		}
		*cp = (*cp << 6) | ((unsigned char)s[i] & 0x3F);
	}
	return n;
}

static uint32_t lower(uint32_t cp)
{
	return cp >= 'A' && cp <= 'Z' ? cp + ('a' - 'A') : cp;
}

static int is_digit(uint32_t cp)
{
	return cp >= '0' && cp <= '9';
}

static int is_word(uint32_t cp)
{
	return is_digit(cp) || cp == '_' || (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z') ||
	       cp >= 0x80;
}

static int accepts(const struct token *t, uint32_t cp, int fold)
{
	switch (t->kind) {
	case LITERAL:
		return (fold ? lower(cp) : cp) == t->ch;
	case NUMBER:
		return is_digit(cp);
	case WORD:
		return is_word(cp);
	default:
		return 1;
	}
}

static int repeats(const struct token *t)
{
	return t->kind == STAR || t->kind == NUMBER || t->kind == WORD;
}

/* A star may match nothing, so its state also reaches the next one. */
static uint64_t closure(const struct alternative *a, uint64_t set)
{
	int i;

	for (i = 0; i < a->count; i++) {
		if ((set >> i & 1) && a->tok[i].kind == STAR)
			set |= (uint64_t)1 << (i + 1);
	}
	return set;
}

/* End of the match of `a` beginning at `start`, or 0 when there is none. */
static size_t run(const struct alternative *a, int fold, const char *text, size_t len, size_t start)
{
	uint64_t set = closure(a, 1);
	uint64_t done = (uint64_t)1 << a->count;
	size_t pos = start;

	if (a->at_start && start > 0 && text[start - 1] != '\n')
		return 0;
	for (;;) {
		uint64_t next = 0;
		uint32_t cp;
		size_t n;
		int i;

		if ((set & done) && pos > start && (!a->at_end || pos == len || text[pos] == '\n'))
			break;
		if (pos >= len || text[pos] == '\n' || !set)
			return 0;
		n = decode(text + pos, len - pos, &cp);
		for (i = 0; i < a->count; i++) {
			if (!(set >> i & 1) || !accepts(&a->tok[i], cp, fold))
				continue;
			if (a->tok[i].kind == STAR)
				next |= (uint64_t)1 << i;
			else if (repeats(&a->tok[i]))
				next |= (uint64_t)3 << i;
			else
				next |= (uint64_t)2 << i;
		}
		set = closure(a, next);
		pos += n;
	}
	/* A trailing wildcard takes as much as it can, which reads naturally. */
	while (a->count > 0 && repeats(&a->tok[a->count - 1]) && pos < len && text[pos] != '\n') {
		uint32_t cp;
		size_t n = decode(text + pos, len - pos, &cp);

		if (!accepts(&a->tok[a->count - 1], cp, fold))
			break;
		pos += n;
	}
	return pos;
}

static void finish(cgtp_match *m, struct alternative *a, int had_token)
{
	/* A leading star changes nothing about where a search finds things. */
	while (a->count > 0 && a->tok[0].kind == STAR) {
		memmove(a->tok, a->tok + 1, (size_t)(a->count - 1) * sizeof a->tok[0]);
		a->count--;
		a->at_start = 0;
	}
	if (a->count == 0 && had_token) {
		/* Only stars: every line that has text. */
		a->tok[0].kind = ANY_ONE;
		a->tok[1].kind = STAR;
		a->count = 2;
		a->at_start = 1;
	}
	if (a->count > 0)
		m->count++;
}

cgtp_err cgtp_match_new(const char *pattern, cgtp_match **out)
{
	cgtp_match *m;
	size_t len;
	size_t pos = 0;
	int had_token = 0;

	if (!out)
		return CGTP_ERR_INVALID;
	*out = NULL;
	if (!pattern || !*pattern)
		return CGTP_ERR_INVALID;
	len = strlen(pattern);
	m = calloc(1, sizeof *m);
	if (!m)
		return CGTP_ERR_NOMEM;
	m->fold = 1;
	for (pos = 0; pos < len; pos++) {
		if (pattern[pos] >= 'A' && pattern[pos] <= 'Z')
			m->fold = 0;
	}
	for (pos = 0; pos < len;) {
		struct alternative *a = &m->alt[m->count];
		unsigned char kind = LITERAL;
		uint32_t cp;

		pos += decode(pattern + pos, len - pos, &cp);
		if (cp == '|') {
			finish(m, a, had_token);
			had_token = 0;
			if (m->count == MAX_ALTERNATIVES)
				goto too_long;
			continue;
		}
		if (cp == '^' && !had_token) {
			a->at_start = 1;
			continue;
		}
		if (cp == '$' && (pos == len || pattern[pos] == '|') && had_token) {
			a->at_end = 1;
			continue;
		}
		if (cp == '\\' && pos < len) {
			pos += decode(pattern + pos, len - pos, &cp);
		} else if (cp == '*') {
			kind = STAR;
		} else if (cp == '?') {
			kind = ANY_ONE;
		} else if (cp == '#') {
			kind = NUMBER;
		} else if (cp == '@') {
			kind = WORD;
		}
		had_token = 1;
		if (kind == STAR && a->count > 0 && a->tok[a->count - 1].kind == STAR)
			continue;
		if (a->count == MAX_TOKENS)
			goto too_long;
		a->tok[a->count].kind = kind;
		a->tok[a->count].ch = m->fold ? lower(cp) : cp;
		a->count++;
	}
	finish(m, &m->alt[m->count], had_token);
	if (m->count == 0) {
		free(m);
		return CGTP_ERR_INVALID;
	}
	*out = m;
	return CGTP_OK;

too_long:
	free(m);
	return CGTP_ERR_INVALID;
}

void cgtp_match_free(cgtp_match *match)
{
	free(match);
}

int cgtp_match_find(const cgtp_match *match, const char *text, size_t len, size_t from,
                    size_t *start, size_t *end)
{
	size_t pos = from;

	if (!match || !text)
		return 0;
	while (pos < len) {
		uint32_t cp;
		size_t best = 0;
		int i;

		for (i = 0; i < match->count; i++) {
			size_t e = run(&match->alt[i], match->fold, text, len, pos);

			if (e > best)
				best = e;
		}
		if (best > pos) {
			*start = pos;
			*end = best;
			return 1;
		}
		pos += decode(text + pos, len - pos, &cp);
	}
	return 0;
}

size_t cgtp_match_count(const cgtp_match *match, const char *text, size_t len)
{
	size_t pos = 0;
	size_t start;
	size_t end;
	size_t n = 0;

	while (cgtp_match_find(match, text, len, pos, &start, &end)) {
		n++;
		pos = end;
	}
	return n;
}
