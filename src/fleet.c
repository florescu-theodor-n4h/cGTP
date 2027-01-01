/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * /fleet: a coordinator splits a goal into tasks with exclusive write scopes,
 * the user approves the plan and its cost ceiling, then each task runs on its
 * own provider instance and request worker. Workers may read any project
 * file but write only inside their scope; they cannot run programs or start
 * other agents. Everything here runs on the UI thread.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_internal.h"
#include "diff.h"
#include "project.h"

#define DEFAULT_AGENTS 4
#define MAX_AGENTS 8
#define MAX_SCOPES 8
#define SCOPE_LEN 256
#define WORKER_ROUNDS 30
#define REPORT_MAX (64u * 1024u)

enum state { PLANNING, APPROVAL, RUNNING };

struct worker {
	cgtp_tool_host host;
	const char *root;
	char title[96];
	char *instructions;
	char scope[MAX_SCOPES][SCOPE_LEN];
	size_t nscope;
	cgtp_provider *provider;
	cgtp_api *api;
	unsigned generation;
	cgtp_buf report;
	cgtp_buf diffs; /* what this worker changed */
	int done;
	int failed;
	int writes;
	double cost;
};

struct fleet {
	enum state state;
	cgtp_buf plan;
	struct worker workers[MAX_AGENTS];
	size_t count;
	size_t running;
	double ceiling; /* 0: none */
	double cost;
};

static const cgtp_tool_def worker_defs[] = {
	{ "read_file", "Read a project file (any file, at most 256 KiB).",
	  "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},"
	  "\"required\":[\"path\"]}" },
	{ "write_file", "Create or replace a file inside your assigned scope. Give the whole "
	  "content; the directory must exist.",
	  "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},"
	  "\"content\":{\"type\":\"string\"}},\"required\":[\"path\",\"content\"]}" }
};

static const cgtp_tool_def *worker_prepare(void *self, cgtp_cancel_fn cancelled, void *cancel_data,
                                           cgtp_notice_fn notice, void *notice_data, size_t *count)
{
	(void)self;
	(void)cancelled;
	(void)cancel_data;
	(void)notice;
	(void)notice_data;
	*count = sizeof worker_defs / sizeof worker_defs[0];
	return worker_defs;
}

/* The user approved the plan with its scopes; nothing else is writable. */
static cgtp_err worker_preview(void *self, const char *name, const char *input, char **text)
{
	(void)self;
	(void)name;
	(void)input;
	*text = NULL;
	return CGTP_OK;
}

/* Writes and remembers the change for the report. */
static cgtp_err write_tracked(struct worker *w, const char *path, const char *content, size_t len,
                              char *reason, size_t cap)
{
	char *before = NULL;
	size_t before_len = 0;
	char why[256];
	cgtp_err err;

	(void)cgtp_project_read(w->root, path, &before, &before_len, why, sizeof why);
	err = cgtp_project_write(w->root, path, content, len, reason, cap);
	if (err == CGTP_OK && w->diffs.len < REPORT_MAX)
		(void)cgtp_diff_unified(path, before, before_len, content, len, &w->diffs);
	free(before);
	return err;
}

static cgtp_err worker_call(void *self, const char *name, const char *input,
                            cgtp_cancel_fn cancelled, void *cancel_data, cgtp_buf *out,
                            int *is_error)
{
	struct worker *w = self;
	cgtp_json *in = NULL;
	const char *path;
	const char *content;
	size_t len = 0;
	char reason[512] = "Refused: invalid input";
	cgtp_err err = CGTP_OK;
	size_t i;

	(void)cancelled;
	(void)cancel_data;
	*is_error = 1;
	if (cgtp_json_parse(input, strlen(input), &in) != CGTP_OK)
		return cgtp_buf_append_str(out, reason);
	path = cgtp_json_string(cgtp_json_get(in, "path"), NULL);
	if (path && strcmp(name, "read_file") == 0) {
		char *data = NULL;

		if (cgtp_project_read(w->root, path, &data, &len, reason, sizeof reason) == CGTP_OK) {
			*is_error = 0;
			err = cgtp_buf_append(out, data, len);
		} else {
			err = cgtp_buf_append_str(out, reason);
		}
		free(data);
	} else if (path && strcmp(name, "write_file") == 0) {
		content = cgtp_json_string(cgtp_json_get(in, "content"), &len);
		for (i = 0; i < w->nscope; i++) {
			if (cgtp_project_in_scope(w->scope[i], path))
				break;
		}
		if (i == w->nscope)
			err = cgtp_buf_append_str(out, "Refused: outside your assigned scope");
		else if (!content ||
		         write_tracked(w, path, content, len, reason, sizeof reason) != CGTP_OK)
			err = cgtp_buf_append_str(out, reason);
		else {
			*is_error = 0;
			w->writes++;
			err = cgtp_buf_append_str(out, "Written.");
		}
	} else {
		err = cgtp_buf_append_str(out, reason);
	}
	cgtp_json_free(in);
	return err;
}

