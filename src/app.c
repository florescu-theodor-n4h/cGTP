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

#include "api.h"
#include "build_config.h"
#include "config.h"
#include "conversation.h"
#include "export.h"
#include "provider.h"
#include "storage.h"
#include "tools.h"
#include "session.h"
#include "i18n.h"
#include "tui.h"

#define POLL_IDLE_MS 100
#define POLL_BUSY_MS 30
#define SHUTDOWN_WAIT_MS 5000
#define DRAFT_SAVE_SECONDS 2
#define MAX_TOOLSETS 8
#define SUMMARY_HINT_TOKENS 100000

struct app {
	cgtp_loader *loader;
	cgtp_config cfg;

	const cgtp_tui_iface *ui;
	cgtp_tui *tui;

	cgtp_module *provider_module;
	const cgtp_provider_iface *provider_iface;
	cgtp_provider *provider;
	cgtp_api *api;
	cgtp_tools *tools;
	const cgtp_toolset_iface *toolsets[MAX_TOOLSETS];
	cgtp_tool_host *toolhosts[MAX_TOOLSETS];
	size_t ntoolsets;
	char *context; /* pinned blocks sent instead of the history, or NULL */

	cgtp_conversation *conv;
	cgtp_storage *store;   /* NULL when persistence is unavailable */
	cgtp_message *pending; /* assistant reply being streamed */
	int awaiting;          /* a request is in flight until its terminal event */
	unsigned generation;
	int quit;
	int interrupted; /* the last reply was cut off and can be resumed */
	cgtp_session *session;     /* NULL when session tools are off */
	int summarizing;           /* the running request writes a summary */
	size_t summary_upto;       /* messages the running summary covers */
	cgtp_buf summary_text;
	int summary_wanted;        /* the model asked for one; made when idle */
	int thinking_open;         /* the last UI message is thinking text */
	time_t draft_saved;
	cgtp_ui_view saved_view;
	int64_t saved_view_conv; /* -1 before the first save */
};

static void usage(FILE *out)
{
	fputs("Usage: cgtp [--config FILE] [--help] [--version]\n"
	      "\n"
	      "A minimal terminal chat client for the Claude API.\n"
	      "\n"
	      "  --config FILE   read settings from FILE (default: $CGTP_CONFIG or ~/.cgtp.conf)\n"
	      "  --help          show this help\n"
	      "  --version       show the version\n"
	      "\n"
	      "The API key is read from the ANTHROPIC_API_KEY environment variable.\n",
	      out);
}

/* ------------------------------------------------------------------ */
/* UI helpers                                                         */
/* ------------------------------------------------------------------ */

static void notice(struct app *app, const char *fmt, ...)
{
	char buf[1024];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	app->ui->set_notice(app->tui, buf);
}

/* The model of the open chat, falling back to the configured default. */
static const char *active_model(const struct app *app)
{
	/* A locked policy wins over models stored with older chats. */
	if (app->cfg.policy_lock_model)
		return app->cfg.model;
	return app->conv && app->conv->model && *app->conv->model ? app->conv->model : app->cfg.model;
}

static void update_status(struct app *app, const char *extra)
{
	char buf[512];
	const char *model = active_model(app);

	if (extra && *extra)
		snprintf(buf, sizeof buf, "%s  |  %s  |  %s", model, app->conv->title, extra);
	else
		snprintf(buf, sizeof buf, "%s  |  %s", model, app->conv->title);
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
	free(app->context);
	app->context = NULL;
	app->interrupted = 0;
	show_conversation(app);
	if (app->provider_iface->set_model(app->provider, active_model(app)) != CGTP_OK)
		notice(app, "Error: could not select the model of this chat");
	if (app->ui->set_draft(app->tui, app->conv->draft) != CGTP_OK)
		notice(app, "Error: could not restore the draft");
	restore_view(app);
}

/* ------------------------------------------------------------------ */
/* Requests                                                           */
/* ------------------------------------------------------------------ */

/*
 * With pinned blocks, the request carries only them and the last message
 * instead of the whole history. The stored conversation is unaffected.
 */
static char *compose_context(const char *context, const cgtp_message *last)
{
	static const char head[] = "Context I selected from our conversation:\n<context>\n";
	static const char tail[] = "\n</context>\n\n";
	size_t size = sizeof head + sizeof tail + strlen(context) + last->len;
	char *out = malloc(size);

	if (out)
		snprintf(out, size, "%s%s%s%s", head, context, tail, last->text);
	return out;
}

