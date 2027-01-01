/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * State shared by the parts of the application module. Everything here is
 * used on the UI thread only.
 */
#ifndef CGTP_APP_INTERNAL_H
#define CGTP_APP_INTERNAL_H

#include <stdarg.h>
#include <time.h>

#include "api.h"
#include "config.h"
#include "conversation.h"
#include "provider.h"
#include "session.h"
#include "storage.h"
#include "toolhost.h"
#include "tools.h"
#include "tui.h"
#include "usage.h"

#define MAX_TOOLSETS 16
#define MAX_CONFIRM 1024
#define MAX_PROVIDERS 4

struct grants;
struct helpers;

struct provider_slot {
	char name[32];
	const cgtp_provider_iface *iface;
	cgtp_provider *provider;
	cgtp_api *api;
};

struct activity;
struct debugger;
struct fleet;

struct app {
	cgtp_loader *loader;
	cgtp_config cfg;

	const cgtp_tui_iface *ui;
	cgtp_tui *tui;

	/* The current provider; all of them are in `slots`. */
	const cgtp_provider_iface *provider_iface;
	cgtp_provider *provider;
	cgtp_provider *duck; /* reviews removals of user pins, may be NULL */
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

	cgtp_budget budget;
	double budget_extra;   /* added by /budget extend for this session */
	double session_cost;
	double unattended; /* spent since the user last did something */
	int spend_warned;
	long session_in, session_out;
	struct activity *activity;
	/* Chats a selector picked, deleted once the user types /confirm. */
	int64_t confirm[MAX_CONFIRM];
	size_t nconfirm;

	/* /ide: a per project database and the development tools. */
	int ide;
	cgtp_storage *project;
	char project_root[4096];
	char ide_model[128]; /* the project's model, "" for none */
	struct fleet *fleet;

	const char *config_path; /* from --config, NULL for the default */
	struct debugger *debug;  /* NULL when a policy forbids debugging */

	struct provider_slot slots[MAX_PROVIDERS];
	size_t nslots;
	struct grants *grants; /* files marked with % */
	struct helpers *helpers; /* sub-agents, NULL when off */
	char *prompt;          /* system prompt of the last request */
	char *known_models;    /* one per line, as the server listed them */
	char *maybe_prompt;    /* an unknown command awaiting yes or no */
	char roster[512];      /* the agents as last shown */
	char request_model[128]; /* a chore running on another model, or "" */
	int noclobber;         /* stored chats are never written */
	int forking;           /* the running summary seeds a new chat */
	int compacting;        /* the running summary precedes a request */
};

/* app.c */
void app_notice(struct app *app, const char *fmt, ...);
void app_info(struct app *app, const char *text);
const char *app_model(const struct app *app);
cgtp_err app_persist(struct app *app);
cgtp_err app_refresh_list(struct app *app);
void app_show_conversation(struct app *app);
void app_update_status(struct app *app, const char *extra);
void app_open_conversation(struct app *app, int64_t id);
void app_delete_conversation(struct app *app, int64_t id);
cgtp_tool_host *app_toolset(struct app *app, const char *name, const cgtp_toolset_iface **iface);
int app_open_toolset(struct app *app, const char *name, char *errbuf, size_t errcap);
cgtp_provider *app_new_provider(struct app *app, const char *model);

/* providers.c */
/* The model part of "provider:model"; `provider` receives the other. */
const char *app_split_model(const struct app *app, const char *spec, char *provider, size_t cap);
void app_provider_config(const struct app *app, const char *provider, const char *model,
                         cgtp_provider_config *pc);
int app_provider_ready(const struct app *app, const char *provider);
struct provider_slot *app_provider_slot(struct app *app, const char *name, char *reason,
                                        size_t cap);
cgtp_err app_select_model(struct app *app, const char *spec);
/* Stops every worker; providers stay until app_providers_destroy(). */
void app_providers_free(struct app *app);
void app_providers_destroy(struct app *app);
void app_cheapest_model(const struct app *app, char *out, size_t cap);
void app_show_models(struct app *app);
void app_remember_models(struct app *app, const char *names);

/* prompt.c */
long app_preferred_tokens(const struct app *app);
const char *app_system_prompt(struct app *app, long tokens);

/* grant.c */
cgtp_err grant_init(struct app *app);
void grant_free(struct app *app);
int grant_expand(struct app *app, cgtp_message *msg);

/* helpers.c */
cgtp_err helpers_init(struct app *app);
void helpers_free(struct app *app);
void helpers_set_model(struct app *app, const char *spec);
void helpers_stop(struct app *app);
void helpers_poll(struct app *app);
void helpers_duck(struct app *app, const char *arg);
void helpers_command(struct app *app, const char *arg);

/* features.c */
int features_init(struct app *app, char *errbuf, size_t errcap);
void features_free(struct app *app);
/* Non-zero when `cmd` was one of the commands implemented here. */
int features_command(struct app *app, const char *cmd, const char *arg);
/* The command a mistyped one was probably meant to be, or NULL. */
const char *features_suggest(const char *cmd);
/* Limits for the next request; zero when a budget forbids it. */
int features_allow_request(struct app *app);
/* Pins to put in front of a request; `*out` empty when there are none. */
cgtp_err features_pin_preamble(struct app *app, cgtp_buf *out);
/* Fills the model side text of a new message; zero keeps it from being sent. */
int features_expand(struct app *app, cgtp_message *msg);
void features_tool_event(struct app *app, const char *call);
void features_usage(struct app *app, const cgtp_provider_result *res);
void features_session_action(struct app *app, cgtp_session_action *action);
void features_paste(struct app *app, const char *text);
/* Restores what /ide changed and applies project settings. */
void features_apply_settings(struct app *app);
void features_spend_warning(struct app *app);
void features_attended(struct app *app);
int features_price(const struct app *app, const char *model, cgtp_price *price);
void features_ui_setup(struct app *app);
void features_ui_models(struct app *app);
void features_account(struct app *app, const char *model, const cgtp_tokens *t);

/* debugcmd.c */
int debug_init(struct app *app, char *errbuf, size_t errcap);
void debug_free(struct app *app);
/* Hands the overrides to a provider instance; does nothing when forbidden. */
void debug_apply(struct app *app, const cgtp_provider_iface *iface, cgtp_provider *provider);
void debug_command(struct app *app, const char *arg);
void debug_after_reply(struct app *app, const cgtp_provider_result *res);

/* fleet.c */
void fleet_command(struct app *app, const char *arg);
/* Drains workers; non-zero while a fleet is running. */
int fleet_poll(struct app *app);
/* Non-zero when the approval answer belonged to a fleet plan. */
int fleet_approval(struct app *app, int allow);
/* Non-zero when the event belonged to the fleet planner. */
int fleet_planner_event(struct app *app, const cgtp_api_event *ev);
void fleet_free(struct app *app);

#endif /* CGTP_APP_INTERNAL_H */
