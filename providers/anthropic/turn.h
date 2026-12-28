/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Reassembles the content blocks of a streamed turn so it can be sent back
 * unchanged, as the API requires when tool results follow.
 */
#ifndef CGTP_ANTHROPIC_TURN_H
#define CGTP_ANTHROPIC_TURN_H

#include "json.h"

#define CGTP_TURN_MAX_BLOCKS 64

typedef enum cgtp_turn_kind {
	CGTP_TURN_OTHER = 0,
	CGTP_TURN_TEXT,
	CGTP_TURN_TOOL_USE,
	CGTP_TURN_THINKING,
	CGTP_TURN_REDACTED
} cgtp_turn_kind;

typedef struct cgtp_turn_block {
	cgtp_turn_kind kind;
	cgtp_buf data;      /* text, thinking, partial input JSON or redacted data */
	cgtp_buf signature;
	cgtp_buf id;
	cgtp_buf name;
} cgtp_turn_block;

typedef struct cgtp_turn {
	cgtp_turn_block blocks[CGTP_TURN_MAX_BLOCKS];
	size_t count;
} cgtp_turn;

/* Handle the parsed data of content_block_start and content_block_delta. */
cgtp_err cgtp_turn_start(cgtp_turn *turn, const cgtp_json *event);
cgtp_err cgtp_turn_delta(cgtp_turn *turn, const cgtp_json *event);
/* Serialises the blocks as a content array. */
cgtp_err cgtp_turn_write(const cgtp_turn *turn, cgtp_buf *out);
void cgtp_turn_free(cgtp_turn *turn);

#endif /* CGTP_ANTHROPIC_TURN_H */
