/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "process.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define SLICE_MS 50

struct cgtp_proc {
	pid_t pid;
	int fd;
	int reaped;
	int status;
};

static long long mono_ms(void)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return 0;
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void free_env(char **env)
{
	size_t i;

	if (!env)
		return;
	for (i = 0; env[i]; i++)
		free(env[i]);
	free(env);
}

static char **build_env(const cgtp_spawn_options *o)
{
	size_t keep = 0;
	size_t set = 0;
	size_t n = 0;
	size_t i;
	char **env;

	while (o->env_keep && o->env_keep[keep])
		keep++;
	while (o->env_set && o->env_set[set])
		set++;
	env = calloc(keep + set + 1, sizeof *env);
	if (!env)
		return NULL;
	for (i = 0; i < keep; i++) {
		const char *value = getenv(o->env_keep[i]);
		size_t size;

		if (!value)
			continue;
		size = strlen(o->env_keep[i]) + strlen(value) + 2;
		env[n] = malloc(size);
		if (!env[n])
			goto fail;
		snprintf(env[n++], size, "%s=%s", o->env_keep[i], value);
	}
	for (i = 0; i < set; i++) {
		env[n] = malloc(strlen(o->env_set[i]) + 1);
		if (!env[n])
			goto fail;
		strcpy(env[n++], o->env_set[i]);
	}
	return env;

fail:
	free_env(env);
	return NULL;
}

static int plan_files(posix_spawn_file_actions_t *fa, const cgtp_spawn_options *o, int child_fd)
{
	int rc = posix_spawn_file_actions_adddup2(fa, child_fd, 0);

	if (rc)
		return rc;
	if (o->discard_output) {
		rc = posix_spawn_file_actions_addopen(fa, 1, "/dev/null", O_WRONLY, 0);
		if (!rc)
			rc = posix_spawn_file_actions_adddup2(fa, 1, 2);
		return rc;
	}
	rc = posix_spawn_file_actions_adddup2(fa, child_fd, 1);
	if (rc)
		return rc;
	if (o->merge_stderr)
		return posix_spawn_file_actions_adddup2(fa, child_fd, 2);
	return posix_spawn_file_actions_addopen(fa, 2, "/dev/null", O_WRONLY, 0);
}

cgtp_err cgtp_proc_spawn(const cgtp_spawn_options *o, cgtp_proc **out)
{
	posix_spawn_file_actions_t fa;
	posix_spawnattr_t attr;
	int fa_ready = 0;
	int attr_ready = 0;
	int fds[2] = { -1, -1 };
	char **env = NULL;
	cgtp_proc *p = NULL;
	cgtp_err err = CGTP_ERR_IO;
	int rc;

	if (!o || !o->argv || !o->argv[0] || !out)
		return CGTP_ERR_INVALID;
	*out = NULL;
	p = calloc(1, sizeof *p);
	env = build_env(o);
	if (!p || !env) {
		err = CGTP_ERR_NOMEM;
		goto out;
	}
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) != 0)
		goto out;
	if (posix_spawn_file_actions_init(&fa) != 0)
		goto out;
	fa_ready = 1;
	if (posix_spawnattr_init(&attr) != 0)
		goto out;
	attr_ready = 1;
	if (plan_files(&fa, o, fds[1]) != 0 ||
	    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP) != 0 ||
	    posix_spawnattr_setpgroup(&attr, 0) != 0)
		goto out;

	/* posix_spawn() takes non-const arrays but does not modify them. */
	if (o->search_path)
		rc = posix_spawnp(&p->pid, o->argv[0], &fa, &attr, (char *const *)o->argv, env);
	else
		rc = posix_spawn(&p->pid, o->argv[0], &fa, &attr, (char *const *)o->argv, env);
	if (rc != 0) {
		err = rc == ENOENT ? CGTP_ERR_NOT_FOUND : CGTP_ERR_IO;
		goto out;
	}
	p->fd = fds[0];
	fds[0] = -1;
	*out = p;
	p = NULL;
	err = CGTP_OK;

out:
	if (fds[0] >= 0)
		close(fds[0]);
	if (fds[1] >= 0)
		close(fds[1]);
	if (fa_ready)
		posix_spawn_file_actions_destroy(&fa);
	if (attr_ready)
		posix_spawnattr_destroy(&attr);
	free_env(env);
	free(p);
	return err;
}

static int reap(cgtp_proc *p, int block)
{
	int status = 0;
	pid_t got;

	if (p->reaped)
		return 1;
	do {
		got = waitpid(p->pid, &status, block ? 0 : WNOHANG);
	} while (got < 0 && errno == EINTR);
	if (got == 0)
		return 0;
	p->reaped = 1;
	if (got == p->pid && WIFEXITED(status))
		p->status = WEXITSTATUS(status);
	else if (got == p->pid && WIFSIGNALED(status))
		p->status = 128 + WTERMSIG(status);
	else
		p->status = -1;
	return 1;
}

void cgtp_proc_free(cgtp_proc *p)
{
	if (!p)
		return;
	if (p->fd >= 0)
		close(p->fd);
	if (!reap(p, 0)) {
		kill(-p->pid, SIGKILL);
		reap(p, 1);
	}
	free(p);
}

