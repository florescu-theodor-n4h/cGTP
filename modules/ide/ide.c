/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Development tools for /ide mode. Files are read and written inside the
 * project only. Programs never run on the host: they run in a registered
 * bubblewrap root (ide.container=bwrap, ide.root=DIR) or container image
 * (ide.container=docker, ide.image=NAME; not yet exercised by tests), with
 * the project mounted at /work, and need the user's approval.
 *
 * Approval is given once per command template and once per content of a
 * project script, so "write build_and_test.pl, approve it, run it often"
 * works without repeated questions.
 *
 * Order is a dependency graph over templates, scripts and "screenshot": a
 * node runs only after its ancestors succeeded since the last file change,
 * or left their artifact behind. ide.after.NODE=A,B adds edges.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "depgraph.h"
#include "diff.h"
#include "module.h"
#include "process.h"
#include "project.h"
#include "sandbox.h"
#include "toolhost.h"

#define MAX_ARGS 64
#define MAX_APPROVED 64
#define OUTPUT_LIMIT 65536
#define IMAGE_LIMIT (1024u * 1024u)
#define DEFAULT_TIMEOUT 600
#define SCREEN_FILE ".cgtp-screen.png"

struct template {
	const char *name;
	const char *argv[6]; /* "$FILE" is replaced by the given file */
};

/* The everyday commands of common project kinds. */
static const struct template templates[] = {
	{ "meson_setup", { "meson", "setup", "builddir" } },
	{ "meson_compile", { "meson", "compile", "-C", "builddir" } },
	{ "meson_test", { "meson", "test", "-C", "builddir", "--print-errorlogs" } },
	{ "make", { "make" } },
	{ "make_test", { "make", "test" } },
	{ "cmake_setup", { "cmake", "-S", ".", "-B", "builddir" } },
	{ "cmake_build", { "cmake", "--build", "builddir" } },
	{ "npm_install", { "npm", "install" } },
	{ "npm_test", { "npm", "test" } },
	{ "npm_build", { "npm", "run", "build" } },
	{ "mvn_compile", { "mvn", "-B", "-q", "compile" } },
	{ "mvn_test", { "mvn", "-B", "-q", "test" } },
	{ "javac", { "javac", "-d", "out", "$FILE" } },
	{ "java", { "java", "$FILE" } },
	{ "python", { "python3", "$FILE" } }
};

#define NTEMPLATES (sizeof templates / sizeof templates[0])

/* The usual order of the templates, and what each setup step leaves behind,
 * so work done outside the session (or needing the network) still counts. */
static const struct {
	const char *before, *after;
} default_edges[] = {
	{ "meson_setup", "meson_compile" }, { "meson_compile", "meson_test" },
	{ "cmake_setup", "cmake_build" }, { "make", "make_test" },
	{ "npm_install", "npm_test" }, { "npm_install", "npm_build" },
	{ "mvn_compile", "mvn_test" }, { "javac", "java" }
};

static const struct {
	const char *node, *path;
	int directory;
} artifacts[] = {
	{ "meson_setup", "builddir/build.ninja", 0 },
	{ "cmake_setup", "builddir/CMakeCache.txt", 0 },
	{ "npm_install", "node_modules", 1 },
	{ "javac", "out", 1 }
};

struct ide {
	cgtp_tool_host host;
	int on;
	int docker;
	int network;
	int timeout_ms;
	char container[16];
	char root[4096];    /* bubblewrap: the registered file system */
	char image[256];    /* docker */
	char program[4096]; /* bwrap or docker */
	char git[4096];
	char project[CGTP_PROJECT_PATH_MAX];
	char approved[MAX_APPROVED][80];
	size_t napproved;
	cgtp_depgraph *graph;
	cgtp_vertex_set done; /* succeeded since the last file change */
};

static const cgtp_tool_def defs[] = {
	{ "ide_read", "Read a project file.",
	  "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},"
	  "\"required\":[\"path\"]}" },
	{ "ide_write", "Create or replace a project file with the whole content. The user sees and "
	  "approves it. The directory must exist.",
	  "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},"
	  "\"content\":{\"type\":\"string\"}},\"required\":[\"path\",\"content\"]}" },
	{ "ide_run", "Run a standard project command inside the build container: meson_setup, "
	  "meson_compile, meson_test, make, make_test, cmake_setup, cmake_build, npm_install, "
	  "npm_test, npm_build, mvn_compile, mvn_test, javac, java, python (the last three need "
	  "file). Steps have prerequisites (setup before compile before test); a refusal lists "
	  "what to run first.",
	  "{\"type\":\"object\",\"properties\":{\"template\":{\"type\":\"string\"},"
	  "\"file\":{\"type\":\"string\"}},\"required\":[\"template\"]}" },
	{ "ide_script", "Run a project script (.pl, .py or .sh) inside the build container, for "
	  "example build_and_test.pl or test_and_debugx11.pl written with ide_write. The user "
	  "approves each new version once.",
	  "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},"
	  "\"required\":[\"path\"]}" },
	{ "ide_screenshot", "Start a graphical program on a virtual X display inside the container "
	  "and return a picture of the screen after a few seconds (needs xvfb-run, xwd and "
	  "convert there).",
	  "{\"type\":\"object\",\"properties\":{\"command\":{\"type\":\"array\",\"items\":"
	  "{\"type\":\"string\"}}},\"required\":[\"command\"]}" },
	{ "ide_view_image", "Look at a PNG or JPEG file of the project.",
	  "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},"
	  "\"required\":[\"path\"]}" }
};

