/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Optional modules: learning algorithms, the gpio policy (against a fake
 * helper that logs what reaches it) and the picture decoders.
 *
 * usage: test_modules FAKE_GPIO_HELPER
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <threads.h>
#include <time.h>

#include "learn.h"
#include "module.h"
#include "pictures.h"
#include "toolhost.h"

#ifdef CGTP_HAVE_PNG
#include <png.h>
#endif

static int failures;

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
			failures++; \
		} \
	} while (0)

static cgtp_json *parse(const char *s)
{
	cgtp_json *j = NULL;

	CHECK(cgtp_json_parse(s, strlen(s), &j) == CGTP_OK);
	return j;
}

static void test_learning(void)
{
	/* A corridor: action 1 walks right, the goal at state 3 pays 1. */
	static const char chain[] =
		"# corridor\nstart 0\n"
		"T 0 0 1 0 0 0\nT 0 1 1 1 0 0\n"
		"T 1 0 1 0 0 0\nT 1 1 1 2 0 0\n"
		"T 2 0 1 1 0 0\nT 2 1 0.5 3 1 1\nT 2 1 0.5 2 0 0\n";
	cgtp_json *in;
	cgtp_buf out;
	int is_error = 1;

	cgtp_buf_init(&out);
	in = parse("{\"x\":[[0],[1],[2],[3]],\"y\":[1,3,5,7]}");
	CHECK(cgtp_ml_linear_fit(in, &out, &is_error) == CGTP_OK);
	CHECK(!is_error && out.data && strstr(out.data, "weights: 2") && strstr(out.data, "intercept: 1"));
	cgtp_json_free(in);

	cgtp_buf_reset(&out);
	in = parse("{\"x\":[[1,2],[2,4],[3,6]],\"y\":[1,2,3]}");
	CHECK(cgtp_ml_linear_fit(in, &out, &is_error) == CGTP_OK);
	CHECK(out.data && strstr(out.data, "collinear"));
	cgtp_json_free(in);

	cgtp_buf_reset(&out);
	in = parse("{\"episodes\":2000,\"max_steps\":50,\"epsilon\":0.2,\"alpha\":0.2,\"seed\":7}");
	CHECK(cgtp_ml_q_learning(chain, strlen(chain), in, &out, &is_error) == CGTP_OK);
	CHECK(!is_error && out.data && strstr(out.data, "matches the optimal one in 3 of 3"));
	cgtp_buf_reset(&out);
	CHECK(cgtp_ml_q_learning("start 0\nT 0 0 0.5 1 0 1\n", 24, in, &out, &is_error) == CGTP_OK);
	CHECK(is_error && out.data && strstr(out.data, "sum to 1"));
	cgtp_buf_reset(&out);
	CHECK(cgtp_ml_q_learning("rm -rf /\n", 9, in, &out, &is_error) == CGTP_OK);
	CHECK(is_error && out.data && strstr(out.data, "Rejected"));
	cgtp_json_free(in);

	cgtp_buf_reset(&out);
	in = parse("{\"episodes\":5000,\"max_steps\":1000}");
	CHECK(cgtp_ml_q_learning(chain, strlen(chain), in, &out, &is_error) == CGTP_OK);
	CHECK(is_error && out.data && strstr(out.data, "out of range"));
	cgtp_json_free(in);
	cgtp_buf_free(&out);
}

/* Calls one tool through a module host, as the worker does. */
static int use(const cgtp_tool_host *h, const char *name, const char *input, int *previewed,
               char *text, size_t cap)
{
	char *preview = NULL;
	cgtp_buf out;
	int is_error = 1;

	cgtp_buf_init(&out);
	CHECK(h->preview(h->self, name, input, &preview) == CGTP_OK);
	*previewed = preview != NULL;
	if (preview)
		snprintf(text, cap, "%s", preview);
	free(preview);
	CHECK(h->call(h->self, name, input, NULL, NULL, &out, &is_error) == CGTP_OK);
	if (!*previewed)
		snprintf(text, cap, "%s", out.data ? out.data : "");
	else
		snprintf(text + strlen(text), cap - strlen(text), "|%s", out.data ? out.data : "");
	cgtp_buf_free(&out);
	return is_error;
}

