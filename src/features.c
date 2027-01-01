/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Commands and request shaping on top of the chat loop: game style
 * commands, costs and limits, activity, pins, inlined files, search and
 * /ide mode. UI thread only.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_internal.h"
#include "expand.h"
#include "i18n.h"
#include "match.h"
#include "project.h"

#define ACTIVITY_LEN 512
#define DETAIL_LEN 200
#define GREP_LIMIT 100
#define MEMORY_PASTES 16

enum kind { K_REQUEST, K_READ, K_WRITE, K_COMMAND, K_SEARCH, K_OTHER, K_COUNT };

static const char *const kind_names[K_COUNT] = {
	"API request", "read", "write", "command", "search", "tool"
};

struct entry {
	time_t when;
	enum kind kind;
	char detail[DETAIL_LEN];
};

struct activity {
	struct entry ring[ACTIVITY_LEN];
	size_t next;
	long counts[K_COUNT];
	/* The last pin change of the model, for /pin undo. */
	int undo_valid;
	int64_t undo_conv;
	int undo_project;
	char undo_name[CGTP_PIN_NAME_MAX];
	char *undo_text; /* NULL: the pin did not exist */
	int undo_by_user;
	int warned_price;
	/* Pastes when there is no database. */
	char *pastes[MEMORY_PASTES];
	size_t npastes;
};

static const struct {
	const char *name;
	const char *usage;
	const char *help;
} commands[] = {
	{ "/help", "/help [command]", "this list, or one command" },
	{ "/new", "/new", "start a new chat" },
	{ "/list", "/list", "numbered list of chats" },
	{ "/tp", "/tp N|pattern", "go to a chat" },
	{ "/delete", "/delete [@s|@a|@o|@e|N|pattern]",
	  "delete chats: @s this one, @a all, @o others, @e empty" },
	{ "/confirm", "/confirm", "carry out the listed deletion" },
	{ "/clear", "/clear", "remove the messages of this chat" },
	{ "/title", "/title text", "rename this chat" },
	{ "/find", "/find pattern", "highlight matches in this chat" },
	{ "/grep", "/grep pattern", "search every chat" },
	{ "/noh", "/noh", "stop highlighting" },
	{ "/retry", "/retry", "send the last message again" },
	{ "/continue", "/continue", "extend the last reply" },
	{ "/summarize", "/summarize", "replace old messages by a summary" },
	{ "/model", "/model [[provider:]name]", "show or change the model" },
	{ "/models", "/models", "models you can use" },
	{ "/agents", "/agents [stop NAME|steer NAME text|reset NAME text]",
	  "watch and direct sub-agents" },
	{ "/rubber-duck", "/rubber-duck question", "a second opinion from another model" },
	{ "/fork", "/fork [summary]", "continue in a copy of this chat, whole or summarised" },
	{ "/think", "/think on [N]|off", "extended thinking" },
	{ "/cost", "/cost", "tokens and approximate cost" },
	{ "/budget", "/budget [name value|extend N]", "spending and runaway limits" },
	{ "/stats", "/stats [pattern]", "what was used: requests, files, commands" },
	{ "/changes", "/changes", "files changed by tools" },
	{ "/diff", "/diff", "uncommitted changes" },
	{ "/pin", "/pin [@p] NAME text | @file | undo", "keep a note in every request" },
	{ "/pins", "/pins", "list pins" },
	{ "/unpin", "/unpin NAME|@a", "remove a pin" },
	{ "/save", "/save FILE", "export the chat" },
	{ "/ide", "/ide on|off", "development tools for this folder" },
	{ "/set", "/set [name value]", "project settings (/ide)" },
	{ "/fleet", "/fleet goal|status|stop", "parallel workers (/ide)" },
	{ "/debug", "/debug [last|header|body|unset|fix|save]",
	  "inspect and adjust API requests" },
	{ "/quit", "/quit", "leave" }
};

#define NCOMMANDS (sizeof commands / sizeof commands[0])

/* ------------------------------------------------------------------ */
/* Small helpers                                                      */
/* ------------------------------------------------------------------ */

static cgtp_err add(cgtp_buf *b, const char *s)
{
	return cgtp_buf_append_str(b, s);
}

static cgtp_err addf(cgtp_buf *b, const char *fmt, ...)
{
	char line[1024];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(line, sizeof line, fmt, ap);
	va_end(ap);
	return add(b, line);
}

static void show(struct app *app, cgtp_buf *b)
{
	if (b->len)
		app_info(app, b->data);
	cgtp_buf_free(b);
}

/* Words that may appear in titles and details are flattened for lists. */
static void one_line(char *dst, size_t cap, const char *src, size_t len)
{
	size_t n = len < cap - 1 ? len : cap - 1;
	size_t i;

	while (n > 0 && n < len && ((unsigned char)src[n] & 0xC0) == 0x80)
		n--;
	for (i = 0; i < n; i++)
		dst[i] = (unsigned char)src[i] < 0x20 || src[i] == 0x7F ? ' ' : src[i];
	dst[n] = '\0';
}

static time_t today(void)
{
	time_t now = time(NULL);
	struct tm *tm = localtime(&now);
	struct tm day;

	if (!tm)
		return now - now % 86400;
	day = *tm;
	day.tm_hour = 0;
	day.tm_min = 0;
	day.tm_sec = 0;
	day.tm_isdst = -1;
	return mktime(&day);
}

static const char *currency(const struct app *app)
{
	const char *c = cgtp_config_extra(&app->cfg, "price.currency");

	return c ? c : "USD";
}

int features_price(const struct app *app, const char *model, cgtp_price *price)
{
	char key[192];
	char provider[32];
	const char *value;

	snprintf(key, sizeof key, "price.%s", model);
	value = cgtp_config_extra(&app->cfg, key);
	if (!value) {
		snprintf(key, sizeof key, "price.%s",
		         app_split_model(app, model, provider, sizeof provider));
		value = cgtp_config_extra(&app->cfg, key);
	}
	return value && cgtp_price_parse(value, price) == CGTP_OK;
}

/* ------------------------------------------------------------------ */
/* Setup                                                              */
/* ------------------------------------------------------------------ */

static int config_budget(const cgtp_config *cfg, cgtp_budget *budget, char *errbuf, size_t errcap)
{
	size_t i;

	cgtp_budget_defaults(budget);
	for (i = 0; i < cfg->extra_count; i++) {
		if (strncmp(cfg->extra_keys[i], "budget.", 7) != 0)
			continue;
		if (cgtp_budget_set(budget, cfg->extra_keys[i] + 7, cfg->extra_values[i]) != CGTP_OK) {
			snprintf(errbuf, errcap, "invalid setting %s", cfg->extra_keys[i]);
			return -1;
		}
	}
	return 0;
}

int features_init(struct app *app, char *errbuf, size_t errcap)
{
	size_t i;

	for (i = 0; i < app->cfg.extra_count; i++) {
		const char *k = app->cfg.extra_keys[i];
		cgtp_price p;

		if (strncmp(k, "price.", 6) == 0 && strcmp(k, "price.currency") != 0 &&
		    cgtp_price_parse(app->cfg.extra_values[i], &p) != CGTP_OK) {
			snprintf(errbuf, errcap, "%s must be INPUT:OUTPUT[:CACHE_READ:CACHE_WRITE]", k);
			return -1;
		}
	}
	if (config_budget(&app->cfg, &app->budget, errbuf, errcap) != 0)
		return -1;
	app->activity = calloc(1, sizeof *app->activity);
	if (!app->activity) {
		snprintf(errbuf, errcap, "out of memory");
		return -1;
	}
	return 0;
}