static void start_request(struct app *app, int resume)
{
	cgtp_chat_message *msgs;
	char *composed = NULL;
	size_t i;
	size_t count = 0;
	cgtp_err err;

	if (app->conv->count == 0)
		return;
	msgs = calloc(app->conv->count, sizeof *msgs);
	if (app->context && !resume)
		composed = compose_context(app->context, cgtp_conversation_last(app->conv));
	if (!msgs || (app->context && !composed)) {
		free(msgs);
		free(composed);
		notice(app, "Error: out of memory");
		return;
	}
	if (composed) {
		msgs[0].role = "user";
		msgs[0].text = composed;
		msgs[0].len = strlen(composed);
		count = 1;
	} else {
		size_t first = 0;

		/* Summarised messages are replaced by their summary. */
		if (*app->conv->summary && app->conv->summary_upto < app->conv->count) {
			composed = malloc(strlen(app->conv->summary) + 64);
			if (!composed) {
				free(msgs);
				notice(app, "Error: out of memory");
				return;
			}
			sprintf(composed, "Summary of our earlier conversation:\n\n%s", app->conv->summary);
			msgs[0].role = "user";
			msgs[0].text = composed;
			msgs[0].len = strlen(composed);
			count = 1;
			first = app->conv->summary_upto;
		}
		for (i = first; i < app->conv->count; i++) {
			/* Deletions can leave a reply first, which the API may reject. */
			if (count == 0 && app->conv->messages[i]->role != CGTP_ROLE_USER)
				continue;
			msgs[count].role = cgtp_role_name(app->conv->messages[i]->role);
			msgs[count].text = app->conv->messages[i]->text;
			msgs[count].len = app->conv->messages[i]->len;
			count++;
		}
		/* A resumed reply is sent as the start of the assistant turn; the API
		 * rejects trailing whitespace there. */
		while (resume && count > 0 && msgs[count - 1].len > 0 &&
		       strchr(" \t\r\n", msgs[count - 1].text[msgs[count - 1].len - 1]))
			msgs[count - 1].len--;
	}
	err = cgtp_api_submit(app->api, msgs, count, NULL, &app->generation);
	free(msgs);
	free(composed);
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

static void on_summary_done(struct app *app, const cgtp_api_event *ev)
{
	const cgtp_provider_result *res = &ev->result;

	app->summarizing = 0;
	app->awaiting = 0;
	app->ui->set_busy(app->tui, 0);
	cgtp_api_set_tools(app->api, cgtp_tools_host(app->tools));
	if (ev->type != CGTP_API_EV_DONE || app->summary_text.len == 0) {
		notice(app, "The summary could not be made: %s",
		       res->message[0] ? res->message : "no text came back");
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
	if (app->summary_wanted) {
		app->summary_wanted = 0;
		start_summary(app);
	}
}

/* Asks the model for a summary of everything not yet summarised. */
static void start_summary(struct app *app)
{
	static const char ask[] =
		"Write a summary of our conversation so far that lets us continue it without the "
		"original messages: the goal, decisions, facts, code that matters (verbatim if short), "
		"and open questions. Only the summary, no preamble.";
	cgtp_chat_message *msgs;
	size_t count = 0;
	size_t i;
	cgtp_err err;

	if (app->awaiting) {
		app->summary_wanted = 1;
		return;
	}
	if (app->conv->count < 2 || app->conv->count - app->conv->summary_upto < 2) {
		notice(app, "%s", T("There is not enough new conversation to summarise."));
		return;
	}
	msgs = calloc(app->conv->count + 2, sizeof *msgs);
	if (!msgs) {
		notice(app, "Error: out of memory");
		return;
	}
	if (*app->conv->summary) {
		msgs[count].role = "user";
		msgs[count].text = app->conv->summary;
		msgs[count++].len = strlen(app->conv->summary);
	}
	for (i = app->conv->summary_upto; i < app->conv->count; i++) {
		if (count == 0 && app->conv->messages[i]->role != CGTP_ROLE_USER)
			continue;
		msgs[count].role = cgtp_role_name(app->conv->messages[i]->role);
		msgs[count].text = app->conv->messages[i]->text;
		msgs[count++].len = app->conv->messages[i]->len;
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
		return;
	}
	cgtp_buf_init(&app->summary_text);
	app->summarizing = 1;
	app->summary_upto = app->conv->count;
	app->awaiting = 1;
	app->ui->set_busy(app->tui, 1);
	update_status(app, "summarising");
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
		if (ev->generation == app->generation) {
			switch (ev->type) {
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
				if (app->ui->ask_approval(app->tui, "The model wants to run this code. Allow it?",
				                          ev->text ? ev->text : "") != CGTP_OK)
					cgtp_api_answer(app->api, 0);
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

static void cmd_help(struct app *app)
{
	info(app,
	     "**Commands**\n\n"
	     "- `/new` start a new conversation\n"
	     "- `/clear` remove all messages of this conversation\n"
	     "- `/title text` rename this conversation\n"
	     "- `/delete` delete this conversation\n"
	     "- `/retry` send the last message again after an error\n"
	     "- `/model [name]` show or change the model\n"
	     "- `/quit` leave\n\n"
	     "**Keys**\n\n"
	     "- `Enter` send, `Alt+Enter` or `Ctrl+J` new line\n"
	     "- `Esc` stop generating, or switch to normal mode (`j` `k` `g` `G` scroll, `y` copy code, `i` back)\n"
	     "- `Ctrl+N` new conversation, `Ctrl+B` conversation list, `Ctrl+L` redraw, `PgUp`/`PgDn` scroll\n"
	     "- `Ctrl+Y` copy the last code block, `Ctrl+C` stop or quit");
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

	if (strcmp(cmd, "/help") == 0) {
		cmd_help(app);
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
	} else if (strcmp(cmd, "/delete") == 0) {
		if (!app->store)
			notice(app, "Conversations are not being saved, nothing to delete.");
		else
			delete_conversation(app, app->conv->id);
	} else if (strcmp(cmd, "/model") == 0) {
		if (!*arg) {
			notice(app, "Current model: %s", active_model(app));
		} else if (app->cfg.policy_lock_model) {
			notice(app, "The model is fixed by the policy of this installation.");
		} else if (app->provider_iface->set_model(app->provider, arg) == CGTP_OK &&
		           cgtp_conversation_set_model(app->conv, arg) == CGTP_OK) {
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

static void handle_submit(struct app *app, const char *text, const char *context)
{
	cgtp_err err;

	if (text[0] == '/' && text[1] != '\0' && text[1] != ' ') {
		if (app->awaiting)
			notice(app, "%s", T("Wait for the reply to finish, or press Esc to stop it."));
		else
			handle_command(app, text);
		return;
	}
	if (app->awaiting) {
		notice(app, "%s", T("Wait for the reply to finish, or press Esc to stop it."));
		return;
	}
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
		notice(app, "Error: could not add the message: %s", cgtp_strerror(err));
		return;
	}
	persist(app);
	refresh_list(app);
	start_request(app, 0);
}

static void handle_event(struct app *app, const cgtp_ui_event *ev)
{
	switch (ev->type) {
	case CGTP_UI_EV_SUBMIT:
		handle_submit(app, ev->text, ev->context);
		break;
	case CGTP_UI_EV_EDIT_BLOCK:
		if (app->awaiting)
			notice(app, "%s", T("Wait for the reply to finish, or press Esc to stop it."));
		else
			edit_block(app, ev);
		break;
	case CGTP_UI_EV_APPROVAL:
		cgtp_api_answer(app->api, ev->id != 0);
		break;
	case CGTP_UI_EV_SUSPEND:
		save_draft(app);
		app->ui->suspend(app->tui);
		break;
	case CGTP_UI_EV_SAVE:
		save_file(app, ev->text, ev->context, ev->id != 0);
		break;
	case CGTP_UI_EV_CANCEL:
		if (app->awaiting)
			cgtp_api_cancel(app->api);
		break;
	case CGTP_UI_EV_QUIT:
		save_draft(app);
		app->quit = 1;
		break;
	case CGTP_UI_EV_NEW:
		if (app->awaiting)
			notice(app, "%s", T("Wait for the reply to finish, or press Esc to stop it."));
		else if (new_conversation(app) != CGTP_OK)
			notice(app, "Error: could not create a conversation");
		break;
	case CGTP_UI_EV_SWITCH:
		if (app->awaiting)
			notice(app, "%s", T("Wait for the reply to finish, or press Esc to stop it."));
		else
			open_conversation(app, ev->id);
		break;
	case CGTP_UI_EV_DELETE:
		if (app->awaiting)
			notice(app, "%s", T("Wait for the reply to finish, or press Esc to stop it."));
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
	cgtp_api_cancel(app->api);
	while (app->awaiting && waited < SHUTDOWN_WAIT_MS) {
		drain_api(app);
		thrd_sleep(&tick, NULL);
		waited += 20;
	}
}

static int open_provider(struct app *app)
{
	cgtp_provider_config pc;
	char name[64];
	cgtp_err err;

	snprintf(name, sizeof name, "provider_%s", app->cfg.provider);
	err = cgtp_loader_open(app->loader, name, CGTP_MODULE_PROVIDER, CGTP_PROVIDER_IFACE_VERSION,
	                       &app->provider_module);
	if (err != CGTP_OK) {
		fprintf(stderr, "cgtp: cannot load provider '%s': %s\n  search path: %s\n", app->cfg.provider,
		        cgtp_loader_last_error(app->loader), cgtp_loader_search_path(app->loader));
		return -1;
	}
	app->provider_iface = cgtp_module_iface(app->provider_module);
	pc.api_key = app->cfg.api_key;
	pc.model = app->cfg.model;
	pc.max_tokens = app->cfg.max_tokens;
	pc.system_prompt = app->cfg.system_prompt;
	pc.base_url = app->cfg.base_url;
	pc.streaming = app->cfg.streaming;
	pc.thinking_budget = app->cfg.thinking_budget < app->cfg.max_tokens ? app->cfg.thinking_budget : 0;
	err = app->provider_iface->create(&pc, &app->provider);
	if (err != CGTP_OK) {
		fprintf(stderr, "cgtp: cannot initialise provider: %s\n",
		        err == CGTP_ERR_AUTH ? "the API key contains invalid characters" : cgtp_strerror(err));
		return -1;
	}
	err = cgtp_api_new(app->provider_iface, app->provider, &app->api);
	if (err != CGTP_OK) {
		fprintf(stderr, "cgtp: cannot start the request worker: %s\n", cgtp_strerror(err));
		return -1;
	}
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

	if (!wanted || strcmp(app->cfg.frontend, "x11") == 0)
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
	o.keep_empty = (app->cfg.tool_modules && *app->cfg.tool_modules) || app->cfg.session_tools;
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
static int open_toolset(struct app *app, const char *name, size_t len)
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
		fprintf(stderr, "cgtp: too many or invalid tool modules\n");
		return -1;
	}
	snprintf(module, sizeof module, "tools_%.*s", (int)len, name);
	err = cgtp_loader_open(app->loader, module, CGTP_MODULE_TOOLS, CGTP_TOOLSET_IFACE_VERSION, &mod);
	if (err != CGTP_OK) {
		fprintf(stderr, "cgtp: cannot load tool module '%.*s': %s\n", (int)len, name,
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
		fprintf(stderr, "cgtp: tool module '%.*s': %s\n", (int)len, name,
		        errbuf[0] ? errbuf : cgtp_strerror(err));
		return -1;
	}
	app->toolsets[app->ntoolsets] = iface;
	app->toolhosts[app->ntoolsets++] = host;
	err = cgtp_tools_add_host(app->tools, host);
	if (err != CGTP_OK) {
		fprintf(stderr, "cgtp: cannot add tool module '%.*s': %s\n", (int)len, name,
		        cgtp_strerror(err));
		return -1;
	}
	return 0;
}

static int open_toolsets(struct app *app)
{
	const char *list = app->cfg.tool_modules;
	size_t i;

	/* A setting for a module that is not loaded is almost always a typo. */
	for (i = 0; i < app->cfg.extra_count; i++) {
		const char *k = app->cfg.extra_keys[i];

		if (!listed(list, k, (size_t)(strchr(k, '.') - k))) {
			fprintf(stderr, "cgtp: setting '%s' belongs to a module missing from tool_modules\n", k);
			return -1;
		}
	}
	while (list && *list) {
		size_t n;

		list += strspn(list, ", ");
		n = strcspn(list, ", ");
		if (n > 0 && open_toolset(app, list, n) != 0)
			return -1;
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

	if (open_provider(&app) != 0)
		goto out;
	err = open_tools(&app);
	if (err != CGTP_OK) {
		fprintf(stderr, "cgtp: cannot set up tools: %s\n", cgtp_strerror(err));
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
	}
	if (open_toolsets(&app) != 0)
		goto out;
	cgtp_api_set_tools(app.api, cgtp_tools_host(app.tools));

	err = cgtp_loader_open(loader, strcmp(app.cfg.frontend, "x11") == 0 ? "tui_x11" : "tui",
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
	if (!app.conv)
		app.conv = cgtp_conversation_new(app.cfg.model);
	if (!app.conv) {
		app.ui->close(app.tui);
		app.tui = NULL;
		fprintf(stderr, "cgtp: out of memory\n");
		goto out;
	}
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
	cgtp_api_free(app.api);
	cgtp_tools_free(app.tools);
	cgtp_session_free(app.session);
	cgtp_buf_free(&app.summary_text);
	close_toolsets(&app);
	free(app.context);
	if (app.provider)
		app.provider_iface->destroy(app.provider);
	cgtp_message_free(app.pending);
	cgtp_conversation_free(app.conv);
	cgtp_storage_close(app.store);
	cgtp_config_free(&app.cfg);
	cgtp_i18n_unload();
	return rc;
}

static const cgtp_app_iface app_iface = { app_run };

static const cgtp_module_info app_info = {
	CGTP_MODULE_ABI_VERSION,
	CGTP_MODULE_APP,
	"app",
	CGTP_APP_IFACE_VERSION,
	NULL,
	NULL,
	&app_iface
};

CGTP_MODULE_ENTRY(&app_info)
