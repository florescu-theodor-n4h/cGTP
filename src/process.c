/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "process.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define SLICE_MS 50
#define MAX_TREE 256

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
		rc = posix_spawnp(&p->pid, o->program ? o->program : o->argv[0], &fa, &attr,
		                  (char *const *)o->argv, env);
	else
		rc = posix_spawn(&p->pid, o->program ? o->program : o->argv[0], &fa, &attr,
		                 (char *const *)o->argv, env);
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

/* Reads parent and state from /proc/<pid>/stat. */
static int proc_stat(pid_t pid, pid_t *parent, char *state)
{
	char path[64];
	char line[512];
	const char *end;
	long ppid;
	FILE *fp;
	size_t n;

	snprintf(path, sizeof path, "/proc/%ld/stat", (long)pid);
	fp = fopen(path, "r");
	if (!fp)
		return 0;
	n = fread(line, 1, sizeof line - 1, fp);
	fclose(fp);
	line[n] = '\0';
	/* The command name may contain spaces and parentheses. */
	end = strrchr(line, ')');
	if (!end || sscanf(end + 1, " %c %ld", state, &ppid) != 2)
		return 0;
	*parent = (pid_t)ppid;
	return 1;
}

/* Fills `tree` with `root` and its descendants, parents first. */
static size_t process_tree(pid_t root, pid_t *tree, int *leaf)
{
	size_t n = 1;
	size_t i;

	tree[0] = root;
	leaf[0] = 1;
	for (i = 0; i < n; i++) {
		DIR *dir = opendir("/proc");
		struct dirent *e;

		if (!dir)
			return 0;
		while (n < MAX_TREE && (e = readdir(dir)) != NULL) {
			pid_t pid = (pid_t)strtol(e->d_name, NULL, 10);
			pid_t parent;
			char state;

			if (pid > 0 && proc_stat(pid, &parent, &state) && parent == tree[i] && state != 'Z') {
				tree[n] = pid;
				leaf[n] = 1;
				leaf[i] = 0;
				n++;
			}
		}
		closedir(dir);
	}
	return n;
}

static int seccomp_mode(const char *who)
{
	char path[64];
	char line[256];
	int mode = -1;
	FILE *fp;

	snprintf(path, sizeof path, "/proc/%s/status", who);
	fp = fopen(path, "r");
	if (!fp)
		return -1;
	while (fgets(line, sizeof line, fp)) {
		if (sscanf(line, "Seccomp: %d", &mode) == 1)
			break;
	}
	fclose(fp);
	return mode;
}

static int namespace_differs(const char *who, const char *kind)
{
	char path[64];
	char theirs[64];
	char ours[64];
	ssize_t a;
	ssize_t b;

	snprintf(path, sizeof path, "/proc/self/ns/%s", kind);
	b = readlink(path, ours, sizeof ours);
	snprintf(path, sizeof path, "/proc/%s/ns/%s", who, kind);
	a = readlink(path, theirs, sizeof theirs);
	/* Our own unconfined children are always readable to us. */
	if (a < 0)
		return errno == EACCES || errno == EPERM;
	return b > 0 && (a != b || memcmp(ours, theirs, (size_t)a) != 0);
}

static int pid_isolated(pid_t pid)
{
	struct stat ours;
	struct stat theirs;
	char who[32];
	char path[64];
	int mode;

	snprintf(who, sizeof who, "%ld", (long)pid);
	if (namespace_differs(who, "mnt") || namespace_differs(who, "pid"))
		return 1;
	snprintf(path, sizeof path, "/proc/%s/root", who);
	if (stat("/proc/self/root", &ours) == 0 && stat(path, &theirs) == 0 &&
	    (ours.st_dev != theirs.st_dev || ours.st_ino != theirs.st_ino))
		return 1;
	mode = seccomp_mode(who);
	return mode > 0 && mode != seccomp_mode("self");
}

