/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Tool module for TempleOS DolDoc documents (.DD), on top of libdoldoc. The
 * model can read the source, look at the rendered page and, after the user
 * approves the change, write a document. Only files below doldoc.root.
 *
 *   doldoc.root=/home/me/docs
 *
 * /doldoc FILE shows the source, /doldoc png FILE OUT.png renders it.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "diff.h"
#include "doldoc.h"
#include "expand.h"
#include "module.h"
#include "project.h"
#include "sandbox.h"
#include "toolhost.h"

#define PAGE_W 640
#define PAGE_H 480
#define MAX_SCROLL (1 << 24)

struct dd {
	cgtp_tool_host host;
	char root[CGTP_PROJECT_PATH_MAX];
};

static const cgtp_tool_def defs[] = {
	{ "doldoc_read", "Read the source of a DolDoc (.DD) document.",
	  "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},"
	  "\"required\":[\"path\"]}" },
	{ "doldoc_view", "Look at a DolDoc document as rendered: a 640x480 picture starting "
	  "`scroll` pixels down.",
	  "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},"
	  "\"scroll\":{\"type\":\"integer\"}},\"required\":[\"path\"]}" },
	{ "doldoc_write", "Create or replace a DolDoc document with this source. The user sees the "
	  "change and approves it. Documents holding pictures cannot be replaced.",
	  "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},"
	  "\"content\":{\"type\":\"string\"}},\"required\":[\"path\",\"content\"]}" }
};

/* ------------------------------------------------------------------ */
/* Files                                                              */
/* ------------------------------------------------------------------ */

static int join(const struct dd *dd, const char *name, char *out, size_t cap)
{
	int n = snprintf(out, cap, "%s/%s", dd->root, name);

	return n > 0 && (size_t)n < cap;
}

/* CGTP_ERR_NOT_FOUND means there is no such file below the root. */
static cgtp_err load(const struct dd *dd, const char *name, char **data, size_t *len)
{
	char path[CGTP_PROJECT_PATH_MAX];
	char resolved[CGTP_PROJECT_PATH_MAX];

	*data = NULL;
	*len = 0;
	if (!cgtp_project_name_ok(name) || !join(dd, name, path, sizeof path))
		return CGTP_ERR_INVALID;
	if (!cgtp_sandbox_file_under(dd->root, path, resolved, sizeof resolved))
		return CGTP_ERR_NOT_FOUND;
	if (cgtp_expand_is_secret(resolved + strlen(dd->root)))
		return CGTP_ERR_INVALID;
	return cgtp_expand_read_file(resolved, CGTP_PROJECT_FILE_MAX, data, len);
}

/* The text to diff against; refuses what a text write would damage. */
static cgtp_err replaceable(const struct dd *dd, const char *name, char **data, size_t *len)
{
	cgtp_err err = load(dd, name, data, len);

	if (err == CGTP_ERR_NOT_FOUND)
		return CGTP_OK;
	if (err == CGTP_OK && !cgtp_expand_is_text(*data, *len)) {
		free(*data);
		*data = NULL;
		return CGTP_ERR_UNSUPPORTED;
	}
	return err;
}

/* ------------------------------------------------------------------ */
/* Rendering                                                          */
/* ------------------------------------------------------------------ */

static unsigned long crc(const unsigned char *p, size_t n)
{
	unsigned long c = 0xffffffffUL;
	size_t i;
	int bit;

	for (i = 0; i < n; i++) {
		c ^= p[i];
		for (bit = 0; bit < 8; bit++)
			c = c >> 1 ^ (0xedb88320UL & (0UL - (c & 1UL)));
	}
	return c ^ 0xffffffffUL;
}

static void be32(unsigned char *p, unsigned long v)
{
	p[0] = (unsigned char)(v >> 24);
	p[1] = (unsigned char)(v >> 16);
	p[2] = (unsigned char)(v >> 8);
	p[3] = (unsigned char)v;
}

/* `type_and_data` starts with the four letter chunk name. */
static cgtp_err chunk(cgtp_buf *png, const unsigned char *type_and_data, size_t data_len)
{
	unsigned char word[4];
	cgtp_err err;

	be32(word, (unsigned long)data_len);
	err = cgtp_buf_append(png, (const char *)word, 4);
	if (err == CGTP_OK)
		err = cgtp_buf_append(png, (const char *)type_and_data, data_len + 4);
	be32(word, crc(type_and_data, data_len + 4));
	if (err == CGTP_OK)
		err = cgtp_buf_append(png, (const char *)word, 4);
	return err;
}

