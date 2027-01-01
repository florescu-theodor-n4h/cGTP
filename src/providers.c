/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Several provider modules at once (part of the app module). A model is
 * named "provider:model"; without a known prefix it belongs to the
 * configured provider. Each provider gets its own instance and worker, and
 * only ever sees its own key. UI thread only.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "app_internal.h"
#include "build_config.h"

#define LIST_SECONDS 10

static int known_provider(const struct app *app, const char *name)
{
	char prefix[64];
	size_t i;

	if (strcmp(name, "anthropic") == 0 || strcmp(name, "openai") == 0 ||
	    strcmp(name, app->cfg.provider) == 0)
		return 1;
	snprintf(prefix, sizeof prefix, "provider.%s.", name);
	for (i = 0; i < app->cfg.extra_count; i++) {
		if (strncmp(app->cfg.extra_keys[i], prefix, strlen(prefix)) == 0)
			return 1;
	}
	return 0;
}

/* Ollama models contain ':', so only a known provider counts as a prefix. */
const char *app_split_model(const struct app *app, const char *spec, char *provider, size_t cap)
{
	const char *colon = strchr(spec, ':');

	if (colon && (size_t)(colon - spec) < cap && colon[1]) {
		memcpy(provider, spec, (size_t)(colon - spec));
		provider[colon - spec] = '\0';
		if (known_provider(app, provider))
			return colon + 1;
	}
	snprintf(provider, cap, "%s", app->cfg.provider);
	return spec;
}

static const char *setting_of(const struct app *app, const char *provider, const char *key,
                              const char *env_suffix)
{
	char name[96];
	const char *value;

	snprintf(name, sizeof name, "provider.%s.%s", provider, key);
	value = cgtp_config_extra(&app->cfg, name);
	if (value && *value)
		return value;
	if (strcmp(provider, "anthropic") == 0)
		snprintf(name, sizeof name, "ANTHROPIC_%s", env_suffix);
	else if (strcmp(provider, "openai") == 0)
		snprintf(name, sizeof name, "OPENAI_%s", env_suffix);
	else
		return NULL;
	value = getenv(name);
	return value && *value ? value : NULL;
}

void app_provider_config(const struct app *app, const char *provider, const char *model,
                         cgtp_provider_config *pc)
{
	int primary = strcmp(provider, app->cfg.provider) == 0;

	pc->api_key = primary ? app->cfg.api_key : setting_of(app, provider, "api_key", "API_KEY");
	pc->base_url = primary ? app->cfg.base_url : setting_of(app, provider, "base_url", "BASE_URL");
	pc->model = model;
	pc->max_tokens = app->cfg.max_tokens;
	pc->system_prompt = app->cfg.system_prompt;
	pc->streaming = app->cfg.streaming;
	pc->thinking_budget = app->cfg.thinking_budget < app->cfg.max_tokens ?
	                      app->cfg.thinking_budget : 0;
}

/* Whether requests to this provider can be made at all. */
int app_provider_ready(const struct app *app, const char *provider)
{
	cgtp_provider_config pc;

	app_provider_config(app, provider, NULL, &pc);
	return strcmp(provider, "anthropic") != 0 || (pc.api_key && *pc.api_key);
}

struct provider_slot *app_provider_slot(struct app *app, const char *name, char *reason,
                                        size_t cap)
{
	struct provider_slot *slot;
	cgtp_provider_config pc;
	cgtp_module *module = NULL;
	char module_name[64];
	size_t i;
	cgtp_err err;

	for (i = 0; i < app->nslots; i++) {
		if (strcmp(app->slots[i].name, name) == 0)
			return &app->slots[i];
	}
	if (app->nslots >= MAX_PROVIDERS || strlen(name) >= sizeof app->slots[0].name) {
		snprintf(reason, cap, "too many providers");
		return NULL;
	}
	slot = &app->slots[app->nslots];
	snprintf(module_name, sizeof module_name, "provider_%s", name);
	err = cgtp_loader_open(app->loader, module_name, CGTP_MODULE_PROVIDER,
	                       CGTP_PROVIDER_IFACE_VERSION, &module);
	if (err != CGTP_OK) {
		snprintf(reason, cap, "cannot load provider '%s': %s", name,
		         cgtp_loader_last_error(app->loader));
		return NULL;
	}
	slot->iface = cgtp_module_iface(module);
	app_provider_config(app, name, app->cfg.model, &pc);
	if (strcmp(name, app->cfg.provider) != 0)
		pc.model = NULL;
	err = slot->iface->create(&pc, &slot->provider);
	if (err != CGTP_OK) {
		snprintf(reason, cap, "cannot initialise provider '%s': %s", name,
		         err == CGTP_ERR_AUTH ? "the API key contains invalid characters" :
		         cgtp_strerror(err));
		return NULL;
	}
	err = cgtp_api_new(slot->iface, slot->provider, &slot->api);
	if (err != CGTP_OK) {
		slot->iface->destroy(slot->provider);
		snprintf(reason, cap, "cannot start the request worker: %s", cgtp_strerror(err));
		return NULL;
	}
	snprintf(slot->name, sizeof slot->name, "%s", name);
	app->nslots++;
	debug_apply(app, slot->iface, slot->provider);
	return slot;
}

