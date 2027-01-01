/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Minimal Athena widget front end with a TempleOS look: white paper, blue
 * fixed width text and a row of buttons. It implements the same interface
 * as the terminal UI. Unicode goes through Athena's international mode, so
 * a UTF-8 locale and iso10646 fonts are needed.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <X11/Intrinsic.h>
#include <X11/StringDefs.h>
#include <X11/Shell.h>
#include <X11/Xatom.h>
#include <X11/Xaw/AsciiText.h>
#include <X11/Xaw/Box.h>
#include <X11/Xaw/Command.h>
#include <X11/Xaw/Label.h>
#include <X11/Xaw/MenuButton.h>
#include <X11/Xaw/Paned.h>
#include <X11/Xaw/SimpleMenu.h>
#include <X11/Xaw/SmeBSB.h>
#include <X11/Xaw/Text.h>
#include <X11/Xaw/TextSrc.h>

#include "editor.h"
#include "i18n.h"
#include "json.h"
#include "match.h"
#include "tui.h"
#include "x11_pictures.h"

#define XDND_VERSION 5
#define DROP_LIMIT (64 * 1024)
#define ROBOT 16

struct message {
	cgtp_ui_role role;
	cgtp_buf text;
};

enum button {
	B_SEND, B_STOP, B_NEW, B_PREV, B_NEXT, B_DELETE, B_COPY, B_PICTURES, B_RUN, B_DENY, B_QUIT,
	B_COUNT
};

static const char *const button_names[B_COUNT] = {
	"Send", "Stop", "New", "Prev", "Next", "Delete", "Copy", "Pictures", "Run", "Deny", "Quit"
};

struct cgtp_tui {
	XtAppContext app;
	Display *display;
	Widget shell, transcript, status, input, buttons[B_COUNT];
	Widget find, found;
	cgtp_match *hl;
	char *shown;      /* what the transcript displays */
	size_t find_from; /* byte offset where the next match starts */
	int locked;
	XawTextPosition kept;
	Window drag_source;
	char *find_text;

	struct message *msgs;
	size_t nmsgs, cap;
	int64_t *convs;
	size_t nconvs;
	int64_t active;
	char *notice;
	char *approval; /* text under review, NULL when none */
	char *question; /* yes or no, NULL when none */
	char *event_text;
	char *clip;    /* CLIPBOARD */
	char *primary; /* PRIMARY */
	unsigned targets;
	cgtp_editor history;
	char *cleared; /* prompt removed by Ctrl+G */
	Widget paned, agent_box, *agents;
	Pixmap *robots;
	size_t nagents;
	int dirty;
	int timed_out;
	int confirm_delete;
	cgtp_x11_pictures *pictures;

	cgtp_ui_event_type pending;
	int64_t pending_id;
};

/* Xt actions carry no user data; there is one window per process. */
static struct cgtp_tui *instance;
/* Lets the front end load its optional picture decoder on demand. */
static cgtp_loader *module_host;

static cgtp_err x_init(cgtp_loader *host)
{
	module_host = host;
	return CGTP_OK;
}

static String fallback[] = {
	"*international: True",
	"*fontSet: -misc-fixed-medium-r-normal--18-*-*-*-*-*-*-*,-misc-fixed-*-*-*-*-*-*-*-*-*-*-*-*,*",
	"*background: #ffffff",
	"*foreground: #0000aa",
	"*borderColor: #0000aa",
	"*title.background: #0000aa",
	"*title.foreground: #ffffff",
	"*title.label: cGTP  *  In the beginning was the prompt",
	"*Command.background: #ffff55",
	"*Text*Scrollbar.foreground: #00aaaa",
	"*ShapeStyle: Rectangle",
	"*showGrip: False",
	"*SimpleMenu.background: #ffff55",
	"*SimpleMenu*foreground: #0000aa",
	"*MenuButton.background: #ffff55",
	"*found.label:      ",
	NULL
};

static char *dup_string(const char *s)
{
	char *d = malloc(strlen(s) + 1);

	if (d)
		strcpy(d, s);
	return d;
}

static size_t characters(const char *s)
{
	size_t n = 0;

	for (; *s; s++)
		n += ((unsigned char)*s & 0xC0) != 0x80;
	return n;
}

/* Model text is untrusted: control characters become '?'. */
static void set_text(Widget w, const char *utf8, size_t len)
{
	char *clean = malloc(len + 1);
	size_t i;

	if (!clean)
		return;
	for (i = 0; i < len; i++) {
		unsigned char c = (unsigned char)utf8[i];

		clean[i] = c == 0x7F || (c < 0x20 && c != '\n' && c != '\t') ? '?' : (char)c;
	}
	clean[len] = '\0';
	XtVaSetValues(w, XtNstring, clean, NULL);
	XawTextSetInsertionPoint(w, (XawTextPosition)characters(clean));
	free(clean);
}

/* Character position of byte offset `n`, as Athena counts in UTF-8. */
static XawTextPosition position(const char *s, size_t n)
{
	XawTextPosition p = 0;
	size_t i;

	for (i = 0; i < n && s[i]; i++)
		p += ((unsigned char)s[i] & 0xC0) != 0x80;
	return p;
}

/* Selects the next match from `tui->find_from`, wrapping at the end. */
static void show_match(cgtp_tui *tui)
{
	char label[64];
	size_t len;
	size_t start;
	size_t end;

	if (!tui->hl || !tui->shown) {
		XtVaSetValues(tui->found, XtNlabel, "      ", NULL);
		return;
	}
	len = strlen(tui->shown);
	if (!cgtp_match_find(tui->hl, tui->shown, len, tui->find_from, &start, &end) &&
	    !cgtp_match_find(tui->hl, tui->shown, len, 0, &start, &end)) {
		XawTextUnsetSelection(tui->transcript);
		XtVaSetValues(tui->found, XtNlabel, "0 found", NULL);
		return;
	}
	tui->find_from = start;
	XawTextSetInsertionPoint(tui->transcript, position(tui->shown, start));
	XawTextSetSelection(tui->transcript, position(tui->shown, start), position(tui->shown, end));
	snprintf(label, sizeof label, "%zu found", cgtp_match_count(tui->hl, tui->shown, len));
	XtVaSetValues(tui->found, XtNlabel, label, NULL);
}

