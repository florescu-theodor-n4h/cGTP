/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * The coreutils tool module, run inside the fixture project made by
 * test_coreutils.sh.
 */
#include <stdio.h>
#include <stdlib.h>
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
			fprintf(stderr, "%s:%d: check failed: %s\n%s\n", __FILE__, __LINE__, #cond, \
			        out.data ? out.data : ""); \
			failures++; \
		} \
	} while (0)

/* Returns the is_error flag; the output is left in `out`. */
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

/* The approval text, or NULL; freed by the next preview. */
static const char *preview(const char *name, const char *input)
{
	static char *text;

	free(text);
	text = NULL;
	CHECK(h->preview(h->self, name, input, &text) == CGTP_OK);
	return text;
}

/* As the application does it: preview, the user agrees, call. */
static int approved(const char *name, const char *input)
{
	CHECK(preview(name, input) != NULL);
	return call(name, input);
}

static int refused(const char *name, const char *input)
{
	int no_view = preview(name, input) == NULL;

	return call(name, input) && no_view;
}

static void test_reading(void)
{
	CHECK(!call("fs_list", "{}"));
	CHECK(has("src/") && has("abc") && has("link@"));
	CHECK(!has(".env") && !has(".git") && !has(".ssh"));
	CHECK(!call("fs_tree", "{}") && has("src/\n  a.txt\n  b.txt\n") && !has("hunter2"));
	CHECK(!has(".ssh") && !has("config"));
	CHECK(!call("fs_find", "{\"name\":\"*.txt\"}") && has("src/a.txt\n") && !has("fields"));
	CHECK(!call("fs_find", "{\"type\":\"d\"}") && has("empty/") && !has("abc"));
	CHECK(call("fs_find", "{\"type\":\"x\"}"));
	CHECK(call("fs_list", "{\"path\":\"..\"}"));
	CHECK(call("fs_list", "{\"path\":\"/etc\"}"));
	CHECK(call("fs_list", "{\"path\":\"outdir\"}"));
	CHECK(call("fs_list", "{\"path\":\".ssh\"}"));
	CHECK(call("fs_list", "{\"path\":\".git\"}"));
	CHECK(!call("fs_stat", "{\"paths\":[\"abc\",\"src\"]}") && has("3 bytes") && has("src: d "));
	CHECK(call("fs_stat", "{\"paths\":[\".env\"]}"));
	CHECK(!call("fs_du", "{}") && has("src/") && has("total"));

	CHECK(!call("fs_read", "{\"path\":\"src/a.txt\",\"from\":2,\"lines\":1}"));
	CHECK(has("     2\tbeta two\n[lines 2-2 of 5]"));
	CHECK(!call("fs_read", "{\"path\":\"src/a.txt\",\"tail\":1,\"number\":false}"));
	CHECK(has("delta 9\n[lines 5-5 of 5]"));
	CHECK(call("fs_read", "{\"path\":\"innocent\"}") && !has("hunter2"));
	CHECK(call("fs_read", "{\"path\":\"link\"}") && !has("hunter2"));
	CHECK(call("fs_read", "{\"path\":\"blob\"}"));
	CHECK(!call("fs_hexdump", "{\"path\":\"blob\"}") && has("62 69 6e 00") && has("|bin.ary|"));
	CHECK(call("fs_hexdump", "{\"path\":\"innocent\"}"));
	CHECK(!call("fs_hash", "{\"paths\":[\"abc\"]}"));
	CHECK(has("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad  abc"));
	CHECK(call("fs_hash", "{\"paths\":[\"link\"]}"));
}

