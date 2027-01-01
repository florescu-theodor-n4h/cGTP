/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * The project index, run inside the repositories made by test_index.sh.
 *
 * usage: test_index [big]
 */
#include <stdio.h>
#include <string.h>

#include "json.h"
#include "module.h"
#include "toolhost.h"

static int failures;
static cgtp_buf out;
static const cgtp_tool_host *h;

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			fprintf(stderr, "%s:%d: check failed: %s\n%.2000s\n", __FILE__, __LINE__, #cond, \
			        out.data ? out.data : ""); \
			failures++; \
		} \
	} while (0)

static int call(const char *name, const char *input)
{
	int is_error = 0;

	cgtp_buf_reset(&out);
	CHECK(h->call(h->self, name, input, NULL, NULL, &out, &is_error) == CGTP_OK);
	if (!out.data)
		(void)cgtp_buf_append_str(&out, "");
	return is_error;
}

static int has(const char *s)
{
	return strstr(out.data, s) != NULL;
}

static int defined(const char *name, const char *where)
{
	char input[128];

	snprintf(input, sizeof input, "{\"name\":\"%s\"}", name);
	if (call("index_definition", input))
		return 0;
	return where ? has(where) : !has("(nothing found)");
}

static void test_files(void)
{
	CHECK(!call("index_files", "{}"));
	CHECK(has("src/tricky.c\n") && has("docs/notes.txt\n"));
	CHECK(!has(".env") && !has("server.pem") && !has(".ssh") && !has("build/out.c"));
	CHECK(!call("index_files", "{\"pattern\":\".go|.rs\"}"));
	CHECK(has("src/main.go") && has("src/lib.rs") && !has("tricky"));
	CHECK(!call("index_files", "{\"pattern\":\"nothing_like_this\"}") && has("(nothing found)"));
}

static void test_search(void)
{
	CHECK(!call("index_search", "{\"pattern\":\"hunter2\"}") && has("(nothing found)"));
	CHECK(!call("index_search", "{\"pattern\":\"ignored_marker\"}") && has("(nothing found)"));
	CHECK(!call("index_search", "{\"pattern\":\"find_node(\"}"));
	CHECK(has("src/tricky.c:10: ") && has("docs/notes.txt:1: "));
	CHECK(!call("index_search", "{\"pattern\":\"find_node\",\"files\":\"docs/\"}"));
	CHECK(has("docs/notes.txt:1: ") && !has("tricky"));
	/* Comments are text like any other to a search. */
	CHECK(!call("index_search", "{\"pattern\":\"ghost_call\"}") && has("src/tricky.c:3: "));
	CHECK(call("index_search", "{\"pattern\":\"\"}"));
	CHECK(call("index_search", "[]"));
	CHECK(call("index_definition", "{\"name\":\"\"}"));
}

static void test_outline(void)
{
	CHECK(!call("index_outline", "{\"path\":\"src/tricky.c\"}"));
	CHECK(has(":6: #define WRAP") && has(":8: #  define SPACED"));
	CHECK(has(":10: struct node *find_node") && has(":18: int two_line(int a,"));
	CHECK(has(":24: enum color color_of") && has(":28: struct wrapper {"));
	CHECK(!has("ghost") && !has("do_wrap") && !has("fake") && !has("nested("));
	CHECK(!has("proto") && !has("commented_out") && !has("*head"));

	CHECK(defined("find_node", "src/tricky.c:10: "));
	CHECK(!defined("ghost_call", NULL));
	CHECK(!defined("two_line_proto", NULL));
	CHECK(defined("Run", "src/main.go:1: "));
	CHECK(defined("plain", "src/main.go:3: "));
	CHECK(defined("handle", "src/app.py:5: "));
	CHECK(!defined("nothing", NULL) && !defined("hidden", NULL) && !defined("print", NULL));
	CHECK(defined("longest", "src/lib.rs:1: ") && defined("Holder", "src/lib.rs:3: "));

	CHECK(call("index_outline", "{\"path\":\"../outside\"}") && !has("hunter2"));
	CHECK(call("index_outline", "{\"path\":\"/etc/passwd\"}"));
	CHECK(call("index_outline", "{\"path\":\"link.c\"}") && !has("hunter2"));
	CHECK(call("index_outline", "{\"path\":\"innocent.c\"}") && !has("hunter2"));
	CHECK(call("index_outline", "{\"path\":\".env\"}") && !has("hunter2"));
	CHECK(call("index_outline", "{\"path\":\"missing.c\"}"));
	CHECK(call("index_outline", "{}"));
}

int main(int argc, char **argv)
{
	cgtp_loader *loader = NULL;
	cgtp_module *mod = NULL;
	const cgtp_toolset_iface *t;
	cgtp_toolset_env env;
	cgtp_tool_host *host = NULL;
	cgtp_buf reply;

	(void)argv;
	cgtp_buf_init(&out);
	cgtp_buf_init(&reply);
	if (cgtp_loader_new(NULL, &loader) != CGTP_OK ||
	    cgtp_loader_open(loader, "tools_index", CGTP_MODULE_TOOLS, CGTP_TOOLSET_IFACE_VERSION,
	                     &mod) != CGTP_OK) {
		fprintf(stderr, "cannot load: %s\n", loader ? cgtp_loader_last_error(loader) : "");
		return 1;
	}
	t = cgtp_module_iface(mod);
	memset(&env, 0, sizeof env);
	if (t->create(&env, &host) != CGTP_OK)
		return 1;
	h = host;
	CHECK(t->command(host, "on", &reply) == CGTP_OK);
	if (argc > 1) {
		/* A project too large to list whole is not "no repository". */
		CHECK(!call("index_files", "{}") && has("aaaa") && has("cut off"));
		CHECK(!call("index_search", "{\"pattern\":\"zzz\"}") && has("(nothing found)"));
		cgtp_buf_reset(&reply);
		CHECK(t->command(host, "status", &reply) == CGTP_OK && reply.data &&
		      strstr(reply.data, "files indexed"));
	} else {
		test_files();
		test_search();
		test_outline();
	}
	t->destroy(host);
	cgtp_loader_free(loader);
	cgtp_buf_free(&reply);
	cgtp_buf_free(&out);
	return failures ? 1 : 0;
}
