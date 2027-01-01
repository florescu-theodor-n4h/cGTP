/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * The X11 clipboard module, checked from the outside: after a copy, an
 * independent client (xclip) must read back the same UTF-8 text from both
 * selections. Run under Xvfb.
 */
#include <stdio.h>
#include <string.h>

#include "clipsink.h"
#include "process.h"

static int failures;

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
			failures++; \
		} \
	} while (0)

static int read_back(const char *selection, const char *want)
{
	const char *argv[] = { "xclip", "-o", "-selection", selection, NULL };
	static const char *const keep[] = { "PATH", "DISPLAY", "XAUTHORITY", NULL };
	cgtp_spawn_options o = { 0 };
	cgtp_run_result res;
	cgtp_buf out;
	int ok;

	o.argv = argv;
	o.search_path = 1;
	o.env_keep = keep;
	cgtp_buf_init(&out);
	ok = cgtp_proc_run(&o, "", 0, &out, 4096, 5000, NULL, NULL, &res) == CGTP_OK &&
	     res.exit_status == 0 && out.data && strcmp(out.data, want) == 0;
	if (!ok)
		fprintf(stderr, "%s: got '%s'\n", selection, out.data ? out.data : "");
	cgtp_buf_free(&out);
	return ok;
}

int main(void)
{
	static const char text[] = "copied \xE2\x82\xAC caf\xC3\xA9\nsecond line";
	cgtp_loader *loader = NULL;
	cgtp_module *module = NULL;
	const cgtp_clip_iface *clip;
	cgtp_clip_sink *sink = NULL;

	CHECK(cgtp_loader_new(NULL, &loader) == CGTP_OK);
	CHECK(cgtp_loader_open(loader, "clip_x11", CGTP_MODULE_CLIPBOARD, CGTP_CLIP_IFACE_VERSION,
	                       &module) == CGTP_OK);
	if (!module) {
		fprintf(stderr, "loader: %s\n", cgtp_loader_last_error(loader));
		cgtp_loader_free(loader);
		return 1;
	}
	clip = cgtp_module_iface(module);
	CHECK(clip->open(&sink) == CGTP_OK);
	if (sink) {
		CHECK(clip->copy(sink, "first", 5) == CGTP_OK);
		CHECK(read_back("clipboard", "first"));
		CHECK(clip->copy(sink, text, strlen(text)) == CGTP_OK);
		CHECK(read_back("clipboard", text));
		CHECK(read_back("primary", text));
		clip->close(sink);
	}
	cgtp_loader_free(loader);
	return failures ? 1 : 0;
}
