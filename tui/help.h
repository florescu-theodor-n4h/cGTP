/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * The rows of the F1 help: keys and commands, narrowed by what is typed.
 */
#ifndef CGTP_TUI_HELP_H
#define CGTP_TUI_HELP_H

#include "palette.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CGTP_HELP_MAX 160

typedef struct cgtp_help_row {
	const char *keys;    /* NULL: a section heading */
	const char *text;
	const char *command; /* "/name" when the row is a command */
} cgtp_help_row;

/* Fills at most `cap` rows and returns how many. */
CGTP_API size_t cgtp_help_rows(const cgtp_commands *commands, const char *query,
                               cgtp_help_row *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif
