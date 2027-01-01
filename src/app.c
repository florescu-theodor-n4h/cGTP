/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Application controller. Everything runs on the UI thread except the
 * provider request, which the API worker executes in the background.
 */
#include "app.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <threads.h>
#include <time.h>

#include "app_internal.h"
#include "build_config.h"
#include "export.h"
#include "i18n.h"
#include "process.h"

#define POLL_IDLE_MS 100
#define POLL_BUSY_MS 30
#define SHUTDOWN_WAIT_MS 5000
#define DRAFT_SAVE_SECONDS 2
#define SUMMARY_HINT_TOKENS 100000
#define COMPACT_TOKENS 100000
/* Recent messages compaction leaves as they are. */
#define COMPACT_KEEP 4

static void usage(FILE *out)
{
	fputs("Usage: cgtp [--config FILE] [--help] [--version]\n"
	      "\n"
	      "A minimal terminal chat client for the Claude API.\n"
	      "\n"
	      "  --config FILE   read settings from FILE (default: $CGTP_CONFIG or ~/.cgtp.conf)\n"
	      "  --help          show this help\n"
	      "  --version       show the version\n"
	      "  --noclobber     never write to stored chats; changes become new ones\n"
	      "\n"
	      "The API key is read from the ANTHROPIC_API_KEY environment variable.\n",
	      out);
}

/* ------------------------------------------------------------------ */
/* UI helpers                                                         */
/* ------------------------------------------------------------------ */

void app_notice(struct app *app, const char *fmt, ...)
{
	char buf[1024];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	app->ui->set_notice(app->tui, buf);
}

static void (*const notice)(struct app *, const char *, ...) = app_notice;

/* The model of the open chat, falling back to the configured default. */
static const char *active_model(const struct app *app)
{
	/* A locked policy wins over models stored with older chats. */
	if (app->cfg.policy_lock_model)
		return app->cfg.model;
	if (app->request_model[0])
		return app->request_model;
	if (app->ide_model[0])
		return app->ide_model;
	return app->conv && app->conv->model && *app->conv->model ? app->conv->model : app->cfg.model;
}

static void update_status(struct app *app, const char *extra)
{
	char buf[512];
	char cost[48] = "";
	const char *model = active_model(app);

	if (app->session_cost > 0)
		snprintf(cost, sizeof cost, "  |  ~%.3f", app->session_cost);
	snprintf(buf, sizeof buf, "%s%s  |  %s%s%s%s", app->ide ? "[IDE] " : "", model,
	         app->conv->title, extra && *extra ? "  |  " : "", extra ? extra : "", cost);
	app->ui->set_status(app->tui, buf);
}

static void info(struct app *app, const char *text)
{
	app->ui->add_message(app->tui, CGTP_UI_INFO, text, strlen(text), time(NULL));
}

static void show_summary(struct app *app)
{
	cgtp_buf b;

	cgtp_buf_init(&b);
	if (cgtp_buf_append_str(&b, "**Summary** (sent instead of the messages above)\n\n") == CGTP_OK &&
	    cgtp_buf_append_str(&b, app->conv->summary) == CGTP_OK)
		app->ui->add_message(app->tui, CGTP_UI_INFO, b.data, b.len, app->conv->updated);
	cgtp_buf_free(&b);
}

static void show_conversation(struct app *app)
{
	size_t i;

	app->ui->clear_messages(app->tui);
	app->ui->set_notice(app->tui, NULL);
	for (i = 0; i <= app->conv->count; i++) {
		if (i == app->conv->summary_upto && i > 0 && *app->conv->summary)
			show_summary(app);
		if (i == app->conv->count)
			break;
		app->ui->add_message(app->tui,
		                     app->conv->messages[i]->role == CGTP_ROLE_USER ? CGTP_UI_USER :
		                     CGTP_UI_ASSISTANT,
		                     app->conv->messages[i]->text, app->conv->messages[i]->len,
		                     app->conv->messages[i]->timestamp);
	}
	update_status(app, NULL);
}

static cgtp_err refresh_list(struct app *app)
{
	cgtp_conv_summary *list = NULL;
	cgtp_ui_conv *items;
	size_t count = 0;
	size_t i;
	cgtp_err err;

	if (!app->store)
		return CGTP_OK;
	err = cgtp_storage_list(app->store, &list, &count);
	if (err != CGTP_OK)
		return err;
	items = calloc(count ? count : 1, sizeof *items);
	if (!items) {
		cgtp_storage_free_list(list, count);
		return CGTP_ERR_NOMEM;
	}
	for (i = 0; i < count; i++) {
		items[i].id = list[i].id;
		items[i].title = list[i].title;
		items[i].updated = list[i].updated;
		items[i].messages = list[i].messages;
	}
	err = app->ui->set_conversations(app->tui, items, count, app->conv ? app->conv->id : 0);
	free(items);
	cgtp_storage_free_list(list, count);
	return err;
}

/* Saves the conversation; a conversation without messages is not stored. */
static cgtp_err persist(struct app *app)
{
	cgtp_err err;

	if (!app->store || (app->conv->id == 0 && app->conv->count == 0 && !*app->conv->draft))
		return CGTP_OK;
	err = cgtp_storage_save(app->store, app->conv);
	if (err != CGTP_OK)
		notice(app, "Warning: the conversation could not be saved: %s",
		       cgtp_storage_errmsg(app->store));
	return err;
}

/* Stores the window state when it changed since the last save. */
static void save_view(struct app *app)
{
	cgtp_ui_view view;
	char key[48];
	char value[32];

	if (!app->store)
		return;
	app->ui->get_view(app->tui, &view);
	if (view.sidebar != app->saved_view.sidebar || app->saved_view_conv < 0) {
		snprintf(value, sizeof value, "%d", view.sidebar);
		cgtp_storage_set_setting(app->store, "ui.sidebar", value);
	}
	if (app->conv->id != 0 && (app->conv->id != app->saved_view_conv ||
	                           view.scroll != app->saved_view.scroll)) {
		snprintf(key, sizeof key, "scroll.%lld", (long long)app->conv->id);
		snprintf(value, sizeof value, "%ld", view.scroll);
		cgtp_storage_set_setting(app->store, key, value);
		snprintf(value, sizeof value, "%lld", (long long)app->conv->id);
		cgtp_storage_set_setting(app->store, "ui.last_conversation", value);
	}
	app->saved_view = view;
	app->saved_view_conv = app->conv->id;
}

static long setting_number(struct app *app, const char *key, long fallback)
{
	char *value = NULL;
	char *end;
	long n;

	if (!app->store || cgtp_storage_get_setting(app->store, key, &value) != CGTP_OK)
		return fallback;
	n = strtol(value, &end, 10);
	if (end == value || *end)
		n = fallback;
	free(value);
	return n;
}

static void restore_view(struct app *app)
{
	cgtp_ui_view view;
	char key[48];

	view.sidebar = (int)setting_number(app, "ui.sidebar", app->cfg.sidebar);
	snprintf(key, sizeof key, "scroll.%lld", (long long)app->conv->id);
	view.scroll = app->conv->id ? setting_number(app, key, 0) : 0;
	app->ui->set_view(app->tui, &view);
	app->saved_view = view;
	app->saved_view_conv = app->conv->id;
}

/* Records the unsent prompt with its chat so switching never loses it. */
static void save_draft(struct app *app)
{
	const char *text = app->ui->get_draft(app->tui);

	app->draft_saved = time(NULL);
	save_view(app);
	if (strcmp(text, app->conv->draft) == 0)
		return;
	if (cgtp_conversation_set_draft(app->conv, text) != CGTP_OK) {
		notice(app, "Error: out of memory while keeping the draft");
		return;
	}
	/* A chat that existed only for its draft goes away with it. */
	if (app->store && app->conv->id != 0 && app->conv->count == 0 && !*text &&
	    !app->conv->title_set) {
		if (cgtp_storage_delete(app->store, app->conv->id) == CGTP_OK)
			app->conv->id = 0;
	} else {
		persist(app);
	}
}

/* Applies what belongs to a chat when it becomes the open one. */
static void enter_conversation(struct app *app)
{
	size_t i;

	free(app->context);
	app->context = NULL;
	app->interrupted = 0;
	show_conversation(app);
	app->ui->history_clear(app->tui);
	for (i = 0; i < app->conv->count; i++) {
		if (app->conv->messages[i]->role == CGTP_ROLE_USER &&
		    app->ui->history_add(app->tui, app->conv->messages[i]->text) != CGTP_OK)
			break;
	}
	if (app_select_model(app, active_model(app)) != CGTP_OK)
		notice(app, "Error: could not select the model of this chat");
	if (app->ui->set_draft(app->tui, app->conv->draft) != CGTP_OK)
		notice(app, "Error: could not restore the draft");
	restore_view(app);
}

/* ------------------------------------------------------------------ */
/* Requests                                                           */
/* ------------------------------------------------------------------ */

/* What the model receives for a stored message. */
static const char *sent_text(const cgtp_message *msg)
{
	return msg->expanded ? msg->expanded : msg->text;
}

/*
 * With pinned blocks, the request carries only them and the last message
 * instead of the whole history. The stored conversation is unaffected.
 */
static char *compose_context(const char *context, const cgtp_message *last)
{
	static const char head[] = "Context I selected from our conversation:\n<context>\n";
	static const char tail[] = "\n</context>\n\n";
	size_t size = sizeof head + sizeof tail + strlen(context) + strlen(sent_text(last));
	char *out = malloc(size);

	if (out)
		snprintf(out, size, "%s%s%s%s", head, context, tail, sent_text(last));
	return out;
}

/* Rough size of what a request would carry, at four bytes a token. */
static long history_tokens(const struct app *app)
{
	size_t bytes = strlen(app->conv->summary);
	size_t i;

	for (i = app->conv->summary_upto; i < app->conv->count; i++)
		bytes += strlen(sent_text(app->conv->messages[i]));
	return (long)(bytes / 4);
}

static int start_summary_upto(struct app *app, size_t upto);

/*
 * Old messages of a long chat are replaced by a summary before the next
 * request, written by the cheapest model available. Non-zero when the
 * request now waits for that.
 */
static int compact_first(struct app *app)
{
	const char *value = cgtp_config_extra(&app->cfg, "compact.tokens");
	long limit = value ? strtol(value, NULL, 10) : COMPACT_TOKENS;
	char model[sizeof app->request_model];
	size_t upto;

	if (limit <= 0 || app->compacting < 0 || app->context || app->conv->count <= COMPACT_KEEP ||
	    history_tokens(app) <= limit)
		return 0;
	upto = app->conv->count - COMPACT_KEEP;
	while (upto > 0 && app->conv->messages[upto]->role != CGTP_ROLE_USER)
		upto--;
	if (upto < app->conv->summary_upto + 2)
		return 0;
	app_cheapest_model(app, model, sizeof model);
	if (app_select_model(app, model) != CGTP_OK)
		return 0;
	snprintf(app->request_model, sizeof app->request_model, "%s", model);
	app->compacting = 1;
	if (!start_summary_upto(app, upto)) {
		app->compacting = 0;
		app->request_model[0] = '\0';
		(void)app_select_model(app, active_model(app));
		return 0;
	}
	notice(app, "Compacting older messages with %s...", model);
	return 1;
}

static void start_request(struct app *app, int resume)
{
	cgtp_chat_message *msgs;
	char *composed = NULL;
	cgtp_buf pins;
	size_t i;
	size_t count = 0;
	cgtp_err err;

	if (app->conv->count == 0 || !features_allow_request(app))
		return;
	if (!resume && compact_first(app))
		return;
	cgtp_buf_init(&pins);
	if (features_pin_preamble(app, &pins) != CGTP_OK) {
		cgtp_buf_free(&pins);
		notice(app, "Error: could not read the pins");
		return;
	}
	msgs = calloc(app->conv->count + 2, sizeof *msgs);
	if (app->context && !resume)
		composed = compose_context(app->context, cgtp_conversation_last(app->conv));
	if (!msgs || (app->context && !resume && !composed)) {
		free(msgs);
		free(composed);
		cgtp_buf_free(&pins);
		notice(app, "Error: out of memory");
		return;
	}
	if (pins.len) {
		msgs[count].role = "user";
		msgs[count].text = pins.data;
		msgs[count++].len = pins.len;
	}
	if (composed) {
		msgs[count].role = "user";
		msgs[count].text = composed;
		msgs[count++].len = strlen(composed);
	} else {
		size_t first = 0;
		size_t history = count;

		/* Summarised messages are replaced by their summary. */
		if (*app->conv->summary && app->conv->summary_upto < app->conv->count) {
			composed = malloc(strlen(app->conv->summary) + 64);
			if (!composed) {
				free(msgs);
				cgtp_buf_free(&pins);
				notice(app, "Error: out of memory");
				return;
			}
			sprintf(composed, "Summary of our earlier conversation:\n\n%s", app->conv->summary);
			msgs[count].role = "user";
			msgs[count].text = composed;
			msgs[count++].len = strlen(composed);
			first = app->conv->summary_upto;
		}
		for (i = first; i < app->conv->count; i++) {
			const cgtp_message *m = app->conv->messages[i];

			/* Deletions can leave a reply first, which the API may reject. */
			if (count == history && m->role != CGTP_ROLE_USER)
				continue;
			msgs[count].role = cgtp_role_name(m->role);
			msgs[count].text = sent_text(m);
			msgs[count].len = strlen(sent_text(m));
			count++;
		}
		/* A resumed reply is sent as the start of the assistant turn; the API
		 * rejects trailing whitespace there. */
		while (resume && count > 0 && msgs[count - 1].len > 0 &&
		       strchr(" \t\r\n", msgs[count - 1].text[msgs[count - 1].len - 1]))
			msgs[count - 1].len--;
	}
	helpers_set_model(app, active_model(app));
	err = cgtp_api_submit(app->api, msgs, count, app_system_prompt(app, history_tokens(app)),
	                      &app->generation);
	free(msgs);
	free(composed);
	cgtp_buf_free(&pins);
	if (err != CGTP_OK) {
		notice(app, "Error: could not start the request: %s", cgtp_strerror(err));
		return;
	}
	if (resume) {
		/* New text extends the stored reply instead of starting another. */
		app->pending = app->conv->messages[--app->conv->count];
	}
	app->interrupted = 0;
	app->awaiting = 1;
	app->ui->set_notice(app->tui, NULL);
	app->ui->set_busy(app->tui, 1);
	update_status(app, "generating");
}

static cgtp_err add_user_message(struct app *app, const char *text, size_t len)
{
	cgtp_message *msg = cgtp_message_new(CGTP_ROLE_USER, text, len, time(NULL));
	cgtp_err err;

	if (!msg)
		return CGTP_ERR_NOMEM;
	if (!*app->conv->model)
		cgtp_conversation_set_model(app->conv, app->cfg.model);
	if (!features_expand(app, msg) || !grant_expand(app, msg)) {
		cgtp_message_free(msg);
		return CGTP_ERR_INVALID;
	}
	cgtp_conversation_set_draft(app->conv, "");
	err = cgtp_conversation_add(app->conv, msg);
	if (err != CGTP_OK) {
		cgtp_message_free(msg);
		return err;
	}
	cgtp_conversation_auto_title(app->conv, text, len);
	app->ui->add_message(app->tui, CGTP_UI_USER, text, len, msg->timestamp);
	return CGTP_OK;
}

static void finish_pending(struct app *app)
{
	cgtp_message *msg = app->pending;

	app->pending = NULL;
	if (!msg)
		return;
	if (msg->len == 0) {
		cgtp_message_free(msg);
		return;
	}
	if (cgtp_conversation_add(app->conv, msg) != CGTP_OK) {
		cgtp_message_free(msg);
		notice(app, "Error: out of memory while keeping the reply");
		return;
	}
	/* A resumed reply is already stored; persist() only appends new rows. */
	if (msg->id != 0 && app->store &&
	    cgtp_storage_edit_message(app->store, app->conv->id, msg->id, msg->text, msg->len,
	                              time(NULL)) != CGTP_OK)
		notice(app, "Warning: the resumed reply could not be saved: %s",
		       cgtp_storage_errmsg(app->store));
}

static void on_api_thinking(struct app *app, const cgtp_api_event *ev)
{
	if (app->summarizing)
		return;
	if (!app->thinking_open) {
		cgtp_buf b;

		cgtp_buf_init(&b);
		if (cgtp_buf_append_str(&b, "_Thinking:_ ") == CGTP_OK &&
		    cgtp_buf_append(&b, ev->text, ev->len) == CGTP_OK)
			app->ui->add_message(app->tui, CGTP_UI_INFO, b.data, b.len, time(NULL));
		cgtp_buf_free(&b);
		app->thinking_open = 1;
	} else {
		app->ui->append_to_last(app->tui, ev->text, ev->len);
	}
}

static void on_api_text(struct app *app, const cgtp_api_event *ev)
{
	if (app->summarizing) {
		if (cgtp_buf_append(&app->summary_text, ev->text, ev->len) != CGTP_OK)
			notice(app, "Error: out of memory while summarising");
		return;
	}
	/* Text after a thinking block continues in a new UI message. */
	if (app->pending && app->thinking_open) {
		if (cgtp_message_append(app->pending, ev->text, ev->len) != CGTP_OK) {
			notice(app, "Error: out of memory");
			return;
		}
		app->ui->add_message(app->tui, CGTP_UI_ASSISTANT, ev->text, ev->len, time(NULL));
		app->thinking_open = 0;
		return;
	}
	app->thinking_open = 0;
	if (!app->pending) {
		app->pending = cgtp_message_new(CGTP_ROLE_ASSISTANT, ev->text, ev->len, time(NULL));
		if (!app->pending) {
			notice(app, "Error: out of memory");
			return;
		}
		app->ui->set_notice(app->tui, NULL);
		app->ui->add_message(app->tui, CGTP_UI_ASSISTANT, ev->text, ev->len, app->pending->timestamp);
	} else {
		if (cgtp_message_append(app->pending, ev->text, ev->len) != CGTP_OK) {
			notice(app, "Error: out of memory");
			return;
		}
		app->ui->append_to_last(app->tui, ev->text, ev->len);
	}
}

static void start_summary(struct app *app);
static void fork_summary(struct app *app, const char *summary);

static void on_summary_done(struct app *app, const cgtp_api_event *ev)
{
	const cgtp_provider_result *res = &ev->result;
	int compacting = app->compacting;
	int forking = app->forking;

	app->compacting = 0;
	app->forking = 0;

	app->summarizing = 0;
	app->awaiting = 0;
	app->ui->set_busy(app->tui, 0);
	features_usage(app, res);
	cgtp_api_set_tools(app->api, cgtp_tools_host(app->tools));
	if (app->request_model[0]) {
		app->request_model[0] = '\0';
		(void)app_select_model(app, active_model(app));
	}
	if (ev->type != CGTP_API_EV_DONE || app->summary_text.len == 0) {
		notice(app, "The summary could not be made: %s",
		       res->message[0] ? res->message : "no text came back");
		/* Compaction only saves money; the question still goes out. */
		compacting = compacting && res->code != CGTP_ERR_CANCELLED;
	} else if (forking) {
		fork_summary(app, app->summary_text.data);
	} else if (app->summary_upto > app->conv->count ||
	           cgtp_conversation_set_summary(app->conv, app->summary_text.data,
	                                         app->summary_upto) != CGTP_OK) {
		notice(app, "Error: the summary could not be kept");
	} else {
		persist(app);
		show_conversation(app);
		notice(app, T("Summary saved: the %zu earlier messages stay here but are no longer sent."),
		       app->summary_upto);
	}
	cgtp_buf_free(&app->summary_text);
	update_status(app, NULL);
	if (compacting) {
		/* Should the summary have failed, start_request must not retry it. */
		if (history_tokens(app) > 0)
			app->compacting = -1;
		start_request(app, 0);
		app->compacting = 0;
	}
}

/*
 * The MCP tool list is kept between runs, so the server only starts when a
 * tool is used. It belongs to one package.
 */
static const char *mcp_package(const struct app *app)
{
	return app->cfg.mcp_brave_package ? app->cfg.mcp_brave_package : CGTP_DEFAULT_BRAVE_PACKAGE;
}

static void restore_catalog(struct app *app)
{
	const char *package = mcp_package(app);
	size_t n = strlen(package);
	char *value = NULL;

	if (app->store && app->tools &&
	    cgtp_storage_get_setting(app->store, "mcp.catalog", &value) == CGTP_OK &&
	    strncmp(value, package, n) == 0 && value[n] == '\n')
		cgtp_tools_set_catalog(app->tools, value + n + 1);
	free(value);
}

static void keep_catalog(struct app *app)
{
	char *catalog = cgtp_tools_take_catalog(app->tools);
	cgtp_buf value;

	cgtp_buf_init(&value);
	if (catalog && app->store && cgtp_buf_append_str(&value, mcp_package(app)) == CGTP_OK &&
	    cgtp_buf_append_str(&value, "\n") == CGTP_OK &&
	    cgtp_buf_append_str(&value, catalog) == CGTP_OK &&
	    cgtp_storage_set_setting(app->store, "mcp.catalog", value.data) != CGTP_OK)
		notice(app, "Warning: the tool list could not be saved");
	cgtp_buf_free(&value);
	free(catalog);
}

static void on_api_terminal(struct app *app, const cgtp_api_event *ev)
{
	const cgtp_provider_result *res = &ev->result;
	char extra[96] = "";
	int partial = app->pending && app->pending->len > 0;

	if (app->summarizing) {
		on_summary_done(app, ev);
		return;
	}
	app->thinking_open = 0;

	app->awaiting = 0;
	app->ui->ask_approval(app->tui, NULL, NULL);
	app->ui->set_busy(app->tui, 0);
	finish_pending(app);
	keep_catalog(app);
	features_usage(app, res);
	app->interrupted = ev->type != CGTP_API_EV_DONE && partial;

	if (ev->type == CGTP_API_EV_DONE) {
		if (res->output_tokens > 0)
			snprintf(extra, sizeof extra, "%ld in / %ld out tokens", res->input_tokens, res->output_tokens);
		if (strcmp(res->stop_reason, "max_tokens") == 0)
			notice(app, "The reply was cut off because max_tokens (%d) was reached. "
			            "Raise max_tokens in the configuration to allow longer replies.",
			       app->cfg.max_tokens);
		else if (strcmp(res->stop_reason, "refusal") == 0)
			notice(app, "The model declined to answer this request.");
		else
			app->ui->set_notice(app->tui, NULL);
		update_status(app, extra);
	} else if (res->code == CGTP_ERR_CANCELLED) {
		if (partial)
			notice(app, "%s", T("Stopped. Press Ctrl+R (or /retry) to let the reply continue."));
		else
			app->ui->set_notice(app->tui, NULL);
		update_status(app, "stopped");
	} else {
		const char *why = res->message[0] ? res->message : cgtp_strerror(res->code);

		if (res->code == CGTP_ERR_AUTH)
			notice(app, "Error: %s\nCheck the API key of your provider and restart cgtp.", why);
		else if (partial)
			notice(app, T("%s\nNothing is lost: your message and the partial reply are saved. "
			              "Press Ctrl+R (or /retry) to continue the reply when the network is back."),
			       why);
		else
			notice(app, T("%s\nYour message is saved. Press Ctrl+R (or /retry) to send it again."), why);
		update_status(app, "error");
	}
	persist(app);
	refresh_list(app);
	if (ev->type == CGTP_API_EV_DONE && res->input_tokens > SUMMARY_HINT_TOKENS && !app->summary_wanted)
		notice(app, "This conversation is long (%ld input tokens). /summarize keeps it focused "
		            "and cheaper.", res->input_tokens);
	debug_after_reply(app, res);
	if (app->summary_wanted) {
		app->summary_wanted = 0;
		start_summary(app);
	}
}

/* Asks the model for a summary of everything not yet summarised. */
static void start_summary(struct app *app)
{
	if (app->awaiting) {
		app->summary_wanted = 1;
		return;
	}
	if (app->conv->count < 2 || app->conv->count - app->conv->summary_upto < 2) {
		notice(app, "%s", T("There is not enough new conversation to summarise."));
		return;
	}
	(void)start_summary_upto(app, app->conv->count);
}

/* Asks for a summary of the first `upto` messages; zero when it did not start. */
static int start_summary_upto(struct app *app, size_t upto)
{
	static const char ask[] =
		"Write a summary of our conversation so far that lets us continue it without the "
		"original messages: the goal, decisions, facts, code that matters (verbatim if short), "
		"and open questions. Pinned notes are sent separately, leave them out. Only the "
		"summary, no preamble.";
	cgtp_chat_message *msgs;
	size_t count = 0;
	size_t i;
	cgtp_err err;

	if (!features_allow_request(app))
		return 0;
	msgs = calloc(app->conv->count + 2, sizeof *msgs);
	if (!msgs) {
		notice(app, "Error: out of memory");
		return 0;
	}
	if (*app->conv->summary) {
		msgs[count].role = "user";
		msgs[count].text = app->conv->summary;
		msgs[count++].len = strlen(app->conv->summary);
	}
	for (i = app->conv->summary_upto; i < upto; i++) {
		if (count == 0 && app->conv->messages[i]->role != CGTP_ROLE_USER)
			continue;
		msgs[count].role = cgtp_role_name(app->conv->messages[i]->role);
		msgs[count].text = sent_text(app->conv->messages[i]);
		msgs[count++].len = strlen(sent_text(app->conv->messages[i]));
	}
	msgs[count].role = "user";
	msgs[count].text = ask;
	msgs[count++].len = sizeof ask - 1;
	/* A summary request must not wander off into tool use. */
	cgtp_api_set_tools(app->api, NULL);
	err = cgtp_api_submit(app->api, msgs, count, NULL, &app->generation);
	free(msgs);
	if (err != CGTP_OK) {
		cgtp_api_set_tools(app->api, cgtp_tools_host(app->tools));
		notice(app, "Error: could not start the summary: %s", cgtp_strerror(err));
		return 0;
	}
	cgtp_buf_init(&app->summary_text);
	app->summarizing = 1;
	app->summary_upto = upto;
	app->awaiting = 1;
	app->ui->set_busy(app->tui, 1);
	update_status(app, "summarising");
	return 1;
}

/* Carries out what the model asked for through the session tools. */
static void drain_session(struct app *app)
{
	cgtp_session_action a;

	while (cgtp_session_poll(app->session, &a)) {
		switch (a.kind) {
		case CGTP_SESSION_SUMMARY:
			app->summary_wanted = 1;
			break;
		case CGTP_SESSION_ALERT:
			app->ui->alert(app->tui, (int)a.level, a.sound, a.text);
			break;
		case CGTP_SESSION_STOP:
			if (app->awaiting)
				cgtp_api_cancel(app->api);
			notice(app, "The assistant stopped its reply%s%s", a.text[0] ? ": " : ".", a.text);
			break;
		case CGTP_SESSION_PIN_SET:
		case CGTP_SESSION_PIN_REMOVE:
			features_session_action(app, &a);
			break;
		case CGTP_SESSION_DELETE:
			notice(app, "The assistant suggests deleting this conversation%s%s\n"
			            "Type /delete if you agree; nothing happens otherwise.",
			       a.text[0] ? ": " : ".", a.text);
			break;
		}
	}
}

static void drain_api(struct app *app)
{
	cgtp_api_event *ev;

	while ((ev = cgtp_api_poll(app->api)) != NULL) {
		if (ev->generation == app->generation && !fleet_planner_event(app, ev)) {
			switch (ev->type) {
			case CGTP_API_EV_TOOL:
				features_tool_event(app, ev->text ? ev->text : "");
				break;
			case CGTP_API_EV_TEXT:
				on_api_text(app, ev);
				break;
			case CGTP_API_EV_THINKING:
				on_api_thinking(app, ev);
				break;
			case CGTP_API_EV_NOTICE:
				notice(app, "%s", ev->text ? ev->text : "");
				break;
			case CGTP_API_EV_APPROVAL:
				if (app->ui->ask_approval(app->tui, "The model asks to run or change this. Allow it?",
				                          ev->text ? ev->text : "") != CGTP_OK)
					cgtp_api_answer(app->api, 0);
				break;
			case CGTP_API_EV_SPEND:
				features_spend_warning(app);
				break;
			case CGTP_API_EV_DONE:
			case CGTP_API_EV_ERROR:
				on_api_terminal(app, ev);
				break;
			}
		}
		cgtp_api_event_free(ev);
	}
}

/* ------------------------------------------------------------------ */
/* Conversations and commands                                         */
/* ------------------------------------------------------------------ */

/* With --noclobber a stored chat is only ever copied. */
static void detach(struct app *app, cgtp_conversation *conv)
{
	size_t i;

	if (!app->noclobber || !conv)
		return;
	conv->id = 0;
	for (i = 0; i < conv->count; i++)
		conv->messages[i]->id = 0;
}

static cgtp_err add_copy(cgtp_conversation *conv, cgtp_role role, const char *text,
                         const char *expanded, time_t when)
{
	cgtp_message *msg = cgtp_message_new(role, text, strlen(text), when);
	cgtp_err err;

	if (msg && expanded) {
		msg->expanded = malloc(strlen(expanded) + 1);
		if (msg->expanded)
			strcpy(msg->expanded, expanded);
	}
	if (!msg || (expanded && !msg->expanded)) {
		cgtp_message_free(msg);
		return CGTP_ERR_NOMEM;
	}
	err = cgtp_conversation_add(conv, msg);
	if (err != CGTP_OK)
		cgtp_message_free(msg);
	return err;
}

/* An empty chat titled after the open one, with its model and pins. */
static cgtp_conversation *fork_of(struct app *app)
{
	cgtp_conversation *conv = cgtp_conversation_new(app->conv->model);
	char title[256];

	if (!conv)
		return NULL;
	snprintf(title, sizeof title, "%.200s (fork)", app->conv->title);
	if (cgtp_conversation_set_title(conv, title) != CGTP_OK) {
		cgtp_conversation_free(conv);
		return NULL;
	}
	conv->title_set = 1;
	return conv;
}

/* Saves `conv`, gives it the pins of the open chat and opens it. */
static void adopt_fork(struct app *app, cgtp_conversation *conv)
{
	cgtp_pin *pins = NULL;
	size_t npins = 0;
	size_t i;

	save_draft(app);
	if (app->store && app->conv->id != 0 &&
	    cgtp_storage_pin_list(app->store, app->conv->id, &pins, &npins) != CGTP_OK)
		npins = 0;
	cgtp_conversation_free(app->conv);
	app->conv = conv;
	persist(app);
	for (i = 0; app->store && conv->id != 0 && i < npins; i++) {
		if (!pins[i].project &&
		    cgtp_storage_pin_set(app->store, conv->id, pins[i].name, pins[i].text,
		                         pins[i].by_user) != CGTP_OK)
			notice(app, "Warning: pin %s was not copied", pins[i].name);
	}
	cgtp_storage_free_pins(pins, npins);
	enter_conversation(app);
	refresh_list(app);
}

static void fork_whole(struct app *app)
{
	cgtp_conversation *conv = fork_of(app);
	cgtp_err err = conv ? CGTP_OK : CGTP_ERR_NOMEM;
	size_t i;

	for (i = 0; err == CGTP_OK && i < app->conv->count; i++) {
		const cgtp_message *m = app->conv->messages[i];

		err = add_copy(conv, m->role, m->text, m->expanded, m->timestamp);
	}
	if (err == CGTP_OK && *app->conv->summary)
		err = cgtp_conversation_set_summary(conv, app->conv->summary, app->conv->summary_upto);
	if (err != CGTP_OK) {
		cgtp_conversation_free(conv);
		notice(app, "Error: could not fork: %s", cgtp_strerror(err));
		return;
	}
	adopt_fork(app, conv);
}

static void fork_summary(struct app *app, const char *summary)
{
	static const char head[] = "Summary of an earlier conversation we continue here:\n\n";
	cgtp_conversation *conv = fork_of(app);
	char *text = malloc(sizeof head + strlen(summary));
	cgtp_err err = conv && text ? CGTP_OK : CGTP_ERR_NOMEM;

	if (err == CGTP_OK) {
		sprintf(text, "%s%s", head, summary);
		err = add_copy(conv, CGTP_ROLE_USER, text, NULL, time(NULL));
	}
	if (err == CGTP_OK)
		err = add_copy(conv, CGTP_ROLE_ASSISTANT, "Understood. What next?", NULL, time(NULL));
	free(text);
	if (err != CGTP_OK) {
		cgtp_conversation_free(conv);
		notice(app, "Error: could not fork: %s", cgtp_strerror(err));
		return;
	}
	adopt_fork(app, conv);
}

static void fork_command(struct app *app, const char *arg)
{
	if (app->conv->count == 0) {
		notice(app, "%s", "There is nothing to fork yet.");
	} else if (!*arg || strcmp(arg, "whole") == 0) {
		fork_whole(app);
	} else if (strncmp(arg, "summ", 4) == 0) {
		app->forking = 1;
		/* The whole chat, so an earlier summary is folded in too. */
		if (!start_summary_upto(app, app->conv->count))
			app->forking = 0;
	} else {
		notice(app, "%s", "Usage: /fork [summary]");
	}
}

static cgtp_err new_conversation(struct app *app)
{
	cgtp_conversation *conv;

	save_draft(app);
	if (app->conv->count == 0) {
		show_conversation(app);
		refresh_list(app);
		return CGTP_OK;
	}
	conv = cgtp_conversation_new(app->cfg.model);
	if (!conv)
		return CGTP_ERR_NOMEM;
	cgtp_conversation_free(app->conv);
	app->conv = conv;
	enter_conversation(app);
	refresh_list(app);
	return CGTP_OK;
}

static void open_conversation(struct app *app, int64_t id)
{
	cgtp_conversation *conv = NULL;
	cgtp_err err;

	if (!app->store || (app->conv && app->conv->id == id))
		return;
	save_draft(app);
	err = cgtp_storage_load(app->store, id, &conv);
	if (err != CGTP_OK) {
		notice(app, "Error: could not open the conversation: %s", cgtp_storage_errmsg(app->store));
		return;
	}
	detach(app, conv);
	cgtp_conversation_free(app->conv);
	app->conv = conv;
	enter_conversation(app);
	refresh_list(app);
}

/* Deletes a stored conversation; falls back to the newest one or a fresh one. */
static void delete_conversation(struct app *app, int64_t id)
{
	cgtp_err err;

	if (!app->store)
		return;
	if (id == 0) {
		notice(app, "This conversation has not been saved yet.");
		return;
	}
	if (app->noclobber) {
		notice(app, "%s", "--noclobber keeps stored chats: nothing was deleted.");
		return;
	}
	err = cgtp_storage_delete(app->store, id);
	if (err != CGTP_OK) {
		notice(app, "Error: could not delete the conversation: %s", cgtp_storage_errmsg(app->store));
		return;
	}
	if (app->conv && app->conv->id == id) {
		cgtp_conv_summary *list = NULL;
		size_t count = 0;
		cgtp_conversation *next = NULL;

		if (cgtp_storage_list(app->store, &list, &count) == CGTP_OK && count > 0)
			cgtp_storage_load(app->store, list[0].id, &next);
		cgtp_storage_free_list(list, count);
		if (!next)
			next = cgtp_conversation_new(app->cfg.model);
		if (!next) {
			notice(app, "Error: out of memory");
			return;
		}
		cgtp_conversation_free(app->conv);
		app->conv = next;
		enter_conversation(app);
	}
	refresh_list(app);
}

static void save_file(struct app *app, const char *path, const char *content, int overwrite);

/* "/<module> args" goes to the tool module of that name, if it takes commands. */
static int module_command(struct app *app, const char *name, const char *args)
{
	size_t i;

	for (i = 0; i < app->ntoolsets; i++) {
		const cgtp_toolset_iface *t = app->toolsets[i];
		cgtp_buf reply;
		cgtp_err err;

		if (!t->command || strcmp(t->name, name) != 0)
			continue;
		cgtp_buf_init(&reply);
		err = t->command(app->toolhosts[i], args, &reply);
		if (err != CGTP_OK)
			notice(app, "%s: %s", name, cgtp_strerror(err));
		else
			app->ui->add_message(app->tui, CGTP_UI_INFO, reply.data ? reply.data : "", reply.len,
			                     time(NULL));
		cgtp_buf_free(&reply);
		return 1;
	}
	return 0;
}

static void handle_command(struct app *app, const char *line)
{
	const char *arg = line;
	size_t cmd_len;
	char cmd[32];

	while (*arg && *arg != ' ' && *arg != '\t')
		arg++;
	cmd_len = (size_t)(arg - line);
	while (*arg == ' ' || *arg == '\t')
		arg++;
	if (cmd_len == 0 || cmd_len >= sizeof cmd) {
		notice(app, "Unknown command. Type /help for the list of commands.");
		return;
	}
	memcpy(cmd, line, cmd_len);
	cmd[cmd_len] = '\0';

	if (features_command(app, cmd, arg)) {
		/* handled with the other new features */
	} else if (strcmp(cmd, "/new") == 0) {
		if (new_conversation(app) != CGTP_OK)
			notice(app, "Error: could not create a conversation");
	} else if (strcmp(cmd, "/clear") == 0) {
		if (app->store && app->conv->id != 0 &&
		    cgtp_storage_clear_messages(app->store, app->conv->id, time(NULL)) != CGTP_OK) {
			notice(app, "Error: could not clear the conversation: %s", cgtp_storage_errmsg(app->store));
			return;
		}
		cgtp_conversation_clear(app->conv);
		show_conversation(app);
		refresh_list(app);
	} else if (strcmp(cmd, "/title") == 0) {
		if (!*arg) {
			notice(app, "Usage: /title new title");
		} else if (cgtp_conversation_set_title(app->conv, arg) == CGTP_OK) {
			persist(app);
			update_status(app, NULL);
			refresh_list(app);
		}
	} else if (strcmp(cmd, "/model") == 0) {
		if (!*arg) {
			notice(app, "Current model: %s", active_model(app));
		} else if (app->cfg.policy_lock_model) {
			notice(app, "The model is fixed by the policy of this installation.");
		} else if (app_select_model(app, arg) == CGTP_OK &&
		           cgtp_conversation_set_model(app->conv, arg) == CGTP_OK) {
			app->ide_model[0] = '\0';
			app->ui->set_notice(app->tui, NULL);
			persist(app);
			update_status(app, NULL);
		} else {
			notice(app, "Error: invalid model name");
		}
	} else if (strcmp(cmd, "/retry") == 0 || strcmp(cmd, "/continue") == 0) {
		cgtp_message *last = cgtp_conversation_last(app->conv);

		if (last && last->role == CGTP_ROLE_USER)
			start_request(app, 0);
		else if (last && (app->interrupted || strcmp(cmd, "/continue") == 0))
			start_request(app, 1);
		else
			notice(app, "Nothing to retry: the last reply is complete. Use /continue to extend it.");
	} else if (strcmp(cmd, "/summarize") == 0 || strcmp(cmd, "/summarise") == 0) {
		start_summary(app);
	} else if (strcmp(cmd, "/fork") == 0) {
		fork_command(app, arg);
	} else if (strcmp(cmd, "/models") == 0) {
		app_show_models(app);
	} else if (strcmp(cmd, "/think") == 0) {
		long budget = strcmp(arg, "off") == 0 ? 0 :
		              strncmp(arg, "on", 2) == 0 ? (arg[2] ? strtol(arg + 3, NULL, 10) : 4096) : -1;

		if (app->cfg.policy_lock_thinking)
			notice(app, "Thinking is fixed by the policy of this installation.");
		else if (budget < 0 || (budget > 0 && (budget < 1024 || budget >= app->cfg.max_tokens)))
			notice(app, "Usage: /think on [BUDGET] or /think off; the budget must be at least "
			            "1024 and below max_tokens (%d).", app->cfg.max_tokens);
		else if (app->provider_iface->set_thinking(app->provider, (int)budget) != CGTP_OK)
			notice(app, "This provider has no extended thinking.");
		else if (budget)
			notice(app, "Extended thinking on (%ld tokens).", budget);
		else
			notice(app, "Extended thinking off.");
	} else if (strcmp(cmd, "/save") == 0 || strcmp(cmd, "/save!") == 0) {
		if (!*arg)
			notice(app, "Usage: /save FILE (.md, .rtf or text; /save! overwrites)");
		else
			save_file(app, arg, NULL, cmd[5] == '!');
	} else if (strcmp(cmd, "/quit") == 0 || strcmp(cmd, "/exit") == 0) {
		app->quit = 1;
	} else if (module_command(app, cmd + 1, arg)) {
		/* handled by a tool module */
	} else {
		/* A path or an error message may start with '/' too. */
		const char *meant = features_suggest(cmd);
		char question[256];

		free(app->maybe_prompt);
		app->maybe_prompt = malloc(strlen(line) + 1);
		if (app->maybe_prompt)
			strcpy(app->maybe_prompt, line);
		snprintf(question, sizeof question,
		         "Unknown command '%s'.%s%s%s Send it to the model as a message?", cmd,
		         meant ? " Did you mean " : "", meant ? meant : "", meant ? "?" : "");
		if (!app->maybe_prompt || app->ui->ask_yes_no(app->tui, question) != CGTP_OK)
			notice(app, "Unknown command '%s'. Type /help for the list of commands.", cmd);
	}
}

/* Replaces or deletes one block; storage is updated first. */
static void edit_block(struct app *app, const cgtp_ui_event *ev)
{
	cgtp_message *msg;
	char *text;
	size_t len = 0;
	time_t now = time(NULL);

	if (ev->message >= app->conv->count) {
		notice(app, "Error: that message is no longer part of the conversation");
		return;
	}
	msg = app->conv->messages[ev->message];
	text = cgtp_message_splice(msg, ev->offset, ev->length, ev->text,
	                           ev->text ? strlen(ev->text) : 0, &len);
	if (!text) {
		notice(app, "Error: could not change the block");
		return;
	}
	if (app->store && msg->id != 0 &&
	    cgtp_storage_edit_message(app->store, app->conv->id, msg->id, len ? text : NULL, len,
	                              now) != CGTP_OK) {
		notice(app, "Error: the change was not saved: %s", cgtp_storage_errmsg(app->store));
		free(text);
		return;
	}
	if (len) {
		cgtp_message_take_text(msg, text, len);
	} else {
		free(text);
		cgtp_conversation_remove(app->conv, ev->message);
	}
	app->conv->updated = now;
	show_conversation(app);
	refresh_list(app);
}

/* Saves `content` (Markdown), or the whole chat when NULL, to `path`. */
static void save_file(struct app *app, const char *path, const char *content, int overwrite)
{
	cgtp_export_format fmt = cgtp_export_format_for(path);
	char resolved[4096];
	cgtp_buf out;
	cgtp_err err;

	cgtp_buf_init(&out);
	err = content ? cgtp_export_text(content, strlen(content), fmt, &out) :
	                cgtp_export_conversation(app->conv, fmt, &out);
	if (err == CGTP_OK)
		err = cgtp_export_write(path, out.data ? out.data : "", out.len, overwrite, resolved,
		                        sizeof resolved);
	if (err == CGTP_OK)
		notice(app, T("Saved %zu bytes to %s"), out.len, resolved);
	else if (err == CGTP_ERR_BUSY)
		notice(app, T("%s already exists. Add ! to overwrite it (:w! FILE)."), resolved);
	else
		notice(app, "Error: could not save to %s: %s", path, cgtp_strerror(err));
	cgtp_buf_free(&out);
}

