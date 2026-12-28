/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Network brownouts against tests/flaky_server.py: dropped connections are
 * retried, a cut stream keeps its text and reports a clear error, a stall
 * does not abort the reply.
 *
 * usage: test_network http://127.0.0.1:PORT
 */
#include <stdio.h>
#include <string.h>

#include "module.h"
#include "provider.h"

static int failures;

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
			failures++; \
		} \
	} while (0)

struct sink {
	char text[256];
	int notices;
	char notice[256];
};

static void on_text(void *userdata, const char *text, size_t len)
{
	struct sink *s = userdata;
	size_t used = strlen(s->text);

	snprintf(s->text + used, sizeof s->text - used, "%.*s", (int)len, text);
}

static void on_notice(void *userdata, const char *message)
{
	struct sink *s = userdata;

	s->notices++;
	snprintf(s->notice, sizeof s->notice, "%s", message);
}

static cgtp_err ask(const cgtp_provider_iface *iface, const char *base, const char *path,
                    struct sink *s, cgtp_provider_result *res)
{
	char url[256];
	cgtp_provider_config config = { "test-key", "m", 64, NULL, url, 1, 0 };
	cgtp_chat_message msg = { "user", "hi", 2, NULL };
	cgtp_chat_request req = { &msg, 1, NULL, NULL, 0 };
	cgtp_provider_callbacks cb = { s, on_text, on_notice, NULL, NULL, NULL };
	cgtp_provider *p = NULL;
	cgtp_err err;

	snprintf(url, sizeof url, "%s%s", base, path);
	memset(s, 0, sizeof *s);
	if (iface->create(&config, &p) != CGTP_OK)
		return CGTP_ERR_INTERNAL;
	err = iface->send(p, &req, &cb, res);
	iface->destroy(p);
	return err;
}

int main(int argc, char **argv)
{
	cgtp_loader *loader = NULL;
	cgtp_module *mod = NULL;
	const cgtp_provider_iface *iface;
	cgtp_provider_result res;
	struct sink s;

	if (argc != 2)
		return 2;
	CHECK(cgtp_loader_new(NULL, &loader) == CGTP_OK);
	CHECK(loader && cgtp_loader_open(loader, "provider_anthropic", CGTP_MODULE_PROVIDER,
	                                 CGTP_PROVIDER_IFACE_VERSION, &mod) == CGTP_OK);
	if (!mod)
		return 1;
	iface = cgtp_module_iface(mod);

	CHECK(ask(iface, argv[1], "/drop2", &s, &res) == CGTP_OK);
	CHECK(strcmp(s.text, "first half, second half") == 0);
	CHECK(s.notices == 2 && strstr(s.notice, "Network problem") && strstr(s.notice, "saved"));

	CHECK(ask(iface, argv[1], "/cut", &s, &res) == CGTP_ERR_NETWORK);
	CHECK(strcmp(s.text, "first half, ") == 0 && s.notices == 0);
	CHECK(strstr(res.message, "interrupted") != NULL);

	CHECK(ask(iface, argv[1], "/stall", &s, &res) == CGTP_OK);
	CHECK(strcmp(s.text, "first half, second half") == 0);

	/* Rejected thinking turns itself off and the message still goes through. */
	{
		char url[256];
		cgtp_provider_config config = { "test-key", "m", 4096, NULL, url, 1, 2048 };
		cgtp_chat_message msg = { "user", "hi", 2, NULL };
		cgtp_chat_request req = { &msg, 1, NULL, NULL, 0 };
		cgtp_provider_callbacks cb = { &s, on_text, on_notice, NULL, NULL, NULL };
		cgtp_provider *p = NULL;

		snprintf(url, sizeof url, "%s/nothink", argv[1]);
		CHECK(iface->create(&config, &p) == CGTP_OK);
		memset(&s, 0, sizeof s);
		CHECK(p && iface->send(p, &req, &cb, &res) == CGTP_OK);
		CHECK(strcmp(s.text, "first half, second half") == 0);
		CHECK(s.notices == 1 && strstr(s.notice, "thinking was rejected") &&
		      strstr(s.notice, "not supported"));
		memset(&s, 0, sizeof s);
		CHECK(p && iface->send(p, &req, &cb, &res) == CGTP_OK && s.notices == 0);
		CHECK(p && iface->set_thinking(p, 2048) == CGTP_OK);
		iface->destroy(p);
	}

	cgtp_loader_free(loader);
	return failures ? 1 : 0;
}
