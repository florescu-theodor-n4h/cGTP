/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * I2S microphones and cameras. Recording and capturing touch privacy, so
 * each one needs approval.
 *   i2s_devices=mic0  cameras=cam0  camera_formats=jpeg,png
 *   capture_dir=/home/me/captures
 * Helper: helper i2s DEVICE SECONDS
 *         helper camera CAMERA FORMAT WIDTH HEIGHT OUTPUT_FILE
 */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "gpio_internal.h"

/* Formats cameras and image tools commonly produce. */
static const struct {
	const char *name;
	const char *ext;
} formats[] = {
	{ "jpeg", "jpg" }, { "png", "png" }, { "bmp", "bmp" }, { "webp", "webp" }, { "ppm", "ppm" },
	{ "mjpeg", "mjpg" }, { "yuyv", "yuv" }, { "nv12", "nv12" }, { "raw10", "raw" }
};

static const char i2s_schema[] =
	"{\"type\":\"object\",\"properties\":{\"device\":{\"type\":\"string\"},"
	"\"seconds\":{\"type\":\"integer\"}},\"required\":[\"device\",\"seconds\"]}";
static const char camera_schema[] =
	"{\"type\":\"object\",\"properties\":{\"camera\":{\"type\":\"string\"},"
	"\"format\":{\"type\":\"string\"},\"width\":{\"type\":\"integer\"},"
	"\"height\":{\"type\":\"integer\"}},\"required\":[\"camera\",\"format\"]}";

static const char *extension(const char *format)
{
	size_t i;

	for (i = 0; format && i < sizeof formats / sizeof formats[0]; i++) {
		if (strcmp(format, formats[i].name) == 0)
			return formats[i].ext;
	}
	return NULL;
}

/* Membership in a comma separated list. */
static int listed(const char *list, const char *name)
{
	size_t n = strlen(name);

	while (*list) {
		size_t len = strcspn(list, ",");

		if (len == n && strncmp(list, name, n) == 0)
			return 1;
		list += len;
		if (*list == ',')
			list++;
	}
	return 0;
}

static cgtp_err setting(struct gpio *g, const char *key, const char *value, char *why, size_t cap)
{
	if (strcmp(key, "i2s_devices") == 0) {
		if (gpio_parse_names(value, g->mics, &g->nmics) != 0) {
			snprintf(why, cap, "i2s_devices must be names like mic0");
			return CGTP_ERR_PARSE;
		}
	} else if (strcmp(key, "cameras") == 0) {
		if (gpio_parse_names(value, g->cameras, &g->ncameras) != 0) {
			snprintf(why, cap, "cameras must be names like cam0");
			return CGTP_ERR_PARSE;
		}
	} else if (strcmp(key, "camera_formats") == 0) {
		char names[GPIO_MAX_NAMES][GPIO_NAME_LEN];
		size_t n = 0;
		size_t i;

		if (gpio_parse_names(value, names, &n) != 0 || strlen(value) >= sizeof g->camera_formats)
			n = 0;
		for (i = 0; i < n && extension(names[i]); i++)
			;
		if (n == 0 || i != n) {
			snprintf(why, cap, "camera_formats must name formats such as jpeg,png,bmp,webp,ppm,"
			         "mjpeg,yuyv,nv12,raw10");
			return CGTP_ERR_PARSE;
		}
		strcpy(g->camera_formats, value);
	} else if (strcmp(key, "capture_dir") == 0) {
		char reason[256];

		if (cgtp_sandbox_trusted_dir(value, g->capture_dir, sizeof g->capture_dir, reason,
		                             sizeof reason) != CGTP_OK) {
			snprintf(why, cap, "capture_dir: %s", reason);
			return CGTP_ERR_PARSE;
		}
	} else {
		return CGTP_ERR_NOT_FOUND;
	}
	return CGTP_OK;
}

