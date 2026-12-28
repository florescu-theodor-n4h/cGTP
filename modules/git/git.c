/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Tool module for working on files together with the user, in a git
 * repository. The user decides which files are shared (/git share FILE);
 * the model can only read, change and commit those.
 *
 *   git.repo=/home/me/project
 *   git.program=/usr/bin/git          (default)
 *
 * Changes are optimistic: file_read returns a version, and file_write is
 * refused when the file changed since (the user kept editing). Every write
 * and commit is shown to the user first, a write as a real diff. Git runs
 * without hooks, external diff tools, fsmonitor, pagers or signing prompts.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <threads.h>

#include "json.h"
#include "module.h"
#include "process.h"
#include "sandbox.h"
#include "toolhost.h"

#define MAX_SHARED 32
#define REL_LEN 512
#define MAX_FILE (256u * 1024u)
#define GIT_TIMEOUT_MS 15000
#define MAX_GIT_ARGS (MAX_SHARED + 24)

struct git {
	cgtp_tool_host host; /* first member: the host pointer is the module state */
	mtx_t lock;          /* shared[] changes through /git on the UI thread */
	char repo[CGTP_SANDBOX_PATH_MAX];
	char program[CGTP_SANDBOX_PATH_MAX];
	char shared[MAX_SHARED][REL_LEN]; /* relative to the repository */
	size_t nshared;
	cgtp_tool_def defs[5];
};

static const char *const env_keep[] = { "PATH", "HOME", "LANG", "LC_ALL", "USER", NULL };
static const char *const env_set[] = { "GIT_TERMINAL_PROMPT=0", "GIT_OPTIONAL_LOCKS=0",
                                       "GIT_PAGER=cat", NULL };
/* Repository configuration must not be able to run programs. */
static const char *const safety[] = {
	"-c", "core.hooksPath=/dev/null", "-c", "core.fsmonitor=", "-c", "core.pager=cat",
	"-c", "diff.external=", "-c", "commit.gpgSign=false", "-c", "core.sshCommand=false",
	"-c", "color.ui=never"
};

static const char empty_schema[] = "{\"type\":\"object\",\"properties\":{}}";
static const char path_schema[] =
	"{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},\"required\":[\"path\"]}";
static const char write_schema[] =
	"{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},"
	"\"content\":{\"type\":\"string\",\"description\":\"The complete new file\"},"
	"\"version\":{\"type\":\"string\",\"description\":\"From file_read\"}},"
	"\"required\":[\"path\",\"content\",\"version\"]}";
static const char commit_schema[] =
	"{\"type\":\"object\",\"properties\":{\"message\":{\"type\":\"string\"}},\"required\":[\"message\"]}";

/* FNV-1a; enough to notice that a file changed. */
static void version_of(const char *data, size_t len, char out[17])
{
	unsigned long long h = 1469598103934665603ULL;
	size_t i;

	for (i = 0; i < len; i++) {
		h ^= (unsigned char)data[i];
		h *= 1099511628211ULL;
	}
	snprintf(out, 17, "%016llx", h);
}

static int read_file(const char *path, cgtp_buf *out)
{
	FILE *fp = fopen(path, "rb");
	char chunk[8192];
	size_t got;
	int ok = 1;

	if (!fp)
		return 0;
	while (ok && (got = fread(chunk, 1, sizeof chunk, fp)) > 0)
		ok = out->len + got <= MAX_FILE && cgtp_buf_append(out, chunk, got) == CGTP_OK;
	ok = ok && !ferror(fp);
	fclose(fp);
	return ok;
}

/* A path relative to the repository (or absolute inside it), outside .git. */
static int resolve(const struct git *g, const char *path, char *rel, char *abs)
{
	char joined[CGTP_SANDBOX_PATH_MAX * 2];
	size_t n = strlen(g->repo);

	if (!path || !*path || strlen(path) >= REL_LEN + n)
		return 0;
	if (path[0] == '/')
		snprintf(joined, sizeof joined, "%s", path);
	else
		snprintf(joined, sizeof joined, "%s/%s", g->repo, path);
	if (!cgtp_sandbox_file_under(g->repo, joined, abs, CGTP_SANDBOX_PATH_MAX) ||
	    strncmp(abs + n, "/.git/", 6) == 0 || strlen(abs + n + 1) >= REL_LEN)
		return 0;
	strcpy(rel, abs + n + 1);
	return 1;
}