static unsigned long long hash(const char *s, size_t len)
{
	unsigned long long h = 14695981039346656037ULL;
	size_t i;

	for (i = 0; i < len; i++)
		h = (h ^ (unsigned char)s[i]) * 1099511628211ULL;
	return h;
}

static int is_approved(const struct ide *ide, const char *key)
{
	size_t i;

	for (i = 0; i < ide->napproved; i++) {
		if (strcmp(ide->approved[i], key) == 0)
			return 1;
	}
	return 0;
}

static void approve(struct ide *ide, const char *key)
{
	if (is_approved(ide, key))
		return;
	if (ide->napproved == MAX_APPROVED) {
		memmove(ide->approved[0], ide->approved[1], (MAX_APPROVED - 1) * sizeof ide->approved[0]);
		ide->napproved--;
	}
	snprintf(ide->approved[ide->napproved++], sizeof ide->approved[0], "%s", key);
}

static const char *string_of(const cgtp_json *in, const char *key)
{
	return cgtp_json_string(cgtp_json_get(in, key), NULL);
}

static const struct template *find_template(const char *name)
{
	size_t i;

	for (i = 0; name && i < NTEMPLATES; i++) {
		if (strcmp(templates[i].name, name) == 0)
			return &templates[i];
	}
	return NULL;
}

static const char *interpreter_of(const char *path)
{
	size_t n = strlen(path);

	if (n > 3 && strcmp(path + n - 3, ".pl") == 0)
		return "perl";
	if (n > 3 && strcmp(path + n - 3, ".py") == 0)
		return "python3";
	if (n > 3 && strcmp(path + n - 3, ".sh") == 0)
		return "sh";
	return NULL;
}

/* ------------------------------------------------------------------ */
/* What is run                                                        */
/* ------------------------------------------------------------------ */

struct job {
	const char *argv[MAX_ARGS];
	size_t argc;
	char key[80];
	cgtp_buf describe;
	char *script; /* content of a script, shown for approval */
	int screenshot;
	char node[CGTP_DEPGRAPH_NAME_MAX]; /* its vertex in the dependency graph */
	cgtp_json *input;
};

static void job_free(struct job *job)
{
	cgtp_buf_free(&job->describe);
	free(job->script);
	cgtp_json_free(job->input);
}

/* Non-zero when every ancestor of `node` is satisfied; else `why` lists the
 * missing ones in the order to run them. */
static int ready(const struct ide *ide, const char *node, char *why, size_t cap)
{
	cgtp_vertex_set satisfied = ide->done;
	size_t plan[CGTP_DEPGRAPH_MAX];
	size_t v;
	size_t n = 0;
	size_t used;
	size_t i;

	if (!cgtp_depgraph_find(ide->graph, node, &v))
		return 1;
	for (i = 0; i < sizeof artifacts / sizeof artifacts[0]; i++) {
		char path[CGTP_PROJECT_PATH_MAX + 64];
		char resolved[CGTP_PROJECT_PATH_MAX];
		size_t u;
		FILE *fp;

		if (!cgtp_depgraph_find(ide->graph, artifacts[i].node, &u))
			continue;
		snprintf(path, sizeof path, "%s/%s", ide->project, artifacts[i].path);
		if (artifacts[i].directory) {
			if (cgtp_sandbox_canonical_dir(path, resolved, sizeof resolved) == CGTP_OK)
				satisfied |= cgtp_vertex(u);
		} else if ((fp = fopen(path, "rb")) != NULL) {
			fclose(fp);
			satisfied |= cgtp_vertex(u);
		}
	}
	if (cgtp_depgraph_schedule(ide->graph, v, satisfied, plan, &n) != CGTP_OK) {
		snprintf(why, cap, "Refused: the dependency graph has a cycle");
		return 0;
	}
	if (n == 0)
		return 1;
	snprintf(why, cap, "Refused: %s depends on steps not done since the last change. Run "
	         "in this order:", node);
	for (i = 0; i < n; i++) {
		used = strlen(why);
		snprintf(why + used, cap - used, " %s", cgtp_depgraph_name(ide->graph, plan[i]));
	}
	return 0;
}

