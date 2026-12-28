/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Interface of the optional picture decoding module (kind
 * CGTP_MODULE_PICTURES), used by graphical front ends to show images that
 * replies refer to. Input is untrusted: the module bounds sizes and
 * detects formats by content, never by file name.
 */
#ifndef CGTP_PICTURES_H
#define CGTP_PICTURES_H

#include <stddef.h>

#include "module.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CGTP_PICTURES_IFACE_VERSION 1u
#define CGTP_PICTURE_MAX_SIDE 8192u
#define CGTP_PICTURE_MAX_PIXELS (40u * 1024u * 1024u)
#define CGTP_PICTURE_MAX_FILE (64u * 1024u * 1024u)

typedef struct cgtp_picture {
	unsigned width, height;
	unsigned char *rgba; /* width * height * 4 bytes, rows top to bottom */
} cgtp_picture;

typedef struct cgtp_pictures_iface {
	const char *formats; /* e.g. "BMP PPM PNG JPEG WebP" */
	cgtp_err (*decode)(const unsigned char *data, size_t len, cgtp_picture *out, char *why,
	                   size_t why_cap);
	/* Reads a regular file of at most CGTP_PICTURE_MAX_FILE bytes. */
	cgtp_err (*load)(const char *path, cgtp_picture *out, char *why, size_t why_cap);
	void (*release)(cgtp_picture *picture);
} cgtp_pictures_iface;

#ifdef __cplusplus
}
#endif

#endif /* CGTP_PICTURES_H */