void features_free(struct app *app)
{
	size_t i;

	if (app->activity) {
		for (i = 0; i < app->activity->npastes; i++)
			free(app->activity->pastes[i]);
		free(app->activity->undo_text);
		free(app->activity);
		app->activity = NULL;
	}
	cgtp_storage_close(app->project);
	app->project = NULL;
}

/* ------------------------------------------------------------------ */
/* Activity                                                           */
/* ------------------------------------------------------------------ */

static void record(struct app *app, enum kind kind, const char *detail)
{
	struct activity *a = app->activity;
	struct entry *e = &a->ring[a->next % ACTIVITY_LEN];

	e->when = time(NULL);
	e->kind = kind;
	one_line(e->detail, sizeof e->detail, detail, strlen(detail));
	a->next++;
	a->counts[kind]++;
}

void features_tool_event(struct app *app, const char *call)
{
	static const char *const fields[] = {
		"path", "file", "name", "command", "template", "program", "query", "pattern", "code"
	};
	const char *tab = strchr(call, '\t');
	cgtp_json *in = NULL;
	char name[96];
	char detail[DETAIL_LEN];
	const char *value = NULL;
	enum kind kind = K_OTHER;
	size_t i;

	if (!tab)
		return;
	one_line(name, sizeof name, call, (size_t)(tab - call));
	if (cgtp_json_parse(tab + 1, strlen(tab + 1), &in) == CGTP_OK) {
		for (i = 0; !value && i < sizeof fields / sizeof fields[0]; i++)
			value = cgtp_json_string(cgtp_json_get(in, fields[i]), NULL);
	}
	if (strstr(name, "write") || strstr(name, "commit") || strstr(name, "flash"))
		kind = K_WRITE;
	else if (strstr(name, "run") || strstr(name, "exec") || strstr(name, "screenshot") ||
	         strstr(name, "start") || strstr(name, "script"))
		kind = K_COMMAND;
	else if (strstr(name, "search") || strstr(name, "grep"))
		kind = K_SEARCH;
	else if (strstr(name, "read") || strstr(name, "list") || strstr(name, "view") ||
	         strstr(name, "outline") || strstr(name, "definition"))
		kind = K_READ;
	snprintf(detail, sizeof detail, "%s %.150s", name, value ? value : "");
	record(app, kind, detail);
	cgtp_json_free(in);
}

static void cmd_stats(struct app *app, const char *pattern)
{
	struct activity *a = app->activity;
	cgtp_match *m = NULL;
	cgtp_buf b;
	size_t have = a->next < ACTIVITY_LEN ? a->next : ACTIVITY_LEN;
	size_t shown = 0;
	size_t i;

	if (*pattern && cgtp_match_new(pattern, &m) != CGTP_OK) {
		app_notice(app, "Usage: /stats [pattern]   %s", CGTP_MATCH_HELP);
		return;
	}
	cgtp_buf_init(&b);
	addf(&b, "**This session**: %ld in / %ld out tokens", app->session_in, app->session_out);
	for (i = 0; i < K_COUNT; i++)
		addf(&b, ", %ld %s%s", a->counts[i], kind_names[i], a->counts[i] == 1 ? "" : "s");
	add(&b, "\n\n```\n");
	for (i = 0; i < have && shown < 40; i++) {
		const struct entry *e = &a->ring[(a->next - 1 - i) % ACTIVITY_LEN];
		char line[DETAIL_LEN + 48];
		char stamp[16] = "";
		struct tm *tm = localtime(&e->when);

		if (tm)
			strftime(stamp, sizeof stamp, "%H:%M:%S", tm);
		snprintf(line, sizeof line, "%s %-11s %s", stamp, kind_names[e->kind], e->detail);
		if (m && !cgtp_match_count(m, line, strlen(line)))
			continue;
		add(&b, line);
		add(&b, "\n");
		shown++;
	}
	add(&b, shown ? "```" : "(nothing yet)\n```");
	cgtp_match_free(m);
	app->ui->set_search(app->tui, *pattern ? pattern : NULL);
	show(app, &b);
}

/* Runs "/<module> args" and returns its reply, if that module is loaded. */
static int module_reply(struct app *app, const char *module, const char *args, cgtp_buf *out)
{
	const cgtp_toolset_iface *iface = NULL;
	cgtp_tool_host *host = app_toolset(app, module, &iface);

	if (!host || !iface->command)
		return 0;
	return iface->command(host, args, out) == CGTP_OK;
}

static void cmd_changes(struct app *app)
{
	struct activity *a = app->activity;
	size_t have = a->next < ACTIVITY_LEN ? a->next : ACTIVITY_LEN;
	cgtp_buf b;
	cgtp_buf git;
	size_t i;
	size_t k;
	size_t n = 0;

	cgtp_buf_init(&b);
	add(&b, "**Changed by tools this session**\n\n");
	for (i = 0; i < have; i++) {
		const struct entry *e = &a->ring[(a->next - 1 - i) % ACTIVITY_LEN];

		if (e->kind != K_WRITE)
			continue;
		for (k = 0; k < i; k++) {
			if (strcmp(a->ring[(a->next - 1 - k) % ACTIVITY_LEN].detail, e->detail) == 0)
				break;
		}
		if (k < i)
			continue;
		addf(&b, "- %s\n", e->detail);
		n++;
	}
	if (!n)
		add(&b, "- nothing\n");
	cgtp_buf_init(&git);
	if (module_reply(app, "git", "status", &git) || module_reply(app, "ide", "status", &git)) {
		add(&b, "\n**Working tree**\n\n");
		add(&b, git.data ? git.data : "");
	}
	cgtp_buf_free(&git);
	show(app, &b);
}

static void cmd_diff(struct app *app)
{
	cgtp_buf b;

	cgtp_buf_init(&b);
	if (module_reply(app, "git", "diff", &b) || module_reply(app, "ide", "diff", &b))
		show(app, &b);
	else
		app_notice(app, "%s", "No repository: enable /ide on, or the git tool module.");
}

/* ------------------------------------------------------------------ */
/* Cost and limits                                                    */
/* ------------------------------------------------------------------ */

static void usage_of(struct app *app, int64_t conv, time_t since, cgtp_usage_total *out)
{
	memset(out, 0, sizeof *out);
	if (app->store && cgtp_storage_usage_total(app->store, conv, since, out) != CGTP_OK)
		memset(out, 0, sizeof *out);
}

static void spent(struct app *app, double *conversation, double *day)
{
	cgtp_usage_total t;

	if (!app->store) {
		*conversation = app->session_cost;
		*day = app->session_cost;
		return;
	}
	*conversation = 0;
	if (app->conv->id != 0) {
		usage_of(app, app->conv->id, 0, &t);
		*conversation = t.cost;
	}
	usage_of(app, -1, today(), &t);
	*day = t.cost;
}

