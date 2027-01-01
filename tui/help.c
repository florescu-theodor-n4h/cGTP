/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "help.h"

#include "i18n.h"

struct key_help {
	const char *section; /* set on the first row of a section */
	const char *keys;
	const char *text;
};

static const struct key_help table[] = {
	{ "Keys: anywhere", "F1, ?", "this help (? in normal mode and the chat list)" },
	{ NULL, "Ctrl+P", "command palette" },
	{ NULL, "Ctrl+O, right click", "prompt menu" },
	{ NULL, "Ctrl+F, /", "search as you type (F3 next; / in normal mode)" },
	{ NULL, "Ctrl+B", "conversation list" },
	{ NULL, "Ctrl+N", "new conversation" },
	{ NULL, "PgUp, PgDn, wheel", "scroll the chat" },
	{ NULL, "Home, End", "top, bottom of the chat (in the prompt: when it is empty)" },
	{ NULL, "Ctrl+Home, Ctrl+End", "top, bottom of the chat" },
	{ NULL, "Ctrl+Up, Ctrl+Down", "previous, next message" },
	{ NULL, "F9", "scroll lock: new output does not move the view" },
	{ NULL, "Pause, F8", "stop a reply, resume it" },
	{ NULL, "Alt+Esc", "fullscreen" },
	{ NULL, "Ctrl+L", "redraw" },
	{ NULL, "Ctrl+Z", "suspend" },
	{ NULL, "Ctrl+C", "stop the reply, or quit" },
	{ "Keys: prompt", "Enter", "send" },
	{ NULL, "Alt+Enter, Ctrl+J", "new line" },
	{ NULL, "Ctrl+Left, Ctrl+Right", "jump by word" },
	{ NULL, "Ctrl+Backspace, Ctrl+Delete", "delete a word left, right" },
	{ NULL, "Shift+arrows", "select; typing replaces" },
	{ NULL, "Ctrl+C, Ctrl+X", "copy, cut the selection" },
	{ NULL, "Ctrl+G, Ctrl+_", "clear the prompt, undo" },
	{ NULL, "Up, Down", "history (on the first or last line)" },
	{ NULL, "Tab", "complete a command or its argument" },
	{ NULL, "Ctrl+R", "retry, or resume a cut-off reply" },
	{ NULL, "Ctrl+Y", "copy the last code block" },
	{ NULL, "!command", "run a shell command (unrestricted users)" },
	{ "Keys: normal mode (Esc)", "j, k", "next, previous block" },
	{ NULL, "g, G", "first, last block" },
	{ NULL, "V, Shift+Up/Down, drag", "select several blocks, then y or d" },
	{ NULL, "y, Y", "copy the selection, the last reply" },
	{ NULL, "d, dd", "delete the selection, the block" },
	{ NULL, "Space, v", "pin a block for the next question" },
	{ NULL, "Enter", "copy view: mouse ranges, editing, saving" },
	{ NULL, "e", "edit the block" },
	{ NULL, ":", "command line (:w FILE, :q)" },
	{ NULL, "[, ]", "previous, next conversation" },
	{ NULL, "i, a", "back to the prompt" }
};

#define NKEYS (sizeof table / sizeof table[0])

static int matches(const char *keys, const char *text, const char *query)
{
	return !*query || cgtp_commands_contains(keys, query) ||
	       cgtp_commands_contains(text, query);
}

size_t cgtp_help_rows(const cgtp_commands *commands, const char *query, cgtp_help_row *out,
                      size_t cap)
{
	const char *section = NULL;
	int shown = 0;
	size_t n = 0;
	size_t i;

	for (i = 0; i < NKEYS; i++) {
		const char *text = T(table[i].text);

		if (table[i].section) {
			section = T(table[i].section);
			shown = 0;
		}
		if (!matches(table[i].keys, text, query))
			continue;
		if (!shown && n < cap) {
			out[n].keys = NULL;
			out[n].text = section;
			out[n++].command = NULL;
			shown = 1;
		}
		if (n < cap) {
			out[n].keys = table[i].keys;
			out[n].text = text;
			out[n++].command = NULL;
		}
	}
	shown = 0;
	for (i = 0; commands && i < commands->n; i++) {
		const cgtp_ui_command *c = &commands->v[i];
		const char *usage = c->usage ? c->usage : c->name;
		const char *text = c->help ? T(c->help) : "";

		if (!matches(usage, text, query))
			continue;
		if (!shown && n < cap) {
			out[n].keys = NULL;
			out[n].text = T("Commands (Enter puts one in the prompt)");
			out[n++].command = NULL;
			shown = 1;
		}
		if (n < cap) {
			out[n].keys = usage;
			out[n].text = text;
			out[n++].command = c->name;
		}
	}
	return n;
}
