/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Everything that changes the project. A change is planned once for the
 * preview the user approves and again when it runs; it runs only if both
 * plans read the same.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coreutils_internal.h"
#include "diff.h"
#include "sandbox.h"

#define MAX_TARGETS 20

struct target {
	char rel[CU_REL_MAX];
	char full[CGTP_PROJECT_PATH_MAX];
	char parent[CGTP_PROJECT_PATH_MAX];
	char kind;     /* as find's %y; 0 when nothing is there */
	char *content; /* the new text of a rewritten file */
	size_t len;
};

struct change {
	cgtp_buf view;
	struct target *t;
	size_t n;
	int content; /* rewrite files rather than run a program */
	enum cu_program program;
	int parents;
	const char *option; /* for chmod */
};

int cu_is_write(const char *name)
{
	static const char *const names[] = {
		"text_replace", "fs_sponge", "fs_mkdir", "fs_copy", "fs_move", "fs_remove", "fs_chmod"
	};
	size_t i;

	for (i = 0; i < sizeof names / sizeof names[0]; i++) {
		if (strcmp(name, names[i]) == 0)
			return 1;
	}
	return 0;
}

static void change_free(struct change *ch)
{
	size_t i;

	for (i = 0; ch->t && i < ch->n; i++)
		free(ch->t[i].content);
	free(ch->t);
	cgtp_buf_free(&ch->view);
}

/* The type of `full` itself, links not followed. */
static cgtp_err kind_of(struct cu_call *c, const char *full, char *kind)
{
	const char *argv[] = {
		"/usr/bin/find", "-P", "--", full, "-maxdepth", "0", "-printf", "%y", NULL
	};
	cgtp_buf out;
	int status = 0;
	cgtp_err err;

	*kind = 0;
	cgtp_buf_init(&out);
	err = cu_run(c, CU_FIND, argv, &out, 16, &status, NULL);
	if (err == CGTP_OK && status == 0 && out.len)
		*kind = out.data[0];
	else if (err == CGTP_OK && status != 1)
		err = CGTP_ERR_IO;
	cgtp_buf_free(&out);
	return err;
}

static int trim_name(const char *name, char *out, size_t cap)
{
	size_t n = name ? strlen(name) : 0;

	while (name && strncmp(name, "./", 2) == 0) {
		name += 2;
		n -= 2;
	}
	while (n > 1 && name[n - 1] == '/')
		n--;
	if (!n || n >= cap)
		return 0;
	memcpy(out, name, n);
	out[n] = '\0';
	return cgtp_project_name_ok(out);
}

/* Refuses a directory whose own name makes it secret, such as ".ssh". */
static int secret_dir(const char *rel)
{
	char probe[CU_REL_MAX + 4];

	snprintf(probe, sizeof probe, "%s/_", rel);
	return !cgtp_project_name_ok(probe);
}

/*
 * A name whose directory exists inside the project; the last component is
 * examined but not followed. Returns zero after reporting a refusal.
 */
static int target(struct cu_call *c, const char *name, struct target *t, cgtp_err *err)
{
	char rel[CU_REL_MAX];
	char parent[CU_REL_MAX];
	char resolved[CU_REL_MAX];
	char trusted[CGTP_PROJECT_PATH_MAX];
	char why[256];
	const char *base;
	char *slash;
	int n;

	*err = CGTP_OK;
	if (!trim_name(name, rel, sizeof rel)) {
		*err = cu_refuse(c, "this path is off limits", name ? name : "");
		return 0;
	}
	slash = strrchr(rel, '/');
	base = slash ? slash + 1 : rel;
	snprintf(parent, sizeof parent, "%.*s", slash ? (int)(slash - rel) : 0, rel);
	if (!cu_dir(c->cu, parent, resolved, sizeof resolved) ||
	    !cu_full(c->cu, resolved, t->parent, sizeof t->parent) ||
	    cgtp_sandbox_trusted_dir(t->parent, trusted, sizeof trusted, why,
	                             sizeof why) != CGTP_OK) {
		*err = cu_refuse(c, "its directory is missing or not inside the project", name);
		return 0;
	}
	n = snprintf(t->rel, sizeof t->rel, "%s%s%s", resolved, *resolved ? "/" : "", base);
	if (n <= 0 || (size_t)n >= sizeof t->rel || !cgtp_project_name_ok(t->rel) ||
	    !cu_full(c->cu, t->rel, t->full, sizeof t->full)) {
		*err = cu_refuse(c, "this path is off limits", name);
		return 0;
	}
	*err = kind_of(c, t->full, &t->kind);
	if (*err == CGTP_ERR_IO || *err == CGTP_ERR_UNSUPPORTED)
		*err = cu_refuse(c, "cannot be examined (needs a trusted /usr/bin/find)", name);
	else if (*err == CGTP_OK && t->kind == 'd' && secret_dir(t->rel))
		*err = cu_refuse(c, "this path is off limits", name);
	return *err == CGTP_OK && !*c->is_error;
}

