/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Steerable sub-agents for the main model, and the rubber duck reviewer.
 * Each agent has a name, its own provider instance, thread and history.
 * Agents get no tools, so they can neither act nor start further agents.
 *
 * Tools: agent_start, agent_status, agent_wait, agent_steer, agent_stop,
 * rubber_duck.
 *
 * Model specs are opaque strings the application understands, best written
 * "provider:model". Claude reviewing Claude is recognised from the spec, so
 * the main model's spec must name it in full.
 *
 * All functions may be called from any thread except cgtp_agents_free(),
 * which must not race with another call that has not yet entered the
 * library (free the request worker that uses the tool host first).
 */
#ifndef CGTP_AGENTS_H
#define CGTP_AGENTS_H

#include <stddef.h>

#include "provider.h"
#include "toolhost.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CGTP_AGENTS_MAX 16
#define CGTP_AGENT_NAME_CAP 16
#define CGTP_AGENT_MODEL_CAP 128

typedef struct cgtp_agents cgtp_agents;

typedef struct cgtp_agent_instance {
	const cgtp_provider_iface *iface; /* needs send, cancel and destroy */
	cgtp_provider *provider;          /* owned by the library once returned */
} cgtp_agent_instance;

typedef struct cgtp_agents_config {
	/*
	 * Creates a provider instance for `spec`. It runs on the thread that
	 * asked (the request worker for tools), never twice at once; the
	 * instance is destroyed later through iface->destroy, also never at
	 * the same time. It must not call back into this library.
	 */
	cgtp_err (*create)(void *userdata, const char *spec, cgtp_agent_instance *out,
	                   char *errbuf, size_t errcap);
	/*
	 * Optional: return 0 to refuse another request. The totals are what
	 * agents and reviews have used so far. Called from any thread.
	 */
	int (*budget)(void *userdata, const char *spec, long input_tokens, long output_tokens);
	void *userdata;
	/* All strings are copied. */
	const char *main_model;
	const char *const *models; /* what the model may pick for agents and ducks */
	size_t model_count;
	const char *default_model; /* NULL: the main model */
	const char *duck_model;    /* preferred reviewer, may be NULL */
	int max_agents;            /* 0: 4, at most CGTP_AGENTS_MAX */
	int max_turns;             /* requests per agent; 0: 8 */
} cgtp_agents_config;

typedef enum cgtp_agent_state {
	CGTP_AGENT_RUNNING = 1,
	CGTP_AGENT_DONE,
	CGTP_AGENT_STOPPED,
	CGTP_AGENT_FAILED
} cgtp_agent_state;

typedef struct cgtp_agent_info {
	char name[CGTP_AGENT_NAME_CAP];
	cgtp_agent_state state;
	char model[CGTP_AGENT_MODEL_CAP];
	char task[96]; /* first part of the task, control characters removed */
	int turns;
	long input_tokens;
	long output_tokens;
	size_t received; /* bytes of the reply in progress */
	int is_duck;
} cgtp_agent_info;

typedef struct cgtp_agent_usage {
	char model[CGTP_AGENT_MODEL_CAP];
	long requests;
	long input_tokens;
	long output_tokens;
	long cache_read_tokens;
	long cache_write_tokens;
} cgtp_agent_usage;

CGTP_API cgtp_err cgtp_agents_new(const cgtp_agents_config *config, cgtp_agents **out);
/* Cancels every request and joins every thread. */
CGTP_API void cgtp_agents_free(cgtp_agents *agents);
CGTP_API const cgtp_tool_host *cgtp_agents_host(cgtp_agents *agents);
/* Call when the user changes the model. */
CGTP_API cgtp_err cgtp_agents_set_main_model(cgtp_agents *agents, const char *spec);

/*
 * The functions below append the reason of a failure to `why` (may be NULL):
 * CGTP_ERR_NOT_FOUND for an unknown name, CGTP_ERR_BUSY at a limit,
 * CGTP_ERR_UNSUPPORTED for a refused model or budget.
 */
CGTP_API cgtp_err cgtp_agents_start(cgtp_agents *agents, const char *task, const char *model,
                                    char name[CGTP_AGENT_NAME_CAP], cgtp_buf *why);
/* Interrupts a running agent and wakes a finished one. `reset` drops the
 * history and starts over from the task plus `message`. */
CGTP_API cgtp_err cgtp_agents_steer(cgtp_agents *agents, const char *name, const char *message,
                                    int reset, cgtp_buf *why);
CGTP_API cgtp_err cgtp_agents_stop(cgtp_agents *agents, const char *name, cgtp_buf *why);
CGTP_API void cgtp_agents_stop_all(cgtp_agents *agents);

/* Copies up to `cap` entries, oldest first, and returns how many. */
CGTP_API size_t cgtp_agents_roster(cgtp_agents *agents, cgtp_agent_info *out, size_t cap);
/*
 * Appends the last answer (or the error of a failed agent) and fills `info`
 * (may be NULL). Reading the answer of a finished agent marks it collected,
 * which lets a new agent take its place when all places are used.
 */
CGTP_API cgtp_err cgtp_agents_answer(cgtp_agents *agents, const char *name, cgtp_agent_info *info,
                                     cgtp_buf *answer);
CGTP_API const char *cgtp_agent_state_name(cgtp_agent_state state);

/* Blocks until the review arrives; `out` receives it, or why there is none. */
CGTP_API cgtp_err cgtp_agents_duck(cgtp_agents *agents, const char *question,
                                   cgtp_cancel_fn cancelled, void *cancel_data, cgtp_buf *out);
/* The same without blocking: the reviewer is an agent to poll with
 * cgtp_agents_answer(). This is what a UI thread should use. */
CGTP_API cgtp_err cgtp_agents_duck_start(cgtp_agents *agents, const char *question,
                                         char name[CGTP_AGENT_NAME_CAP], cgtp_buf *why);
/* Non-zero for a spec naming a Claude-family model. */
CGTP_API int cgtp_agents_is_claude(const char *spec);

/* Takes usage of finished requests, one model at a time; 0 when none is left. */
CGTP_API int cgtp_agents_poll_usage(cgtp_agents *agents, cgtp_agent_usage *out);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_AGENTS_H */
