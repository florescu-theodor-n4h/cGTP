/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * The remote module against fake ssh, telnet, service and nmblookup
 * programs made by test_remote.sh.
 *
 * usage: test_remote FIXTURE_DIR [PORT]  (with PORT: the real telnet client)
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
			fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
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
	CHECK(h->preview(h->self, name, input, &p) == CGTP_OK);
	snprintf(preview, sizeof preview, "%s", p ? p : "");
	free(p);
	CHECK(h->call(h->self, name, input, NULL, NULL, &out, &is_error) == CGTP_OK);
	snprintf(result, sizeof result, "%s", out.data ? out.data : "");
	cgtp_buf_free(&out);
}

/* A call that must be refused without ever asking the user. */
static void refused(const cgtp_tool_host *h, const char *name, const char *input)
{
	use(h, name, input);
	CHECK(!preview[0] && is_error && strncmp(result, "Refused: ", 9) == 0);
}

static void test_config(const cgtp_toolset_iface *iface, const char *ssh)
{
	static const char *const bad[][2] = {
		{ "host.a", "-oProxyCommand=x@h" }, { "host.a", "u@-h" },
		{ "host.a", "u@h:0" },              { "host.a", "u@h x" },
		{ "telnet_host.a", "u@h:23" },      { "host.A", "h" },
		{ "lookup.a", "-x" },               { "launch", "now" },
		{ "service.a", "relative/program" },
	};
	size_t i;

	for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
		const char *keys[2] = { "ssh", bad[i][0] };
		const char *values[2] = { ssh, bad[i][1] };
		cgtp_toolset_env env;
		cgtp_tool_host *h = NULL;
		char errbuf[512] = "";

		memset(&env, 0, sizeof env);
		env.keys = keys;
		env.values = values;
		env.count = 2;
		env.errbuf = errbuf;
		env.errcap = sizeof errbuf;
		CHECK(iface->create(&env, &h) != CGTP_OK && !h && errbuf[0]);
	}
}

