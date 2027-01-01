/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Minimal Model Context Protocol client over stdio: initialise, list tools
 * and call them. Only tools named in the caller's allow list are exposed or
 * callable. All calls block and belong on a worker thread.
 */
#ifndef CGTP_MCP_H
#define CGTP_MCP_H

#include "process.h"
#include "toolhost.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct cgtp_mcp cgtp_mcp;

typedef struct cgtp_mcp_options {
	cgtp_spawn_options spawn;
	const char *allow;     /* comma separated tool names */
	int start_timeout_ms;
	int call_timeout_ms;
	int require_isolation; /* refuse a server that is not sandboxed */
} cgtp_mcp_options;

/* Starts the server and fetches its tools. `errbuf` receives the reason. */
CGTP_API cgtp_err cgtp_mcp_start(const cgtp_mcp_options *options, cgtp_cancel_fn cancelled,
                                 void *userdata, cgtp_mcp **out, char *errbuf, size_t errcap);
CGTP_API void cgtp_mcp_free(cgtp_mcp *mcp);

/* Valid until cgtp_mcp_free(). */
CGTP_API const cgtp_tool_def *cgtp_mcp_tools(const cgtp_mcp *mcp, size_t *count);

/* Non-zero once the connection is unusable. */
CGTP_API int cgtp_mcp_dead(const cgtp_mcp *mcp);

/* Text of the result is appended to `out`; tool failures set `*is_error`. */
CGTP_API cgtp_err cgtp_mcp_call(cgtp_mcp *mcp, const char *name, const char *input_json,
                                cgtp_cancel_fn cancelled, void *userdata, cgtp_buf *out,
                                int *is_error);

/* Non-zero when `name` is an entry of the comma separated `list`. */
CGTP_API int cgtp_mcp_allowed(const char *list, const char *name);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_MCP_H */
