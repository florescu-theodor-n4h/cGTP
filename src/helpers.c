/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Sub-agents and the rubber duck (part of the app module): connects
 * libcgtp_agents to the providers, the commands and the cost accounting.
 * Settings: agents.enabled, agents.max, agents.max_turns, agents.model,
 * agents.token_budget, duck.model; the models to pick from are models.list.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "agents/agents.h"
#include "app_internal.h"

#define MAX_MODELS 16

struct helpers {
	cgtp_agents *agents;
	long token_budget;
	char duck[CGTP_AGENT_NAME_CAP]; /* the review being waited for */
};

static void full_spec(const struct app *app, const char *spec, char *out, size_t cap)
{
	char provider[32];
	const char *model = app_split_model(app, spec, provider, sizeof provider);

	snprintf(out, cap, "%s:%s", provider, model);
}

/*
 * Runs on whichever thread asked. It only reads what stays fixed during a
 * request: the configuration and the providers loaded at startup.
 */
static cgtp_err create(void *userdata, const char *spec, cgtp_agent_instance *out, char *errbuf,
                       size_t errcap)
{
	struct app *app = userdata;
	cgtp_provider_config pc;
	char provider[32];
	const char *model = app_split_model(app, spec, provider, sizeof provider);
	size_t i;

	for (i = 0; i < app->nslots; i++) {
		if (strcmp(app->slots[i].name, provider) == 0)
			break;
	}
	if (i == app->nslots || !app_provider_ready(app, provider)) {
		snprintf(errbuf, errcap, "provider %s is not available", provider);
		return CGTP_ERR_UNSUPPORTED;
	}
	app_provider_config(app, provider, model, &pc);
	out->iface = app->slots[i].iface;
	return out->iface->create(&pc, &out->provider);
}

static int budget(void *userdata, const char *spec, long input, long output)
{
	const struct helpers *h = ((const struct app *)userdata)->helpers;

	(void)spec;
	return h->token_budget <= 0 || input + output < h->token_budget;
}

static long number(const struct app *app, const char *key)
{
	const char *value = cgtp_config_extra(&app->cfg, key);

	return value ? strtol(value, NULL, 10) : 0;
}

/* Loads the providers agents may need now, so threads never have to. */
static size_t collect_models(struct app *app, char specs[][CGTP_AGENT_MODEL_CAP])
{
	const char *list = cgtp_config_extra(&app->cfg, "models.list");
	size_t count = 0;

	while (list && *list && count < MAX_MODELS && !app->cfg.policy_lock_model) {
		char spec[96];
		char provider[32];
		char reason[512];
		size_t n;

		list += strspn(list, ", ");
		n = strcspn(list, ", ");
		if (n > 0 && n < sizeof spec) {
			memcpy(spec, list, n);
			spec[n] = '\0';
			(void)app_split_model(app, spec, provider, sizeof provider);
			if (app_provider_slot(app, provider, reason, sizeof reason))
				full_spec(app, spec, specs[count++], CGTP_AGENT_MODEL_CAP);
			else
				fprintf(stderr, "cgtp: models.list: %s\n", reason);
		}
		list += n;
	}
	return count;
}