static void test_text(void)
{
	CHECK(!call("text_grep", "{\"pattern\":\"al(ph)a\"}") && has("src/a.txt:1: alpha one"));
	CHECK(!call("text_grep", "{\"pattern\":\"hunter2\"}") && has("(no match)"));
	CHECK(!call("text_grep", "{\"pattern\":\"GAMMA\",\"ignore_case\":true,\"context\":1}"));
	CHECK(has("src/a.txt-3- alpha one\nsrc/a.txt:4: gamma 10\nsrc/a.txt-5- delta 9\n"));
	CHECK(!call("text_grep", "{\"pattern\":\"\\\\d+\",\"only_matching\":true,"
	            "\"path\":\"src/a.txt\"}"));
	CHECK(has("src/a.txt:4: 10\nsrc/a.txt:5: 9\n"));
	CHECK(!call("text_grep", "{\"pattern\":\"a\",\"count\":true,\"name\":\"*.txt\"}"));
	CHECK(has("src/a.txt:5\n") && has("src/b.txt:1\n") && !has("fields"));
	CHECK(!call("text_grep", "{\"pattern\":\"two\",\"files_only\":true}"));
	CHECK(has("src/a.txt\nsrc/b.txt\n"));
	CHECK(!call("text_grep", "{\"pattern\":\"o.e\",\"fixed\":true}") && has("(no match)"));
	CHECK(call("text_grep", "{\"pattern\":\"(\"}") && has("Invalid pattern"));
	CHECK(call("text_grep", "{\"pattern\":\"x\",\"path\":\".env\"}"));
	CHECK(call("text_grep", "{\"pattern\":\"(a+)+$\",\"path\":\"evil\"}"));
	CHECK(has("too expensive"));

	CHECK(!call("text_wc", "{\"paths\":[\"src/a.txt\"]}") && has("       5       10"));
	CHECK(!call("text_sort", "{\"path\":\"src/a.txt\",\"count\":true}"));
	CHECK(has("      2 alpha one\n      1 beta two\n"));
	CHECK(!call("text_sort", "{\"path\":\"src/a.txt\",\"numeric\":true,\"field\":2,"
	            "\"reverse\":true,\"unique\":true}"));
	CHECK(strstr(out.data, "gamma 10") < strstr(out.data, "delta 9"));
	CHECK(!call("text_sort", "{\"path\":\"src/a.txt\",\"adjacent\":true,\"reverse\":true}"));
	CHECK(has("alpha one\nbeta two\nalpha one\n"));
	CHECK(!call("text_cut", "{\"path\":\"src/fields\",\"delimiter\":\":\",\"fields\":\"1,3\"}"));
	CHECK(has("x:y\nz:w\n"));
	CHECK(call("text_cut", "{\"path\":\"src/fields\",\"fields\":\"0\"}"));
	CHECK(!call("text_diff", "{\"a\":\"src/a.txt\",\"b\":\"src/b.txt\"}") && has("+epsilon"));
	CHECK(!call("text_comm", "{\"a\":\"src/a.txt\",\"b\":\"src/b.txt\",\"show_common\":true}"));
	CHECK(has("only in src/b.txt:\n  epsilon\n(1 lines)") && has("in both:\n  beta two\n"));
	CHECK(!call("text_replace_preview", "{\"pattern\":\"^(\\\\w+) one$\","
	            "\"replacement\":\"$1 1\",\"paths\":[\"src/a.txt\"]}"));
	CHECK(has("-alpha one\n+alpha 1\n"));
}

static void test_writing(void)
{
	static const char replace[] =
		"{\"pattern\":\"two\",\"replacement\":\"2\",\"paths\":[\"src/a.txt\",\"src/b.txt\"]}";
	const char *view;

	/* Nothing changes without the preview that was approved. */
	CHECK(call("fs_sponge", "{\"path\":\"new.txt\",\"content\":\"hi\\n\"}") &&
	      has("not approved"));
	CHECK(preview("fs_sponge", "{\"path\":\"new.txt\",\"content\":\"a\\n\"}") != NULL);
	CHECK(call("fs_sponge", "{\"path\":\"new.txt\",\"content\":\"b\\n\"}"));
	CHECK(!approved("fs_sponge", "{\"path\":\"new.txt\",\"content\":\"hi\\n\"}"));
	view = preview("fs_sponge", "{\"path\":\"new.txt\",\"content\":\"more\\n\",\"append\":true}");
	CHECK(view && strstr(view, "+more\n") && !strstr(view, "+hi\n"));
	CHECK(!call("fs_sponge", "{\"path\":\"new.txt\",\"content\":\"more\\n\",\"append\":true}"));
	CHECK(!call("fs_read", "{\"path\":\"new.txt\",\"number\":false}") && has("hi\nmore\n"));
	/* Permissions survive the atomic rewrite; the shell test checks. */
	CHECK(!approved("fs_sponge", "{\"path\":\"run.sh\",\"content\":\"#!/bin/sh\\ntrue\\n\"}"));

	view = preview("text_replace", replace);
	CHECK(view && strstr(view, "+beta 2\n") && strstr(view, "src/b.txt"));
	CHECK(!call("text_replace", replace));
	CHECK(!call("text_grep", "{\"pattern\":\"beta 2\",\"count\":true}"));
	CHECK(has("src/a.txt:1\nsrc/b.txt:1\n"));
	CHECK(refused("text_replace", replace) && has("changes nothing"));
	/* A file changed after the approval is not overwritten blindly. */
	CHECK(preview("text_replace", "{\"pattern\":\"hi\",\"replacement\":\"yo\","
	              "\"paths\":[\"new.txt\"]}") != NULL);
	{
		FILE *fp = fopen("new.txt", "w");

		CHECK(fp && fputs("hi there\n", fp) >= 0 && fclose(fp) == 0);
	}
	CHECK(call("text_replace", "{\"pattern\":\"hi\",\"replacement\":\"yo\","
	           "\"paths\":[\"new.txt\"]}"));

	CHECK(refused("fs_sponge", "{\"path\":\"link\",\"content\":\"x\"}"));
	CHECK(refused("fs_sponge", "{\"path\":\"dangling\",\"content\":\"x\"}"));
	CHECK(refused("fs_sponge", "{\"path\":\"outdir/x\",\"content\":\"x\"}"));
	CHECK(refused("fs_sponge", "{\"path\":\"../x\",\"content\":\"x\"}"));
	CHECK(refused("fs_sponge", "{\"path\":\".env\",\"content\":\"x\"}"));
	CHECK(refused("fs_sponge", "{\"path\":\"innocent\",\"content\":\"x\"}"));
	CHECK(refused("fs_sponge", "{\"path\":\".git/config\",\"content\":\"x\"}"));
	CHECK(refused("fs_sponge", "{\"path\":\"blob\",\"content\":\"x\"}"));

	CHECK(!approved("fs_mkdir", "{\"path\":\"made\"}"));
	CHECK(refused("fs_mkdir", "{\"path\":\"made\"}"));
	CHECK(refused("fs_mkdir", "{\"path\":\"deep/er\"}"));
	CHECK(!approved("fs_mkdir", "{\"path\":\"deep/er/est\",\"parents\":true}"));
	CHECK(refused("fs_mkdir", "{\"path\":\"outdir/x\",\"parents\":true}"));
	CHECK(refused("fs_mkdir", "{\"path\":\"dangling/x\",\"parents\":true}"));
	CHECK(refused("fs_mkdir", "{\"path\":\".ssh\"}"));

	CHECK(!approved("fs_copy", "{\"from\":\"abc\",\"to\":\"made/abc\"}"));
	CHECK(refused("fs_copy", "{\"from\":\"abc\",\"to\":\"made/abc\"}"));
	view = preview("fs_copy", "{\"from\":\"abc\",\"to\":\"made/abc\",\"overwrite\":true}");
	CHECK(view && strstr(view, "OVERWRITTEN"));
	CHECK(refused("fs_copy", "{\"from\":\".env\",\"to\":\"made/env\"}"));
	CHECK(refused("fs_copy", "{\"from\":\"innocent\",\"to\":\"made/env\"}"));
	CHECK(refused("fs_copy", "{\"from\":\"abc\",\"to\":\"link\",\"overwrite\":true}"));
	CHECK(refused("fs_copy", "{\"from\":\"src\",\"to\":\"made/src\"}"));
	CHECK(!approved("fs_move", "{\"from\":\"made/abc\",\"to\":\"made/moved\"}"));
	CHECK(refused("fs_move", "{\"from\":\".ssh\",\"to\":\"keys\"}"));
	CHECK(refused("fs_move", "{\"from\":\"made\",\"to\":\"src\"}"));
	CHECK(!approved("fs_move", "{\"from\":\"deep\",\"to\":\"made/deep\"}"));

	CHECK(!approved("fs_chmod", "{\"path\":\"made/moved\",\"executable\":true}"));
	CHECK(!call("fs_stat", "{\"paths\":[\"made/moved\"]}") && has("mode 744"));

	CHECK(refused("fs_remove", "{\"paths\":[\"made\"]}") && has("not empty"));
	CHECK(refused("fs_remove", "{\"paths\":[\".env\"]}"));
	CHECK(refused("fs_remove", "{\"paths\":[\"outdir/x\"]}"));
	CHECK(!approved("fs_remove", "{\"paths\":[\"made/moved\",\"made/deep/er/est\",\"link\"]}"));
	CHECK(!approved("fs_remove", "{\"paths\":[\"empty\"]}"));
	CHECK(!call("fs_list", "{}") && !has("empty/") && !has("link@") && !has(".cgtp"));
}

