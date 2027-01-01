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

/* NUL separated names, as git reports them. `*cut` is set when there were
* more than fit. */
static cgtp_err list_files(const struct index *ix, cgtp_cancel_fn cancelled, void *cancel_data,
	cgtp_buf *out, int *cut)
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
	*cut = 0;
	/* git is killed once the limit is reached, so its status says nothing. */
	if (err == CGTP_OK && res.truncated) {
		while (out->len && out->data[out->len - 1] != '\0')
			out->len--;
		*cut = 1;
	} else if (err == CGTP_OK && (res.exit_status != 0 || res.timed_out)) {
		err = CGTP_ERR_IO;
	}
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

enum language { LANG_OTHER, LANG_C, LANG_SCRIPT, LANG_PYTHON };

static enum language language_of(const char *path)
{
	static const struct {
		const char *suffix;
		enum language lang;
	} known[] = {
		{ ".c", LANG_C }, { ".h", LANG_C }, { ".cc", LANG_C }, { ".cpp", LANG_C },
		{ ".hpp", LANG_C }, { ".java", LANG_C }, { ".go", LANG_C }, { ".rs", LANG_C },
		{ ".js", LANG_SCRIPT }, { ".mjs", LANG_SCRIPT }, { ".jsx", LANG_SCRIPT },
		{ ".ts", LANG_SCRIPT }, { ".tsx", LANG_SCRIPT }, { ".py", LANG_PYTHON }
	};
	const char *dot = strrchr(path, '.');
	size_t i;

	for (i = 0; dot && i < sizeof known / sizeof known[0]; i++) {
		if (strcmp(dot, known[i].suffix) == 0)
			return known[i].lang;
	}
	return LANG_OTHER;
}

/* Overwrites comments and the inside of strings with blanks, keeping the
 * lines, so that nothing written there looks like code. */
static void blank(char *s, size_t len, enum language lang)
{
	size_t i = 0;

	while (lang != LANG_OTHER && i < len) {
		char c = s[i];
		char next = i + 1 < len ? s[i + 1] : '\0';
		int python = lang == LANG_PYTHON;
		int triple = python && (c == '"' || c == '\'') && next == c && i + 2 < len &&
		             s[i + 2] == c;

		if ((python && c == '#') || (!python && c == '/' && next == '/')) {
			while (i < len && s[i] != '\n')
				s[i++] = ' ';
		} else if (!python && c == '/' && next == '*') {
			while (i < len && !(s[i] == '*' && i + 1 < len && s[i + 1] == '/')) {
				if (s[i] != '\n')
					s[i] = ' ';
				i++;
			}
			if (i < len) {
				s[i] = s[i + 1] = ' ';
				i += 2;
			}
		} else if (c == '"' || c == '`' ||
		           (c == '\'' && (lang != LANG_C || next == '\\' ||
		                          (i + 2 < len && s[i + 2] == '\'')))) {
			size_t quotes = triple ? 3 : 1;

			i += quotes;
			while (i < len) {
				if (s[i] == c && (!triple || (i + 2 < len && s[i + 1] == c && s[i + 2] == c)))
					break;
				/* An unclosed quote ends with its line. */
				if (s[i] == '\n' && !triple && c != '`')
					break;
				if (s[i] == '\\' && i + 1 < len && s[i + 1] != '\n')
					s[i++] = ' ';
				if (s[i] != '\n')
					s[i] = ' ';
				i++;
			}
			if (i < len && s[i] == c)
				i += quotes;
		} else {
			i++;
		}
	}
}

/* True when the parameter list opening at `s` is followed by ';' or ',',
 * which makes it a declaration or a call, not a definition. */
static int declaration(const char *s, size_t len)
{
	size_t i;
	int depth = 0;

	for (i = 0; i < len; i++) {
		if (s[i] == '(')
			depth++;
		else if (s[i] == ')' && --depth == 0)
			break;
	}
	for (i++; i < len && strchr(" \t\r\n", s[i]); i++)
		;
	return i < len && (s[i] == ';' || s[i] == ',');
}

/* The name defined by the line of `n` bytes, or zero. `rest` counts the
 * bytes from the line's start to the end of the file. */
