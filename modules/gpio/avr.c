/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Flashing AVR boards (Arduino Uno, Nano, Mega...) with avrdude.
 *   flasher=/usr/bin/avrdude
 *   firmware_dir=/home/me/firmware
 *   avr_boards=uno:atmega328p:/dev/ttyACM0:115200,mega:atmega2560:/dev/ttyACM1:115200:wiring
 *
 * Only Intel HEX files inside firmware_dir are accepted and checked record
 * by record first. The command line is fixed here and only ever writes
 * flash memory: never fuses or lock bits.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpio_internal.h"

#define MAX_HEX_FILE (1024L * 1024L)
#define MAX_FLASH (256L * 1024L)

static const char schema[] =
	"{\"type\":\"object\",\"properties\":{\"board\":{\"type\":\"string\"},"
	"\"firmware\":{\"type\":\"string\",\"description\":\"File name inside the firmware "
	"directory, an Intel HEX file\"}},\"required\":[\"board\",\"firmware\"]}";

static const char *const programmers[] = { "arduino", "wiring", "avr109", "stk500v1", "stk500v2" };

static int word(const char *s, size_t n, size_t max)
{
	size_t i;

	if (n == 0 || n >= max)
		return 0;
	for (i = 0; i < n; i++) {
		if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_'))
			return 0;
	}
	return 1;
}

/* name:mcu:port[:baud[:programmer]] */
static int parse_board(const char *s, size_t n, struct avr_board *b)
{
	const char *field[5];
	size_t len[5];
	size_t count = 0;
	size_t i;
	long baud = 115200;

	while (count < 5) {
		const char *colon = memchr(s, ':', n);

		field[count] = s;
		len[count++] = colon ? (size_t)(colon - s) : n;
		if (!colon)
			break;
		n -= (size_t)(colon - s) + 1;
		s = colon + 1;
	}
	if (count < 3 || !word(field[0], len[0], sizeof b->name) ||
	    !word(field[1], len[1], sizeof b->mcu) || len[2] < 6 || len[2] >= sizeof b->port ||
	    strncmp(field[2], "/dev/", 5) != 0)
		return -1;
	for (i = 0; i < len[2]; i++) {
		char c = field[2][i];

		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
		      c == '/' || c == '_' || c == '-' || c == '.') || (c == '.' && field[2][i + 1] == '.'))
			return -1;
	}
	if (count >= 4 && gpio_parse_long(field[3], len[3], 300, 2000000, &baud) != 0)
		return -1;
	if (count == 5 && !word(field[4], len[4], sizeof b->programmer))
		return -1;
	memcpy(b->name, field[0], len[0]);
	b->name[len[0]] = '\0';
	memcpy(b->mcu, field[1], len[1]);
	b->mcu[len[1]] = '\0';
	memcpy(b->port, field[2], len[2]);
	b->port[len[2]] = '\0';
	snprintf(b->baud, sizeof b->baud, "%ld", baud);
	snprintf(b->programmer, sizeof b->programmer, "%.*s", count == 5 ? (int)len[4] : 7,
	         count == 5 ? field[4] : "arduino");
	return 0;
}

static cgtp_err setting(struct gpio *g, const char *key, const char *value, char *why, size_t cap)
{
	char reason[256];

	if (strcmp(key, "flasher") == 0) {
		if (cgtp_sandbox_trusted_program(value, g->flasher, sizeof g->flasher, reason,
		                                 sizeof reason) != CGTP_OK) {
			snprintf(why, cap, "flasher: %s", reason);
			return CGTP_ERR_PARSE;
		}
	} else if (strcmp(key, "firmware_dir") == 0) {
		if (cgtp_sandbox_trusted_dir(value, g->firmware_dir, sizeof g->firmware_dir, reason,
		                             sizeof reason) != CGTP_OK) {
			snprintf(why, cap, "firmware_dir: %s", reason);
			return CGTP_ERR_PARSE;
		}
	} else if (strcmp(key, "avr_boards") == 0) {
		g->nboards = 0;
		while (*value) {
			size_t n = strcspn(value, ",");

			if (g->nboards >= GPIO_MAX_NAMES ||
			    parse_board(value, n, &g->boards[g->nboards]) != 0) {
				snprintf(why, cap, "avr_boards must look like uno:atmega328p:/dev/ttyACM0[:baud"
				         "[:programmer]]");
				return CGTP_ERR_PARSE;
			}
			g->nboards++;
			value += n;
			if (*value == ',')
				value++;
		}
	} else {
		return CGTP_ERR_NOT_FOUND;
	}
	return CGTP_OK;
}

static int validate(struct gpio *g, char *why, size_t cap)
{
	size_t i;
	size_t k;

	if (g->nboards && (!g->flasher[0] || !g->firmware_dir[0])) {
		snprintf(why, cap, "avr_boards need gpio.flasher and gpio.firmware_dir");
		return 0;
	}
	for (i = 0; i < g->nboards; i++) {
		const char *prog = g->boards[i].programmer;

		for (k = 0; k < sizeof programmers / sizeof programmers[0]; k++) {
			if (strcmp(prog, programmers[k]) == 0)
				break;
		}
		if (k == sizeof programmers / sizeof programmers[0]) {
			snprintf(why, cap, "programmer '%s' is not one of arduino, wiring, avr109, stk500v1, "
			         "stk500v2", prog);
			return 0;
		}
	}
	return 1;
}