/* Returns the ready events, 0 on timeout or interruption, -1 on failure. */
static int wait_fd(int fd, short events, int timeout_ms)
{
	struct pollfd pfd;
	int rc;

	pfd.fd = fd;
	pfd.events = events;
	pfd.revents = 0;
	rc = poll(&pfd, 1, timeout_ms);
	if (rc < 0)
		return errno == EINTR ? 0 : -1;
	return rc ? pfd.revents : 0;
}

cgtp_err cgtp_proc_write(cgtp_proc *p, const char *data, size_t len, int timeout_ms,
                         cgtp_cancel_fn cancelled, void *userdata)
{
	long long deadline = mono_ms() + timeout_ms;
	size_t off = 0;

	while (off < len) {
		ssize_t n = send(p->fd, data + off, len - off, MSG_NOSIGNAL | MSG_DONTWAIT);

		if (n > 0) {
			off += (size_t)n;
			continue;
		}
		if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
			return CGTP_ERR_IO;
		if (cancelled && cancelled(userdata))
			return CGTP_ERR_CANCELLED;
		if (mono_ms() >= deadline || wait_fd(p->fd, POLLOUT, SLICE_MS) < 0)
			return CGTP_ERR_IO;
	}
	return CGTP_OK;
}

cgtp_err cgtp_proc_read(cgtp_proc *p, char *buf, size_t cap, int timeout_ms, size_t *got, int *eof)
{
	ssize_t n;
	int ready;

	*got = 0;
	*eof = 0;
	ready = wait_fd(p->fd, POLLIN, timeout_ms);
	if (ready < 0)
		return CGTP_ERR_IO;
	if (!ready)
		return CGTP_OK;
	n = recv(p->fd, buf, cap, MSG_DONTWAIT);
	if (n > 0)
		*got = (size_t)n;
	else if (n == 0 || errno == ECONNRESET)
		*eof = 1;
	else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
		return CGTP_ERR_IO;
	return CGTP_OK;
}

static cgtp_err collect(cgtp_buf *out, size_t limit, const char *data, size_t len,
                        cgtp_run_result *result)
{
	size_t room;

	if (!out)
		return CGTP_OK;
	room = out->len < limit ? limit - out->len : 0;
	if (len > room) {
		result->truncated = 1;
		len = room;
	}
	return cgtp_buf_append(out, data, len);
}

cgtp_err cgtp_proc_run(const cgtp_spawn_options *o, const char *input, size_t len, cgtp_buf *out,
                       size_t limit, int timeout_ms, cgtp_cancel_fn cancelled, void *userdata,
                       cgtp_run_result *result)
{
	cgtp_proc *p = NULL;
	long long deadline;
	size_t off = 0;
	int input_open = 1;
	int eof;
	cgtp_err err;

	if (!result)
		return CGTP_ERR_INVALID;
	memset(result, 0, sizeof *result);
	err = cgtp_proc_spawn(o, &p);
	if (err != CGTP_OK)
		return err;
	eof = o->discard_output;
	deadline = mono_ms() + timeout_ms;

	while (err == CGTP_OK) {
		int exited;
		int ready;

		if (input_open && off == len) {
			shutdown(p->fd, SHUT_WR);
			input_open = 0;
		}
		exited = reap(p, 0);
		if (exited && (eof || wait_fd(p->fd, POLLIN, 0) <= 0))
			break;
		if (cancelled && cancelled(userdata)) {
			err = CGTP_ERR_CANCELLED;
			break;
		}
		if (mono_ms() >= deadline) {
			result->timed_out = 1;
			break;
		}
		if (eof && !input_open) {
			poll(NULL, 0, 5);
			continue;
		}
		ready = wait_fd(p->fd, (short)((eof ? 0 : POLLIN) | (input_open ? POLLOUT : 0)), SLICE_MS);
		if (ready < 0) {
			err = CGTP_ERR_IO;
			break;
		}
		if (input_open && (ready & (POLLOUT | POLLERR | POLLHUP))) {
			ssize_t n = send(p->fd, input + off, len - off, MSG_NOSIGNAL | MSG_DONTWAIT);

			if (n > 0)
				off += (size_t)n;
			else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
				off = len;
		}
		if (!eof && (ready & (POLLIN | POLLERR | POLLHUP))) {
			char chunk[4096];
			size_t got = 0;

			err = cgtp_proc_read(p, chunk, sizeof chunk, 0, &got, &eof);
			if (err == CGTP_OK && got)
				err = collect(out, limit, chunk, got, result);
		}
		/* A chatty program that never stops must not outlive the deadline. */
		if (result->truncated)
			break;
	}

	/*
	 * Captured runs leave nothing behind. Discarded ones may legitimately
	 * daemonise (wl-copy keeps serving the selection), so only failures
	 * take their process group down.
	 */
	if (!o->discard_output || result->timed_out || err != CGTP_OK)
		kill(-p->pid, SIGKILL);
	reap(p, 1);
	result->exit_status = p->status;
	cgtp_proc_free(p);
	return err;
}