/* Called with the lock held. */
static int is_shared(const struct git *g, const char *rel)
{
	size_t i;

	for (i = 0; i < g->nshared; i++) {
		if (strcmp(g->shared[i], rel) == 0)
			return 1;
	}
	return 0;
}

/* Runs git in the repository; `args` is NULL terminated. */
static cgtp_err run_git(const struct git *g, const char *const *args, cgtp_cancel_fn cancelled,
                        void *cancel_data, cgtp_buf *out, int *status)
{
	const char *argv[MAX_GIT_ARGS + 16];
	cgtp_spawn_options o = { 0 };
	cgtp_run_result res;
	size_t n = 0;
	size_t i;
	cgtp_err err;

	argv[n++] = g->program;
	argv[n++] = "-C";
	argv[n++] = g->repo;
	for (i = 0; i < sizeof safety / sizeof safety[0]; i++)
		argv[n++] = safety[i];
	for (i = 0; args[i] && n + 1 < sizeof argv / sizeof argv[0]; i++)
		argv[n++] = args[i];
	argv[n] = NULL;
	o.argv = argv;
	o.env_keep = env_keep;
	o.env_set = env_set;
	o.merge_stderr = 1;
	err = cgtp_proc_run(&o, "", 0, out, 65536, GIT_TIMEOUT_MS, cancelled, cancel_data, &res);
	*status = err == CGTP_OK && !res.timed_out ? res.exit_status : -1;
	return err;
}

/* Writes through a temporary file next to the target, then renames it. */
static int write_atomic(const char *path, const char *data, size_t len)
{
	char tmp[CGTP_SANDBOX_PATH_MAX + 16];
	FILE *fp;
	int ok;
	int n = snprintf(tmp, sizeof tmp, "%s.cgtp-tmp", path);

	if (n < 0 || (size_t)n >= sizeof tmp)
		return 0;
	fp = fopen(tmp, "wb");
	if (!fp)
		return 0;
	ok = fwrite(data, 1, len, fp) == len;
	ok = fclose(fp) == 0 && ok;
	if (!ok || rename(tmp, path) != 0) {
		remove(tmp);
		return 0;
	}
	return 1;
}

static const cgtp_tool_def *git_prepare(void *self, cgtp_cancel_fn cancelled, void *cancel_data,
                                        cgtp_notice_fn notice, void *notice_data, size_t *count)
{
	struct git *g = self;

	(void)cancelled;
	(void)cancel_data;
	(void)notice;
	(void)notice_data;
	*count = sizeof g->defs / sizeof g->defs[0];
	return g->defs;
}

/* Checks a write request; on success `abs` and `content` are set. */
static int check_write(struct git *g, const cgtp_json *in, char *rel, char *abs, const char **content,
                       size_t *len, char *why, size_t cap)
{
	const char *version = cgtp_json_string(cgtp_json_get(in, "version"), NULL);
	cgtp_buf current;
	char now[17];
	int shared;

	*content = cgtp_json_string(cgtp_json_get(in, "content"), len);
	mtx_lock(&g->lock);
	shared = resolve(g, cgtp_json_string(cgtp_json_get(in, "path"), NULL), rel, abs) &&
	         is_shared(g, rel);
	mtx_unlock(&g->lock);
	if (!shared) {
		snprintf(why, cap, "Refused: the user has not shared this file");
		return 0;
	}
	if (!*content || *len > MAX_FILE || strlen(*content) != *len || !version) {
		snprintf(why, cap, "Refused: give the whole text content (at most 256 KiB) and the version");
		return 0;
	}
	cgtp_buf_init(&current);
	if (!read_file(abs, &current)) {
		cgtp_buf_free(&current);
		snprintf(why, cap, "Refused: cannot read the current file");
		return 0;
	}
	version_of(current.data ? current.data : "", current.len, now);
	cgtp_buf_free(&current);
	if (strcmp(now, version) != 0) {
		snprintf(why, cap, "Refused: %s changed since you read it (the user may be editing it); "
		         "read it again first", rel);
		return 0;
	}
	return 1;
}

