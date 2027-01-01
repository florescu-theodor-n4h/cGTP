/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Picture window of the X11 front end. Shows local image files named in
 * the conversation, decoded by the optional pictures module.
 * Internal to cgtp_tui_x11.
 */
#ifndef CGTP_X11_PICTURES_H
#define CGTP_X11_PICTURES_H

#include <stddef.h>

#include <X11/Intrinsic.h>

#include "module.h"

typedef struct cgtp_x11_pictures cgtp_x11_pictures;

/* Never fails hard: without the module, show() explains what is missing. */
cgtp_x11_pictures *cgtp_x11_pictures_new(cgtp_loader *host, Widget parent);
void cgtp_x11_pictures_free(cgtp_x11_pictures *pics);

/* Collects picture paths from `texts` (newest last) and opens the window. */
int cgtp_x11_pictures_show(cgtp_x11_pictures *pics, const char *const *texts, size_t count,
                           char *status, size_t status_cap);

/* Absolute paths with a picture extension, without duplicates. */
size_t cgtp_x11_find_pictures(const char *text, char (*paths)[1024], size_t cap);

#endif /* CGTP_X11_PICTURES_H */