static void read_log(char *buf, size_t cap)
{
	char path[1024];
	FILE *fp;
	size_t n = 0;

	snprintf(path, sizeof path, "%s/cgtp-gpio.log", getenv("HOME"));
	fp = fopen(path, "r");
	if (fp) {
		n = fread(buf, 1, cap - 1, fp);
		fclose(fp);
	}
	buf[n] = '\0';
}

static void test_gpio(cgtp_loader *loader, const char *helper)
{
	const char *keys[] = { "helper", "read_pins", "write_pins", "serial_ports", "armed",
	                       "max_writes_per_minute", "safe_state" };
	const char *values[] = { helper, "17", "22:0-1,18:0-255", "uno", "true", "3", "22:0" };
	const char *bad_keys[] = { "launch_missiles" };
	cgtp_toolset_env env;
	cgtp_module *mod = NULL;
	const cgtp_toolset_iface *iface;
	cgtp_tool_host *h = NULL;
	char errbuf[256] = "";
	char text[512];
	char log[2048];
	char path[1024];
	int previewed;

	snprintf(path, sizeof path, "%s/cgtp-gpio.log", getenv("HOME"));
	remove(path);
	CHECK(cgtp_loader_open(loader, "tools_gpio", CGTP_MODULE_TOOLS, CGTP_TOOLSET_IFACE_VERSION,
	                       &mod) == CGTP_OK);
	if (!mod)
		return;
	iface = cgtp_module_iface(mod);
	memset(&env, 0, sizeof env);
	env.errbuf = errbuf;
	env.errcap = sizeof errbuf;
	env.keys = bad_keys;
	env.values = values;
	env.count = 1;
	CHECK(iface->create(&env, &h) != CGTP_OK && strstr(errbuf, "launch_missiles"));
	values[0] = "relative/helper";
	env.keys = keys;
	env.count = 1;
	CHECK(iface->create(&env, &h) != CGTP_OK);
	values[0] = helper;
	env.count = 7;
	CHECK(iface->create(&env, &h) == CGTP_OK);
	if (!h) {
		fprintf(stderr, "gpio: %s\n", errbuf);
		return;
	}

	CHECK(!use(h, "gpio_read", "{\"pin\":17}", &previewed, text, sizeof text) && !previewed);
	CHECK(use(h, "gpio_read", "{\"pin\":4}", &previewed, text, sizeof text) &&
	      strstr(text, "not readable"));
	CHECK(use(h, "gpio_write", "{\"pin\":17,\"value\":1}", &previewed, text, sizeof text) &&
	      !previewed && strstr(text, "not writable"));
	CHECK(use(h, "gpio_write", "{\"pin\":22,\"value\":5}", &previewed, text, sizeof text) &&
	      !previewed && strstr(text, "0..1"));
	CHECK(use(h, "gpio_write", "{\"pin\":22.5,\"value\":1}", &previewed, text, sizeof text));
	CHECK(!use(h, "gpio_write", "{\"pin\":22,\"value\":1}", &previewed, text, sizeof text) &&
	      previewed && strstr(text, "HARDWARE: set GPIO pin 22 to 1"));
	CHECK(use(h, "serial_send", "{\"port\":\"uno\",\"data\":\"A\\u001b[2J\"}", &previewed, text,
	          sizeof text) && strstr(text, "printable"));
	CHECK(use(h, "serial_send", "{\"port\":\"/dev/ttyS0\",\"data\":\"x\"}", &previewed, text,
	          sizeof text) && strstr(text, "unknown serial port"));
	CHECK(!use(h, "serial_send", "{\"port\":\"uno\",\"data\":\"LED ON\"}", &previewed, text,
	           sizeof text) && previewed);
	CHECK(!use(h, "gpio_write", "{\"pin\":18,\"value\":200}", &previewed, text, sizeof text));
	CHECK(use(h, "gpio_write", "{\"pin\":18,\"value\":100}", &previewed, text, sizeof text) &&
	      strstr(text, "rate limit"));
	iface->destroy(h);

	read_log(log, sizeof log);
	CHECK(strcmp(log, "read 17\nwrite 22 1\nserial uno LED ON\nwrite 18 200\nwrite 22 0\n") == 0);
	if (failures)
		fprintf(stderr, "helper log:\n%s", log);

	/* Unarmed: approved writes still never reach the helper. */
	remove(path);
	values[4] = "false";
	CHECK(iface->create(&env, &h) == CGTP_OK);
	if (h) {
		CHECK(!use(h, "gpio_write", "{\"pin\":22,\"value\":1}", &previewed, text, sizeof text) &&
		      strstr(text, "Dry run"));
		iface->destroy(h);
	}
	read_log(log, sizeof log);
	CHECK(log[0] == '\0');
}