static void set_pattern(cgtp_tui *tui, const char *pattern)
{
	cgtp_match_free(tui->hl);
	tui->hl = NULL;
	if (pattern && *pattern)
		(void)cgtp_match_new(pattern, &tui->hl);
	tui->find_from = 0;
	show_match(tui);
}

static void find_changed(Widget w, XtPointer client, XtPointer call)
{
	cgtp_tui *tui = client;
	String s = NULL;

	(void)w;
	(void)call;
	XtVaGetValues(tui->find, XtNstring, &s, NULL);
	set_pattern(tui, s);
}

static void find_next(cgtp_tui *tui)
{
	if (tui->hl && tui->shown && tui->shown[tui->find_from])
		tui->find_from++;
	show_match(tui);
}

static void render(cgtp_tui *tui)
{
	cgtp_buf all;
	size_t i;

	tui->dirty = 0;
	if (tui->approval) {
		set_text(tui->transcript, tui->approval, strlen(tui->approval));
		XawTextSetInsertionPoint(tui->transcript, 0);
		return;
	}
	cgtp_buf_init(&all);
	for (i = 0; i < tui->nmsgs; i++) {
		const struct message *m = &tui->msgs[i];

		cgtp_buf_append_str(&all, m->role == CGTP_UI_USER ? "\nC:/You> " :
		                          m->role == CGTP_UI_INFO ? "\nC:/cGTP> " : "\nC:/Oracle> ");
		cgtp_buf_append(&all, m->text.data ? m->text.data : "", m->text.len);
		cgtp_buf_append_str(&all, "\n");
	}
	if (tui->notice) {
		cgtp_buf_append_str(&all, "\n*** ");
		cgtp_buf_append_str(&all, tui->notice);
		cgtp_buf_append_str(&all, " ***\n");
	}
	if (tui->question) {
		cgtp_buf_append_str(&all, "\n*** ");
		cgtp_buf_append_str(&all, tui->question);
		cgtp_buf_append_str(&all, " ***\n");
	}
	if (tui->locked)
		tui->kept = XawTextGetInsertionPoint(tui->transcript);
	set_text(tui->transcript, all.data ? all.data : "", all.len);
	if (tui->locked)
		XawTextSetInsertionPoint(tui->transcript, tui->kept);
	free(tui->shown);
	tui->shown = all.data ? cgtp_buf_steal(&all, NULL) : NULL;
	if (tui->hl)
		show_match(tui);
	cgtp_buf_free(&all);
}

static const char *input_string(cgtp_tui *tui)
{
	String s = NULL;

	XtVaGetValues(tui->input, XtNstring, &s, NULL);
	return s ? s : "";
}

static void request(cgtp_tui *tui, cgtp_ui_event_type type, int64_t id)
{
	tui->pending = type;
	tui->pending_id = id;
}

static void submit(cgtp_tui *tui)
{
	const char *s = input_string(tui);

	if (tui->approval || tui->question || s[strspn(s, " \t\n")] == '\0')
		return;
	free(tui->event_text);
	tui->event_text = dup_string(s);
	if (!tui->event_text)
		return;
	(void)cgtp_editor_history_add(&tui->history, tui->event_text);
	XtVaSetValues(tui->input, XtNstring, "", NULL);
	request(tui, CGTP_UI_EV_SUBMIT, 0);
}

static void adjacent(cgtp_tui *tui, int dir)
{
	size_t i;

	for (i = 0; i < tui->nconvs; i++) {
		if (tui->convs[i] == tui->active) {
			if ((dir < 0 && i > 0) || (dir > 0 && i + 1 < tui->nconvs))
				request(tui, CGTP_UI_EV_SWITCH, tui->convs[dir < 0 ? i - 1 : i + 1]);
			return;
		}
	}
	/* An unsaved chat is not listed. */
	if (tui->nconvs > 0)
		request(tui, CGTP_UI_EV_SWITCH, tui->convs[0]);
}

static Boolean give_selection(Widget w, Atom *selection, Atom *target, Atom *type, XtPointer *value,
                              unsigned long *length, int *format)
{
	Atom utf8 = XInternAtom(XtDisplay(w), "UTF8_STRING", False);
	const char *text = *selection == XA_PRIMARY ? instance->primary : instance->clip;
	char *copy;

	if (!text || (*target != utf8 && *target != XA_STRING))
		return False;
	copy = XtNewString(text);
	*type = *target;
	*value = copy;
	*length = strlen(copy);
	*format = 8;
	return True;
}

static void own_clipboard(cgtp_tui *tui, const char *text)
{
	if (tui->targets & CGTP_SEL_CLIPBOARD) {
		free(tui->clip);
		tui->clip = dup_string(text);
		XtOwnSelection(tui->shell, XInternAtom(tui->display, "CLIPBOARD", False), CurrentTime,
		               give_selection, NULL, NULL);
	}
	if (tui->targets & CGTP_SEL_PRIMARY) {
		free(tui->primary);
		tui->primary = dup_string(text);
		XtOwnSelection(tui->shell, XA_PRIMARY, CurrentTime, give_selection, NULL, NULL);
	}
}

static void copy_reply(cgtp_tui *tui)
{
	size_t i = tui->nmsgs;

	while (i > 0) {
		const struct message *m = &tui->msgs[--i];

		if (m->role != CGTP_UI_ASSISTANT || !m->text.data)
			continue;
		own_clipboard(tui, m->text.data);
		return;
	}
}

/* Menu entries act as if the user typed the command. */
static void send_command(cgtp_tui *tui, const char *command)
{
	free(tui->event_text);
	tui->event_text = dup_string(command);
	if (tui->event_text)
		request(tui, CGTP_UI_EV_SUBMIT, 0);
}

