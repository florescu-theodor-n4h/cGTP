/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * File and text tools for /ide mode, in the manner of coreutils and
 * moreutils. Reading is done here; listing and changing the file system go
 * to the system's programs, started without a shell with fixed options.
 * Everything stays inside the project, secrets are refused, and every change
 * is shown to the user first.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coreutils_internal.h"
#include "module.h"
#include "process.h"
#include "sandbox.h"

#define DEFAULT_TIMEOUT 30

static const char *const program_paths[CU_NPROGRAMS] = {
	"/usr/bin/find", "/usr/bin/cp", "/usr/bin/mv", "/usr/bin/rm", "/usr/bin/rmdir",
	"/usr/bin/mkdir", "/usr/bin/chmod"
};

#define STR "{\"type\":\"string\"}"
#define INT "{\"type\":\"integer\"}"
#define BOOL "{\"type\":\"boolean\"}"
#define STRS "{\"type\":\"array\",\"items\":{\"type\":\"string\"},\"minItems\":1,\"maxItems\":20}"
#define OBJ(props, required) \
	"{\"type\":\"object\",\"properties\":{" props "},\"required\":[" required "]," \
	"\"additionalProperties\":false}"
#define REPLACE_SCHEMA \
	OBJ("\"pattern\":" STR ",\"replacement\":" STR ",\"paths\":" STRS ",\"ignore_case\":" BOOL \
	    ",\"fixed\":" BOOL, "\"pattern\",\"replacement\",\"paths\"")
#define MOVE_SCHEMA \
	OBJ("\"from\":" STR ",\"to\":" STR ",\"overwrite\":" BOOL, "\"from\",\"to\"")

/* Paths are relative to the project; "." is the project itself. */
static const cgtp_tool_def defs[] = {
	{ "fs_list", "List one project directory: type, size, modification time, name.",
	  OBJ("\"path\":" STR, "") },
	{ "fs_tree", "Indented tree of a project directory.",
	  OBJ("\"path\":" STR ",\"depth\":" INT, "") },
	{ "fs_find", "Find files by name glob, type (f or d) or age below a directory.",
	  OBJ("\"path\":" STR ",\"name\":" STR ",\"type\":" STR ",\"newer_minutes\":" INT
	      ",\"depth\":" INT, "") },
	{ "fs_stat", "Type, size, permissions and modification time of files or directories.",
	  OBJ("\"paths\":" STRS, "\"paths\"") },
	{ "fs_du", "Bytes used by each entry of a directory, largest first.",
	  OBJ("\"path\":" STR, "") },
	{ "fs_read", "Part of a text file with line numbers: from a line, or the last `tail` lines.",
	  OBJ("\"path\":" STR ",\"from\":" INT ",\"lines\":" INT ",\"tail\":" INT ",\"number\":" BOOL,
	      "\"path\"") },
	{ "fs_hexdump", "Bytes of any file in hexadecimal and ASCII.",
	  OBJ("\"path\":" STR ",\"offset\":" INT ",\"length\":" INT, "\"path\"") },
	{ "fs_hash", "SHA-256 of files.", OBJ("\"paths\":" STRS, "\"paths\"") },
	{ "text_grep", "Search files with a PCRE2 regular expression (fixed: plain text). `path` is "
	  "a file or directory, `name` a file name glob.",
	  OBJ("\"pattern\":" STR ",\"path\":" STR ",\"name\":" STR ",\"ignore_case\":" BOOL
	      ",\"fixed\":" BOOL ",\"invert\":" BOOL ",\"context\":" INT ",\"files_only\":" BOOL
	      ",\"count\":" BOOL ",\"only_matching\":" BOOL, "\"pattern\"") },
	{ "text_wc", "Lines, words and bytes of text files.", OBJ("\"paths\":" STRS, "\"paths\"") },
	{ "text_sort", "Sort the lines of a file, optionally by a field, dropping or counting "
	  "duplicates (sort | uniq -c). adjacent: keep the order, merge neighbours only (uniq).",
	  OBJ("\"path\":" STR ",\"numeric\":" BOOL ",\"reverse\":" BOOL ",\"unique\":" BOOL
	      ",\"count\":" BOOL ",\"adjacent\":" BOOL ",\"field\":" INT ",\"delimiter\":" STR,
	      "\"path\"") },
	{ "text_cut", "Selected fields of each line, e.g. fields \"1,3-5\"; the delimiter defaults "
	  "to a tab.",
	  OBJ("\"path\":" STR ",\"fields\":" STR ",\"delimiter\":" STR ",\"from\":" INT
	      ",\"lines\":" INT, "\"path\",\"fields\"") },
	{ "text_diff", "Unified diff from file a to file b.",
	  OBJ("\"a\":" STR ",\"b\":" STR, "\"a\",\"b\"") },
	{ "text_comm", "Compare two files as sets of lines: only in a, only in b, in both.",
	  OBJ("\"a\":" STR ",\"b\":" STR ",\"show_common\":" BOOL, "\"a\",\"b\"") },
	{ "text_replace_preview", "Show the diff a regular expression replacement would make; "
	  "changes nothing. $1 and ${name} insert groups.", REPLACE_SCHEMA },
	{ "text_replace", "Regular expression replacement in files, after the user approves the "
	  "diff. $1 and ${name} insert groups.", REPLACE_SCHEMA },
	{ "fs_sponge", "Atomically rewrite (or append to) a text file, after approval. The "
	  "permissions are kept.",
	  OBJ("\"path\":" STR ",\"content\":" STR ",\"append\":" BOOL, "\"path\",\"content\"") },
	{ "fs_mkdir", "Create a directory (parents: also missing ones), after approval.",
	  OBJ("\"path\":" STR ",\"parents\":" BOOL, "\"path\"") },
	{ "fs_copy", "Copy one file, after approval.", MOVE_SCHEMA },
	{ "fs_move", "Move or rename a file or directory, after approval.", MOVE_SCHEMA },
	{ "fs_remove", "Delete files, links or empty directories (never recursive), after approval.",
	  OBJ("\"paths\":" STRS, "\"paths\"") },
	{ "fs_chmod", "Make a file executable or not, after approval.",
	  OBJ("\"path\":" STR ",\"executable\":" BOOL, "\"path\",\"executable\"") }
};

