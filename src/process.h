/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Child processes through posix_spawn(). This is the only module that uses
 * POSIX; everything that needs an external program goes through it.
 *
 * Programs are started without a shell, with an environment restricted to
 * the variables named by the caller, and in their own process group so a
 * timeout or cancellation also removes their descendants. The child's
 * standard input and output are one socket, so a dead child never raises
 * SIGPIPE in the application.
 */
#ifndef CGTP_PROCESS_H
#define CGTP_PROCESS_H

#include <stddef.h>

#include "common.h"
#include "json.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct cgtp_spawn_options {
	const char *program;         /* file to execute; NULL means argv[0] */
	const char *const *argv;     /* NULL terminated */
	int search_path;             /* non-zero: look argv[0] up in PATH */
	const char *const *env_keep; /* NULL terminated names copied from us */
	const char *const *env_set;  /* NULL terminated "NAME=value", may be NULL */
	int merge_stderr;            /* capture stderr together with stdout */
	int discard_output;          /* send stdout and stderr to /dev/null */
	/* cgtp_proc_run: kill the child if, when it first writes output, it
	 * is not isolated from this process (see cgtp_proc_isolated). */
	int require_isolation;
} cgtp_spawn_options;

typedef struct cgtp_proc cgtp_proc;

CGTP_API cgtp_err cgtp_proc_spawn(const cgtp_spawn_options *options, cgtp_proc **out);

/* Kills the process group if the child is still running, then reaps it. */
CGTP_API void cgtp_proc_free(cgtp_proc *proc);

/* Writes everything, giving up after `timeout_ms` or when cancelled. */
CGTP_API cgtp_err cgtp_proc_write(cgtp_proc *proc, const char *data, size_t len, int timeout_ms,
                                  cgtp_cancel_fn cancelled, void *userdata);

/*
 * Waits up to `timeout_ms` for output. `*got` is 0 when nothing arrived;
 * `*eof` is set once the child closed its output.
 */
CGTP_API cgtp_err cgtp_proc_read(cgtp_proc *proc, char *buf, size_t cap, int timeout_ms,
                                 size_t *got, int *eof);

/*
 * True when every leaf process below (or being) the child differs from us in
 * mount or PID namespace, root directory or seccomp mode, or has already
 * exited. Linux specific; false when /proc cannot be inspected.
 */
CGTP_API int cgtp_proc_isolated(cgtp_proc *proc);

/* Stops this process as Ctrl+Z would (SIGTSTP); returns once resumed. */
CGTP_API void cgtp_proc_suspend_self(void);

/*
 * Runs a program the user asked for on our own terminal and waits for it.
 * Interrupt and quit reach it and not us. Only argv and the environment
 * settings of `options` are used.
 */
CGTP_API cgtp_err cgtp_proc_foreground(const cgtp_spawn_options *options, int *exit_status);

typedef struct cgtp_run_result {
	int exit_status; /* exit code, or 128 + signal number */
	int truncated;   /* output exceeded the limit and was cut */
	int timed_out;
	int unisolated;  /* killed by require_isolation; output is discarded */
} cgtp_run_result;

/*
 * Runs a program to completion: feeds `input` to stdin, collects at most
 * `limit` bytes of output into `out` (may be NULL with discard_output).
 * Returns CGTP_ERR_CANCELLED when cancelled; a timeout is reported in
 * `result` with CGTP_OK.
 */
CGTP_API cgtp_err cgtp_proc_run(const cgtp_spawn_options *options, const char *input, size_t len,
                                cgtp_buf *out, size_t limit, int timeout_ms,
                                cgtp_cancel_fn cancelled, void *userdata,
                                cgtp_run_result *result);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_PROCESS_H */
