/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Tool module for small machine learning loops; the algorithms live in
 * learn.c.
 *
 *  ml_linear_fit   ridge / least squares regression, computed here
 *  ml_q_learning   Q-learning on the model printed by an environment
 *                  program written by the model (a game, a simulation).
 *                  The program runs once, only through a verified sandbox
 *                  launcher, after the user approved it, and must stay
 *                  isolated; its output is all cgtp uses.
 *
 * Settings (ml.<key>): max_seconds=N (default: tool_timeout).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "learn.h"
#include "module.h"
#include "process.h"
#include "sandbox.h"
#include "toolhost.h"

#define MODEL_LIMIT (8u * 1024u * 1024u)

static const char *const interp_names[3] = { "python", "perl", "shell" };

struct ml {
	cgtp_tool_host host; /* first member: the host pointer is the module state */
	char *launchers[3];
	int max_seconds;
	cgtp_tool_def defs[2];
	size_t ndefs;
};

static const char linear_schema[] =
	"{\"type\":\"object\",\"properties\":{"
	"\"x\":{\"type\":\"array\",\"items\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}}},"
	"\"y\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},"
	"\"ridge\":{\"type\":\"number\"},\"intercept\":{\"type\":\"boolean\"}},"
	"\"required\":[\"x\",\"y\"]}";

static const char q_schema[] =
	"{\"type\":\"object\",\"properties\":{"
	"\"code\":{\"type\":\"string\",\"description\":\"Program that prints the environment "
	"model: 'start S' and lines 'T s a p s2 r done'\"},"
	"\"interpreter\":{\"type\":\"string\",\"enum\":[\"python\",\"perl\",\"shell\"]},"
	"\"episodes\":{\"type\":\"integer\"},\"max_steps\":{\"type\":\"integer\"},"
	"\"alpha\":{\"type\":\"number\"},\"gamma\":{\"type\":\"number\"},"
	"\"epsilon\":{\"type\":\"number\"},\"seed\":{\"type\":\"integer\"}},"
	"\"required\":[\"code\",\"interpreter\"]}";

static int interp_index(const char *name)
{
	int i;

	for (i = 0; name && i < 3; i++) {
		if (strcmp(name, interp_names[i]) == 0)
			return i;
	}
	return -1;
}

static cgtp_err q_learning(struct ml *m, const cgtp_json *in, cgtp_cancel_fn cancelled,
                           void *cancel_data, cgtp_buf *out, int *is_error)
{
	static const char *const keep[] = { "PATH", "HOME", "LANG", "LC_ALL", "TMPDIR", NULL };
	int interp = interp_index(cgtp_json_string(cgtp_json_get(in, "interpreter"), NULL));
	size_t len = 0;
	const char *code = cgtp_json_string(cgtp_json_get(in, "code"), &len);
	char resolved[CGTP_SANDBOX_PATH_MAX];
	char reason[512];
	const char *argv[2];
	cgtp_spawn_options o = { 0 };
	cgtp_run_result res;
	cgtp_buf model;
	cgtp_err err;

	*is_error = 1;
	if (interp < 0 || !m->launchers[interp])
		return cgtp_buf_append_str(out, "Refused: that interpreter has no sandbox configured");
	if (!code || len == 0 || strlen(code) != len)
		return cgtp_buf_append_str(out, "Refused: code is required");
	/* Checked again now: the jail may have changed since it was configured. */
	err = cgtp_sandbox_verify(m->launchers[interp], (cgtp_interp)interp, cancelled, cancel_data,
	                          resolved, sizeof resolved, reason, sizeof reason);
	if (err != CGTP_OK) {
		if (err == CGTP_ERR_CANCELLED)
			return err;
		err = cgtp_buf_append_str(out, "Refused: ");
		return err == CGTP_OK ? cgtp_buf_append_str(out, reason) : err;
	}
	argv[0] = resolved;
	argv[1] = NULL;
	o.argv = argv;
	o.env_keep = keep;
	o.require_isolation = 1;
	cgtp_buf_init(&model);
	err = cgtp_proc_run(&o, code, len, &model, MODEL_LIMIT, m->max_seconds * 1000, cancelled,
	                    cancel_data, &res);
	if (err == CGTP_OK && (res.unisolated || res.timed_out || res.truncated || res.exit_status)) {
		char line[128];

		snprintf(line, sizeof line, "The environment program failed: %s (exit status %d)",
		         res.unisolated ? "not isolated" : res.timed_out ? "time limit" :
		         res.truncated ? "output too large" : "error", res.exit_status);
		err = cgtp_buf_append_str(out, line);
		/* The program's own output helps the model fix it. */
		if (err == CGTP_OK && model.len && !res.unisolated) {
			err = cgtp_buf_append_str(out, "\n");
			if (err == CGTP_OK)
				err = cgtp_buf_append(out, model.data, model.len < 2000 ? model.len : 2000);
		}
	} else if (err == CGTP_OK) {
		err = cgtp_ml_q_learning(model.data ? model.data : "", model.len, in, out, is_error);
	}
	cgtp_buf_free(&model);
	return err;
}

