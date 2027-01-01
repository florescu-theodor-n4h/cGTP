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

#include "clipsink.h"
#include "module.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CGTP_TUI_IFACE_VERSION 6u

typedef enum cgtp_ui_role {
	CGTP_UI_USER = 0,
	CGTP_UI_ASSISTANT = 1,
	CGTP_UI_INFO = 2 /* local, never sent to the model */
} cgtp_ui_role;

typedef enum cgtp_ui_event_type {
	CGTP_UI_EV_NONE = 0,
	CGTP_UI_EV_SUBMIT,  /* text: the message, context: pinned blocks or NULL */
	CGTP_UI_EV_CANCEL,  /* interrupt the running generation */
	CGTP_UI_EV_QUIT,
	CGTP_UI_EV_NEW,     /* start a new conversation */
	CGTP_UI_EV_SWITCH,  /* id: conversation to open */
	CGTP_UI_EV_DELETE,  /* id: conversation to delete */
	/* message, offset, length: a block; text: replacement, NULL to delete */
	CGTP_UI_EV_EDIT_BLOCK,
	CGTP_UI_EV_APPROVAL, /* id: non-zero when the user allowed the request */
	/* text: file name; context: content to save, NULL for the whole chat;
	 * id: non-zero to overwrite an existing file */
	CGTP_UI_EV_SAVE,
	CGTP_UI_EV_SUSPEND, /* Ctrl+Z: save state, then call suspend() */
	CGTP_UI_EV_PASTE,   /* text: a large paste to keep; answer with insert_input */
	CGTP_UI_EV_PAUSE,   /* Pause key: stop the reply, or resume a paused one */
	CGTP_UI_EV_ANSWER   /* id: non-zero for yes, after ask_yes_no() */
} cgtp_ui_event_type;

typedef struct cgtp_ui_event {
	cgtp_ui_event_type type;
	const char *text; /* valid until the next poll() or close() */
	const char *context;
	int64_t id;
	size_t message; /* index, not counting CGTP_UI_INFO messages */
	size_t offset, length;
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
	const char *clipboard; /* "auto", "osc52", "xterm", "wayland" or "x11" */
	const cgtp_clip_iface *x11_clipboard; /* optional, borrowed */
	int mouse;    /* terminal mouse support */
	int web_port; /* for the web front end */
	/* Where copying writes: "primary", "clipboard" or "both" (NULL). */
	const char *selection;
} cgtp_tui_options;

/* A command for the palette and for Tab completion. */
typedef struct cgtp_ui_command {
	const char *name;  /* "/model" */
	/* "/model NAME"; an argument outside [] makes Enter insert, not run. */
	const char *usage; /* may be NULL */
	const char *help;  /* one line, may be NULL */
} cgtp_ui_command;

typedef enum cgtp_ui_agent_state {
	CGTP_UI_AGENT_IDLE = 0,
	CGTP_UI_AGENT_WORKING,
	CGTP_UI_AGENT_WAITING,
	CGTP_UI_AGENT_DONE,
	CGTP_UI_AGENT_FAILED
} cgtp_ui_agent_state;

typedef struct cgtp_ui_agent {
	const char *name;
	cgtp_ui_agent_state state;
} cgtp_ui_agent;

typedef struct cgtp_tui cgtp_tui;

/* Window state kept across sessions. */
typedef struct cgtp_ui_view {
	long scroll; /* rows scrolled up from the bottom */
	int sidebar;
} cgtp_ui_view;

/* A program that takes over the terminal; returns its exit status. */
typedef int (*cgtp_ui_foreground_fn)(void *userdata);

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
	/* Shows `body` full screen until the user answers with an APPROVAL
	 * event. A NULL body closes the dialog. */
	cgtp_err (*ask_approval)(cgtp_tui *tui, const char *title, const char *body);
	/* The unsent prompt. The result is valid until the next call. */
	const char *(*get_draft)(cgtp_tui *tui);
	cgtp_err (*set_draft)(cgtp_tui *tui, const char *text);
	void (*get_view)(cgtp_tui *tui, cgtp_ui_view *view);
	/* Applies after the messages of the chat were added. */
	void (*set_view)(cgtp_tui *tui, const cgtp_ui_view *view);
	/* Gives the terminal back and stops the process until it is resumed. */
	void (*suspend)(cgtp_tui *tui);
	/* level 0 info, 1 warning, 2 emergency (must be acknowledged);
	 * sound "none", "bell", "chime" or "alarm". `text` is plain text. */
	void (*alert)(cgtp_tui *tui, int level, const char *sound, const char *text);
	/* Highlights matches of a cgtp_match pattern; NULL clears it. */
	void (*set_search)(cgtp_tui *tui, const char *pattern);
	/* Inserts text at the cursor of the prompt. */
	cgtp_err (*insert_input)(cgtp_tui *tui, const char *text);
	/* Lists are copied; a count of zero empties them. */
	cgtp_err (*set_commands)(cgtp_tui *tui, const cgtp_ui_command *list, size_t count);
	/* Argument words of one command, such as the models of "/model". */
	cgtp_err (*set_completions)(cgtp_tui *tui, const char *command, const char *const *words,
	                            size_t count);
	/* Prompt history of the open chat, oldest first. */
	cgtp_err (*history_add)(cgtp_tui *tui, const char *text);
	void (*history_clear)(cgtp_tui *tui);
	/* Asks until answered with an ANSWER event; NULL withdraws it. */
	cgtp_err (*ask_yes_no)(cgtp_tui *tui, const char *question);
	cgtp_err (*set_agents)(cgtp_tui *tui, const cgtp_ui_agent *list, size_t count);
	/* Leaves the screen to `fn` and returns once the user has read what it
	 * printed. NULL when the front end has no terminal to give away. */
	cgtp_err (*run_foreground)(cgtp_tui *tui, cgtp_ui_foreground_fn fn, void *userdata);
} cgtp_tui_iface;

#ifdef __cplusplus
}
#endif

#endif /* CGTP_TUI_H */