static void release(struct app *app, struct fleet *f)
{
	size_t i;

	for (i = 0; i < f->count; i++) {
		struct worker *w = &f->workers[i];

		cgtp_api_free(w->api);
		if (w->provider)
			app->provider_iface->destroy(w->provider);
		free(w->instructions);
		cgtp_buf_free(&w->report);
		cgtp_buf_free(&w->diffs);
	}
	cgtp_buf_free(&f->plan);
	free(f);
}

void fleet_free(struct app *app)
{
	if (!app->fleet)
		return;
	release(app, app->fleet);
	app->fleet = NULL;
}

static void end(struct app *app)
{
	fleet_free(app);
	app->awaiting = 0;
	app->ui->set_busy(app->tui, 0);
	app_update_status(app, NULL);
}

static size_t max_agents(const struct app *app)
{
	const char *v = cgtp_config_extra(&app->cfg, "fleet.agents");
	long n = v ? strtol(v, NULL, 10) : DEFAULT_AGENTS;

	return n < 1 ? 1 : n > MAX_AGENTS ? MAX_AGENTS : (size_t)n;
}

static void plan(struct app *app, const char *goal)
{
	struct fleet *f;
	cgtp_chat_message msg;
	cgtp_buf ask;
	cgtp_buf files;
	const cgtp_toolset_iface *index = NULL;
	cgtp_tool_host *host;
	char head[768];
	cgtp_err err;

	f = calloc(1, sizeof *f);
	if (!f) {
		app_notice(app, "%s", "Error: out of memory");
		return;
	}
	cgtp_buf_init(&ask);
	cgtp_buf_init(&files);
	host = app_toolset(app, "index", &index);
	if (host && index->command)
		(void)index->command(host, "files", &files);
	snprintf(head, sizeof head,
	         "Split the goal below into at most %zu independent tasks for parallel workers. "
	         "Each worker may read every file but writes only its own scope: file paths, or "
	         "directories ending in '/', relative to the project. Scopes must not overlap. "
	         "Workers cannot run programs. Reply with only JSON: {\"tasks\":[{\"title\":"
	         "\"...\",\"instructions\":\"...\",\"scope\":[\"...\"]}]}\n\nGoal: ",
	         max_agents(app));
	err = cgtp_buf_append_str(&ask, head);
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(&ask, goal);
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(&ask, "\n\nProject files:\n");
	if (err == CGTP_OK && files.len)
		err = cgtp_buf_append(&ask, files.data, files.len);
	if (err == CGTP_OK && features_allow_request(app)) {
		memset(&msg, 0, sizeof msg);
		msg.role = "user";
		msg.text = ask.data;
		msg.len = ask.len;
		cgtp_api_set_tools(app->api, NULL);
		err = cgtp_api_submit(app->api, &msg, 1, NULL, &app->generation);
		if (err == CGTP_OK) {
			app->fleet = f;
			f = NULL;
			app->awaiting = 1;
			app->ui->set_busy(app->tui, 1);
			app_update_status(app, "planning the fleet");
		} else {
			cgtp_api_set_tools(app->api, cgtp_tools_host(app->tools));
		}
	}
	if (err != CGTP_OK)
		app_notice(app, "Could not plan: %s", cgtp_strerror(err));
	free(f);
	cgtp_buf_free(&ask);
	cgtp_buf_free(&files);
}