cgtp_err helpers_init(struct app *app)
{
	char specs[MAX_MODELS][CGTP_AGENT_MODEL_CAP];
	const char *models[MAX_MODELS];
	char main_model[CGTP_AGENT_MODEL_CAP];
	char default_model[CGTP_AGENT_MODEL_CAP];
	char duck_model[CGTP_AGENT_MODEL_CAP];
	const char *enabled = cgtp_config_extra(&app->cfg, "agents.enabled");
	const char *value;
	cgtp_agents_config c = { 0 };
	size_t i;
	cgtp_err err;

	/* They ask for no approval, so no policy may be bypassed through them. */
	if (!app->tools || !app->cfg.session_tools || !app->cfg.allow_subtasks ||
	    app->cfg.policy_age || !app->provider_iface->supports_tools ||
	    (enabled && strcmp(enabled, "false") == 0))
		return CGTP_OK;
	app->helpers = calloc(1, sizeof *app->helpers);
	if (!app->helpers)
		return CGTP_ERR_NOMEM;
	app->helpers->token_budget = number(app, "agents.token_budget");
	c.model_count = collect_models(app, specs);
	for (i = 0; i < c.model_count; i++)
		models[i] = specs[i];
	full_spec(app, app->cfg.model, main_model, sizeof main_model);
	c.create = create;
	c.budget = budget;
	c.userdata = app;
	c.main_model = main_model;
	c.models = models;
	value = cgtp_config_extra(&app->cfg, "agents.model");
	if (value && *value) {
		full_spec(app, value, default_model, sizeof default_model);
		c.default_model = default_model;
	}
	value = cgtp_config_extra(&app->cfg, "duck.model");
	if (!value)
		value = cgtp_config_extra(&app->cfg, "pins.duck_model");
	if (value && *value) {
		char provider[32];
		char reason[512];

		(void)app_split_model(app, value, provider, sizeof provider);
		if (app_provider_slot(app, provider, reason, sizeof reason)) {
			full_spec(app, value, duck_model, sizeof duck_model);
			c.duck_model = duck_model;
		}
	}
	c.max_agents = (int)number(app, "agents.max");
	c.max_turns = (int)number(app, "agents.max_turns");
	err = cgtp_agents_new(&c, &app->helpers->agents);
	if (err == CGTP_OK)
		err = cgtp_tools_add_host(app->tools, cgtp_agents_host(app->helpers->agents));
	return err;
}

/* Only after the request workers stopped. */
void helpers_free(struct app *app)
{
	if (!app->helpers)
		return;
	cgtp_agents_free(app->helpers->agents);
	free(app->helpers);
	app->helpers = NULL;
}

void helpers_set_model(struct app *app, const char *spec)
{
	char full[CGTP_AGENT_MODEL_CAP];

	if (!app->helpers)
		return;
	full_spec(app, spec, full, sizeof full);
	(void)cgtp_agents_set_main_model(app->helpers->agents, full);
}

void helpers_stop(struct app *app)
{
	if (app->helpers)
		cgtp_agents_stop_all(app->helpers->agents);
}

/* Shows the agents when they or their states changed. */
static void show_roster(struct app *app)
{
	cgtp_agent_info info[CGTP_AGENTS_MAX];
	cgtp_ui_agent shown[CGTP_AGENTS_MAX];
	size_t n = cgtp_agents_roster(app->helpers->agents, info, CGTP_AGENTS_MAX);
	char now[sizeof app->roster];
	size_t used = 0;
	size_t i;

	now[0] = '\0';
	for (i = 0; i < n; i++) {
		shown[i].name = info[i].name;
		shown[i].state = info[i].state == CGTP_AGENT_RUNNING ? CGTP_UI_AGENT_WORKING :
		                 info[i].state == CGTP_AGENT_DONE ? CGTP_UI_AGENT_DONE :
		                 info[i].state == CGTP_AGENT_FAILED ? CGTP_UI_AGENT_FAILED :
		                 CGTP_UI_AGENT_IDLE;
		if (used < sizeof now)
			used += (size_t)snprintf(now + used, sizeof now - used, "%s%d;", info[i].name,
			                         (int)shown[i].state);
	}
	if (strcmp(now, app->roster) != 0 &&
	    app->ui->set_agents(app->tui, shown, n) == CGTP_OK)
		memcpy(app->roster, now, sizeof app->roster);
}

/* Books finished requests and shows a review once it arrived. */
void helpers_poll(struct app *app)
{
	cgtp_agent_usage u;
	cgtp_agent_info info;
	cgtp_buf answer;
	cgtp_buf shown;

	if (!app->helpers)
		return;
	show_roster(app);
	while (cgtp_agents_poll_usage(app->helpers->agents, &u)) {
		cgtp_tokens t;

		t.input = u.input_tokens;
		t.output = u.output_tokens;
		t.cache_read = u.cache_read_tokens;
		t.cache_write = u.cache_write_tokens;
		features_account(app, u.model, &t);
	}
	if (!app->helpers->duck[0])
		return;
	cgtp_buf_init(&answer);
	cgtp_buf_init(&shown);
	if (cgtp_agents_answer(app->helpers->agents, app->helpers->duck, &info, &answer) == CGTP_OK &&
	    info.state == CGTP_AGENT_RUNNING) {
		cgtp_buf_free(&answer);
		return;
	}
	if (cgtp_buf_append_str(&shown, "**Rubber duck** (") == CGTP_OK &&
	    cgtp_buf_append_str(&shown, info.model) == CGTP_OK &&
	    cgtp_buf_append_str(&shown, ")\n\n") == CGTP_OK &&
	    cgtp_buf_append_str(&shown, answer.data ? answer.data : "No answer.") == CGTP_OK)
		app_info(app, shown.data);
	app->helpers->duck[0] = '\0';
	cgtp_buf_free(&answer);
	cgtp_buf_free(&shown);
}

