/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * "%path" in a message (part of the app module): the file's text is sent
 * with it and, for that message, the model may rewrite the file, or create
 * it. Writes stay inside the current folder and are approved as a diff.
 *
 * The list changes only between requests, so the worker may read it.
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_internal.h"
#include "diff.h"
#include "project.h"

#define MAX_GRANTS 8
#define GRANT_NAME 512

struct grants {
	cgtp_tool_host host;
	char root[CGTP_PROJECT_PATH_MAX];
	char name[MAX_GRANTS][GRANT_NAME];
	size_t count;
};

static const cgtp_tool_def defs[] = {
	{ "granted_read", "Read one of the files the user marked with % in this message.",
	  "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},"
	  "\"required\":[\"path\"]}" },
	{ "granted_write", "Replace (or create) one of the files the user marked with % with the "
	  "whole new content. The user approves the change.",
	  "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},"
	  "\"content\":{\"type\":\"string\"}},\"required\":[\"path\",\"content\"]}" }
};

static int granted(const struct grants *g, const char *path)
{
	size_t i;

	for (i = 0; path && i < g->count; i++) {
		if (strcmp(g->name[i], path) == 0)
			return 1;
	}
	return 0;
}

static const cgtp_tool_def *prepare(void *self, cgtp_cancel_fn cancelled, void *cancel_data,
                                    cgtp_notice_fn notice, void *notice_data, size_t *count)
{
	const struct grants *g = self;

	(void)cancelled;
	(void)cancel_data;
	(void)notice;
	(void)notice_data;
	*count = g->count ? sizeof defs / sizeof defs[0] : 0;
	return defs;
}

static cgtp_err preview(void *self, const char *name, const char *input, char **text)
{
	const struct grants *g = self;
	cgtp_json *in = NULL;
	const char *path;
	const char *content;
	char *before = NULL;
	char why[256];
	size_t before_len = 0;
	size_t len = 0;
	cgtp_buf view;
	cgtp_err err = CGTP_OK;

	*text = NULL;
	if (strcmp(name, "granted_write") != 0)
		return CGTP_OK;
	if (cgtp_json_parse(input, strlen(input), &in) != CGTP_OK)
		return CGTP_ERR_PARSE;
	path = cgtp_json_string(cgtp_json_get(in, "path"), NULL);
	content = cgtp_json_string(cgtp_json_get(in, "content"), &len);
	if (granted(g, path) && content) {
		cgtp_buf_init(&view);
		(void)cgtp_project_read(g->root, path, &before, &before_len, why, sizeof why);
		err = cgtp_buf_append_str(&view, before ? "Change " : "Create ");
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(&view, path);
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(&view, "\n\n");
		if (err == CGTP_OK)
			err = cgtp_diff_unified(path, before, before_len, content, len, &view);
		if (err == CGTP_OK)
			*text = cgtp_buf_steal(&view, NULL);
		cgtp_buf_free(&view);
		free(before);
	}
	cgtp_json_free(in);
	return err;
}

static cgtp_err call(void *self, const char *name, const char *input, cgtp_cancel_fn cancelled,
                     void *cancel_data, cgtp_buf *out, int *is_error)
{
	const struct grants *g = self;
	cgtp_json *in = NULL;
	const char *path = NULL;
	const char *content = NULL;
	char why[512] = "Refused: the user did not mark that file with %";
	size_t len = 0;
	cgtp_err err;

	(void)cancelled;
	(void)cancel_data;
	*is_error = 0;
	if (cgtp_json_parse(input, strlen(input), &in) == CGTP_OK) {
		path = cgtp_json_string(cgtp_json_get(in, "path"), NULL);
		content = cgtp_json_string(cgtp_json_get(in, "content"), &len);
	}
	if (!granted(g, path)) {
		*is_error = 1;
		err = cgtp_buf_append_str(out, why);
	} else if (strcmp(name, "granted_read") == 0) {
		char *data = NULL;
		size_t n = 0;

		if (cgtp_project_read(g->root, path, &data, &n, why, sizeof why) == CGTP_OK) {
			err = cgtp_buf_append(out, data, n);
		} else {
			*is_error = 1;
			err = cgtp_buf_append_str(out, why);
		}
		free(data);
	} else if (content &&
	           cgtp_project_write(g->root, path, content, len, why, sizeof why) == CGTP_OK) {
		err = cgtp_buf_append_str(out, "Written.");
	} else {
		*is_error = 1;
		err = cgtp_buf_append_str(out, why);
	}
	cgtp_json_free(in);
	return err;
}

