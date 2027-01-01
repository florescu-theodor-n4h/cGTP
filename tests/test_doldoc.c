/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * The doldoc tool module, on the throw-away directory test_doldoc.sh makes.
 *
 * usage: test_doldoc ROOT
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

static int call(const cgtp_tool_host *h, const char *name, const char *input)
{
	int is_error = 0;

	cgtp_buf_reset(&out);
	CHECK(h->call(h->self, name, input, NULL, NULL, &out, &is_error) == CGTP_OK);
	if (!out.data)
		(void)cgtp_buf_append_str(&out, "");
	return is_error;
}

int main(int argc, char **argv)
{
	static const char write[] =
		"{\"path\":\"t.DD\",\"content\":\"$FG,4$Red$FG$ text $LK,\\\"x\\\"$\\n\"}";
	const char *keys[] = { "root" };
	const char *values[1];
	cgtp_loader *loader = NULL;
	cgtp_module *mod = NULL;
	const cgtp_toolset_iface *t;
	cgtp_tool_host *h = NULL;
	cgtp_toolset_env env;
	char why[256] = "";
	char path[4096];
	char *preview = NULL;
	unsigned char magic[8] = { 0 };
	cgtp_buf reply;
	FILE *fp;

	if (argc != 2 || cgtp_loader_new(argv[0], &loader) != CGTP_OK)
		return 2;
	if (cgtp_loader_open(loader, "tools_doldoc", CGTP_MODULE_TOOLS, CGTP_TOOLSET_IFACE_VERSION,
	                     &mod) != CGTP_OK) {
		fprintf(stderr, "%s\n", cgtp_loader_last_error(loader));
		return 1;
	}
	t = cgtp_module_iface(mod);
	memset(&env, 0, sizeof env);
	env.errbuf = why;
	env.errcap = sizeof why;
	CHECK(t->create(&env, &h) != CGTP_OK && strstr(why, "doldoc.root"));
	values[0] = argv[1];
	env.keys = keys;
	env.values = values;
	env.count = 1;
	CHECK(t->create(&env, &h) == CGTP_OK);
	if (!h) {
		fprintf(stderr, "create: %s\n", why);
		return 1;
	}
	snprintf(path, sizeof path, "%s/t.DD", argv[1]);
	remove(path);
	CHECK(h->preview(h->self, "doldoc_write", write, &preview) == CGTP_OK);
	CHECK(preview && strstr(preview, "Create the document"));
	free(preview);
	CHECK(!call(h, "doldoc_write", write));
	CHECK(!call(h, "doldoc_read", "{\"path\":\"t.DD\"}") && strstr(out.data, "$FG,4$Red"));
	CHECK(!call(h, "doldoc_view", "{\"path\":\"t.DD\"}"));
	CHECK(strncmp(out.data, CGTP_TOOL_IMAGE_PREFIX "image/png\niVBORw0KGgo",
	              sizeof CGTP_TOOL_IMAGE_PREFIX - 1 + 21) == 0);
	CHECK(call(h, "doldoc_read", "{\"path\":\"../t.DD\"}"));
	CHECK(call(h, "doldoc_write", "{\"path\":\"../x.DD\",\"content\":\"a\"}"));

	/* A document with a binary part keeps it. */
	fp = fopen(path, "wb");
	CHECK(fp != NULL);
	if (fp) {
		CHECK(fwrite("pic\0\1\2", 1, 6, fp) == 6);
		CHECK(fclose(fp) == 0);
	}
	CHECK(!call(h, "doldoc_read", "{\"path\":\"t.DD\"}") && strstr(out.data, "holds pictures"));
	CHECK(call(h, "doldoc_write", write));

	snprintf(path, sizeof path, "%s/page.png", argv[1]);
	remove(path);
	cgtp_buf_init(&reply);
	CHECK(t->command(h, "png t.DD page.png", &reply) == CGTP_OK);
	CHECK(reply.data && strstr(reply.data, "Rendered to"));
	fp = fopen(path, "rb");
	CHECK(fp && fread(magic, 1, 8, fp) == 8 && memcmp(magic, "\x89PNG\r\n\x1a\n", 8) == 0);
	if (fp)
		fclose(fp);
	cgtp_buf_reset(&reply);
	CHECK(t->command(h, "png t.DD page.png", &reply) == CGTP_OK);
	CHECK(reply.data && strstr(reply.data, "Could not create"));
	cgtp_buf_free(&reply);

	t->destroy(h);
	cgtp_buf_free(&out);
	cgtp_loader_free(loader);
	return failures ? 1 : 0;
}