/* The program and arguments of an ide_run, ide_script or ide_screenshot
 * call; `why` explains a refusal. */
static int plan(const struct ide *ide, const char *tool, const char *input, struct job *job,
                char *why, size_t cap)
{
	size_t i;

	memset(job, 0, sizeof *job);
	cgtp_buf_init(&job->describe);
	snprintf(why, cap, "Refused: invalid input");
	if (cgtp_json_parse(input, strlen(input), &job->input) != CGTP_OK)
		return 0;
	if (strcmp(tool, "ide_run") == 0) {
		const struct template *t = find_template(string_of(job->input, "template"));
		const char *file = string_of(job->input, "file");

		if (!t) {
			snprintf(why, cap, "Refused: unknown template");
			return 0;
		}
		for (i = 0; i < 6 && t->argv[i]; i++) {
			if (strcmp(t->argv[i], "$FILE") != 0) {
				job->argv[job->argc++] = t->argv[i];
			} else if (file && cgtp_project_name_ok(file)) {
				job->argv[job->argc++] = file;
			} else {
				snprintf(why, cap, "Refused: give a project file for %s", t->name);
				return 0;
			}
		}
		snprintf(job->key, sizeof job->key, "template %s", t->name);
		snprintf(job->node, sizeof job->node, "%s", t->name);
	} else if (strcmp(tool, "ide_script") == 0) {
		const char *path = string_of(job->input, "path");
		const char *interpreter = path ? interpreter_of(path) : NULL;
		size_t len = 0;

		if (!interpreter) {
			snprintf(why, cap, "Refused: give a .pl, .py or .sh project script");
			return 0;
		}
		if (cgtp_project_read(ide->project, path, &job->script, &len, why, cap) != CGTP_OK)
			return 0;
		job->argv[job->argc++] = interpreter;
		job->argv[job->argc++] = path;
		snprintf(job->key, sizeof job->key, "script %016llx %016llx", hash(path, strlen(path)),
		         hash(job->script, len));
		snprintf(job->node, sizeof job->node, "%s", path);
	} else {
		static const char shoot[] =
			"out=$1; shift; \"$@\" & p=$!; sleep 3; xwd -root -silent | convert xwd:- \"png:$out\"; "
			"kill $p 2>/dev/null";
		static const char *const prefix[] = {
			"xvfb-run", "-a", "-s", "-screen 0 1024x768x24", "sh", "-c", shoot, "sh",
			"/work/" SCREEN_FILE
		};
		const cgtp_json *command = cgtp_json_get(job->input, "command");
		unsigned long long h = 0;

		if (cgtp_json_size(command) == 0 || cgtp_json_size(command) > MAX_ARGS / 2)
			return 0;
		for (i = 0; i < sizeof prefix / sizeof prefix[0]; i++)
			job->argv[job->argc++] = prefix[i];
		for (i = 0; i < cgtp_json_size(command); i++) {
			const char *a = cgtp_json_string(cgtp_json_at(command, i), NULL);

			if (!a || (i == 0 && (!*a || *a == '-')))
				return 0;
			job->argv[job->argc++] = a;
			h = h * 31 + hash(a, strlen(a));
		}
		job->screenshot = 1;
		snprintf(job->key, sizeof job->key, "screenshot %016llx", h);
		snprintf(job->node, sizeof job->node, "screenshot");
	}
	if (!ready(ide, job->node, why, cap))
		return 0;
	/* The screenshot wrapper is ours; show what the model chose. */
	for (i = job->screenshot ? 9 : 0; i < job->argc; i++) {
		cgtp_buf_append_str(&job->describe, i > (job->screenshot ? 9u : 0u) ? " " : "");
		cgtp_buf_append_str(&job->describe, job->argv[i]);
	}
	return 1;
}

