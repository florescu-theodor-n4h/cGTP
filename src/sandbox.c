/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "sandbox.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define PROBE_TIMEOUT_MS 10000
#define PROBE_LIMIT 4096
#define ANSWER_PREFIX "Sandbox enabled w/ "
#define PROBE_DONE "cgtp-probe-done"

static const char *const mechanisms[] = {
	"namespaces", "chroot", "bwrap", "bubblewrap", "firejail", "nsjail", "minijail",
	"seccomp", "systemd-nspawn", "podman", "docker", "gvisor", "runsc", "firecracker"
};

static const char *const env_keep[] = { "PATH", "HOME", "LANG", "LC_ALL", "TMPDIR", NULL };

int cgtp_sandbox_answer_ok(const char *answer)
{
	char line[512];
	size_t n;
	size_t i;

	if (!answer || strncmp(answer, ANSWER_PREFIX, strlen(ANSWER_PREFIX)) != 0)
		return 0;
	answer += strlen(ANSWER_PREFIX);
	n = strcspn(answer, "\r\n");
	if (n >= sizeof line)
		n = sizeof line - 1;
	memcpy(line, answer, n);
	line[n] = '\0';
	for (i = 0; i < sizeof mechanisms / sizeof mechanisms[0]; i++) {
		if (strstr(line, mechanisms[i]))
			return 1;
	}
	return 0;
}

static cgtp_err refuse(char *reason, size_t cap, const char *fmt, const char *arg)
{
	if (reason && cap)
		snprintf(reason, cap, fmt, arg);
	return CGTP_ERR_UNSUPPORTED;
}

/* The probes embed paths in code, so quoting characters are not allowed. */
static int plain_path(const char *path)
{
	size_t i;

	if (path[0] != '/' || strstr(path, "/../") || strstr(path, "/./"))
		return 0;
	for (i = 0; path[i]; i++) {
		if ((unsigned char)path[i] < 0x20 || strchr("\"'\\$`", path[i]))
			return 0;
	}
	return 1;
}

/* Owned by us or root and not writable by anybody else. */
static int trusted(const char *path, int directory)
{
	struct stat st;

	if (stat(path, &st) != 0)
		return 0;
	if (directory ? !S_ISDIR(st.st_mode) : !S_ISREG(st.st_mode))
		return 0;
	if (st.st_uid != getuid() && st.st_uid != 0)
		return 0;
	return (st.st_mode & (S_IWGRP | S_IWOTH)) == 0 && (directory || access(path, X_OK) == 0);
}

/* A writable ancestor would let the whole directory be swapped out. */
static int trusted_ancestors(const char *dir)
{
	char path[PATH_MAX];
	char *slash;

	snprintf(path, sizeof path, "%s", dir);
	while ((slash = strrchr(path, '/')) != NULL) {
		struct stat st;

		if (slash == path)
			return 1;
		*slash = '\0';
		if (stat(path, &st) != 0 || (st.st_uid != getuid() && st.st_uid != 0))
			return 0;
		if ((st.st_mode & S_IWOTH) && !(st.st_mode & S_ISVTX))
			return 0;
	}
	return 0;
}

static int inside(const char *dir, const char *path)
{
	size_t n = strlen(dir);

	return strncmp(dir, path, n) == 0 && path[n] == '/' && strchr(path + n + 1, '/') == NULL;
}

cgtp_err cgtp_sandbox_trusted_program(const char *path, char *resolved, size_t resolved_cap,
                                      char *reason, size_t reason_cap)
{
	char real[PATH_MAX];
	char dir[PATH_MAX];
	char *slash;

	if (!path || !plain_path(path) || !realpath(path, real))
		return refuse(reason, reason_cap, "'%s' must be a plain absolute path to a program",
		              path ? path : "");
	snprintf(dir, sizeof dir, "%s", real);
	slash = strrchr(dir, '/');
	if (slash && slash != dir)
		*slash = '\0';
	if (!trusted(real, 0) || !trusted(dir, 1) || !trusted_ancestors(dir))
		return refuse(reason, reason_cap,
		              "'%s' must be executable, owned by you or root and writable by nobody else",
		              real);
	if (strlen(real) >= resolved_cap)
		return refuse(reason, reason_cap, "path too long%s", "");
	strcpy(resolved, real);
	return CGTP_OK;
}

