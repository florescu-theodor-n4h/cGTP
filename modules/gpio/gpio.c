/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Tool module for attached hardware (GPIO pins, Arduino style serial
 * boards) under strict limits. cgtp never opens a device itself: a helper
 * program chosen by the user does the I/O, and this module decides what
 * may reach it.
 *
 *  - Only pins and ports named in the settings exist for the model.
 *  - Writes are limited to a value range per pin, rate limited, and each
 *    one needs the user's approval.
 *  - Unless "armed", writes are simulated and the helper is not called.
 *  - On shutdown, armed pins listed in safe_state are driven to it.
 *
 * Settings (gpio.<key>):
 *   helper=/abs/path        program run as: helper read PIN | write PIN VALUE
 *                           | serial PORT (data on stdin); prints the result
 *   read_pins=17,27
 *   write_pins=22:0-1,18:0-255
 *   serial_ports=uno        names the helper maps to devices
 *   armed=false
 *   max_writes_per_minute=20
 *   safe_state=22:0
 *   serial_max=64
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "json.h"
#include "module.h"
#include "process.h"
#include "sandbox.h"
#include "toolhost.h"

#define MAX_PINS 32
#define MAX_PORTS 8
#define RATE_WINDOW 60
#define RATE_CAP 600
#define HELPER_TIMEOUT_MS 5000
#define DESC_MAX 512

struct pin_rule {
	int pin;
	long min, max;
};

struct gpio {
	cgtp_tool_host host; /* first member: the host pointer is the module state */
	char helper[CGTP_SANDBOX_PATH_MAX];
	int read_pins[MAX_PINS];
	size_t nread;
	struct pin_rule write_pins[MAX_PINS];
	size_t nwrite;
	char ports[MAX_PORTS][24];
	size_t nports;
	struct pin_rule safe[MAX_PINS];
	size_t nsafe;
	int armed;
	int rate;
	size_t serial_max;
	time_t writes[RATE_CAP];
	size_t nwrites;
	char desc[3][DESC_MAX];
	cgtp_tool_def defs[3];
	size_t ndefs;
};

static const char *const env_keep[] = { "PATH", "HOME", "LANG", "LC_ALL", NULL };

static int parse_long(const char *s, size_t n, long *out)
{
	char tmp[24];
	char *end;

	if (n == 0 || n >= sizeof tmp)
		return -1;
	memcpy(tmp, s, n);
	tmp[n] = '\0';
	*out = strtol(tmp, &end, 10);
	return *end == '\0' && *out >= 0 && *out <= 1000000 ? 0 : -1;
}

/* "17,27" or "22:0-1,18:0-255" (ranges required when `ranges`). */
static int parse_pins(const char *s, int ranges, struct pin_rule *out, size_t *count)
{
	*count = 0;
	while (*s) {
		size_t n = strcspn(s, ",");
		const char *colon = memchr(s, ':', n);
		const char *dash = colon ? memchr(colon, '-', n - (size_t)(colon - s)) : NULL;
		long pin;

		if (*count >= MAX_PINS || (ranges && !dash) || (!ranges && colon))
			return -1;
		if (parse_long(s, colon ? (size_t)(colon - s) : n, &pin) != 0 || pin > 1023)
			return -1;
		out[*count].pin = (int)pin;
		out[*count].min = 0;
		out[*count].max = 0;
		if (ranges && (parse_long(colon + 1, (size_t)(dash - colon - 1), &out[*count].min) != 0 ||
		               parse_long(dash + 1, n - (size_t)(dash + 1 - s), &out[*count].max) != 0 ||
		               out[*count].min > out[*count].max))
			return -1;
		(*count)++;
		s += n;
		if (*s == ',')
			s++;
	}
	return 0;
}

static int parse_bool(const char *s, int *out)
{
	if (strcmp(s, "true") == 0 || strcmp(s, "yes") == 0 || strcmp(s, "1") == 0)
		*out = 1;
	else if (strcmp(s, "false") == 0 || strcmp(s, "no") == 0 || strcmp(s, "0") == 0)
		*out = 0;
	else
		return -1;
	return 0;
}