/* Wraps the job into the registered container and runs it. */
static cgtp_err run(struct ide *ide, const struct job *job, cgtp_cancel_fn cancelled,
                    void *cancel_data, cgtp_buf *out, cgtp_run_result *res)
{
	static const char *const keep[] = { "PATH", "HOME", "LANG", "LC_ALL", NULL };
	const char *argv[MAX_ARGS + 64];
	char usr[4200];
	char etc[4200];
	char git[CGTP_PROJECT_PATH_MAX + 16];
	char db[CGTP_PROJECT_PATH_MAX + 24];
	char volume[CGTP_PROJECT_PATH_MAX + 16];
	cgtp_spawn_options o = { 0 };
	size_t n = 0;
	size_t i;

	argv[n++] = ide->program;
	if (!ide->docker) {
		snprintf(usr, sizeof usr, "%s/usr", ide->root);
		snprintf(etc, sizeof etc, "%s/etc", ide->root);
		/* Builds may not plant hooks or settings the host would act on. */
		snprintf(git, sizeof git, "%s/.git", ide->project);
		snprintf(db, sizeof db, "%s/.cgtp-ide.db", ide->project);
		argv[n++] = "--unshare-all";
		argv[n++] = "--die-with-parent";
		argv[n++] = "--new-session";
		if (ide->network)
			argv[n++] = "--share-net";
		argv[n++] = "--ro-bind";
		argv[n++] = usr;
		argv[n++] = "/usr";
		argv[n++] = "--symlink";
		argv[n++] = "usr/bin";
		argv[n++] = "/bin";
		argv[n++] = "--symlink";
		argv[n++] = "usr/lib";
		argv[n++] = "/lib";
		argv[n++] = "--symlink";
		argv[n++] = "usr/lib64";
		argv[n++] = "/lib64";
		argv[n++] = "--ro-bind-try";
		argv[n++] = etc;
		argv[n++] = "/etc";
		argv[n++] = "--proc";
		argv[n++] = "/proc";
		argv[n++] = "--dev";
		argv[n++] = "/dev";
		argv[n++] = "--tmpfs";
		argv[n++] = "/tmp";
		argv[n++] = "--bind";
		argv[n++] = ide->project;
		argv[n++] = "/work";
		argv[n++] = "--ro-bind-try";
		argv[n++] = git;
		argv[n++] = "/work/.git";
		argv[n++] = "--ro-bind-try";
		argv[n++] = db;
		argv[n++] = "/work/.cgtp-ide.db";
		argv[n++] = "--chdir";
		argv[n++] = "/work";
		argv[n++] = "--clearenv";
		argv[n++] = "--setenv";
		argv[n++] = "PATH";
		argv[n++] = "/usr/bin:/bin";
		argv[n++] = "--setenv";
		argv[n++] = "HOME";
		argv[n++] = "/tmp";
		argv[n++] = "--";
		o.require_isolation = 1;
	} else {
		snprintf(volume, sizeof volume, "%s:/work", ide->project);
		argv[n++] = "run";
		argv[n++] = "--rm";
		if (!ide->network)
			argv[n++] = "--network=none";
		argv[n++] = "--volume";
		argv[n++] = volume;
		argv[n++] = "--workdir";
		argv[n++] = "/work";
		argv[n++] = ide->image;
	}
	for (i = 0; i < job->argc; i++)
		argv[n++] = job->argv[i];
	argv[n] = NULL;
	o.argv = argv;
	o.env_keep = keep;
	o.merge_stderr = 1;
	return cgtp_proc_run(&o, "", 0, out, OUTPUT_LIMIT, ide->timeout_ms, cancelled, cancel_data, res);
}

/* ------------------------------------------------------------------ */
/* Pictures                                                           */
/* ------------------------------------------------------------------ */

static cgtp_err picture(const char *path, cgtp_buf *out, int *is_error)
{
	static const char digits[] =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	unsigned char *data = malloc(IMAGE_LIMIT + 1);
	const char *type = NULL;
	FILE *fp = data ? fopen(path, "rb") : NULL;
	size_t n = fp ? fread(data, 1, IMAGE_LIMIT + 1, fp) : 0;
	size_t i;
	cgtp_err err;

	if (fp)
		fclose(fp);
	if (n >= 8 && memcmp(data, "\x89PNG\r\n\x1a\n", 8) == 0)
		type = "image/png\n";
	else if (n >= 3 && memcmp(data, "\xff\xd8\xff", 3) == 0)
		type = "image/jpeg\n";
	if (!type || n > IMAGE_LIMIT) {
		free(data);
		*is_error = 1;
		return cgtp_buf_append_str(out, "Not a PNG or JPEG of at most 1 MiB");
	}
	cgtp_buf_reset(out);
	err = cgtp_buf_append_str(out, CGTP_TOOL_IMAGE_PREFIX);
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, type);
	for (i = 0; err == CGTP_OK && i < n; i += 3) {
		unsigned long v = (unsigned long)data[i] << 16 |
		                  (i + 1 < n ? (unsigned long)data[i + 1] << 8 : 0) |
		                  (i + 2 < n ? data[i + 2] : 0);
		char quad[4];

		quad[0] = digits[v >> 18 & 63];
		quad[1] = digits[v >> 12 & 63];
		quad[2] = i + 1 < n ? digits[v >> 6 & 63] : '=';
		quad[3] = i + 2 < n ? digits[v & 63] : '=';
		err = cgtp_buf_append(out, quad, 4);
	}
	free(data);
	return err;
}

