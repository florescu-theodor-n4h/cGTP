/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Clipboard backends: the OSC 52 terminal sequence and its xterm variant,
 * the optional wl-copy program and an optional selection owning module
 * (X11). Each writes CLIPBOARD, PRIMARY or both.
 */
#ifndef CGTP_TUI_CLIPBOARD_H
#define CGTP_TUI_CLIPBOARD_H

#include <stddef.h>

#include "clipsink.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct cgtp_clipboard {
	char mode[16];              /* "auto", "osc52", "xterm", "wayland" or "x11" */
	const cgtp_clip_iface *x11; /* NULL when the module is not loaded */
	cgtp_clip_sink *sink;       /* opened on first use */
	int sink_failed;
	unsigned targets;           /* CGTP_SEL_* */
} cgtp_clipboard;

CGTP_API void cgtp_clipboard_init(cgtp_clipboard *cb, const char *mode, const cgtp_clip_iface *x11);
CGTP_API void cgtp_clipboard_free(cgtp_clipboard *cb);

/* "primary", "clipboard" or "both"; anything else, or NULL, means both. */
CGTP_API void cgtp_clipboard_set_selection(cgtp_clipboard *cb, const char *name);
CGTP_API const char *cgtp_clipboard_selection(const cgtp_clipboard *cb);

/*
 * On success `*used` names the backend. CGTP_ERR_INVALID means the text is
 * too large for the terminal sequence.
 */
CGTP_API cgtp_err cgtp_clipboard_copy(cgtp_clipboard *cb, const char *text, size_t len,
                                      const char **used);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_TUI_CLIPBOARD_H */
