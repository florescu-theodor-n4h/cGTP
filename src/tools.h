/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * The tools the model may use, as configured by the user: an allow listed
 * MCP search server and interpreters behind a verified sandbox. The set is
 * closed; names outside it are refused.
 *
 * The host is driven from one thread at a time (the request worker).
 */
#ifndef CGTP_TOOLS_H
#define CGTP_TOOLS_H

#include "toolhost.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CGTP_DEFAULT_BRAVE_PACKAGE "@brave/brave-search-mcp-server"
#define CGTP_DEFAULT_BRAVE_TOOLS \
	"brave_web_search,brave_local_search,brave_video_search,brave_image_search," \
	"brave_news_search,brave_summarizer,brave_llm_context,brave_place_search"

typedef struct cgtp_tools cgtp_tools;

/* Zero initialised means every tool is off. NULL strings select defaults. */
typedef struct cgtp_tools_options {
	int mcp_brave;
	int mcp_require_sandbox;
	const char *brave_api_key;
	const char *npx_path;
	const char *brave_package;
	const char *brave_tools; /* allow list */
	const char *interp_python;
	const char *interp_perl;
	const char *shell;
	int timeout_seconds;
	int keep_empty; /* create the set even with no built-in tool, for modules */
	int lazy_mcp;   /* start the server only when the model first calls it */
} cgtp_tools_options;

/* Copies what it needs. `*out` is NULL when no tool is enabled. */
CGTP_API cgtp_err cgtp_tools_new(const cgtp_tools_options *options, cgtp_tools **out);
CGTP_API void cgtp_tools_free(cgtp_tools *tools);
CGTP_API const cgtp_tool_host *cgtp_tools_host(cgtp_tools *tools);

/* Offers a catalog of an earlier run without starting the server. Call once,
 * before the first request. */
CGTP_API void cgtp_tools_set_catalog(cgtp_tools *tools, const char *catalog);
/*
 * The tools the MCP server listed, when it was just queried, for the caller
 * to keep; free() it. NULL otherwise. Call while no request is running.
 */
CGTP_API char *cgtp_tools_take_catalog(cgtp_tools *tools);

/*
 * Adds the tools of a module (borrowed until cgtp_tools_free). Names that
 * clash with tools already offered are dropped with a notice.
 */
CGTP_API cgtp_err cgtp_tools_add_host(cgtp_tools *tools, const cgtp_tool_host *host);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_TOOLS_H */