/* The limits with what /budget extend added. */
static cgtp_budget effective(const struct app *app)
{
	cgtp_budget b = app->budget;

	if (b.request > 0)
		b.request += app->budget_extra;
	if (b.conversation > 0)
		b.conversation += app->budget_extra;
	if (b.day > 0)
		b.day += app->budget_extra;
	return b;
}

static double lowest(double current, double limit, double used)
{
	double left = limit - used;

	if (limit <= 0)
		return current;
	if (left <= 0)
		left = 1e-9;
	return current <= 0 || left < current ? left : current;
}

/* Spending this much while the user is away deserves their attention. */
#define SPEND_WARNING 100.0

void features_spend_warning(struct app *app)
{
	char text[256];

	if (app->cfg.enterprise || app->spend_warned)
		return;
	app->spend_warned = 1;
	snprintf(text, sizeof text, "Warning: more than %.0f %s spent without any input from you. "
	         "Press Ctrl+C or type /cost to check.", SPEND_WARNING, currency(app));
	app->ui->alert(app->tui, 1, "alarm", text);
	app_info(app, text);
}

/* Any input shows someone is watching, and the count starts again. */
void features_attended(struct app *app)
{
	app->unattended = 0;
	app->spend_warned = 0;
}

int features_allow_request(struct app *app)
{
	cgtp_budget b = effective(app);
	cgtp_api_limits limits;
	double conversation;
	double day;
	const char *which = NULL;
	cgtp_budget_state state;

	memset(&limits, 0, sizeof limits);
	limits.tool_rounds = b.tool_rounds;
	limits.seconds = b.seconds;
	spent(app, &conversation, &day);
	state = cgtp_budget_check(&b, 0, conversation, day, &which);
	if (state == CGTP_BUDGET_STOP) {
		app_notice(app, "The %s spending limit is reached. /cost shows it; "
		                "/budget extend AMOUNT allows more.", which);
		return 0;
	}
	if (features_price(app, app_model(app), &limits.price)) {
		if (!app->cfg.enterprise && !app->spend_warned)
			limits.warn = lowest(0, SPEND_WARNING, app->unattended);
		limits.money = lowest(limits.money, b.request, 0);
		limits.money = lowest(limits.money, b.conversation, conversation);
		limits.money = lowest(limits.money, b.day, day);
	} else if ((b.request > 0 || b.conversation > 0 || b.day > 0) &&
	           !app->activity->warned_price) {
		app->activity->warned_price = 1;
		app_info(app, "Money limits are not enforced: there is no price.MODEL setting for "
		              "this model.");
	}
	if (state == CGTP_BUDGET_WARN) {
		char text[160];

		snprintf(text, sizeof text, "Warning: most of the %s spending limit is used (/cost).",
		         which);
		app_info(app, text);
	}
	cgtp_api_set_limits(app->api, &limits);
	return 1;
}

void features_account(struct app *app, const char *model, const cgtp_tokens *t)
{
	cgtp_price price;
	double cost = 0;
	char detail[DETAIL_LEN];

	if (t->input == 0 && t->output == 0)
		return;
	if (features_price(app, model, &price))
		cost = cgtp_price_cost(&price, t);
	app->session_cost += cost;
	app->unattended += cost;
	if (app->unattended >= SPEND_WARNING)
		features_spend_warning(app);
	app->session_in += t->input + t->cache_read + t->cache_write;
	app->session_out += t->output;
	snprintf(detail, sizeof detail, "%.64s: %ld in, %ld out, ~%.4f %s", model, t->input,
	         t->output, cost, currency(app));
	record(app, K_REQUEST, detail);
	if (app->store &&
	    cgtp_storage_usage_add(app->store, app->conv->id, time(NULL), model, t->input,
	                           t->output, t->cache_read, t->cache_write, cost) != CGTP_OK)
		app_notice(app, "Warning: the usage could not be recorded: %s",
		           cgtp_storage_errmsg(app->store));
}

void features_usage(struct app *app, const cgtp_provider_result *res)
{
	cgtp_provider_result side;
	cgtp_tokens t;

	cgtp_session_take_usage(app->session, &side);
	t.input = res->input_tokens + side.input_tokens;
	t.output = res->output_tokens + side.output_tokens;
	t.cache_read = res->cache_read_tokens + side.cache_read_tokens;
	t.cache_write = res->cache_write_tokens + side.cache_write_tokens;
	features_account(app, app_model(app), &t);
}

static void cost_row(struct app *app, cgtp_buf *b, const char *label, const cgtp_usage_total *t,
                     int priced)
{
	addf(b, "| %s | %ld | %ld | %ld | ", label, t->requests,
	     t->input + t->cache_read + t->cache_write, t->output);
	if (priced || t->cost > 0)
		addf(b, "~%.4f %s |\n", t->cost, currency(app));
	else
		add(b, "no price |\n");
}

static void limit_row(cgtp_buf *b, const char *name, double limit, double used)
{
	if (limit > 0)
		addf(b, "- %s: %.4f of %.4f used\n", name, used, limit);
	else
		addf(b, "- %s: no limit\n", name);
}

static void cmd_cost(struct app *app)
{
	cgtp_usage_total t;
	cgtp_budget limits = effective(app);
	cgtp_price price;
	int priced = features_price(app, app_model(app), &price);
	double conversation;
	double day;
	cgtp_buf b;

	cgtp_buf_init(&b);
	add(&b, "**Cost (approximate)**\n\n| Period | Requests | In | Out | Cost |\n"
	        "|---|---|---|---|---|\n");
	if (app->store) {
		if (app->conv->id != 0) {
			usage_of(app, app->conv->id, 0, &t);
			cost_row(app, &b, "this chat", &t, priced);
		}
		usage_of(app, -1, today(), &t);
		cost_row(app, &b, "today", &t, priced);
		usage_of(app, -1, 0, &t);
		cost_row(app, &b, "all time", &t, priced);
	}
	addf(&b, "\nThis session: %ld in, %ld out, ~%.4f %s.\n\n", app->session_in,
	     app->session_out, app->session_cost, currency(app));
	if (priced)
		addf(&b, "Price of %s per million tokens: in %.3f, out %.3f %s.\n\n", app_model(app),
		     price.input, price.output, currency(app));
	else
		addf(&b, "No price.%s setting: only tokens are counted.\n\n", app_model(app));
	spent(app, &conversation, &day);
	limit_row(&b, "per reply", limits.request, 0);
	limit_row(&b, "this chat", limits.conversation, conversation);
	limit_row(&b, "today", limits.day, day);
	addf(&b, "- tool rounds per reply: %d\n", limits.tool_rounds);
	if (limits.seconds)
		addf(&b, "- seconds per reply: %d\n", limits.seconds);
	show(app, &b);
}