cgtp_err cu_refuse(struct cu_call *c, const char *why, const char *name)
{
	*c->is_error = 1;
	return cu_printf(c->out, "Refused: %s%s%.200s\n", why, name ? ": " : "", name ? name : "");
}

cgtp_err cu_printf(cgtp_buf *out, const char *fmt, ...)
{
	char line[8192];
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(line, sizeof line, fmt, ap);
	va_end(ap);
	if (n < 0)
		return CGTP_ERR_INTERNAL;
	return cgtp_buf_append(out, line, (size_t)n < sizeof line ? (size_t)n : sizeof line - 1);
}

const char *cu_string(const cgtp_json *in, const char *key)
{
	size_t len = 0;
	const char *s = cgtp_json_string(cgtp_json_get(in, key), &len);

	/* An embedded NUL would make the checked name differ from the used one. */
	return s && strlen(s) == len ? s : NULL;
}

long cu_number(const cgtp_json *in, const char *key, long fallback, long low, long high)
{
	const cgtp_json *v = cgtp_json_get(in, key);
	double d;

	if (!v || cgtp_json_typeof(v) != CGTP_JSON_NUMBER)
		return fallback;
	d = cgtp_json_number(v);
	return d < (double)low ? low : d > (double)high ? high : (long)d;
}

int cu_flag(const cgtp_json *in, const char *key, int fallback)
{
	const cgtp_json *v = cgtp_json_get(in, key);

	return v && cgtp_json_typeof(v) == CGTP_JSON_BOOL ? cgtp_json_bool(v) : fallback;
}

int cu_full(const struct coreutils *cu, const char *rel, char *out, size_t cap)
{
	int n = snprintf(out, cap, "%s%s%s", cu->project, *rel ? "/" : "", rel);

	return n > 0 && (size_t)n < cap;
}