/*
 * An indexed PNG with stored deflate blocks: DolDoc pages use few colours,
 * so this stays small without an image or compression library.
 */
static cgtp_err encode_png(const DolDocImage *img, cgtp_buf *png)
{
	size_t raw_len = (size_t)(img->w + 1) * (size_t)img->h;
	size_t blocks = raw_len / 65535 + 1;
	unsigned char *raw = malloc(raw_len);
	unsigned char *idat = malloc(4 + 2 + raw_len + blocks * 5 + 4);
	unsigned char header[4 + 13] = "IHDR";
	unsigned char palette[4 + 256 * 3] = "PLTE";
	unsigned char end[4] = { 'I', 'E', 'N', 'D' };
	uint32_t colors[256];
	unsigned long a = 1;
	unsigned long b = 0;
	size_t ncolors = 0;
	size_t o = 0;
	size_t at = 0;
	cgtp_err err = CGTP_ERR_NOMEM;
	int x;
	int y;

	if (!raw || !idat)
		goto out;
	for (y = 0; y < img->h; y++) {
		raw[o++] = 0;
		for (x = 0; x < img->w; x++) {
			uint32_t c = img->px[(size_t)y * (size_t)img->w + (size_t)x] & 0xffffffu;
			size_t i;

			for (i = 0; i < ncolors && colors[i] != c; i++)
				;
			if (i == ncolors && ncolors < 256) {
				colors[ncolors] = c;
				palette[4 + ncolors * 3] = (unsigned char)(c >> 16);
				palette[5 + ncolors * 3] = (unsigned char)(c >> 8);
				palette[6 + ncolors * 3] = (unsigned char)c;
				ncolors++;
			}
			raw[o++] = (unsigned char)(i < ncolors ? i : 0);
		}
	}
	memcpy(idat, "IDAT\x78\x01", 6);
	o = 6;
	while (at < raw_len) {
		size_t n = raw_len - at < 65535 ? raw_len - at : 65535;
		size_t i;

		idat[o++] = at + n == raw_len;
		idat[o++] = (unsigned char)n;
		idat[o++] = (unsigned char)(n >> 8);
		idat[o++] = (unsigned char)~n;
		idat[o++] = (unsigned char)(~n >> 8);
		memcpy(idat + o, raw + at, n);
		o += n;
		for (i = 0; i < n; i++) {
			a = (a + raw[at + i]) % 65521;
			b = (b + a) % 65521;
		}
		at += n;
	}
	be32(idat + o, b << 16 | a);
	o += 4;
	be32(header + 4, (unsigned long)img->w);
	be32(header + 8, (unsigned long)img->h);
	header[12] = 8;
	header[13] = 3;
	header[14] = header[15] = header[16] = 0;
	err = cgtp_buf_append(png, "\x89PNG\r\n\x1a\n", 8);
	if (err == CGTP_OK)
		err = chunk(png, header, 13);
	if (err == CGTP_OK)
		err = chunk(png, palette, ncolors * 3);
	if (err == CGTP_OK)
		err = chunk(png, idat, o - 4);
	if (err == CGTP_OK)
		err = chunk(png, end, 0);
out:
	free(raw);
	free(idat);
	return err;
}

static cgtp_err render(const char *data, size_t len, int scroll, cgtp_buf *png)
{
	DolDoc *doc = doldoc_parse(data, len);
	DolDocImage img = { PAGE_W, PAGE_H, NULL };
	cgtp_err err = CGTP_ERR_NOMEM;

	img.px = calloc((size_t)PAGE_W * PAGE_H, sizeof *img.px);
	if (doc && img.px) {
		doldoc_layout(doc, PAGE_W);
		doldoc_render(doc, &img, 0, 0, PAGE_W, PAGE_H, scroll);
		err = encode_png(&img, png);
	}
	free(img.px);
	doldoc_free(doc);
	return err;
}

static cgtp_err image_result(const cgtp_buf *png, cgtp_buf *out)
{
	static const char digits[] =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	const unsigned char *p = (const unsigned char *)png->data;
	cgtp_err err = cgtp_buf_append_str(out, CGTP_TOOL_IMAGE_PREFIX "image/png\n");
	size_t i;

	for (i = 0; err == CGTP_OK && i < png->len; i += 3) {
		unsigned long v = (unsigned long)p[i] << 16 |
		                  (i + 1 < png->len ? (unsigned long)p[i + 1] << 8 : 0) |
		                  (i + 2 < png->len ? p[i + 2] : 0);
		char quad[4];

		quad[0] = digits[v >> 18 & 63];
		quad[1] = digits[v >> 12 & 63];
		quad[2] = i + 1 < png->len ? digits[v >> 6 & 63] : '=';
		quad[3] = i + 2 < png->len ? digits[v & 63] : '=';
		err = cgtp_buf_append(out, quad, 4);
	}
	return err;
}