static void cmd_budget(struct app *app, const char *arg)
{
	char key[32];
	const char *value;
	size_t n = strcspn(arg, " ");
	char *end;
	double amount;

	if (!*arg) {
		cmd_cost(app);
		return;
	}
	value = arg + n + strspn(arg + n, " ");
	snprintf(key, sizeof key, "%.*s", (int)(n < sizeof key - 1 ? n : sizeof key - 1), arg);
	if (strcmp(key, "extend") == 0) {
		amount = strtod(value, &end);
		if (end == value || *end || !(amount > 0 && amount < 1e9)) {
			app_notice(app, "%s", "Usage: /budget extend AMOUNT");
			return;
		}
		app->budget_extra += amount;
		app_notice(app, "Limits raised by %.2f %s for this session.", amount, currency(app));
		return;
	}
	if (cgtp_budget_set(&app->budget, key, value) != CGTP_OK)
		app_notice(app, "%s", "Usage: /budget request|conversation|day|tool_rounds|seconds|"
		                      "warn_percent VALUE, or /budget extend AMOUNT");
	else
		app_notice(app, "Limit %s set to %s.", key, value);
}

/* ------------------------------------------------------------------ */
/* Pins                                                               */
/* ------------------------------------------------------------------ */

/* Global and chat pins, plus the project's while /ide is on. */
static cgtp_err collect_pins(struct app *app, cgtp_pin **out, size_t *count)
{
	cgtp_pin *pins = NULL;
	cgtp_pin *project = NULL;
	cgtp_pin *all;
	size_t n = 0;
	size_t m = 0;
	cgtp_err err = CGTP_OK;

	*out = NULL;
	*count = 0;
	if (app->store)
		err = cgtp_storage_pin_list(app->store, app->conv->id, &pins, &n);
	if (err == CGTP_OK && app->project)
		err = cgtp_storage_pin_list(app->project, 0, &project, &m);
	if (err != CGTP_OK) {
		cgtp_storage_free_pins(pins, n);
		cgtp_storage_free_pins(project, m);
		return err;
	}
	all = calloc(n + m + 1, sizeof *all);
	if (!all) {
		cgtp_storage_free_pins(pins, n);
		cgtp_storage_free_pins(project, m);
		return CGTP_ERR_NOMEM;
	}
	if (n)
		memcpy(all, pins, n * sizeof *all);
	if (m)
		memcpy(all + n, project, m * sizeof *all);
	free(pins);
	free(project);
	*out = all;
	*count = n + m;
	return CGTP_OK;
}

cgtp_err features_pin_preamble(struct app *app, cgtp_buf *out)
{
	cgtp_pin *pins = NULL;
	cgtp_session_pin view[4 * CGTP_PIN_MAX];
	size_t n = 0;
	size_t i;
	cgtp_err err = collect_pins(app, &pins, &n);

	if (err != CGTP_OK)
		return err;
	if (n > 4 * CGTP_PIN_MAX)
		n = 4 * CGTP_PIN_MAX;
	if (n)
		err = add(out, "Pinned context, kept up to date in every request:");
	for (i = 0; i < n && err == CGTP_OK; i++) {
		err = addf(out, "\n\n<pin name=\"%s\">\n", pins[i].name);
		if (err == CGTP_OK)
			err = add(out, pins[i].text);
		if (err == CGTP_OK)
			err = add(out, "\n</pin>");
	}
	for (i = 0; i < n; i++) {
		view[i].name = pins[i].name;
		view[i].text = pins[i].text;
		view[i].by_user = pins[i].by_user;
		view[i].project = pins[i].project;
	}
	if (err == CGTP_OK)
		err = cgtp_session_set_pins(app->session, view, n);
	cgtp_storage_free_pins(pins, n);
	return err;
}

/* Where a pin goes: project pins live in the project database in /ide. */
static cgtp_storage *pin_store(struct app *app, int project, int64_t *conv)
{
	if (project) {
		*conv = 0;
		return app->project ? app->project : app->store;
	}
	if (app->conv->id == 0 && app_persist(app) != CGTP_OK)
		return NULL;
	*conv = app->conv->id;
	/* An unsaved empty chat has no id yet; its pins would be global. */
	return *conv ? app->store : NULL;
}

static char *pin_text_of(struct app *app, cgtp_storage *store, int64_t conv, const char *name,
                         int *by_user)
{
	cgtp_pin *pins = NULL;
	size_t n = 0;
	size_t i;
	char *text = NULL;

	(void)app;
	if (cgtp_storage_pin_list(store, conv, &pins, &n) != CGTP_OK)
		return NULL;
	for (i = 0; i < n; i++) {
		if (strcmp(pins[i].name, name) == 0 && pins[i].project == (conv == 0)) {
			text = pins[i].text;
			pins[i].text = NULL;
			*by_user = pins[i].by_user;
			break;
		}
	}
	cgtp_storage_free_pins(pins, n);
	return text;
}

void features_session_action(struct app *app, cgtp_session_action *a)
{
	struct activity *act = app->activity;
	cgtp_storage *store;
	int64_t conv = 0;
	char text[256];
	cgtp_err err;
	int set = a->kind == CGTP_SESSION_PIN_SET;

	store = pin_store(app, a->project, &conv);
	if (store) {
		free(act->undo_text);
		act->undo_by_user = 0;
		act->undo_text = pin_text_of(app, store, conv, a->name, &act->undo_by_user);
		act->undo_valid = 1;
		act->undo_conv = conv;
		act->undo_project = a->project;
		snprintf(act->undo_name, sizeof act->undo_name, "%s", a->name);
		err = set ? cgtp_storage_pin_set(store, conv, a->name, a->body, 0) :
		            cgtp_storage_pin_remove(store, conv, a->name);
		if (err == CGTP_OK)
			snprintf(text, sizeof text, "The assistant %s the pin **%s**. /pin undo reverts it.",
			         set ? "wrote" : "removed", a->name);
		else
			snprintf(text, sizeof text, "The pin %s could not be changed: %s", a->name,
			         err == CGTP_ERR_BUSY ? "too many pins" : cgtp_strerror(err));
		app_info(app, text);
	}
	free(a->body);
	a->body = NULL;
}

static void cmd_pins(struct app *app)
{
	cgtp_pin *pins = NULL;
	size_t n = 0;
	size_t i;
	cgtp_buf b;

	if (collect_pins(app, &pins, &n) != CGTP_OK) {
		app_notice(app, "%s", "Error: could not read the pins");
		return;
	}
	cgtp_buf_init(&b);
	add(&b, n ? "**Pins** (sent with every request)\n\n" :
	            "No pins. `/pin NAME text` or `/pin @file` adds one.");
	for (i = 0; i < n; i++) {
		char first[80];

		one_line(first, sizeof first, pins[i].text, strcspn(pins[i].text, "\n"));
		addf(&b, "- **%s** (%s%s, %zu bytes): %s\n", pins[i].name,
		     pins[i].by_user ? "yours" : "assistant", pins[i].project ? ", project" : "",
		     strlen(pins[i].text), first);
	}
	cgtp_storage_free_pins(pins, n);
	show(app, &b);
}

static void pin_undo(struct app *app)
{
	struct activity *a = app->activity;
	cgtp_storage *store = a->undo_project && app->project ? app->project : app->store;
	cgtp_err err;

	if (!a->undo_valid || !store) {
		app_notice(app, "%s", "Nothing to undo.");
		return;
	}
	err = a->undo_text ?
		cgtp_storage_pin_set(store, a->undo_conv, a->undo_name, a->undo_text, a->undo_by_user) :
		cgtp_storage_pin_remove(store, a->undo_conv, a->undo_name);
	a->undo_valid = 0;
	app_notice(app, err == CGTP_OK ? "Pin %s restored." : "Pin %s could not be restored.",
	           a->undo_name);
}