/* ------------------------------------------------------------------ */
/* Tool host                                                          */
/* ------------------------------------------------------------------ */

static const cgtp_tool_def *ide_prepare(void *self, cgtp_cancel_fn cancelled, void *cancel_data,
                                        cgtp_notice_fn notice, void *notice_data, size_t *count)
{
	struct ide *ide = self;

	(void)cancelled;
	(void)cancel_data;
	(void)notice;
	(void)notice_data;
	*count = ide->on ? sizeof defs / sizeof defs[0] : 0;
	return defs;
}

/* A write is reviewed as a change to what is there now. */
static cgtp_err preview_write(const struct ide *ide, const char *path, const char *content,
                              size_t len, cgtp_buf *view)
{
	char *before = NULL;
	size_t before_len = 0;
	char why[256];
	cgtp_err found = cgtp_project_read(ide->project, path, &before, &before_len, why, sizeof why);
	cgtp_err err = cgtp_buf_append_str(view, found == CGTP_OK ? "Change the project file " :
	                                         "Create the project file ");
	size_t head;

	if (err == CGTP_OK)
		err = cgtp_buf_append_str(view, path);
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(view, "\n\n");
	head = view->len;
	if (err == CGTP_OK)
		err = cgtp_diff_unified(path, before, before_len, content, len, view);
	if (err == CGTP_OK && view->len == head)
		err = cgtp_buf_append_str(view, "(no change)");
	free(before);
	return err;
}

static cgtp_err ide_preview(void *self, const char *name, const char *input, char **text)
{
	struct ide *ide = self;
	cgtp_json *in = NULL;
	cgtp_buf view;
	struct job job;
	char why[512];
	cgtp_err err = CGTP_OK;

	*text = NULL;
	if (strcmp(name, "ide_read") == 0 || strcmp(name, "ide_view_image") == 0)
		return CGTP_OK;
	cgtp_buf_init(&view);
	if (strcmp(name, "ide_write") == 0) {
		const char *path;
		const char *content;

		if (cgtp_json_parse(input, strlen(input), &in) != CGTP_OK)
			return CGTP_ERR_PARSE;
		path = string_of(in, "path");
		content = string_of(in, "content");
		if (path && content && cgtp_project_name_ok(path))
			err = preview_write(ide, path, content, strlen(content), &view);
		cgtp_json_free(in);
	} else {
		/* A refused job needs no approval: call() explains the refusal. */
		if (plan(ide, name, input, &job, why, sizeof why) && !is_approved(ide, job.key)) {
			err = cgtp_buf_append_str(&view, ide->docker ? "Run in the image " :
			                                               "Run in the root ");
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(&view, ide->docker ? ide->image : ide->root);
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(&view, ide->network ? ", with network" : ", no network");
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(&view, "\nProject mounted at /work: ");
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(&view, ide->project);
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(&view, "\n\n$ ");
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(&view, job.describe.data ? job.describe.data : "");
			if (err == CGTP_OK && job.script) {
				err = cgtp_buf_append_str(&view, "\n\nThe script (approving covers this exact "
				                                 "content):\n\n");
				if (err == CGTP_OK)
					err = cgtp_buf_append_str(&view, job.script);
			} else if (err == CGTP_OK) {
				err = cgtp_buf_append_str(&view, "\n\nApproving covers this command for the "
				                                 "rest of the session.");
			}
		}
		job_free(&job);
	}
	if (err == CGTP_OK && view.len)
		*text = cgtp_buf_steal(&view, NULL);
	cgtp_buf_free(&view);
	return err;
}

static cgtp_err run_call(struct ide *ide, const char *name, const char *input,
                         cgtp_cancel_fn cancelled, void *cancel_data, cgtp_buf *out, int *is_error)
{
	char why[512];
	char tail[128];
	char screen[CGTP_PROJECT_PATH_MAX + 32];
	char resolved[CGTP_PROJECT_PATH_MAX];
	struct job job;
	cgtp_run_result res;
	cgtp_err err;

	if (!ide->container[0]) {
		*is_error = 1;
		return cgtp_buf_append_str(out, "Refused: no build container is registered; the user "
		                                "must set ide.container and ide.root or ide.image");
	}
	if (!plan(ide, name, input, &job, why, sizeof why)) {
		job_free(&job);
		*is_error = 1;
		return cgtp_buf_append_str(out, why);
	}
	/* Reaching call() means the user approved it, now or before. */
	approve(ide, job.key);
	snprintf(screen, sizeof screen, "%s/" SCREEN_FILE, ide->project);
	if (job.screenshot)
		remove(screen);
	err = run(ide, &job, cancelled, cancel_data, out, &res);
	if (err == CGTP_OK) {
		size_t v;

		*is_error = res.exit_status != 0 || res.timed_out || res.unisolated;
		if (cgtp_depgraph_find(ide->graph, job.node, &v))
			ide->done = *is_error ? ide->done & ~cgtp_vertex(v) : ide->done | cgtp_vertex(v);
		if (res.unisolated) {
			cgtp_buf_reset(out);
			err = cgtp_buf_append_str(out, "Killed: the program was not isolated");
		} else {
			snprintf(tail, sizeof tail, "\n[exit status %d%s%s]", res.exit_status,
			         res.timed_out ? ", timed out" : "", res.truncated ? ", output truncated" : "");
			err = cgtp_buf_append_str(out, tail);
			if (job.screenshot &&
			    cgtp_sandbox_file_under(ide->project, screen, resolved, sizeof resolved))
				err = picture(resolved, out, is_error);
		}
	}
	if (job.screenshot)
		remove(screen);
	job_free(&job);
	return err;
}