/* ------------------------------------------------------------------ */
/* Tool host                                                          */
/* ------------------------------------------------------------------ */

static const cgtp_tool_def *dd_prepare(void *self, cgtp_cancel_fn cancelled, void *cancel_data,
                                       cgtp_notice_fn notice, void *notice_data, size_t *count)
{
	(void)self;
	(void)cancelled;
	(void)cancel_data;
	(void)notice;
	(void)notice_data;
	*count = sizeof defs / sizeof defs[0];
	return defs;
}

static cgtp_err dd_preview(void *self, const char *name, const char *input, char **text)
{
	const struct dd *dd = self;
	cgtp_json *in = NULL;
	const char *path;
	const char *content;
	char *before = NULL;
	size_t before_len = 0;
	size_t len = 0;
	cgtp_buf view;
	cgtp_err err = CGTP_OK;

	*text = NULL;
	if (strcmp(name, "doldoc_write") != 0)
		return CGTP_OK;
	if (cgtp_json_parse(input, strlen(input), &in) != CGTP_OK)
		return CGTP_ERR_PARSE;
	path = cgtp_json_string(cgtp_json_get(in, "path"), NULL);
	content = cgtp_json_string(cgtp_json_get(in, "content"), &len);
	cgtp_buf_init(&view);
	/* What cannot be written needs no approval: call() refuses it. */
	if (path && content && replaceable(dd, path, &before, &before_len) == CGTP_OK) {
		size_t head;

		err = cgtp_buf_append_str(&view, before ? "Change the document " :
		                                          "Create the document ");
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(&view, path);
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(&view, "\n\n");
		head = view.len;
		if (err == CGTP_OK)
			err = cgtp_diff_unified(path, before, before_len, content, len, &view);
		if (err == CGTP_OK && view.len == head)
			err = cgtp_buf_append_str(&view, "(no change)");
		if (err == CGTP_OK)
			*text = cgtp_buf_steal(&view, NULL);
	}
	free(before);
	cgtp_buf_free(&view);
	cgtp_json_free(in);
	return err;
}

static cgtp_err failure(cgtp_buf *out, int *is_error, const char *why)
{
	*is_error = 1;
	return cgtp_buf_append_str(out, why);
}

static cgtp_err dd_call(void *self, const char *name, const char *input, cgtp_cancel_fn cancelled,
                        void *cancel_data, cgtp_buf *out, int *is_error)
{
	static const char unreadable[] = "Refused: no such readable document below doldoc.root";
	const struct dd *dd = self;
	cgtp_json *in = NULL;
	const char *path;
	const char *content;
	char *data = NULL;
	char why[512];
	size_t len = 0;
	cgtp_err err;

	(void)cancelled;
	(void)cancel_data;
	*is_error = 0;
	if (cgtp_json_parse(input, strlen(input), &in) != CGTP_OK ||
	    (path = cgtp_json_string(cgtp_json_get(in, "path"), NULL)) == NULL) {
		err = failure(out, is_error, "Refused: invalid input");
	} else if (strcmp(name, "doldoc_write") == 0) {
		content = cgtp_json_string(cgtp_json_get(in, "content"), &len);
		if (!content) {
			err = failure(out, is_error, "Refused: invalid input");
		} else {
			size_t before_len = 0;

			if (replaceable(dd, path, &data, &before_len) != CGTP_OK)
				err = failure(out, is_error, "Refused: the existing file is off limits, too "
				                             "large or holds pictures");
			else if (cgtp_project_write(dd->root, path, content, len, why, sizeof why) != CGTP_OK)
				err = failure(out, is_error, why);
			else
				err = cgtp_buf_append_str(out, "Written.");
		}
	} else if (load(dd, path, &data, &len) != CGTP_OK) {
		err = failure(out, is_error, unreadable);
	} else if (strcmp(name, "doldoc_view") == 0) {
		double asked = cgtp_json_number(cgtp_json_get(in, "scroll"));
		int scroll = asked > 0 && asked < MAX_SCROLL ? (int)asked : 0;
		cgtp_buf png;

		cgtp_buf_init(&png);
		err = render(data, len, scroll, &png);
		if (err == CGTP_OK)
			err = image_result(&png, out);
		cgtp_buf_free(&png);
	} else {
		/* Pictures live after the first NUL byte; only the source is text. */
		size_t text = strlen(data);

		if (!cgtp_expand_is_text(data, text))
			err = failure(out, is_error, "Refused: not a UTF-8 document");
		else
			err = cgtp_buf_append(out, data, text);
		if (err == CGTP_OK && !*is_error && text < len)
			err = cgtp_buf_append_str(out, "\n[the document also holds pictures]");
	}
	free(data);
	cgtp_json_free(in);
	return err;
}

