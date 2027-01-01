/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * The /ide and index modules, run inside the fixture project made by
 * test_ide.sh. The container cases need bubblewrap.
 *
 * usage: test_ide FAKE_ROOT_OR_EMPTY
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"
#include "module.h"
#include "toolhost.h"

static int failures;

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
			failures++; \
		} \
	} while (0)

static cgtp_buf out;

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

static int needs_approval(const cgtp_tool_host *h, const char *name, const char *input)
{
	char *text = NULL;

	CHECK(h->preview(h->self, name, input, &text) == CGTP_OK);
	free(text);
	return text != NULL;
}

static const cgtp_toolset_iface *load(cgtp_loader *loader, const char *name)
{
	cgtp_module *mod = NULL;

	if (cgtp_loader_open(loader, name, CGTP_MODULE_TOOLS, CGTP_TOOLSET_IFACE_VERSION, &mod) !=
	    CGTP_OK) {
		fprintf(stderr, "%s\n", cgtp_loader_last_error(loader));
		failures++;
		return NULL;
	}
	return cgtp_module_iface(mod);
}

static cgtp_tool_host *create(const cgtp_toolset_iface *t, const char **keys,
                              const char **values, size_t n)
{
	cgtp_toolset_env env;
	cgtp_tool_host *h = NULL;
	char why[256] = "";

	memset(&env, 0, sizeof env);
	env.keys = keys;
	env.values = values;
	env.count = n;
	env.errbuf = why;
	env.errcap = sizeof why;
	if (t->create(&env, &h) != CGTP_OK)
		fprintf(stderr, "create: %s\n", why);
	return h;
}

static size_t offered(const cgtp_tool_host *h)
{
	size_t n = 0;

	(void)h->prepare(h->self, NULL, NULL, NULL, NULL, &n);
	return n;
}

static void command(const cgtp_toolset_iface *t, cgtp_tool_host *h, const char *args)
{
	cgtp_buf reply;

	cgtp_buf_init(&reply);
	CHECK(t->command(h, args, &reply) == CGTP_OK);
	cgtp_buf_free(&reply);
}

static void test_index(cgtp_loader *loader)
{
	const cgtp_toolset_iface *t = load(loader, "tools_index");
	cgtp_tool_host *h;

	if (!t || !(h = create(t, NULL, NULL, 0)))
		return;
	CHECK(offered(h) == 0);
	command(t, h, "on");
	CHECK(offered(h) == 4);
	CHECK(!call(h, "index_files", "{}"));
	CHECK(strstr(out.data, "src/a.c") && !strstr(out.data, ".env"));
	CHECK(!call(h, "index_search", "{\"pattern\":\"SECRET\"}") && !strstr(out.data, "hunter2"));
	CHECK(!call(h, "index_search", "{\"pattern\":\"return #\"}") &&
	      strstr(out.data, "src/a.c:11: "));
	CHECK(!call(h, "index_definition", "{\"name\":\"add_two\"}") &&
	      strstr(out.data, "src/a.c:9: ") && !strstr(out.data, "src/a.c:14"));
	CHECK(!call(h, "index_outline", "{\"path\":\"src/a.c\"}"));
	CHECK(strstr(out.data, "#define LIMIT") && strstr(out.data, "struct point {") &&
	      strstr(out.data, "static int add_two(int x)") && !strstr(out.data, "if ("));
	CHECK(call(h, "index_search", "{}"));
	command(t, h, "off");
	CHECK(offered(h) == 0 && call(h, "index_files", "{}"));
	t->destroy(h);
}

static void test_ide_files(const cgtp_toolset_iface *t)
{
	const char *keys[] = { "container", "root" };
	const char *values[] = { "bwrap", "/" };
	cgtp_tool_host *h;

	/* The host's own root is never a build container. */
	CHECK(create(t, keys, values, 2) == NULL);
	h = create(t, NULL, NULL, 0);
	if (!h)
		return;
	CHECK(offered(h) == 0 && call(h, "ide_read", "{\"path\":\"src/a.c\"}"));
	command(t, h, "on");
	CHECK(offered(h) == 6);
	CHECK(!call(h, "ide_read", "{\"path\":\"src/a.c\"}") && strstr(out.data, "add_two"));
	CHECK(call(h, "ide_read", "{\"path\":\"../outside\"}"));
	CHECK(call(h, "ide_read", "{\"path\":\".env\"}"));
	CHECK(call(h, "ide_read", "{\"path\":\"link\"}"));
	CHECK(needs_approval(h, "ide_write", "{\"path\":\"new.txt\",\"content\":\"hi\"}"));
	CHECK(!call(h, "ide_write", "{\"path\":\"new.txt\",\"content\":\"hi\"}"));
	{
		char *view = NULL;

		/* The user reviews a change as a diff. */
		CHECK(h->preview(h->self, "ide_write", "{\"path\":\"new.txt\",\"content\":\"again\"}",
		                 &view) == CGTP_OK);
		CHECK(view && strstr(view, "@@ -1,1 +1,1 @@\n-hi\n") && strstr(view, "+again\n"));
		free(view);
	}
	CHECK(!call(h, "ide_write", "{\"path\":\"new.txt\",\"content\":\"again\"}"));
	CHECK(call(h, "ide_write", "{\"path\":\".git/hooks/pre-commit\",\"content\":\"x\"}"));
	CHECK(call(h, "ide_write", "{\"path\":\"/etc/passwd\",\"content\":\"x\"}"));
	CHECK(call(h, "ide_write", "{\"path\":\"link\",\"content\":\"x\"}"));
	CHECK(call(h, "ide_write", "{\"path\":\"dangling\",\"content\":\"x\"}"));
	/* Nothing can run without a registered container. */
	CHECK(call(h, "ide_run", "{\"template\":\"make\"}") && strstr(out.data, "container"));
	t->destroy(h);
}