/* The view of a rewrite: what the file is now against what it becomes. */
static int rewrite_view(struct cu_call *c, struct change *ch, struct target *t,
                        const char *before, size_t before_len, cgtp_err *err)
{
	size_t head;

	*err = cu_printf(&ch->view, "%s the project file %s\n\n", t->kind ? "Change" : "Create",
	                 t->rel);
	head = ch->view.len;
	if (*err == CGTP_OK)
		*err = cgtp_diff_unified(t->rel, before, before_len, t->content, t->len, &ch->view);
	if (*err == CGTP_OK && ch->view.len == head)
		*err = cgtp_buf_append_str(&ch->view, "(no change)\n");
	if (*err == CGTP_OK)
		*err = cgtp_buf_append_str(&ch->view, "\n");
	return *err == CGTP_OK && !*c->is_error;
}

static cgtp_err plan_sponge(struct cu_call *c, struct change *ch)
{
	size_t len = 0;
	const char *content = cgtp_json_string(cgtp_json_get(c->in, "content"), &len);
	int append = cu_flag(c->in, "append", 0);
	struct target *t = ch->t;
	char *before = NULL;
	size_t before_len = 0;
	cgtp_err err;

	if (!content || strlen(content) != len)
		return cu_refuse(c, "give the text content", NULL);
	if (!target(c, cu_string(c->in, "path"), t, &err))
		return err;
	ch->n = 1;
	ch->content = 1;
	if (t->kind && t->kind != 'f')
		return cu_refuse(c, "not a regular file", t->rel);
	if (t->kind && !cu_load(c, t->rel, &before, &before_len, &err))
		return err;
	t->len = len + (append ? before_len : 0);
	if (t->len > CGTP_PROJECT_FILE_MAX) {
		free(before);
		return cu_refuse(c, "larger than 256 KiB", t->rel);
	}
	t->content = malloc(t->len + 1);
	if (!t->content) {
		free(before);
		return CGTP_ERR_NOMEM;
	}
	if (t->len > len)
		memcpy(t->content, before, before_len);
	memcpy(t->content + t->len - len, content, len);
	t->content[t->len] = '\0';
	(void)rewrite_view(c, ch, t, before, before_len, &err);
	free(before);
	return err;
}

static cgtp_err plan_replace(struct cu_call *c, struct change *ch)
{
	const cgtp_json *paths = cgtp_json_get(c->in, "paths");
	size_t count = cgtp_json_size(paths);
	size_t changed = 0;
	size_t i;
	size_t k;
	cgtp_err err = CGTP_OK;

	if (!count || count > MAX_TARGETS)
		return cu_refuse(c, "give 1 to 20 paths", NULL);
	ch->content = 1;
	for (i = 0; i < count; i++) {
		const char *name = cgtp_json_string(cgtp_json_at(paths, i), NULL);
		struct target *t = &ch->t[changed];
		char *before = NULL;
		size_t len = 0;

		if (!target(c, name, t, &err))
			return err;
		if (t->kind != 'f')
			return cu_refuse(c, "not a regular file", t->rel);
		for (k = 0; k < changed; k++) {
			if (strcmp(ch->t[k].full, t->full) == 0)
				return cu_refuse(c, "named twice", t->rel);
		}
		if (!cu_load(c, t->rel, &before, &len, &err))
			return err;
		if (!cu_replaced(c, before, len, &t->content, &t->len, &err)) {
			free(before);
			return err;
		}
		ch->n = changed + 1;
		if (t->len == len && memcmp(t->content, before, len) == 0) {
			free(t->content);
			t->content = NULL;
			ch->n = changed;
		} else if (rewrite_view(c, ch, t, before, len, &err)) {
			changed++;
		}
		free(before);
		if (err != CGTP_OK)
			return err;
	}
	if (!changed)
		return cu_refuse(c, "the replacement changes nothing", NULL);
	return CGTP_OK;
}

