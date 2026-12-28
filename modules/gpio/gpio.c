/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Tool module for attached hardware under strict limits. cgtp never opens a
 * device itself: a helper program chosen by the user does the I/O, and this
 * module decides what may reach it.
 *
 *  - Only pins, ports, bus addresses, microphones, cameras and boards named
 *    in the settings exist for the model.
 *  - Anything that changes the world (writes, sends, recordings, captures,
 *    flashing) needs the user's approval, is rate limited, and is only
 *    simulated unless gpio.armed=true.
 *  - On shutdown, armed pins listed in safe_state are driven to it.
 *
 * The plugins (pins.c, uart.c, bus.c, media.c, avr.c) translate requests;
 * this file runs them. Settings are documented in README.md.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpio_internal.h"
#include "module.h"
#include "process.h"

#define RATE_WINDOW 60

static const gpio_plugin *const plugins[] = {
	&gpio_plugin_pins, &gpio_plugin_uart, &gpio_plugin_bus, &gpio_plugin_media, &gpio_plugin_avr
};

#define NPLUGINS (sizeof plugins / sizeof plugins[0])

static const char *const env_keep[] = { "PATH", "HOME", "LANG", "LC_ALL", NULL };

/* ------------------------------------------------------------------ */
/* Helpers for the plugins                                            */
/* ------------------------------------------------------------------ */

int gpio_parse_long(const char *s, size_t n, long lo, long hi, long *out)
{
	char tmp[24];
	char *end;

	if (n == 0 || n >= sizeof tmp)
		return -1;
	memcpy(tmp, s, n);
	tmp[n] = '\0';
	/* Hex only with an explicit 0x; a leading zero is not octal. */
	*out = n > 2 && tmp[0] == '0' && (tmp[1] == 'x' || tmp[1] == 'X') ? strtol(tmp + 2, &end, 16) :
	       strtol(tmp, &end, 10);
	return *end == '\0' && *out >= lo && *out <= hi ? 0 : -1;
}

int gpio_get_int(const cgtp_json *in, const char *key, long lo, long hi, long *out)
{
	const cgtp_json *node = cgtp_json_get(in, key);
	double d = cgtp_json_number(node);

	if (cgtp_json_typeof(node) != CGTP_JSON_NUMBER || d < (double)lo || d > (double)hi ||
	    d != (double)(long)d)
		return -1;
	*out = (long)d;
	return 0;
}

int gpio_parse_names(const char *s, char (*names)[GPIO_NAME_LEN], size_t *count)
{
	*count = 0;
	while (*s) {
		size_t n = strcspn(s, ",");
		size_t i;

		if (n == 0 || n >= GPIO_NAME_LEN || *count >= GPIO_MAX_NAMES)
			return -1;
		for (i = 0; i < n; i++) {
			if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_'))
				return -1;
		}
		memcpy(names[*count], s, n);
		names[(*count)++][n] = '\0';
		s += n;
		if (*s == ',')
			s++;
	}
	return 0;
}

int gpio_has_name(char (*names)[GPIO_NAME_LEN], size_t count, const char *name)
{
	size_t i;

	for (i = 0; name && i < count; i++) {
		if (strcmp(names[i], name) == 0)
			return 1;
	}
	return 0;
}

void gpio_add_def(struct gpio *g, const char *name, const char *schema, const char *fmt, ...)
{
	va_list ap;

	if (g->ndefs >= sizeof g->defs / sizeof g->defs[0])
		return;
	va_start(ap, fmt);
	vsnprintf(g->desc[g->ndefs], sizeof g->desc[0], fmt, ap);
	va_end(ap);
	g->defs[g->ndefs].name = name;
	g->defs[g->ndefs].description = g->desc[g->ndefs];
	g->defs[g->ndefs].schema_json = schema;
	g->ndefs++;
}

void gpio_arg(struct gpio_request *req, const char *fmt, ...)
{
	va_list ap;
	int n;

	if (req->nargs >= GPIO_MAX_ARGS) {
		req->overflow = 1;
		return;
	}
	va_start(ap, fmt);
	n = vsnprintf(req->args[req->nargs++], GPIO_ARG_LEN, fmt, ap);
	va_end(ap);
	if (n < 0 || n >= GPIO_ARG_LEN)
		req->overflow = 1;
}

