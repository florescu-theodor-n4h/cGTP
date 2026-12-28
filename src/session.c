/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "session.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <threads.h>

#define QUEUE_LEN 16
#define MAX_ALERTS_PER_REPLY 3
#define MAX_SUBTASKS_PER_REPLY 4
#define SUBTASK_LIMIT (32u * 1024u)

struct cgtp_session {
	cgtp_tool_host host;
	const cgtp_provider_iface *iface;
	cgtp_provider *provider;
	mtx_t lock;
	cgtp_session_action queue[QUEUE_LEN];
	size_t head, count;
	/* Worker thread only, reset for every reply. */
	int alerts, emergencies, subtasks;
	cgtp_tool_def defs[5];
	size_t ndefs;
};

static const struct {
	const char *name;
	const char *text;
} presets[] = {
	{ "break", "Consider taking a short break." },
	{ "safety", "Please stop and check that everything is safe before you continue." },
	{ "hardware", "Hardware activity should stop now. Check the connected devices." },
	{ "privacy", "This conversation may contain sensitive personal data." },
	{ "crisis", "If you or someone else is in danger, contact local emergency services now." }
};

static const char reason_schema[] =
	"{\"type\":\"object\",\"properties\":{\"reason\":{\"type\":\"string\"}}}";

static const char alert_schema[] =
	"{\"type\":\"object\",\"properties\":{"
	"\"level\":{\"type\":\"string\",\"enum\":[\"info\",\"warning\",\"emergency\"]},"
	"\"preset\":{\"type\":\"string\",\"enum\":[\"break\",\"safety\",\"hardware\",\"privacy\",\"crisis\"]},"
	"\"message\":{\"type\":\"string\"},"
	"\"sound\":{\"type\":\"string\",\"enum\":[\"none\",\"bell\",\"chime\",\"alarm\"]}},"
	"\"required\":[\"level\"]}";

static const char subtask_schema[] =
	"{\"type\":\"object\",\"properties\":{\"instructions\":{\"type\":\"string\","
	"\"description\":\"A complete, self-contained task; the helper sees nothing else\"}},"
	"\"required\":[\"instructions\"]}";

const char *cgtp_session_preset(const char *name)
{
	size_t i;

	for (i = 0; name && i < sizeof presets / sizeof presets[0]; i++) {
		if (strcmp(name, presets[i].name) == 0)
			return presets[i].text;
	}
	return NULL;
}

/* Model text becomes plain printable text before it reaches the UI. */
static void copy_clean(char *dst, size_t cap, const char *src)
{
	size_t o = 0;

	for (; src && *src && o + 1 < cap; src++) {
		unsigned char c = (unsigned char)*src;

		dst[o++] = c < 0x20 || c == 0x7F ? ' ' : (char)c;
	}
	/* Never end inside a UTF-8 sequence. */
	while (o > 0 && ((unsigned char)dst[o - 1] & 0xC0) == 0x80)
		o--;
	if (o > 0 && ((unsigned char)dst[o - 1] & 0xC0) == 0xC0)
		o--;
	dst[o] = '\0';
}

static int push(cgtp_session *s, const cgtp_session_action *a)
{
	int ok;

	mtx_lock(&s->lock);
	ok = s->count < QUEUE_LEN;
	if (ok) {
		s->queue[(s->head + s->count) % QUEUE_LEN] = *a;
		s->count++;
	}
	mtx_unlock(&s->lock);
	return ok;
}

int cgtp_session_poll(cgtp_session *s, cgtp_session_action *out)
{
	int got;

	if (!s)
		return 0;
	mtx_lock(&s->lock);
	got = s->count > 0;
	if (got) {
		*out = s->queue[s->head];
		s->head = (s->head + 1) % QUEUE_LEN;
		s->count--;
	}
	mtx_unlock(&s->lock);
	return got;
}

static const cgtp_tool_def *session_prepare(void *self, cgtp_cancel_fn cancelled, void *cancel_data,
                                            cgtp_notice_fn notice, void *notice_data, size_t *count)
{
	cgtp_session *s = self;

	(void)cancelled;
	(void)cancel_data;
	(void)notice;
	(void)notice_data;
	s->alerts = 0;
	s->emergencies = 0;
	s->subtasks = 0;
	*count = s->ndefs;
	return s->defs;
}

