/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * A small index of the project for /ide, so the model finds things without
 * reading whole trees. The file list comes from git (tracked and new, not
 * ignored), secrets are left out, and files are scanned on each question, so
 * answers are never stale. Symbols are recognised by shape, which is enough
 * for C, C++, Java, JavaScript, Python, Go and Rust.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "match.h"
#include "module.h"
#include "process.h"
#include "project.h"
#include "sandbox.h"
#include "toolhost.h"

#define MAX_FILES 5000
#define MAX_HITS 100
#define LIST_LIMIT (256u * 1024u)
#define RESULT_LIMIT (48u * 1024u)

struct index {
	cgtp_tool_host host;
	int on;
	char project[CGTP_PROJECT_PATH_MAX];
};

static const cgtp_tool_def defs[] = {
	{ "index_files", "List project files whose path matches a pattern (* any, ? one, "
	  "# number, @ word, | or). Empty pattern lists all.",
	  "{\"type\":\"object\",\"properties\":{\"pattern\":{\"type\":\"string\"}}}" },
	{ "index_search", "Search the text of all project files; same pattern language. Lower case "
	  "ignores case.",
	  "{\"type\":\"object\",\"properties\":{\"pattern\":{\"type\":\"string\"},"
	  "\"files\":{\"type\":\"string\",\"description\":\"only paths matching this\"}},"
	  "\"required\":[\"pattern\"]}" },
	{ "index_outline", "Functions, types and macros of one file with line numbers.",
	  "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},"
	  "\"required\":[\"path\"]}" },
	{ "index_definition", "Where a function, type or macro of this exact name is defined.",
	  "{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"}},"
	  "\"required\":[\"name\"]}" }
};

/* NUL separated names, as git reports them. */
static cgtp_err list_files(const struct index *ix, cgtp_cancel_fn cancelled, void *cancel_data,
                           cgtp_buf *out)
{
	static const char *const keep[] = { "PATH", "HOME", NULL };
	const char *argv[] = {
		"/usr/bin/git", "-C", ix->project, "-c", "core.fsmonitor=false",
		"-c", "core.hooksPath=/dev/null", "ls-files", "-z", "--cached", "--others",
		"--exclude-standard", NULL
	};
	cgtp_spawn_options o = { 0 };
	cgtp_run_result res;
	cgtp_err err;

	o.argv = argv;
	o.env_keep = keep;
	err = cgtp_proc_run(&o, "", 0, out, LIST_LIMIT, 30000, cancelled, cancel_data, &res);
	if (err == CGTP_OK && (res.exit_status != 0 || res.timed_out))
		err = CGTP_ERR_IO;
	return err;
}

static int word_char(char c)
{
	return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
	       (unsigned char)c >= 0x80;
}

/* Copies the identifier at `s` and returns its length. */
static size_t identifier(const char *s, size_t n, char *out, size_t cap)
{
	size_t i = 0;

	while (i < n && word_char(s[i]))
		i++;
	if (i == 0 || i >= cap)
		return 0;
	memcpy(out, s, i);
	out[i] = '\0';
	return i;
}

/* The name defined by a line, or zero. */
static int definition(const char *line, size_t n, char *name, size_t cap)
{
	static const char *const keywords[] = {
		"struct", "class", "enum", "union", "interface", "trait", "def", "fn", "func",
		"function", "#define"
	};
	static const char *const statements[] = {
		"if", "for", "while", "switch", "return", "else", "case", "do", "sizeof"
	};
	size_t indent = 0;
	size_t i;
	const char *open;
	size_t end;

	while (indent < n && (line[indent] == ' ' || line[indent] == '\t'))
		indent++;
	/* Modifiers before a keyword do not matter. */
	i = indent;
	while (i < n) {
		size_t k;

		for (k = 0; k < sizeof keywords / sizeof keywords[0]; k++) {
			size_t m = strlen(keywords[k]);

			if (n - i > m && strncmp(line + i, keywords[k], m) == 0 &&
			    (line[i + m] == ' ' || line[i + m] == '\t')) {
				size_t at = i + m;
				size_t len;

				while (at < n && (line[at] == ' ' || line[at] == '\t'))
					at++;
				len = identifier(line + at, n - at, name, cap);
				if (!len)
					break;
				at += len;
				while (at < n && line[at] == ' ')
					at++;
				/* "struct foo *p;" uses a type, it does not define it. */
				if (keywords[k][0] != '#' && at < n &&
				    !strchr("{(:<", line[at]) && strncmp(line + at, "extends", 7) != 0 &&
				    strncmp(line + at, "implements", 10) != 0)
					return 0;
				return 1;
			}
		}
		{
			size_t len = 0;

			while (i + len < n && word_char(line[i + len]))
				len++;
			if (!len || i + len >= n || line[i + len] != ' ')
				break;
			i += len + 1;
		}
	}
	/* A C style function: unindented, "name(" and no ';' at the end. */
	if (indent != 0 || n == 0 || !word_char(line[0]))
		return 0;
	open = memchr(line, '(', n);
	if (!open || memchr(line, '=', (size_t)(open - line)))
		return 0;
	end = n;
	while (end > 0 && (line[end - 1] == ' ' || line[end - 1] == '\t' || line[end - 1] == '\r'))
		end--;
	if (end == 0 || line[end - 1] == ';')
		return 0;
	i = (size_t)(open - line);
	while (i > 0 && line[i - 1] == ' ')
		i--;
	end = i;
	while (i > 0 && word_char(line[i - 1]))
		i--;
	if (!identifier(line + i, end - i, name, cap))
		return 0;
	for (end = 0; end < sizeof statements / sizeof statements[0]; end++) {
		if (strcmp(name, statements[end]) == 0)
			return 0;
	}
	return 1;
}