static cgtp_err ide_call(void *self, const char *name, const char *input,
                         cgtp_cancel_fn cancelled, void *cancel_data, cgtp_buf *out,
                         int *is_error)
{
	struct ide *ide = self;
	cgtp_json *in = NULL;
	const char *path;
	const char *content;
	size_t len = 0;
	char why[512] = "Refused: invalid input";
	cgtp_err err = CGTP_OK;

	*is_error = 0;
	if (!ide->on) {
		*is_error = 1;
		return cgtp_buf_append_str(out, "Refused: IDE mode is off");
	}
	if (strcmp(name, "ide_run") == 0 || strcmp(name, "ide_script") == 0 ||
	    strcmp(name, "ide_screenshot") == 0)
		return run_call(ide, name, input, cancelled, cancel_data, out, is_error);
	if (cgtp_json_parse(input, strlen(input), &in) != CGTP_OK ||
	    (path = string_of(in, "path")) == NULL) {
		cgtp_json_free(in);
		*is_error = 1;
		return cgtp_buf_append_str(out, why);
	}
	if (strcmp(name, "ide_read") == 0) {
		char *data = NULL;

		if (cgtp_project_read(ide->project, path, &data, &len, why, sizeof why) == CGTP_OK) {
			err = cgtp_buf_append(out, data, len);
		} else {
			*is_error = 1;
			err = cgtp_buf_append_str(out, why);
		}
		free(data);
	} else if (strcmp(name, "ide_write") == 0) {
		content = cgtp_json_string(cgtp_json_get(in, "content"), &len);
		if (content &&
		    cgtp_project_write(ide->project, path, content, len, why, sizeof why) == CGTP_OK) {
			/* What was built no longer matches the sources. */
			ide->done = 0;
			err = cgtp_buf_append_str(out, "Written.");
		} else {
			*is_error = 1;
			err = cgtp_buf_append_str(out, why);
		}
	} else if (strcmp(name, "ide_view_image") == 0) {
		char full[CGTP_PROJECT_PATH_MAX + 1100];
		char resolved[CGTP_PROJECT_PATH_MAX];

		snprintf(full, sizeof full, "%s/%s", ide->project, path);
		if (cgtp_project_name_ok(path) &&
		    cgtp_sandbox_file_under(ide->project, full, resolved, sizeof resolved)) {
			err = picture(resolved, out, is_error);
		} else {
			*is_error = 1;
			err = cgtp_buf_append_str(out, "No such project file");
		}
	} else {
		*is_error = 1;
		err = cgtp_buf_append_str(out, "Refused: unknown tool");
	}
	cgtp_json_free(in);
	return err;
}

/* ------------------------------------------------------------------ */
/* Module                                                             */
/* ------------------------------------------------------------------ */

/* "status" and "diff" are the user's own; git runs with its hooks off. */
static cgtp_err show_git(const struct ide *ide, int diff, cgtp_buf *reply)
{
	const char *argv[20];
	cgtp_spawn_options o = { 0 };
	static const char *const keep[] = { "PATH", "HOME", "LANG", "LC_ALL", NULL };
	cgtp_run_result res;
	cgtp_buf out;
	size_t n = 0;
	cgtp_err err;

	argv[n++] = ide->git;
	argv[n++] = "-C";
	argv[n++] = ide->project;
	argv[n++] = "-c";
	argv[n++] = "core.hooksPath=/dev/null";
	argv[n++] = "-c";
	argv[n++] = "core.fsmonitor=false";
	argv[n++] = "-c";
	argv[n++] = "color.ui=never";
	argv[n++] = "--no-pager";
	argv[n++] = diff ? "diff" : "status";
	if (diff) {
		argv[n++] = "--no-ext-diff";
		argv[n++] = "--no-textconv";
	} else {
		argv[n++] = "--short";
	}
	argv[n] = NULL;
	o.argv = argv;
	o.env_keep = keep;
	o.merge_stderr = 1;
	cgtp_buf_init(&out);
	err = cgtp_proc_run(&o, "", 0, &out, OUTPUT_LIMIT, 30000, NULL, NULL, &res);
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(reply, diff ? "```diff\n" : "```\n");
	if (err == CGTP_OK)
		err = out.len ? cgtp_buf_append(reply, out.data, out.len) :
		                cgtp_buf_append_str(reply, "(no changes)\n");
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(reply, "```");
	cgtp_buf_free(&out);
	return err;
}