static int valid_port(const char *s, size_t n)
{
	size_t i;

	if (n == 0 || n >= 24)
		return 0;
	for (i = 0; i < n; i++) {
		if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_'))
			return 0;
	}
	return 1;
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

static int readable(const struct gpio *g, long pin)
{
	size_t i;

	for (i = 0; i < g->nread; i++) {
		if (g->read_pins[i] == pin)
			return 1;
	}
	return write_rule(g, pin) != NULL;
}

static int port_known(const struct gpio *g, const char *name)
{
	size_t i;

	for (i = 0; i < g->nports; i++) {
		if (strcmp(g->ports[i], name) == 0)
			return 1;
	}
	return 0;
}

static cgtp_err fail(const cgtp_toolset_env *env, const char *fmt, const char *arg)
{
	if (env->errbuf && env->errcap)
		snprintf(env->errbuf, env->errcap, fmt, arg);
	return CGTP_ERR_PARSE;
}

static cgtp_err apply(struct gpio *g, const cgtp_toolset_env *env, const char *key, const char *value)
{
	struct pin_rule rules[MAX_PINS];
	size_t n;
	long v;

	if (strcmp(key, "helper") == 0) {
		char reason[256];

		if (cgtp_sandbox_trusted_program(value, g->helper, sizeof g->helper, reason,
		                                 sizeof reason) != CGTP_OK)
			return fail(env, "helper: %s", reason);
	} else if (strcmp(key, "read_pins") == 0) {
		size_t i;

		if (parse_pins(value, 0, rules, &n) != 0)
			return fail(env, "read_pins must look like 17,27%s", "");
		for (i = 0; i < n; i++)
			g->read_pins[i] = rules[i].pin;
		g->nread = n;
	} else if (strcmp(key, "write_pins") == 0) {
		if (parse_pins(value, 1, g->write_pins, &g->nwrite) != 0)
			return fail(env, "write_pins must look like 22:0-1,18:0-255%s", "");
	} else if (strcmp(key, "safe_state") == 0) {
		/* A pin:value list. */
		g->nsafe = 0;
		while (*value) {
			size_t len = strcspn(value, ",");
			const char *colon = memchr(value, ':', len);
			long pin;

			if (!colon || g->nsafe >= MAX_PINS ||
			    parse_long(value, (size_t)(colon - value), &pin) != 0 ||
			    parse_long(colon + 1, len - (size_t)(colon + 1 - value), &v) != 0)
				return fail(env, "safe_state must look like 22:0%s", "");
			g->safe[g->nsafe].pin = (int)pin;
			g->safe[g->nsafe++].min = v;
			value += len;
			if (*value == ',')
				value++;
		}
	} else if (strcmp(key, "serial_ports") == 0) {
		g->nports = 0;
		while (*value) {
			size_t len = strcspn(value, ",");

			if (!valid_port(value, len) || g->nports >= MAX_PORTS)
				return fail(env, "serial_ports must be names like uno,nano%s", "");
			memcpy(g->ports[g->nports], value, len);
			g->ports[g->nports++][len] = '\0';
			value += len;
			if (*value == ',')
				value++;
		}
	} else if (strcmp(key, "armed") == 0) {
		if (parse_bool(value, &g->armed) != 0)
			return fail(env, "armed must be true or false%s", "");
	} else if (strcmp(key, "max_writes_per_minute") == 0) {
		if (parse_long(value, strlen(value), &v) != 0 || v < 1 || v > RATE_CAP)
			return fail(env, "max_writes_per_minute must be 1..600%s", "");
		g->rate = (int)v;
	} else if (strcmp(key, "serial_max") == 0) {
		if (parse_long(value, strlen(value), &v) != 0 || v < 1 || v > 256)
			return fail(env, "serial_max must be 1..256%s", "");
		g->serial_max = (size_t)v;
	} else {
		return fail(env, "unknown setting gpio.%s", key);
	}
	return CGTP_OK;
}

static int get_int(const cgtp_json *root, const char *key, long *out)
{
	const cgtp_json *node = cgtp_json_get(root, key);
	double d = cgtp_json_number(node);

	if (cgtp_json_typeof(node) != CGTP_JSON_NUMBER || d < 0 || d > 1000000 || d != (double)(long)d)
		return -1;
	*out = (long)d;
	return 0;
}

/* Printable ASCII and newlines only, so the helper never sees control bytes. */
static int clean_serial(const char *s, size_t len, size_t max)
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

/* Checks a request against the policy; `why` receives the refusal. */
static int check(const struct gpio *g, const char *name, const cgtp_json *in, char *why, size_t cap,
                 long *pin, long *value, const char **data, size_t *len, const char **port)
{
	const struct pin_rule *rule;

	if (strcmp(name, "serial_send") == 0) {
		*port = cgtp_json_string(cgtp_json_get(in, "port"), NULL);
		*data = cgtp_json_string(cgtp_json_get(in, "data"), len);
		if (!*port || !port_known(g, *port)) {
			snprintf(why, cap, "Refused: unknown serial port");
			return 0;
		}
		if (!*data || !clean_serial(*data, *len, g->serial_max)) {
			snprintf(why, cap, "Refused: data must be 1..%zu printable ASCII characters",
			         g->serial_max);
			return 0;
		}
		return 1;
	}
	if (get_int(in, "pin", pin) != 0) {
		snprintf(why, cap, "Refused: pin must be a non-negative integer");
		return 0;
	}
	if (strcmp(name, "gpio_read") == 0) {
		if (!readable(g, *pin)) {
			snprintf(why, cap, "Refused: pin %ld is not readable", *pin);
			return 0;
		}
		return 1;
	}
	rule = write_rule(g, *pin);
	if (!rule) {
		snprintf(why, cap, "Refused: pin %ld is not writable", *pin);
		return 0;
	}
	if (get_int(in, "value", value) != 0 || *value < rule->min || *value > rule->max) {
		snprintf(why, cap, "Refused: pin %ld accepts values %ld..%ld", *pin, rule->min, rule->max);
		return 0;
	}
	return 1;
}

/* Drops entries older than the window; returns non-zero if one more fits. */
static int rate_ok(struct gpio *g, time_t now)
{
	size_t keep = 0;
	size_t i;

	for (i = 0; i < g->nwrites; i++) {
		if (now - g->writes[i] < RATE_WINDOW)
			g->writes[keep++] = g->writes[i];
	}
	g->nwrites = keep;
	return g->nwrites < (size_t)g->rate;
}

static cgtp_err run_helper(const struct gpio *g, const char *const *args, const char *input,
                           cgtp_cancel_fn cancelled, void *cancel_data, cgtp_buf *out, int *is_error)
{
	const char *argv[6];
	cgtp_spawn_options o = { 0 };
	cgtp_run_result res;
	char tail[64];
	size_t i;
	cgtp_err err;

	argv[0] = g->helper;
	for (i = 0; args[i] && i < 4; i++)
		argv[i + 1] = args[i];
	argv[i + 1] = NULL;
	o.argv = argv;
	o.env_keep = env_keep;
	o.merge_stderr = 1;
	err = cgtp_proc_run(&o, input ? input : "", input ? strlen(input) : 0, out, 4096,
	                    HELPER_TIMEOUT_MS, cancelled, cancel_data, &res);
	if (err != CGTP_OK)
		return err;
	*is_error = res.exit_status != 0 || res.timed_out;
	if (*is_error) {
		snprintf(tail, sizeof tail, "\n[helper failed: status %d%s]", res.exit_status,
		         res.timed_out ? ", timed out" : "");
		return cgtp_buf_append_str(out, tail);
	}
	return CGTP_OK;
}

static const cgtp_tool_def *gpio_prepare(void *self, cgtp_cancel_fn cancelled, void *cancel_data,
                                         cgtp_notice_fn notice, void *notice_data, size_t *count)
{
	struct gpio *g = self;

	(void)cancelled;
	(void)cancel_data;
	(void)notice;
	(void)notice_data;
	*count = g->ndefs;
	return g->defs;
}

static cgtp_err gpio_preview(void *self, const char *name, const char *input, char **text)
{
	struct gpio *g = self;
	cgtp_json *in = NULL;
	char why[160];
	const char *data = NULL;
	const char *port = NULL;
	size_t len = 0;
	long pin = 0;
	long value = 0;
	size_t size;
	int ok;

	*text = NULL;
	/* Reads change nothing; refused requests are answered by call(). */
	if (strcmp(name, "gpio_read") == 0 || cgtp_json_parse(input, strlen(input), &in) != CGTP_OK)
		return CGTP_OK;
	ok = check(g, name, in, why, sizeof why, &pin, &value, &data, &len, &port);
	if (ok) {
		size = len + 256;
		*text = malloc(size);
		if (*text && strcmp(name, "gpio_write") == 0)
			snprintf(*text, size, "%s: set GPIO pin %ld to %ld",
			         g->armed ? "HARDWARE" : "Dry run", pin, value);
		else if (*text)
			snprintf(*text, size, "%s: send to serial port '%s':\n\n%.*s",
			         g->armed ? "HARDWARE" : "Dry run", port, (int)len, data);
	}
	cgtp_json_free(in);
	return ok && !*text ? CGTP_ERR_NOMEM : CGTP_OK;
}

static cgtp_err gpio_call(void *self, const char *name, const char *input, cgtp_cancel_fn cancelled,
                          void *cancel_data, cgtp_buf *out, int *is_error)
{
	struct gpio *g = self;
	cgtp_json *in = NULL;
	char why[160];
	char a[24];
	char b[24];
	const char *args[4] = { NULL, NULL, NULL, NULL };
	const char *data = NULL;
	const char *port = NULL;
	size_t len = 0;
	long pin = 0;
	long value = 0;
	cgtp_err err;

	*is_error = 1;
	if (cgtp_json_parse(input, strlen(input), &in) != CGTP_OK)
		return cgtp_buf_append_str(out, "Refused: invalid input");
	if (!check(g, name, in, why, sizeof why, &pin, &value, &data, &len, &port)) {
		cgtp_json_free(in);
		return cgtp_buf_append_str(out, why);
	}
	snprintf(a, sizeof a, "%ld", pin);
	snprintf(b, sizeof b, "%ld", value);
	if (strcmp(name, "gpio_read") == 0) {
		args[0] = "read";
		args[1] = a;
		err = run_helper(g, args, NULL, cancelled, cancel_data, out, is_error);
		cgtp_json_free(in);
		return err;
	}
	if (!rate_ok(g, time(NULL))) {
		cgtp_json_free(in);
		return cgtp_buf_append_str(out, "Refused: write rate limit reached, wait a minute");
	}
	g->writes[g->nwrites++] = time(NULL);
	if (!g->armed) {
		*is_error = 0;
		snprintf(why, sizeof why, "Dry run (gpio.armed=false): nothing was sent");
		cgtp_json_free(in);
		return cgtp_buf_append_str(out, why);
	}
	if (strcmp(name, "gpio_write") == 0) {
		args[0] = "write";
		args[1] = a;
		args[2] = b;
		err = run_helper(g, args, NULL, cancelled, cancel_data, out, is_error);
	} else {
		char *line = malloc(len + 1);

		if (!line) {
			cgtp_json_free(in);
			return CGTP_ERR_NOMEM;
		}
		memcpy(line, data, len);
		line[len] = '\0';
		args[0] = "serial";
		args[1] = port;
		err = run_helper(g, args, line, cancelled, cancel_data, out, is_error);
		free(line);
	}
	cgtp_json_free(in);
	return err;
}

static void describe(struct gpio *g)
{
	char list[256] = "";
	size_t used = 0;
	size_t i;

	g->ndefs = 0;
	for (i = 0; i < g->nread && used < sizeof list; i++)
		used += (size_t)snprintf(list + used, sizeof list - used, "%s%d", i ? "," : "",
		                         g->read_pins[i]);
	for (i = 0; i < g->nwrite && used < sizeof list; i++)
		used += (size_t)snprintf(list + used, sizeof list - used, "%s%d", used ? "," : "",
		                         g->write_pins[i].pin);
	if (g->nread + g->nwrite > 0) {
		snprintf(g->desc[0], DESC_MAX, "Read a GPIO pin. Readable pins: %s.", list);
		g->defs[g->ndefs].name = "gpio_read";
		g->defs[g->ndefs].description = g->desc[0];
		g->defs[g->ndefs++].schema_json =
			"{\"type\":\"object\",\"properties\":{\"pin\":{\"type\":\"integer\"}},"
			"\"required\":[\"pin\"]}";
	}
	if (g->nwrite > 0) {
		used = (size_t)snprintf(g->desc[1], DESC_MAX,
		                        "Set a GPIO pin; the user approves each write%s. Writable:",
		                        g->armed ? "" : " (dry run, nothing is sent)");
		for (i = 0; i < g->nwrite && used < DESC_MAX; i++)
			used += (size_t)snprintf(g->desc[1] + used, DESC_MAX - used, " %d (%ld-%ld)",
			                         g->write_pins[i].pin, g->write_pins[i].min,
			                         g->write_pins[i].max);
		g->defs[g->ndefs].name = "gpio_write";
		g->defs[g->ndefs].description = g->desc[1];
		g->defs[g->ndefs++].schema_json =
			"{\"type\":\"object\",\"properties\":{\"pin\":{\"type\":\"integer\"},"
			"\"value\":{\"type\":\"integer\"}},\"required\":[\"pin\",\"value\"]}";
	}
	if (g->nports > 0) {
		used = (size_t)snprintf(g->desc[2], DESC_MAX,
		                        "Send one line of printable ASCII (max %zu) to a serial board; "
		                        "the user approves each send. Ports:", g->serial_max);
		for (i = 0; i < g->nports && used < DESC_MAX; i++)
			used += (size_t)snprintf(g->desc[2] + used, DESC_MAX - used, " %s", g->ports[i]);
		g->defs[g->ndefs].name = "serial_send";
		g->defs[g->ndefs].description = g->desc[2];
		g->defs[g->ndefs++].schema_json =
			"{\"type\":\"object\",\"properties\":{\"port\":{\"type\":\"string\"},"
			"\"data\":{\"type\":\"string\"}},\"required\":[\"port\",\"data\"]}";
	}
}

static void gpio_destroy(cgtp_tool_host *host)
{
	struct gpio *g = (struct gpio *)host;
	size_t i;

	if (!g)
		return;
	for (i = 0; g->armed && i < g->nsafe; i++) {
		const char *args[4] = { "write", NULL, NULL, NULL };
		char a[24];
		char b[24];
		cgtp_buf out;
		int is_error = 0;

		snprintf(a, sizeof a, "%d", g->safe[i].pin);
		snprintf(b, sizeof b, "%ld", g->safe[i].min);
		args[1] = a;
		args[2] = b;
		cgtp_buf_init(&out);
		run_helper(g, args, NULL, NULL, NULL, &out, &is_error);
		cgtp_buf_free(&out);
	}
	free(g);
}

static cgtp_err gpio_create(const cgtp_toolset_env *env, cgtp_tool_host **out)
{
	struct gpio *g = calloc(1, sizeof *g);
	size_t i;
	cgtp_err err = CGTP_OK;

	*out = NULL;
	if (!g)
		return CGTP_ERR_NOMEM;
	g->rate = 20;
	g->serial_max = 64;
	for (i = 0; err == CGTP_OK && i < env->count; i++)
		err = apply(g, env, env->keys[i], env->values[i]);
	if (err == CGTP_OK && !g->helper[0])
		err = fail(env, "gpio.helper is required%s", "");
	for (i = 0; err == CGTP_OK && i < g->nsafe; i++) {
		const struct pin_rule *rule = write_rule(g, g->safe[i].pin);

		if (!rule || g->safe[i].min < rule->min || g->safe[i].min > rule->max)
			err = fail(env, "safe_state must use writable pins and allowed values%s", "");
	}
	if (err != CGTP_OK) {
		free(g);
		return err;
	}
	describe(g);
	g->host.self = g;
	g->host.prepare = gpio_prepare;
	g->host.preview = gpio_preview;
	g->host.call = gpio_call;
	*out = &g->host;
	return CGTP_OK;
}

static const cgtp_toolset_iface gpio_iface = { "gpio", gpio_create, gpio_destroy };

static const cgtp_module_info gpio_info = {
	CGTP_MODULE_ABI_VERSION,
	CGTP_MODULE_TOOLS,
	"tools_gpio",
	CGTP_TOOLSET_IFACE_VERSION,
	NULL,
	NULL,
	&gpio_iface
};

CGTP_MODULE_ENTRY(&gpio_info)