static cgtp_err paste_lookup(void *userdata, long long id, char **text, size_t *len)
{
	struct app *app = userdata;

	if (app->store)
		return cgtp_storage_paste_get(app->store, id, text, len);
	if (id < 1 || (size_t)id > app->activity->npastes)
		return CGTP_ERR_NOT_FOUND;
	*len = strlen(app->activity->pastes[id - 1]);
	*text = malloc(*len + 1);
	if (!*text)
		return CGTP_ERR_NOMEM;
	memcpy(*text, app->activity->pastes[id - 1], *len + 1);
	return CGTP_OK;
}

static cgtp_err expand_text(struct app *app, const char *text, cgtp_buf *out, cgtp_buf *report,
                            int *count)
{
	cgtp_expand_options o;

	o.roots = cgtp_config_extra(&app->cfg, "files.roots");
	o.paste = paste_lookup;
	o.userdata = app;
	return cgtp_expand(&o, text, strlen(text), out, report, count);
}

int features_expand(struct app *app, cgtp_message *msg)
{
	cgtp_buf out;
	cgtp_buf report;
	int count = 0;
	cgtp_err err;

	if (app->cfg.policy_restricted || !strchr(msg->text, '@'))
		return 1;
	cgtp_buf_init(&out);
	cgtp_buf_init(&report);
	err = expand_text(app, msg->text, &out, &report, &count);
	if (err != CGTP_OK) {
		app_notice(app, "Not sent. %s", report.data ? report.data : cgtp_strerror(err));
	} else if (count > 0) {
		free(msg->expanded);
		msg->expanded = cgtp_buf_steal(&out, NULL);
		cgtp_buf_reset(&out);
		add(&out, "Included in your message: ");
		add(&out, report.data ? report.data : "");
		app_info(app, out.data ? out.data : "");
		record(app, K_READ, report.data ? report.data : "@");
	}
	cgtp_buf_free(&out);
	cgtp_buf_free(&report);
	return err == CGTP_OK;
}

static void cmd_pin(struct app *app, const char *arg)
{
	char name[CGTP_PIN_NAME_MAX];
	const char *text;
	int project = 0;
	int64_t conv = 0;
	cgtp_storage *store;
	cgtp_buf file;
	cgtp_buf report;
	cgtp_err err;
	size_t n;

	if (!*arg) {
		cmd_pins(app);
		return;
	}
	if (strcmp(arg, "undo") == 0) {
		pin_undo(app);
		return;
	}
	if (strncmp(arg, "@p ", 3) == 0) {
		project = 1;
		arg += 3 + strspn(arg + 3, " ");
	}
	cgtp_buf_init(&file);
	cgtp_buf_init(&report);
	n = strcspn(arg, " \n");
	text = arg + n + strspn(arg + n, " \n");
	snprintf(name, sizeof name, "%.*s", (int)(n < sizeof name ? n : sizeof name - 1), arg);
	if (arg[0] == '@' && !*text) {
		int count = 0;

		if (app->cfg.policy_restricted ||
		    expand_text(app, arg, &file, &report, &count) != CGTP_OK || count != 1) {
			app_notice(app, "Cannot pin that file. %s", report.data ? report.data : "");
			goto out;
		}
		snprintf(name, sizeof name, "%.*s", (int)sizeof name - 1, arg + 1);
		text = strstr(file.data, "\n\n<");
		text = text ? text + 2 : file.data;
	}
	if (!*text || n >= sizeof name) {
		app_notice(app, "%s", "Usage: /pin [@p] NAME text, /pin @file, /pin undo");
		goto out;
	}
	store = pin_store(app, project, &conv);
	if (!store) {
		app_notice(app, "%s", "Pins need a saved chat: send a message first, or use /pin @p.");
		goto out;
	}
	err = cgtp_storage_pin_set(store, conv, name, text, 1);
	if (err == CGTP_OK)
		app_notice(app, "Pinned %s (%zu bytes, sent with every request).", name, strlen(text));
	else
		app_notice(app, "Could not pin: %s", err == CGTP_ERR_BUSY ? "too many pins" :
		           err == CGTP_ERR_INVALID ? "at most 16 KiB" : cgtp_storage_errmsg(store));
out:
	cgtp_buf_free(&file);
	cgtp_buf_free(&report);
}

static int unpin_one(struct app *app, const char *name)
{
	if (app->store && app->conv->id &&
	    cgtp_storage_pin_remove(app->store, app->conv->id, name) == CGTP_OK)
		return 1;
	if (app->project && cgtp_storage_pin_remove(app->project, 0, name) == CGTP_OK)
		return 1;
	return app->store && cgtp_storage_pin_remove(app->store, 0, name) == CGTP_OK;
}

static void cmd_unpin(struct app *app, const char *arg)
{
	if (!*arg) {
		app_notice(app, "%s", "Usage: /unpin NAME or /unpin @a (this chat)");
	} else if (strcmp(arg, "@a") == 0) {
		cgtp_pin *pins = NULL;
		size_t n = 0;
		size_t i;
		size_t removed = 0;

		if (app->store && app->conv->id &&
		    cgtp_storage_pin_list(app->store, app->conv->id, &pins, &n) == CGTP_OK) {
			for (i = 0; i < n; i++) {
				if (!pins[i].project &&
				    cgtp_storage_pin_remove(app->store, app->conv->id, pins[i].name) == CGTP_OK)
					removed++;
			}
		}
		cgtp_storage_free_pins(pins, n);
		app_notice(app, "Removed %zu pins of this chat.", removed);
	} else {
		app_notice(app, unpin_one(app, arg) ? "Unpinned %s." : "There is no pin %s.", arg);
	}
}

void features_paste(struct app *app, const char *text)
{
	struct activity *a = app->activity;
	size_t len = strlen(text);
	size_t lines = 1;
	int64_t id = 0;
	char token[64];
	const char *p;

	if (!cgtp_expand_is_text(text, len) || len > CGTP_EXPAND_FILE_MAX) {
		app_notice(app, "%s", "Paste refused: only text up to 256 KiB.");
		return;
	}
	if (app->store) {
		if (cgtp_storage_paste_add(app->store, text, len, &id) != CGTP_OK) {
			app_notice(app, "Could not keep the paste: %s", cgtp_storage_errmsg(app->store));
			return;
		}
	} else if (a->npastes < MEMORY_PASTES && (a->pastes[a->npastes] = malloc(len + 1)) != NULL) {
		memcpy(a->pastes[a->npastes], text, len + 1);
		id = (int64_t)++a->npastes;
	} else {
		app_notice(app, "%s", "Could not keep the paste.");
		return;
	}
	for (p = text; (p = strchr(p, '\n')) != NULL; p++)
		lines++;
	snprintf(token, sizeof token, "@paste:%lld.txt ", (long long)id);
	if (app->ui->insert_input(app->tui, token) != CGTP_OK)
		app_notice(app, "%s", "Error: out of memory");
	else
		app_notice(app, "Kept %zu lines as %s(sent in full with your message).", lines, token);
}

/* ------------------------------------------------------------------ */
/* Chats                                                              */
/* ------------------------------------------------------------------ */