static const cgtp_tool_def *ml_prepare(void *self, cgtp_cancel_fn cancelled, void *cancel_data,
                                       cgtp_notice_fn notice, void *notice_data, size_t *count)
{
	struct ml *m = self;

	(void)cancelled;
	(void)cancel_data;
	(void)notice;
	(void)notice_data;
	*count = m->ndefs;
	return m->defs;
}

/* Running the environment executes code, so the user sees it first. */
static cgtp_err ml_preview(void *self, const char *name, const char *input, char **text)
{
	struct ml *m = self;
	cgtp_json *in = NULL;
	const char *code;
	size_t len = 0;
	int interp;
	size_t size;

	*text = NULL;
	if (strcmp(name, "ml_q_learning") != 0)
		return CGTP_OK;
	if (cgtp_json_parse(input, strlen(input), &in) != CGTP_OK)
		return CGTP_ERR_PARSE;
	code = cgtp_json_string(cgtp_json_get(in, "code"), &len);
	interp = interp_index(cgtp_json_string(cgtp_json_get(in, "interpreter"), NULL));
	if (code && interp >= 0 && m->launchers[interp]) {
		size = len + strlen(m->launchers[interp]) + 128;
		*text = malloc(size);
		if (*text)
			snprintf(*text, size, "Environment for Q-learning (limit %d s)\nLauncher: %s\n\n%s",
			         m->max_seconds, m->launchers[interp], code);
	}
	cgtp_json_free(in);
	return code && interp >= 0 && m->launchers[interp] && !*text ? CGTP_ERR_NOMEM : CGTP_OK;
}

static cgtp_err ml_call(void *self, const char *name, const char *input, cgtp_cancel_fn cancelled,
                        void *cancel_data, cgtp_buf *out, int *is_error)
{
	struct ml *m = self;
	cgtp_json *in = NULL;
	cgtp_err err;

	*is_error = 1;
	if (cgtp_json_parse(input, strlen(input), &in) != CGTP_OK)
		return cgtp_buf_append_str(out, "Refused: invalid input");
	if (strcmp(name, "ml_linear_fit") == 0)
		err = cgtp_ml_linear_fit(in, out, is_error);
	else if (strcmp(name, "ml_q_learning") == 0)
		err = q_learning(m, in, cancelled, cancel_data, out, is_error);
	else
		err = cgtp_buf_append_str(out, "Refused: unknown tool");
	cgtp_json_free(in);
	return err;
}

static void ml_destroy(cgtp_tool_host *host)
{
	struct ml *m = (struct ml *)host;
	int i;

	if (!m)
		return;
	for (i = 0; i < 3; i++)
		free(m->launchers[i]);
	free(m);
}

static cgtp_err ml_create(const cgtp_toolset_env *env, cgtp_tool_host **out)
{
	struct ml *m = calloc(1, sizeof *m);
	size_t i;
	int any = 0;

	*out = NULL;
	if (!m)
		return CGTP_ERR_NOMEM;
	m->max_seconds = env->timeout_seconds > 0 ? env->timeout_seconds : 60;
	for (i = 0; i < env->count; i++) {
		char *end;
		long v = strtol(env->values[i], &end, 10);

		if (strcmp(env->keys[i], "max_seconds") != 0 || *end || v < 1 || v > 3600) {
			if (env->errbuf && env->errcap)
				snprintf(env->errbuf, env->errcap,
				         "unknown or invalid setting ml.%s (only max_seconds=1..3600)",
				         env->keys[i]);
			free(m);
			return CGTP_ERR_PARSE;
		}
		m->max_seconds = (int)v;
	}
	for (i = 0; i < 3; i++) {
		if (!env->launchers[i] || !*env->launchers[i])
			continue;
		m->launchers[i] = malloc(strlen(env->launchers[i]) + 1);
		if (!m->launchers[i]) {
			ml_destroy(&m->host);
			return CGTP_ERR_NOMEM;
		}
		strcpy(m->launchers[i], env->launchers[i]);
		any = 1;
	}
	m->defs[0].name = "ml_linear_fit";
	m->defs[0].description = "Fit y ~ x by (ridge) least squares; returns weights, RMSE and R^2.";
	m->defs[0].schema_json = linear_schema;
	m->ndefs = 1;
	if (any) {
		m->defs[1].name = "ml_q_learning";
		m->defs[1].description =
			"Reinforcement learning: write a program (run in the user's sandbox after "
			"approval) that prints an environment model, a line 'start S' and lines "
			"'T s a p s2 r done' (state, action, probability, next state, reward, 0/1); "
			"states < 4096, actions < 16, probabilities per (s,a) sum to 1. Runs Q-learning "
			"episodes on it and compares with the optimal policy.";
		m->defs[1].schema_json = q_schema;
		m->ndefs = 2;
	}
	m->host.self = m;
	m->host.prepare = ml_prepare;
	m->host.preview = ml_preview;
	m->host.call = ml_call;
	*out = &m->host;
	return CGTP_OK;
}

static const cgtp_toolset_iface ml_iface = { "ml", ml_create, ml_destroy, NULL };

static const cgtp_module_info ml_info = {
	CGTP_MODULE_ABI_VERSION,
	CGTP_MODULE_TOOLS,
	"tools_ml",
	CGTP_TOOLSET_IFACE_VERSION,
	NULL,
	NULL,
	&ml_iface
};

CGTP_MODULE_ENTRY(&ml_info)