static cgtp_err session_preview(void *self, const char *name, const char *input, char **text)
{
	(void)self;
	(void)name;
	(void)input;
	*text = NULL;
	return CGTP_OK;
}

struct collect {
	cgtp_buf *out;
	cgtp_cancel_fn cancelled;
	void *cancel_data;
	int overflow;
};

static void collect_text(void *userdata, const char *text, size_t len)
{
	struct collect *c = userdata;

	if (c->out->len + len > SUBTASK_LIMIT || cgtp_buf_append(c->out, text, len) != CGTP_OK)
		c->overflow = 1;
}

static int collect_cancelled(void *userdata)
{
	struct collect *c = userdata;

	return c->overflow || (c->cancelled && c->cancelled(c->cancel_data));
}

static cgtp_err subtask(cgtp_session *s, const char *instructions, cgtp_cancel_fn cancelled,
                        void *cancel_data, cgtp_buf *out, int *is_error)
{
	cgtp_chat_message msg;
	cgtp_chat_request req;
	cgtp_provider_callbacks cb;
	cgtp_provider_result res;
	struct collect c;
	cgtp_err err;

	memset(&msg, 0, sizeof msg);
	memset(&req, 0, sizeof req);
	memset(&cb, 0, sizeof cb);
	msg.role = "user";
	msg.text = instructions;
	msg.len = strlen(instructions);
	req.messages = &msg;
	req.count = 1;
	req.system_prompt = "You complete one self-contained subtask for another assistant. "
	                    "Answer directly and concisely; you cannot ask questions.";
	c.out = out;
	c.cancelled = cancelled;
	c.cancel_data = cancel_data;
	c.overflow = 0;
	cb.userdata = &c;
	cb.on_text = collect_text;
	cb.is_cancelled = collect_cancelled;
	/* Tools run between the model's turns, so the provider is idle here. */
	err = s->iface->send(s->provider, &req, &cb, &res);
	if (err == CGTP_ERR_CANCELLED && c.overflow) {
		err = cgtp_buf_append_str(out, "\n[subtask output truncated]");
	} else if (err != CGTP_OK && err != CGTP_ERR_CANCELLED) {
		*is_error = 1;
		cgtp_buf_reset(out);
		err = cgtp_buf_append_str(out, "Subtask failed: ");
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(out, res.message[0] ? res.message : "unknown error");
	}
	return err;
}