static void test_tools(const cgtp_toolset_iface *iface, const char *dir)
{
	static const char *const keys[] = {
		"ssh", "telnet", "nmblookup", "host.board", "telnet_host.uart", "service.flash",
		"lookup.nas"
	};
	char ssh[512];
	char telnet[512];
	char nmb[512];
	char service[600];
	const char *values[7] = { ssh, telnet, nmb, "root@10.1.2.3:2222", "[fe80::1]:2000", service,
	                          "BUILDNAS" };
	cgtp_toolset_env env;
	cgtp_tool_host *h = NULL;
	cgtp_buf reply;
	char errbuf[512] = "";
	size_t count = 0;

	snprintf(ssh, sizeof ssh, "%s/ssh", dir);
	snprintf(telnet, sizeof telnet, "%s/telnet", dir);
	snprintf(nmb, sizeof nmb, "%s/nmblookup", dir);
	snprintf(service, sizeof service, "%s/flash -q", dir);
	test_config(iface, ssh);

	memset(&env, 0, sizeof env);
	env.keys = keys;
	env.values = values;
	env.count = 7;
	env.timeout_seconds = 10;
	env.errbuf = errbuf;
	env.errcap = sizeof errbuf;
	CHECK(iface->create(&env, &h) == CGTP_OK);
	if (!h) {
		fprintf(stderr, "remote: %s\n", errbuf);
		return;
	}
	CHECK(h->prepare(h->self, NULL, NULL, NULL, NULL, &count) != NULL && count == 5);

	use(h, "remote_list", "{}");
	CHECK(!preview[0] && !is_error && strstr(result, "root@10.1.2.3 port 2222"));

	use(h, "ssh_run", "{\"host\":\"board\",\"command\":\"-oProxyCommand=x; uname -a\"}");
	CHECK(strstr(preview, "root@10.1.2.3 port 2222") &&
	      strstr(preview, "-oProxyCommand=x; uname -a"));
	CHECK(!is_error && strstr(result, "-oBatchMode=yes\n") &&
	      strstr(result, "-oStrictHostKeyChecking=yes\n") &&
	      strstr(result, "-oClearAllForwardings=yes\n"));
	CHECK(strstr(result, "-p\n2222\n-l\nroot\n--\n10.1.2.3\n-oProxyCommand=x; uname -a\n"));
	CHECK(strstr(result, "key=none"));
	refused(h, "ssh_run", "{\"host\":\"root@evil\",\"command\":\"id\"}");
	refused(h, "ssh_run", "{\"host\":\"board\",\"command\":\"a\\nb\"}");
	refused(h, "ssh_run", "{\"host\":\"board\",\"command\":\"\\u001b[2J\"}");
	refused(h, "ssh_run", "{\"host\":\"uart\",\"command\":\"id\"}");

	use(h, "telnet_send", "{\"host\":\"uart\",\"lines\":[\"version\",\"reset\"],\"wait_ms\":300}");
	CHECK(strstr(preview, "fe80::1 port 2000") && strstr(preview, "\nversion\nreset"));
	CHECK(!is_error && strstr(result, "args -E -K -- fe80::1 2000") &&
	      strstr(result, "hello?[31m\n") && strstr(result, "got version") &&
	      strstr(result, "got reset"));
	CHECK(!strchr(result, '\033') && !strchr(result, '\r') && !strchr(result, '\377'));
	use(h, "telnet_send", "{\"host\":\"uart\"}");
	CHECK(preview[0] && !is_error && strstr(result, "hello"));
	refused(h, "telnet_send", "{\"host\":\"uart\",\"lines\":[\"\\u001d\"]}");
	refused(h, "telnet_send", "{\"host\":\"uart\",\"wait_ms\":1}");

	use(h, "remote_service", "{\"name\":\"flash\",\"action\":\"status\"}");
	CHECK(strstr(preview, "/flash -q status") && !is_error && strstr(result, "ran -q status"));
	use(h, "remote_service", "{\"name\":\"flash\",\"action\":\"send\",\"data\":\"erase\"}");
	CHECK(strstr(preview, "erase") && !is_error && strstr(result, "in=erase"));
	use(h, "remote_service", "{\"name\":\"flash\",\"action\":\"stop\"}");
	CHECK(preview[0] && is_error && strstr(result, "exit status 3"));
	refused(h, "remote_service", "{\"name\":\"flash\",\"action\":\"reboot\"}");
	refused(h, "remote_service", "{\"name\":\"other\",\"action\":\"start\"}");
	refused(h, "remote_service", "{\"name\":\"flash\",\"action\":\"start\",\"data\":\"x\"}");

	use(h, "netbios_lookup", "{\"name\":\"nas\"}");
	CHECK(strstr(preview, "BUILDNAS") && !is_error && strstr(result, "asked -- BUILDNAS"));
	refused(h, "netbios_lookup", "{\"name\":\"BUILDNAS\"}");

	cgtp_buf_init(&reply);
	CHECK(iface->command(h, "", &reply) == CGTP_OK);
	CHECK(reply.data && strstr(reply.data, "service flash") &&
	      strstr(reply.data, "stop flash: exit status 3"));
	cgtp_buf_free(&reply);
	iface->destroy(h);
}

/* The installed telnet client against a local server, on our pipes. */
static void test_real_telnet(const cgtp_toolset_iface *iface, const char *port)
{
	char address[64];
	const char *keys[] = { "telnet_host.local" };
	const char *values[] = { address };
	cgtp_toolset_env env;
	cgtp_tool_host *h = NULL;
	char errbuf[512] = "";

	snprintf(address, sizeof address, "127.0.0.1:%s", port);
	memset(&env, 0, sizeof env);
	env.keys = keys;
	env.values = values;
	env.count = 1;
	env.timeout_seconds = 10;
	env.errbuf = errbuf;
	env.errcap = sizeof errbuf;
	CHECK(iface->create(&env, &h) == CGTP_OK);
	if (!h) {
		fprintf(stderr, "remote: %s\n", errbuf);
		return;
	}
	use(h, "telnet_send", "{\"host\":\"local\",\"lines\":[\"ping\"],\"wait_ms\":500}");
	CHECK(!is_error && strstr(result, "ready") && strstr(result, "got ping"));
	if (failures)
		fprintf(stderr, "telnet said:\n%s\n", result);
	iface->destroy(h);
}

int main(int argc, char **argv)
{
	cgtp_loader *loader = NULL;
	cgtp_module *mod = NULL;

	if (argc != 2 && argc != 3)
		return 2;
	CHECK(cgtp_loader_new(NULL, &loader) == CGTP_OK);
	if (!loader)
		return 1;
	CHECK(cgtp_loader_open(loader, "tools_remote", CGTP_MODULE_TOOLS, CGTP_TOOLSET_IFACE_VERSION,
	                       &mod) == CGTP_OK);
	if (mod && argc == 2)
		test_tools(cgtp_module_iface(mod), argv[1]);
	else if (mod)
		test_real_telnet(cgtp_module_iface(mod), argv[2]);
	cgtp_loader_free(loader);
	return failures ? 1 : 0;
}