static void test_gpio_plugins(cgtp_loader *loader, const char *helper)
{
	char capture_dir[1024];
	char firmware_dir[1024];
	const char *keys[] = { "helper", "armed", "serial_ports", "i2c_devices", "cameras",
	                       "capture_dir", "camera_formats", "flasher", "firmware_dir", "avr_boards" };
	const char *values[] = { helper, "true", "uno", "1:0x48", "cam0", capture_dir, "png,jpeg",
	                         helper, firmware_dir, "uno:atmega328p:/dev/ttyACM0" };
	cgtp_toolset_env env;
	cgtp_module *mod = NULL;
	const cgtp_toolset_iface *iface;
	cgtp_tool_host *h = NULL;
	cgtp_buf reply;
	char errbuf[256] = "";
	char text[2048];
	char log[4096];
	char path[1024];
	int previewed;

	snprintf(capture_dir, sizeof capture_dir, "%s/cap", getenv("HOME"));
	snprintf(firmware_dir, sizeof firmware_dir, "%s/fw", getenv("HOME"));
	snprintf(path, sizeof path, "%s/cgtp-gpio.log", getenv("HOME"));
	remove(path);
	CHECK(cgtp_loader_open(loader, "tools_gpio", CGTP_MODULE_TOOLS, CGTP_TOOLSET_IFACE_VERSION,
	                       &mod) == CGTP_OK);
	if (!mod)
		return;
	iface = cgtp_module_iface(mod);
	memset(&env, 0, sizeof env);
	env.keys = keys;
	env.values = values;
	env.count = 10;
	env.errbuf = errbuf;
	env.errcap = sizeof errbuf;
	CHECK(iface->create(&env, &h) == CGTP_OK);
	if (!h) {
		fprintf(stderr, "gpio: %s\n", errbuf);
		return;
	}

	CHECK(!use(h, "serial_read", "{\"port\":\"uno\",\"max_bytes\":64}", &previewed, text,
	           sizeof text) && !previewed && strstr(text, "hello from uno"));
	CHECK(use(h, "serial_read", "{\"port\":\"uno\",\"max_bytes\":99999}", &previewed, text,
	          sizeof text));
	CHECK(!use(h, "i2c_transfer", "{\"bus\":1,\"address\":72,\"read\":2}", &previewed, text,
	           sizeof text) && !previewed && strstr(text, "aa bb"));
	CHECK(!use(h, "i2c_transfer", "{\"bus\":1,\"address\":72,\"write\":[1,255]}", &previewed, text,
	           sizeof text) && previewed && strstr(text, "I2C write to 1:0x48: 01 ff"));
	CHECK(use(h, "i2c_transfer", "{\"bus\":1,\"address\":80,\"read\":1}", &previewed, text,
	          sizeof text) && strstr(text, "not a listed device"));
	CHECK(use(h, "i2c_transfer", "{\"bus\":1,\"address\":72,\"write\":[256]}", &previewed, text,
	          sizeof text));
	CHECK(!use(h, "camera_capture", "{\"camera\":\"cam0\",\"format\":\"png\",\"width\":64,"
	           "\"height\":48}", &previewed, text, sizeof text) && previewed &&
	      strstr(text, "file: ") && strstr(text, "/cap/cgtp-capture-") && strstr(text, ".png"));
	CHECK(use(h, "camera_capture", "{\"camera\":\"cam0\",\"format\":\"bmp\"}", &previewed, text,
	          sizeof text));
	CHECK(!use(h, "avr_flash", "{\"board\":\"uno\",\"firmware\":\"good.hex\"}", &previewed, text,
	           sizeof text) && previewed && strstr(text, "flash 1 bytes to board 'uno'") &&
	      strstr(text, "avrdude done"));
	CHECK(use(h, "avr_flash", "{\"board\":\"uno\",\"firmware\":\"bad.hex\"}", &previewed, text,
	          sizeof text) && strstr(text, "not a valid Intel HEX"));
	CHECK(use(h, "avr_flash", "{\"board\":\"uno\",\"firmware\":\"a:b.hex\"}", &previewed, text,
	          sizeof text));
	CHECK(use(h, "avr_flash", "{\"board\":\"uno\",\"firmware\":\"../outside.hex\"}", &previewed,
	          text, sizeof text));
	CHECK(use(h, "avr_flash", "{\"board\":\"mega\",\"firmware\":\"good.hex\"}", &previewed, text,
	          sizeof text) && strstr(text, "unknown board"));
	CHECK(iface->command != NULL);
	cgtp_buf_init(&reply);
	CHECK(iface->command(h, "", &reply) == CGTP_OK && reply.data && strstr(reply.data, "ARMED") &&
	      strstr(reply.data, "avr_flash") == NULL && strstr(reply.data, "Flash an Intel HEX"));
	cgtp_buf_free(&reply);
	iface->destroy(h);

	read_log(log, sizeof log);
	CHECK(strstr(log, "serial-read uno 64 1000\n") && strstr(log, "i2c 1 0x48 2 []\n"));
	CHECK(strstr(log, "i2c 1 0x48 0 [01 ff ]\n") && strstr(log, "camera cam0 png 64 48\n"));
	CHECK(strstr(log, "flash -p atmega328p -c arduino -P /dev/ttyACM0 -b 115200 -U flash:w:") &&
	      strstr(log, "/fw/good.hex:i\n"));
	CHECK(!strstr(log, "bad.hex") && !strstr(log, "outside") && !strstr(log, "a:b"));
	if (failures)
		fprintf(stderr, "helper log:\n%s", log);

	/* Cameras without a capture directory are a configuration error. */
	env.count = 5;
	CHECK(iface->create(&env, &h) != CGTP_OK && strstr(errbuf, "capture_dir"));
}