/* ------------------------------------------------------------------ */
/* /doldoc                                                            */
/* ------------------------------------------------------------------ */

static cgtp_err export_png(const struct dd *dd, const char *args, cgtp_buf *reply)
{
	char source[1025];
	char target[1025];
	char extra[2];
	char path[CGTP_PROJECT_PATH_MAX];
	char *data = NULL;
	size_t len = 0;
	cgtp_buf png;
	cgtp_err err;
	FILE *fp;
	int ok;

	if (sscanf(args, "%1024s %1024s %1s", source, target, extra) != 2 || strchr(target, '/') ||
	    !cgtp_project_name_ok(target) || !join(dd, target, path, sizeof path))
		return cgtp_buf_append_str(reply, "Usage: /doldoc png FILE.DD OUT.png (OUT is a new "
		                                  "file directly in doldoc.root)");
	if (load(dd, source, &data, &len) != CGTP_OK)
		return cgtp_buf_append_str(reply, "No such readable document below doldoc.root.");
	cgtp_buf_init(&png);
	err = render(data, len, 0, &png);
	free(data);
	if (err == CGTP_OK) {
		/* Exclusive creation: nothing is overwritten or followed. */
		fp = fopen(path, "wbx");
		ok = fp && fwrite(png.data, 1, png.len, fp) == png.len;
		if (fp)
			ok = fclose(fp) == 0 && ok;
		err = cgtp_buf_append_str(reply, ok ? "Rendered to " :
		                                      "Could not create (does it exist?) ");
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(reply, path);
	}
	cgtp_buf_free(&png);
	return err;
}

static cgtp_err dd_command(cgtp_tool_host *host, const char *args, cgtp_buf *reply)
{
	const struct dd *dd = host->self;
	char *data = NULL;
	size_t len = 0;
	cgtp_err err;

	if (!*args)
		return cgtp_buf_append_str(reply, "Usage: /doldoc FILE.DD or /doldoc png FILE.DD "
		                                  "OUT.png");
	if (strncmp(args, "png ", 4) == 0)
		return export_png(dd, args + 4, reply);
	if (load(dd, args, &data, &len) != CGTP_OK || !cgtp_expand_is_text(data, strlen(data))) {
		free(data);
		return cgtp_buf_append_str(reply, "No such readable document below doldoc.root.");
	}
	err = cgtp_buf_append_str(reply, "````\n");
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(reply, data);
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(reply, "\n````");
	free(data);
	return err;
}

static void dd_destroy(cgtp_tool_host *host)
{
	if (host)
		free(host->self);
}

static cgtp_err dd_create(const cgtp_toolset_env *env, cgtp_tool_host **out)
{
	struct dd *dd = calloc(1, sizeof *dd);
	char reason[256] = "";
	size_t i;

	*out = NULL;
	if (!dd)
		return CGTP_ERR_NOMEM;
	for (i = 0; i < env->count && !reason[0]; i++) {
		if (strcmp(env->keys[i], "root") != 0)
			snprintf(reason, sizeof reason, "unknown setting doldoc.%s", env->keys[i]);
		else if (cgtp_project_root(env->values[i], dd->root, sizeof dd->root, reason,
		                           sizeof reason) == CGTP_OK)
			reason[0] = '\0';
	}
	if (!reason[0] && !dd->root[0])
		snprintf(reason, sizeof reason, "doldoc.root is required");
	if (reason[0]) {
		if (env->errbuf && env->errcap)
			snprintf(env->errbuf, env->errcap, "%s", reason);
		free(dd);
		return CGTP_ERR_PARSE;
	}
	dd->host.self = dd;
	dd->host.prepare = dd_prepare;
	dd->host.preview = dd_preview;
	dd->host.call = dd_call;
	*out = &dd->host;
	return CGTP_OK;
}

static const cgtp_toolset_iface dd_iface = { "doldoc", dd_create, dd_destroy, dd_command };

static const cgtp_module_info dd_info = {
	CGTP_MODULE_ABI_VERSION,
	CGTP_MODULE_TOOLS,
	"tools_doldoc",
	CGTP_TOOLSET_IFACE_VERSION,
	NULL,
	NULL,
	&dd_iface
};

CGTP_MODULE_ENTRY(&dd_info)