static const char *string_of(const cgtp_json *obj, const char *key)
{
	return cgtp_json_string(cgtp_json_get(obj, key), NULL);
}

/* Returns NULL on success, else why the plan is unusable. */
static const char *read_plan(struct app *app, struct fleet *f, const char *text)
{
	const char *open = strchr(text, '{');
	const char *close = strrchr(text, '}');
	cgtp_json *root = NULL;
	const cgtp_json *tasks;
	const char *why = NULL;
	size_t i;
	size_t k;
	size_t a;
	size_t b;

	if (!open || !close || close < open ||
	    cgtp_json_parse(open, (size_t)(close - open) + 1, &root) != CGTP_OK)
		return "the coordinator did not answer with a plan";
	tasks = cgtp_json_get(root, "tasks");
	if (cgtp_json_size(tasks) == 0 || cgtp_json_size(tasks) > max_agents(app))
		why = "the plan has no tasks or too many";
	for (i = 0; !why && i < cgtp_json_size(tasks); i++) {
		const cgtp_json *t = cgtp_json_at(tasks, i);
		const cgtp_json *scope = cgtp_json_get(t, "scope");
		const char *title = string_of(t, "title");
		const char *instructions = string_of(t, "instructions");
		struct worker *w = &f->workers[f->count];

		if (!title || !instructions || cgtp_json_size(scope) > MAX_SCOPES) {
			why = "a task is incomplete";
			break;
		}
		snprintf(w->title, sizeof w->title, "%s", title);
		for (k = 0; k < strlen(w->title); k++) {
			if ((unsigned char)w->title[k] < 0x20)
				w->title[k] = ' ';
		}
		w->instructions = malloc(strlen(instructions) + 1);
		if (!w->instructions) {
			why = "out of memory";
			break;
		}
		strcpy(w->instructions, instructions);
		cgtp_buf_init(&w->report);
		f->count++;
		for (k = 0; k < cgtp_json_size(scope); k++) {
			const char *s = cgtp_json_string(cgtp_json_at(scope, k), NULL);
			char bare[SCOPE_LEN];
			size_t n = s ? strlen(s) : 0;

			if (n == 0 || n >= SCOPE_LEN) {
				why = "a scope is empty or too long";
				break;
			}
			snprintf(bare, sizeof bare, "%.*s", (int)(s[n - 1] == '/' ? n - 1 : n), s);
			if (!cgtp_project_name_ok(bare)) {
				why = "a scope leaves the project or names protected files";
				break;
			}
			strcpy(w->scope[w->nscope++], s);
		}
	}
	for (a = 0; !why && a < f->count; a++) {
		for (b = a + 1; !why && b < f->count; b++) {
			for (i = 0; i < f->workers[a].nscope; i++) {
				for (k = 0; k < f->workers[b].nscope; k++) {
					if (cgtp_project_scopes_overlap(f->workers[a].scope[i],
					                                f->workers[b].scope[k]))
						why = "two workers were given the same files";
				}
			}
		}
	}
	cgtp_json_free(root);
	return why;
}

static void ask_plan(struct app *app, struct fleet *f)
{
	cgtp_buf body;
	const char *limit = cgtp_config_extra(&app->cfg, "fleet.budget");
	char line[400];
	size_t i;
	size_t k;

	f->ceiling = limit ? strtod(limit, NULL) : app->budget.day;
	cgtp_buf_init(&body);
	snprintf(line, sizeof line, "%zu workers, up to %d tool rounds each.\n", f->count,
	         WORKER_ROUNDS);
	cgtp_buf_append_str(&body, line);
	if (f->ceiling > 0)
		snprintf(line, sizeof line, "Cost ceiling for the fleet: %.2f (needs a price).\n",
		         f->ceiling);
	else
		snprintf(line, sizeof line, "No cost ceiling (set fleet.budget).\n");
	cgtp_buf_append_str(&body, line);
	cgtp_buf_append_str(&body, "Approving lets each worker write, without asking again, only "
	                           "the files listed for it.\n");
	for (i = 0; i < f->count; i++) {
		snprintf(line, sizeof line, "\n%zu. %s\n   writes:", i + 1, f->workers[i].title);
		cgtp_buf_append_str(&body, line);
		for (k = 0; k < f->workers[i].nscope; k++) {
			snprintf(line, sizeof line, " %s", f->workers[i].scope[k]);
			cgtp_buf_append_str(&body, line);
		}
		cgtp_buf_append_str(&body, f->workers[i].nscope ? "\n" : " nothing (read only)\n");
		cgtp_buf_append_str(&body, f->workers[i].instructions);
		cgtp_buf_append_str(&body, "\n");
	}
	f->state = APPROVAL;
	if (!body.data ||
	    app->ui->ask_approval(app->tui, "Start this fleet?", body.data) != CGTP_OK) {
		app_notice(app, "%s", "Error: the plan could not be shown");
		end(app);
	}
	cgtp_buf_free(&body);
}