static const struct {
	const char *menu, *label, *command; /* command NULL: a prompt action */
} menu_entries[] = {
	{ "Prompt", "Copy prompt", NULL },
	{ "Prompt", "Copy and clear", NULL },
	{ "Prompt", "Clear", NULL },
	{ "Prompt", "Copy target", NULL },
	{ "Money", "Cost...", "/cost" },
	{ "Money", "Budget...", "/budget" },
	{ "Money", "Activity...", "/stats" },
	{ "Tools", "Changes", "/changes" },
	{ "Tools", "Diff", "/diff" },
	{ "Tools", "Pins", "/pins" },
	{ "Tools", "IDE on/off", "/ide" },
	{ "Tools", "Help", "/help" }
};

#define MENU_ENTRIES (sizeof menu_entries / sizeof menu_entries[0])

static void clear_prompt(cgtp_tui *tui)
{
	if (!*input_string(tui))
		return;
	free(tui->cleared);
	tui->cleared = dup_string(input_string(tui));
	if (!tui->cleared)
		return;
	XtVaSetValues(tui->input, XtNstring, "", NULL);
	XtVaSetValues(tui->status, XtNlabel, T("Prompt cleared, Ctrl+_ restores it"), NULL);
}

/* Cycles both, primary, clipboard. */
static void cycle_targets(cgtp_tui *tui)
{
	char label[96];

	tui->targets = tui->targets == CGTP_SEL_PRIMARY ? CGTP_SEL_CLIPBOARD :
	               tui->targets == CGTP_SEL_CLIPBOARD ? CGTP_SEL_CLIPBOARD | CGTP_SEL_PRIMARY :
	               CGTP_SEL_PRIMARY;
	snprintf(label, sizeof label, T("Copying to: %s"),
	         tui->targets == CGTP_SEL_PRIMARY ? "primary" :
	         tui->targets == CGTP_SEL_CLIPBOARD ? "clipboard" : "both");
	XtVaSetValues(tui->status, XtNlabel, label, NULL);
}

static void menu_chosen(Widget w, XtPointer client, XtPointer call)
{
	cgtp_tui *tui = instance;
	size_t i = (size_t)(long)client;

	(void)w;
	(void)call;
	if (menu_entries[i].command) {
		send_command(tui, menu_entries[i].command);
		return;
	}
	if (i == 3) {
		cycle_targets(tui);
		return;
	}
	if (i < 2 && *input_string(tui))
		own_clipboard(tui, input_string(tui));
	if (i > 0)
		clear_prompt(tui);
}

static void create_menus(cgtp_tui *tui, Widget box)
{
	size_t i;
	Widget menu = NULL;

	for (i = 0; i < MENU_ENTRIES; i++) {
		Widget entry;

		if (i == 0 || strcmp(menu_entries[i].menu, menu_entries[i - 1].menu) != 0) {
			Widget button = XtVaCreateManagedWidget(menu_entries[i].menu, menuButtonWidgetClass,
			                                        box, XtNmenuName, "menu", NULL);

			menu = XtVaCreatePopupShell("menu", simpleMenuWidgetClass, button, NULL);
		}
		entry = XtVaCreateManagedWidget(menu_entries[i].label, smeBSBObjectClass, menu, NULL);
		XtAddCallback(entry, XtNcallback, menu_chosen, (XtPointer)(long)i);
	}
	(void)tui;
}

