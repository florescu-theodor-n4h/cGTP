/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * The commands and argument words the application supplies, with the
 * filtering and completion behind the command palette and Tab.
 */
#ifndef CGTP_TUI_PALETTE_H
#define CGTP_TUI_PALETTE_H

#include "json.h"
#include "tui.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct cgtp_word_set {
	char *command;
	char **words;
	size_t n;
} cgtp_word_set;

typedef struct cgtp_commands {
	cgtp_ui_command *v; /* owned copies */
	size_t n;
	cgtp_word_set *sets;
	size_t nsets;
} cgtp_commands;

typedef struct cgtp_palette_item {
	char line[192];    /* what running or inserting it yields */
	const char *label; /* usage, or the line itself */
	const char *help;
	int needs_args; /* an argument is required */
	int has_words;  /* its arguments can be listed */
} cgtp_palette_item;

CGTP_API void cgtp_commands_free(cgtp_commands *c);
CGTP_API cgtp_err cgtp_commands_set(cgtp_commands *c, const cgtp_ui_command *list, size_t count);
CGTP_API cgtp_err cgtp_commands_set_words(cgtp_commands *c, const char *command,
                                          const char *const *words, size_t count);
/*
 * Rows matching `query` (with or without the leading '/'). Returns how many
 * of at most `cap` entries were stored.
 */
CGTP_API size_t cgtp_commands_match(const cgtp_commands *c, const char *query,
                                    cgtp_palette_item *out, size_t cap);
/*
 * Tab on a "/..." line. Returns 0 when nothing is known about it, 1 when
 * `out` holds a longer line, 2 when several choices remain.
 */
CGTP_API int cgtp_commands_complete(const cgtp_commands *c, const char *line, cgtp_buf *out);
/* Case insensitive substring test for ASCII. */
CGTP_API int cgtp_commands_contains(const char *text, const char *part);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_TUI_PALETTE_H */
