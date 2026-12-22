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
 * CGTP_DB, CGTP_CONFIG (file location).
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
} cgtp_config;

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

/* Config file used when none is given ($CGTP_CONFIG or ~/.cgtp.conf). */
CGTP_API cgtp_err cgtp_config_default_path(char *out, size_t cap);

/* Database file: explicit setting, then ~/.cgtp.db. */
CGTP_API cgtp_err cgtp_config_database_path(const cgtp_config *cfg, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_CONFIG_H */