static const char *const shell_env[] = {
	"PATH", "HOME", "USER", "LOGNAME", "SHELL", "TERM", "COLORTERM", "LANG", "LC_ALL",
	"LC_CTYPE", "TMPDIR", "DISPLAY", "WAYLAND_DISPLAY", "XDG_RUNTIME_DIR", "SSH_AUTH_SOCK",
	"EDITOR", "VISUAL", "PAGER", NULL
};

struct shell_job {
	const char **argv;
	int status;
};

static int run_shell(void *userdata)
{
	struct shell_job *job = userdata;
	cgtp_spawn_options o = { 0 };

	o.argv = job->argv;
	o.env_keep = shell_env;
	job->status = 127;
	if (cgtp_proc_foreground(&o, &job->status) != CGTP_OK)
		printf("cgtp: cannot start the shell\r\n");
	return job->status;
}

/*
 * "!command", as in gdb: the user's own command, never anything the model
 * wrote. It gets a shell and no API keys.
 */
static void shell_command(struct app *app, const char *line)
{
	const char *command = line + strspn(line, " \t");
	const char *own = getenv("SHELL");
	const char *argv[4];
	cgtp_buf output;
	cgtp_buf shown;
	char tail[48];
	int status = 127;
	cgtp_err err;

	if (app->cfg.policy_restricted || app->cfg.policy_age) {
		notice(app, "%s", "Shell commands are disabled by the policy of this installation.");
		return;
	}
	if (!app->ui->run_foreground && strcmp(app->cfg.frontend, "x11") != 0) {
		notice(app, "%s", "Shell commands need the terminal or X11 front end.");
		return;
	}
	argv[0] = *command || !own || own[0] != '/' ? "/bin/sh" : own;
	argv[1] = *command ? "-c" : NULL;
	argv[2] = *command ? command : NULL;
	argv[3] = NULL;
	cgtp_buf_init(&output);
	if (app->ui->run_foreground) {
		struct shell_job job = { argv, 127 };

		err = app->ui->run_foreground(app->tui, run_shell, &job);
		status = job.status;
	} else {
		cgtp_spawn_options o = { 0 };
		cgtp_run_result result;

		o.argv = argv;
		o.env_keep = shell_env;
		o.merge_stderr = 1;
		err = *command ? cgtp_proc_run(&o, "", 0, &output, 64 * 1024, 60000, NULL, NULL,
		                               &result) : CGTP_ERR_UNSUPPORTED;
		if (err == CGTP_OK)
			status = result.exit_status;
	}
	if (err != CGTP_OK) {
		notice(app, "The command could not be run: %s", cgtp_strerror(err));
		cgtp_buf_free(&output);
		return;
	}
	cgtp_buf_init(&shown);
	snprintf(tail, sizeof tail, "\nexit status %d", status);
	if (cgtp_buf_append_str(&shown, "```\n$ ") == CGTP_OK &&
	    cgtp_buf_append_str(&shown, command) == CGTP_OK &&
	    cgtp_buf_append_str(&shown, "\n") == CGTP_OK &&
	    cgtp_buf_append(&shown, output.data ? output.data : "", output.len) == CGTP_OK &&
	    cgtp_buf_append_str(&shown, "\n```") == CGTP_OK &&
	    cgtp_buf_append_str(&shown, tail) == CGTP_OK)
		info(app, shown.data);
	cgtp_buf_free(&shown);
	cgtp_buf_free(&output);
}

static void send_message(struct app *app, const char *text, const char *context);

static void handle_submit(struct app *app, const char *text, const char *context)
{
	if (text[0] == '/' && text[1] != '\0' && text[1] != ' ') {
		/* Commands that only look, or stop things, work mid reply. */
		static const char *const live[] = { "/cost", "/stats", "/find", "/noh", "/help",
		                                    "/fleet status", "/fleet stop", "/debug last",
		                                    "/agents" };
		size_t i;
		int allowed = !app->awaiting;

		for (i = 0; i < sizeof live / sizeof live[0]; i++) {
			size_t n = strlen(live[i]);

			allowed |= strncmp(text, live[i], n) == 0 && (text[n] == '\0' || text[n] == ' ');
		}
		if (!allowed)
			notice(app, "%s", T("Wait for the reply to finish, or press Ctrl+C to stop it."));
		else
			handle_command(app, text);
		return;
	}
	if (text[0] == '!' && !strchr(text, '\n') && text[1] != '[') {
		if (app->awaiting)
			notice(app, "%s", T("Wait for the reply to finish, or press Ctrl+C to stop it."));
		else
			shell_command(app, text + 1);
		return;
	}
	send_message(app, text, context);
}

/* The answer to "is that a message?"; on no, the line is given back. */
static void answer_unknown(struct app *app, int yes)
{
	char *line = app->maybe_prompt;

	app->maybe_prompt = NULL;
	if (line && yes)
		send_message(app, line, NULL);
	else if (line)
		(void)app->ui->set_draft(app->tui, line);
	free(line);
}

static void send_message(struct app *app, const char *text, const char *context)
{
	cgtp_err err;

	if (app->awaiting) {
		notice(app, "%s", T("Wait for the reply to finish, or press Ctrl+C to stop it."));
		return;
	}
	app->nconfirm = 0;
	free(app->context);
	app->context = NULL;
	if (context) {
		app->context = malloc(strlen(context) + 1);
		if (!app->context) {
			notice(app, "Error: out of memory");
			return;
		}
		strcpy(app->context, context);
	}
	err = add_user_message(app, text, strlen(text));
	if (err != CGTP_OK) {
		/* The reason was already shown; the text goes back to the prompt. */
		if (err == CGTP_ERR_INVALID)
			(void)app->ui->set_draft(app->tui, text);
		else
			notice(app, "Error: could not add the message: %s", cgtp_strerror(err));
		return;
	}
	persist(app);
	refresh_list(app);
	start_request(app, 0);
}

static void handle_event(struct app *app, const cgtp_ui_event *ev)
{
	if (ev->type == CGTP_UI_EV_SUBMIT || ev->type == CGTP_UI_EV_APPROVAL ||
	    ev->type == CGTP_UI_EV_ANSWER)
		features_attended(app);
	switch (ev->type) {
	case CGTP_UI_EV_SUBMIT:
		handle_submit(app, ev->text, ev->context);
		break;
	case CGTP_UI_EV_EDIT_BLOCK:
		if (app->awaiting)
			notice(app, "%s", T("Wait for the reply to finish, or press Ctrl+C to stop it."));
		else
			edit_block(app, ev);
		break;
	case CGTP_UI_EV_APPROVAL:
		if (!fleet_approval(app, ev->id != 0))
			cgtp_api_answer(app->api, ev->id != 0);
		break;
	case CGTP_UI_EV_ANSWER:
		answer_unknown(app, ev->id != 0);
		break;
	case CGTP_UI_EV_PASTE:
		features_paste(app, ev->text);
		break;
	case CGTP_UI_EV_PAUSE:
		if (app->awaiting)
			cgtp_api_cancel(app->api);
		else if (app->interrupted)
			handle_command(app, "/retry");
		else
			notice(app, "%s", "Nothing is paused. Pause stops a reply; press it again to "
			                   "resume.");
		break;
	case CGTP_UI_EV_SUSPEND:
		save_draft(app);
		app->ui->suspend(app->tui);
		break;
	case CGTP_UI_EV_SAVE:
		save_file(app, ev->text, ev->context, ev->id != 0);
		break;
	case CGTP_UI_EV_CANCEL:
		helpers_stop(app);
		if (app->fleet)
			fleet_command(app, "stop");
		else if (app->awaiting)
			cgtp_api_cancel(app->api);
		break;
	case CGTP_UI_EV_QUIT:
		save_draft(app);
		app->quit = 1;
		break;
	case CGTP_UI_EV_NEW:
		if (app->awaiting)
			notice(app, "%s", T("Wait for the reply to finish, or press Ctrl+C to stop it."));
		else if (new_conversation(app) != CGTP_OK)
			notice(app, "Error: could not create a conversation");
		break;
	case CGTP_UI_EV_SWITCH:
		if (app->awaiting)
			notice(app, "%s", T("Wait for the reply to finish, or press Ctrl+C to stop it."));
		else
			open_conversation(app, ev->id);
		break;
	case CGTP_UI_EV_DELETE:
		if (app->awaiting)
			notice(app, "%s", T("Wait for the reply to finish, or press Ctrl+C to stop it."));
		else
			delete_conversation(app, ev->id);
		break;
	case CGTP_UI_EV_NONE:
		break;
	}
}

