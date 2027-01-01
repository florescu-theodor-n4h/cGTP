/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * The gdb module against the real GDB and a small fixture program.
 *
 * usage: test_gdb ROOT CORE PORT FAKE_GDB  ("-": no core or gdbserver)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "module.h"
#include "toolhost.h"

static int failures;

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			fprintf(stderr, "%s:%d: check failed: %s\n%s\n", __FILE__, __LINE__, #cond, result); \
			failures++; \
		} \
	} while (0)

static char preview[4096];
static char result[20000];
static int is_error;

static void use(const cgtp_tool_host *h, const char *name, const char *input)
{
	char *p = NULL;
	cgtp_buf out;

	cgtp_buf_init(&out);
	is_error = 1;
	result[0] = '\0';
	CHECK(h->preview(h->self, name, input, &p) == CGTP_OK);
	snprintf(preview, sizeof preview, "%s", p ? p : "");
	free(p);
	CHECK(h->call(h->self, name, input, NULL, NULL, &out, &is_error) == CGTP_OK);
	snprintf(result, sizeof result, "%s", out.data ? out.data : "");
	cgtp_buf_free(&out);
}

static void print(const cgtp_tool_host *h, const char *expression)
{
	char input[512];

	snprintf(input, sizeof input, "{\"expression\":\"%s\"}", expression);
	use(h, "gdb_print", input);
}

static cgtp_tool_host *create(const cgtp_toolset_iface *iface, const char *const *keys,
                              const char *const *values, size_t count)
{
	static char errbuf[512];
	cgtp_toolset_env env;
	cgtp_tool_host *h = NULL;

	errbuf[0] = '\0';
	memset(&env, 0, sizeof env);
	env.keys = keys;
	env.values = values;
	env.count = count;
	env.timeout_seconds = 30;
	env.errbuf = errbuf;
	env.errcap = sizeof errbuf;
	if (iface->create(&env, &h) != CGTP_OK)
		snprintf(result, sizeof result, "%s", errbuf);
	return h;
}

static void test_config(const cgtp_toolset_iface *iface)
{
	static const char *const bad[][2] = {
		{ "target.a", "| sh -c id" },  { "target.a", "host" },
		{ "target.a", "-x:1" },        { "target.a", "h:1 x" },
		{ "target.a", "/dev/../x" },   { "root", "/" },
		{ "mcp", "/usr/bin/true" },    { "program", "gdb" },
	};
	size_t i;

	for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
		const char *keys[2] = { "target.ok", bad[i][0] };
		const char *values[2] = { "localhost:1", bad[i][1] };

		CHECK(create(iface, keys, values, 2) == NULL && result[0]);
	}
}

static void test_files(const cgtp_tool_host *h, const char *core)
{
	static const char *const unsafe[] = {
		"counter = 1", "counter += 1", "counter <<= 1", "counter++", "--counter", "helper(1)",
		"helper (1)", "origin.x=2", "$_shell(1)", "$pc", "counter; shell id", "a[0](1)",
		"sizeofx(1)", "1 /* x */"
	};
	static const char *const safe[] = {
		"counter == 42", "counter != 1", "counter <= 42", "counter >= 42", "sizeof(origin)",
		"origin.x + origin.y", "*&counter", "*(int *)&counter"
	};
	size_t i;

	use(h, "gdb_backtrace", "{}");
	CHECK(is_error && strstr(result, "no session"));
	use(h, "gdb_start", "{\"program\":\"../outside\"}");
	CHECK(!preview[0] && is_error && strstr(result, "below gdb.root"));
	use(h, "gdb_start", "{\"program\":\"/usr/bin/true\"}");
	CHECK(is_error);
	use(h, "gdb_start", "{\"program\":\"fixture\",\"target\":\"nowhere\"}");
	CHECK(!preview[0] && is_error);

	use(h, "gdb_start", "{\"program\":\"fixture\"}");
	CHECK(!preview[0] && !is_error && strstr(result, "Session ready"));
	print(h, "counter");
	CHECK(!is_error && strstr(result, "value=\"42\""));
	for (i = 0; i < sizeof safe / sizeof safe[0]; i++) {
		print(h, safe[i]);
		CHECK(!is_error);
	}
	for (i = 0; i < sizeof unsafe / sizeof unsafe[0]; i++) {
		print(h, unsafe[i]);
		CHECK(is_error && strncmp(result, "Refused: ", 9) == 0);
	}
	/* Passes the syntax check as a cast would; GDB must still not call it. */
	print(h, "(helper)(1)");
	CHECK(is_error);
	print(h, "counter");
	CHECK(!is_error && strstr(result, "value=\"42\""));

	use(h, "gdb_break", "{\"location\":\"helper\"}");
	CHECK(!is_error && strstr(result, "helper"));
	use(h, "gdb_break", "{\"delete\":1}");
	CHECK(!is_error);
	use(h, "gdb_break", "{\"location\":\"-h\"}");
	CHECK(is_error);
	use(h, "gdb_break", "{\"location\":\"a b\"}");
	CHECK(is_error);
	use(h, "gdb_continue", "{}");
	CHECK(!preview[0] && is_error && strstr(result, "nothing can run"));
	use(h, "gdb_backtrace", "{}");
	CHECK(is_error);

	if (strcmp(core, "-") != 0) {
		use(h, "gdb_start", "{\"program\":\"fixture\",\"core\":\"core\"}");
		CHECK(!preview[0] && !is_error);
		use(h, "gdb_backtrace", "{}");
		CHECK(!is_error && strstr(result, "func=\"helper\"") && strstr(result, "func=\"main\""));
		use(h, "gdb_locals", "{}");
		CHECK(!is_error && strstr(result, "name=\"local\",value=\"6\""));
		use(h, "gdb_locals", "{\"frame\":1}");
		CHECK(!is_error && strstr(result, "total"));
		use(h, "gdb_next", "{}");
		CHECK(!preview[0] && is_error);
	} else {
		printf("no core dump: that part was skipped\n");
	}
	use(h, "gdb_stop", "{}");
	CHECK(!is_error);
	print(h, "counter");
	CHECK(is_error && strstr(result, "no session"));
}

