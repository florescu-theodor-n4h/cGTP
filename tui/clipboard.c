/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "clipboard.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "process.h"

#define OSC52_LIMIT 74000
#define WL_COPY_TIMEOUT_MS 3000

static cgtp_err wl_copy_one(const char *text, size_t len, int primary)
{
	static const char *const clipboard[] = { "wl-copy", "--type", "text/plain;charset=utf-8", NULL };
	static const char *const selection[] = { "wl-copy", "--primary", "--type",
	                                         "text/plain;charset=utf-8", NULL };
	static const char *const keep[] = { "PATH", "HOME", "WAYLAND_DISPLAY", "XDG_RUNTIME_DIR", NULL };
	cgtp_spawn_options o = { 0 };
	cgtp_run_result res;
	cgtp_err err;

	o.argv = primary ? selection : clipboard;
	o.search_path = 1;
	o.env_keep = keep;
	o.discard_output = 1;
	err = cgtp_proc_run(&o, text, len, NULL, 0, WL_COPY_TIMEOUT_MS, NULL, NULL, &res);
	if (err != CGTP_OK)
		return err;
	return res.timed_out || res.exit_status != 0 ? CGTP_ERR_IO : CGTP_OK;
}

static cgtp_err wl_copy(const char *text, size_t len, unsigned targets)
{
	cgtp_err err = CGTP_OK;

	if (targets & CGTP_SEL_CLIPBOARD)
		err = wl_copy_one(text, len, 0);
	if (err == CGTP_OK && (targets & CGTP_SEL_PRIMARY))
		err = wl_copy_one(text, len, 1);
	return err;
}

static cgtp_err osc52(const char *text, size_t len, int xterm, unsigned targets)
{
	static const char alphabet[] =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	size_t i;
	size_t o = 0;
	char *b64;
	int failed;

	if (len > OSC52_LIMIT)
		return CGTP_ERR_INVALID;
	b64 = malloc((len + 2) / 3 * 4 + 1);
	if (!b64)
		return CGTP_ERR_NOMEM;
	for (i = 0; i < len; i += 3) {
		unsigned long v = (unsigned long)(unsigned char)text[i] << 16;
		size_t rem = len - i;

		if (rem > 1)
			v |= (unsigned long)(unsigned char)text[i + 1] << 8;
		if (rem > 2)
			v |= (unsigned char)text[i + 2];
		b64[o++] = alphabet[(v >> 18) & 63];
		b64[o++] = alphabet[(v >> 12) & 63];
		b64[o++] = rem > 1 ? alphabet[(v >> 6) & 63] : '=';
		b64[o++] = rem > 2 ? alphabet[v & 63] : '=';
	}
	b64[o] = '\0';
	if (xterm) {
		failed = printf("\033]52;%s;%s\033\\",
		                targets == CGTP_SEL_CLIPBOARD ? "c" :
		                targets == CGTP_SEL_PRIMARY ? "p" : "pc", b64) < 0;
	} else {
		/* Not every terminal reads two letters, so one sequence each. */
		failed = ((targets & CGTP_SEL_CLIPBOARD) && printf("\033]52;c;%s\a", b64) < 0) ||
		         ((targets & CGTP_SEL_PRIMARY) && printf("\033]52;p;%s\a", b64) < 0);
	}
	failed = fflush(stdout) != 0 || failed;
	free(b64);
	return failed ? CGTP_ERR_IO : CGTP_OK;
}

void cgtp_clipboard_init(cgtp_clipboard *cb, const char *mode, const cgtp_clip_iface *x11)
{
	memset(cb, 0, sizeof *cb);
	snprintf(cb->mode, sizeof cb->mode, "%s", mode ? mode : "auto");
	cb->x11 = x11;
	cb->targets = CGTP_SEL_CLIPBOARD | CGTP_SEL_PRIMARY;
}

void cgtp_clipboard_set_selection(cgtp_clipboard *cb, const char *name)
{
	cb->targets = name && strcmp(name, "primary") == 0 ? CGTP_SEL_PRIMARY :
	              name && strcmp(name, "clipboard") == 0 ? CGTP_SEL_CLIPBOARD :
	              CGTP_SEL_CLIPBOARD | CGTP_SEL_PRIMARY;
}

const char *cgtp_clipboard_selection(const cgtp_clipboard *cb)
{
	return cb->targets == CGTP_SEL_PRIMARY ? "primary" :
	       cb->targets == CGTP_SEL_CLIPBOARD ? "clipboard" : "both";
}

void cgtp_clipboard_free(cgtp_clipboard *cb)
{
	if (cb->x11 && cb->sink)
		cb->x11->close(cb->sink);
	cb->sink = NULL;
}

static cgtp_err sink_copy(cgtp_clipboard *cb, const char *text, size_t len)
{
	cgtp_err err;

	if (!cb->x11 || cb->sink_failed)
		return CGTP_ERR_UNSUPPORTED;
	if (!cb->sink) {
		err = cb->x11->open(&cb->sink);
		if (err != CGTP_OK) {
			/* Retrying every copy would stall on an unreachable display. */
			cb->sink_failed = 1;
			return err;
		}
	}
	cb->x11->set_targets(cb->sink, cb->targets);
	return cb->x11->copy(cb->sink, text, len);
}

cgtp_err cgtp_clipboard_copy(cgtp_clipboard *cb, const char *text, size_t len, const char **used)
{
	const char *wayland = getenv("WAYLAND_DISPLAY");
	const char *display = getenv("DISPLAY");
	int automatic = strcmp(cb->mode, "auto") == 0;
	int xterm;

	if (!text || !used)
		return CGTP_ERR_INVALID;
	if (strcmp(cb->mode, "wayland") == 0 || (automatic && wayland && *wayland)) {
		cgtp_err err = wl_copy(text, len, cb->targets);

		*used = "wl-copy";
		if (err == CGTP_OK || !automatic)
			return err;
	}
	if (strcmp(cb->mode, "x11") == 0 || (automatic && display && *display && cb->x11)) {
		cgtp_err err = sink_copy(cb, text, len);

		*used = cb->x11 ? cb->x11->name : "X11";
		if (err == CGTP_OK || !automatic)
			return err;
	}
	xterm = strcmp(cb->mode, "xterm") == 0 || (automatic && getenv("XTERM_VERSION"));
	*used = xterm ? "xterm" : "OSC 52";
	return osc52(text, len, xterm, cb->targets);
}
