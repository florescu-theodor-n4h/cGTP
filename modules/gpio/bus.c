/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * I2C and I3C: transfers to listed bus:address pairs. A transfer that
 * writes needs approval; a pure read does not.
 *   i2c_devices=1:0x48,1:0x3c  i3c_devices=0:0x08
 * Helper: helper i2c|i3c BUS ADDRESS READ_LEN, bytes to write in hex on stdin.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpio_internal.h"

#define MAX_TRANSFER 32

static const char schema[] =
	"{\"type\":\"object\",\"properties\":{\"bus\":{\"type\":\"integer\"},"
	"\"address\":{\"type\":\"integer\"},"
	"\"write\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},"
	"\"read\":{\"type\":\"integer\"}},\"required\":[\"bus\",\"address\"]}";

static int parse_devices(const char *s, struct bus_device *out, size_t *count, long lo, long hi)
{
	*count = 0;
	while (*s) {
		size_t n = strcspn(s, ",");
		const char *colon = memchr(s, ':', n);
		long bus;
		long addr;

		if (!colon || *count >= GPIO_MAX_PINS ||
		    gpio_parse_long(s, (size_t)(colon - s), 0, 15, &bus) != 0 ||
		    gpio_parse_long(colon + 1, n - (size_t)(colon + 1 - s), lo, hi, &addr) != 0)
			return -1;
		out[*count].bus = (int)bus;
		out[(*count)++].address = (int)addr;
		s += n;
		if (*s == ',')
			s++;
	}
	return 0;
}

static cgtp_err setting(struct gpio *g, const char *key, const char *value, char *why, size_t cap)
{
	if (strcmp(key, "i2c_devices") == 0) {
		/* 7-bit addresses outside the reserved ranges. */
		if (parse_devices(value, g->i2c, &g->ni2c, 0x03, 0x77) != 0) {
			snprintf(why, cap, "i2c_devices must look like 1:0x48,1:0x3c");
			return CGTP_ERR_PARSE;
		}
	} else if (strcmp(key, "i3c_devices") == 0) {
		if (parse_devices(value, g->i3c, &g->ni3c, 0x08, 0x7d) != 0) {
			snprintf(why, cap, "i3c_devices must look like 0:0x08");
			return CGTP_ERR_PARSE;
		}
	} else {
		return CGTP_ERR_NOT_FOUND;
	}
	return CGTP_OK;
}

static void list(const struct bus_device *d, size_t n, char *out, size_t cap)
{
	size_t used = 0;
	size_t i;

	out[0] = '\0';
	for (i = 0; i < n && used < cap; i++)
		used += (size_t)snprintf(out + used, cap - used, " %d:0x%02x", d[i].bus, d[i].address);
}

static void describe(struct gpio *g)
{
	char devices[256];

	if (g->ni2c) {
		list(g->i2c, g->ni2c, devices, sizeof devices);
		gpio_add_def(g, "i2c_transfer", schema,
		             "I2C transfer: write up to 32 bytes, then read up to 32; writing needs the "
		             "user's approval. Devices (bus:address):%s", devices);
	}
	if (g->ni3c) {
		list(g->i3c, g->ni3c, devices, sizeof devices);
		gpio_add_def(g, "i3c_transfer", schema,
		             "I3C private transfer: write up to 32 bytes, then read up to 32; writing "
		             "needs the user's approval. Devices (bus:address):%s", devices);
	}
}

static int check(struct gpio *g, const char *tool, const cgtp_json *in, struct gpio_request *req,
                 int *ok, char *why, size_t cap)
{
	int i3c = strcmp(tool, "i3c_transfer") == 0;
	const struct bus_device *devs = i3c ? g->i3c : g->i2c;
	size_t ndevs = i3c ? g->ni3c : g->ni2c;
	const cgtp_json *write = cgtp_json_get(in, "write");
	size_t nwrite = cgtp_json_size(write);
	char hex[MAX_TRANSFER * 3 + 2] = "";
	long bus;
	long addr;
	long nread = 0;
	size_t i;

	if (!i3c && strcmp(tool, "i2c_transfer") != 0)
		return 0;
	*ok = 0;
	if (gpio_get_int(in, "bus", 0, 15, &bus) != 0 || gpio_get_int(in, "address", 0, 127, &addr) != 0) {
		snprintf(why, cap, "Refused: bus and address must be integers");
		return 1;
	}
	for (i = 0; i < ndevs && !(devs[i].bus == bus && devs[i].address == addr); i++)
		;
	if (i == ndevs) {
		snprintf(why, cap, "Refused: %ld:0x%02lx is not a listed device", bus, addr);
		return 1;
	}
	if ((write && cgtp_json_typeof(write) != CGTP_JSON_ARRAY) || nwrite > MAX_TRANSFER ||
	    (cgtp_json_get(in, "read") && gpio_get_int(in, "read", 0, MAX_TRANSFER, &nread) != 0) ||
	    (nwrite == 0 && nread == 0)) {
		snprintf(why, cap, "Refused: write 0..32 bytes and read 0..32 bytes, not both empty");
		return 1;
	}
	for (i = 0; i < nwrite; i++) {
		const cgtp_json *b = cgtp_json_at(write, i);
		double v = cgtp_json_number(b);

		if (cgtp_json_typeof(b) != CGTP_JSON_NUMBER || v < 0 || v > 255 || v != (double)(int)v) {
			snprintf(why, cap, "Refused: bytes must be integers 0..255");
			return 1;
		}
		snprintf(hex + i * 3, 4, "%02x ", (unsigned)v);
	}
	req->input = malloc(strlen(hex) + 2);
	if (!req->input) {
		snprintf(why, cap, "Refused: out of memory");
		return 1;
	}
	sprintf(req->input, "%s\n", hex);
	gpio_arg(req, i3c ? "i3c" : "i2c");
	gpio_arg(req, "%ld", bus);
	gpio_arg(req, "0x%02lx", addr);
	gpio_arg(req, "%ld", nread);
	req->changes_world = nwrite > 0;
	snprintf(req->preview, sizeof req->preview, "%s write to %ld:0x%02lx: %s(then read %ld bytes)",
	         i3c ? "I3C" : "I2C", bus, addr, hex, nread);
	*ok = 1;
	return 1;
}

const gpio_plugin gpio_plugin_bus = { "bus", setting, NULL, describe, check };