static cgtp_err git_preview(void *self, const char *name, const char *input, char **text)
{
	struct git *g = self;
	cgtp_json *in = NULL;
	char rel[REL_LEN];
	char abs[CGTP_SANDBOX_PATH_MAX];
	char why[512];
	const char *content;
	size_t len = 0;
	cgtp_buf view;
	cgtp_err err = CGTP_OK;

	*text = NULL;
	if (strcmp(name, "file_write") != 0 && strcmp(name, "git_commit") != 0)
		return CGTP_OK;
	if (cgtp_json_parse(input, strlen(input), &in) != CGTP_OK)
		return CGTP_OK;
	cgtp_buf_init(&view);
	if (strcmp(name, "git_commit") == 0) {
		const char *msg = cgtp_json_string(cgtp_json_get(in, "message"), NULL);
		size_t i;

		if (msg && *msg) {
			err = cgtp_buf_append_str(&view, "Commit the shared files:\n");
			mtx_lock(&g->lock);
			for (i = 0; err == CGTP_OK && i < g->nshared; i++) {
				err = cgtp_buf_append_str(&view, "  ");
				if (err == CGTP_OK)
					err = cgtp_buf_append_str(&view, g->shared[i]);
				if (err == CGTP_OK)
					err = cgtp_buf_append_str(&view, "\n");
			}
			mtx_unlock(&g->lock);
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(&view, "\nMessage:\n\n");
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(&view, msg);
		}
	} else if (check_write(g, in, rel, abs, &content, &len, why, sizeof why)) {
		/* Show the change as a diff against a copy of the proposal. */
		char proposal[CGTP_SANDBOX_PATH_MAX + 32];
		const char *args[] = { "diff", "--no-index", "--no-ext-diff", "--", abs, proposal, NULL };
		int status = 0;

		snprintf(proposal, sizeof proposal, "%s/.git/cgtp-proposal", g->repo);
		err = cgtp_buf_append_str(&view, "Change ");
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(&view, rel);
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(&view, ":\n\n");
		if (err == CGTP_OK && write_atomic(proposal, content, len)) {
			err = run_git(g, args, NULL, NULL, &view, &status);
			remove(proposal);
		} else if (err == CGTP_OK) {
			err = cgtp_buf_append(&view, content, len);
		}
	}
	cgtp_json_free(in);
	if (err == CGTP_OK && view.len)
		*text = cgtp_buf_steal(&view, NULL);
	cgtp_buf_free(&view);
	return err;
}