void helpers_duck(struct app *app, const char *arg)
{
	cgtp_buf why;

	if (!app->helpers) {
		app_notice(app, "%s", "Sub-agents are off (policy, provider or agents.enabled).");
		return;
	}
	if (!*arg) {
		app_notice(app, "%s", "Usage: /rubber-duck question");
		return;
	}
	if (app->helpers->duck[0]) {
		app_notice(app, "%s", "The duck is still thinking.");
		return;
	}
	cgtp_buf_init(&why);
	if (cgtp_agents_duck_start(app->helpers->agents, arg, app->helpers->duck, &why) != CGTP_OK) {
		app->helpers->duck[0] = '\0';
		app_notice(app, "No review: %s", why.data ? why.data : "it could not start");
	} else {
		app_notice(app, "%s", "Asking the rubber duck...");
	}
	cgtp_buf_free(&why);
}

static void list(struct app *app)
{
	cgtp_agent_info info[CGTP_AGENTS_MAX];
	size_t n = cgtp_agents_roster(app->helpers->agents, info, CGTP_AGENTS_MAX);
	cgtp_buf b;
	size_t i;
	cgtp_err err;

	cgtp_buf_init(&b);
	err = cgtp_buf_append_str(&b, n ? "**Agents**\n\n" : "No agents have been started.");
	for (i = 0; err == CGTP_OK && i < n; i++) {
		char numbers[96];
		const char *parts[7];
		size_t k;

		snprintf(numbers, sizeof numbers, ", %d turns, %ld tokens: ", info[i].turns,
		         info[i].input_tokens + info[i].output_tokens);
		parts[0] = info[i].name;
		parts[1] = "** ";
		parts[2] = cgtp_agent_state_name(info[i].state);
		parts[3] = ", ";
		parts[4] = info[i].model;
		parts[5] = numbers;
		parts[6] = info[i].task;
		err = cgtp_buf_append_str(&b, "- **");
		for (k = 0; err == CGTP_OK && k < sizeof parts / sizeof parts[0]; k++)
			err = cgtp_buf_append_str(&b, parts[k]);
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(&b, "\n");
	}
	if (err == CGTP_OK)
		app_info(app, b.data);
	cgtp_buf_free(&b);
}

void helpers_command(struct app *app, const char *arg)
{
	char name[CGTP_AGENT_NAME_CAP + 1];
	const char *rest;
	cgtp_buf why;
	cgtp_err err;
	size_t verb = strcspn(arg, " ");
	size_t n;

	if (!app->helpers) {
		app_notice(app, "%s", "Sub-agents are off (policy, provider or agents.enabled).");
		return;
	}
	if (!*arg) {
		list(app);
		return;
	}
	rest = arg + verb + strspn(arg + verb, " ");
	n = strcspn(rest, " ");
	snprintf(name, sizeof name, "%.*s", (int)(n < sizeof name - 1 ? n : sizeof name - 1), rest);
	rest += n + strspn(rest + n, " ");
	cgtp_buf_init(&why);
	if (strncmp(arg, "stop ", 5) == 0)
		err = cgtp_agents_stop(app->helpers->agents, name, &why);
	else if (*rest && (strncmp(arg, "steer ", 6) == 0 || strncmp(arg, "reset ", 6) == 0))
		err = cgtp_agents_steer(app->helpers->agents, name, rest, arg[0] == 'r', &why);
	else
		err = cgtp_buf_append_str(&why, "use /agents [stop NAME|steer NAME text|reset NAME text]") ==
		      CGTP_OK ? CGTP_ERR_INVALID : CGTP_ERR_NOMEM;
	if (err == CGTP_OK)
		app_notice(app, "Done: %s", name);
	else
		app_notice(app, "%s", why.data ? why.data : cgtp_strerror(err));
	cgtp_buf_free(&why);
}