int fleet_planner_event(struct app *app, const cgtp_api_event *ev)
{
	struct fleet *f = app->fleet;
	const char *why;

	if (!f || f->state != PLANNING)
		return 0;
	if (ev->type == CGTP_API_EV_TEXT) {
		if (f->plan.len + ev->len < REPORT_MAX)
			(void)cgtp_buf_append(&f->plan, ev->text, ev->len);
		return 1;
	}
	if (ev->type != CGTP_API_EV_DONE && ev->type != CGTP_API_EV_ERROR)
		return 1;
	features_usage(app, &ev->result);
	cgtp_api_set_tools(app->api, cgtp_tools_host(app->tools));
	why = ev->type == CGTP_API_EV_ERROR ? "the planning request failed" :
	      read_plan(app, f, f->plan.data ? f->plan.data : "");
	if (why) {
		app_notice(app, "Fleet not started: %s.", why);
		end(app);
		return 1;
	}
	ask_plan(app, f);
	return 1;
}

static int start_worker(struct app *app, struct fleet *f, struct worker *w)
{
	static const char system[] =
		"You are one worker of a fleet. Do only your task. Read what you need, write only "
		"inside your scope, and end with a short report of what you changed and what is left.";
	cgtp_api_limits limits;
	cgtp_chat_message msg;

	w->root = app->project_root;
	w->host.self = w;
	w->host.prepare = worker_prepare;
	w->host.preview = worker_preview;
	w->host.call = worker_call;
	w->provider = app_new_provider(app, app_model(app));
	if (!w->provider || cgtp_api_new(app->provider_iface, w->provider, &w->api) != CGTP_OK)
		return -1;
	cgtp_api_set_tools(w->api, &w->host);
	memset(&limits, 0, sizeof limits);
	limits.tool_rounds = WORKER_ROUNDS;
	limits.seconds = app->budget.seconds;
	if (f->ceiling > 0) {
		char key[192];
		const char *price;

		snprintf(key, sizeof key, "price.%s", app_model(app));
		price = cgtp_config_extra(&app->cfg, key);
		if (price && cgtp_price_parse(price, &limits.price) == CGTP_OK)
			limits.money = f->ceiling / (double)f->count;
	}
	cgtp_api_set_limits(w->api, &limits);
	memset(&msg, 0, sizeof msg);
	msg.role = "user";
	msg.text = w->instructions;
	msg.len = strlen(w->instructions);
	return cgtp_api_submit(w->api, &msg, 1, system, &w->generation) == CGTP_OK ? 0 : -1;
}

int fleet_approval(struct app *app, int allow)
{
	struct fleet *f = app->fleet;
	size_t i;

	if (!f || f->state != APPROVAL)
		return 0;
	if (!allow) {
		app_notice(app, "%s", "Fleet cancelled.");
		end(app);
		return 1;
	}
	f->state = RUNNING;
	for (i = 0; i < f->count; i++) {
		if (start_worker(app, f, &f->workers[i]) != 0) {
			app_notice(app, "%s", "A worker could not start; the fleet was stopped.");
			end(app);
			return 1;
		}
		f->running++;
	}
	app_update_status(app, "fleet running");
	return 1;
}