static cgtp_err git_call(void *self, const char *name, const char *input, cgtp_cancel_fn cancelled,
                         void *cancel_data, cgtp_buf *out, int *is_error)
{
	struct git *g = self;
	cgtp_json *in = NULL;
	char rel[REL_LEN];
	char abs[CGTP_SANDBOX_PATH_MAX];
	char why[512];
	char shared[MAX_SHARED][REL_LEN];
	const char *args[MAX_GIT_ARGS];
	size_t nshared;
	size_t n = 0;
	size_t i;
	int status = 0;
	int ok;
	cgtp_err err = CGTP_OK;

	*is_error = 1;
	if (cgtp_json_parse(input, strlen(input), &in) != CGTP_OK)
		return cgtp_buf_append_str(out, "Refused: invalid input");
	/* Work on a snapshot; the user may change the list meanwhile. */
	mtx_lock(&g->lock);
	nshared = g->nshared;
	memcpy(shared, g->shared, sizeof shared);
	ok = resolve(g, cgtp_json_string(cgtp_json_get(in, "path"), NULL), rel, abs) &&
	     is_shared(g, rel);
	mtx_unlock(&g->lock);

	if (strcmp(name, "git_status") == 0 || strcmp(name, "git_diff") == 0 ||
	    strcmp(name, "git_commit") == 0) {
		const char *msg = cgtp_json_string(cgtp_json_get(in, "message"), NULL);

		if (nshared == 0) {
			err = cgtp_buf_append_str(out, "No files are shared; ask the user to run /git share FILE");
			goto out;
		}
		if (strcmp(name, "git_commit") == 0) {
			const char *add[MAX_SHARED + 3] = { "add", "--" };

			if (!msg || !*msg || strlen(msg) > 4096) {
				err = cgtp_buf_append_str(out, "Refused: a commit message is required");
				goto out;
			}
			for (i = 0; i < nshared; i++)
				add[i + 2] = shared[i];
			add[nshared + 2] = NULL;
			err = run_git(g, add, cancelled, cancel_data, out, &status);
			if (err != CGTP_OK || status != 0)
				goto out;
			args[n++] = "commit";
			args[n++] = "-m";
			args[n++] = msg;
		} else {
			args[n++] = strcmp(name, "git_status") == 0 ? "status" : "diff";
			args[n++] = strcmp(name, "git_status") == 0 ? "--short" : "--no-ext-diff";
		}
		args[n++] = "--";
		for (i = 0; i < nshared; i++)
			args[n++] = shared[i];
		args[n] = NULL;
		err = run_git(g, args, cancelled, cancel_data, out, &status);
		if (err == CGTP_OK && out->len == 0)
			err = cgtp_buf_append_str(out, "(nothing)");
		*is_error = status != 0;
	} else if (strcmp(name, "file_read") == 0) {
		cgtp_buf data;
		char version[17];

		if (!ok) {
			err = cgtp_buf_append_str(out, "Refused: the user has not shared this file");
			goto out;
		}
		cgtp_buf_init(&data);
		if (!read_file(abs, &data)) {
			err = cgtp_buf_append_str(out, "Cannot read the file (or it is above 256 KiB)");
		} else {
			version_of(data.data ? data.data : "", data.len, version);
			err = cgtp_buf_append_str(out, "version: ");
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(out, version);
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(out, "\n");
			if (err == CGTP_OK && data.len)
				err = cgtp_buf_append(out, data.data, data.len);
			*is_error = 0;
		}
		cgtp_buf_free(&data);
	} else if (strcmp(name, "file_write") == 0) {
		const char *content;
		size_t len = 0;

		if (!check_write(g, in, rel, abs, &content, &len, why, sizeof why))
			err = cgtp_buf_append_str(out, why);
		else if (!write_atomic(abs, content, len))
			err = cgtp_buf_append_str(out, "Could not write the file");
		else {
			char version[17];

			version_of(content, len, version);
			err = cgtp_buf_append_str(out, "Written; new version: ");
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(out, version);
			*is_error = 0;
		}
	} else {
		err = cgtp_buf_append_str(out, "Refused: unknown tool");
	}
out:
	cgtp_json_free(in);
	return err;
}

/* "/git" lists, "/git share FILE", "/git unshare FILE", "/git status",
 * "/git diff". The last two are the user's own, so they cover everything. */
static cgtp_err show_git(const struct git *g, int diff, cgtp_buf *reply)
{
	const char *args[4];
	cgtp_buf out;
	cgtp_err err;
	int status = 0;

	args[0] = diff ? "diff" : "status";
	args[1] = diff ? "--no-ext-diff" : "--short";
	args[2] = NULL;
	cgtp_buf_init(&out);
	err = run_git(g, args, NULL, NULL, &out, &status);
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(reply, diff ? "```diff\n" : "```\n");
	if (err == CGTP_OK)
		err = out.len ? cgtp_buf_append(reply, out.data, out.len) :
		                cgtp_buf_append_str(reply, status == 0 ? "(no changes)\n" : "(git failed)\n");
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(reply, "```");
	cgtp_buf_free(&out);
	return err;
}

static cgtp_err git_command(cgtp_tool_host *host, const char *args, cgtp_buf *reply)
{
	struct git *g = (struct git *)host;
	char rel[REL_LEN];
	char abs[CGTP_SANDBOX_PATH_MAX];
	cgtp_err err = CGTP_OK;
	size_t i;

	if (strcmp(args, "diff") == 0 || strcmp(args, "status") == 0)
		return show_git(g, args[0] == 'd', reply);
	mtx_lock(&g->lock);
	if (strncmp(args, "share ", 6) == 0) {
		if (!resolve(g, args + 6, rel, abs))
			err = cgtp_buf_append_str(reply, "Not a file inside the repository");
		else if (is_shared(g, rel))
			err = cgtp_buf_append_str(reply, "Already shared");
		else if (g->nshared >= MAX_SHARED)
			err = cgtp_buf_append_str(reply, "Too many shared files");
		else {
			strcpy(g->shared[g->nshared++], rel);
			err = cgtp_buf_append_str(reply, "Shared with the assistant: ");
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(reply, rel);
		}
	} else if (strncmp(args, "unshare ", 8) == 0) {
		for (i = 0; i < g->nshared; i++) {
			if (strcmp(g->shared[i], args + 8) == 0)
				break;
		}
		if (i < g->nshared) {
			memmove(g->shared[i], g->shared[i + 1], (g->nshared - i - 1) * sizeof g->shared[0]);
			g->nshared--;
			err = cgtp_buf_append_str(reply, "No longer shared");
		} else {
			err = cgtp_buf_append_str(reply, "That file is not shared (use the path /git lists)");
		}
	} else {
		err = cgtp_buf_append_str(reply, "Repository: ");
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(reply, g->repo);
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(reply, g->nshared ? "\nShared files:\n" : "\nNo shared files.\n");
		for (i = 0; err == CGTP_OK && i < g->nshared; i++) {
			err = cgtp_buf_append_str(reply, "- ");
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(reply, g->shared[i]);
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(reply, "\n");
		}
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(reply, "\n/git share FILE, /git unshare FILE");
	}
	mtx_unlock(&g->lock);
	return err;
}