/* Polls console_read until `want` shows up or about two seconds pass. */
static int console_shows(const cgtp_tool_host *h, const char *name, const char *want)
{
	char input[128];
	char text[2048];
	int previewed;
	int i;

	snprintf(input, sizeof input, "{\"name\":\"%s\"}", name);
	for (i = 0; i < 40; i++) {
		struct timespec tick = { 0, 50000000L };

		use(h, "console_read", input, &previewed, text, sizeof text);
		if (strstr(text, want))
			return 1;
		thrd_sleep(&tick, NULL);
	}
	fprintf(stderr, "console %s: %s\n", name, text);
	return 0;
}

static void test_console(cgtp_loader *loader)
{
	char upper[1024];
	char ticker[1024];
	const char *keys[] = { "up", "tick" };
	const char *values[] = { upper, ticker };
	cgtp_toolset_env env;
	cgtp_module *mod = NULL;
	const cgtp_toolset_iface *iface;
	cgtp_tool_host *h = NULL;
	char errbuf[256] = "";
	char text[2048];
	int previewed;

	snprintf(upper, sizeof upper, "%s/upper", getenv("HOME"));
	snprintf(ticker, sizeof ticker, "%s/ticker --fast", getenv("HOME"));
	CHECK(cgtp_loader_open(loader, "tools_console", CGTP_MODULE_TOOLS, CGTP_TOOLSET_IFACE_VERSION,
	                       &mod) == CGTP_OK);
	if (!mod)
		return;
	iface = cgtp_module_iface(mod);
	memset(&env, 0, sizeof env);
	env.keys = keys;
	env.values = values;
	env.count = 2;
	env.errbuf = errbuf;
	env.errcap = sizeof errbuf;
	/* Programs must be absolute and controlled by the user or root. */
	values[0] = "upper --relative";
	CHECK(iface->create(&env, &h) != CGTP_OK && strstr(errbuf, "console.up"));
	values[0] = upper;
	CHECK(iface->create(&env, &h) == CGTP_OK);
	if (!h) {
		fprintf(stderr, "console: %s\n", errbuf);
		return;
	}
	CHECK(use(h, "bg_start", "{\"name\":\"nope\"}", &previewed, text, sizeof text) && !previewed);
	CHECK(!use(h, "bg_start", "{\"name\":\"up\"}", &previewed, text, sizeof text) && previewed &&
	      strstr(text, "/upper") && strstr(text, "Started"));
	CHECK(use(h, "console_write", "{\"name\":\"up\",\"line\":\"a\\u001bb\"}", &previewed, text,
	          sizeof text) && !previewed);
	CHECK(!use(h, "console_write", "{\"name\":\"up\",\"line\":\"hello\"}", &previewed, text,
	           sizeof text) && previewed);
	CHECK(console_shows(h, "up", "UP:hello"));
	CHECK(!use(h, "pipe", "{\"from\":\"tick\",\"to\":\"up\"}", &previewed, text, sizeof text) &&
	      previewed && strstr(text, "Connected"));
	CHECK(use(h, "pipe", "{\"from\":\"up\",\"to\":\"tick\"}", &previewed, text, sizeof text) &&
	      strstr(text, "loop"));
	CHECK(!use(h, "bg_start", "{\"name\":\"tick\"}", &previewed, text, sizeof text));
	CHECK(console_shows(h, "up", "UP:tick 3"));
	CHECK(!use(h, "bg_list", "{}", &previewed, text, sizeof text) &&
	      strstr(text, "tick: running, piped to up"));
	CHECK(!use(h, "bg_stop", "{\"name\":\"tick\"}", &previewed, text, sizeof text) && !previewed);
	iface->destroy(h);
}

