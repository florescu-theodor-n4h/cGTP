/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Terminal user interface module ABI. All terminal state lives behind this
 * interface; the application core never touches the terminal directly.
 *
 * Threading: every call must be made from the same (UI) thread. Background
 * threads hand their results to the UI thread through the application's
 * event queue.
 */
#ifndef CGTP_TUI_H
#define CGTP_TUI_H

#include <stdint.h>
#include <time.h>

#include "module.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CGTP_TUI_IFACE_VERSION 1u

typedef enum cgtp_ui_role {
	CGTP_UI_USER = 0,
	CGTP_UI_ASSISTANT = 1,
	CGTP_UI_INFO = 2 /* local, never sent to the model */
} cgtp_ui_role;

typedef enum cgtp_ui_event_type {
	CGTP_UI_EV_NONE = 0,
	CGTP_UI_EV_SUBMIT,  /* text: the message the user entered */
	CGTP_UI_EV_CANCEL,  /* interrupt the running generation */
	CGTP_UI_EV_QUIT,
	CGTP_UI_EV_NEW,     /* start a new conversation */
	CGTP_UI_EV_SWITCH,  /* id: conversation to open */
	CGTP_UI_EV_DELETE   /* id: conversation to delete */
} cgtp_ui_event_type;

typedef struct cgtp_ui_event {
	cgtp_ui_event_type type;
	const char *text; /* valid until the next poll() or close() */
	int64_t id;
} cgtp_ui_event;

typedef struct cgtp_ui_conv {
	int64_t id;
	const char *title;
	time_t updated;
	size_t messages;
} cgtp_ui_conv;

typedef struct cgtp_tui_options {
	const char *theme; /* "dark" or "light" */
	int show_sidebar;
} cgtp_tui_options;

typedef struct cgtp_tui cgtp_tui;

typedef struct cgtp_tui_iface {
	cgtp_err (*open)(const cgtp_tui_options *options, cgtp_tui **out);
	void (*close)(cgtp_tui *tui);

	/* Waits up to timeout_ms for input, redraws when needed. Returns 1 and
	 * fills `ev` when the user triggered an application level event. */
	int (*poll)(cgtp_tui *tui, int timeout_ms, cgtp_ui_event *ev);

	void (*clear_messages)(cgtp_tui *tui);
	cgtp_err (*add_message)(cgtp_tui *tui, cgtp_ui_role role, const char *text, size_t len,
	                        time_t when);
	cgtp_err (*append_to_last)(cgtp_tui *tui, const char *text, size_t len);

	/* Error / informational banner below the conversation; NULL clears it. */
	void (*set_notice)(cgtp_tui *tui, const char *message);
	/* Text shown on the left of the status bar. */
	void (*set_status)(cgtp_tui *tui, const char *text);
	/* Shows the activity indicator and lets Esc/Ctrl+C cancel. */
	void (*set_busy)(cgtp_tui *tui, int busy);
	cgtp_err (*set_conversations)(cgtp_tui *tui, const cgtp_ui_conv *list, size_t count,
	                              int64_t active);
	void (*redraw)(cgtp_tui *tui);
} cgtp_tui_iface;

#ifdef __cplusplus
}
#endif

#endif /* CGTP_TUI_H */