cgtp_err grant_init(struct app *app)
{
	app->grants = calloc(1, sizeof *app->grants);
	if (!app->grants)
		return CGTP_ERR_NOMEM;
	app->grants->host.self = app->grants;
	app->grants->host.prepare = prepare;
	app->grants->host.preview = preview;
	app->grants->host.call = call;
	return cgtp_tools_add_host(app->tools, &app->grants->host);
}

void grant_free(struct app *app)
{
	free(app->grants);
	app->grants = NULL;
}

/* A token after '%': `"quoted"` or up to the next space. */
static size_t token(const char *p, char *name, size_t cap)
{
	int quoted = *p == '"';
	size_t n = 0;

	p += quoted;
	while (p[n] && (quoted ? p[n] != '"' : !isspace((unsigned char)p[n])))
		n++;
	while (!quoted && n > 0 && strchr(",.;:!?)", p[n - 1]))
		n--;
	if (n == 0 || n >= cap)
		return 0;
	memcpy(name, p, n);
	name[n] = '\0';
	return n + 2 * (size_t)quoted;
}

/*
 * Marks the files `msg` names and appends their text to what the model
 * receives. Zero keeps the message from being sent. "50% off" or "%d" name
 * no file and stay ordinary text.
 */
int grant_expand(struct app *app, cgtp_message *msg)
{
	struct grants *g = app->grants;
	const char *p = msg->text;
	char reason[256] = "";
	cgtp_buf out;
	cgtp_buf report;
	cgtp_err err;

	if (!g)
		return 1;
	g->count = 0;
	if (app->cfg.policy_restricted || !strchr(p, '%'))
		return 1;
	if (cgtp_project_root(".", g->root, sizeof g->root, reason, sizeof reason) != CGTP_OK) {
		app_notice(app, "%% files are refused in this folder: %s", reason);
		return 1;
	}
	cgtp_buf_init(&out);
	cgtp_buf_init(&report);
	err = cgtp_buf_append_str(&out, msg->expanded ? msg->expanded : msg->text);
	for (; err == CGTP_OK && (p = strchr(p, '%')) != NULL && g->count < MAX_GRANTS; p++) {
		char name[GRANT_NAME];
		char *data = NULL;
		size_t len = 0;
		cgtp_err found;

		if (p != msg->text && !isspace((unsigned char)p[-1]) && p[-1] != '(')
			continue;
		if (!token(p + 1, name, sizeof name) || !cgtp_project_name_ok(name) || granted(g, name))
			continue;
		found = cgtp_project_read(g->root, name, &data, &len, reason, sizeof reason);
		/* A new file needs a name that looks like one. */
		if (found != CGTP_OK && !strpbrk(name, "./"))
			continue;
		snprintf(g->name[g->count++], GRANT_NAME, "%s", name);
		err = cgtp_buf_append_str(&out, "\n\nFile ");
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(&out, name);
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(&out, found == CGTP_OK ?
			                          " (you may rewrite it with granted_write):\n```\n" :
			                          " does not exist yet or is not readable text (you may "
			                          "create it with granted_write).");
		if (err == CGTP_OK && found == CGTP_OK) {
			err = cgtp_buf_append(&out, data, len);
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(&out, "\n```");
		}
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(&report, report.len ? ", " : "");
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(&report, name);
		free(data);
	}
	if (err == CGTP_OK && g->count) {
		free(msg->expanded);
		msg->expanded = cgtp_buf_steal(&out, NULL);
		app_notice(app, "The model may write (with your approval): %s", report.data);
	} else if (err != CGTP_OK) {
		g->count = 0;
		app_notice(app, "Not sent: %s", cgtp_strerror(err));
	}
	cgtp_buf_free(&out);
	cgtp_buf_free(&report);
	return err == CGTP_OK;
}