int main(void)
{
	cgtp_loader *loader = NULL;
	cgtp_module *mod = NULL;
	const cgtp_toolset_iface *t;
	cgtp_toolset_env env;
	cgtp_tool_host *host = NULL;
	cgtp_buf reply;
	char why[256] = "";
	const char *key[] = { "bogus" };
	const char *value[] = { "1" };
	size_t n = 1;

	cgtp_buf_init(&out);
	cgtp_buf_init(&reply);
	if (cgtp_loader_new(NULL, &loader) != CGTP_OK ||
	    cgtp_loader_open(loader, "tools_coreutils", CGTP_MODULE_TOOLS,
	                     CGTP_TOOLSET_IFACE_VERSION, &mod) != CGTP_OK) {
		fprintf(stderr, "cannot load: %s\n", loader ? cgtp_loader_last_error(loader) : "");
		return 1;
	}
	t = cgtp_module_iface(mod);
	memset(&env, 0, sizeof env);
	env.errbuf = why;
	env.errcap = sizeof why;
	env.keys = key;
	env.values = value;
	env.count = 1;
	CHECK(t->create(&env, &host) != CGTP_OK);
	env.count = 0;
	if (t->create(&env, &host) != CGTP_OK)
		return 1;
	h = host;
	(void)h->prepare(h->self, NULL, NULL, NULL, NULL, &n);
	CHECK(n == 0 && call("fs_list", "{}"));
	CHECK(t->command(host, "on", &reply) == CGTP_OK && reply.data &&
	      strcmp(reply.data, "on") == 0);
	(void)h->prepare(h->self, NULL, NULL, NULL, NULL, &n);
	CHECK(n == 22);
	test_reading();
	test_text();
	test_writing();
	CHECK(call("nothing", "{}"));
	CHECK(call("fs_list", "[]"));
	t->destroy(host);
	cgtp_loader_free(loader);
	cgtp_buf_free(&reply);
	cgtp_buf_free(&out);
	return failures ? 1 : 0;
}
