/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Configuration: a flat key=value file, overridden by environment
 * variables for sensitive and frequently changed settings.
 *
 *   provider=anthropic
 *   model=claude-sonnet-4-5
 *   max_tokens=4096
 *   theme=dark
 *   streaming=true
 *
 * Environment overrides: ANTHROPIC_API_KEY, ANTHROPIC_BASE_URL,
 * CGTP_PROVIDER, CGTP_MODEL, CGTP_MAX_TOKENS, CGTP_THEME, CGTP_STREAMING,
 * CGTP_DB, CGTP_CONFIG (file location), BRAVE_API_KEY.
 */
#ifndef CGTP_CONFIG_H
#define CGTP_CONFIG_H

#include <stddef.h>

#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CGTP_DEFAULT_MODEL "claude-sonnet-4-5"
#define CGTP_DEFAULT_MAX_TOKENS 4096
#define CGTP_MAX_TOKENS_LIMIT 200000
#define CGTP_DEFAULT_TOOL_TIMEOUT 60

typedef struct cgtp_config {
	char *provider;      /* module suffix: "anthropic" */
	char *model;
	int max_tokens;
	char *theme;         /* "dark" or "light" */
	int streaming;
	int sidebar;         /* show the conversation panel at startup */
	char *api_key;       /* NULL when not configured */
	char *base_url;      /* NULL: provider default */
	char *system_prompt; /* NULL: none */
	char *database;      /* NULL: default location */
	char *clipboard;     /* "auto", "osc52", "xterm", "wayland" or "x11" */
	char *frontend;      /* "tui" or "x11" */
	char *language;      /* "auto", "en" or a catalog name such as "ro" */
	/* Tools are off unless configured. */
	int mcp_brave;
	int mcp_require_sandbox;
	char *brave_api_key;
	char *npx_path;           /* NULL: "npx" from PATH */
	char *mcp_brave_package;  /* NULL: the default package */
	char *mcp_brave_tools;    /* NULL: the default allow list */
	char *tool_interp_python; /* sandboxed launchers, NULL: disabled */
	char *tool_interp_perl;
	char *tool_shell;
	char *selection;          /* copy target, NULL: both */
	int enterprise;           /* no warning about unattended spending */
	int tool_timeout;         /* seconds */
	int thinking_budget;      /* extended thinking tokens, 0: off */
	int session_tools;        /* summary, alerts, stop and subtask tools */
	/* Policy (policy.<key>), applied by cgtp_config_apply_policy(). */
	int policy_restricted;    /* policy.mode=restricted */
	int policy_age;           /* policy.age_rating: 0 none, 1 all ages, 13, 16, 18 */
	int policy_lock_model;    /* /model may not change the model */
	int policy_lock_thinking; /* /think may not change thinking */
	int allow_subtasks;       /* cleared by restricted mode */
	char *tool_modules;       /* comma separated module names, NULL: none */
	/* Lines "<module>.<key>=<value>", passed on to the tool modules. */
	char **extra_keys;
	char **extra_values;
	size_t extra_count;
	int mcp_lazy; /* start MCP servers on first use */
	int mouse;    /* terminal mouse support */
	int web_port;
} cgtp_config;

/* "price.", "budget." and other settings that belong to the program. */
CGTP_API int cgtp_config_is_core_key(const char *key);
/* The value of a dotted setting, or NULL. */
CGTP_API const char *cgtp_config_extra(const cgtp_config *cfg, const char *key);

CGTP_API cgtp_err cgtp_config_defaults(cgtp_config *cfg);
CGTP_API void cgtp_config_free(cgtp_config *cfg);

/*
 * Parses configuration text on top of the current values. On failure the
 * human readable reason (with line number) is written to `errbuf`.
 */
CGTP_API cgtp_err cgtp_config_parse(cgtp_config *cfg, const char *text, size_t len,
                                    char *errbuf, size_t errcap);

/* Loads `path`, or the default location when NULL. A missing default file is not an error. */
CGTP_API cgtp_err cgtp_config_load(cgtp_config *cfg, const char *path, char *errbuf, size_t errcap);

/* Applies environment variable overrides. */
CGTP_API cgtp_err cgtp_config_apply_env(cgtp_config *cfg, char *errbuf, size_t errcap);

/*
 * Turns the policy settings into the effective configuration, after the
 * file and the environment were read: restricted mode removes interpreters,
 * MCP servers, tool modules and subtasks; an age rating adds content rules
 * to the system prompt. Call once.
 */
CGTP_API cgtp_err cgtp_config_apply_policy(cgtp_config *cfg);

/* Config file used when none is given ($CGTP_CONFIG or ~/.cgtp.conf). */
CGTP_API cgtp_err cgtp_config_default_path(char *out, size_t cap);

/* Database file: explicit setting, then ~/.cgtp.db. */
CGTP_API cgtp_err cgtp_config_database_path(const cgtp_config *cfg, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_CONFIG_H */
