/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * GPIO pins: gpio_read and gpio_write within per pin value ranges.
 *   read_pins=17,27  write_pins=22:0-1,18:0-255  safe_state=22:0
 */
#include <stdio.h>
#include <string.h>

#include "gpio_internal.h"

static const char read_schema[] =
	"{\"type\":\"object\",\"properties\":{\"pin\":{\"type\":\"integer\"}},\"required\":[\"pin\"]}";
static const char write_schema[] =
	"{\"type\":\"object\",\"properties\":{\"pin\":{\"type\":\"integer\"},"
	"\"value\":{\"type\":\"integer\"}},\"required\":[\"pin\",\"value\"]}";

/* "17,27", "22:0-1,18:0-255" or "22:0" depending on `form`. */
enum form { PINS, RANGES, VALUES };

static int parse(const char *s, enum form form, struct pin_rule *out, size_t *count)
{
	*count = 0;
	while (*s) {
		size_t n = strcspn(s, ",");
		const char *colon = memchr(s, ':', n);
		const char *dash = colon ? memchr(colon, '-', n - (size_t)(colon - s)) : NULL;
		long pin;
		struct pin_rule *r = &out[*count];

		if (*count >= GPIO_MAX_PINS || (form == PINS) != !colon || (form == RANGES) != !!dash)
			return -1;
		if (gpio_parse_long(s, colon ? (size_t)(colon - s) : n, 0, 1023, &pin) != 0)
			return -1;
		r->pin = (int)pin;
		r->min = r->max = 0;
		if (form == RANGES &&
		    (gpio_parse_long(colon + 1, (size_t)(dash - colon - 1), 0, 1000000, &r->min) != 0 ||
		     gpio_parse_long(dash + 1, n - (size_t)(dash + 1 - s), 0, 1000000, &r->max) != 0 ||
		     r->min > r->max))
			return -1;
		if (form == VALUES &&
		    gpio_parse_long(colon + 1, n - (size_t)(colon + 1 - s), 0, 1000000, &r->min) != 0)
			return -1;
		(*count)++;
		s += n;
		if (*s == ',')
			s++;
	}
	return 0;
}

static const struct pin_rule *write_rule(const struct gpio *g, long pin)
{
	size_t i;

	for (i = 0; i < g->nwrite; i++) {
		if (g->write_pins[i].pin == pin)
			return &g->write_pins[i];
	}
	return NULL;
}

static cgtp_err setting(struct gpio *g, const char *key, const char *value, char *why, size_t cap)
{
	struct pin_rule rules[GPIO_MAX_PINS];
	size_t n;
	size_t i;

	if (strcmp(key, "read_pins") == 0) {
		if (parse(value, PINS, rules, &n) != 0) {
			snprintf(why, cap, "read_pins must look like 17,27");
			return CGTP_ERR_PARSE;
		}
		for (i = 0; i < n; i++)
			g->read_pins[i] = rules[i].pin;
		g->nread = n;
	} else if (strcmp(key, "write_pins") == 0) {
		if (parse(value, RANGES, g->write_pins, &g->nwrite) != 0) {
			snprintf(why, cap, "write_pins must look like 22:0-1,18:0-255");
			return CGTP_ERR_PARSE;
		}
	} else if (strcmp(key, "safe_state") == 0) {
		if (parse(value, VALUES, g->safe, &g->nsafe) != 0) {
			snprintf(why, cap, "safe_state must look like 22:0");
			return CGTP_ERR_PARSE;
		}
	} else {
		return CGTP_ERR_NOT_FOUND;
	}
	return CGTP_OK;
}

static int validate(struct gpio *g, char *why, size_t cap)
{
	size_t i;

	for (i = 0; i < g->nsafe; i++) {
		const struct pin_rule *r = write_rule(g, g->safe[i].pin);

		if (!r || g->safe[i].min < r->min || g->safe[i].min > r->max) {
			snprintf(why, cap, "safe_state must use writable pins and allowed values");
			return 0;
		}
	}
	return 1;
}

static void describe(struct gpio *g)
{
	char list[256] = "";
	char ranges[384] = "";
	size_t used = 0;
	size_t i;

	for (i = 0; i < g->nread && used < sizeof list; i++)
		used += (size_t)snprintf(list + used, sizeof list - used, "%s%d", used ? "," : "",
		                         g->read_pins[i]);
	for (i = 0; i < g->nwrite && used < sizeof list; i++)
		used += (size_t)snprintf(list + used, sizeof list - used, "%s%d", used ? "," : "",
		                         g->write_pins[i].pin);
	if (used)
		gpio_add_def(g, "gpio_read", read_schema, "Read a GPIO pin. Readable pins: %s.", list);
	used = 0;
	for (i = 0; i < g->nwrite && used < sizeof ranges; i++)
		used += (size_t)snprintf(ranges + used, sizeof ranges - used, " %d (%ld-%ld)",
		                         g->write_pins[i].pin, g->write_pins[i].min, g->write_pins[i].max);
	if (g->nwrite)
		gpio_add_def(g, "gpio_write", write_schema,
		             "Set a GPIO pin; the user approves each write%s. Writable:%s",
		             g->armed ? "" : " (dry run, nothing is sent)", ranges);
}

static int readable(const struct gpio *g, long pin)
{
	size_t i;

	for (i = 0; i < g->nread; i++) {
		if (g->read_pins[i] == pin)
			return 1;
	}
	return write_rule(g, pin) != NULL;
}

static int check(struct gpio *g, const char *tool, const cgtp_json *in, struct gpio_request *req,
                 int *ok, char *why, size_t cap)
{
	const struct pin_rule *rule;
	long pin;
	long value;

	if (strcmp(tool, "gpio_read") != 0 && strcmp(tool, "gpio_write") != 0)
		return 0;
	*ok = 0;
	if (gpio_get_int(in, "pin", 0, 1023, &pin) != 0) {
		snprintf(why, cap, "Refused: pin must be a non-negative integer");
		return 1;
	}
	if (strcmp(tool, "gpio_read") == 0) {
		if (!readable(g, pin)) {
			snprintf(why, cap, "Refused: pin %ld is not readable", pin);
			return 1;
		}
		gpio_arg(req, "read");
		gpio_arg(req, "%ld", pin);
		*ok = 1;
		return 1;
	}
	rule = write_rule(g, pin);
	if (!rule) {
		snprintf(why, cap, "Refused: pin %ld is not writable", pin);
		return 1;
	}
	if (gpio_get_int(in, "value", rule->min, rule->max, &value) != 0) {
		snprintf(why, cap, "Refused: pin %ld accepts values %ld..%ld", pin, rule->min, rule->max);
		return 1;
	}
	gpio_arg(req, "write");
	gpio_arg(req, "%ld", pin);
	gpio_arg(req, "%ld", value);
	req->changes_world = 1;
	snprintf(req->preview, sizeof req->preview, "set GPIO pin %ld to %ld", pin, value);
	*ok = 1;
	return 1;
}

const gpio_plugin gpio_plugin_pins = { "pins", setting, validate, describe, check };
