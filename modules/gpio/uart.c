/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * UART boards (Arduino and friends): serial_send and serial_read on ports
 * the helper maps to devices.  serial_ports=uno,nano  serial_max=64
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpio_internal.h"

static const char send_schema[] =
	"{\"type\":\"object\",\"properties\":{\"port\":{\"type\":\"string\"},"
	"\"data\":{\"type\":\"string\"}},\"required\":[\"port\",\"data\"]}";
static const char read_schema[] =
	"{\"type\":\"object\",\"properties\":{\"port\":{\"type\":\"string\"},"
	"\"max_bytes\":{\"type\":\"integer\"},\"timeout_ms\":{\"type\":\"integer\"}},"
	"\"required\":[\"port\"]}";

static cgtp_err setting(struct gpio *g, const char *key, const char *value, char *why, size_t cap)
{
	long v;

	if (strcmp(key, "serial_ports") == 0) {
		if (gpio_parse_names(value, g->ports, &g->nports) != 0) {
			snprintf(why, cap, "serial_ports must be names like uno,nano");
			return CGTP_ERR_PARSE;
		}
	} else if (strcmp(key, "serial_max") == 0) {
		if (gpio_parse_long(value, strlen(value), 1, 256, &v) != 0) {
			snprintf(why, cap, "serial_max must be 1..256");
			return CGTP_ERR_PARSE;
		}
		g->serial_max = (size_t)v;
	} else {
		return CGTP_ERR_NOT_FOUND;
	}
	return CGTP_OK;
}

static void describe(struct gpio *g)
{
	char ports[256] = "";
	size_t used = 0;
	size_t i;

	if (!g->nports)
		return;
	for (i = 0; i < g->nports && used < sizeof ports; i++)
		used += (size_t)snprintf(ports + used, sizeof ports - used, " %s", g->ports[i]);
	gpio_add_def(g, "serial_send", send_schema,
	             "Send one line of printable ASCII (max %zu) to a serial board; the user approves "
	             "each send. Ports:%s", g->serial_max, ports);
	gpio_add_def(g, "serial_read", read_schema,
	             "Read what a serial board printed (max_bytes up to 4096, timeout_ms up to 5000). "
	             "Ports:%s", ports);
}

/* Printable ASCII and newlines only, so the helper never sees control bytes. */
static int clean(const char *s, size_t len, size_t max)
{
	size_t i;

	if (len == 0 || len > max)
		return 0;
	for (i = 0; i < len; i++) {
		unsigned char c = (unsigned char)s[i];

		if (!(c == '\n' || (c >= 0x20 && c < 0x7F)))
			return 0;
	}
	return 1;
}

static int check(struct gpio *g, const char *tool, const cgtp_json *in, struct gpio_request *req,
                 int *ok, char *why, size_t cap)
{
	const char *port = cgtp_json_string(cgtp_json_get(in, "port"), NULL);
	const char *data;
	size_t len = 0;
	long max = 1024;
	long timeout = 1000;

	if (strcmp(tool, "serial_send") != 0 && strcmp(tool, "serial_read") != 0)
		return 0;
	*ok = 0;
	if (!gpio_has_name(g->ports, g->nports, port)) {
		snprintf(why, cap, "Refused: unknown serial port");
		return 1;
	}
	if (strcmp(tool, "serial_read") == 0) {
		if ((cgtp_json_get(in, "max_bytes") && gpio_get_int(in, "max_bytes", 1, 4096, &max) != 0) ||
		    (cgtp_json_get(in, "timeout_ms") &&
		     gpio_get_int(in, "timeout_ms", 1, 5000, &timeout) != 0)) {
			snprintf(why, cap, "Refused: max_bytes 1..4096 and timeout_ms 1..5000");
			return 1;
		}
		gpio_arg(req, "serial-read");
		gpio_arg(req, "%s", port);
		gpio_arg(req, "%ld", max);
		gpio_arg(req, "%ld", timeout);
		req->timeout_ms = (int)timeout + 2000;
		req->output_limit = (size_t)max + 256;
		*ok = 1;
		return 1;
	}
	data = cgtp_json_string(cgtp_json_get(in, "data"), &len);
	if (!data || !clean(data, len, g->serial_max)) {
		snprintf(why, cap, "Refused: data must be 1..%zu printable ASCII characters",
		         g->serial_max);
		return 1;
	}
	req->input = malloc(len + 1);
	if (!req->input) {
		snprintf(why, cap, "Refused: out of memory");
		return 1;
	}
	memcpy(req->input, data, len + 1);
	gpio_arg(req, "serial");
	gpio_arg(req, "%s", port);
	req->changes_world = 1;
	snprintf(req->preview, sizeof req->preview, "send to serial port '%s':\n\n%s", port, data);
	*ok = 1;
	return 1;
}

const gpio_plugin gpio_plugin_uart = { "uart", setting, NULL, describe, check };