static cgtp_err append_hit(cgtp_buf *out, const char *path, size_t line, const char *text,
                           size_t n)
{
	char head[CGTP_PROJECT_PATH_MAX + 32];
	cgtp_err err;

	snprintf(head, sizeof head, "%s:%zu: ", path, line);
	err = cgtp_buf_append_str(out, head);
	if (err == CGTP_OK)
		err = cgtp_buf_append(out, text, n > 200 ? 200 : n);
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, "\n");
	return err;
}

/* Scans one file for matching lines, or definitions when `match` is NULL
 * (all of them when `name` is NULL too). */
static cgtp_err scan(const struct index *ix, const char *path, const cgtp_match *match,
                     const char *name, cgtp_buf *out, int *hits)
{
	char *data = NULL;
	size_t len = 0;
	size_t pos = 0;
	size_t line = 0;
	char reason[256];
	cgtp_err err = CGTP_OK;

	if (cgtp_project_read(ix->project, path, &data, &len, reason, sizeof reason) != CGTP_OK)
		return CGTP_OK;
	while (err == CGTP_OK && pos < len && *hits < MAX_HITS && out->len < RESULT_LIMIT) {
		const char *s = data + pos;
		const char *nl = memchr(s, '\n', len - pos);
		size_t n = nl ? (size_t)(nl - s) : len - pos;
		int hit;

		line++;
		if (match) {
			hit = cgtp_match_count(match, s, n) > 0;
		} else {
			char found[128];

			hit = definition(s, n, found, sizeof found) && (!name || strcmp(found, name) == 0);
		}
		if (hit) {
			err = append_hit(out, path, line, s, n);
			(*hits)++;
		}
		pos += n + 1;
	}
	free(data);
	return err;
}

static cgtp_err query(struct index *ix, const char *tool, const cgtp_json *in,
                      cgtp_cancel_fn cancelled, void *cancel_data, cgtp_buf *out, int *is_error)
{
	const char *pattern = cgtp_json_string(cgtp_json_get(in, "pattern"), NULL);
	const char *filter = cgtp_json_string(cgtp_json_get(in, "files"), NULL);
	const char *name = cgtp_json_string(cgtp_json_get(in, "name"), NULL);
	const char *path = cgtp_json_string(cgtp_json_get(in, "path"), NULL);
	int listing = strcmp(tool, "index_files") == 0;
	int searching = strcmp(tool, "index_search") == 0;
	cgtp_match *match = NULL;
	cgtp_match *only = NULL;
	cgtp_buf files;
	size_t pos = 0;
	size_t count = 0;
	int hits = 0;
	cgtp_err err;

	if (strcmp(tool, "index_outline") == 0) {
		if (!path)
			goto invalid;
		err = scan(ix, path, NULL, NULL, out, &hits);
		goto done;
	}
	if (searching && (!pattern || cgtp_match_new(pattern, &match) != CGTP_OK))
		goto invalid;
	if (strcmp(tool, "index_definition") == 0 && (!name || !*name))
		goto invalid;
	if (listing)
		filter = pattern;
	if (filter && *filter && cgtp_match_new(filter, &only) != CGTP_OK) {
		cgtp_match_free(match);
		goto invalid;
	}
	cgtp_buf_init(&files);
	err = list_files(ix, cancelled, cancel_data, &files);
	if (err == CGTP_ERR_IO) {
		*is_error = 1;
		err = cgtp_buf_append_str(out, "The index needs a git repository");
	}
	while (err == CGTP_OK && !*is_error && pos < files.len && count < MAX_FILES &&
	       hits < MAX_HITS && out->len < RESULT_LIMIT) {
		const char *file = files.data + pos;
		size_t n = strlen(file);

		pos += n + 1;
		if (!cgtp_project_name_ok(file) || (only && !cgtp_match_count(only, file, n)))
			continue;
		count++;
		if (listing) {
			err = cgtp_buf_append_str(out, file);
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(out, "\n");
		} else {
			err = scan(ix, file, match, name, out, &hits);
		}
		if (cancelled && cancelled(cancel_data))
			err = CGTP_ERR_CANCELLED;
	}
	cgtp_buf_free(&files);
done:
	cgtp_match_free(match);
	cgtp_match_free(only);
	if (err == CGTP_OK && !out->len)
		err = cgtp_buf_append_str(out, "(nothing found)");
	else if (err == CGTP_OK && (hits == MAX_HITS || out->len >= RESULT_LIMIT))
		err = cgtp_buf_append_str(out, "[more results cut off; narrow the pattern]");
	return err;

invalid:
	*is_error = 1;
	return cgtp_buf_append_str(out, "Refused: invalid input");
}

