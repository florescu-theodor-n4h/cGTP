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
		test_pictures(loader);
		cgtp_loader_free(loader);
	}
	return failures ? 1 : 0;
}
