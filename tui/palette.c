/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "palette.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *dup_or_empty(const char *s)
{
	size_t n = s ? strlen(s) : 0;
	char *out = malloc(n + 1);

	if (out) {
		if (n)
			memcpy(out, s, n);
		out[n] = '\0';
	}
	return out;
}

static void free_list(cgtp_ui_command *v, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++) {
		free((char *)v[i].name);
		free((char *)v[i].usage);
		free((char *)v[i].help);
	}
	free(v);
}

static void free_set(cgtp_word_set *s)
{
	size_t i;

	for (i = 0; i < s->n; i++)
		free(s->words[i]);
	free(s->words);
	free(s->command);
}

void cgtp_commands_free(cgtp_commands *c)
{
	size_t i;

	free_list(c->v, c->n);
	for (i = 0; i < c->nsets; i++)
		free_set(&c->sets[i]);
	free(c->sets);
	memset(c, 0, sizeof *c);
}

cgtp_err cgtp_commands_set(cgtp_commands *c, const cgtp_ui_command *list, size_t count)
{
	cgtp_ui_command *v = count ? calloc(count, sizeof *v) : NULL;
	size_t i;

	if (count && !v)
		return CGTP_ERR_NOMEM;
	for (i = 0; i < count; i++) {
		v[i].name = dup_or_empty(list[i].name);
		v[i].usage = dup_or_empty(list[i].usage ? list[i].usage : list[i].name);
		v[i].help = dup_or_empty(list[i].help);
		if (!v[i].name || !v[i].usage || !v[i].help) {
			free_list(v, i + 1);
			return CGTP_ERR_NOMEM;
		}
	}
	free_list(c->v, c->n);
	c->v = v;
	c->n = count;
	return CGTP_OK;
}

static cgtp_word_set *find_set(const cgtp_commands *c, const char *command, size_t len)
{
	size_t i;

	for (i = 0; i < c->nsets; i++) {
		if (strlen(c->sets[i].command) == len && memcmp(c->sets[i].command, command, len) == 0)
			return &c->sets[i];
	}
	return NULL;
}

cgtp_err cgtp_commands_set_words(cgtp_commands *c, const char *command, const char *const *words,
                                 size_t count)
{
	cgtp_word_set *old = find_set(c, command, strlen(command));
	cgtp_word_set s = { 0 };
	cgtp_word_set *grown;

	if (!count) {
		if (old) {
			free_set(old);
			*old = c->sets[--c->nsets];
		}
		return CGTP_OK;
	}
	s.command = dup_or_empty(command);
	s.words = calloc(count, sizeof *s.words);
	if (!s.command || !s.words)
		goto fail;
	for (s.n = 0; s.n < count; s.n++) {
		s.words[s.n] = dup_or_empty(words[s.n]);
		if (!s.words[s.n])
			goto fail;
	}
	if (old) {
		free_set(old);
		*old = s;
		return CGTP_OK;
	}
	grown = realloc(c->sets, (c->nsets + 1) * sizeof *grown);
	if (!grown)
		goto fail;
	c->sets = grown;
	c->sets[c->nsets++] = s;
	return CGTP_OK;
fail:
	free_set(&s);
	return CGTP_ERR_NOMEM;
}

int cgtp_commands_contains(const char *text, const char *part)
{
	size_t n = strlen(part);
	size_t i;

	for (;; text++) {
		for (i = 0; i < n; i++) {
			if (tolower((unsigned char)text[i]) != tolower((unsigned char)part[i]))
				break;
		}
		if (i == n)
			return 1;
		if (!*text)
			return 0;
	}
}

/* "/x NAME" needs an argument, "/x [NAME]" and "/x" do not. */
static int requires_args(const cgtp_ui_command *cmd)
{
	const char *rest = strchr(cmd->usage, ' ');

	if (!rest)
		return 0;
	rest += strspn(rest, " ");
	return *rest && *rest != '[';
}

size_t cgtp_commands_match(const cgtp_commands *c, const char *query, cgtp_palette_item *out,
                           size_t cap)
{
	const char *q = query + (*query == '/');
	const char *space = strchr(q, ' ');
	size_t n = 0;
	size_t i;
	int pass;

	if (space) {
		char command[64];
		const cgtp_word_set *set;

		snprintf(command, sizeof command, "/%.*s", (int)(space - q), q);
		set = find_set(c, command, strlen(command));
		space += strspn(space, " ");
		for (i = 0; set && i < set->n && n < cap; i++) {
			cgtp_palette_item *it = &out[n];

			if (!cgtp_commands_contains(set->words[i], space))
				continue;
			memset(it, 0, sizeof *it);
			snprintf(it->line, sizeof it->line, "%s %s", command, set->words[i]);
			it->label = it->line;
			it->help = "";
			n++;
		}
		return n;
	}
	/* Names that start with the query, then names, then descriptions. */
	for (pass = 0; pass < 3; pass++) {
		for (i = 0; i < c->n && n < cap; i++) {
			const cgtp_ui_command *cmd = &c->v[i];
			const char *bare = cmd->name + (*cmd->name == '/');
			int rank = strncmp(bare, q, strlen(q)) == 0 ? 0 :
			           cgtp_commands_contains(bare, q) ? 1 :
			           cgtp_commands_contains(cmd->help, q) ? 2 : 3;
			cgtp_palette_item *it = &out[n];

			if (rank != pass)
				continue;
			memset(it, 0, sizeof *it);
			snprintf(it->line, sizeof it->line, "%s", cmd->name);
			it->label = cmd->usage;
			it->help = cmd->help;
			it->needs_args = requires_args(cmd);
			it->has_words = find_set(c, cmd->name, strlen(cmd->name)) != NULL;
			n++;
		}
	}
	return n;
}

/* Extends the common prefix of the candidates that start with `typed`. */
static void shared_prefix(const char *word, const char *typed, const char **best, size_t *len,
                          size_t *count)
{
	size_t i = 0;

	if (strncmp(word, typed, strlen(typed)) != 0)
		return;
	if (!(*count)++) {
		*best = word;
		*len = strlen(word);
		return;
	}
	while (i < *len && word[i] == (*best)[i])
		i++;
	*len = i;
}

int cgtp_commands_complete(const cgtp_commands *c, const char *line, cgtp_buf *out)
{
	const char *space = strchr(line, ' ');
	const char *typed = line;
	const char *best = NULL;
	size_t len = 0;
	size_t count = 0;
	size_t i;

	cgtp_buf_reset(out);
	if (*line != '/' || strchr(line, '\n'))
		return 0;
	if (space) {
		const cgtp_word_set *set = find_set(c, line, (size_t)(space - line));

		if (!set)
			return 0;
		typed = space + strspn(space, " ");
		for (i = 0; i < set->n; i++)
			shared_prefix(set->words[i], typed, &best, &len, &count);
	} else {
		for (i = 0; i < c->n; i++)
			shared_prefix(c->v[i].name, typed, &best, &len, &count);
	}
	if (!count)
		return 0;
	if (count > 1 && len <= strlen(typed))
		return 2;
	if (cgtp_buf_append(out, line, (size_t)(typed - line)) != CGTP_OK ||
	    cgtp_buf_append(out, best, len) != CGTP_OK ||
	    (count == 1 && !space && cgtp_buf_append(out, " ", 1) != CGTP_OK))
		return 0;
	return 1;
}