static cgtp_err ide_command(cgtp_tool_host *host, const char *args, cgtp_buf *reply)
{
	struct ide *ide = (struct ide *)host;
	char why[256] = "";
	char line[4600];
	size_t i;
	cgtp_err err;

	if (strcmp(args, "on") == 0) {
		if (cgtp_project_root(".", ide->project, sizeof ide->project, why, sizeof why) !=
		    CGTP_OK) {
			cgtp_buf_append_str(reply, why);
			return CGTP_ERR_INVALID;
		}
		ide->on = 1;
		ide->napproved = 0;
		ide->done = 0;
		return cgtp_buf_append_str(reply, "on");
	}
	if (strcmp(args, "off") == 0) {
		ide->on = 0;
		ide->napproved = 0;
		return cgtp_buf_append_str(reply, "off");
	}
	if (!ide->on)
		return cgtp_buf_append_str(reply, "IDE mode is off");
	if (strcmp(args, "status") == 0 || strcmp(args, "diff") == 0)
		return show_git(ide, args[0] == 'd', reply);
	if (ide->container[0])
		snprintf(line, sizeof line, "Build container: %s %s%s\nTemplates:", ide->container,
		         ide->docker ? ide->image : ide->root, ide->network ? " (network)" : "");
	else
		snprintf(line, sizeof line, "No build container registered, so nothing can run. Set "
		         "ide.container=bwrap and ide.root=DIR.\nTemplates:");
	err = cgtp_buf_append_str(reply, line);
	for (i = 0; err == CGTP_OK && i < NTEMPLATES; i++) {
		err = cgtp_buf_append_str(reply, " ");
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(reply, templates[i].name);
	}
	return err;
}

static cgtp_err fail(const cgtp_toolset_env *env, const char *why, const char *detail)
{
	snprintf(env->errbuf, env->errcap, "%s%s%s", why, detail ? ": " : "", detail ? detail : "");
	return CGTP_ERR_INVALID;
}

static int image_name_ok(const char *s)
{
	if (!*s || *s == '-' || strlen(s) >= 256)
		return 0;
	return s[strspn(s, "abcdefghijklmnopqrstuvwxyz0123456789./:_-@")] == '\0';
}

static cgtp_err edge(struct ide *ide, const char *before, const char *after)
{
	size_t u;
	size_t v;
	cgtp_err err = cgtp_depgraph_vertex(ide->graph, before, &u);

	if (err == CGTP_OK)
		err = cgtp_depgraph_vertex(ide->graph, after, &v);
	if (err == CGTP_OK)
		err = cgtp_depgraph_edge(ide->graph, u, v);
	return err;
}

/* The default order plus the ide.after.NODE=A,B settings, which must keep
 * the graph acyclic. */
static cgtp_err build_graph(struct ide *ide, const cgtp_toolset_env *env)
{
	cgtp_vertex_set cycle = 0;
	size_t i;
	size_t used;
	cgtp_err err = cgtp_depgraph_new(&ide->graph);

	for (i = 0; err == CGTP_OK && i < sizeof default_edges / sizeof default_edges[0]; i++)
		err = edge(ide, default_edges[i].before, default_edges[i].after);
	for (i = 0; err == CGTP_OK && i < env->count; i++) {
		const char *list = env->values[i];

		if (strncmp(env->keys[i], "after.", 6) != 0)
			continue;
		while (err == CGTP_OK && *list) {
			char before[CGTP_DEPGRAPH_NAME_MAX];
			size_t n;

			list += strspn(list, ", ");
			n = strcspn(list, ", ");
			if (n >= sizeof before)
				return fail(env, "name too long in", env->keys[i]);
			if (n) {
				memcpy(before, list, n);
				before[n] = '\0';
				err = edge(ide, before, env->keys[i] + 6);
			}
			list += n;
		}
		if (err != CGTP_OK)
			return fail(env, "invalid dependency", env->keys[i]);
	}
	if (err != CGTP_OK)
		return err;
	if (cgtp_depgraph_acyclic(ide->graph, &cycle))
		return CGTP_OK;
	snprintf(env->errbuf, env->errcap, "ide.after settings form a cycle through:");
	for (i = 0; i < cgtp_depgraph_order_of(ide->graph); i++) {
		if (!(cycle & cgtp_vertex(i)))
			continue;
		used = strlen(env->errbuf);
		snprintf(env->errbuf + used, env->errcap - used, " %s",
		         cgtp_depgraph_name(ide->graph, i));
	}
	return CGTP_ERR_INVALID;
}