static cgtp_err list_chats(struct app *app, cgtp_conv_summary **list, size_t *count)
{
	if (!app->store) {
		app_notice(app, "%s", "Chats are not being saved.");
		return CGTP_ERR_UNSUPPORTED;
	}
	return cgtp_storage_list(app->store, list, count);
}

static void cmd_list(struct app *app)
{
	cgtp_conv_summary *list = NULL;
	size_t n = 0;
	size_t i;
	cgtp_buf b;

	if (list_chats(app, &list, &n) != CGTP_OK)
		return;
	cgtp_buf_init(&b);
	add(&b, n ? "**Chats** (`/tp N` to open)\n\n" : "No saved chats.");
	for (i = 0; i < n; i++) {
		char title[120];

		one_line(title, sizeof title, list[i].title, strlen(list[i].title));
		addf(&b, "%zu. %s%s (%zu messages)\n", i + 1, list[i].id == app->conv->id ? "> " : "",
		     title, list[i].messages);
	}
	cgtp_storage_free_list(list, n);
	show(app, &b);
}

/* A selector: a number from /list, or a pattern on titles. */
static size_t select_chats(const cgtp_conv_summary *list, size_t n, const char *sel,
                           int64_t current, int64_t *ids, size_t cap)
{
	cgtp_match *m = NULL;
	char *end;
	unsigned long number = strtoul(sel, &end, 10);
	size_t found = 0;
	size_t i;

	if (end != sel && !*end) {
		if (number >= 1 && number <= n)
			ids[found++] = list[number - 1].id;
		return found;
	}
	if (sel[0] != '@' && cgtp_match_new(sel, &m) != CGTP_OK)
		return 0;
	for (i = 0; i < n && found < cap; i++) {
		int hit;

		if (m)
			hit = cgtp_match_count(m, list[i].title, strlen(list[i].title)) > 0;
		else if (strcmp(sel, "@a") == 0)
			hit = 1;
		else if (strcmp(sel, "@o") == 0)
			hit = list[i].id != current;
		else if (strcmp(sel, "@e") == 0)
			hit = list[i].messages == 0;
		else
			hit = 0;
		if (hit)
			ids[found++] = list[i].id;
	}
	cgtp_match_free(m);
	return found;
}

static void cmd_tp(struct app *app, const char *arg)
{
	cgtp_conv_summary *list = NULL;
	int64_t id;
	size_t n = 0;

	if (!*arg) {
		cmd_list(app);
		return;
	}
	if (list_chats(app, &list, &n) != CGTP_OK)
		return;
	if (select_chats(list, n, arg, app->conv->id, &id, 1) == 1)
		app_open_conversation(app, id);
	else
		app_notice(app, "No chat matches %s. /list shows them.", arg);
	cgtp_storage_free_list(list, n);
}

static void cmd_delete(struct app *app, const char *arg)
{
	cgtp_conv_summary *list = NULL;
	size_t n = 0;
	size_t i;
	size_t k;
	cgtp_buf b;

	if (!*arg || strcmp(arg, "@s") == 0) {
		if (!app->store)
			app_notice(app, "%s", "Conversations are not being saved, nothing to delete.");
		else
			app_delete_conversation(app, app->conv->id);
		return;
	}
	if (list_chats(app, &list, &n) != CGTP_OK)
		return;
	app->nconfirm = select_chats(list, n, arg, app->conv->id, app->confirm, MAX_CONFIRM);
	if (app->nconfirm == 0) {
		app_notice(app, "No chat matches %s. Try /delete @a, @o, @e, a number or part of a "
		                "title.", arg);
		cgtp_storage_free_list(list, n);
		return;
	}
	cgtp_buf_init(&b);
	addf(&b, "**Delete %zu chat%s?** Type `/confirm` to do it; anything else cancels.\n\n",
	     app->nconfirm, app->nconfirm == 1 ? "" : "s");
	for (i = 0, k = 0; i < n && k < 20; i++) {
		size_t j;

		for (j = 0; j < app->nconfirm && app->confirm[j] != list[i].id; j++)
			;
		if (j < app->nconfirm) {
			char title[120];

			one_line(title, sizeof title, list[i].title, strlen(list[i].title));
			addf(&b, "- %s\n", title);
			k++;
		}
	}
	if (app->nconfirm > 20)
		addf(&b, "- and %zu more\n", app->nconfirm - 20);
	cgtp_storage_free_list(list, n);
	show(app, &b);
}

static void cmd_confirm(struct app *app)
{
	size_t n = app->nconfirm;
	size_t i;

	if (!n) {
		app_notice(app, "%s", "There is nothing to confirm.");
		return;
	}
	app->nconfirm = 0;
	for (i = 0; i < n; i++)
		app_delete_conversation(app, app->confirm[i]);
	app_notice(app, "Deleted %zu chat%s.", n, n == 1 ? "" : "s");
}

static void cmd_grep(struct app *app, const char *pattern)
{
	cgtp_conv_summary *list = NULL;
	cgtp_match *m = NULL;
	size_t n = 0;
	size_t i;
	size_t hits = 0;
	cgtp_buf b;

	if (cgtp_match_new(pattern, &m) != CGTP_OK) {
		app_notice(app, "Usage: /grep pattern   %s", CGTP_MATCH_HELP);
		return;
	}
	if (list_chats(app, &list, &n) != CGTP_OK) {
		cgtp_match_free(m);
		return;
	}
	cgtp_buf_init(&b);
	for (i = 0; i < n && hits < GREP_LIMIT; i++) {
		cgtp_conversation *conv = NULL;
		size_t k;
		int titled = 0;

		if (cgtp_storage_load(app->store, list[i].id, &conv) != CGTP_OK)
			continue;
		for (k = 0; k < conv->count && hits < GREP_LIMIT; k++) {
			const cgtp_message *msg = conv->messages[k];
			size_t pos = 0;
			size_t start;
			size_t end;

			while (hits < GREP_LIMIT &&
			       cgtp_match_find(m, msg->text, msg->len, pos, &start, &end)) {
				size_t from = start;
				size_t to = end;
				char line[200];

				while (from > 0 && msg->text[from - 1] != '\n')
					from--;
				while (to < msg->len && msg->text[to] != '\n')
					to++;
				pos = to + 1;
				if (!titled) {
					char title[100];

					one_line(title, sizeof title, list[i].title, strlen(list[i].title));
					addf(&b, "\n**%zu. %s**\n\n", i + 1, title);
					titled = 1;
				}
				one_line(line, sizeof line, msg->text + from, to - from);
				addf(&b, "- %s: %s\n", msg->role == CGTP_ROLE_USER ? "You" : "AI", line);
				hits++;
			}
		}
		cgtp_conversation_free(conv);
	}
	if (!hits)
		addf(&b, "Nothing matches `%s`.", pattern);
	else if (hits == GREP_LIMIT)
		add(&b, "\nOnly the first 100 matching lines are shown.");
	cgtp_storage_free_list(list, n);
	cgtp_match_free(m);
	app->ui->set_search(app->tui, pattern);
	show(app, &b);
}

/* ------------------------------------------------------------------ */
/* /ide and project settings                                          */
/* ------------------------------------------------------------------ */

