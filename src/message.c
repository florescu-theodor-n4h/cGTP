/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "message.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *cgtp_role_name(cgtp_role role)
{
	switch (role) {
	case CGTP_ROLE_USER: return "user";
	case CGTP_ROLE_ASSISTANT: return "assistant";
	}
	return "unknown";
}

cgtp_err cgtp_role_parse(const char *name, cgtp_role *role)
{
	if (!name || !role)
		return CGTP_ERR_INVALID;
	if (strcmp(name, "user") == 0)
		*role = CGTP_ROLE_USER;
	else if (strcmp(name, "assistant") == 0)
		*role = CGTP_ROLE_ASSISTANT;
	else
		return CGTP_ERR_PARSE;
	return CGTP_OK;
}

cgtp_message *cgtp_message_new(cgtp_role role, const char *text, size_t len, time_t timestamp)
{
	cgtp_message *msg = calloc(1, sizeof *msg);

	if (!msg)
		return NULL;
	msg->role = role;
	msg->timestamp = timestamp;
	msg->cap = len + 1 > 64 ? len + 1 : 64;
	msg->text = malloc(msg->cap);
	if (!msg->text) {
		free(msg);
		return NULL;
	}
	if (len)
		memcpy(msg->text, text, len);
	msg->text[len] = '\0';
	msg->len = len;
	return msg;
}

void cgtp_message_free(cgtp_message *msg)
{
	if (!msg)
		return;
	free(msg->text);
	free(msg->expanded);
	free(msg);
}

cgtp_err cgtp_message_append(cgtp_message *msg, const char *text, size_t len)
{
	if (msg->len + len + 1 > msg->cap) {
		size_t ncap = (msg->len + len + 1) * 2;
		char *nt = realloc(msg->text, ncap);

		if (!nt)
			return CGTP_ERR_NOMEM;
		msg->text = nt;
		msg->cap = ncap;
	}
	memcpy(msg->text + msg->len, text, len);
	msg->len += len;
	msg->text[msg->len] = '\0';
	return CGTP_OK;
}

char *cgtp_message_splice(const cgtp_message *msg, size_t off, size_t len, const char *repl,
                          size_t repl_len, size_t *out_len)
{
	size_t end;
	size_t total;
	char *out;

	if (!msg || off > msg->len || len > msg->len - off)
		return NULL;
	end = off + len;
	if (!repl) {
		while (end < msg->len && (msg->text[end] == '\n' || msg->text[end] == '\r'))
			end++;
		if (end == msg->len) {
			while (off > 0 && (msg->text[off - 1] == '\n' || msg->text[off - 1] == '\r'))
				off--;
		}
		repl_len = 0;
	}
	total = off + repl_len + (msg->len - end);
	out = malloc(total + 1);
	if (!out)
		return NULL;
	memcpy(out, msg->text, off);
	if (repl_len)
		memcpy(out + off, repl, repl_len);
	memcpy(out + off + repl_len, msg->text + end, msg->len - end);
	out[total] = '\0';
	*out_len = total;
	return out;
}

void cgtp_message_take_text(cgtp_message *msg, char *text, size_t len)
{
	free(msg->text);
	/* An edited message is sent as edited. */
	free(msg->expanded);
	msg->expanded = NULL;
	msg->text = text;
	msg->len = len;
	msg->cap = len + 1;
}

cgtp_err cgtp_message_to_json(const cgtp_message *msg, cgtp_buf *out)
{
	char num[32];
	cgtp_err err;

	if (!msg || !out || !msg->text)
		return CGTP_ERR_INVALID;
	err = cgtp_buf_append_str(out, "{\"role\":");
	if (err == CGTP_OK)
		err = cgtp_json_write_string(out, cgtp_role_name(msg->role), strlen(cgtp_role_name(msg->role)));
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, ",\"content\":");
	if (err == CGTP_OK)
		err = cgtp_json_write_string(out, msg->text, msg->len);
	if (err == CGTP_OK) {
		snprintf(num, sizeof num, ",\"timestamp\":%lld}", (long long)msg->timestamp);
		err = cgtp_buf_append_str(out, num);
	}
	return err;
}

cgtp_err cgtp_message_from_json(const char *json, size_t len, cgtp_message **out)
{
	cgtp_json *root = NULL;
	const cgtp_json *node;
	const char *role_name;
	const char *content;
	size_t content_len = 0;
	cgtp_role role;
	time_t ts = 0;
	cgtp_err err;

	if (!out)
		return CGTP_ERR_INVALID;
	*out = NULL;
	err = cgtp_json_parse(json, len, &root);
	if (err != CGTP_OK)
		return err;

	role_name = cgtp_json_string(cgtp_json_get(root, "role"), NULL);
	content = cgtp_json_string(cgtp_json_get(root, "content"), &content_len);
	node = cgtp_json_get(root, "timestamp");
	if (!role_name || !content || (node && cgtp_json_typeof(node) != CGTP_JSON_NUMBER)) {
		cgtp_json_free(root);
		return CGTP_ERR_PARSE;
	}
	err = cgtp_role_parse(role_name, &role);
	if (err != CGTP_OK) {
		cgtp_json_free(root);
		return err;
	}
	if (node)
		ts = (time_t)cgtp_json_number(node);
	*out = cgtp_message_new(role, content, content_len, ts);
	cgtp_json_free(root);
	return *out ? CGTP_OK : CGTP_ERR_NOMEM;
}