/* ------------------------------------------------------------------ */
/* Startup and shutdown                                               */
/* ------------------------------------------------------------------ */

static void wait_for_request(struct app *app)
{
	struct timespec tick = { 0, 20000000L };
	int waited = 0;

	if (!app->awaiting)
		return;
	if (app->fleet) {
		/* Freeing the workers cancels and joins them. */
		fleet_free(app);
		app->awaiting = 0;
		return;
	}
	cgtp_api_cancel(app->api);
	while (app->awaiting && waited < SHUTDOWN_WAIT_MS) {
		drain_api(app);
		thrd_sleep(&tick, NULL);
		waited += 20;
	}
}

/* An extra instance of the current provider, for work on the side. */
cgtp_provider *app_new_provider(struct app *app, const char *model)
{
	cgtp_provider_config pc;
	cgtp_provider *p = NULL;
	char name[32];
	char reason[512];
	const char *bare = app_split_model(app, model, name, sizeof name);
	struct provider_slot *slot = app_provider_slot(app, name, reason, sizeof reason);

	if (!slot || slot->iface != app->provider_iface)
		return NULL;
	app_provider_config(app, name, bare, &pc);
	if (slot->iface->create(&pc, &p) != CGTP_OK)
		return NULL;
	debug_apply(app, slot->iface, p);
	return p;
}

static int open_provider(struct app *app)
{
	char reason[512];
	struct provider_slot *slot = app_provider_slot(app, app->cfg.provider, reason,
	                                               sizeof reason);

	if (!slot) {
		fprintf(stderr, "cgtp: %s\n  search path: %s\n", reason,
		        cgtp_loader_search_path(app->loader));
		return -1;
	}
	app->provider_iface = slot->iface;
	app->provider = slot->provider;
	app->api = slot->api;
	return 0;
}

/*
 * The X11 selection module is optional: missing libraries or no display
 * only mean another clipboard backend is used.
 */
static const cgtp_clip_iface *open_clipboard_module(struct app *app)
{
	const char *display = getenv("DISPLAY");
	cgtp_module *module = NULL;
	int wanted = strcmp(app->cfg.clipboard, "x11") == 0 ||
	             (strcmp(app->cfg.clipboard, "auto") == 0 && display && *display);

	if (!wanted || strcmp(app->cfg.frontend, "tui") != 0)
		return NULL;
	if (cgtp_loader_open(app->loader, "clip_x11", CGTP_MODULE_CLIPBOARD, CGTP_CLIP_IFACE_VERSION,
	                     &module) != CGTP_OK)
		return NULL;
	return cgtp_module_iface(module);
}

static cgtp_err open_tools(struct app *app)
{
	cgtp_tools_options o = { 0 };

	o.mcp_brave = app->cfg.mcp_brave;
	o.mcp_require_sandbox = app->cfg.mcp_require_sandbox;
	o.brave_api_key = app->cfg.brave_api_key;
	o.npx_path = app->cfg.npx_path;
	o.brave_package = app->cfg.mcp_brave_package;
	o.brave_tools = app->cfg.mcp_brave_tools;
	o.interp_python = app->cfg.tool_interp_python;
	o.interp_perl = app->cfg.tool_interp_perl;
	o.shell = app->cfg.tool_shell;
	o.timeout_seconds = app->cfg.tool_timeout;
	o.keep_empty = 1;
	o.lazy_mcp = app->cfg.mcp_lazy;
	return cgtp_tools_new(&o, &app->tools);
}

static int listed(const char *list, const char *name, size_t len)
{
	while (list && *list) {
		size_t n;

		list += strspn(list, ", ");
		n = strcspn(list, ", ");
		if (n == len && strncmp(list, name, len) == 0)
			return 1;
		list += n;
	}
	return 0;
}

/* Loads one tool module and hands it the "<name>." settings. */
static int open_toolset(struct app *app, const char *name, size_t len, char *reason, size_t cap)
{
	const char *keys[64];
	const char *values[64];
	char module[64];
	char errbuf[256] = "";
	cgtp_toolset_env env;
	cgtp_module *mod = NULL;
	const cgtp_toolset_iface *iface;
	cgtp_tool_host *host = NULL;
	size_t i;
	cgtp_err err;

	if (len == 0 || len > 32 || app->ntoolsets >= MAX_TOOLSETS) {
		snprintf(reason, cap, "too many or invalid tool modules");
		return -1;
	}
	snprintf(module, sizeof module, "tools_%.*s", (int)len, name);
	err = cgtp_loader_open(app->loader, module, CGTP_MODULE_TOOLS, CGTP_TOOLSET_IFACE_VERSION, &mod);
	if (err != CGTP_OK) {
		snprintf(reason, cap, "cannot load tool module '%.*s': %s", (int)len, name,
		         cgtp_loader_last_error(app->loader));
		return -1;
	}
	iface = cgtp_module_iface(mod);
	memset(&env, 0, sizeof env);
	for (i = 0; i < app->cfg.extra_count && env.count < 64; i++) {
		const char *k = app->cfg.extra_keys[i];

		if (strncmp(k, name, len) == 0 && k[len] == '.') {
			keys[env.count] = k + len + 1;
			values[env.count++] = app->cfg.extra_values[i];
		}
	}
	env.keys = keys;
	env.values = values;
	env.launchers[0] = app->cfg.tool_interp_python;
	env.launchers[1] = app->cfg.tool_interp_perl;
	env.launchers[2] = app->cfg.tool_shell;
	env.timeout_seconds = app->cfg.tool_timeout;
	env.errbuf = errbuf;
	env.errcap = sizeof errbuf;
	err = iface->create(&env, &host);
	if (err != CGTP_OK) {
		snprintf(reason, cap, "tool module '%.*s': %s", (int)len, name,
		         errbuf[0] ? errbuf : cgtp_strerror(err));
		return -1;
	}
	err = cgtp_tools_add_host(app->tools, host);
	if (err != CGTP_OK) {
		iface->destroy(host);
		snprintf(reason, cap, "cannot add tool module '%.*s': %s", (int)len, name,
		         cgtp_strerror(err));
		return -1;
	}
	app->toolsets[app->ntoolsets] = iface;
	app->toolhosts[app->ntoolsets++] = host;
	return 0;
}

cgtp_tool_host *app_toolset(struct app *app, const char *name, const cgtp_toolset_iface **iface)
{
	size_t i;

	for (i = 0; i < app->ntoolsets; i++) {
		if (strcmp(app->toolsets[i]->name, name) == 0) {
			*iface = app->toolsets[i];
			return app->toolhosts[i];
		}
	}
	return NULL;
}

int app_open_toolset(struct app *app, const char *name, char *errbuf, size_t errcap)
{
	const cgtp_toolset_iface *iface;

	if (app_toolset(app, name, &iface))
		return 0;
	return open_toolset(app, name, strlen(name), errbuf, errcap);
}

static int open_toolsets(struct app *app)
{
	const char *list = app->cfg.tool_modules;
	size_t i;

	/* A setting for a module that is not loaded is almost always a typo. */
	for (i = 0; i < app->cfg.extra_count; i++) {
		const char *k = app->cfg.extra_keys[i];

		if (!cgtp_config_is_core_key(k) && !listed(list, k, (size_t)(strchr(k, '.') - k))) {
			fprintf(stderr, "cgtp: setting '%s' belongs to a module missing from tool_modules\n", k);
			return -1;
		}
	}
	while (list && *list) {
		char reason[512];
		size_t n;

		list += strspn(list, ", ");
		n = strcspn(list, ", ");
		if (n > 0 && open_toolset(app, list, n, reason, sizeof reason) != 0) {
			fprintf(stderr, "cgtp: %s\n", reason);
			return -1;
		}
		list += n;
	}
	return 0;
}

static void close_toolsets(struct app *app)
{
	while (app->ntoolsets > 0) {
		app->ntoolsets--;
		app->toolsets[app->ntoolsets]->destroy(app->toolhosts[app->ntoolsets]);
	}
}

void app_info(struct app *app, const char *text)
{
	info(app, text);
}

const char *app_model(const struct app *app)
{
	return active_model(app);
}

cgtp_err app_persist(struct app *app)
{
	return persist(app);
}

cgtp_err app_refresh_list(struct app *app)
{
	return refresh_list(app);
}

void app_show_conversation(struct app *app)
{
	show_conversation(app);
}

void app_update_status(struct app *app, const char *extra)
{
	update_status(app, extra);
}

void app_open_conversation(struct app *app, int64_t id)
{
	open_conversation(app, id);
}