void features_apply_settings(struct app *app)
{
	cgtp_budget project;
	char errbuf[160];
	static const char *const keys[] = { "request", "conversation", "day", "tool_rounds",
	                                    "seconds" };
	char *value = NULL;
	size_t i;

	if (config_budget(&app->cfg, &app->budget, errbuf, sizeof errbuf) != 0)
		cgtp_budget_defaults(&app->budget);
	app->ide_model[0] = '\0';
	if (!app->project)
		return;
	cgtp_budget_defaults(&project);
	project.tool_rounds = 0;
	for (i = 0; i < sizeof keys / sizeof keys[0]; i++) {
		char key[64];

		snprintf(key, sizeof key, "config.budget.%s", keys[i]);
		if (cgtp_storage_get_setting(app->project, key, &value) == CGTP_OK) {
			(void)cgtp_budget_set(&project, keys[i], value);
			free(value);
		}
	}
	/* A project file may tighten limits, never loosen them. */
	cgtp_budget_tighten(&app->budget, &project);
	if (!app->cfg.policy_lock_model &&
	    cgtp_storage_get_setting(app->project, "config.model", &value) == CGTP_OK) {
		snprintf(app->ide_model, sizeof app->ide_model, "%s", value);
		free(value);
	}
	if (!app->cfg.policy_lock_thinking &&
	    cgtp_storage_get_setting(app->project, "config.thinking_budget", &value) == CGTP_OK) {
		long budget = strtol(value, NULL, 10);

		if (budget == 0 || (budget >= 1024 && budget < app->cfg.max_tokens))
			(void)app->provider_iface->set_thinking(app->provider, (int)budget);
		free(value);
	}
}

static void ide_off(struct app *app)
{
	/* The names of ide_extras, which is declared with ide_on below. */
	static const char *const parts[] = { "ide", "index", "lsp", "coreutils" };
	cgtp_buf reply;
	size_t i;

	cgtp_buf_init(&reply);
	for (i = 0; i < sizeof parts / sizeof parts[0]; i++)
		(void)module_reply(app, parts[i], "off", &reply);
	cgtp_buf_free(&reply);
	cgtp_storage_close(app->project);
	app->project = NULL;
	app->ide = 0;
	features_apply_settings(app);
	(void)app->provider_iface->set_thinking(app->provider,
		app->cfg.thinking_budget < app->cfg.max_tokens ? app->cfg.thinking_budget : 0);
	(void)app_select_model(app, app_model(app));
}

/* Parts of /ide that add to it; a missing one does not keep it off. */
static const char *const ide_extras[] = { "lsp", "coreutils" };

#define NEXTRAS (sizeof ide_extras / sizeof ide_extras[0])

static void ide_on(struct app *app)
{
	char reason[512] = "";
	char path[4200];
	cgtp_buf reply;
	size_t i;

	if (cgtp_project_root(".", app->project_root, sizeof app->project_root, reason,
	                      sizeof reason) != CGTP_OK) {
		app_notice(app, "/ide refuses this folder: %s", reason);
		return;
	}
	if (app_open_toolset(app, "ide", reason, sizeof reason) != 0 ||
	    app_open_toolset(app, "index", reason, sizeof reason) != 0) {
		app_notice(app, "/ide is unavailable: %s", reason);
		return;
	}
	cgtp_buf_init(&reply);
	if (!module_reply(app, "ide", "on", &reply)) {
		app_notice(app, "/ide could not start: %s", reply.data ? reply.data : "");
		cgtp_buf_free(&reply);
		return;
	}
	cgtp_buf_reset(&reply);
	(void)module_reply(app, "index", "on", &reply);
	for (i = 0; i < NEXTRAS; i++) {
		if (app_open_toolset(app, ide_extras[i], reason, sizeof reason) != 0) {
			app_notice(app, "%s", reason);
			continue;
		}
		cgtp_buf_reset(&reply);
		(void)module_reply(app, ide_extras[i], "on", &reply);
	}
	snprintf(path, sizeof path, "%s/.cgtp-ide.db", app->project_root);
	if (cgtp_storage_open(path, &app->project, reason, sizeof reason) != CGTP_OK) {
		app->project = NULL;
		app_notice(app, "Project settings are not saved: %s", reason);
	}
	app->ide = 1;
	features_apply_settings(app);
	(void)app_select_model(app, app_model(app));
	cgtp_buf_reset(&reply);
	addf(&reply, "**IDE mode on** for `%s`. Development tools are offered to the model; "
	     "writes and commands ask first. `/ide off` turns them off.\n\n", app->project_root);
	(void)module_reply(app, "ide", "help", &reply);
	show(app, &reply);
}

static void cmd_ide(struct app *app, const char *arg)
{
	if (app->cfg.policy_restricted) {
		app_notice(app, "%s", "IDE mode is disabled by the policy of this installation.");
	} else if (strcmp(arg, "on") == 0 || (!*arg && !app->ide)) {
		if (!app->ide)
			ide_on(app);
	} else if (strcmp(arg, "off") == 0 || !*arg) {
		if (app->ide)
			ide_off(app);
		app_notice(app, "%s", "IDE mode off.");
	} else {
		cgtp_buf b;

		cgtp_buf_init(&b);
		if (app->ide && module_reply(app, "ide", arg, &b))
			show(app, &b);
		else
			app_notice(app, "%s", "Usage: /ide on|off");
		cgtp_buf_free(&b);
	}
	app_update_status(app, NULL);
}

static void cmd_set(struct app *app, const char *arg)
{
	static const char *const allowed[] = {
		"model", "thinking_budget", "budget.request", "budget.conversation", "budget.day",
		"budget.tool_rounds", "budget.seconds"
	};
	char key[64];
	const char *value;
	size_t n = strcspn(arg, " ");
	size_t i;

	if (!app->project) {
		app_notice(app, "%s", "/set stores project settings: turn on /ide first.");
		return;
	}
	value = arg + n + strspn(arg + n, " ");
	snprintf(key, sizeof key, "%.*s", (int)(n < sizeof key - 1 ? n : sizeof key - 1), arg);
	for (i = 0; i < sizeof allowed / sizeof allowed[0]; i++) {
		if (strcmp(key, allowed[i]) == 0)
			break;
	}
	if (!*value || i == sizeof allowed / sizeof allowed[0]) {
		app_notice(app, "%s", "Usage: /set model|thinking_budget|budget.request|"
		                      "budget.conversation|budget.day|budget.tool_rounds|budget.seconds "
		                      "VALUE (policy and keys cannot be set per project)");
		return;
	}
	if ((strcmp(key, "model") == 0 && app->cfg.policy_lock_model) ||
	    (strcmp(key, "thinking_budget") == 0 && app->cfg.policy_lock_thinking)) {
		app_notice(app, "%s", "That setting is fixed by the policy of this installation.");
		return;
	}
	{
		char full[80];

		snprintf(full, sizeof full, "config.%s", key);
		if (cgtp_storage_set_setting(app->project, full, value) != CGTP_OK) {
			app_notice(app, "Not saved: %s", cgtp_storage_errmsg(app->project));
			return;
		}
	}
	features_apply_settings(app);
	(void)app_select_model(app, app_model(app));
	app_notice(app, "Project setting %s = %s", key, value);
	app_update_status(app, NULL);
}