static int hex(char c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
	       c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* Dropped files become @references, resolved and checked on sending. */
static void insert_dropped(cgtp_tui *tui, const char *list, size_t len)
{
	cgtp_buf out;
	size_t i = 0;

	cgtp_buf_init(&out);
	cgtp_buf_append_str(&out, input_string(tui));
	while (i < len) {
		char path[4096];
		size_t n = 0;
		size_t end = i;

		while (end < len && list[end] != '\n' && list[end] != '\r')
			end++;
		if (end - i > 7 && strncmp(list + i, "file://", 7) == 0) {
			size_t k = i + 7;

			while (k < end && list[k] != '/')
				k++;
			while (k < end && n + 1 < sizeof path) {
				char c = list[k];

				if (c == '%' && k + 2 < end && hex(list[k + 1]) >= 0 && hex(list[k + 2]) >= 0) {
					c = (char)(hex(list[k + 1]) * 16 + hex(list[k + 2]));
					k += 2;
				}
				/* Control characters and quotes cannot be referenced. */
				if ((unsigned char)c < 0x20 || c == '"' || c == 0x7F) {
					n = 0;
					break;
				}
				path[n++] = c;
				k++;
			}
		}
		if (n) {
			cgtp_buf_append_str(&out, out.len ? " @\"" : "@\"");
			cgtp_buf_append(&out, path, n);
			cgtp_buf_append_str(&out, "\" ");
		}
		i = end + 1;
	}
	if (out.data)
		set_text(tui->input, out.data, out.len);
	cgtp_buf_free(&out);
}

static void send_client(cgtp_tui *tui, Window to, const char *type, long flags, long action)
{
	XEvent e;

	memset(&e, 0, sizeof e);
	e.xclient.type = ClientMessage;
	e.xclient.window = to;
	e.xclient.message_type = XInternAtom(tui->display, type, False);
	e.xclient.format = 32;
	e.xclient.data.l[0] = (long)XtWindow(tui->shell);
	e.xclient.data.l[1] = flags;
	e.xclient.data.l[4] = action;
	XSendEvent(tui->display, to, False, NoEventMask, &e);
	XFlush(tui->display);
}

/* The XDND protocol, enough to accept files and text. */
static void drag_event(Widget w, XtPointer client, XEvent *e, Boolean *go_on)
{
	cgtp_tui *tui = client;
	Display *d = tui->display;
	Atom selection = XInternAtom(d, "XdndSelection", False);
	Atom copy = XInternAtom(d, "XdndActionCopy", False);

	(void)go_on;
	if (e->type == ClientMessage && e->xclient.format == 32) {
		Atom type = e->xclient.message_type;

		if (type == XInternAtom(d, "XdndEnter", False)) {
			tui->drag_source = (Window)e->xclient.data.l[0];
		} else if (type == XInternAtom(d, "XdndPosition", False)) {
			send_client(tui, (Window)e->xclient.data.l[0], "XdndStatus", 1, (long)copy);
		} else if (type == XInternAtom(d, "XdndDrop", False)) {
			XConvertSelection(d, selection, XInternAtom(d, "text/uri-list", False), selection,
			                  XtWindow(w), (Time)e->xclient.data.l[2]);
		}
	} else if (e->type == SelectionNotify && e->xselection.selection == selection) {
		Atom actual = None;
		int format = 0;
		unsigned long items = 0;
		unsigned long left = 0;
		unsigned char *data = NULL;

		if (e->xselection.property != None &&
		    XGetWindowProperty(d, XtWindow(w), e->xselection.property, 0, DROP_LIMIT / 4, True,
		                       AnyPropertyType, &actual, &format, &items, &left,
		                       &data) == Success && data && format == 8 && left == 0)
			insert_dropped(tui, (const char *)data, items);
		if (data)
			XFree(data);
		if (tui->drag_source)
			send_client(tui, tui->drag_source, "XdndFinished", 1, (long)copy);
		tui->drag_source = None;
	}
}

static void enable(cgtp_tui *tui, enum button b, int on);

/* Run and Deny double as Yes and No while a question is open. */
static void answer_buttons(cgtp_tui *tui)
{
	int asking = !tui->approval && tui->question;

	XtVaSetValues(tui->buttons[B_RUN], XtNlabel, asking ? T("Yes") : button_names[B_RUN], NULL);
	XtVaSetValues(tui->buttons[B_DENY], XtNlabel, asking ? T("No") : button_names[B_DENY], NULL);
	enable(tui, B_RUN, tui->approval || tui->question);
	enable(tui, B_DENY, tui->approval || tui->question);
}

static void answer(cgtp_tui *tui, int yes)
{
	free(tui->question);
	tui->question = NULL;
	answer_buttons(tui);
	tui->dirty = 1;
	request(tui, CGTP_UI_EV_ANSWER, yes);
}

static void pressed(Widget w, XtPointer client, XtPointer call)
{
	cgtp_tui *tui = instance;
	enum button b = (enum button)(long)client;

	(void)w;
	(void)call;
	if (b != B_DELETE)
		tui->confirm_delete = 0;
	switch (b) {
	case B_SEND: submit(tui); break;
	case B_STOP: request(tui, CGTP_UI_EV_CANCEL, 0); break;
	case B_NEW: request(tui, CGTP_UI_EV_NEW, 0); break;
	case B_PREV: adjacent(tui, -1); break;
	case B_NEXT: adjacent(tui, 1); break;
	case B_DELETE:
		if (tui->confirm_delete++) {
			tui->confirm_delete = 0;
			request(tui, CGTP_UI_EV_DELETE, tui->active);
		} else {
			XtVaSetValues(tui->status, XtNlabel, "Press Delete again to delete this chat", NULL);
		}
		break;
	case B_COPY: copy_reply(tui); break;
	case B_RUN:
	case B_DENY:
		if (tui->approval)
			request(tui, CGTP_UI_EV_APPROVAL, b == B_RUN);
		else if (tui->question)
			answer(tui, b == B_RUN);
		break;
	case B_QUIT: request(tui, CGTP_UI_EV_QUIT, 0); break;
	case B_PICTURES: {
		const char *texts[64];
		char status[256];
		size_t first = tui->nmsgs > 64 ? tui->nmsgs - 64 : 0;
		size_t i;

		for (i = first; i < tui->nmsgs; i++)
			texts[i - first] = tui->msgs[i].text.data ? tui->msgs[i].text.data : "";
		if (tui->pictures)
			cgtp_x11_pictures_show(tui->pictures, texts, tui->nmsgs - first, status, sizeof status);
		else
			snprintf(status, sizeof status, "Pictures are unavailable");
		XtVaSetValues(tui->status, XtNlabel, status, NULL);
		break;
	}
	case B_COUNT: break;
	}
}

static void submit_action(Widget w, XEvent *e, String *params, Cardinal *n)
{
	(void)w;
	(void)e;
	(void)params;
	(void)n;
	submit(instance);
}

static void cancel_action(Widget w, XEvent *e, String *params, Cardinal *n)
{
	(void)w;
	(void)e;
	(void)params;
	(void)n;
	if (!instance->approval && instance->question) {
		answer(instance, 0);
		return;
	}
	/* Escape answers a question or refuses a request; only the Stop button
	 * ends a reply, so a habitual Escape in the prompt cannot lose it. */
	if (instance->approval)
		request(instance, CGTP_UI_EV_APPROVAL, 0);
}

static void help_action(Widget w, XEvent *e, String *params, Cardinal *n)
{
	(void)w;
	(void)e;
	(void)params;
	(void)n;
	send_command(instance, "/help");
}

static void clear_action(Widget w, XEvent *e, String *params, Cardinal *n)
{
	(void)w;
	(void)e;
	(void)params;
	(void)n;
	clear_prompt(instance);
}

static void restore_action(Widget w, XEvent *e, String *params, Cardinal *n)
{
	(void)w;
	(void)e;
	(void)params;
	(void)n;
	if (instance->cleared)
		set_text(instance->input, instance->cleared, strlen(instance->cleared));
}

/* Up on the first line and Down on the last one walk the history. */
static void history_action(Widget w, XEvent *e, String *params, Cardinal *n)
{
	cgtp_tui *tui = instance;
	int up = *n && strcmp(params[0], "up") == 0;
	const char *text = input_string(tui);
	XawTextPosition cursor = XawTextGetInsertionPoint(w);
	XawTextPosition at = 0;
	int edge = 1;
	const char *p;

	for (p = text; *p; p++) {
		if (((unsigned char)*p & 0xC0) == 0x80)
			continue;
		if (*p == '\n' && (up ? at < cursor : at >= cursor))
			edge = 0;
		at++;
	}
	if (!edge) {
		XtCallActionProc(w, up ? "previous-line" : "next-line", e, NULL, 0);
		return;
	}
	cgtp_input_clear(&tui->history.in);
	if (cgtp_input_insert(&tui->history.in, text, strlen(text)) == CGTP_OK &&
	    cgtp_editor_history_step(&tui->history, up ? -1 : 1))
		set_text(w, tui->history.in.buf ? tui->history.in.buf : "", tui->history.in.len);
}

/* The window manager does the work; it toggles what it has. */
static void fullscreen_action(Widget w, XEvent *e, String *params, Cardinal *n)
{
	Display *d = instance->display;
	XEvent msg;

	(void)w;
	(void)e;
	(void)params;
	(void)n;
	memset(&msg, 0, sizeof msg);
	msg.xclient.type = ClientMessage;
	msg.xclient.window = XtWindow(instance->shell);
	msg.xclient.message_type = XInternAtom(d, "_NET_WM_STATE", False);
	msg.xclient.format = 32;
	msg.xclient.data.l[0] = 2;
	msg.xclient.data.l[1] = (long)XInternAtom(d, "_NET_WM_STATE_FULLSCREEN", False);
	msg.xclient.data.l[3] = 1;
	XSendEvent(d, DefaultRootWindow(d), False,
	           SubstructureNotifyMask | SubstructureRedirectMask, &msg);
	XFlush(d);
}

/*
 * WM_PROTOCOLS also carries pings and focus offers, so only a real close
 * request may quit; pings are echoed back or the window manager reports the
 * program as hung.
 */
static void quit_action(Widget w, XEvent *e, String *params, Cardinal *n)
{
	Display *d = XtDisplay(w);
	Atom message;

	(void)params;
	(void)n;
	if (e->type != ClientMessage || e->xclient.format != 32)
		return;
	message = (Atom)e->xclient.data.l[0];
	if (message == XInternAtom(d, "WM_DELETE_WINDOW", False)) {
		request(instance, CGTP_UI_EV_QUIT, 0);
	} else if (message == XInternAtom(d, "_NET_WM_PING", False)) {
		XEvent pong = *e;

		pong.xclient.window = DefaultRootWindow(d);
		XSendEvent(d, pong.xclient.window, False,
		           SubstructureNotifyMask | SubstructureRedirectMask, &pong);
		XFlush(d);
	}
}

static void pause_action(Widget w, XEvent *e, String *params, Cardinal *n)
{
	(void)w;
	(void)e;
	(void)params;
	(void)n;
	request(instance, CGTP_UI_EV_PAUSE, 0);
}

static void lock_action(Widget w, XEvent *e, String *params, Cardinal *n)
{
	(void)w;
	(void)e;
	(void)params;
	(void)n;
	instance->locked = !instance->locked;
	XtVaSetValues(instance->status, XtNlabel, instance->locked ? "Scroll lock on" :
	              "Scroll lock off", NULL);
}

static void next_action(Widget w, XEvent *e, String *params, Cardinal *n)
{
	(void)w;
	(void)e;
	(void)params;
	(void)n;
	find_next(instance);
}

static XtActionsRec actions[] = {
	{ "cgtp-submit", submit_action },
	{ "cgtp-help", help_action },
	{ "cgtp-cancel", cancel_action },
	{ "cgtp-quit", quit_action },
	{ "cgtp-pause", pause_action },
	{ "cgtp-lock", lock_action },
	{ "cgtp-find-next", next_action },
	{ "cgtp-clear", clear_action },
	{ "cgtp-restore", restore_action },
	{ "cgtp-history", history_action },
	{ "cgtp-fullscreen", fullscreen_action }
};

static void enable(cgtp_tui *tui, enum button b, int on)
{
	XtSetSensitive(tui->buttons[b], on ? True : False);
}

static cgtp_err x_open(const cgtp_tui_options *options, cgtp_tui **out)
{
	static char name[] = "cgtp";
	static char *argv[] = { name, NULL };
	int argc = 1;
	cgtp_tui *tui;
	Widget paned, box;
	Atom wm_delete;
	int i;

	*out = NULL;
	tui = calloc(1, sizeof *tui);
	if (!tui)
		return CGTP_ERR_NOMEM;
	cgtp_editor_init(&tui->history);
	tui->targets = CGTP_SEL_CLIPBOARD | CGTP_SEL_PRIMARY;
	if (options && options->selection && strcmp(options->selection, "primary") == 0)
		tui->targets = CGTP_SEL_PRIMARY;
	else if (options && options->selection && strcmp(options->selection, "clipboard") == 0)
		tui->targets = CGTP_SEL_CLIPBOARD;
	XtSetLanguageProc(NULL, NULL, NULL);
	XtToolkitInitialize();
	tui->app = XtCreateApplicationContext();
	XtAppSetFallbackResources(tui->app, fallback);
	tui->display = XtOpenDisplay(tui->app, NULL, "cgtp", "Cgtp", NULL, 0, &argc, argv);
	if (!tui->display) {
		XtDestroyApplicationContext(tui->app);
		free(tui);
		return CGTP_ERR_UNSUPPORTED;
	}
	instance = tui;
	XtAppAddActions(tui->app, actions, XtNumber(actions));
	tui->shell = XtVaAppCreateShell("cgtp", "Cgtp", applicationShellWidgetClass, tui->display,
	                                XtNtitle, "cGTP", NULL);
	paned = XtVaCreateManagedWidget("paned", panedWidgetClass, tui->shell, NULL);
	XtVaCreateManagedWidget("title", labelWidgetClass, paned, XtNshowGrip, False, NULL);
	box = XtVaCreateManagedWidget("box", boxWidgetClass, paned, XtNorientation,
	                              XtorientHorizontal, NULL);
	for (i = 0; i < B_COUNT; i++) {
		tui->buttons[i] = XtVaCreateManagedWidget(button_names[i], commandWidgetClass, box, NULL);
		XtAddCallback(tui->buttons[i], XtNcallback, pressed, (XtPointer)(long)i);
	}
	create_menus(tui, box);
	XtVaCreateManagedWidget("Find:", labelWidgetClass, box, XtNborderWidth, 0, NULL);
	tui->find = XtVaCreateManagedWidget("find", asciiTextWidgetClass, box, XtNwidth, 220,
	                                    XtNeditType, XawtextEdit, NULL);
	tui->found = XtVaCreateManagedWidget("found", labelWidgetClass, box, XtNborderWidth, 0,
	                                     NULL);
	XtOverrideTranslations(tui->find, XtParseTranslationTable(
		"<Key>Return: cgtp-find-next()\n"
		"<Key>F3: cgtp-find-next()"));
	XtAddCallback(XawTextGetSource(tui->find), XtNcallback, find_changed, tui);
	tui->transcript = XtVaCreateManagedWidget("transcript", asciiTextWidgetClass, paned,
	                                          XtNwidth, 720, XtNheight, 420,
	                                          XtNscrollVertical, XawtextScrollAlways,
	                                          XtNwrap, XawtextWrapWord, XtNdisplayCaret, False,
	                                          NULL);
	tui->status = XtVaCreateManagedWidget("status", labelWidgetClass, paned, XtNlabel, "cgtp",
	                                      XtNjustify, XtJustifyLeft, NULL);
	tui->paned = paned;
	tui->agent_box = XtVaCreateWidget("agents", boxWidgetClass, paned, XtNorientation,
	                                  XtorientHorizontal, XtNshowGrip, False, NULL);
	tui->input = XtVaCreateManagedWidget("input", asciiTextWidgetClass, paned, XtNheight, 90,
	                                     XtNeditType, XawtextEdit, XtNwrap, XawtextWrapWord,
	                                     XtNscrollVertical, XawtextScrollWhenNeeded, NULL);
	XtOverrideTranslations(tui->input, XtParseTranslationTable(
		"Shift<Key>Return: newline()\n"
		"<Key>Return: cgtp-submit()\n"
		"Mod1<Key>Escape: cgtp-fullscreen()\n"
		"<Key>Escape: cgtp-cancel()\n"
		"Ctrl<Key>Left: backward-word()\n"
		"Ctrl<Key>Right: forward-word()\n"
		"Ctrl<Key>Delete: kill-word()\n"
		"Ctrl<Key>BackSpace: backward-kill-word()\n"
		"Ctrl<Key>g: cgtp-clear()\n"
		"Ctrl<Key>underscore: cgtp-restore()\n"
		"Ctrl<Key>slash: cgtp-restore()\n"
		"<Key>Up: cgtp-history(up)\n"
		"<Key>Down: cgtp-history(down)\n"
		"<Key>Pause: cgtp-pause()\n"
		"<Key>Scroll_Lock: cgtp-lock()\n"
		"<Key>F1: cgtp-help()\n"
		"<Key>Help: cgtp-help()\n"
		"<Key>F3: cgtp-find-next()"));
	XtOverrideTranslations(tui->transcript, XtParseTranslationTable(
		"<Btn4Down>: scroll-one-line-down() scroll-one-line-down() scroll-one-line-down()\n"
		"<Btn5Down>: scroll-one-line-up() scroll-one-line-up() scroll-one-line-up()\n"
		"<Key>Pause: cgtp-pause()\n"
		"<Key>Scroll_Lock: cgtp-lock()"));
	XtSetKeyboardFocus(paned, tui->input);
	enable(tui, B_RUN, 0);
	enable(tui, B_DENY, 0);
	enable(tui, B_STOP, 0);
	XtOverrideTranslations(tui->shell,
	                       XtParseTranslationTable("<Message>WM_PROTOCOLS: cgtp-quit()"));
	XtRealizeWidget(tui->shell);
	tui->pictures = cgtp_x11_pictures_new(module_host, tui->shell);
	wm_delete = XInternAtom(tui->display, "WM_DELETE_WINDOW", False);
	XSetWMProtocols(tui->display, XtWindow(tui->shell), &wm_delete, 1);
	{
		Atom version = XDND_VERSION;

		XChangeProperty(tui->display, XtWindow(tui->shell),
		                XInternAtom(tui->display, "XdndAware", False), XA_ATOM, 32,
		                PropModeReplace, (unsigned char *)&version, 1);
		XtAddEventHandler(tui->shell, NoEventMask, True, drag_event, tui);
	}
	*out = tui;
	return CGTP_OK;
}

static void free_agents(cgtp_tui *tui)
{
	size_t i;

	for (i = 0; i < tui->nagents; i++) {
		XtDestroyWidget(tui->agents[i]);
		XFreePixmap(tui->display, tui->robots[i]);
	}
	free(tui->agents);
	free(tui->robots);
	tui->agents = NULL;
	tui->robots = NULL;
	tui->nagents = 0;
}

/* A 16x16 robot; antenna, head, eyes, mouth and ears follow the name. */
static Pixmap robot(cgtp_tui *tui, const char *name)
{
	Display *d = tui->display;
	Pixmap p = XCreatePixmap(d, DefaultRootWindow(d), ROBOT, ROBOT, 1);
	GC gc = XCreateGC(d, p, 0, NULL);
	uint32_t h = 2166136261u;
	int x;

	for (; *name; name++)
		h = (h ^ (unsigned char)*name) * 16777619u;
	XSetForeground(d, gc, 0);
	XFillRectangle(d, p, gc, 0, 0, ROBOT, ROBOT);
	XSetForeground(d, gc, 1);
	switch ((h >> 1) % 3) {
	case 0:
		XFillRectangle(d, p, gc, 7, 1, 2, 3);
		XFillRectangle(d, p, gc, 6, 0, 4, 2);
		break;
	case 1:
		XDrawLine(d, p, gc, 3, 0, 5, 3);
		XDrawLine(d, p, gc, 12, 0, 10, 3);
		break;
	default:
		XFillRectangle(d, p, gc, 7, 1, 2, 3);
		XFillRectangle(d, p, gc, 4, 0, 8, 1);
		break;
	}
	XDrawRectangle(d, p, gc, 2, 4, 11, 9);
	switch ((h >> 5) % 4) {
	case 0:
		XFillRectangle(d, p, gc, 4, 6, 2, 2);
		XFillRectangle(d, p, gc, 10, 6, 2, 2);
		break;
	case 1:
		XFillRectangle(d, p, gc, 5, 6, 1, 3);
		XFillRectangle(d, p, gc, 10, 6, 1, 3);
		break;
	case 2:
		XFillRectangle(d, p, gc, 4, 6, 8, 2);
		break;
	default:
		XFillRectangle(d, p, gc, 4, 5, 3, 3);
		XFillRectangle(d, p, gc, 9, 5, 3, 3);
		break;
	}
	switch ((h >> 9) % 4) {
	case 0:
		XFillRectangle(d, p, gc, 5, 10, 6, 1);
		break;
	case 1:
		for (x = 4; x <= 11; x += 2)
			XFillRectangle(d, p, gc, x, 10, 1, 2);
		break;
	case 2:
		XFillRectangle(d, p, gc, 6, 10, 1, 1);
		XFillRectangle(d, p, gc, 9, 10, 1, 1);
		XFillRectangle(d, p, gc, 7, 11, 2, 1);
		break;
	default:
		XDrawRectangle(d, p, gc, 6, 10, 3, 1);
		break;
	}
	if ((h >> 13) & 1) {
		XFillRectangle(d, p, gc, 0, 7, 2, 3);
		XFillRectangle(d, p, gc, 14, 7, 2, 3);
	}
	XFillRectangle(d, p, gc, 4, 14, 2, 2);
	XFillRectangle(d, p, gc, 10, 14, 2, 2);
	XFreeGC(d, gc);
	return p;
}

static cgtp_err x_set_agents(cgtp_tui *tui, const cgtp_ui_agent *list, size_t count)
{
	static const char *const states[] = { "idle", "working", "waiting", "done", "failed" };
	size_t i;

	if (tui->agent_box && XtIsManaged(tui->agent_box))
		XtUnmanageChild(tui->agent_box);
	free_agents(tui);
	if (!count)
		return CGTP_OK;
	tui->agents = calloc(count, sizeof *tui->agents);
	tui->robots = calloc(count, sizeof *tui->robots);
	if (!tui->agents || !tui->robots) {
		free_agents(tui);
		return CGTP_ERR_NOMEM;
	}
	for (i = 0; i < count; i++) {
		const char *name = list[i].name ? list[i].name : "";
		char label[96];
		unsigned s = (unsigned)list[i].state;
		size_t k;

		snprintf(label, sizeof label, "%.48s: %s", name,
		         T(states[s < sizeof states / sizeof states[0] ? s : 0]));
		for (k = 0; label[k]; k++) {
			if ((unsigned char)label[k] < 0x20 || label[k] == 0x7F)
				label[k] = '?';
		}
		tui->robots[i] = robot(tui, name);
		tui->agents[i] = XtVaCreateManagedWidget("agent", labelWidgetClass, tui->agent_box,
		                                         XtNlabel, label, XtNleftBitmap,
		                                         tui->robots[i], XtNborderWidth, 0, NULL);
		tui->nagents++;
	}
	XtManageChild(tui->agent_box);
	return CGTP_OK;
}

static cgtp_err x_history_add(cgtp_tui *tui, const char *text)
{
	return cgtp_editor_history_add(&tui->history, text);
}

static void x_history_clear(cgtp_tui *tui)
{
	cgtp_editor_history_clear(&tui->history);
}

/* There is no palette in this window; the menus cover the commands. */
static cgtp_err x_set_commands(cgtp_tui *tui, const cgtp_ui_command *list, size_t count)
{
	(void)tui;
	(void)list;
	(void)count;
	return CGTP_OK;
}

static cgtp_err x_set_completions(cgtp_tui *tui, const char *command, const char *const *words,
                                  size_t count)
{
	(void)tui;
	(void)command;
	(void)words;
	(void)count;
	return CGTP_OK;
}

static cgtp_err x_ask_yes_no(cgtp_tui *tui, const char *question)
{
	char *copy = question ? dup_string(question) : NULL;

	if (question && !copy)
		return CGTP_ERR_NOMEM;
	free(tui->question);
	tui->question = copy;
	answer_buttons(tui);
	tui->dirty = 1;
	return CGTP_OK;
}

static void free_messages(cgtp_tui *tui)
{
	size_t i;

	for (i = 0; i < tui->nmsgs; i++)
		cgtp_buf_free(&tui->msgs[i].text);
	tui->nmsgs = 0;
}

static void x_close(cgtp_tui *tui)
{
	if (!tui)
		return;
	cgtp_x11_pictures_free(tui->pictures);
	free_agents(tui);
	cgtp_editor_free(&tui->history);
	free(tui->question);
	free(tui->cleared);
	free(tui->primary);
	XtDestroyWidget(tui->shell);
	XtDestroyApplicationContext(tui->app);
	free_messages(tui);
	free(tui->msgs);
	free(tui->convs);
	free(tui->notice);
	free(tui->approval);
	free(tui->event_text);
	free(tui->clip);
	free(tui->shown);
	free(tui->find_text);
	cgtp_match_free(tui->hl);
	free(tui);
	instance = NULL;
}

static void timed_out(XtPointer client, XtIntervalId *id)
{
	(void)id;
	((cgtp_tui *)client)->timed_out = 1;
}

static int x_poll(cgtp_tui *tui, int timeout_ms, cgtp_ui_event *ev)
{
	XtIntervalId timer;

	memset(ev, 0, sizeof *ev);
	if (tui->dirty)
		render(tui);
	tui->timed_out = 0;
	timer = XtAppAddTimeOut(tui->app, timeout_ms > 0 ? (unsigned long)timeout_ms : 1UL, timed_out,
	                        tui);
	XtAppProcessEvent(tui->app, XtIMAll);
	while (tui->pending == CGTP_UI_EV_NONE && XtAppPending(tui->app))
		XtAppProcessEvent(tui->app, XtIMAll);
	if (!tui->timed_out)
		XtRemoveTimeOut(timer);
	if (tui->pending == CGTP_UI_EV_NONE)
		return 0;
	ev->type = tui->pending;
	ev->id = tui->pending_id;
	ev->text = tui->event_text;
	tui->pending = CGTP_UI_EV_NONE;
	return 1;
}

static void x_clear_messages(cgtp_tui *tui)
{
	free_messages(tui);
	tui->dirty = 1;
}

static cgtp_err x_append_to_last(cgtp_tui *tui, const char *text, size_t len)
{
	if (tui->nmsgs == 0)
		return CGTP_ERR_INVALID;
	tui->dirty = 1;
	return cgtp_buf_append(&tui->msgs[tui->nmsgs - 1].text, text, len);
}

static cgtp_err x_add_message(cgtp_tui *tui, cgtp_ui_role role, const char *text, size_t len,
                              time_t when)
{
	(void)when;
	if (tui->nmsgs == tui->cap) {
		size_t cap = tui->cap ? tui->cap * 2 : 16;
		struct message *m = realloc(tui->msgs, cap * sizeof *m);

		if (!m)
			return CGTP_ERR_NOMEM;
		tui->msgs = m;
		tui->cap = cap;
	}
	tui->msgs[tui->nmsgs].role = role;
	cgtp_buf_init(&tui->msgs[tui->nmsgs].text);
	tui->nmsgs++;
	return x_append_to_last(tui, text, len);
}

static void x_set_notice(cgtp_tui *tui, const char *message)
{
	/* Redrawing scrolls to the end, so only a change may do it. */
	if (message ? tui->notice && strcmp(message, tui->notice) == 0 : !tui->notice)
		return;
	free(tui->notice);
	tui->notice = message ? dup_string(message) : NULL;
	tui->dirty = 1;
}

static void x_set_status(cgtp_tui *tui, const char *text)
{
	XtVaSetValues(tui->status, XtNlabel, text ? text : "", NULL);
}

static void x_set_busy(cgtp_tui *tui, int busy)
{
	enable(tui, B_STOP, busy);
	enable(tui, B_SEND, !busy);
}

static cgtp_err x_set_conversations(cgtp_tui *tui, const cgtp_ui_conv *list, size_t count,
                                    int64_t active)
{
	int64_t *ids = count ? malloc(count * sizeof *ids) : NULL;
	size_t i;

	if (count && !ids)
		return CGTP_ERR_NOMEM;
	for (i = 0; i < count; i++)
		ids[i] = list[i].id;
	free(tui->convs);
	tui->convs = ids;
	tui->nconvs = count;
	tui->active = active;
	return CGTP_OK;
}

static void x_redraw(cgtp_tui *tui)
{
	tui->dirty = 1;
}

static cgtp_err x_ask_approval(cgtp_tui *tui, const char *title, const char *body)
{
	char *text = NULL;

	if (body) {
		size_t size = strlen(body) + strlen(title ? title : "") + 8;

		text = malloc(size);
		if (!text)
			return CGTP_ERR_NOMEM;
		snprintf(text, size, "%s\n\n%s", title ? title : "", body);
	}
	free(tui->approval);
	tui->approval = text;
	answer_buttons(tui);
	tui->dirty = 1;
	return CGTP_OK;
}

static const char *x_get_draft(cgtp_tui *tui)
{
	return input_string(tui);
}

static cgtp_err x_set_draft(cgtp_tui *tui, const char *text)
{
	set_text(tui->input, text ? text : "", text ? strlen(text) : 0);
	return CGTP_OK;
}

/* The window keeps its own geometry through the window manager. */
static void x_get_view(cgtp_tui *tui, cgtp_ui_view *view)
{
	(void)tui;
	view->scroll = 0;
	view->sidebar = 0;
}

static void x_set_view(cgtp_tui *tui, const cgtp_ui_view *view)
{
	(void)tui;
	(void)view;
}

static void x_suspend(cgtp_tui *tui)
{
	XIconifyWindow(tui->display, XtWindow(tui->shell), DefaultScreen(tui->display));
	XFlush(tui->display);
}

static void x_alert(cgtp_tui *tui, int level, const char *sound, const char *text)
{
	int times = !sound || strcmp(sound, "none") == 0 ? 0 : strcmp(sound, "alarm") == 0 ? 5 :
	            strcmp(sound, "chime") == 0 ? 2 : 1;
	int i;

	for (i = 0; i < times; i++)
		XBell(tui->display, 0);
	if (level >= 2)
		XMapRaised(tui->display, XtWindow(tui->shell));
	XFlush(tui->display);
	x_set_notice(tui, text);
}

static void x_set_search(cgtp_tui *tui, const char *pattern)
{
	if (tui->dirty)
		render(tui);
	set_pattern(tui, pattern);
}

static cgtp_err x_insert_input(cgtp_tui *tui, const char *text)
{
	cgtp_buf out;
	cgtp_err err;

	cgtp_buf_init(&out);
	err = cgtp_buf_append_str(&out, input_string(tui));
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(&out, text);
	if (err == CGTP_OK)
		set_text(tui->input, out.data, out.len);
	cgtp_buf_free(&out);
	return err;
}

static const cgtp_tui_iface x_iface = {
	x_open,
	x_close,
	x_poll,
	x_clear_messages,
	x_add_message,
	x_append_to_last,
	x_set_notice,
	x_set_status,
	x_set_busy,
	x_set_conversations,
	x_redraw,
	x_ask_approval,
	x_get_draft,
	x_set_draft,
	x_get_view,
	x_set_view,
	x_suspend,
	x_alert,
	x_set_search,
	x_insert_input,
	x_set_commands,
	x_set_completions,
	x_history_add,
	x_history_clear,
	x_ask_yes_no,
	x_set_agents,
	NULL /* run_foreground: there is no terminal to hand over */
};

static const cgtp_module_info x_info = {
	CGTP_MODULE_ABI_VERSION,
	CGTP_MODULE_TUI,
	"tui_x11",
	CGTP_TUI_IFACE_VERSION,
	x_init,
	NULL,
	&x_iface
};

CGTP_MODULE_ENTRY(&x_info)