void app_delete_conversation(struct app *app, int64_t id)
{
	delete_conversation(app, id);
}

static int app_run(cgtp_loader *loader, int argc, char **argv)
{
	struct app app;
	cgtp_module *tui_module = NULL;
	cgtp_tui_options options;
	cgtp_ui_event ev;
	const char *config_path = NULL;
	char errbuf[512];
	cgtp_err err;
	int rc = 1;
	int i;

	memset(&app, 0, sizeof app);
	app.loader = loader;
	app.saved_view_conv = -1;

	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
			usage(stdout);
			return 0;
		}
		if (strcmp(argv[i], "--version") == 0) {
			printf("cgtp %s\n", CGTP_VERSION);
			return 0;
		}
		if (strcmp(argv[i], "--noclobber") == 0) {
			app.noclobber = 1;
			continue;
		}
		if (strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
			config_path = argv[++i];
			continue;
		}
		fprintf(stderr, "cgtp: unknown argument '%s'\n\n", argv[i]);
		usage(stderr);
		return 2;
	}

	if (cgtp_config_defaults(&app.cfg) != CGTP_OK) {
		fprintf(stderr, "cgtp: out of memory\n");
		return 1;
	}
	errbuf[0] = '\0';
	err = cgtp_config_load(&app.cfg, config_path, errbuf, sizeof errbuf);
	if (err == CGTP_OK)
		err = cgtp_config_apply_env(&app.cfg, errbuf, sizeof errbuf);
	if (err == CGTP_OK)
		err = cgtp_config_apply_policy(&app.cfg);
	if (err == CGTP_OK) {
		size_t rejected = 0;

		/* A missing catalog only means English. */
		if (cgtp_i18n_set_language(app.cfg.language, &rejected) == CGTP_OK && rejected > 0)
			fprintf(stderr, "cgtp: ignored %zu unsafe translations\n", rejected);
	}
	if (err != CGTP_OK) {
		fprintf(stderr, "cgtp: configuration error: %s\n", errbuf[0] ? errbuf : cgtp_strerror(err));
		goto out;
	}

	app.config_path = config_path;
	if (features_init(&app, errbuf, sizeof errbuf) != 0 ||
	    debug_init(&app, errbuf, sizeof errbuf) != 0) {
		fprintf(stderr, "cgtp: configuration error: %s\n", errbuf);
		goto out;
	}

	if (open_provider(&app) != 0)
		goto out;
	err = open_tools(&app);
	if (err != CGTP_OK) {
		fprintf(stderr, "cgtp: cannot set up tools: %s\n", cgtp_strerror(err));
		goto out;
	}
	if (app.tools && grant_init(&app) != CGTP_OK) {
		fprintf(stderr, "cgtp: cannot set up %% files\n");
		goto out;
	}
	/* Added before the modules, so none of them can take these names. */
	if (app.cfg.session_tools && app.tools) {
		/* Without a provider the session has no subtask tool. */
		err = cgtp_session_new(app.provider_iface,
		                       app.cfg.allow_subtasks ? app.provider : NULL, &app.session);
		if (err == CGTP_OK)
			err = cgtp_tools_add_host(app.tools, cgtp_session_host(app.session));
		if (err != CGTP_OK) {
			fprintf(stderr, "cgtp: cannot set up session tools: %s\n", cgtp_strerror(err));
			goto out;
		}
		if (cgtp_config_extra(&app.cfg, "pins.duck_model")) {
			app.duck = app_new_provider(&app, cgtp_config_extra(&app.cfg, "pins.duck_model"));
			cgtp_session_set_duck(app.session, app.duck);
		}
	}
	/* The agents load their providers once the tools exist. */
	if (helpers_init(&app) != CGTP_OK) {
		fprintf(stderr, "cgtp: cannot set up sub-agents\n");
		goto out;
	}
	if (open_toolsets(&app) != 0)
		goto out;
	cgtp_api_set_tools(app.api, cgtp_tools_host(app.tools));

	err = cgtp_loader_open(loader, strcmp(app.cfg.frontend, "x11") == 0 ? "tui_x11" :
	                       strcmp(app.cfg.frontend, "web") == 0 ? "tui_web" : "tui",
	                       CGTP_MODULE_TUI, CGTP_TUI_IFACE_VERSION, &tui_module);
	if (err != CGTP_OK) {
		fprintf(stderr, "cgtp: cannot load the terminal UI: %s\n", cgtp_loader_last_error(loader));
		goto out;
	}
	app.ui = cgtp_module_iface(tui_module);
	options.theme = app.cfg.theme;
	options.show_sidebar = app.cfg.sidebar;
	options.clipboard = app.cfg.clipboard;
	options.x11_clipboard = open_clipboard_module(&app);
	options.mouse = app.cfg.mouse;
	options.web_port = app.cfg.web_port;
	options.selection = app.cfg.selection;
	err = app.ui->open(&options, &app.tui);
	if (err != CGTP_OK) {
		fprintf(stderr, "cgtp: cannot start the terminal UI: %s\n", cgtp_strerror(err));
		goto out;
	}

	app.conv = NULL;
	if (app.cfg.database == NULL || *app.cfg.database != '\0') {
		char path[1024];

		errbuf[0] = '\0';
		if (cgtp_config_database_path(&app.cfg, path, sizeof path) == CGTP_OK &&
		    cgtp_storage_open(path, &app.store, errbuf, sizeof errbuf) == CGTP_OK) {
			cgtp_conv_summary *list = NULL;
			size_t count = 0;
			long last = setting_number(&app, "ui.last_conversation", 0);

			/* Reopen the chat that was open last, else the newest one. */
			if (last <= 0 || cgtp_storage_load(app.store, last, &app.conv) != CGTP_OK) {
				if (cgtp_storage_list(app.store, &list, &count) == CGTP_OK && count > 0)
					cgtp_storage_load(app.store, list[0].id, &app.conv);
				cgtp_storage_free_list(list, count);
			}
		} else {
			app.store = NULL;
		}
	}
	detach(&app, app.conv);
	restore_catalog(&app);
	if (!app.conv)
		app.conv = cgtp_conversation_new(app.cfg.model);
	if (!app.conv) {
		app.ui->close(app.tui);
		app.tui = NULL;
		fprintf(stderr, "cgtp: out of memory\n");
		goto out;
	}
	features_ui_setup(&app);
	enter_conversation(&app);
	refresh_list(&app);
	if (!app.store)
		notice(&app, "Conversations will not be saved: %s", errbuf[0] ? errbuf : "storage is disabled");
	if (!app.cfg.api_key && strcmp(app.cfg.provider, "anthropic") == 0)
		notice(&app, "%s", T("No API key found. Set the ANTHROPIC_API_KEY environment variable, then restart."));
	if (strcmp(app.cfg.provider, "anthropic") != 0 && strcmp(app.cfg.model, CGTP_DEFAULT_MODEL) == 0)
		notice(&app, "The model is still the Anthropic default. Set model= for this provider, "
		             "or use /model NAME.");

	while (!app.quit) {
		drain_session(&app);
		drain_api(&app);
		(void)fleet_poll(&app);
		helpers_poll(&app);
		if (app.summary_wanted && !app.awaiting) {
			app.summary_wanted = 0;
			start_summary(&app);
		}
		if (app.ui->poll(app.tui, app.awaiting ? POLL_BUSY_MS : POLL_IDLE_MS, &ev))
			handle_event(&app, &ev);
		else if (!app.awaiting && time(NULL) - app.draft_saved >= DRAFT_SAVE_SECONDS)
			save_draft(&app);
	}
	wait_for_request(&app);
	rc = 0;

out:
	if (app.tui)
		app.ui->close(app.tui);
	fleet_free(&app);
	app_providers_free(&app);
	helpers_free(&app);
	cgtp_tools_free(app.tools);
	grant_free(&app);
	cgtp_session_free(app.session);
	cgtp_buf_free(&app.summary_text);
	close_toolsets(&app);
	features_free(&app);
	debug_free(&app);
	free(app.context);
	if (app.duck)
		app.provider_iface->destroy(app.duck);
	app_providers_destroy(&app);
	free(app.prompt);
	free(app.maybe_prompt);
	free(app.known_models);
	cgtp_message_free(app.pending);
	cgtp_conversation_free(app.conv);
	cgtp_storage_close(app.store);
	cgtp_config_free(&app.cfg);
	cgtp_i18n_unload();
	return rc;
}

static const cgtp_app_iface app_iface = { app_run };

static const cgtp_module_info app_module = {
	CGTP_MODULE_ABI_VERSION,
	CGTP_MODULE_APP,
	"app",
	CGTP_APP_IFACE_VERSION,
	NULL,
	NULL,
	&app_iface
};

CGTP_MODULE_ENTRY(&app_module)
