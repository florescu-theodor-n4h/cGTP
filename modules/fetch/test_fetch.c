/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * The web_fetch tool against the local server of test_fetch.sh.
 *
 * usage: test_fetch PORT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"
#include "module.h"
#include "toolhost.h"

static int failures;
static cgtp_buf out;
static const char *port;

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			fprintf(stderr, "%s:%d: check failed: %s\n%.2000s\n", __FILE__, __LINE__, #cond, \
			        out.data ? out.data : ""); \
			failures++; \
		} \
	} while (0)

/* Fetches `format` with the server's port filled in; returns is_error. */
static int fetch(const cgtp_tool_host *h, const char *format)
{
	char url[2000];
	char input[2100];
	int is_error = 0;

	snprintf(url, sizeof url, format, port);
	snprintf(input, sizeof input, "{\"url\":\"%s\"}", url);
	cgtp_buf_reset(&out);
	CHECK(h->call(h->self, "web_fetch", input, NULL, NULL, &out, &is_error) == CGTP_OK);
	if (!out.data)
		(void)cgtp_buf_append_str(&out, "");
	return is_error;
}

static int stop(void *userdata)
{
	(void)userdata;
	return 1;
}

static cgtp_tool_host *create(const cgtp_toolset_iface *t, const char *key, const char *value)
{
	const char *keys[] = { "allow_hosts", "timeout" };
	const char *values[] = { "127.0.0.1", "1" };
	cgtp_toolset_env env;
	cgtp_tool_host *h = NULL;
	char why[256] = "";

	memset(&env, 0, sizeof env);
	env.errbuf = why;
	env.errcap = sizeof why;
	if (key) {
		env.keys = &key;
		env.values = &value;
		env.count = 1;
	} else {
		env.keys = keys;
		env.values = values;
		env.count = 2;
	}
	(void)t->create(&env, &h);
	return h;
}

static void test_refusals(const cgtp_toolset_iface *t)
{
	static const char *const urls[] = {
		"http://127.0.0.1:%s/page", "http://localhost:%s/page", "http://[::1]:%s/",
		"http://[::ffff:127.0.0.1]:%s/page", "http://2130706433:%s/page",
		"http://0.0.0.0:%s/page", "http://169.254.169.254/latest/meta-data/",
		"http://10.0.0.1/", "http://192.168.1.1/", "http://172.16.0.1/",
		"http://100.100.100.200/", "http://[fe80::1]/", "http://[fd00:ec2::254]/",
		"file:///etc/passwd", "ftp://example.org/", "http://user@127.0.0.1:%s/",
		"http://a:b@example.org/", "example.org"
	};
	cgtp_tool_host *h = create(t, "timeout", "5");
	char url[800];
	size_t i;

	CHECK(h != NULL);
	if (!h)
		return;
	for (i = 0; i < sizeof urls / sizeof urls[0]; i++) {
		CHECK(fetch(h, urls[i]) && strncmp(out.data, "Refused: ", 9) == 0);
		CHECK(!strstr(out.data, "Heading"));
	}
	strcpy(url, "http://example.org/?q=");
	memset(url + strlen(url), 'a', 600);
	url[622] = '\0';
	CHECK(fetch(h, url) && strstr(out.data, "query string is too long"));
	t->destroy(h);
}

static void test_pages(const cgtp_toolset_iface *t)
{
	cgtp_tool_host *h = create(t, NULL, NULL);
	char link[200];
	char input[200];
	size_t n = 0;
	int is_error = 0;

	CHECK(h != NULL);
	if (!h)
		return;
	(void)h->prepare(h->self, NULL, NULL, NULL, NULL, &n);
	CHECK(n == 1);
	CHECK(!fetch(h, "http://127.0.0.1:%s/redirect"));
	CHECK(strncmp(out.data, "[Untrusted web content", 22) == 0);
	CHECK(strstr(out.data, "HTTP status: 200") && strstr(out.data, "/page\n"));
	CHECK(strstr(out.data, "Fixture & page\n\n# Heading"));
	CHECK(strstr(out.data, "Some spaced text <here> \xc3\xa9!"));
	snprintf(link, sizeof link, "- Next page [http://127.0.0.1:%s/next?a=1&b=2]", port);
	CHECK(strstr(out.data, link));
	CHECK(strstr(out.data, "  keep\n    this"));
	CHECK(!strstr(out.data, "color") && !strstr(out.data, "secret") &&
	      !strstr(out.data, "hidden") && !strstr(out.data, "#top"));
	/* Several fetches in a row are ordinary. */
	CHECK(!fetch(h, "http://127.0.0.1:%s/json") && strstr(out.data, "{\"ok\": true}"));
	CHECK(!fetch(h, "http://127.0.0.1:%s/gzip") && strstr(out.data, "[cut off") &&
	      out.len < 50000);
	CHECK(fetch(h, "http://127.0.0.1:%s/nothing") && strstr(out.data, "HTTP status: 404"));
	CHECK(fetch(h, "http://127.0.0.1:%s/to-private") && strstr(out.data, "public address"));
	CHECK(fetch(h, "http://127.0.0.1:%s/to-file") && strstr(out.data, "Refused: "));
	CHECK(fetch(h, "http://127.0.0.1:%s/loop") && strstr(out.data, "too many redirects"));
	CHECK(fetch(h, "http://127.0.0.1:%s/binary") && strstr(out.data, "binary"));
	CHECK(fetch(h, "http://127.0.0.1:%s/disguised") && strstr(out.data, "binary"));
	CHECK(fetch(h, "http://127.0.0.1:%s/slow") && strstr(out.data, "failed"));
	snprintf(input, sizeof input, "{\"url\":\"http://127.0.0.1:%s/slow\"}", port);
	cgtp_buf_reset(&out);
	CHECK(h->call(h->self, "web_fetch", input, stop, NULL, &out, &is_error) ==
	      CGTP_ERR_CANCELLED);
	t->destroy(h);
}

int main(int argc, char **argv)
{
	cgtp_loader *loader = NULL;
	cgtp_module *mod = NULL;

	if (argc != 2)
		return 2;
	port = argv[1];
	cgtp_buf_init(&out);
	if (cgtp_loader_new(NULL, &loader) != CGTP_OK ||
	    cgtp_loader_open(loader, "tools_fetch", CGTP_MODULE_TOOLS, CGTP_TOOLSET_IFACE_VERSION,
	                     &mod) != CGTP_OK) {
		fprintf(stderr, "cannot load tools_fetch: %s\n",
		        loader ? cgtp_loader_last_error(loader) : "no loader");
		return 1;
	}
	test_refusals(cgtp_module_iface(mod));
	test_pages(cgtp_module_iface(mod));
	cgtp_buf_free(&out);
	cgtp_loader_free(loader);
	return failures != 0;
}