/* The directory itself must not be a secret one such as ".ssh". */
static int dir_name_ok(const char *rel)
{
	char probe[CU_REL_MAX + 4];
	size_t n = strlen(rel);

	if (!n)
		return 1;
	if (n + 3 > sizeof probe)
		return 0;
	memcpy(probe, rel, n);
	memcpy(probe + n, "/_", 3);
	return cgtp_project_name_ok(rel) && cgtp_project_name_ok(probe);
}

int cu_dir(const struct coreutils *cu, const char *rel, char *resolved, size_t cap)
{
	char full[CGTP_PROJECT_PATH_MAX];
	char real[CGTP_PROJECT_PATH_MAX];
	size_t n = strlen(cu->project);
	const char *below;

	if (!rel || strcmp(rel, ".") == 0)
		rel = "";
	while (strncmp(rel, "./", 2) == 0)
		rel += 2;
	if (strlen(rel) >= CU_REL_MAX - 1)
		return 0;
	{
		char trimmed[CU_REL_MAX];
		size_t len = strlen(rel);

		memcpy(trimmed, rel, len + 1);
		if (len && trimmed[len - 1] == '/')
			trimmed[len - 1] = '\0';
		if (!dir_name_ok(trimmed) || !cu_full(cu, trimmed, full, sizeof full))
			return 0;
	}
	if (cgtp_sandbox_canonical_dir(full, real, sizeof real) != CGTP_OK ||
	    strncmp(real, cu->project, n) != 0 || (real[n] != '\0' && real[n] != '/'))
		return 0;
	below = real[n] ? real + n + 1 : "";
	if (strlen(below) >= cap || !dir_name_ok(below))
		return 0;
	strcpy(resolved, below);
	return 1;
}

int cu_file(const struct coreutils *cu, const char *rel, char *full, size_t cap)
{
	char path[CGTP_PROJECT_PATH_MAX];

	return rel && cgtp_project_name_ok(rel) && cu_full(cu, rel, path, sizeof path) &&
	       cgtp_sandbox_file_under(cu->project, path, full, cap) &&
	       cgtp_project_name_ok(full + strlen(cu->project) + 1);
}

cgtp_err cu_run(struct cu_call *c, enum cu_program p, const char *const *argv, cgtp_buf *out,
                size_t limit, int *status, int *truncated)
{
	static const char *const env[] = { "LC_ALL=C.UTF-8", NULL };
	cgtp_spawn_options o = { 0 };
	cgtp_run_result res;
	cgtp_err err;

	if (!c->cu->program[p][0])
		return CGTP_ERR_UNSUPPORTED;
	o.program = c->cu->program[p];
	o.argv = argv;
	o.env_set = env;
	o.merge_stderr = p != CU_FIND;
	err = cgtp_proc_run(&o, "", 0, out, limit, c->cu->timeout_ms, c->cancelled, c->cancel_data,
	                    &res);
	if (err != CGTP_OK)
		return err;
	if (status)
		*status = res.timed_out ? -1 : res.exit_status;
	if (truncated)
		*truncated = res.truncated || res.timed_out;
	return CGTP_OK;
}

static const cgtp_tool_def *cu_prepare(void *self, cgtp_cancel_fn cancelled, void *cancel_data,
                                       cgtp_notice_fn notice, void *notice_data, size_t *count)
{
	struct coreutils *cu = self;

	(void)cancelled;
	(void)cancel_data;
	(void)notice;
	(void)notice_data;
	*count = cu->on ? sizeof defs / sizeof defs[0] : 0;
	return defs;
}

static cgtp_err cu_preview(void *self, const char *name, const char *input, char **text)
{
	struct coreutils *cu = self;
	struct cu_call c = { 0 };
	cgtp_json *in = NULL;
	cgtp_buf out;
	int is_error = 0;
	cgtp_err err;

	*text = NULL;
	cu->pending = 0;
	if (!cu->on || !cu_is_write(name))
		return CGTP_OK;
	err = cgtp_json_parse(input, strlen(input), &in);
	if (err != CGTP_OK)
		return err;
	cgtp_buf_init(&out);
	c.cu = cu;
	c.in = in;
	c.out = &out;
	c.is_error = &is_error;
	err = cu_write_preview(&c, name, input, text);
	cgtp_buf_free(&out);
	cgtp_json_free(in);
	return err;
}