static int definition(const char *line, size_t n, size_t rest, enum language lang, char *name,
                      size_t cap)
{
	static const char *const keywords[] = {
		"struct", "class", "enum", "union", "interface", "trait", "def", "fn", "func",
		"function"
	};
	static const char *const statements[] = {
		"if", "for", "while", "switch", "return", "else", "case", "do", "sizeof", "func",
		"function"
	};
	size_t indent = 0;
	size_t i;
	const char *open;
	size_t end;

	while (indent < n && (line[indent] == ' ' || line[indent] == '\t'))
		indent++;
	if (indent < n && line[indent] == '#') {
		for (i = indent + 1; i < n && (line[i] == ' ' || line[i] == '\t'); i++)
			;
		if (n - i <= 6 || strncmp(line + i, "define", 6) != 0 ||
		    (line[i + 6] != ' ' && line[i + 6] != '\t'))
			return 0;
		for (i += 6; i < n && (line[i] == ' ' || line[i] == '\t'); i++)
			;
		return identifier(line + i, n - i, name, cap) != 0;
	}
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
				/* A Go method names its receiver first. */
				if (at < n && line[at] == '(' && strcmp(keywords[k], "func") == 0) {
					while (at < n && line[at] != ')')
						at++;
					while (at < n && (line[at] == ')' || line[at] == ' '))
						at++;
				}
				len = identifier(line + at, n - at, name, cap);
				if (!len)
					break;
				at += len;
				while (at < n && line[at] == ' ')
					at++;
				/* "struct foo *p;" uses a type, it does not define it; a
				 * function may still follow, as in "struct foo *get(". */
				if (at < n && !strchr("{(:<[\r", line[at]) &&
				    strncmp(line + at, "extends", 7) != 0 &&
				    strncmp(line + at, "implements", 10) != 0)
					goto function;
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
function:
	/* A C style function: unindented, "name(" and no ';' at the end. */
	if (lang == LANG_PYTHON || indent != 0 || n == 0 || !word_char(line[0]))
		return 0;
	open = memchr(line, '(', n);
	if (!open || memchr(line, '=', (size_t)(open - line)))
		return 0;
	end = n;
	while (end > 0 && (line[end - 1] == ' ' || line[end - 1] == '\t' || line[end - 1] == '\r'))
		end--;
	if (end == 0 || line[end - 1] == ';' || declaration(open, rest - (size_t)(open - line)))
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
                     const char *name, cgtp_buf *out, int *hits, char *reason, size_t reason_cap)
{
	enum language lang = language_of(path);
	char *code = NULL;
	int continued = 0;
	char *data = NULL;
	size_t len = 0;
	size_t pos = 0;
	size_t line = 0;
	cgtp_err err = CGTP_OK;

	/* A search passes over what cannot be read; a single file reports it. */
	if (cgtp_project_read(ix->project, path, &data, &len, reason, reason_cap) != CGTP_OK)
		return CGTP_OK;
	if (reason_cap)
		reason[0] = '\0';
	if (!match) {
		code = malloc(len + 1);
		if (!code) {
			free(data);
			return CGTP_ERR_NOMEM;
		}
		memcpy(code, data, len + 1);
		blank(code, len, lang);
	}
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

			/* The body of a multi line macro defines nothing. */
			hit = !continued &&
			      definition(code + pos, n, len - pos, lang, found, sizeof found) &&
			      (!name || strcmp(found, name) == 0);
			continued = (n && s[n - 1] == '\\') || (n > 1 && s[n - 1] == '\r' && s[n - 2] == '\\');
		}
		if (hit) {
			err = append_hit(out, path, line, s, n);
			(*hits)++;
		}
		pos += n + 1;
	}
	free(code);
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
	int cut = 0;
	char reason[512] = "";
	cgtp_err err;

	if (strcmp(tool, "index_outline") == 0) {
		if (!path)
			goto invalid;
		snprintf(reason, sizeof reason, "Refused: cannot read that file");
		err = scan(ix, path, NULL, NULL, out, &hits, reason, sizeof reason);
		if (err == CGTP_OK && reason[0]) {
			*is_error = 1;
			err = cgtp_buf_append_str(out, reason);
		}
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
	err = list_files(ix, cancelled, cancel_data, &files, &cut);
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
			err = scan(ix, file, match, name, out, &hits, NULL, 0);
		}
		if (cancelled && cancelled(cancel_data))
			err = CGTP_ERR_CANCELLED;
	}
	cut = cut || count == MAX_FILES;
	cgtp_buf_free(&files);
done:
	cgtp_match_free(match);
	cgtp_match_free(only);
	if (err == CGTP_OK && !out->len)
		err = cgtp_buf_append_str(out, "(nothing found)\n");
	if (err == CGTP_OK && !*is_error && (cut || hits == MAX_HITS || out->len >= RESULT_LIMIT))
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
	int cut = 0;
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
	err = list_files(ix, NULL, NULL, &files, &cut);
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
		snprintf(line, sizeof line, "%zu%s files indexed in %s", count,
		         cut || count == MAX_FILES ? "+" : "", ix->project);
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
