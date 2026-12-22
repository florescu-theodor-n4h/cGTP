/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "api.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <threads.h>

#include "stream.h"

struct job {
	cgtp_chat_message *messages;
	size_t count;
	char *system_prompt;
	unsigned generation;
};

struct cgtp_api {
	const cgtp_provider_iface *iface;
	cgtp_provider *provider;
	mtx_t lock;
	cnd_t wake;
	thrd_t thread;
	int thread_started;
	int shutdown;
	int busy;
	unsigned generation;
	int cancelled;
	struct job *job;
	cgtp_queue *events;
};

struct cb_ctx {
	cgtp_api *api;
	unsigned generation;
	cgtp_err failure;
};

static void job_free(struct job *job)
{
	size_t i;

	if (!job)
		return;
	for (i = 0; i < job->count; i++) {
		free((char *)job->messages[i].role);
		free((char *)job->messages[i].text);
	}
	free(job->messages);
	free(job->system_prompt);
	free(job);
}

static char *copy_bytes(const char *s, size_t len)
{
	char *d = malloc(len + 1);

	if (d) {
		if (len)
			memcpy(d, s, len);
		d[len] = '\0';
	}
	return d;
}

void cgtp_api_event_free(cgtp_api_event *event)
{
	if (!event)
		return;
	free(event->text);
	free(event);
}

static void free_event_item(void *item)
{
	cgtp_api_event_free(item);
}

static cgtp_err post_event(cgtp_api *api, cgtp_api_event_type type, unsigned generation,
                           const char *text, size_t len, const cgtp_provider_result *result)
{
	cgtp_api_event *ev = calloc(1, sizeof *ev);
	cgtp_err err;

	if (!ev)
		return CGTP_ERR_NOMEM;
	ev->type = type;
	ev->generation = generation;
	if (text) {
		ev->text = copy_bytes(text, len);
		if (!ev->text) {
			free(ev);
			return CGTP_ERR_NOMEM;
		}
		ev->len = len;
	}
	if (result)
		ev->result = *result;
	err = cgtp_queue_push(api->events, ev);
	if (err != CGTP_OK)
		cgtp_api_event_free(ev);
	return err;
}

static void on_text(void *userdata, const char *text, size_t len)
{
	struct cb_ctx *ctx = userdata;
	cgtp_err err = post_event(ctx->api, CGTP_API_EV_TEXT, ctx->generation, text, len, NULL);

	if (err != CGTP_OK && ctx->failure == CGTP_OK)
		ctx->failure = err;
}

static void on_notice(void *userdata, const char *message)
{
	struct cb_ctx *ctx = userdata;

	(void)post_event(ctx->api, CGTP_API_EV_NOTICE, ctx->generation, message, strlen(message), NULL);
}

static int on_is_cancelled(void *userdata)
{
	struct cb_ctx *ctx = userdata;
	int value;

	mtx_lock(&ctx->api->lock);
	value = ctx->api->cancelled;
	mtx_unlock(&ctx->api->lock);
	return value;
}

static void run_job(cgtp_api *api, struct job *job)
{
	cgtp_chat_request request;
	cgtp_provider_result result;
	cgtp_provider_callbacks callbacks;
	struct cb_ctx ctx;
	cgtp_err err;

	request.messages = job->messages;
	request.count = job->count;
	request.system_prompt = job->system_prompt;
	ctx.api = api;
	ctx.generation = job->generation;
	ctx.failure = CGTP_OK;
	callbacks.userdata = &ctx;
	callbacks.on_text = on_text;
	callbacks.on_notice = on_notice;
	callbacks.is_cancelled = on_is_cancelled;
	memset(&result, 0, sizeof result);

	err = api->iface->send(api->provider, &request, &callbacks, &result);
	if (err == CGTP_OK && ctx.failure != CGTP_OK) {
		err = ctx.failure;
		snprintf(result.message, sizeof result.message, "Could not deliver the response: %s",
		         cgtp_strerror(err));
	}
	result.code = err;

	mtx_lock(&api->lock);
	api->busy = 0;
	mtx_unlock(&api->lock);

	(void)post_event(api, err == CGTP_OK ? CGTP_API_EV_DONE : CGTP_API_EV_ERROR, job->generation,
	                 NULL, 0, &result);
}

static int worker_main(void *arg)
{
	cgtp_api *api = arg;

	for (;;) {
		struct job *job;

		mtx_lock(&api->lock);
		while (!api->job && !api->shutdown)
			cnd_wait(&api->wake, &api->lock);
		if (api->shutdown && !api->job) {
			mtx_unlock(&api->lock);
			break;
		}
		job = api->job;
		api->job = NULL;
		mtx_unlock(&api->lock);

		run_job(api, job);
		job_free(job);
	}
	return 0;
}

