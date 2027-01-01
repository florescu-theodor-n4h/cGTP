/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Session tools: what the model may ask of the application itself.
 *
 *   request_summary  condense the conversation so far
 *   alert_user       get the user's attention, with a preset message and a
 *                    sound from a small library
 *   request_stop     end the current reply
 *   suggest_delete   propose deleting the conversation; only the user can
 *   subtask          delegate one self-contained question to a fresh model
 *                    request without history or tools
 *   pin_set, pin_list, pin_remove
 *                    keep notes in every request. Notes the user wrote are
 *                    protected: the model may only remove one when a second
 *                    model (the duck) agrees it is dangerous.
 *
 * The tools run on the worker thread and only queue actions; the UI thread
 * drains the queue with cgtp_session_poll() and decides what happens.
 */
#ifndef CGTP_SESSION_H
#define CGTP_SESSION_H

#include "provider.h"
#include "toolhost.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum cgtp_session_kind {
	CGTP_SESSION_SUMMARY = 1,
	CGTP_SESSION_ALERT,
	CGTP_SESSION_STOP,
	CGTP_SESSION_DELETE,
	CGTP_SESSION_PIN_SET,
	CGTP_SESSION_PIN_REMOVE
} cgtp_session_kind;

typedef enum cgtp_alert_level {
	CGTP_ALERT_INFO = 0,
	CGTP_ALERT_WARNING,
	CGTP_ALERT_EMERGENCY
} cgtp_alert_level;

typedef struct cgtp_session_action {
	cgtp_session_kind kind;
	cgtp_alert_level level;
	char sound[16];  /* "none", "bell", "chime" or "alarm" */
	char text[768];  /* message or reason, plain text */
	char name[64];   /* pin name */
	int project;     /* pin: shared by the whole project */
	char *body;      /* pin text, malloc'd; the poller frees it */
} cgtp_session_action;

typedef struct cgtp_session_pin {
	const char *name;
	const char *text;
	int by_user;
	int project;
} cgtp_session_pin;

typedef struct cgtp_session cgtp_session;

/* `provider` may be NULL, which leaves out subtask. Both are borrowed. */
CGTP_API cgtp_err cgtp_session_new(const cgtp_provider_iface *iface, cgtp_provider *provider,
                                   cgtp_session **out);
CGTP_API void cgtp_session_free(cgtp_session *session);
CGTP_API const cgtp_tool_host *cgtp_session_host(cgtp_session *session);

/* UI thread: takes the next queued action; returns 0 when there is none. */
CGTP_API int cgtp_session_poll(cgtp_session *session, cgtp_session_action *out);

/* The text of a preset message, or NULL for an unknown name. */
CGTP_API const char *cgtp_session_preset(const char *name);

/* The pins of the open chat, copied. Call only while no request runs. */
CGTP_API cgtp_err cgtp_session_set_pins(cgtp_session *session, const cgtp_session_pin *pins,
                                        size_t count);
/* A second provider instance that judges removals of user pins; borrowed,
 * NULL refuses them all. */
CGTP_API void cgtp_session_set_duck(cgtp_session *session, cgtp_provider *duck);
/* Tokens used by subtasks and reviews since the last call. */
CGTP_API void cgtp_session_take_usage(cgtp_session *session, cgtp_provider_result *out);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_SESSION_H */