static const cgtp_tool_def *index_prepare(void *self, cgtp_cancel_fn cancelled, void *cancel_data,
                                          cgtp_notice_fn notice, void *notice_data, size_t *count)
{
	struct index *ix = self;

	(void)cancelled;
	(void)cancel_data;
	(void)notice;
	(void)notice_data;
	*count = ix->on ? sizeof defs / sizeof defs[0] : 0;
	return defs;
}

static cgtp_err index_preview(void *self, const char *name, const char *input, char **text)
{
	(void)self;
	(void)name;
	(void)input;
	*text = NULL;
	return CGTP_OK;
}

static cgtp_err index_call(void *self, const char *name, const char *input,
                           cgtp_cancel_fn cancelled, void *cancel_data, cgtp_buf *out,
                           int *is_error)
{
	struct index *ix = self;
	cgtp_json *in = NULL;
	cgtp_err err;

	*is_error = 0;
	if (!ix->on || cgtp_json_parse(input, strlen(input), &in) != CGTP_OK) {
		*is_error = 1;
		return cgtp_buf_append_str(out, "Refused: invalid input or IDE mode is off");
	}
	err = query(ix, name, in, cancelled, cancel_data, out, is_error);
	cgtp_json_free(in);
	return err;
}

static cgtp_err index_command(cgtp_tool_host *host, const char *args, cgtp_buf *reply)
{
	struct index *ix = (struct index *)host;
	char why[256] = "";
	cgtp_buf files;
	size_t pos = 0;
	size_t count = 0;
	char line[CGTP_PROJECT_PATH_MAX + 64];
	cgtp_err err;

	if (strcmp(args, "on") == 0) {
		ix->on = cgtp_project_root(".", ix->project, sizeof ix->project, why, sizeof why) ==
		         CGTP_OK;
		return cgtp_buf_append_str(reply, ix->on ? "on" : why);
	}
	if (strcmp(args, "off") == 0) {
		ix->on = 0;
		return cgtp_buf_append_str(reply, "off");
	}
	if (!ix->on)
		return cgtp_buf_append_str(reply, "The index works in IDE mode: /ide on");
	cgtp_buf_init(&files);
	err = list_files(ix, NULL, NULL, &files);
	while (err == CGTP_OK && pos < files.len && count < MAX_FILES) {
		const char *file = files.data + pos;

		pos += strlen(file) + 1;
		if (!cgtp_project_name_ok(file))
			continue;
		count++;
		if (strcmp(args, "files") == 0) {
			err = cgtp_buf_append_str(reply, file);
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(reply, "\n");
		}
	}
	if (err == CGTP_OK && strcmp(args, "files") != 0) {
		snprintf(line, sizeof line, "%zu files indexed in %s", count, ix->project);
		err = cgtp_buf_append_str(reply, line);
	}
	cgtp_buf_free(&files);
	return err;
}

static cgtp_err index_create(const cgtp_toolset_env *env, cgtp_tool_host **out)
{
	struct index *ix;

	*out = NULL;
	if (env->count) {
		snprintf(env->errbuf, env->errcap, "the index has no settings");
		return CGTP_ERR_INVALID;
	}
	ix = calloc(1, sizeof *ix);
	if (!ix)
		return CGTP_ERR_NOMEM;
	ix->host.self = ix;
	ix->host.prepare = index_prepare;
	ix->host.preview = index_preview;
	ix->host.call = index_call;
	*out = &ix->host;
	return CGTP_OK;
}

static void index_destroy(cgtp_tool_host *host)
{
	free(host);
}

static const cgtp_toolset_iface index_iface = {
	"index", index_create, index_destroy, index_command
};

static const cgtp_module_info index_info = {
	CGTP_MODULE_ABI_VERSION,
	CGTP_MODULE_TOOLS,
	"tools_index",
	CGTP_TOOLSET_IFACE_VERSION,
	NULL,
	NULL,
	&index_iface
};

CGTP_MODULE_ENTRY(&index_info)