cgtp_err cgtp_api_new(const cgtp_provider_iface *iface, cgtp_provider *provider, cgtp_api **out)
{
	cgtp_api *api;
	cgtp_err err;

	if (!iface || !provider || !out || !iface->send || !iface->cancel)
		return CGTP_ERR_INVALID;
	*out = NULL;
	api = calloc(1, sizeof *api);
	if (!api)
		return CGTP_ERR_NOMEM;
	api->iface = iface;
	api->provider = provider;
	err = cgtp_queue_new(&api->events);
	if (err != CGTP_OK) {
		free(api);
		return err;
	}
	if (mtx_init(&api->lock, mtx_plain) != thrd_success) {
		cgtp_queue_free(api->events, free_event_item);
		free(api);
		return CGTP_ERR_INTERNAL;
	}
	if (cnd_init(&api->wake) != thrd_success) {
		mtx_destroy(&api->lock);
		cgtp_queue_free(api->events, free_event_item);
		free(api);
		return CGTP_ERR_INTERNAL;
	}
	if (thrd_create(&api->thread, worker_main, api) != thrd_success) {
		cnd_destroy(&api->wake);
		mtx_destroy(&api->lock);
		cgtp_queue_free(api->events, free_event_item);
		free(api);
		return CGTP_ERR_INTERNAL;
	}
	api->thread_started = 1;
	*out = api;
	return CGTP_OK;
}

void cgtp_api_free(cgtp_api *api)
{
	if (!api)
		return;
	mtx_lock(&api->lock);
	api->shutdown = 1;
	api->cancelled = 1;
	mtx_unlock(&api->lock);
	api->iface->cancel(api->provider);
	mtx_lock(&api->lock);
	cnd_signal(&api->wake);
	mtx_unlock(&api->lock);

	if (api->thread_started)
		thrd_join(api->thread, NULL);
	job_free(api->job);
	cgtp_queue_close(api->events);
	cgtp_queue_free(api->events, free_event_item);
	cnd_destroy(&api->wake);
	mtx_destroy(&api->lock);
	free(api);
}

cgtp_err cgtp_api_submit(cgtp_api *api, const cgtp_chat_message *messages, size_t count,
                         const char *system_prompt, unsigned *generation)
{
	struct job *job;
	size_t i;

	if (!api || !messages || count == 0)
		return CGTP_ERR_INVALID;
	job = calloc(1, sizeof *job);
	if (!job)
		return CGTP_ERR_NOMEM;
	job->messages = calloc(count, sizeof *job->messages);
	if (!job->messages) {
		free(job);
		return CGTP_ERR_NOMEM;
	}
	for (i = 0; i < count; i++) {
		char *role = copy_bytes(messages[i].role, strlen(messages[i].role));
		char *text = copy_bytes(messages[i].text, messages[i].len);

		job->messages[i].role = role;
		job->messages[i].text = text;
		job->messages[i].len = messages[i].len;
		job->count = i + 1;
		if (!role || !text) {
			job_free(job);
			return CGTP_ERR_NOMEM;
		}
	}
	if (system_prompt && *system_prompt) {
		job->system_prompt = copy_bytes(system_prompt, strlen(system_prompt));
		if (!job->system_prompt) {
			job_free(job);
			return CGTP_ERR_NOMEM;
		}
	}

	mtx_lock(&api->lock);
	if (api->busy || api->shutdown) {
		mtx_unlock(&api->lock);
		job_free(job);
		return CGTP_ERR_BUSY;
	}
	api->busy = 1;
	api->cancelled = 0;
	job->generation = ++api->generation;
	if (generation)
		*generation = job->generation;
	api->job = job;
	cnd_signal(&api->wake);
	mtx_unlock(&api->lock);
	return CGTP_OK;
}

void cgtp_api_cancel(cgtp_api *api)
{
	int busy;

	mtx_lock(&api->lock);
	busy = api->busy;
	if (busy)
		api->cancelled = 1;
	mtx_unlock(&api->lock);
	if (busy)
		api->iface->cancel(api->provider);
}

int cgtp_api_busy(cgtp_api *api)
{
	int busy;

	mtx_lock(&api->lock);
	busy = api->busy;
	mtx_unlock(&api->lock);
	return busy;
}

cgtp_api_event *cgtp_api_poll(cgtp_api *api)
{
	return cgtp_queue_pop(api->events, 0);
}
