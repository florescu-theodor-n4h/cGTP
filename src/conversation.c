/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "conversation.h"

#include <stdlib.h>
#include <string.h>

static char *dup_string(const char *s)
{
	size_t n = strlen(s);
	char *d = malloc(n + 1);

	if (d)
		memcpy(d, s, n + 1);
	return d;
}

cgtp_conversation *cgtp_conversation_new(const char *model)
{
	cgtp_conversation *conv = calloc(1, sizeof *conv);

	if (!conv)
		return NULL;
	conv->title = dup_string(CGTP_DEFAULT_TITLE);
	conv->model = dup_string(model ? model : "");
	conv->draft = dup_string("");
	conv->summary = dup_string("");
	conv->created = time(NULL);
	conv->updated = conv->created;
	if (!conv->title || !conv->model || !conv->draft || !conv->summary) {
		cgtp_conversation_free(conv);
		return NULL;
	}
	return conv;
}

void cgtp_conversation_clear(cgtp_conversation *conv)
{
	size_t i;

	for (i = 0; i < conv->count; i++)
		cgtp_message_free(conv->messages[i]);
	conv->count = 0;
	conv->summary_upto = 0;
	if (conv->summary)
		conv->summary[0] = '\0';
}

void cgtp_conversation_remove(cgtp_conversation *conv, size_t index)
{
	if (!conv || index >= conv->count)
		return;
	cgtp_message_free(conv->messages[index]);
	memmove(conv->messages + index, conv->messages + index + 1,
	        (conv->count - index - 1) * sizeof *conv->messages);
	conv->count--;
	if (index < conv->summary_upto)
		conv->summary_upto--;
}

void cgtp_conversation_free(cgtp_conversation *conv)
{
	if (!conv)
		return;
	cgtp_conversation_clear(conv);
	free(conv->messages);
	free(conv->title);
	free(conv->model);
	free(conv->draft);
	free(conv->summary);
	free(conv);
}

cgtp_err cgtp_conversation_add(cgtp_conversation *conv, cgtp_message *msg)
{
	if (!conv || !msg)
		return CGTP_ERR_INVALID;
	if (conv->count == conv->cap) {
		size_t ncap = conv->cap ? conv->cap * 2 : 16;
		cgtp_message **nm = realloc(conv->messages, ncap * sizeof *nm);

		if (!nm)
			return CGTP_ERR_NOMEM;
		conv->messages = nm;
		conv->cap = ncap;
	}
	conv->messages[conv->count++] = msg;
	if (msg->timestamp > conv->updated)
		conv->updated = msg->timestamp;
	return CGTP_OK;
}

static cgtp_err replace_string(char **field, const char *value)
{
	char *copy = dup_string(value);

	if (!copy)
		return CGTP_ERR_NOMEM;
	free(*field);
	*field = copy;
	return CGTP_OK;
}

cgtp_err cgtp_conversation_set_title(cgtp_conversation *conv, const char *title)
{
	cgtp_err err;

	if (!conv || !title || !*title)
		return CGTP_ERR_INVALID;
	err = replace_string(&conv->title, title);
	if (err == CGTP_OK)
		conv->title_set = 1;
	return err;
}

cgtp_err cgtp_conversation_set_model(cgtp_conversation *conv, const char *model)
{
	if (!conv || !model)
		return CGTP_ERR_INVALID;
	return replace_string(&conv->model, model);
}

cgtp_err cgtp_conversation_set_draft(cgtp_conversation *conv, const char *draft)
{
	if (!conv || !draft)
		return CGTP_ERR_INVALID;
	return replace_string(&conv->draft, draft);
}

cgtp_err cgtp_conversation_set_summary(cgtp_conversation *conv, const char *summary, size_t upto)
{
	cgtp_err err;

	if (!conv || !summary || upto > conv->count)
		return CGTP_ERR_INVALID;
	err = replace_string(&conv->summary, summary);
	if (err == CGTP_OK)
		conv->summary_upto = *summary ? upto : 0;
	return err;
}

cgtp_err cgtp_conversation_auto_title(cgtp_conversation *conv, const char *text, size_t len)
{
	char title[CGTP_TITLE_MAX_COLS * 4 + 8];
	size_t start = 0;
	size_t end;
	size_t n = 0;
	size_t cols = 0;
	int truncated = 0;

	if (!conv || conv->title_set)
		return CGTP_OK;
	while (start < len && (text[start] == ' ' || text[start] == '\t' || text[start] == '\n' ||
	                       text[start] == '\r' || text[start] == '#' || text[start] == '>'))
		start++;
	end = start;
	while (end < len && text[end] != '\n' && text[end] != '\r')
		end++;
	while (end > start && (text[end - 1] == ' ' || text[end - 1] == '\t'))
		end--;
	if (end == start)
		return CGTP_OK;

	while (start < end && cols < CGTP_TITLE_MAX_COLS) {
		unsigned char c = (unsigned char)text[start];
		size_t clen = c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;

		if (start + clen > end)
			break;
		if (c < 0x20 || c == 0x7F) {
			title[n++] = ' ';
		} else {
			memcpy(title + n, text + start, clen);
			n += clen;
		}
		start += clen;
		cols++;
	}
	if (start < end)
		truncated = 1;
	if (truncated) {
		memcpy(title + n, "\xE2\x80\xA6", 3);
		n += 3;
	}
	title[n] = '\0';
	return cgtp_conversation_set_title(conv, title);
}

cgtp_message *cgtp_conversation_last(const cgtp_conversation *conv)
{
	return conv && conv->count > 0 ? conv->messages[conv->count - 1] : NULL;
}
