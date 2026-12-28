/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * The contract between whoever offers tools to the model (request worker,
 * provider) and whoever implements them (tools, MCP). Neither side links
 * the other.
 *
 * All host functions run on the worker thread and may block; they must
 * poll `cancelled`.
 */
#ifndef CGTP_TOOLHOST_H
#define CGTP_TOOLHOST_H

#include "common.h"
#include "json.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct cgtp_tool_def {
	const char *name;
	const char *description;
	const char *schema_json; /* JSON schema of the input object */
} cgtp_tool_def;

typedef void (*cgtp_notice_fn)(void *userdata, const char *message);

typedef struct cgtp_tool_host {
	void *self;
	/* Gets the tools ready and returns them. Unavailable ones are left
	 * out after reporting why through `notice`. */
	const cgtp_tool_def *(*prepare)(void *self, cgtp_cancel_fn cancelled, void *cancel_data,
	                                cgtp_notice_fn notice, void *notice_data, size_t *count);
	/* Sets `*text` (malloc'd) when the user must approve this call. */
	cgtp_err (*preview)(void *self, const char *name, const char *input_json, char **text);
	/* Runs one call; failures the model should see set `*is_error`. */
	cgtp_err (*call)(void *self, const char *name, const char *input_json, cgtp_cancel_fn cancelled,
	                 void *cancel_data, cgtp_buf *out, int *is_error);
} cgtp_tool_host;

#ifdef __cplusplus
}
#endif

#endif /* CGTP_TOOLHOST_H */