static int git_command(const cgtp_toolset_iface *iface, cgtp_tool_host *h, const char *args,
                       const char *want)
{
	cgtp_buf reply;
	int ok;

	cgtp_buf_init(&reply);
	ok = iface->command(h, args, &reply) == CGTP_OK && reply.data && strstr(reply.data, want);
	if (!ok)
		fprintf(stderr, "/git %s: %s\n", args, reply.data ? reply.data : "");
	cgtp_buf_free(&reply);
	return ok;
}

static void test_git(cgtp_loader *loader)
{
	char repo[1024];
	char notes[1100];
	char hook[1100];
	char input[512];
	char version[17] = "";
	const char *keys[] = { "repo" };
	const char *values[] = { repo };
	cgtp_toolset_env env;
	cgtp_module *mod = NULL;
	const cgtp_toolset_iface *iface;
	cgtp_tool_host *h = NULL;
	char errbuf[256] = "";
	char text[4096];
	const char *v;
	FILE *fp;
	int previewed;

	snprintf(repo, sizeof repo, "%s/repo", getenv("HOME"));
	snprintf(notes, sizeof notes, "%s/notes.txt", repo);
	snprintf(hook, sizeof hook, "%s/HOOK_RAN", getenv("HOME"));
	fp = fopen(notes, "rb");
	if (!fp) {
		printf("git unavailable, git module test skipped\n");
		return;
	}
	fclose(fp);
	CHECK(cgtp_loader_open(loader, "tools_git", CGTP_MODULE_TOOLS, CGTP_TOOLSET_IFACE_VERSION,
	                       &mod) == CGTP_OK);
	if (!mod)
		return;
	iface = cgtp_module_iface(mod);
	memset(&env, 0, sizeof env);
	env.keys = keys;
	env.values = values;
	env.count = 1;
	env.errbuf = errbuf;
	env.errcap = sizeof errbuf;
	CHECK(iface->create(&env, &h) == CGTP_OK);
	if (!h) {
		fprintf(stderr, "git: %s\n", errbuf);
		return;
	}
	CHECK(use(h, "file_read", "{\"path\":\"notes.txt\"}", &previewed, text, sizeof text) &&
	      strstr(text, "not shared"));
	CHECK(git_command(iface, h, "share ../outside.hex", "Not a file"));
	CHECK(git_command(iface, h, "share .git/HEAD", "Not a file"));
	CHECK(git_command(iface, h, "share notes.txt", "Shared"));
	CHECK(git_command(iface, h, "", "notes.txt"));

	CHECK(!use(h, "file_read", "{\"path\":\"notes.txt\"}", &previewed, text, sizeof text) &&
	      strstr(text, "first line"));
	v = strstr(text, "version: ");
	if (v)
		memcpy(version, v + 9, 16);
	/* The user edits the file meanwhile: the stale version is refused. */
	fp = fopen(notes, "ab");
	CHECK(fp && fputs("user line\n", fp) >= 0);
	if (fp)
		fclose(fp);
	snprintf(input, sizeof input, "{\"path\":\"notes.txt\",\"content\":\"x\\n\",\"version\":\"%s\"}",
	         version);
	CHECK(use(h, "file_write", input, &previewed, text, sizeof text) && !previewed &&
	      strstr(text, "changed since"));

	CHECK(!use(h, "file_read", "{\"path\":\"notes.txt\"}", &previewed, text, sizeof text) &&
	      strstr(text, "user line"));
	v = strstr(text, "version: ");
	if (v)
		memcpy(version, v + 9, 16);
	snprintf(input, sizeof input, "{\"path\":\"notes.txt\",\"content\":\"first line\\nuser line\\n"
	         "assistant line\\n\",\"version\":\"%s\"}", version);
	CHECK(!use(h, "file_write", input, &previewed, text, sizeof text) && previewed &&
	      strstr(text, "+assistant line") && strstr(text, "Written"));
	CHECK(!use(h, "git_status", "{}", &previewed, text, sizeof text) && strstr(text, "M notes.txt"));
	CHECK(!use(h, "git_commit", "{\"message\":\"Add lines\"}", &previewed, text, sizeof text) &&
	      previewed && strstr(text, "notes.txt") && strstr(text, "Add lines"));
	CHECK(!use(h, "git_status", "{}", &previewed, text, sizeof text) && strstr(text, "(nothing)"));
	fp = fopen(hook, "rb");
	CHECK(fp == NULL);
	if (fp)
		fclose(fp);
	CHECK(git_command(iface, h, "unshare notes.txt", "No longer"));
	CHECK(use(h, "git_diff", "{}", &previewed, text, sizeof text) && strstr(text, "No files"));
	iface->destroy(h);
}

