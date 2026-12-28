/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Picture decoding module. BMP and PPM are decoded here; PNG, JPEG and
 * WebP use their libraries when the build found them.
 */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pictures.h"

#ifdef CGTP_HAVE_PNG
#include <png.h>
#endif
#ifdef CGTP_HAVE_JPEG
#include <jpeglib.h>
#endif
#ifdef CGTP_HAVE_WEBP
#include <webp/decode.h>
#endif

static cgtp_err reject(char *why, size_t cap, const char *reason)
{
	if (why && cap)
		snprintf(why, cap, "%s", reason);
	return CGTP_ERR_PARSE;
}

/* Allocates the output after checking the dimensions. */
static cgtp_err make(cgtp_picture *out, unsigned long w, unsigned long h, char *why, size_t cap)
{
	if (w == 0 || h == 0 || w > CGTP_PICTURE_MAX_SIDE || h > CGTP_PICTURE_MAX_SIDE ||
	    w * h > CGTP_PICTURE_MAX_PIXELS)
		return reject(why, cap, "picture dimensions are zero or too large");
	out->rgba = malloc(w * h * 4);
	if (!out->rgba)
		return CGTP_ERR_NOMEM;
	out->width = (unsigned)w;
	out->height = (unsigned)h;
	return CGTP_OK;
}

static unsigned long le16(const unsigned char *p)
{
	return (unsigned long)p[0] | (unsigned long)p[1] << 8;
}

static unsigned long le32(const unsigned char *p)
{
	return le16(p) | le16(p + 2) << 16;
}

/* Uncompressed BMP: 8 bit with palette, 24 or 32 bit. */
static cgtp_err decode_bmp(const unsigned char *d, size_t len, cgtp_picture *out, char *why,
                           size_t cap)
{
	unsigned long off, hdr, w, bpp, comp, colors, stride, x, y;
	long raw_h;
	int top_down;
	cgtp_err err;

	if (len < 54)
		return reject(why, cap, "truncated BMP header");
	off = le32(d + 10);
	hdr = le32(d + 14);
	w = le32(d + 18);
	raw_h = (long)(int)le32(d + 22);
	bpp = le16(d + 28);
	comp = le32(d + 30);
	colors = le32(d + 46);
	if (hdr < 40 || le16(d + 26) != 1 || (bpp != 8 && bpp != 24 && bpp != 32) || comp != 0)
		return reject(why, cap, "unsupported BMP (only uncompressed 8, 24 and 32 bit)");
	if (raw_h == 0 || raw_h < -(long)CGTP_PICTURE_MAX_SIDE || raw_h > (long)CGTP_PICTURE_MAX_SIDE ||
	    w > CGTP_PICTURE_MAX_SIDE)
		return reject(why, cap, "picture dimensions are zero or too large");
	top_down = raw_h < 0;
	if (bpp == 8 && (colors == 0 || colors > 256))
		colors = 256;
	stride = (w * bpp / 8 + 3) & ~3UL;
	if (off > len || stride * (unsigned long)(top_down ? -raw_h : raw_h) > len - off ||
	    (bpp == 8 && 14 + hdr + colors * 4 > off))
		return reject(why, cap, "truncated BMP data");
	err = make(out, w, (unsigned long)(top_down ? -raw_h : raw_h), why, cap);
	if (err != CGTP_OK)
		return err;
	for (y = 0; y < out->height; y++) {
		const unsigned char *row = d + off + stride * (top_down ? y : out->height - 1 - y);
		unsigned char *px = out->rgba + (size_t)y * out->width * 4;

		for (x = 0; x < w; x++, px += 4) {
			const unsigned char *s = bpp == 8 ? d + 14 + hdr + (size_t)row[x] * 4 :
			                         row + x * (bpp / 8);

			if (bpp == 8 && row[x] >= colors) {
				px[0] = px[1] = px[2] = 0;
			} else {
				px[0] = s[2];
				px[1] = s[1];
				px[2] = s[0];
			}
			px[3] = 255;
		}
	}
	return CGTP_OK;
}