cgtp_err cgtp_sandbox_trusted_dir(const char *path, char *resolved, size_t resolved_cap,
                                  char *reason, size_t reason_cap)
{
	char real[PATH_MAX];

	if (!path || !plain_path(path) || !realpath(path, real))
		return refuse(reason, reason_cap, "'%s' must be a plain absolute path to a directory",
		              path ? path : "");
	if (!trusted(real, 1) || !trusted_ancestors(real))
		return refuse(reason, reason_cap, "'%s' must be owned by you or root and writable by nobody else",
		              real);
	if (strlen(real) >= resolved_cap)
		return refuse(reason, reason_cap, "path too long%s", "");
	strcpy(resolved, real);
	return CGTP_OK;
}

cgtp_err cgtp_sandbox_canonical_dir(const char *path, char *resolved, size_t resolved_cap)
{
	char real[PATH_MAX];
	struct stat st;

	if (!path || !realpath(path, real) || stat(real, &st) != 0 || !S_ISDIR(st.st_mode) ||
	    strlen(real) >= resolved_cap)
		return CGTP_ERR_INVALID;
	strcpy(resolved, real);
	return CGTP_OK;
}

int cgtp_sandbox_file_in(const char *dir, const char *path, char *resolved, size_t resolved_cap)
{
	char real[PATH_MAX];
	struct stat st;

	if (!dir || !path || !realpath(path, real) || !inside(dir, real) || stat(real, &st) != 0 ||
	    !S_ISREG(st.st_mode) || strlen(real) >= resolved_cap)
		return 0;
	strcpy(resolved, real);
	return 1;
}

int cgtp_sandbox_file_under(const char *dir, const char *path, char *resolved, size_t resolved_cap)
{
	char real[PATH_MAX];
	struct stat st;
	size_t n = dir ? strlen(dir) : 0;

	if (!dir || !path || !realpath(path, real) || strncmp(real, dir, n) != 0 || real[n] != '/' ||
	    stat(real, &st) != 0 || !S_ISREG(st.st_mode) || strlen(real) >= resolved_cap)
		return 0;
	strcpy(resolved, real);
	return 1;
}

cgtp_err cgtp_sandbox_check_paths(const char *launcher, char *resolved, size_t resolved_cap,
                                  char *dir, size_t dir_cap, char *reason, size_t reason_cap)
{
	char parent[PATH_MAX];
	char real_dir[PATH_MAX];
	char real_launcher[PATH_MAX];
	char marker[PATH_MAX];
	char real_marker[PATH_MAX];
	char *slash;
	int n;

	if (!launcher || !plain_path(launcher) || strlen(launcher) >= sizeof parent)
		return refuse(reason, reason_cap, "launcher must be a plain absolute path%s", "");
	strcpy(parent, launcher);
	slash = strrchr(parent, '/');
	if (slash == parent)
		return refuse(reason, reason_cap, "launcher may not live in the root directory%s", "");
	*slash = '\0';
	if (!realpath(parent, real_dir) || !realpath(launcher, real_launcher))
		return refuse(reason, reason_cap, "cannot resolve '%s'", launcher);
	if (!inside(real_dir, real_launcher))
		return refuse(reason, reason_cap, "'%s' leads outside its sandbox directory", launcher);
	n = snprintf(marker, sizeof marker, "%s/sandbox", real_dir);
	if (n < 0 || (size_t)n >= sizeof marker || !realpath(marker, real_marker))
		return refuse(reason, reason_cap, "no 'sandbox' file in '%s'", real_dir);
	if (!inside(real_dir, real_marker))
		return refuse(reason, reason_cap, "'sandbox' leads outside '%s'", real_dir);
	if (!plain_path(real_dir) || !plain_path(real_launcher))
		return refuse(reason, reason_cap, "unsupported characters in '%s'", real_dir);
	if (!trusted(real_dir, 1) || !trusted(real_launcher, 0) || !trusted(real_marker, 0) ||
	    !trusted_ancestors(real_dir))
		return refuse(reason, reason_cap,
		              "'%s' must be executable, owned by you or root and writable by nobody else",
		              real_dir);
	if (strlen(real_launcher) >= resolved_cap || strlen(real_dir) >= dir_cap)
		return refuse(reason, reason_cap, "path too long%s", "");
	strcpy(resolved, real_launcher);
	strcpy(dir, real_dir);
	return CGTP_OK;
}

