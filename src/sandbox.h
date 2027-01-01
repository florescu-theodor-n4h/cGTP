/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Decides whether a configured launcher may run code written by the model.
 * Nothing is trusted on its name or claim alone:
 *
 *  1. The launcher sits in a directory with an executable named "sandbox";
 *     both resolve inside that directory and nobody else can modify them.
 *  2. Run with $0 = __sandbox__, "sandbox" prints a line starting with
 *     "Sandbox enabled w/ " naming a known isolation mechanism.
 *  3. An escape canary runs through the launcher itself: it must not be
 *     able to read a secret file in $HOME nor write into its own
 *     directory, and while running it must be observably isolated.
 *
 * Callers repeat the verification before every execution.
 */
#ifndef CGTP_SANDBOX_H
#define CGTP_SANDBOX_H

#include <stddef.h>

#include "common.h"
#include "process.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum cgtp_interp {
	CGTP_INTERP_PYTHON = 0,
	CGTP_INTERP_PERL,
	CGTP_INTERP_SHELL,
	CGTP_INTERP_COUNT
} cgtp_interp;

#define CGTP_SANDBOX_PATH_MAX 4096

/*
 * On success `resolved` holds the canonical launcher path to execute. On
 * failure `reason` explains the refusal.
 */
CGTP_API cgtp_err cgtp_sandbox_verify(const char *launcher, cgtp_interp interp,
                                      cgtp_cancel_fn cancelled, void *userdata,
                                      char *resolved, size_t resolved_cap,
                                      char *reason, size_t reason_cap);

/* The static part of the verification: paths, ownership and permissions. */
CGTP_API cgtp_err cgtp_sandbox_check_paths(const char *launcher, char *resolved, size_t resolved_cap,
                                           char *dir, size_t dir_cap, char *reason, size_t reason_cap);

/* True for an acceptable first line of the "sandbox" answer. */
CGTP_API int cgtp_sandbox_answer_ok(const char *answer);

/*
 * For helper programs that are not sandboxes (e.g. a hardware bridge): the
 * absolute path must resolve to an executable owned by you or root that
 * nobody else can modify, in a directory chain nobody else can modify.
 */
CGTP_API cgtp_err cgtp_sandbox_trusted_program(const char *path, char *resolved, size_t resolved_cap,
                                               char *reason, size_t reason_cap);

/* The same rules for a directory (captures, firmware). */
CGTP_API cgtp_err cgtp_sandbox_trusted_dir(const char *path, char *resolved, size_t resolved_cap,
                                           char *reason, size_t reason_cap);

/* The canonical absolute name of an existing directory, relative or not. */
CGTP_API cgtp_err cgtp_sandbox_canonical_dir(const char *path, char *resolved, size_t resolved_cap);

/* Non-zero when `path` resolves to a regular file directly inside `dir`
 * (itself resolved); the resolved file goes to `resolved`. */
CGTP_API int cgtp_sandbox_file_in(const char *dir, const char *path, char *resolved,
                                  size_t resolved_cap);

/* Like cgtp_sandbox_file_in() at any depth below `dir`. */
CGTP_API int cgtp_sandbox_file_under(const char *dir, const char *path, char *resolved,
                                     size_t resolved_cap);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_SANDBOX_H */