static cgtp_err configure(struct ide *ide, const cgtp_toolset_env *env)
{
	const char *container = NULL;
	const char *root = NULL;
	const char *program = NULL;
	char reason[512];
	size_t i;

	for (i = 0; i < env->count; i++) {
		const char *k = env->keys[i];
		const char *v = env->values[i];

		if (strcmp(k, "container") == 0) {
			container = v;
		} else if (strcmp(k, "root") == 0) {
			root = v;
		} else if (strcmp(k, "image") == 0) {
			if (!image_name_ok(v))
				return fail(env, "ide.image is not an image name", v);
			snprintf(ide->image, sizeof ide->image, "%s", v);
		} else if (strcmp(k, "program") == 0) {
			program = v;
		} else if (strcmp(k, "network") == 0) {
			if (strcmp(v, "true") != 0 && strcmp(v, "false") != 0)
				return fail(env, "ide.network must be true or false", NULL);
			ide->network = v[0] == 't';
		} else if (strcmp(k, "timeout") == 0) {
			long n = strtol(v, NULL, 10);

			if (n < 1 || n > 3600)
				return fail(env, "ide.timeout must be 1 to 3600 seconds", NULL);
			ide->timeout_ms = (int)n * 1000;
		} else if (strncmp(k, "after.", 6) == 0 && k[6]) {
			/* Read by build_graph(). */
		} else {
			return fail(env, "unknown setting ide.", k);
		}
	}
	if (cgtp_sandbox_trusted_program("/usr/bin/git", ide->git, sizeof ide->git, reason,
	                                 sizeof reason) != CGTP_OK)
		snprintf(ide->git, sizeof ide->git, "/usr/bin/git");
	if (!container)
		return CGTP_OK;
	if (strcmp(container, "bwrap") != 0 && strcmp(container, "docker") != 0)
		return fail(env, "ide.container must be bwrap or docker", NULL);
	ide->docker = container[0] == 'd';
	if (!program)
		program = ide->docker ? "/usr/bin/docker" : "/usr/bin/bwrap";
	if (cgtp_sandbox_trusted_program(program, ide->program, sizeof ide->program, reason,
	                                 sizeof reason) != CGTP_OK)
		return fail(env, "ide.program", reason);
	if (ide->docker) {
		if (!ide->image[0])
			return fail(env, "ide.container=docker needs ide.image", NULL);
	} else {
		if (!root)
			return fail(env, "ide.container=bwrap needs ide.root", NULL);
		if (cgtp_sandbox_trusted_dir(root, ide->root, sizeof ide->root, reason,
		                             sizeof reason) != CGTP_OK)
			return fail(env, "ide.root", reason);
		/* The host's own file system is never a build root. */
		if (strcmp(ide->root, "/") == 0)
			return fail(env, "ide.root must be a separate root, not /", NULL);
	}
	snprintf(ide->container, sizeof ide->container, "%s", container);
	return CGTP_OK;
}

static cgtp_err ide_create(const cgtp_toolset_env *env, cgtp_tool_host **out)
{
	struct ide *ide = calloc(1, sizeof *ide);
	cgtp_err err;

	*out = NULL;
	if (!ide)
		return CGTP_ERR_NOMEM;
	ide->timeout_ms = DEFAULT_TIMEOUT * 1000;
	err = configure(ide, env);
	if (err == CGTP_OK)
		err = build_graph(ide, env);
	if (err != CGTP_OK) {
		cgtp_depgraph_free(ide->graph);
		free(ide);
		return err;
	}
	ide->host.self = ide;
	ide->host.prepare = ide_prepare;
	ide->host.preview = ide_preview;
	ide->host.call = ide_call;
	*out = &ide->host;
	return CGTP_OK;
}

static void ide_destroy(cgtp_tool_host *host)
{
	if (host)
		cgtp_depgraph_free(((struct ide *)host)->graph);
	free(host);
}

static const cgtp_toolset_iface ide_iface = { "ide", ide_create, ide_destroy, ide_command };

static const cgtp_module_info ide_info = {
	CGTP_MODULE_ABI_VERSION,
	CGTP_MODULE_TOOLS,
	"tools_ide",
	CGTP_TOOLSET_IFACE_VERSION,
	NULL,
	NULL,
	&ide_iface
};

CGTP_MODULE_ENTRY(&ide_info)
