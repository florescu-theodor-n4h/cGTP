/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Splits message source text into the blocks a user can select, edit,
 * delete and copy: fenced code blocks, and runs of non-blank lines.
 */
#ifndef CGTP_TUI_BLOCKS_H
#define CGTP_TUI_BLOCKS_H

#include <stddef.h>

#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct cgtp_block {
	size_t off; /* byte offset into the source */
	size_t len; /* without the final newline */
	int code;   /* non-zero for a fenced code block */
} cgtp_block;

/* Stores up to `cap` blocks and returns how many the text contains. */
CGTP_API size_t cgtp_blocks_split(const char *text, size_t len, cgtp_block *out, size_t cap);

/* The part worth copying: a code block without its fences, else all of it. */
CGTP_API void cgtp_block_body(const char *text, const cgtp_block *block, size_t *off, size_t *len);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_TUI_BLOCKS_H */
