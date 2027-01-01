/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Interface of an optional clipboard module that owns a desktop selection
 * on behalf of a front end which cannot (the terminal UI). The module keeps
 * its own connection and serves requests from its own thread, so `copy` is
 * cheap and may be called from the UI thread.
 *
 * Contents live only while the sink is open, unless a clipboard manager
 * takes them over.
 */
#ifndef CGTP_CLIPSINK_H
#define CGTP_CLIPSINK_H

#include <stddef.h>

#include "module.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CGTP_CLIP_IFACE_VERSION 2u

#define CGTP_SEL_CLIPBOARD 1u
#define CGTP_SEL_PRIMARY 2u

typedef struct cgtp_clip_sink cgtp_clip_sink;

typedef struct cgtp_clip_iface {
	const char *name; /* shown to the user, e.g. "X11" */
	/* CGTP_ERR_UNSUPPORTED when no display is reachable. */
	cgtp_err (*open)(cgtp_clip_sink **out);
	void (*close)(cgtp_clip_sink *sink);
	/* Copies `text` (UTF-8) and takes over the selections. Thread safe. */
	cgtp_err (*copy)(cgtp_clip_sink *sink, const char *text, size_t len);
	/* Which selections copy() writes, CGTP_SEL_*; both until called. */
	void (*set_targets)(cgtp_clip_sink *sink, unsigned targets);
} cgtp_clip_iface;

#ifdef __cplusplus
}
#endif

#endif /* CGTP_CLIPSINK_H */
