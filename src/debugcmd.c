/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * The /debug command (part of the app module): inspect the last exchange
 * with the provider, add or replace headers and body fields, and keep the
 * ones that work in the config file. Offered only without age rating and
 * restricted mode. UI thread only.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_internal.h"
#include "debug.h"

#define SUGGESTION_MAX (CGTP_OVERRIDE_NAME + 64)

struct debugger {
	cgtp_overrides now;
	cgtp_overrides saved; /* what the config file holds */
	char suggestion[SUGGESTION_MAX];
	int hinted; /* the reminder to save was given */
};

static int allowed(const struct app *app)
{
	return app->cfg.policy_age == 0 && !app->cfg.policy_restricted;
}

static int set(struct app *app, cgtp_overrides *o, int body, const char *name, const char *value,
               char *why, size_t cap)
{
	if (body && app->cfg.policy_lock_thinking && strcmp(name, "thinking") == 0) {
		snprintf(why, cap, "thinking is fixed by the policy of this installation");
		return -1;
	}
	return cgtp_override_set(o, body, name, value, why, cap) == CGTP_OK ? 0 : -1;
}

int debug_init(struct app *app, char *errbuf, size_t errcap)
{
	size_t i;

	if (!allowed(app))
		return 0;
	app->debug = calloc(1, sizeof *app->debug);
	if (!app->debug) {
		snprintf(errbuf, errcap, "out of memory");
		return -1;
	}
	for (i = 0; i < app->cfg.extra_count; i++) {
		const char *k = app->cfg.extra_keys[i];
		char why[160] = "unknown kind, use debug.header.NAME or debug.body.NAME";
		int bad;

		if (strncmp(k, "debug.", 6) != 0)
			continue;
		if (strncmp(k + 6, "header.", 7) == 0)
			bad = set(app, &app->debug->now, 0, k + 13, app->cfg.extra_values[i], why, sizeof why);
		else if (strncmp(k + 6, "body.", 5) == 0)
			bad = set(app, &app->debug->now, 1, k + 11, app->cfg.extra_values[i], why, sizeof why);
		else
			bad = -1;
		if (bad) {
			snprintf(errbuf, errcap, "%s: %s", k, why);
			return -1;
		}
	}
	app->debug->saved = app->debug->now;
	return 0;
}

void debug_free(struct app *app)
{
	free(app->debug);
	app->debug = NULL;
}

void debug_apply(struct app *app, const cgtp_provider_iface *iface, cgtp_provider *provider)
{
	if (app->debug && provider && iface->set_debug &&
	    iface->set_debug(provider, &app->debug->now) != CGTP_OK)
		app_notice(app, "%s", "Error: out of memory while applying the debug overrides");
}

static int unsaved(const struct debugger *d)
{
	size_t i;

	if (d->now.count != d->saved.count)
		return 1;
	for (i = 0; i < d->now.count; i++) {
		const cgtp_override *o = &d->now.item[i];
		const char *old = cgtp_override_get(&d->saved, o->body, o->name);

		if (!old || strcmp(old, o->value) != 0)
			return 1;
	}
	return 0;
}

static void changed(struct app *app)
{
	size_t i;

	app->debug->hinted = 0;
	for (i = 0; i < app->nslots; i++)
		debug_apply(app, app->slots[i].iface, app->slots[i].provider);
	debug_apply(app, app->provider_iface, app->duck);
}

static void show_overrides(struct app *app)
{
	const cgtp_overrides *o = &app->debug->now;
	cgtp_buf b;
	size_t i;
	cgtp_err err;

	cgtp_buf_init(&b);
	err = cgtp_buf_append_str(&b,
		"**Debug**\n\n"
		"- `/debug last` the last request and response (keys are hidden)\n"
		"- `/debug header NAME VALUE` add or replace a request header\n"
		"- `/debug body FIELD JSON` add or replace a request field\n"
		"- `/debug unset header|body NAME`\n"
		"- `/debug fix` apply the suggested fix, `/debug save` keep overrides in the config\n\n");
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(&b, o->count ? "Active overrides:\n\n```\n" :
		                                         "No overrides are active.");
	for (i = 0; err == CGTP_OK && i < o->count; i++) {
		err = cgtp_buf_append_str(&b, o->item[i].body ? "body   " : "header ");
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(&b, o->item[i].name);
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(&b, " = ");
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(&b, o->item[i].value);
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(&b, "\n");
	}
	if (err == CGTP_OK && o->count)
		err = cgtp_buf_append_str(&b, unsaved(app->debug) ? "```\n\nNot saved yet." : "```");
	if (err == CGTP_OK)
		app_info(app, b.data);
	else
		app_notice(app, "%s", "Error: out of memory");
	cgtp_buf_free(&b);
}

static void show_last(struct app *app)
{
	cgtp_buf b;
	cgtp_err err;

	cgtp_buf_init(&b);
	err = cgtp_buf_append_str(&b, "**Last exchange**\n\n````\n");
	if (err == CGTP_OK)
		err = app->provider_iface->describe_exchange(app->provider, &b);
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(&b, "\n````");
	if (err == CGTP_OK)
		app_info(app, b.data);
	else if (err == CGTP_ERR_NOT_FOUND)
		app_notice(app, "%s", "Nothing was sent yet.");
	else
		app_notice(app, "Error: %s", cgtp_strerror(err));
	cgtp_buf_free(&b);
}