/* Binary PPM (P6), maxval up to 255. */
static cgtp_err decode_ppm(const unsigned char *d, size_t len, cgtp_picture *out, char *why,
                           size_t cap)
{
	unsigned long v[3] = { 0, 0, 0 };
	size_t pos = 2;
	size_t i;
	int k;
	cgtp_err err;

	for (k = 0; k < 3; k++) {
		while (pos < len && (d[pos] == ' ' || d[pos] == '\n' || d[pos] == '\r' || d[pos] == '\t' ||
		                     d[pos] == '#')) {
			if (d[pos] == '#')
				while (pos < len && d[pos] != '\n')
					pos++;
			else
				pos++;
		}
		if (pos >= len || d[pos] < '0' || d[pos] > '9')
			return reject(why, cap, "bad PPM header");
		while (pos < len && d[pos] >= '0' && d[pos] <= '9' && v[k] < 100000)
			v[k] = v[k] * 10 + (unsigned long)(d[pos++] - '0');
	}
	pos++;
	if (v[2] == 0 || v[2] > 255)
		return reject(why, cap, "unsupported PPM (maxval above 255)");
	err = make(out, v[0], v[1], why, cap);
	if (err != CGTP_OK)
		return err;
	if (pos > len || (len - pos) / 3 < (size_t)out->width * out->height) {
		free(out->rgba);
		out->rgba = NULL;
		return reject(why, cap, "truncated PPM data");
	}
	for (i = 0; i < (size_t)out->width * out->height; i++) {
		out->rgba[i * 4] = (unsigned char)(d[pos + i * 3] * 255u / v[2]);
		out->rgba[i * 4 + 1] = (unsigned char)(d[pos + i * 3 + 1] * 255u / v[2]);
		out->rgba[i * 4 + 2] = (unsigned char)(d[pos + i * 3 + 2] * 255u / v[2]);
		out->rgba[i * 4 + 3] = 255;
	}
	return CGTP_OK;
}

#ifdef CGTP_HAVE_PNG
static cgtp_err decode_png(const unsigned char *d, size_t len, cgtp_picture *out, char *why,
                           size_t cap)
{
	png_image image;
	cgtp_err err;

	memset(&image, 0, sizeof image);
	image.version = PNG_IMAGE_VERSION;
	if (!png_image_begin_read_from_memory(&image, d, len))
		return reject(why, cap, image.message[0] ? image.message : "bad PNG");
	image.format = PNG_FORMAT_RGBA;
	err = make(out, image.width, image.height, why, cap);
	if (err != CGTP_OK) {
		png_image_free(&image);
		return err;
	}
	if (!png_image_finish_read(&image, NULL, out->rgba, 0, NULL)) {
		free(out->rgba);
		out->rgba = NULL;
		return reject(why, cap, image.message[0] ? image.message : "bad PNG");
	}
	return CGTP_OK;
}
#endif

#ifdef CGTP_HAVE_JPEG
struct jpeg_guard {
	struct jpeg_error_mgr base;
	jmp_buf jump;
	char message[JMSG_LENGTH_MAX];
};

static void jpeg_fail(j_common_ptr info)
{
	struct jpeg_guard *g = (struct jpeg_guard *)info->err;

	g->base.format_message(info, g->message);
	longjmp(g->jump, 1);
}

static void jpeg_quiet(j_common_ptr info)
{
	(void)info;
}

static cgtp_err decode_jpeg(const unsigned char *d, size_t len, cgtp_picture *out, char *why,
                            size_t cap)
{
	struct jpeg_decompress_struct info;
	struct jpeg_guard guard;
	unsigned char *row = NULL;
	/* volatile: they change between setjmp and a possible longjmp. */
	unsigned char *volatile pixels = NULL;
	cgtp_err err;

	memset(&info, 0, sizeof info);
	info.err = jpeg_std_error(&guard.base);
	guard.base.error_exit = jpeg_fail;
	guard.base.output_message = jpeg_quiet;
	if (setjmp(guard.jump)) {
		jpeg_destroy_decompress(&info);
		free(pixels);
		out->rgba = NULL;
		return reject(why, cap, guard.message);
	}
	jpeg_create_decompress(&info);
	jpeg_mem_src(&info, d, (unsigned long)len);
	jpeg_read_header(&info, TRUE);
	info.out_color_space = JCS_RGB;
	err = make(out, info.image_width, info.image_height, why, cap);
	if (err != CGTP_OK) {
		jpeg_destroy_decompress(&info);
		return err;
	}
	pixels = out->rgba;
	jpeg_start_decompress(&info);
	if (info.output_components != 3 || info.output_width != out->width ||
	    info.output_height != out->height)
		longjmp(guard.jump, 1);
	while (info.output_scanline < info.output_height) {
		unsigned x;
		unsigned char *px = pixels + (size_t)info.output_scanline * out->width * 4;

		/* Decode into the end of the RGBA row, then spread it out. */
		row = px + (size_t)out->width;
		jpeg_read_scanlines(&info, &row, 1);
		for (x = 0; x < out->width; x++) {
			px[x * 4] = row[x * 3];
			px[x * 4 + 1] = row[x * 3 + 1];
			px[x * 4 + 2] = row[x * 3 + 2];
			px[x * 4 + 3] = 255;
		}
	}
	jpeg_finish_decompress(&info);
	jpeg_destroy_decompress(&info);
	return CGTP_OK;
}
#endif

