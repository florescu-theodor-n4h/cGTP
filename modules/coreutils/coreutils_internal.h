/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Shared between the parts of the coreutils tool module.
 */
#ifndef CGTP_COREUTILS_INTERNAL_H
#define CGTP_COREUTILS_INTERNAL_H

#include <stddef.h>
#include <time.h>

#include "json.h"
#include "project.h"
#include "toolhost.h"

#define CU_OUTPUT_LIMIT (48u * 1024u)
#define CU_WALK_LIMIT (1024u * 1024u)
#define CU_REL_MAX 1100

enum cu_program {
	CU_FIND, CU_CP, CU_MV, CU_RM, CU_RMDIR, CU_MKDIR, CU_CHMOD, CU_NPROGRAMS
};

struct coreutils {
	cgtp_tool_host host;
	int on;
	int timeout_ms;
	char project[CGTP_PROJECT_PATH_MAX];
	char program[CU_NPROGRAMS][256];
	/* What the last preview showed; a change runs only when it still
	 * matches, so nothing is written that the user was not asked about. */
	int pending;
	unsigned long long fingerprint;
};

/* One tool call. */
struct cu_call {
	struct coreutils *cu;
	const cgtp_json *in;
	cgtp_cancel_fn cancelled;
	void *cancel_data;
	cgtp_buf *out;
	int *is_error;
};

struct cu_entry {
	const char *path; /* relative to the walked directory */
	const char *time;
	unsigned long long size;
	char type; /* as find's %y */
};

struct cu_walk {
	char dir[CU_REL_MAX]; /* resolved, relative to the project; may be "" */
	cgtp_buf raw;
	struct cu_entry *entries;
	size_t count;
	int truncated;
};

/* coreutils.c */
cgtp_err cu_refuse(struct cu_call *c, const char *why, const char *name);
cgtp_err cu_printf(cgtp_buf *out, const char *fmt, ...);
const char *cu_string(const cgtp_json *in, const char *key);
long cu_number(const cgtp_json *in, const char *key, long fallback, long low, long high);
int cu_flag(const cgtp_json *in, const char *key, int fallback);
int cu_full(const struct coreutils *cu, const char *rel, char *out, size_t cap);
/* An existing directory inside the project; "" and "." are the project.
 * `resolved` receives its name relative to the project. */
int cu_dir(const struct coreutils *cu, const char *rel, char *resolved, size_t cap);
/* An existing regular file that tools may read. */
int cu_file(const struct coreutils *cu, const char *rel, char *full, size_t cap);
/* Runs argv with the trusted program `p`; fails on a non-zero status. */
cgtp_err cu_run(struct cu_call *c, enum cu_program p, const char *const *argv, cgtp_buf *out,
                size_t limit, int *status, int *truncated);

/* files.c */
/* `expr` is appended to find's arguments after the depth limits. */
cgtp_err cu_walk(struct cu_call *c, const char *dir, long maxdepth, const char *const *expr,
                 struct cu_walk *w);
void cu_walk_free(struct cu_walk *w);
/* The project relative name of an entry, or zero when it is off limits. */
int cu_entry_name(const struct cu_walk *w, const struct cu_entry *e, char *out, size_t cap);
cgtp_err cu_files_tool(struct cu_call *c, const char *name, int *handled);

/* text.c */
cgtp_err cu_text_tool(struct cu_call *c, const char *name, int *handled);
/* Loads a project text file; on refusal reports it and returns zero. */
int cu_load(struct cu_call *c, const char *rel, char **data, size_t *len, cgtp_err *err);
/* The new content of one file under the call's pattern and replacement;
 * `*after` is malloc'd. Returns zero after reporting a refusal. */
int cu_replaced(struct cu_call *c, const char *before, size_t len, char **after,
                size_t *after_len, cgtp_err *err);

/* write.c */
int cu_is_write(const char *name);
cgtp_err cu_write_preview(struct cu_call *c, const char *name, const char *input, char **text);
cgtp_err cu_write_call(struct cu_call *c, const char *name, const char *input);

#endif /* CGTP_COREUTILS_INTERNAL_H */