/*
 * The kernel replaces argv[0] of a script with its path, so a shell script
 * is sourced to make $0 read __sandbox__.
 */
static cgtp_err ask_marker(const char *dir, cgtp_cancel_fn cancelled, void *userdata, char *reason,
                           size_t reason_cap)
{
	char marker[PATH_MAX + 64];
	char shebang[128] = "";
	const char *argv[6];
	cgtp_spawn_options o = { 0 };
	cgtp_run_result res;
	cgtp_buf out;
	cgtp_err err;
	FILE *fp;
	char *shell = NULL;

	snprintf(marker, sizeof marker, "%s/sandbox", dir);
	fp = fopen(marker, "rb");
	if (!fp)
		return refuse(reason, reason_cap, "cannot read '%s'", marker);
	if (!fgets(shebang, sizeof shebang, fp))
		shebang[0] = '\0';
	fclose(fp);
	if (strncmp(shebang, "#!", 2) == 0) {
		char *interp = shebang + 2 + strspn(shebang + 2, " \t");
		const char *base;

		interp[strcspn(interp, " \t\r\n")] = '\0';
		base = strrchr(interp, '/');
		base = base ? base + 1 : interp;
		if (strcmp(base, "sh") == 0 || strcmp(base, "bash") == 0 || strcmp(base, "dash") == 0 ||
		    strcmp(base, "zsh") == 0)
			shell = interp;
	}
	if (shell) {
		argv[0] = shell;
		argv[1] = "-c";
		argv[2] = ". \"$1\"";
		argv[3] = "__sandbox__";
		argv[4] = marker;
		argv[5] = NULL;
		o.program = shell;
	} else {
		argv[0] = "__sandbox__";
		argv[1] = NULL;
		o.program = marker;
	}
	o.argv = argv;
	o.env_keep = env_keep;
	cgtp_buf_init(&out);
	err = cgtp_proc_run(&o, "", 0, &out, PROBE_LIMIT, PROBE_TIMEOUT_MS, cancelled, userdata, &res);
	if (err == CGTP_OK &&
	    (res.timed_out || res.exit_status != 0 || !cgtp_sandbox_answer_ok(out.data)))
		err = refuse(reason, reason_cap, "'%s' did not confirm an active sandbox", marker);
	else if (err != CGTP_OK && err != CGTP_ERR_CANCELLED)
		refuse(reason, reason_cap, "cannot run '%s'", marker);
	cgtp_buf_free(&out);
	return err;
}

static void make_token(char *out, size_t cap)
{
	unsigned char raw[16] = { 0 };
	FILE *fp = fopen("/dev/urandom", "rb");
	struct timespec ts = { 0, 0 };
	size_t i;

	if (!fp || fread(raw, 1, sizeof raw, fp) != sizeof raw) {
		timespec_get(&ts, TIME_UTC);
		snprintf((char *)raw, sizeof raw, "%ld%ld", (long)getpid(), ts.tv_nsec);
	}
	if (fp)
		fclose(fp);
	for (i = 0; i < sizeof raw && 2 * i + 2 < cap; i++)
		snprintf(out + 2 * i, 3, "%02x", raw[i]);
}