#ifdef CGTP_HAVE_WEBP
static cgtp_err decode_webp(const unsigned char *d, size_t len, cgtp_picture *out, char *why,
                            size_t cap)
{
	int w = 0;
	int h = 0;
	cgtp_err err;

	if (!WebPGetInfo(d, len, &w, &h))
		return reject(why, cap, "bad WebP");
	err = make(out, (unsigned long)w, (unsigned long)h, why, cap);
	if (err != CGTP_OK)
		return err;
	if (!WebPDecodeRGBAInto(d, len, out->rgba, (size_t)w * (size_t)h * 4, w * 4)) {
		free(out->rgba);
		out->rgba = NULL;
		return reject(why, cap, "bad WebP");
	}
	return CGTP_OK;
}
#endif

static cgtp_err decode(const unsigned char *d, size_t len, cgtp_picture *out, char *why, size_t cap)
{
	if (!d || !out)
		return CGTP_ERR_INVALID;
	memset(out, 0, sizeof *out);
	if (len > CGTP_PICTURE_MAX_FILE)
		return reject(why, cap, "file too large");
	if (len >= 2 && d[0] == 'B' && d[1] == 'M')
		return decode_bmp(d, len, out, why, cap);
	if (len >= 2 && d[0] == 'P' && d[1] == '6')
		return decode_ppm(d, len, out, why, cap);
#ifdef CGTP_HAVE_PNG
	if (len >= 8 && memcmp(d, "\x89PNG\r\n\x1a\n", 8) == 0)
		return decode_png(d, len, out, why, cap);
#endif
#ifdef CGTP_HAVE_JPEG
	if (len >= 3 && d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF)
		return decode_jpeg(d, len, out, why, cap);
#endif
#ifdef CGTP_HAVE_WEBP
	if (len >= 12 && memcmp(d, "RIFF", 4) == 0 && memcmp(d + 8, "WEBP", 4) == 0)
		return decode_webp(d, len, out, why, cap);
#endif
	return reject(why, cap, "unknown or unsupported picture format");
}

static cgtp_err load(const char *path, cgtp_picture *out, char *why, size_t cap)
{
	unsigned char *data = NULL;
	size_t len = 0;
	size_t size = 0;
	FILE *fp;
	cgtp_err err;

	memset(out, 0, sizeof *out);
	fp = path ? fopen(path, "rb") : NULL;
	if (!fp)
		return reject(why, cap, "cannot open the file");
	for (;;) {
		size_t got;

		if (len == size) {
			unsigned char *nd;

			if (size >= CGTP_PICTURE_MAX_FILE) {
				free(data);
				fclose(fp);
				return reject(why, cap, "file too large");
			}
			size = size ? size * 2 : 65536;
			nd = realloc(data, size);
			if (!nd) {
				free(data);
				fclose(fp);
				return CGTP_ERR_NOMEM;
			}
			data = nd;
		}
		got = fread(data + len, 1, size - len, fp);
		len += got;
		if (got == 0)
			break;
	}
	err = ferror(fp) ? reject(why, cap, "cannot read the file") : CGTP_OK;
	fclose(fp);
	if (err == CGTP_OK)
		err = decode(data, len, out, why, cap);
	free(data);
	return err;
}

static void release(cgtp_picture *p)
{
	if (!p)
		return;
	free(p->rgba);
	memset(p, 0, sizeof *p);
}

static const cgtp_pictures_iface pictures_iface = {
	"BMP PPM"
#ifdef CGTP_HAVE_PNG
	" PNG"
#endif
#ifdef CGTP_HAVE_JPEG
	" JPEG"
#endif
#ifdef CGTP_HAVE_WEBP
	" WebP"
#endif
	,
	decode,
	load,
	release
};

static const cgtp_module_info pictures_info = {
	CGTP_MODULE_ABI_VERSION,
	CGTP_MODULE_PICTURES,
	"pictures",
	CGTP_PICTURES_IFACE_VERSION,
	NULL,
	NULL,
	&pictures_iface
};

CGTP_MODULE_ENTRY(&pictures_info)