static void describe(struct gpio *g)
{
	char names[256] = "";
	size_t used = 0;
	size_t i;

	for (i = 0; i < g->nboards && used < sizeof names; i++)
		used += (size_t)snprintf(names + used, sizeof names - used, " %s (%s)", g->boards[i].name,
		                         g->boards[i].mcu);
	if (g->nboards)
		gpio_add_def(g, "avr_flash", schema,
		             "Flash an Intel HEX file from the user's firmware directory to an AVR board; "
		             "the user approves each flash. Boards:%s", names);
}

static int hex_digit(char c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 :
	       c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* Checks every record: syntax, checksum, a final end record, sizes. */
static int valid_hex(const char *path, long *data_bytes, char *why, size_t cap)
{
	FILE *fp = fopen(path, "rb");
	char line[600];
	long total = 0;
	long size = 0;
	int ended = 0;

	*data_bytes = 0;
	if (!fp) {
		snprintf(why, cap, "Refused: cannot read the firmware");
		return 0;
	}
	while (fgets(line, sizeof line, fp)) {
		size_t n = strcspn(line, "\r\n");
		unsigned sum = 0;
		size_t i;
		int count;
		int type;

		size += (long)strlen(line);
		if (n == 0)
			continue;
		if (ended || line[0] != ':' || n < 11 || n % 2 == 0 || size > MAX_HEX_FILE)
			goto bad;
		for (i = 1; i < n; i += 2) {
			int hi = hex_digit(line[i]);
			int lo = hex_digit(line[i + 1]);

			if (hi < 0 || lo < 0)
				goto bad;
			sum += (unsigned)(hi * 16 + lo);
		}
		count = hex_digit(line[1]) * 16 + hex_digit(line[2]);
		type = hex_digit(line[7]) * 16 + hex_digit(line[8]);
		if ((sum & 0xFF) != 0 || (size_t)count * 2 + 11 != n || type > 5)
			goto bad;
		if (type == 1)
			ended = 1;
		total += type == 0 ? count : 0;
	}
	fclose(fp);
	if (!ended || total == 0 || total > MAX_FLASH) {
		snprintf(why, cap, "Refused: not a complete Intel HEX file of at most 256 KiB");
		return 0;
	}
	*data_bytes = total;
	return 1;
bad:
	fclose(fp);
	snprintf(why, cap, "Refused: the firmware is not a valid Intel HEX file");
	return 0;
}

static int check(struct gpio *g, const char *tool, const cgtp_json *in, struct gpio_request *req,
                 int *ok, char *why, size_t cap)
{
	const char *board = cgtp_json_string(cgtp_json_get(in, "board"), NULL);
	const char *firmware = cgtp_json_string(cgtp_json_get(in, "firmware"), NULL);
	char path[CGTP_SANDBOX_PATH_MAX * 2];
	char file[CGTP_SANDBOX_PATH_MAX];
	const struct avr_board *b = NULL;
	long bytes;
	size_t i;
	int n;

	if (strcmp(tool, "avr_flash") != 0)
		return 0;
	*ok = 0;
	for (i = 0; board && i < g->nboards; i++) {
		if (strcmp(g->boards[i].name, board) == 0)
			b = &g->boards[i];
	}
	if (!b) {
		snprintf(why, cap, "Refused: unknown board");
		return 1;
	}
	if (!firmware || strchr(firmware, '/') || strlen(firmware) < 5 ||
	    strcmp(firmware + strlen(firmware) - 4, ".hex") != 0) {
		snprintf(why, cap, "Refused: give a .hex file name from the firmware directory");
		return 1;
	}
	snprintf(path, sizeof path, "%s/%s", g->firmware_dir, firmware);
	/* avrdude splits -U on ':', so a colon could smuggle in another memory. */
	if (!cgtp_sandbox_file_in(g->firmware_dir, path, file, sizeof file) || strchr(file, ':')) {
		snprintf(why, cap, "Refused: no such firmware in the firmware directory");
		return 1;
	}
	if (!valid_hex(file, &bytes, why, cap))
		return 1;
	req->program = g->flasher;
	gpio_arg(req, "-p");
	gpio_arg(req, "%s", b->mcu);
	gpio_arg(req, "-c");
	gpio_arg(req, "%s", b->programmer);
	gpio_arg(req, "-P");
	gpio_arg(req, "%s", b->port);
	gpio_arg(req, "-b");
	gpio_arg(req, "%s", b->baud);
	gpio_arg(req, "-U");
	gpio_arg(req, "flash:w:%s:i", file);
	req->timeout_ms = 120000;
	req->output_limit = 16384;
	req->changes_world = 1;
	n = snprintf(req->preview, sizeof req->preview,
	             "flash %ld bytes to board '%s' (%s on %s)\n\n%s -p %s -c %s -P %s -b %s -U flash:w:%s:i",
	             bytes, b->name, b->mcu, b->port, g->flasher, b->mcu, b->programmer, b->port, b->baud,
	             file);
	/* What the user approves must be the whole command. */
	if (n < 0 || (size_t)n >= sizeof req->preview)
		req->overflow = 1;
	*ok = 1;
	return 1;
}

const gpio_plugin gpio_plugin_avr = { "avr", setting, validate, describe, check };