int cgtp_proc_isolated(cgtp_proc *p)
{
	pid_t tree[MAX_TREE];
	int leaf[MAX_TREE];
	int attempt;

	/* A short retry covers a sandbox monitor that is about to exit. */
	for (attempt = 0; attempt < 4; attempt++) {
		size_t n;
		size_t i;
		pid_t parent;
		char state;
		int exposed = 0;

		if (!proc_stat(p->pid, &parent, &state))
			return 0;
		if (state == 'Z')
			return 1;
		n = process_tree(p->pid, tree, leaf);
		if (n == 0)
			return 0;
		for (i = 0; i < n; i++) {
			if (leaf[i] && !pid_isolated(tree[i]) && proc_stat(tree[i], &parent, &state) &&
			    state != 'Z')
				exposed = 1;
		}
		if (!exposed)
			return 1;
		poll(NULL, 0, 10);
	}
	return 0;
}

void cgtp_proc_suspend_self(void)
{
	raise(SIGTSTP);
}

/* Sandboxes may start new sessions, so the group alone is not enough. */
static void kill_all(const cgtp_proc *p)
{
	pid_t tree[MAX_TREE];
	int leaf[MAX_TREE];
	size_t n = p->reaped ? 0 : process_tree(p->pid, tree, leaf);

	while (n > 0)
		kill(tree[--n], SIGKILL);
	kill(-p->pid, SIGKILL);
}

cgtp_err cgtp_proc_foreground(const cgtp_spawn_options *o, int *exit_status)
{
	static const int interrupts[] = { SIGINT, SIGQUIT, SIGTSTP };
	struct sigaction before[3];
	struct sigaction ignore;
	posix_spawnattr_t attr;
	sigset_t defaults;
	char **env;
	pid_t pid = 0;
	pid_t got;
	int status = 0;
	size_t i;
	int rc;

	if (!o || !o->argv || !o->argv[0] || !exit_status)
		return CGTP_ERR_INVALID;
	env = build_env(o);
	if (!env)
		return CGTP_ERR_NOMEM;
	if (posix_spawnattr_init(&attr) != 0) {
		free_env(env);
		return CGTP_ERR_IO;
	}
	memset(&ignore, 0, sizeof ignore);
	ignore.sa_handler = SIG_IGN;
	sigemptyset(&ignore.sa_mask);
	for (i = 0; i < 3; i++)
		sigaction(interrupts[i], &ignore, &before[i]);
	/* The program keeps ignoring Ctrl+Z: nothing could resume it. */
	sigemptyset(&defaults);
	sigaddset(&defaults, SIGINT);
	sigaddset(&defaults, SIGQUIT);
	rc = posix_spawnattr_setsigdefault(&attr, &defaults);
	if (!rc)
		rc = posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGDEF);
	if (!rc)
		rc = posix_spawn(&pid, o->program ? o->program : o->argv[0], NULL, &attr,
		                 (char *const *)o->argv, env);
	if (!rc) {
		for (;;) {
			got = waitpid(pid, &status, WUNTRACED);
			if (got < 0 && errno == EINTR)
				continue;
			if (got == pid && WIFSTOPPED(status)) {
				kill(pid, SIGCONT);
				continue;
			}
			break;
		}
		*exit_status = got == pid && WIFEXITED(status) ? WEXITSTATUS(status) :
		               got == pid && WIFSIGNALED(status) ? 128 + WTERMSIG(status) : -1;
	}
	for (i = 0; i < 3; i++)
		sigaction(interrupts[i], &before[i], NULL);
	posix_spawnattr_destroy(&attr);
	free_env(env);
	return !rc ? CGTP_OK : rc == ENOENT ? CGTP_ERR_NOT_FOUND : CGTP_ERR_IO;
}

void cgtp_proc_free(cgtp_proc *p)
{
	if (!p)
		return;
	if (p->fd >= 0)
		close(p->fd);
	if (!reap(p, 0)) {
		kill_all(p);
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
	int checked = 0;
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
			if (err == CGTP_OK && got && o->require_isolation && !checked) {
				checked = 1;
				if (!reap(p, 0) && !cgtp_proc_isolated(p)) {
					result->unisolated = 1;
					if (out)
						cgtp_buf_reset(out);
					break;
				}
			}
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
		kill_all(p);
	reap(p, 1);
	result->exit_status = p->status;
	cgtp_proc_free(p);
	return err;
}
