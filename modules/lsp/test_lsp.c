/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * The clangd tools against the fixture project made by test_lsp.sh.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"
#include "module.h"
#include "toolhost.h"

static int failures;
static cgtp_buf out;

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			fprintf(stderr, "%s:%d: check failed: %s\n%s\n", __FILE__, __LINE__, #cond, \
			        out.data ? out.data : ""); \
			failures++; \
		} \
	} while (0)

/* Returns the is_error flag; the output is left in `out`. */
static int call(const cgtp_tool_host *h, const char *name, const char *input)
{
	int is_error = 0;

	cgtp_buf_reset(&out);
	CHECK(h->call(h->self, name, input, NULL, NULL, &out, &is_error) == CGTP_OK);
	if (!out.data)
		(void)cgtp_buf_append_str(&out, "");
	return is_error;
}

static size_t offered(const cgtp_tool_host *h)
{
	size_t n = 0;

	(void)h->prepare(h->self, NULL, NULL, NULL, NULL, &n);
	return n;
}

static void command(const cgtp_toolset_iface *t, cgtp_tool_host *h, const char *args,
                    const char *expect)
{
	cgtp_buf reply;

	cgtp_buf_init(&reply);
	CHECK(t->command(h, args, &reply) == CGTP_OK);
	CHECK(reply.data && strstr(reply.data, expect));
	cgtp_buf_free(&reply);
}

static void run(const cgtp_toolset_iface *t)
{
	const char *keys[] = { "clangd" };
	const char *values[] = { "/nonexistent/clangd" };
	cgtp_toolset_env env;
	cgtp_tool_host *h = NULL;
	char why[256] = "";

	memset(&env, 0, sizeof env);
	env.errbuf = why;
	env.errcap = sizeof why;
	env.keys = keys;
	env.values = values;
	env.count = 1;
	CHECK(t->create(&env, &h) != CGTP_OK && !h);
	env.count = 0;
	CHECK(t->create(&env, &h) == CGTP_OK);
	if (!h)
		return;
	CHECK(offered(h) == 0 && call(h, "lsp_symbols", "{\"path\":\"src/a.c\"}"));
	command(t, h, "on", "on");
	CHECK(offered(h) == 5);
	command(t, h, "status", "starts on first use");

	CHECK(!call(h, "lsp_diagnostics", "{\"path\":\"src/bad.c\"}"));
	CHECK(strstr(out.data, "src/bad.c:5:9: error: ") && strstr(out.data, "missing"));
	command(t, h, "status", "running");
	CHECK(!call(h, "lsp_diagnostics", "{\"path\":\"src/a.c\"}"));
	CHECK(strcmp(out.data, "No errors or warnings.") == 0);

	CHECK(!call(h, "lsp_definition", "{\"path\":\"src/b.c\",\"line\":5,\"symbol\":\"add_two\"}"));
	CHECK(strstr(out.data, "include/a.h:1:5: int add_two(int x);") ||
	      strstr(out.data, "src/a.c:5:5"));
	CHECK(!call(h, "lsp_references", "{\"path\":\"src/a.c\",\"line\":5,\"symbol\":\"add_two\"}"));
	CHECK(strstr(out.data, "src/b.c:5:9: return add_two(1);") && strstr(out.data, "src/a.c:5:5"));
	CHECK(!call(h, "lsp_hover", "{\"path\":\"src/b.c\",\"line\":5,\"column\":9}"));
	CHECK(strstr(out.data, "add_two") && strstr(out.data, "int x"));
	CHECK(!call(h, "lsp_symbols", "{\"path\":\"src/a.c\"}"));
	CHECK(strstr(out.data, "5: function add_two"));

	/* A system header is a bare location. */
	CHECK(!call(h, "lsp_definition", "{\"path\":\"src/a.c\",\"line\":1,\"column\":12}"));
	CHECK(strstr(out.data, "/usr/include/stdio.h:") && !strstr(out.data, "stdio.h:1:1: "));

	CHECK(call(h, "lsp_symbols", "{\"path\":\"../outside.c\"}"));
	CHECK(call(h, "lsp_symbols", "{\"path\":\"src/link.c\"}"));
	CHECK(call(h, "lsp_definition", "{\"path\":\"src/b.c\",\"line\":99,\"symbol\":\"x\"}"));

	command(t, h, "off", "off");
	CHECK(offered(h) == 0 && call(h, "lsp_symbols", "{\"path\":\"src/a.c\"}"));
	t->destroy(h);
}

int main(void)
{
	cgtp_loader *loader = NULL;
	cgtp_module *mod = NULL;

	cgtp_buf_init(&out);
	if (cgtp_loader_new(NULL, &loader) != CGTP_OK ||
	    cgtp_loader_open(loader, "tools_lsp", CGTP_MODULE_TOOLS, CGTP_TOOLSET_IFACE_VERSION,
	                     &mod) != CGTP_OK) {
		fprintf(stderr, "cannot load tools_lsp: %s\n",
		        loader ? cgtp_loader_last_error(loader) : "no loader");
		return 1;
	}
	run(cgtp_module_iface(mod));
	cgtp_buf_free(&out);
	cgtp_loader_free(loader);
	return failures != 0;
}