static void git_destroy(cgtp_tool_host *host)
{
	struct git *g = (struct git *)host;

	if (!g)
		return;
	mtx_destroy(&g->lock);
	free(g);
}

static cgtp_err git_create(const cgtp_toolset_env *env, cgtp_tool_host **out)
{
	struct git *g = calloc(1, sizeof *g);
	char reason[256] = "";
	char marker[CGTP_SANDBOX_PATH_MAX + 16];
	const char *program = "/usr/bin/git";
	size_t i;
	FILE *fp;

	*out = NULL;
	if (!g)
		return CGTP_ERR_NOMEM;
	if (mtx_init(&g->lock, mtx_plain) != thrd_success) {
		free(g);
		return CGTP_ERR_INTERNAL;
	}
	for (i = 0; i < env->count && !reason[0]; i++) {
		if (strcmp(env->keys[i], "repo") == 0) {
			/* On failure `reason` says why. */
			cgtp_sandbox_trusted_dir(env->values[i], g->repo, sizeof g->repo, reason,
			                         sizeof reason);
		} else if (strcmp(env->keys[i], "program") == 0) {
			program = env->values[i];
		} else {
			snprintf(reason, sizeof reason, "unknown setting git.%s", env->keys[i]);
		}
	}
	if (!reason[0] && !g->repo[0])
		snprintf(reason, sizeof reason, "git.repo is required");
	if (!reason[0]) {
		snprintf(marker, sizeof marker, "%s/.git/HEAD", g->repo);
		fp = fopen(marker, "rb");
		if (fp)
			fclose(fp);
		else
			snprintf(reason, sizeof reason, "%.200s is not a git repository", g->repo);
	}
	if (!reason[0])
		cgtp_sandbox_trusted_program(program, g->program, sizeof g->program, reason, sizeof reason);
	if (reason[0]) {
		if (env->errbuf && env->errcap)
			snprintf(env->errbuf, env->errcap, "%s", reason);
		git_destroy(&g->host);
		return CGTP_ERR_PARSE;
	}
	g->defs[0] = (cgtp_tool_def){ "git_status", "Status of the files the user shared.", empty_schema };
	g->defs[1] = (cgtp_tool_def){ "git_diff", "Uncommitted changes of the shared files.",
	                              empty_schema };
	g->defs[2] = (cgtp_tool_def){ "file_read", "Read a shared file; returns its version for "
	                              "file_write.", path_schema };
	g->defs[3] = (cgtp_tool_def){ "file_write", "Replace a shared file. Refused if it changed "
	                              "since file_read (the user edits too); the user approves the "
	                              "diff.", write_schema };
	g->defs[4] = (cgtp_tool_def){ "git_commit", "Commit the shared files; the user approves.",
	                              commit_schema };
	g->host.self = g;
	g->host.prepare = git_prepare;
	g->host.preview = git_preview;
	g->host.call = git_call;
	*out = &g->host;
	return CGTP_OK;
}

static const cgtp_toolset_iface git_iface = { "git", git_create, git_destroy, git_command };

static const cgtp_module_info git_info = {
	CGTP_MODULE_ABI_VERSION,
	CGTP_MODULE_TOOLS,
	"tools_git",
	CGTP_TOOLSET_IFACE_VERSION,
	NULL,
	NULL,
	&git_iface
};

CGTP_MODULE_ENTRY(&git_info)
