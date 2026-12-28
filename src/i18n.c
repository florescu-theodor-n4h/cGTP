/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "i18n.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "build_config.h"

#define MAX_CATALOG (1024u * 1024u)

struct entry {
	char *id;
	char *str;
};

static struct entry *entries;
static size_t nentries;

static int by_id(const void *a, const void *b)
{
	return strcmp(((const struct entry *)a)->id, ((const struct entry *)b)->id);
}

/*
 * Next conversion ("%d", "%-5.2f", "%zu"...) as its length and type letters;
 * NULL at the end. Anything unsafe (a dangling '%', '*' widths that take
 * extra arguments, %n that writes memory) yields "!".
 */
static const char *next_conversion(const char *s, char *out, size_t cap)
{
	while ((s = strchr(s, '%')) != NULL) {
		size_t n = 0;

		s++;
		if (*s == '%') {
			s++;
			continue;
		}
		while (*s && strchr("-+ #0123456789.", *s))
			s++;
		while (*s && strchr("hlLzjt", *s) && n + 2 < cap)
			out[n++] = *s++;
		if (!*s || !strchr("diouxXeEfgGcsp", *s)) {
			strcpy(out, "!");
			return *s ? s + 1 : s;
		}
		out[n++] = *s++;
		out[n] = '\0';
		return s;
	}
	return NULL;
}

int cgtp_i18n_same_formats(const char *a, const char *b)
{
	char fa[8];
	char fb[8];

	for (;;) {
		a = next_conversion(a, fa, sizeof fa);
		b = next_conversion(b, fb, sizeof fb);
		if (!a || !b)
			return !a && !b;
		if (strcmp(fa, fb) != 0 || fa[0] == '!')
			return 0;
	}
}

void cgtp_i18n_unload(void)
{
	size_t i;

	for (i = 0; i < nentries; i++) {
		free(entries[i].id);
		free(entries[i].str);
	}
	free(entries);
	entries = NULL;
	nentries = 0;
}

const char *cgtp_tr(const char *msgid)
{
	struct entry key;
	const struct entry *hit;

	if (!msgid || nentries == 0)
		return msgid;
	key.id = (char *)msgid;
	key.str = NULL;
	hit = bsearch(&key, entries, nentries, sizeof *entries, by_id);
	return hit ? hit->str : msgid;
}

/* Parses a quoted string with C escapes; returns the end or NULL. */
static const char *quoted(const char *p, char *out, size_t cap, size_t *len)
{
	if (*p != '"')
		return NULL;
	p++;
	while (*p && *p != '"') {
		char c = *p++;

		if (c == '\\') {
			c = *p++;
			c = c == 'n' ? '\n' : c == 't' ? '\t' : c;
			if (!c)
				return NULL;
		}
		if (*len + 1 >= cap)
			return NULL;
		out[(*len)++] = c;
	}
	if (*p != '"')
		return NULL;
	out[*len] = '\0';
	return p + 1;
}

/* Reads `keyword "..."` plus continuation lines of quoted text. */
static char *field(char **cursor, const char *keyword)
{
	char *line = *cursor;
	size_t klen = strlen(keyword);
	char buf[4096];
	size_t len = 0;
	char *out;

	if (strncmp(line, keyword, klen) != 0 || line[klen] != ' ')
		return NULL;
	line += klen + 1;
	for (;;) {
		const char *end;
		char *nl;

		while (*line == ' ' || *line == '\t')
			line++;
		end = quoted(line, buf, sizeof buf, &len);
		if (!end)
			return NULL;
		nl = strchr(end, '\n');
		line = nl ? nl + 1 : (char *)end + strlen(end);
		if (*line != '"')
			break;
	}
	*cursor = line;
	out = malloc(len + 1);
	if (out)
		memcpy(out, buf, len + 1);
	return out;
}

cgtp_err cgtp_i18n_load(const char *path, size_t *rejected)
{
	struct entry *list = NULL;
	size_t n = 0;
	size_t cap = 0;
	size_t bad = 0;
	char *text;
	char *p;
	size_t len;
	FILE *fp = fopen(path, "rb");

	if (rejected)
		*rejected = 0;
	if (!fp)
		return CGTP_ERR_NOT_FOUND;
	text = malloc(MAX_CATALOG + 1);
	if (!text) {
		fclose(fp);
		return CGTP_ERR_NOMEM;
	}
	len = fread(text, 1, MAX_CATALOG, fp);
	fclose(fp);
	text[len] = '\0';
	p = text;
	while (*p) {
		char *id;
		char *str;

		if (*p == '#' || *p == '\n' || *p == '\r' || strncmp(p, "msgid", 5) != 0) {
			char *nl = strchr(p, '\n');

			p = nl ? nl + 1 : p + strlen(p);
			continue;
		}
		id = field(&p, "msgid");
		str = id ? field(&p, "msgstr") : NULL;
		/* The empty msgid is the .po header; empty msgstr means untranslated. */
		if (!id || !str || !*id || !*str || !cgtp_i18n_same_formats(id, str)) {
			bad += id && str && *id && *str;
			free(id);
			free(str);
			if (!id || !str) {
				char *nl = strchr(p, '\n');

				p = nl ? nl + 1 : p + strlen(p);
			}
			continue;
		}
		if (n == cap) {
			size_t ncap = cap ? cap * 2 : 64;
			struct entry *nl = realloc(list, ncap * sizeof *nl);

			if (!nl) {
				free(id);
				free(str);
				break;
			}
			list = nl;
			cap = ncap;
		}
		list[n].id = id;
		list[n++].str = str;
	}
	free(text);
	if (n)
		qsort(list, n, sizeof *list, by_id);
	cgtp_i18n_unload();
	entries = list;
	nentries = n;
	if (rejected)
		*rejected = bad;
	return CGTP_OK;
}

cgtp_err cgtp_i18n_set_language(const char *lang, size_t *rejected)
{
	const char *dir = getenv("CGTP_LOCALE_DIR");
	char code[16];
	char path[1024];
	size_t i;

	if (rejected)
		*rejected = 0;
	if (lang && strcmp(lang, "auto") == 0) {
		lang = getenv("LC_ALL");
		if (!lang || !*lang)
			lang = getenv("LC_MESSAGES");
		if (!lang || !*lang)
			lang = getenv("LANG");
	}
	/* Only letters: the name becomes part of a path. */
	for (i = 0; lang && i + 1 < sizeof code && ((lang[i] >= 'a' && lang[i] <= 'z') ||
	                                             (lang[i] >= 'A' && lang[i] <= 'Z')); i++)
		code[i] = (char)(lang[i] | 0x20);
	code[i] = '\0';
	if (i == 0 || strcmp(code, "en") == 0 || strcmp(code, "c") == 0 || strcmp(code, "posix") == 0) {
		cgtp_i18n_unload();
		return CGTP_OK;
	}
	if (dir && *dir) {
		snprintf(path, sizeof path, "%s/%s.po", dir, code);
		if (cgtp_i18n_load(path, rejected) == CGTP_OK)
			return CGTP_OK;
	}
	snprintf(path, sizeof path, "%s/locale/%s.po", CGTP_DATA_DIR, code);
	return cgtp_i18n_load(path, rejected);
}
