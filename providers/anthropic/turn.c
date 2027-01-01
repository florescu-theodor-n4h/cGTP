/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "turn.h"

#include <string.h>

static cgtp_err append_string(cgtp_buf *buf, const cgtp_json *value)
{
	size_t len = 0;
	const char *s = cgtp_json_string(value, &len);

	return s ? cgtp_buf_append(buf, s, len) : CGTP_OK;
}

cgtp_err cgtp_turn_start(cgtp_turn *turn, const cgtp_json *event)
{
	const cgtp_json *content = cgtp_json_get(event, "content_block");
	const char *type = cgtp_json_string(cgtp_json_get(content, "type"), NULL);
	cgtp_turn_block *b;
	cgtp_err err = CGTP_OK;

	if (!type || turn->count >= CGTP_TURN_MAX_BLOCKS)
		return CGTP_ERR_PROTOCOL;
	b = &turn->blocks[turn->count++];
	if (strcmp(type, "text") == 0) {
		b->kind = CGTP_TURN_TEXT;
		err = append_string(&b->data, cgtp_json_get(content, "text"));
	} else if (strcmp(type, "tool_use") == 0) {
		b->kind = CGTP_TURN_TOOL_USE;
		err = append_string(&b->id, cgtp_json_get(content, "id"));
		if (err == CGTP_OK)
			err = append_string(&b->name, cgtp_json_get(content, "name"));
	} else if (strcmp(type, "thinking") == 0) {
		b->kind = CGTP_TURN_THINKING;
		err = append_string(&b->data, cgtp_json_get(content, "thinking"));
		if (err == CGTP_OK)
			err = append_string(&b->signature, cgtp_json_get(content, "signature"));
	} else if (strcmp(type, "redacted_thinking") == 0) {
		b->kind = CGTP_TURN_REDACTED;
		err = append_string(&b->data, cgtp_json_get(content, "data"));
	}
	return err;
}

cgtp_err cgtp_turn_delta(cgtp_turn *turn, const cgtp_json *event)
{
	const cgtp_json *delta = cgtp_json_get(event, "delta");
	const char *type = cgtp_json_string(cgtp_json_get(delta, "type"), NULL);
	cgtp_turn_block *b;

	/* Blocks are streamed one after the other. */
	if (!type || turn->count == 0)
		return CGTP_OK;
	b = &turn->blocks[turn->count - 1];
	if (strcmp(type, "text_delta") == 0)
		return append_string(&b->data, cgtp_json_get(delta, "text"));
	if (strcmp(type, "input_json_delta") == 0)
		return append_string(&b->data, cgtp_json_get(delta, "partial_json"));
	if (strcmp(type, "thinking_delta") == 0)
		return append_string(&b->data, cgtp_json_get(delta, "thinking"));
	if (strcmp(type, "signature_delta") == 0)
		return append_string(&b->signature, cgtp_json_get(delta, "signature"));
	return CGTP_OK;
}

static cgtp_err field(cgtp_buf *out, const char *prefix, const cgtp_buf *value)
{
	cgtp_err err = cgtp_buf_append_str(out, prefix);

	if (err == CGTP_OK)
		err = cgtp_json_write_string(out, value->data ? value->data : "", value->len);
	return err;
}

static cgtp_err write_input(cgtp_buf *out, const cgtp_buf *partial)
{
	cgtp_json *input = NULL;
	cgtp_err err;

	if (partial->len == 0)
		return cgtp_buf_append_str(out, "{}");
	err = cgtp_json_parse(partial->data, partial->len, &input);
	if (err != CGTP_OK)
		return err == CGTP_ERR_PARSE ? CGTP_ERR_PROTOCOL : err;
	if (cgtp_json_typeof(input) != CGTP_JSON_OBJECT)
		err = CGTP_ERR_PROTOCOL;
	else
		err = cgtp_json_write(out, input);
	cgtp_json_free(input);
	return err;
}

cgtp_err cgtp_turn_write(const cgtp_turn *turn, cgtp_buf *out)
{
	cgtp_err err = cgtp_buf_append_str(out, "[");
	size_t used = 0;
	size_t i;

	for (i = 0; err == CGTP_OK && i < turn->count; i++) {
		const cgtp_turn_block *b = &turn->blocks[i];

		/* The API rejects empty text blocks. */
		if (b->kind == CGTP_TURN_OTHER || (b->kind == CGTP_TURN_TEXT && b->data.len == 0))
			continue;
		if (used++ > 0)
			err = cgtp_buf_append_str(out, ",");
		if (err != CGTP_OK)
			break;
		switch (b->kind) {
		case CGTP_TURN_TEXT:
			err = field(out, "{\"type\":\"text\",\"text\":", &b->data);
			break;
		case CGTP_TURN_TOOL_USE:
			err = field(out, "{\"type\":\"tool_use\",\"id\":", &b->id);
			if (err == CGTP_OK)
				err = field(out, ",\"name\":", &b->name);
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(out, ",\"input\":");
			if (err == CGTP_OK)
				err = write_input(out, &b->data);
			break;
		case CGTP_TURN_THINKING:
			err = field(out, "{\"type\":\"thinking\",\"thinking\":", &b->data);
			if (err == CGTP_OK)
				err = field(out, ",\"signature\":", &b->signature);
			break;
		case CGTP_TURN_REDACTED:
			err = field(out, "{\"type\":\"redacted_thinking\",\"data\":", &b->data);
			break;
		case CGTP_TURN_OTHER:
			break;
		}
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(out, "}");
	}
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, "]");
	return err;
}

void cgtp_turn_free(cgtp_turn *turn)
{
	size_t i;

	for (i = 0; i < turn->count; i++) {
		cgtp_buf_free(&turn->blocks[i].data);
		cgtp_buf_free(&turn->blocks[i].signature);
		cgtp_buf_free(&turn->blocks[i].id);
		cgtp_buf_free(&turn->blocks[i].name);
	}
	memset(turn, 0, sizeof *turn);
}