static void test_ide_container(const cgtp_toolset_iface *t, const char *root)
{
	const char *keys[] = { "container", "root" };
	const char *values[] = { "bwrap", NULL };
	cgtp_tool_host *h;

	values[1] = root;
	h = create(t, keys, values, 2);
	CHECK(h != NULL);
	if (!h)
		return;
	command(t, h, "on");
	CHECK(needs_approval(h, "ide_script", "{\"path\":\"build.sh\"}"));
	CHECK(!call(h, "ide_script", "{\"path\":\"build.sh\"}"));
	CHECK(strstr(out.data, "built in /work") && strstr(out.data, "[exit status 0]"));
	/* The same script runs again without asking, a changed one does not. */
	CHECK(!needs_approval(h, "ide_script", "{\"path\":\"build.sh\"}"));
	CHECK(!call(h, "ide_write", "{\"path\":\"build.sh\",\"content\":\"echo changed\\n\"}"));
	CHECK(needs_approval(h, "ide_script", "{\"path\":\"build.sh\"}"));
	/* The repository is read only inside the container. */
	CHECK(!call(h, "ide_write",
	            "{\"path\":\"git.sh\",\"content\":\"echo start; echo x > .git/planted\\n\"}"));
	CHECK(call(h, "ide_script", "{\"path\":\"git.sh\"}"));
	t->destroy(h);
}

static void test_ide_graph(const cgtp_toolset_iface *t, const char *root)
{
	const char *keys[] = { "container", "root", "after.git.sh" };
	const char *values[] = { "bwrap", NULL, "build.sh" };
	const char *cycle_keys[] = { "after.meson_setup" };
	const char *cycle_values[] = { "meson_test" };
	cgtp_tool_host *h;

	CHECK(create(t, cycle_keys, cycle_values, 1) == NULL);
	values[1] = root;
	h = create(t, keys, values, 3);
	if (!h)
		return;
	command(t, h, "on");
	CHECK(!needs_approval(h, "ide_run", "{\"template\":\"meson_test\"}"));
	CHECK(call(h, "ide_run", "{\"template\":\"meson_test\"}") &&
	      strstr(out.data, "order: meson_setup meson_compile"));
	CHECK(!call(h, "ide_write", "{\"path\":\"git.sh\",\"content\":\"echo after\\n\"}"));
	CHECK(call(h, "ide_script", "{\"path\":\"git.sh\"}") && strstr(out.data, "build.sh"));
	CHECK(!call(h, "ide_script", "{\"path\":\"build.sh\"}"));
	CHECK(!call(h, "ide_script", "{\"path\":\"git.sh\"}"));
	/* A change makes the earlier build stale. */
	CHECK(!call(h, "ide_write", "{\"path\":\"new.txt\",\"content\":\"x\"}"));
	CHECK(call(h, "ide_script", "{\"path\":\"git.sh\"}"));
	t->destroy(h);
}

int main(int argc, char **argv)
{
	cgtp_loader *loader = NULL;
	const cgtp_toolset_iface *ide;

	cgtp_buf_init(&out);
	CHECK(cgtp_loader_new(NULL, &loader) == CGTP_OK);
	if (!loader)
		return 1;
	test_index(loader);
	ide = load(loader, "tools_ide");
	if (ide) {
		test_ide_files(ide);
		if (argc > 1 && *argv[1]) {
			test_ide_container(ide, argv[1]);
			test_ide_graph(ide, argv[1]);
		} else {
			fprintf(stderr, "bubblewrap unavailable: container cases skipped\n");
		}
	}
	cgtp_loader_free(loader);
	cgtp_buf_free(&out);
	return failures ? 1 : 0;
}