static void test_target(const cgtp_tool_host *h)
{
	use(h, "gdb_start", "{\"program\":\"fixture\",\"target\":\"board\"}");
	CHECK(strstr(preview, "target 'board'") && !is_error);
	use(h, "gdb_break", "{\"location\":\"helper\"}");
	CHECK(!is_error);
	use(h, "gdb_continue", "{}");
	CHECK(strstr(preview, "board") && !is_error && strstr(result, "reason=\"breakpoint-hit\""));
	use(h, "gdb_next", "{}");
	CHECK(preview[0] && !is_error && strstr(result, "stopped"));
	use(h, "gdb_locals", "{}");
	CHECK(!is_error && strstr(result, "depth"));
	use(h, "gdb_stop", "{}");
	use(h, "gdb_continue", "{}");
	CHECK(!preview[0] && is_error);
}

/* Running and interrupting, against the fake MI debugger of test_gdb.sh. */
static void test_execution(const cgtp_toolset_iface *iface, const char *fake)
{
	const char *keys[] = { "program", "target.board" };
	const char *values[] = { fake, "10.0.0.7:3333" };
	cgtp_toolset_env env;
	cgtp_tool_host *h = NULL;

	memset(&env, 0, sizeof env);
	env.keys = keys;
	env.values = values;
	env.count = 2;
	env.timeout_seconds = 1;
	CHECK(iface->create(&env, &h) == CGTP_OK);
	if (!h)
		return;
	use(h, "gdb_continue", "{}");
	CHECK(!preview[0] && is_error);
	use(h, "gdb_start", "{\"target\":\"board\"}");
	CHECK(strstr(preview, "10.0.0.7:3333") && !is_error &&
	      strstr(result, "-target-select remote 10.0.0.7:3333"));
	use(h, "gdb_continue", "{}");
	CHECK(strstr(preview, "board") && !is_error && strstr(result, "reason=\"breakpoint-hit\""));
	use(h, "gdb_next", "{}");
	CHECK(preview[0] && is_error && strstr(result, "cannot do that"));
	use(h, "gdb_step", "{}");
	CHECK(!is_error && strstr(result, "interrupting") && strstr(result, "signal-received"));
	CHECK(!strchr(result, '\033'));
	iface->destroy(h);
}

int main(int argc, char **argv)
{
	cgtp_loader *loader = NULL;
	cgtp_module *mod = NULL;

	if (argc != 5)
		return 2;
	CHECK(cgtp_loader_new(NULL, &loader) == CGTP_OK);
	if (!loader)
		return 1;
	CHECK(cgtp_loader_open(loader, "tools_gdb", CGTP_MODULE_TOOLS, CGTP_TOOLSET_IFACE_VERSION,
	                       &mod) == CGTP_OK);
	if (mod) {
		const cgtp_toolset_iface *iface = cgtp_module_iface(mod);
		const char *keys[] = { "root", "target.board" };
		char address[64];
		const char *values[] = { argv[1], address };
		cgtp_tool_host *h;

		snprintf(address, sizeof address, "127.0.0.1:%s",
		         strcmp(argv[3], "-") != 0 ? argv[3] : "1");
		test_config(iface);
		test_execution(iface, argv[4]);
		h = create(iface, keys, values, 2);
		CHECK(h != NULL);
		if (h) {
			test_files(h, argv[2]);
			if (strcmp(argv[3], "-") != 0)
				test_target(h);
			else
				printf("no gdbserver: the remote target part was skipped\n");
			iface->destroy(h);
		}
	}
	cgtp_loader_free(loader);
	return failures ? 1 : 0;
}