/* Appends what differs from the file; a removed override becomes empty. */
static cgtp_err changes(const struct debugger *d, cgtp_buf *out)
{
	cgtp_err err = CGTP_OK;
	size_t i;

	for (i = 0; err == CGTP_OK && i < d->saved.count; i++) {
		const cgtp_override *o = &d->saved.item[i];

		if (!cgtp_override_get(&d->now, o->body, o->name))
			err = cgtp_debug_config_line(out, o->body, o->name, "");
	}
	for (i = 0; err == CGTP_OK && i < d->now.count; i++) {
		const cgtp_override *o = &d->now.item[i];
		const char *old = cgtp_override_get(&d->saved, o->body, o->name);

		if (!old || strcmp(old, o->value) != 0)
			err = cgtp_debug_config_line(out, o->body, o->name, o->value);
	}
	return err;
}

/*
 * Appending keeps the owner and permissions of a file that may hold the API
 * key, and a later line wins over an earlier one.
 */
static void save(struct app *app)
{
	char fallback[1024];
	const char *path = app->config_path;
	cgtp_buf lines;
	FILE *fp;
	int newline = 0;
	int ok;

	if (!unsaved(app->debug)) {
		app_notice(app, "%s", "Nothing to save.");
		return;
	}
	if (!path) {
		if (cgtp_config_default_path(fallback, sizeof fallback) != CGTP_OK) {
			app_notice(app, "%s", "Error: the config path is too long");
			return;
		}
		path = fallback;
	}
	cgtp_buf_init(&lines);
	if (changes(app->debug, &lines) != CGTP_OK) {
		cgtp_buf_free(&lines);
		app_notice(app, "%s", "Error: out of memory");
		return;
	}
	fp = fopen(path, "rb");
	if (fp) {
		newline = fseek(fp, -1, SEEK_END) == 0 && fgetc(fp) != '\n';
		fclose(fp);
	}
	fp = fopen(path, "ab");
	ok = fp != NULL;
	if (ok && newline)
		ok = fputc('\n', fp) != EOF;
	if (ok)
		ok = fwrite(lines.data, 1, lines.len, fp) == lines.len;
	if (fp)
		ok = fclose(fp) == 0 && ok;
	if (ok) {
		app->debug->saved = app->debug->now;
		app_notice(app, "Saved to %s", path);
	} else {
		app_notice(app, "Error: could not write %s", path);
	}
	cgtp_buf_free(&lines);
}

static void change(struct app *app, int body, const char *name, const char *value)
{
	char why[160];

	if (set(app, &app->debug->now, body, name, value, why, sizeof why) != 0) {
		app_notice(app, "Refused: %s", why);
		return;
	}
	changed(app);
	if (value && *value)
		app_notice(app, "%s %s is set for the next requests; /debug save keeps it.",
		           body ? "Body field" : "Header", name);
	else
		app_notice(app, "Override %s removed.", name);
}

/* "NAME VALUE" or, with `removing`, "header|body NAME". */
static void edit(struct app *app, int body, const char *arg, int removing)
{
	char name[CGTP_OVERRIDE_NAME + 1];
	size_t n;

	if (removing) {
		body = strncmp(arg, "body ", 5) == 0;
		if (!body && strncmp(arg, "header ", 7) != 0) {
			app_notice(app, "%s", "Usage: /debug unset header|body NAME");
			return;
		}
		arg += body ? 5 : 7;
		arg += strspn(arg, " ");
	}
	n = strcspn(arg, " ");
	snprintf(name, sizeof name, "%.*s", (int)(n < sizeof name - 1 ? n : sizeof name - 1), arg);
	arg += n + strspn(arg + n, " ");
	if (!*name || (!removing && !*arg)) {
		app_notice(app, "Usage: /debug %s", body ? "body FIELD JSON" : "header NAME VALUE");
		return;
	}
	change(app, body, name, removing ? NULL : arg);
}

void debug_command(struct app *app, const char *arg)
{
	if (!app->debug) {
		app_notice(app, "%s", "Debugging is disabled by the policy of this installation.");
		return;
	}
	if (strcmp(arg, "fix") == 0) {
		char fix[SUGGESTION_MAX];

		if (!app->debug->suggestion[0]) {
			app_notice(app, "%s", "No fix is suggested right now. /debug last shows the request.");
			return;
		}
		snprintf(fix, sizeof fix, "%s", app->debug->suggestion);
		app->debug->suggestion[0] = '\0';
		debug_command(app, fix);
	} else if (!*arg) {
		show_overrides(app);
	} else if (strcmp(arg, "last") == 0) {
		show_last(app);
	} else if (strcmp(arg, "save") == 0) {
		save(app);
	} else if (strncmp(arg, "header ", 7) == 0) {
		edit(app, 0, arg + 7 + strspn(arg + 7, " "), 0);
	} else if (strncmp(arg, "body ", 5) == 0) {
		edit(app, 1, arg + 5 + strspn(arg + 5, " "), 0);
	} else if (strncmp(arg, "unset ", 6) == 0) {
		edit(app, 0, arg + 6 + strspn(arg + 6, " "), 1);
	} else {
		show_overrides(app);
	}
}

void debug_after_reply(struct app *app, const cgtp_provider_result *res)
{
	struct debugger *d = app->debug;
	char text[SUGGESTION_MAX + 160];

	if (!d)
		return;
	d->suggestion[0] = '\0';
	if (res->code == CGTP_ERR_HTTP) {
		if (cgtp_debug_suggest(res->message, &d->now, d->suggestion, sizeof d->suggestion))
			snprintf(text, sizeof text, "Debug: `/debug fix` runs `/debug %s`, then press Ctrl+R.",
			         d->suggestion);
		else
			snprintf(text, sizeof text, "Debug: `/debug last` shows what was sent and received.");
		app_info(app, text);
	} else if (res->code == CGTP_OK && !d->hinted && unsaved(d)) {
		d->hinted = 1;
		app_info(app, "Debug: the request worked with these overrides; `/debug save` keeps them "
		              "in the config file.");
	}
}