static cgtp_err session_call(void *self, const char *name, const char *input,
                             cgtp_cancel_fn cancelled, void *cancel_data, cgtp_buf *out,
                             int *is_error)
{
	cgtp_session *s = self;
	cgtp_session_action a;
	cgtp_json *in = NULL;
	const char *text;
	cgtp_err err = CGTP_OK;

	*is_error = 1;
	if (cgtp_json_parse(input, strlen(input), &in) != CGTP_OK)
		return cgtp_buf_append_str(out, "Refused: invalid input");
	memset(&a, 0, sizeof a);
	strcpy(a.sound, "none");
	if (strcmp(name, "subtask") == 0) {
		text = cgtp_json_string(cgtp_json_get(in, "instructions"), NULL);
		if (!s->provider || !text || !*text)
			err = cgtp_buf_append_str(out, "Refused: instructions are required");
		else if (++s->subtasks > MAX_SUBTASKS_PER_REPLY)
			err = cgtp_buf_append_str(out, "Refused: too many subtasks in this reply");
		else {
			*is_error = 0;
			err = subtask(s, text, cancelled, cancel_data, out, is_error);
		}
		cgtp_json_free(in);
		return err;
	}
	text = cgtp_json_string(cgtp_json_get(in, "reason"), NULL);
	if (strcmp(name, "request_summary") == 0) {
		a.kind = CGTP_SESSION_SUMMARY;
	} else if (strcmp(name, "request_stop") == 0) {
		a.kind = CGTP_SESSION_STOP;
	} else if (strcmp(name, "suggest_delete") == 0) {
		a.kind = CGTP_SESSION_DELETE;
	} else if (strcmp(name, "alert_user") == 0) {
		const char *level = cgtp_json_string(cgtp_json_get(in, "level"), NULL);
		const char *sound = cgtp_json_string(cgtp_json_get(in, "sound"), NULL);
		const char *preset = cgtp_session_preset(cgtp_json_string(cgtp_json_get(in, "preset"), NULL));
		const char *message = cgtp_json_string(cgtp_json_get(in, "message"), NULL);

		a.kind = CGTP_SESSION_ALERT;
		a.level = level && strcmp(level, "emergency") == 0 ? CGTP_ALERT_EMERGENCY :
		          level && strcmp(level, "warning") == 0 ? CGTP_ALERT_WARNING : CGTP_ALERT_INFO;
		if (sound && (strcmp(sound, "bell") == 0 || strcmp(sound, "chime") == 0 ||
		              strcmp(sound, "alarm") == 0))
			snprintf(a.sound, sizeof a.sound, "%s", sound);
		if (!preset && (!message || !*message)) {
			cgtp_json_free(in);
			return cgtp_buf_append_str(out, "Refused: give a preset or a message");
		}
		if (++s->alerts > MAX_ALERTS_PER_REPLY ||
		    (a.level == CGTP_ALERT_EMERGENCY && ++s->emergencies > 1)) {
			cgtp_json_free(in);
			return cgtp_buf_append_str(out, "Refused: too many alerts in this reply");
		}
		snprintf(a.text, sizeof a.text, "%s%s%s", preset ? preset : "",
		         preset && message && *message ? " " : "", message ? message : "");
		copy_clean(a.text, sizeof a.text, a.text);
		text = NULL;
	} else {
		cgtp_json_free(in);
		return cgtp_buf_append_str(out, "Refused: unknown tool");
	}
	if (text)
		copy_clean(a.text, sizeof a.text, text);
	cgtp_json_free(in);
	if (!push(s, &a))
		return cgtp_buf_append_str(out, "Refused: too many pending requests");
	*is_error = 0;
	switch (a.kind) {
	case CGTP_SESSION_SUMMARY:
		return cgtp_buf_append_str(out, "A summary will be made when this reply ends.");
	case CGTP_SESSION_STOP:
		return cgtp_buf_append_str(out, "The reply will be stopped.");
	case CGTP_SESSION_DELETE:
		return cgtp_buf_append_str(out, "The user was asked; only they can delete the conversation.");
	case CGTP_SESSION_ALERT:
		break;
	}
	return cgtp_buf_append_str(out, "The user was alerted.");
}

cgtp_err cgtp_session_new(const cgtp_provider_iface *iface, cgtp_provider *provider,
                          cgtp_session **out)
{
	cgtp_session *s;

	*out = NULL;
	s = calloc(1, sizeof *s);
	if (!s)
		return CGTP_ERR_NOMEM;
	if (mtx_init(&s->lock, mtx_plain) != thrd_success) {
		free(s);
		return CGTP_ERR_INTERNAL;
	}
	s->iface = iface;
	s->provider = iface ? provider : NULL;
	s->defs[0].name = "request_summary";
	s->defs[0].description = "Ask the application to summarise the conversation so far, when "
	                         "the context has become long or confusing. Older messages stay "
	                         "visible to the user but are replaced by the summary for you.";
	s->defs[0].schema_json = reason_schema;
	s->defs[1].name = "alert_user";
	s->defs[1].description = "Get the user's attention: info, warning or emergency (full screen). "
	                         "Use emergency only for real danger to people or equipment.";
	s->defs[1].schema_json = alert_schema;
	s->defs[2].name = "request_stop";
	s->defs[2].description = "End the current reply now, for example when continuing would be "
	                         "unsafe.";
	s->defs[2].schema_json = reason_schema;
	s->defs[3].name = "suggest_delete";
	s->defs[3].description = "Suggest that the user deletes this conversation (for example "
	                         "after sharing secrets); the user decides.";
	s->defs[3].schema_json = reason_schema;
	s->ndefs = 4;
	if (s->provider) {
		s->defs[4].name = "subtask";
		s->defs[4].description = "Delegate a self-contained question to a fresh helper model "
		                         "without this conversation or tools, and get its answer.";
		s->defs[4].schema_json = subtask_schema;
		s->ndefs = 5;
	}
	s->host.self = s;
	s->host.prepare = session_prepare;
	s->host.preview = session_preview;
	s->host.call = session_call;
	*out = s;
	return CGTP_OK;
}

void cgtp_session_free(cgtp_session *s)
{
	if (!s)
		return;
	mtx_destroy(&s->lock);
	free(s);
}

const cgtp_tool_host *cgtp_session_host(cgtp_session *s)
{
	return s ? &s->host : NULL;
}