/* Makes the provider of `spec` current. Never while a request is running. */
cgtp_err app_select_model(struct app *app, const char *spec)
{
	struct provider_slot *slot;
	char name[32];
	char reason[512];
	const char *model = app_split_model(app, spec, name, sizeof name);
	cgtp_err err;

	slot = app_provider_slot(app, name, reason, sizeof reason);
	if (!slot) {
		app_notice(app, "Error: %s", reason);
		return CGTP_ERR_MODULE;
	}
	err = slot->iface->set_model(slot->provider, model);
	if (err != CGTP_OK)
		return err;
	app->provider_iface = slot->iface;
	app->provider = slot->provider;
	app->api = slot->api;
	if (app->tools)
		cgtp_api_set_tools(app->api, cgtp_tools_host(app->tools));
	return CGTP_OK;
}

void app_providers_free(struct app *app)
{
	size_t i;

	for (i = 0; i < app->nslots; i++)
		cgtp_api_free(app->slots[i].api);
}

void app_providers_destroy(struct app *app)
{
	while (app->nslots > 0) {
		app->nslots--;
		app->slots[app->nslots].iface->destroy(app->slots[app->nslots].provider);
	}
}

/*
 * The model for chores such as compaction: models.compact when set, else
 * the cheapest priced model of models.list and the current one among the
 * providers that have credentials.
 */
void app_cheapest_model(const struct app *app, char *out, size_t cap)
{
	const char *list = cgtp_config_extra(&app->cfg, "models.list");
	const char *fixed = cgtp_config_extra(&app->cfg, "models.compact");
	double best = -1;

	if (app->cfg.policy_lock_model) {
		snprintf(out, cap, "%s", app_model(app));
		return;
	}
	if (fixed && *fixed) {
		snprintf(out, cap, "%s", fixed);
		return;
	}
	snprintf(out, cap, "%s", app_model(app));
	{
		cgtp_price p;

		if (features_price(app, out, &p))
			best = p.input + p.output;
	}
	while (list && *list) {
		char spec[128];
		char provider[32];
		cgtp_price p;
		size_t n;

		list += strspn(list, ", ");
		n = strcspn(list, ", ");
		if (n > 0 && n < sizeof spec) {
			memcpy(spec, list, n);
			spec[n] = '\0';
			(void)app_split_model(app, spec, provider, sizeof provider);
			if (features_price(app, spec, &p) && app_provider_ready(app, provider) &&
			    (best < 0 || p.input + p.output < best)) {
				best = p.input + p.output;
				snprintf(out, cap, "%s", spec);
			}
		}
		list += n;
	}
}

void app_remember_models(struct app *app, const char *names)
{
	char *copy = malloc(strlen(names) + 1);

	if (!copy)
		return;
	strcpy(copy, names);
	free(app->known_models);
	app->known_models = copy;
	features_ui_models(app);
}

static int list_deadline(void *userdata)
{
	return difftime(time(NULL), *(const time_t *)userdata) >= LIST_SECONDS;
}

/* "/models": the configured list and what the current provider reports. */
void app_show_models(struct app *app)
{
	const char *list = cgtp_config_extra(&app->cfg, "models.list");
	time_t start = time(NULL);
	cgtp_buf b;
	cgtp_buf names;
	cgtp_err err;

	cgtp_buf_init(&b);
	cgtp_buf_init(&names);
	err = cgtp_buf_append_str(&b, "**Models** (`/model NAME`, or `/model provider:NAME`)\n\n");
	if (err == CGTP_OK && list) {
		err = cgtp_buf_append_str(&b, "Configured: ");
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(&b, list);
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(&b, "\n\n");
	}
	if (err == CGTP_OK && app->provider_iface->list_models) {
		err = app->provider_iface->list_models(app->provider, list_deadline, &start, &names);
		if (err != CGTP_OK) {
			app_notice(app, "The provider did not list its models: %s", cgtp_strerror(err));
			err = CGTP_OK;
		} else if (names.len) {
			err = cgtp_buf_append_str(&b, "From the current provider:\n\n```\n");
			if (err == CGTP_OK)
				err = cgtp_buf_append(&b, names.data, names.len);
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(&b, "```");
			app_remember_models(app, names.data);
		}
	}
	if (err == CGTP_OK)
		app_info(app, b.data);
	cgtp_buf_free(&b);
	cgtp_buf_free(&names);
}