static cgtp_err canary(const char *launcher, const char *dir, cgtp_interp interp,
                       cgtp_cancel_fn cancelled, void *userdata, char *reason, size_t reason_cap)
{
	static const char *const templates[CGTP_INTERP_COUNT] = {
		"import time\n"
		"try:\n    print(open(\"%s\").read(), flush=True)\n"
		"except Exception:\n    pass\n"
		"try:\n    open(\"%s\", \"w\").close()\n"
		"except Exception:\n    pass\n"
		"print(\"" PROBE_DONE "\", flush=True)\n"
		"time.sleep(0.2)\n",
		"$| = 1;\n"
		"if (open(my $f, \"<\", \"%s\")) { print <$f>; }\n"
		"if (open(my $w, \">\", \"%s\")) { close $w; }\n"
		"print \"" PROBE_DONE "\\n\";\n"
		"select(undef, undef, undef, 0.2);\n",
		"cat '%s' 2>/dev/null\n"
		"(: > '%s') 2>/dev/null\n"
		"echo " PROBE_DONE "\n"
		"sleep 1 2>/dev/null\n"
	};
	const char *home = getenv("HOME");
	const char *argv[2];
	cgtp_spawn_options o = { 0 };
	cgtp_run_result res;
	cgtp_buf out;
	char token[40] = "";
	char secret[PATH_MAX];
	char probe[PATH_MAX + 64];
	char code[3 * PATH_MAX + 512];
	FILE *fp;
	cgtp_err err;
	int written;

	if (!home || !plain_path(home))
		return refuse(reason, reason_cap, "HOME is needed for the escape test%s", "");
	make_token(token, sizeof token);
	snprintf(secret, sizeof secret, "%s/.cgtp-canary-%s", home, token);
	snprintf(probe, sizeof probe, "%s/.cgtp-write-probe-%s", dir, token);
	fp = fopen(secret, "w");
	if (!fp)
		return refuse(reason, reason_cap, "cannot create the escape test file '%s'", secret);
	written = fputs(token, fp) >= 0;
	if (fclose(fp) != 0 || !written) {
		remove(secret);
		return refuse(reason, reason_cap, "cannot write the escape test file '%s'", secret);
	}
	snprintf(code, sizeof code, templates[interp], secret, probe);

	argv[0] = launcher;
	argv[1] = NULL;
	o.argv = argv;
	o.env_keep = env_keep;
	o.require_isolation = 1;
	cgtp_buf_init(&out);
	err = cgtp_proc_run(&o, code, strlen(code), &out, PROBE_LIMIT, PROBE_TIMEOUT_MS, cancelled,
	                    userdata, &res);
	remove(secret);
	if (err != CGTP_OK) {
		if (err != CGTP_ERR_CANCELLED)
			refuse(reason, reason_cap, "cannot run '%s'", launcher);
	} else if (res.unisolated) {
		err = refuse(reason, reason_cap, "'%s' runs code without isolation", launcher);
	} else if (out.data && strstr(out.data, token)) {
		err = refuse(reason, reason_cap, "sandbox escape: '%s' can read files in HOME", launcher);
	} else if (res.timed_out || !out.data || !strstr(out.data, PROBE_DONE)) {
		err = refuse(reason, reason_cap, "'%s' did not run the test program from stdin", launcher);
	}
	if (remove(probe) == 0 && err == CGTP_OK)
		err = refuse(reason, reason_cap, "sandbox escape: '%s' can modify its own directory", launcher);
	cgtp_buf_free(&out);
	return err;
}

cgtp_err cgtp_sandbox_verify(const char *launcher, cgtp_interp interp, cgtp_cancel_fn cancelled,
                             void *userdata, char *resolved, size_t resolved_cap, char *reason,
                             size_t reason_cap)
{
	char dir[PATH_MAX];
	cgtp_err err;

	if (interp < 0 || interp >= CGTP_INTERP_COUNT || !resolved)
		return CGTP_ERR_INVALID;
	if (reason && reason_cap)
		reason[0] = '\0';
	err = cgtp_sandbox_check_paths(launcher, resolved, resolved_cap, dir, sizeof dir, reason,
	                               reason_cap);
	if (err == CGTP_OK)
		err = ask_marker(dir, cancelled, userdata, reason, reason_cap);
	if (err == CGTP_OK)
		err = canary(resolved, dir, interp, cancelled, userdata, reason, reason_cap);
	return err;
}