static int validate(struct gpio *g, char *why, size_t cap)
{
	if (g->ncameras && !g->capture_dir[0]) {
		snprintf(why, cap, "cameras need gpio.capture_dir");
		return 0;
	}
	if (!g->camera_formats[0])
		strcpy(g->camera_formats, "jpeg,png,bmp");
	return 1;
}

static void describe(struct gpio *g)
{
	char names[256] = "";
	size_t used = 0;
	size_t i;

	for (i = 0; i < g->nmics && used < sizeof names; i++)
		used += (size_t)snprintf(names + used, sizeof names - used, " %s", g->mics[i]);
	if (g->nmics)
		gpio_add_def(g, "i2s_capture", i2s_schema,
		             "Record 1..10 seconds from an I2S microphone and get its levels; the user "
		             "approves each recording. Devices:%s", names);
	used = 0;
	names[0] = '\0';
	for (i = 0; i < g->ncameras && used < sizeof names; i++)
		used += (size_t)snprintf(names + used, sizeof names - used, " %s", g->cameras[i]);
	if (g->ncameras)
		gpio_add_def(g, "camera_capture", camera_schema,
		             "Take a picture (width and height 16..4096); the user approves each capture "
		             "and the result is a file path. Cameras:%s. Formats: %s", names,
		             g->camera_formats);
}

static int check(struct gpio *g, const char *tool, const cgtp_json *in, struct gpio_request *req,
                 int *ok, char *why, size_t cap)
{
	long seconds;
	long width = 640;
	long height = 480;
	const char *name;
	const char *format;
	const char *ext;
	int n;

	if (strcmp(tool, "i2s_capture") != 0 && strcmp(tool, "camera_capture") != 0)
		return 0;
	*ok = 0;
	if (strcmp(tool, "i2s_capture") == 0) {
		name = cgtp_json_string(cgtp_json_get(in, "device"), NULL);
		if (!gpio_has_name(g->mics, g->nmics, name) ||
		    gpio_get_int(in, "seconds", 1, 10, &seconds) != 0) {
			snprintf(why, cap, "Refused: unknown device or seconds outside 1..10");
			return 1;
		}
		gpio_arg(req, "i2s");
		gpio_arg(req, "%s", name);
		gpio_arg(req, "%ld", seconds);
		req->timeout_ms = (int)seconds * 1000 + 5000;
		req->changes_world = 1;
		snprintf(req->preview, sizeof req->preview, "record %ld s from microphone '%s'", seconds,
		         name);
		*ok = 1;
		return 1;
	}
	name = cgtp_json_string(cgtp_json_get(in, "camera"), NULL);
	format = cgtp_json_string(cgtp_json_get(in, "format"), NULL);
	ext = extension(format);
	if (!gpio_has_name(g->cameras, g->ncameras, name) || !ext || !listed(g->camera_formats, format) ||
	    (cgtp_json_get(in, "width") && gpio_get_int(in, "width", 16, 4096, &width) != 0) ||
	    (cgtp_json_get(in, "height") && gpio_get_int(in, "height", 16, 4096, &height) != 0)) {
		snprintf(why, cap, "Refused: unknown camera or format, or size outside 16..4096");
		return 1;
	}
	/* The file name is chosen here, never by the model. */
	n = snprintf(req->produces, sizeof req->produces, "%s/cgtp-capture-%ld-%u.%s", g->capture_dir,
	             (long)time(NULL), ++g->captures, ext);
	if (n < 0 || (size_t)n >= sizeof req->produces)
		req->overflow = 1;
	gpio_arg(req, "camera");
	gpio_arg(req, "%s", name);
	gpio_arg(req, "%s", format);
	gpio_arg(req, "%ld", width);
	gpio_arg(req, "%ld", height);
	gpio_arg(req, "%s", req->produces);
	req->timeout_ms = 15000;
	req->changes_world = 1;
	snprintf(req->preview, sizeof req->preview, "take a %ldx%ld %s picture with camera '%s'", width,
	         height, format, name);
	*ok = 1;
	return 1;
}

const gpio_plugin gpio_plugin_media = { "media", setting, validate, describe, check };