/* ------------------------------------------------------------------ */
/* Core                                                               */
/* ------------------------------------------------------------------ */

static cgtp_err fail(const cgtp_toolset_env *env, const char *fmt, const char *arg)
{
	if (env->errbuf && env->errcap)
		snprintf(env->errbuf, env->errcap, fmt, arg);
	return CGTP_ERR_PARSE;
}

/* Finds the plugin for a tool and lets it check the request. */
static int check(struct gpio *g, const char *tool, const char *input, struct gpio_request *req,
                 char *why, size_t cap)
{
	cgtp_json *in = NULL;
	size_t i;
	int ok = 0;

	memset(req, 0, sizeof *req);
	req->timeout_ms = 5000;
	req->output_limit = 4096;
	snprintf(why, cap, "Refused: unknown tool");
	if (cgtp_json_parse(input, strlen(input), &in) != CGTP_OK) {
		snprintf(why, cap, "Refused: invalid input");
		return 0;
	}
	for (i = 0; i < NPLUGINS; i++) {
		if (plugins[i]->check(g, tool, in, req, &ok, why, cap))
			break;
	}
	cgtp_json_free(in);
	if (ok && req->overflow) {
		snprintf(why, cap, "Refused: a path or argument is too long");
		ok = 0;
	}
	if (!ok) {
		free(req->input);
		req->input = NULL;
	}
	return ok;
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

static cgtp_err run(const struct gpio *g, const struct gpio_request *req, cgtp_cancel_fn cancelled,
                    void *cancel_data, cgtp_buf *out, int *is_error)
{
	const char *argv[GPIO_MAX_ARGS + 2];
	cgtp_spawn_options o = { 0 };
	cgtp_run_result res;
	char tail[96];
	size_t i;
	cgtp_err err;

	argv[0] = req->program ? req->program : g->helper;
	for (i = 0; i < req->nargs; i++)
		argv[i + 1] = req->args[i];
	argv[i + 1] = NULL;
	o.argv = argv;
	o.env_keep = env_keep;
	o.merge_stderr = 1;
	err = cgtp_proc_run(&o, req->input ? req->input : "", req->input ? strlen(req->input) : 0, out,
	                    req->output_limit, req->timeout_ms, cancelled, cancel_data, &res);
	if (err != CGTP_OK)
		return err;
	*is_error = res.exit_status != 0 || res.timed_out;
	if (!*is_error && req->produces[0]) {
		FILE *fp = fopen(req->produces, "rb");
		long size = 0;

		if (fp && fseek(fp, 0, SEEK_END) == 0)
			size = ftell(fp);
		if (fp)
			fclose(fp);
		*is_error = size <= 0;
		snprintf(tail, sizeof tail, *is_error ? "\n[no file was produced]" : "\n[saved %ld bytes]",
		         size);
		err = cgtp_buf_append_str(out, tail);
		if (err == CGTP_OK && !*is_error) {
			err = cgtp_buf_append_str(out, "\nfile: ");
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(out, req->produces);
		}
		return err;
	}
	if (*is_error) {
		snprintf(tail, sizeof tail, "\n[failed: status %d%s]", res.exit_status,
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
	struct gpio_request req;
	char why[256];

	*text = NULL;
	/* Refused requests are answered by call(); reads change nothing. */
	if (!check(g, name, input, &req, why, sizeof why))
		return CGTP_OK;
	free(req.input);
	if (!req.changes_world)
		return CGTP_OK;
	*text = malloc(strlen(req.preview) + 32);
	if (!*text)
		return CGTP_ERR_NOMEM;
	sprintf(*text, "%s: %s", g->armed ? "HARDWARE" : "Dry run", req.preview);
	return CGTP_OK;
}

static cgtp_err gpio_call(void *self, const char *name, const char *input, cgtp_cancel_fn cancelled,
                          void *cancel_data, cgtp_buf *out, int *is_error)
{
	struct gpio *g = self;
	struct gpio_request req;
	char why[256];
	cgtp_err err;

	*is_error = 1;
	if (!check(g, name, input, &req, why, sizeof why))
		return cgtp_buf_append_str(out, why);
	if (req.changes_world) {
		if (!rate_ok(g, time(NULL))) {
			free(req.input);
			return cgtp_buf_append_str(out, "Refused: rate limit reached, wait a minute");
		}
		g->writes[g->nwrites++] = time(NULL);
		if (!g->armed) {
			free(req.input);
			*is_error = 0;
			return cgtp_buf_append_str(out, "Dry run (gpio.armed=false): nothing was sent");
		}
	}
	err = run(g, &req, cancelled, cancel_data, out, is_error);
	free(req.input);
	return err;
}

static void gpio_destroy(cgtp_tool_host *host)
{
	struct gpio *g = (struct gpio *)host;
	size_t i;

	if (!g)
		return;
	for (i = 0; g->armed && i < g->nsafe; i++) {
		struct gpio_request req;
		cgtp_buf out;
		int is_error = 0;

		memset(&req, 0, sizeof req);
		req.timeout_ms = 5000;
		req.output_limit = 1024;
		gpio_arg(&req, "write");
		gpio_arg(&req, "%d", g->safe[i].pin);
		gpio_arg(&req, "%ld", g->safe[i].min);
		cgtp_buf_init(&out);
		run(g, &req, NULL, NULL, &out, &is_error);
		cgtp_buf_free(&out);
	}
	free(g);
}

static cgtp_err gpio_create(const cgtp_toolset_env *env, cgtp_tool_host **out)
{
	struct gpio *g = calloc(1, sizeof *g);
	char why[256] = "";
	size_t i;
	size_t k;
	cgtp_err err = CGTP_OK;

	*out = NULL;
	if (!g)
		return CGTP_ERR_NOMEM;
	g->rate = 20;
	g->serial_max = 64;
	for (i = 0; err == CGTP_OK && i < env->count; i++) {
		const char *key = env->keys[i];
		const char *value = env->values[i];
		long v;

		if (strcmp(key, "helper") == 0) {
			if (cgtp_sandbox_trusted_program(value, g->helper, sizeof g->helper, why,
			                                 sizeof why) != CGTP_OK)
				err = fail(env, "helper: %s", why);
		} else if (strcmp(key, "armed") == 0) {
			if (strcmp(value, "true") != 0 && strcmp(value, "false") != 0)
				err = fail(env, "armed must be true or false%s", "");
			g->armed = strcmp(value, "true") == 0;
		} else if (strcmp(key, "max_writes_per_minute") == 0) {
			if (gpio_parse_long(value, strlen(value), 1, GPIO_RATE_CAP, &v) != 0)
				err = fail(env, "max_writes_per_minute must be 1..600%s", "");
			g->rate = (int)v;
		} else {
			err = CGTP_ERR_NOT_FOUND;
			for (k = 0; err == CGTP_ERR_NOT_FOUND && k < NPLUGINS; k++)
				err = plugins[k]->setting(g, key, value, why, sizeof why);
			if (err == CGTP_ERR_NOT_FOUND)
				err = fail(env, "unknown setting gpio.%s", key);
			else if (err != CGTP_OK)
				err = fail(env, "%s", why);
		}
	}
	if (err == CGTP_OK && !g->helper[0])
		err = fail(env, "gpio.helper is required%s", "");
	for (k = 0; err == CGTP_OK && k < NPLUGINS; k++) {
		if (plugins[k]->validate && !plugins[k]->validate(g, why, sizeof why))
			err = fail(env, "%s", why);
	}
	if (err != CGTP_OK) {
		free(g);
		return err;
	}
	for (k = 0; k < NPLUGINS; k++)
		plugins[k]->describe(g);
	g->host.self = g;
	g->host.prepare = gpio_prepare;
	g->host.preview = gpio_preview;
	g->host.call = gpio_call;
	*out = &g->host;
	return CGTP_OK;
}

/* "/gpio" lists what is configured. */
static cgtp_err gpio_command(cgtp_tool_host *host, const char *args, cgtp_buf *reply)
{
	struct gpio *g = (struct gpio *)host;
	size_t i;
	cgtp_err err;

	(void)args;
	err = cgtp_buf_append_str(reply, g->armed ? "gpio: ARMED, hardware is live\n" :
	                                           "gpio: dry run (gpio.armed=false)\n");
	for (i = 0; err == CGTP_OK && i < g->ndefs; i++) {
		err = cgtp_buf_append_str(reply, "\n- ");
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(reply, g->defs[i].description);
	}
	return err;
}

static const cgtp_toolset_iface gpio_iface = { "gpio", gpio_create, gpio_destroy, gpio_command };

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
