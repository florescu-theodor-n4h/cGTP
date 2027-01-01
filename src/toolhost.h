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

/*
 * A tool result starting with this, then "<media type>\n<base64 data>", is
 * handed to the model as a picture.
 */
#define CGTP_TOOL_IMAGE_PREFIX "\x1e" "cgtp-image:"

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

/*
 * Loadable tool modules (kind CGTP_MODULE_TOOLS) add hosts to the tool set.
 * The application hands each module its own settings: config lines
 * "<module>.<key>=<value>", with the prefix removed.
 */
#define CGTP_TOOLSET_IFACE_VERSION 2u

typedef struct cgtp_toolset_env {
	const char *const *keys;
	const char *const *values;
	size_t count;
	/* Sandboxed launchers: python, perl, shell; NULL when not configured. */
	const char *launchers[3];
	int timeout_seconds;
	char *errbuf; /* receives the reason when create() fails */
	size_t errcap;
} cgtp_toolset_env;

typedef struct cgtp_toolset_iface {
	const char *name;
	/* `*out` stays valid until destroy(). Runs on the UI thread. */
	cgtp_err (*create)(const cgtp_toolset_env *env, cgtp_tool_host **out);
	void (*destroy)(cgtp_tool_host *host);
	/*
	 * Optional (may be NULL): the user typed "/<name> <args>". Runs on the
	 * UI thread, possibly while the worker is inside call(), so shared
	 * state needs a lock. The reply is shown to the user as plain text.
	 */
	cgtp_err (*command)(cgtp_tool_host *host, const char *args, cgtp_buf *reply);
} cgtp_toolset_iface;

#ifdef __cplusplus
}
#endif

#endif /* CGTP_TOOLHOST_H */
