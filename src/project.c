/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "project.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "expand.h"
#include "sandbox.h"

static cgtp_err refuse(char *reason, size_t cap, const char *why, const char *name)
{
	if (reason && cap)
		snprintf(reason, cap, "%s: %s", name, why);
	return CGTP_ERR_INVALID;
}

cgtp_err cgtp_project_root(const char *dir, char *root, size_t cap, char *reason,
                           size_t reason_cap)
{
	char canonical[CGTP_PROJECT_PATH_MAX];

	if (cgtp_sandbox_canonical_dir(dir, canonical, sizeof canonical) != CGTP_OK)
		return refuse(reason, reason_cap, "not a directory", dir);
	return cgtp_sandbox_trusted_dir(canonical, root, cap, reason, reason_cap);
}

int cgtp_project_name_ok(const char *name)
{
	const char *p = name;

	if (!name || !*name || name[0] == '/' || name[0] == '-' || strlen(name) > 1024)
		return 0;
	while (*p) {
		size_t n = strcspn(p, "/");

		if (n == 0 || (n == 1 && p[0] == '.') || (n == 2 && strncmp(p, "..", 2) == 0) ||
		    (n >= 5 && strncmp(p, ".cgtp", 5) == 0) || (n == 4 && strncmp(p, ".git", 4) == 0))
			return 0;
		p += n;
		if (*p == '/')
			p++;
	}
	for (p = name; *p; p++) {
		if ((unsigned char)*p < 0x20 || *p == 0x7F)
			return 0;
	}
	return !cgtp_expand_is_secret(name);
}

static cgtp_err join(const char *root, const char *name, char *out, size_t cap)
{
	int n = snprintf(out, cap, "%s/%s", root, name);

	return n > 0 && (size_t)n < cap ? CGTP_OK : CGTP_ERR_INVALID;
}

cgtp_err cgtp_project_read(const char *root, const char *name, char **data, size_t *len,
                           char *reason, size_t reason_cap)
{
	char path[CGTP_PROJECT_PATH_MAX];
	char resolved[CGTP_PROJECT_PATH_MAX];
	cgtp_err err;

	*data = NULL;
	*len = 0;
	if (!cgtp_project_name_ok(name) || join(root, name, path, sizeof path) != CGTP_OK)
		return refuse(reason, reason_cap, "this file is off limits", name ? name : "");
	if (!cgtp_sandbox_file_under(root, path, resolved, sizeof resolved) ||
	    cgtp_expand_is_secret(resolved + strlen(root)))
		return refuse(reason, reason_cap, "no such project file", name);
	err = cgtp_expand_read_file(resolved, CGTP_PROJECT_FILE_MAX, data, len);
	if (err != CGTP_OK) {
		refuse(reason, reason_cap, "cannot be read (at most 256 KiB)", name);
		return err;
	}
	if (!cgtp_expand_is_text(*data, *len)) {
		free(*data);
		*data = NULL;
		return refuse(reason, reason_cap, "is not a text file", name);
	}
	return CGTP_OK;
}

/* The directory holding `name` must itself resolve inside the project. */
static int parent_inside(const char *root, const char *path)
{
	char dir[CGTP_PROJECT_PATH_MAX];
	char resolved[CGTP_PROJECT_PATH_MAX];
	char reason[256];
	size_t n = strlen(root);
	const char *slash = strrchr(path, '/');

	if (!slash || (size_t)(slash - path) >= sizeof dir)
		return 0;
	memcpy(dir, path, (size_t)(slash - path));
	dir[slash - path] = '\0';
	return cgtp_sandbox_trusted_dir(dir, resolved, sizeof resolved, reason, sizeof reason) ==
	       CGTP_OK && strncmp(resolved, root, n) == 0 &&
	       (resolved[n] == '\0' || resolved[n] == '/');
}

cgtp_err cgtp_project_write(const char *root, const char *name, const char *data, size_t len,
                            char *reason, size_t reason_cap)
{
	char path[CGTP_PROJECT_PATH_MAX];
	char resolved[CGTP_PROJECT_PATH_MAX];
	const char *mode = "wb";
	FILE *fp;
	int ok;

	if (!cgtp_project_name_ok(name) || join(root, name, path, sizeof path) != CGTP_OK)
		return refuse(reason, reason_cap, "this file is off limits", name ? name : "");
	if (len > CGTP_PROJECT_FILE_MAX)
		return refuse(reason, reason_cap, "larger than 256 KiB", name);
	if (!parent_inside(root, path))
		return refuse(reason, reason_cap, "its directory is not inside the project", name);
	if (cgtp_sandbox_file_under(root, path, resolved, sizeof resolved)) {
		if (cgtp_expand_is_secret(resolved + strlen(root)))
			return refuse(reason, reason_cap, "this file is off limits", name);
		fp = fopen(resolved, mode);
	} else {
		/* Exclusive creation never follows a link that points elsewhere. */
		fp = fopen(path, "wbx");
	}
	if (!fp)
		return refuse(reason, reason_cap, "cannot be written", name);
	ok = fwrite(data, 1, len, fp) == len;
	ok = fclose(fp) == 0 && ok;
	if (!ok) {
		refuse(reason, reason_cap, "writing failed", name);
		return CGTP_ERR_IO;
	}
	return CGTP_OK;
}

int cgtp_project_in_scope(const char *scope, const char *name)
{
	size_t n = strlen(scope);

	if (n == 0)
		return 0;
	if (scope[n - 1] == '/')
		return strncmp(name, scope, n) == 0 && name[n] != '\0';
	return strcmp(scope, name) == 0;
}

int cgtp_project_scopes_overlap(const char *a, const char *b)
{
	size_t n = strlen(a);
	size_t m = strlen(b);

	if (strcmp(a, b) == 0)
		return 1;
	if (n > 0 && a[n - 1] == '/' && strncmp(a, b, n) == 0)
		return 1;
	return m > 0 && b[m - 1] == '/' && strncmp(b, a, m) == 0;
}