static cgtp_err plan_mkdir(struct cu_call *c, struct change *ch)
{
	struct target *t = ch->t;
	const char *name = cu_string(c->in, "path");
	char rel[CU_REL_MAX];
	char existing[CU_REL_MAX];
	char resolved[CU_REL_MAX];
	char first[CGTP_PROJECT_PATH_MAX];
	char *slash;
	const char *rest;
	char kind = 0;
	int n;
	cgtp_err err;

	ch->program = CU_MKDIR;
	ch->parents = cu_flag(c->in, "parents", 0);
	if (!ch->parents) {
		if (!target(c, name, t, &err))
			return err;
		if (t->kind)
			return cu_refuse(c, "already exists", t->rel);
	} else {
		if (!trim_name(name, rel, sizeof rel))
			return cu_refuse(c, "this path is off limits", name ? name : "");
		strcpy(existing, rel);
		do {
			slash = strrchr(existing, '/');
			if (slash)
				*slash = '\0';
			else
				existing[0] = '\0';
		} while (!cu_dir(c->cu, existing, resolved, sizeof resolved) && *existing);
		if (!cu_dir(c->cu, existing, resolved, sizeof resolved))
			return cu_refuse(c, "no such project directory", NULL);
		rest = rel + strlen(existing) + (*existing ? 1 : 0);
		/* The first missing part must really be missing, not a link
		 * that mkdir -p would follow. */
		n = snprintf(first, sizeof first, "%s%s%s/%.*s", c->cu->project, *resolved ? "/" : "",
		             resolved, (int)strcspn(rest, "/"), rest);
		if (n <= 0 || (size_t)n >= sizeof first)
			return cu_refuse(c, "path too long", NULL);
		err = kind_of(c, first, &kind);
		if (err != CGTP_OK)
			return err == CGTP_ERR_CANCELLED ? err :
			       cu_refuse(c, "cannot be examined", rel);
		if (kind)
			return cu_refuse(c, "already exists or is in the way", rel);
		n = snprintf(t->rel, sizeof t->rel, "%s%s%s", resolved, *resolved ? "/" : "", rest);
		if (n <= 0 || (size_t)n >= sizeof t->rel || !cgtp_project_name_ok(t->rel) ||
		    !cu_full(c->cu, t->rel, t->full, sizeof t->full))
			return cu_refuse(c, "this path is off limits", rel);
	}
	if (secret_dir(t->rel))
		return cu_refuse(c, "this path is off limits", t->rel);
	ch->n = 1;
	return cu_printf(&ch->view, "Create the project directory %s%s\n", t->rel,
	                 ch->parents ? " (with missing parents)" : "");
}

static cgtp_err plan_transfer(struct cu_call *c, struct change *ch, int move)
{
	struct target *from = &ch->t[0];
	struct target *to = &ch->t[1];
	int overwrite = cu_flag(c->in, "overwrite", 0);
	cgtp_err err;

	ch->program = move ? CU_MV : CU_CP;
	if (!target(c, cu_string(c->in, "from"), from, &err) ||
	    !target(c, cu_string(c->in, "to"), to, &err))
		return err;
	ch->n = 2;
	if (from->kind != 'f' && !(move && from->kind == 'd'))
		return cu_refuse(c, move ? "no such file or directory (links are not moved)" :
		                 "no such regular file", from->rel);
	if (from->kind == 'd' && secret_dir(to->rel))
		return cu_refuse(c, "this path is off limits", to->rel);
	if (strcmp(from->full, to->full) == 0)
		return cu_refuse(c, "source and destination are the same", to->rel);
	if (to->kind && (to->kind != 'f' || from->kind != 'f'))
		return cu_refuse(c, "the destination exists; give a new name", to->rel);
	if (to->kind && !overwrite)
		return cu_refuse(c, "the destination exists (set overwrite)", to->rel);
	return cu_printf(&ch->view, "%s the project %s %s to %s%s\n", move ? "Move" : "Copy",
	                 from->kind == 'd' ? "directory" : "file", from->rel, to->rel,
	                 to->kind ? "\nThe existing destination file is OVERWRITTEN." : "");
}

