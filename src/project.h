/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Files of one project directory, as model driven tools may touch them.
 * Names are relative, may not climb out (also not through links), and files
 * that usually hold secrets or drive other programs are off limits.
 */
#ifndef CGTP_PROJECT_H
#define CGTP_PROJECT_H

#include <stddef.h>

#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CGTP_PROJECT_PATH_MAX 4096
#define CGTP_PROJECT_FILE_MAX (256u * 1024u)

/* Canonical project directory; it must be owned by you and not writable by
 * others. */
CGTP_API cgtp_err cgtp_project_root(const char *dir, char *root, size_t cap, char *reason,
                                    size_t reason_cap);

/* Non-zero for a name a tool may use. */
CGTP_API int cgtp_project_name_ok(const char *name);

/* `*data` is malloc'd text. */
CGTP_API cgtp_err cgtp_project_read(const char *root, const char *name, char **data, size_t *len,
                                    char *reason, size_t reason_cap);

/* Creates or replaces a file; its directory must already exist. */
CGTP_API cgtp_err cgtp_project_write(const char *root, const char *name, const char *data,
                                     size_t len, char *reason, size_t reason_cap);

/*
 * A scope is a file name or a directory ending in '/'. True when `name` is
 * the scope or lies below it.
 */
CGTP_API int cgtp_project_in_scope(const char *scope, const char *name);
CGTP_API int cgtp_project_scopes_overlap(const char *a, const char *b);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_PROJECT_H */
