/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * State of the undecorated full screen text window used for copying and for
 * reviewing code before it runs. Text is stored sanitised, so it is safe to
 * display even when it came from the model.
 */
#ifndef CGTP_TUI_VIEWER_H
#define CGTP_TUI_VIEWER_H

#include <stddef.h>
#include <stdint.h>

#include "common.h"
#include "render.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct cgtp_viewer {
	char *title;
	char *text;  /* what is copied */
	size_t len;
	char *shown; /* what is displayed */
	cgtp_rendered r;
	int width;
	long scroll;
} cgtp_viewer;

/* Characters that must not reach the screen as they are. */
CGTP_API int cgtp_viewer_unsafe(uint32_t cp);
CGTP_API void cgtp_viewer_init(cgtp_viewer *v);
CGTP_API void cgtp_viewer_free(cgtp_viewer *v);
CGTP_API cgtp_err cgtp_viewer_set(cgtp_viewer *v, const char *title, const char *text, size_t len);
/* Wraps to `width` and clamps the scroll position to `height` visible rows. */
CGTP_API void cgtp_viewer_layout(cgtp_viewer *v, int width, int height);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_TUI_VIEWER_H */