static cgtp_err plan_remove(struct cu_call *c, struct change *ch)
{
	const cgtp_json *paths = cgtp_json_get(c->in, "paths");
	size_t count = cgtp_json_size(paths);
	size_t i;
	size_t k;
	cgtp_err err;

	if (!count || count > MAX_TARGETS)
		return cu_refuse(c, "give 1 to 20 paths", NULL);
	ch->program = CU_RM;
	err = cgtp_buf_append_str(&ch->view, "Delete from the project:\n");
	for (i = 0; err == CGTP_OK && i < count; i++) {
		struct target *t = &ch->t[i];
		const char *what = "file";

		if (!target(c, cgtp_json_string(cgtp_json_at(paths, i), NULL), t, &err))
			return err;
		ch->n = i + 1;
		for (k = 0; k < i; k++) {
			if (strcmp(ch->t[k].full, t->full) == 0)
				return cu_refuse(c, "named twice", t->rel);
		}
		if (t->kind == 'l') {
			what = "link (not what it points to)";
		} else if (t->kind == 'd') {
			const char *argv[] = {
				"/usr/bin/find", "-P", "--", t->full, "-mindepth", "1", "-maxdepth", "1",
				"-printf", "x", "-quit", NULL
			};
			cgtp_buf out;
			int status = 0;
			int empty;

			cgtp_buf_init(&out);
			err = cu_run(c, CU_FIND, argv, &out, 16, &status, NULL);
			empty = err == CGTP_OK && status == 0 && !out.len;
			cgtp_buf_free(&out);
			if (err != CGTP_OK)
				return err;
			if (!empty)
				return cu_refuse(c, "the directory is not empty; there is no recursive "
				                 "delete", t->rel);
			what = "empty directory";
		} else if (t->kind != 'f') {
			return cu_refuse(c, "no such file", t->rel);
		}
		err = cu_printf(&ch->view, "  %s %s\n", what, t->rel);
	}
	return err;
}

static cgtp_err plan_chmod(struct cu_call *c, struct change *ch)
{
	const cgtp_json *flag = cgtp_json_get(c->in, "executable");
	struct target *t = ch->t;
	cgtp_err err;

	if (!flag || cgtp_json_typeof(flag) != CGTP_JSON_BOOL)
		return cu_refuse(c, "say whether it is executable", NULL);
	ch->program = CU_CHMOD;
	ch->option = cgtp_json_bool(flag) ? "u+x" : "a-x";
	if (!target(c, cu_string(c->in, "path"), t, &err))
		return err;
	ch->n = 1;
	if (t->kind != 'f')
		return cu_refuse(c, "not a regular file", t->rel);
	return cu_printf(&ch->view, "Make the project file %s %sexecutable\n", t->rel,
	                 cgtp_json_bool(flag) ? "" : "not ");
}

/* On a refusal the reason is in the call's output and is_error is set. */
static cgtp_err plan(struct cu_call *c, const char *name, struct change *ch)
{
	memset(ch, 0, sizeof *ch);
	cgtp_buf_init(&ch->view);
	ch->t = calloc(MAX_TARGETS, sizeof *ch->t);
	if (!ch->t)
		return CGTP_ERR_NOMEM;
	if (strcmp(name, "fs_sponge") == 0)
		return plan_sponge(c, ch);
	if (strcmp(name, "text_replace") == 0)
		return plan_replace(c, ch);
	if (strcmp(name, "fs_mkdir") == 0)
		return plan_mkdir(c, ch);
	if (strcmp(name, "fs_copy") == 0)
		return plan_transfer(c, ch, 0);
	if (strcmp(name, "fs_move") == 0)
		return plan_transfer(c, ch, 1);
	if (strcmp(name, "fs_remove") == 0)
		return plan_remove(c, ch);
	return plan_chmod(c, ch);
}

static unsigned long long hash(unsigned long long h, const char *s)
{
	do {
		h = (h ^ (unsigned char)*s) * 1099511628211ULL;
	} while (*s++);
	return h;
}

static unsigned long long fingerprint(const char *name, const char *input, const char *view)
{
	return hash(hash(hash(14695981039346656037ULL, name), input), view);
}

cgtp_err cu_write_preview(struct cu_call *c, const char *name, const char *input, char **text)
{
	struct change ch;
	cgtp_err err = plan(c, name, &ch);

	/* A refused change needs no approval: call() explains the refusal. */
	if (err == CGTP_OK && !*c->is_error && ch.view.len) {
		c->cu->pending = 1;
		c->cu->fingerprint = fingerprint(name, input, ch.view.data);
		*text = cgtp_buf_steal(&ch.view, NULL);
	}
	change_free(&ch);
	return err;
}