static cgtp_err cu_call_tool(void *self, const char *name, const char *input,
                             cgtp_cancel_fn cancelled, void *cancel_data, cgtp_buf *out,
                             int *is_error)
{
	struct coreutils *cu = self;
	struct cu_call c;
	cgtp_json *in = NULL;
	int handled = 0;
	cgtp_err err;

	*is_error = 0;
	c.cu = cu;
	c.cancelled = cancelled;
	c.cancel_data = cancel_data;
	c.out = out;
	c.is_error = is_error;
	if (!cu->on)
		return cu_refuse(&c, "IDE mode is off", NULL);
	if (cgtp_json_parse(input, strlen(input), &in) != CGTP_OK ||
	    cgtp_json_typeof(in) != CGTP_JSON_OBJECT) {
		cgtp_json_free(in);
		return cu_refuse(&c, "invalid input", NULL);
	}
	c.in = in;
	if (cu_is_write(name)) {
		err = cu_write_call(&c, name, input);
		handled = 1;
	} else {
		err = cu_files_tool(&c, name, &handled);
		if (!handled)
			err = cu_text_tool(&c, name, &handled);
	}
	if (!handled)
		err = cu_refuse(&c, "unknown tool", NULL);
	cu->pending = 0;
	cgtp_json_free(in);
	return err;
}

static cgtp_err cu_command(cgtp_tool_host *host, const char *args, cgtp_buf *reply)
{
	struct coreutils *cu = (struct coreutils *)host;
	char why[256] = "";

	if (strcmp(args, "on") == 0) {
		cu->pending = 0;
		cu->on = cgtp_project_root(".", cu->project, sizeof cu->project, why, sizeof why) ==
		         CGTP_OK;
		return cgtp_buf_append_str(reply, cu->on ? "on" : why);
	}
	if (strcmp(args, "off") == 0) {
		cu->on = 0;
		cu->pending = 0;
		return cgtp_buf_append_str(reply, "off");
	}
	return cgtp_buf_append_str(reply, cu->on ? "File tools are on" :
	                           "The file tools work in IDE mode: /ide on");
}

static cgtp_err cu_create(const cgtp_toolset_env *env, cgtp_tool_host **out)
{
	struct coreutils *cu;
	int timeout = DEFAULT_TIMEOUT;
	char reason[512];
	size_t i;

	*out = NULL;
	for (i = 0; i < env->count; i++) {
		long n;

		if (strcmp(env->keys[i], "timeout") != 0) {
			snprintf(env->errbuf, env->errcap, "unknown setting coreutils.%s", env->keys[i]);
			return CGTP_ERR_INVALID;
		}
		n = strtol(env->values[i], NULL, 10);
		if (n < 1 || n > 600) {
			snprintf(env->errbuf, env->errcap, "coreutils.timeout must be 1 to 600 seconds");
			return CGTP_ERR_INVALID;
		}
		timeout = (int)n;
	}
	cu = calloc(1, sizeof *cu);
	if (!cu)
		return CGTP_ERR_NOMEM;
	cu->timeout_ms = timeout * 1000;
	for (i = 0; i < CU_NPROGRAMS; i++) {
		/* An untrusted program only disables the tools that need it. */
		if (cgtp_sandbox_trusted_program(program_paths[i], cu->program[i],
		                                 sizeof cu->program[i], reason,
		                                 sizeof reason) != CGTP_OK)
			cu->program[i][0] = '\0';
	}
	cu->host.self = cu;
	cu->host.prepare = cu_prepare;
	cu->host.preview = cu_preview;
	cu->host.call = cu_call_tool;
	*out = &cu->host;
	return CGTP_OK;
}

static void cu_destroy(cgtp_tool_host *host)
{
	free(host);
}

static const cgtp_toolset_iface cu_iface = { "coreutils", cu_create, cu_destroy, cu_command };

static const cgtp_module_info cu_info = {
	CGTP_MODULE_ABI_VERSION,
	CGTP_MODULE_TOOLS,
	"tools_coreutils",
	CGTP_TOOLSET_IFACE_VERSION,
	NULL,
	NULL,
	&cu_iface
};

CGTP_MODULE_ENTRY(&cu_info)