static void test_pictures(cgtp_loader *loader)
{
	/* 2x2, 24 bit, bottom-up: red green / blue white. */
	unsigned char bmp[70] = {
		'B', 'M', 70, 0, 0, 0, 0, 0, 0, 0, 54, 0, 0, 0, 40, 0, 0, 0, 2, 0, 0, 0, 2, 0, 0, 0, 1, 0, 24
	};
	static const unsigned char rows[16] = {
		255, 0, 0, 255, 255, 255, 0, 0, /* bottom: blue, white, pad */
		0, 0, 255, 0, 255, 0, 0, 0      /* top: red, green, pad */
	};
	static const char ppm[] = "P6\n# c\n2 1\n255\n\xff\x00\x00\x00\x00\xff";
	cgtp_module *mod = NULL;
	const cgtp_pictures_iface *p;
	cgtp_picture pic;
	char why[128];

	memcpy(bmp + 54, rows, sizeof rows);
	CHECK(cgtp_loader_open(loader, "pictures", CGTP_MODULE_PICTURES, CGTP_PICTURES_IFACE_VERSION,
	                       &mod) == CGTP_OK);
	if (!mod)
		return;
	p = cgtp_module_iface(mod);
	CHECK(p->decode(bmp, sizeof bmp, &pic, why, sizeof why) == CGTP_OK);
	CHECK(pic.width == 2 && pic.height == 2 && pic.rgba);
	CHECK(pic.rgba && memcmp(pic.rgba, "\xff\x00\x00\xff\x00\xff\x00\xff", 8) == 0);
	CHECK(pic.rgba && memcmp(pic.rgba + 8, "\x00\x00\xff\xff\xff\xff\xff\xff", 8) == 0);
	p->release(&pic);
	CHECK(p->decode(bmp, 60, &pic, why, sizeof why) != CGTP_OK && !pic.rgba);
	bmp[19] = 0x7F; /* width 32514 */
	CHECK(p->decode(bmp, sizeof bmp, &pic, why, sizeof why) != CGTP_OK && strstr(why, "large"));
	CHECK(p->decode((const unsigned char *)ppm, sizeof ppm - 1, &pic, why, sizeof why) == CGTP_OK);
	CHECK(pic.width == 2 && pic.rgba && pic.rgba[0] == 255 && pic.rgba[6] == 255);
	p->release(&pic);
	CHECK(p->decode((const unsigned char *)"GIF89a....", 10, &pic, why, sizeof why) != CGTP_OK);
#ifdef CGTP_HAVE_PNG
	{
		png_image img;
		unsigned char rgba[8] = { 1, 2, 3, 255, 9, 8, 7, 128 };
		png_alloc_size_t size = 0;
		unsigned char *png;

		memset(&img, 0, sizeof img);
		img.version = PNG_IMAGE_VERSION;
		img.width = 2;
		img.height = 1;
		img.format = PNG_FORMAT_RGBA;
		CHECK(png_image_write_get_memory_size(img, size, 0, rgba, 0, NULL));
		png = malloc(size);
		CHECK(png && png_image_write_to_memory(&img, png, &size, 0, rgba, 0, NULL));
		CHECK(strstr(p->formats, "PNG") != NULL);
		CHECK(png && p->decode(png, size, &pic, why, sizeof why) == CGTP_OK);
		CHECK(pic.rgba && memcmp(pic.rgba, rgba, 8) == 0);
		p->release(&pic);
		CHECK(png && p->decode(png, size / 2, &pic, why, sizeof why) != CGTP_OK);
		free(png);
	}
#endif
}

int main(int argc, char **argv)
{
	cgtp_loader *loader = NULL;

	test_learning();
	CHECK(cgtp_loader_new(NULL, &loader) == CGTP_OK);
	if (loader) {
		if (argc > 1)
			test_gpio(loader, argv[1]);
		if (argc > 1)
			test_gpio_plugins(loader, argv[1]);
		if (argc > 1)
			test_console(loader);
		if (argc > 1)
			test_git(loader);
		test_pictures(loader);
		cgtp_loader_free(loader);
	}
	return failures ? 1 : 0;
}