/* A new file beside the target, filled and with the target's permissions. */
static cgtp_err stage(struct cu_call *c, const struct target *t, char *tmp, size_t cap)
{
	FILE *fp = NULL;
	unsigned i;
	int ok;
	int status = 0;
	cgtp_err err = CGTP_OK;

	for (i = 0; !fp && i < 100; i++) {
		int n = snprintf(tmp, cap, "%s/.cgtp-tmp-%u", t->parent, i);

		if (n <= 0 || (size_t)n >= cap)
			break;
		fp = fopen(tmp, "wbx");
	}
	if (!fp) {
		tmp[0] = '\0';
		return CGTP_ERR_IO;
	}
	ok = fwrite(t->content, 1, t->len, fp) == t->len;
	ok = fclose(fp) == 0 && ok;
	if (!ok)
		return CGTP_ERR_IO;
	if (t->kind) {
		const char *argv[] = {
			"/usr/bin/cp", "--attributes-only", "--preserve=mode", "--", t->full, tmp, NULL
		};

		err = cu_run(c, CU_CP, argv, NULL, 0, &status, NULL);
		if (err == CGTP_OK && status != 0)
			err = CGTP_ERR_IO;
	}
	return err;
}

/* Every file is staged before the first one is replaced. */
static cgtp_err rewrite(struct cu_call *c, const struct change *ch)
{
	char (*tmp)[CGTP_PROJECT_PATH_MAX] = calloc(ch->n, sizeof *tmp);
	cgtp_err err = CGTP_OK;
	size_t done = 0;
	size_t i;

	if (!tmp)
		return CGTP_ERR_NOMEM;
	for (i = 0; err == CGTP_OK && i < ch->n; i++)
		err = stage(c, &ch->t[i], tmp[i], sizeof tmp[i]);
	while (err == CGTP_OK && done < ch->n) {
		/* rename() replaces the old file in one step. */
		if (rename(tmp[done], ch->t[done].full) != 0)
			err = CGTP_ERR_IO;
		else
			done++;
	}
	for (i = done; i < ch->n; i++) {
		if (tmp[i][0])
			remove(tmp[i]);
	}
	free(tmp);
	if (err == CGTP_OK)
		return cu_printf(c->out, "Written %zu file%s.", ch->n, ch->n == 1 ? "" : "s");
	if (err == CGTP_ERR_CANCELLED || err == CGTP_ERR_NOMEM)
		return err;
	*c->is_error = 1;
	return cu_printf(c->out, "Writing failed; %zu of %zu files were replaced.", done, ch->n);
}

static cgtp_err program_change(struct cu_call *c, const struct change *ch)
{
	size_t i;

	for (i = 0; i < ch->n; i++) {
		const struct target *t = &ch->t[i];
		enum cu_program p = ch->program;
		const char *argv[8];
		size_t n = 0;
		cgtp_buf out;
		int status = 0;
		cgtp_err err;

		if (p == CU_RM && t->kind == 'd')
			p = CU_RMDIR;
		argv[n++] = p == CU_CP ? "/usr/bin/cp" : p == CU_MV ? "/usr/bin/mv" :
		            p == CU_RM ? "/usr/bin/rm" : p == CU_RMDIR ? "/usr/bin/rmdir" :
		            p == CU_MKDIR ? "/usr/bin/mkdir" : "/usr/bin/chmod";
		if (p == CU_CP || p == CU_MV)
			argv[n++] = "-T";
		if (p == CU_MKDIR && ch->parents)
			argv[n++] = "-p";
		if (p == CU_CHMOD) {
			argv[n++] = ch->option;
		}
		argv[n++] = "--";
		argv[n++] = t->full;
		if (p == CU_CP || p == CU_MV)
			argv[n++] = ch->t[1].full;
		argv[n] = NULL;
		cgtp_buf_init(&out);
		err = cu_run(c, p, argv, &out, 2048, &status, NULL);
		if (err == CGTP_OK && status != 0) {
			*c->is_error = 1;
			err = cu_printf(c->out, "Failed: %s", out.len ? out.data : "program error\n");
		}
		cgtp_buf_free(&out);
		if (err == CGTP_ERR_UNSUPPORTED)
			return cu_refuse(c, "the system program is missing or not trusted", argv[0]);
		if (err != CGTP_OK || *c->is_error)
			return err;
		/* One cp or mv takes both targets. */
		if (p == CU_CP || p == CU_MV)
			break;
	}
	return cgtp_buf_append_str(c->out, "Done.");
}

cgtp_err cu_write_call(struct cu_call *c, const char *name, const char *input)
{
	struct change ch;
	cgtp_err err = plan(c, name, &ch);

	if (err == CGTP_OK && !*c->is_error) {
		if (!c->cu->pending || !ch.view.len ||
		    c->cu->fingerprint != fingerprint(name, input, ch.view.data))
			err = cu_refuse(c, "this change was not approved, or the files changed since it "
			                "was; try again", NULL);
		else if (ch.content)
			err = rewrite(c, &ch);
		else
			err = program_change(c, &ch);
	}
	change_free(&ch);
	return err;
}