static void report(struct app *app, struct fleet *f)
{
	cgtp_buf b;
	char line[256];
	size_t i;

	cgtp_buf_init(&b);
	snprintf(line, sizeof line, "**Fleet finished**, cost ~%.4f.\n", f->cost);
	cgtp_buf_append_str(&b, line);
	for (i = 0; i < f->count; i++) {
		const struct worker *w = &f->workers[i];

		snprintf(line, sizeof line, "\n### %zu. %s (%s, %d file%s written)\n\n", i + 1, w->title,
		         w->failed ? "failed" : "done", w->writes, w->writes == 1 ? "" : "s");
		cgtp_buf_append_str(&b, line);
		if (w->report.len)
			cgtp_buf_append(&b, w->report.data, w->report.len);
		if (w->diffs.len) {
			/* Long enough that no line of the diff can close it. */
			cgtp_buf_append_str(&b, "\n\n``````diff\n");
			cgtp_buf_append(&b, w->diffs.data, w->diffs.len);
			cgtp_buf_append_str(&b, "``````\n");
		}
	}
	if (b.data)
		app_info(app, b.data);
	cgtp_buf_free(&b);
}

int fleet_poll(struct app *app)
{
	struct fleet *f = app->fleet;
	size_t i;

	if (!f || f->state != RUNNING)
		return f != NULL;
	for (i = 0; i < f->count; i++) {
		struct worker *w = &f->workers[i];
		cgtp_api_event *ev;

		while (w->api && (ev = cgtp_api_poll(w->api)) != NULL) {
			if (ev->generation != w->generation) {
				cgtp_api_event_free(ev);
				continue;
			}
			switch (ev->type) {
			case CGTP_API_EV_TEXT:
				if (w->report.len + ev->len < REPORT_MAX)
					(void)cgtp_buf_append(&w->report, ev->text, ev->len);
				break;
			case CGTP_API_EV_TOOL:
				features_tool_event(app, ev->text);
				break;
			case CGTP_API_EV_APPROVAL:
				cgtp_api_answer(w->api, 0);
				break;
			case CGTP_API_EV_DONE:
			case CGTP_API_EV_ERROR: {
				double before = app->session_cost;

				features_usage(app, &ev->result);
				w->cost = app->session_cost - before;
				f->cost += w->cost;
				w->done = 1;
				w->failed = ev->type == CGTP_API_EV_ERROR;
				if (w->failed) {
					(void)cgtp_buf_append_str(&w->report, "\n");
					(void)cgtp_buf_append_str(&w->report, ev->result.message);
				}
				f->running--;
				break;
			}
			case CGTP_API_EV_NOTICE:
			case CGTP_API_EV_THINKING:
			case CGTP_API_EV_SPEND:
				break;
			}
			cgtp_api_event_free(ev);
		}
	}
	if (f->running == 0) {
		report(app, f);
		end(app);
		return 0;
	}
	return 1;
}

void fleet_command(struct app *app, const char *arg)
{
	struct fleet *f = app->fleet;
	size_t i;

	if (strcmp(arg, "stop") == 0) {
		if (!f) {
			app_notice(app, "%s", "No fleet is running.");
		} else if (f->state == RUNNING) {
			for (i = 0; i < f->count; i++)
				cgtp_api_cancel(f->workers[i].api);
		} else if (f->state == PLANNING) {
			cgtp_api_cancel(app->api);
		} else {
			(void)fleet_approval(app, 0);
		}
		return;
	}
	if (strcmp(arg, "status") == 0 || !*arg) {
		if (!f) {
			app_notice(app, "%s", "Usage: /fleet goal, /fleet status, /fleet stop");
			return;
		}
		app_notice(app, "Fleet: %zu workers, %zu running.", f->count, f->running);
		return;
	}
	if (app->cfg.policy_restricted || app->cfg.policy_age != 0) {
		app_notice(app, "%s", "/fleet is disabled by the policy of this installation.");
	} else if (!app->ide) {
		app_notice(app, "%s", "/fleet works on a project: turn on /ide first.");
	} else if (app->awaiting) {
		app_notice(app, "%s", "Wait for the reply to finish first.");
	} else if (!app->provider_iface->supports_tools) {
		app_notice(app, "%s", "This provider has no tools, so no workers.");
	} else {
		plan(app, arg);
	}
}