/* ------------------------------------------------------------------ */
/* Commands                                                           */
/* ------------------------------------------------------------------ */

static void cmd_help(struct app *app, const char *arg)
{
	cgtp_buf b;
	size_t i;

	cgtp_buf_init(&b);
	for (i = 0; *arg && i < NCOMMANDS; i++) {
		if (strcmp(commands[i].name + 1, arg[0] == '/' ? arg + 1 : arg) == 0) {
			addf(&b, "`%s`  %s", commands[i].usage, commands[i].help);
			show(app, &b);
			return;
		}
	}
	add(&b, "**Commands** (`@s` this chat, `@a` all, `@o` others, `@e` empty)\n\n");
	for (i = 0; i < NCOMMANDS; i++)
		addf(&b, "- `%s` %s\n", commands[i].usage, commands[i].help);
	add(&b, "\n**Keys**\n\n"
	        "- `Enter` send, `Alt+Enter` or `Ctrl+J` new line\n"
	        "- `Ctrl+F` search as you type (`F3` next), `Ctrl+O` prompt menu\n"
	        "- `Pause` or `F8` stop and resume a reply, `F9` scroll lock\n"
	        "- `Esc` stop, or select blocks (`j` `k` `g` `G`, `y` copy, `i` back)\n"
	        "- `Ctrl+N` new chat, `Ctrl+B` chat list, `PgUp`/`PgDn` scroll, `Ctrl+Y` copy code\n\n"
	        "**Search patterns**: " CGTP_MATCH_HELP "\n\n"
	        "**Include files**: `@path/to/file` puts its text in your message.");
	show(app, &b);
}

static size_t distance(const char *a, const char *b)
{
	size_t row[34];
	size_t n = strlen(b);
	size_t i;
	size_t j;

	if (n > 32 || strlen(a) > 32)
		return 99;
	for (j = 0; j <= n; j++)
		row[j] = j;
	for (i = 1; a[i - 1]; i++) {
		size_t diagonal = row[0];

		row[0] = i;
		for (j = 1; j <= n; j++) {
			size_t up = row[j];
			size_t best = diagonal + (a[i - 1] != b[j - 1]);

			if (up + 1 < best)
				best = up + 1;
			if (row[j - 1] + 1 < best)
				best = row[j - 1] + 1;
			row[j] = best;
			diagonal = up;
		}
	}
	return row[n];
}

const char *features_suggest(const char *cmd)
{
	const char *best = NULL;
	size_t score = 3;
	size_t i;

	for (i = 0; i < NCOMMANDS; i++) {
		size_t d = distance(cmd, commands[i].name);

		if (strncmp(commands[i].name, cmd, strlen(cmd)) == 0 && strlen(cmd) > 2)
			d = 1;
		if (d < score) {
			score = d;
			best = commands[i].name;
		}
	}
	return best;
}

static void ui_commands(struct app *app);

/* The command table and model names, for the palette and Tab completion. */
void features_ui_setup(struct app *app)
{
	ui_commands(app);
	features_ui_models(app);
}

static void ui_commands(struct app *app)
{
	cgtp_ui_command list[NCOMMANDS];
	size_t i;

	for (i = 0; i < NCOMMANDS; i++) {
		list[i].name = commands[i].name;
		list[i].usage = commands[i].usage;
		list[i].help = commands[i].help;
	}
	if (app->ui->set_commands(app->tui, list, NCOMMANDS) != CGTP_OK)
		app_notice(app, "%s", "Error: out of memory");
}

void features_ui_models(struct app *app)
{
	const char *lists[2];
	char *copy;
	char *words[256];
	size_t n = 0;
	size_t i;

	lists[0] = cgtp_config_extra(&app->cfg, "models.list");
	lists[1] = app->known_models;
	if (app->cfg.policy_lock_model)
		return;
	copy = malloc((lists[0] ? strlen(lists[0]) : 0) + (lists[1] ? strlen(lists[1]) : 0) + 2);
	if (!copy)
		return;
	sprintf(copy, "%s\n%s", lists[0] ? lists[0] : "", lists[1] ? lists[1] : "");
	for (i = 0; copy[i] && n < sizeof words / sizeof words[0]; i++) {
		if (strchr(", \n", copy[i]))
			copy[i] = '\0';
		else if (i == 0 || !copy[i - 1])
			words[n++] = copy + i;
	}
	/* The last word may run on past the limit. */
	for (; copy[i]; i++) {
		if (strchr(", \n", copy[i]))
			copy[i] = '\0';
	}
	(void)app->ui->set_completions(app->tui, "/model", (const char *const *)words, n);
	free(copy);
}

int features_command(struct app *app, const char *cmd, const char *arg)
{
	if (strcmp(cmd, "/confirm") == 0) {
		cmd_confirm(app);
		return 1;
	}
	/* Any other command drops a pending deletion. */
	app->nconfirm = 0;
	if (strcmp(cmd, "/help") == 0) {
		cmd_help(app, arg);
	} else if (strcmp(cmd, "/list") == 0) {
		cmd_list(app);
	} else if (strcmp(cmd, "/tp") == 0 || strcmp(cmd, "/chat") == 0) {
		cmd_tp(app, arg);
	} else if (strcmp(cmd, "/delete") == 0) {
		cmd_delete(app, arg);
	} else if (strcmp(cmd, "/find") == 0) {
		cgtp_match *m = NULL;

		if (cgtp_match_new(arg, &m) != CGTP_OK)
			app_notice(app, "Usage: /find pattern   %s", CGTP_MATCH_HELP);
		else
			app->ui->set_search(app->tui, arg);
		cgtp_match_free(m);
	} else if (strcmp(cmd, "/noh") == 0) {
		app->ui->set_search(app->tui, NULL);
	} else if (strcmp(cmd, "/grep") == 0) {
		cmd_grep(app, arg);
	} else if (strcmp(cmd, "/cost") == 0) {
		cmd_cost(app);
	} else if (strcmp(cmd, "/budget") == 0) {
		cmd_budget(app, arg);
	} else if (strcmp(cmd, "/stats") == 0) {
		cmd_stats(app, arg);
	} else if (strcmp(cmd, "/changes") == 0) {
		cmd_changes(app);
	} else if (strcmp(cmd, "/diff") == 0) {
		cmd_diff(app);
	} else if (strcmp(cmd, "/pin") == 0) {
		cmd_pin(app, arg);
	} else if (strcmp(cmd, "/pins") == 0) {
		cmd_pins(app);
	} else if (strcmp(cmd, "/unpin") == 0) {
		cmd_unpin(app, arg);
	} else if (strcmp(cmd, "/ide") == 0) {
		cmd_ide(app, arg);
	} else if (strcmp(cmd, "/set") == 0) {
		cmd_set(app, arg);
	} else if (strcmp(cmd, "/fleet") == 0) {
		fleet_command(app, arg);
	} else if (strcmp(cmd, "/agents") == 0) {
		helpers_command(app, arg);
	} else if (strcmp(cmd, "/rubber-duck") == 0) {
		helpers_duck(app, arg);
	} else if (strcmp(cmd, "/debug") == 0) {
		debug_command(app, arg);
	} else {
		return 0;
	}
	return 1;
}
