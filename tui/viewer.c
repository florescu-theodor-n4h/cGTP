/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "viewer.h"

#include <stdlib.h>
#include <string.h>

#include "text.h"

/* Controls and bidirectional overrides could disguise what code does. */
int cgtp_viewer_unsafe(uint32_t cp)
{
	return (cp < 0x20 && cp != '\n') || (cp >= 0x7F && cp < 0xA0) || cp == 0x061C ||
	       cp == 0x200E || cp == 0x200F || (cp >= 0x202A && cp <= 0x202E) ||
	       (cp >= 0x2066 && cp <= 0x2069);
}

static char *display_copy(const char *s, size_t len)
{
	char *out = malloc(len * 4 + 1);
	size_t o = 0;
	size_t i = 0;

	if (!out)
		return NULL;
	while (i < len) {
		uint32_t cp;
		size_t n = cgtp_utf8_decode(s + i, len - i, &cp);

		if (cp == '\t') {
			memcpy(out + o, "    ", 4);
			o += 4;
		} else if (cgtp_viewer_unsafe(cp) || cp == 0xFFFD) {
			out[o++] = '?';
		} else {
			memcpy(out + o, s + i, n);
			o += n;
		}
		i += n;
	}
	out[o] = '\0';
	return out;
}

void cgtp_viewer_init(cgtp_viewer *v)
{
	memset(v, 0, sizeof *v);
	cgtp_rendered_init(&v->r);
}

void cgtp_viewer_free(cgtp_viewer *v)
{
	free(v->title);
	free(v->text);
	free(v->shown);
	cgtp_rendered_free(&v->r);
	cgtp_viewer_init(v);
}

cgtp_err cgtp_viewer_set(cgtp_viewer *v, const char *title, const char *text, size_t len)
{
	char *t = display_copy(title, strlen(title));
	char *copy = malloc(len + 1);
	char *shown = display_copy(text, len);

	if (!t || !copy || !shown) {
		free(t);
		free(copy);
		free(shown);
		return CGTP_ERR_NOMEM;
	}
	memcpy(copy, text, len);
	copy[len] = '\0';
	free(v->title);
	free(v->text);
	free(v->shown);
	v->title = t;
	v->text = copy;
	v->len = len;
	v->shown = shown;
	v->width = 0;
	v->scroll = 0;
	return CGTP_OK;
}

void cgtp_viewer_layout(cgtp_viewer *v, int width, int height)
{
	long max;

	if (v->width != width && v->shown &&
	    (strstr(v->shown, "\n@@ -") ?
	             cgtp_render_diff(&v->r, v->shown, strlen(v->shown), width) :
	             cgtp_render_plain(&v->r, v->shown, strlen(v->shown), width, CGTP_ST_TEXT)) ==
	            CGTP_OK)
		v->width = width;
	max = (long)v->r.nlines > height ? (long)v->r.nlines - height : 0;
	if (v->scroll > max)
		v->scroll = max;
	if (v->scroll < 0)
		v->scroll = 0;
}
