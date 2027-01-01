/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Internal interface between the gpio module core and its plugins. A
 * plugin only checks a request against its settings and translates it into
 * a helper invocation; approval, arming, rate limiting and running the
 * helper are done by the core for all of them alike.
 */
#ifndef CGTP_GPIO_INTERNAL_H
#define CGTP_GPIO_INTERNAL_H

#include <stddef.h>
#include <time.h>

#include "json.h"
#include "sandbox.h"
#include "toolhost.h"

#if defined(__GNUC__) || defined(__clang__)
#define GPIO_PRINTF(f, a) __attribute__((format(printf, f, a)))
#else
#define GPIO_PRINTF(f, a)
#endif

#define GPIO_MAX_PINS 32
#define GPIO_MAX_NAMES 8
#define GPIO_NAME_LEN 24
#define GPIO_MAX_ARGS 12
#define GPIO_ARG_LEN (CGTP_SANDBOX_PATH_MAX + 32)
#define GPIO_RATE_CAP 600

struct pin_rule {
	int pin;
	long min, max;
};

struct bus_device {
	int bus;
	int address;
};

struct avr_board {
	char name[GPIO_NAME_LEN];
	char mcu[GPIO_NAME_LEN];
	char port[64];
	char baud[12];
	char programmer[GPIO_NAME_LEN];
};

struct gpio {
	cgtp_tool_host host; /* first member: the host pointer is the module state */
	char helper[CGTP_SANDBOX_PATH_MAX];
	int armed;
	int rate;
	time_t writes[GPIO_RATE_CAP];
	size_t nwrites;

	/* pins */
	int read_pins[GPIO_MAX_PINS];
	size_t nread;
	struct pin_rule write_pins[GPIO_MAX_PINS];
	size_t nwrite;
	struct pin_rule safe[GPIO_MAX_PINS];
	size_t nsafe;

	/* uart */
	char ports[GPIO_MAX_NAMES][GPIO_NAME_LEN];
	size_t nports;
	size_t serial_max;

	/* i2c and i3c */
	struct bus_device i2c[GPIO_MAX_PINS];
	size_t ni2c;
	struct bus_device i3c[GPIO_MAX_PINS];
	size_t ni3c;

	/* i2s and camera */
	char mics[GPIO_MAX_NAMES][GPIO_NAME_LEN];
	size_t nmics;
	char cameras[GPIO_MAX_NAMES][GPIO_NAME_LEN];
	size_t ncameras;
	char camera_formats[128];
	char capture_dir[CGTP_SANDBOX_PATH_MAX];
	unsigned captures;

	/* avr */
	char flasher[CGTP_SANDBOX_PATH_MAX];
	char firmware_dir[CGTP_SANDBOX_PATH_MAX];
	struct avr_board boards[GPIO_MAX_NAMES];
	size_t nboards;

	char desc[16][512];
	cgtp_tool_def defs[16];
	size_t ndefs;
};

/* What a checked request asks the core to do. */
struct gpio_request {
	const char *program;               /* NULL: the helper */
	char args[GPIO_MAX_ARGS][GPIO_ARG_LEN];
	size_t nargs;
	char *input;                       /* stdin for the program, malloc'd or NULL */
	int changes_world;                 /* approval, arming and the rate limit apply */
	int timeout_ms;
	size_t output_limit;
	char preview[3 * CGTP_SANDBOX_PATH_MAX]; /* shown for approval, never cut short */
	char produces[CGTP_SANDBOX_PATH_MAX + 80]; /* file the program must create, or "" */
	/* Set when an argument or the preview did not fit: the request is refused,
	 * because a shortened path could name a different file. */
	int overflow;
};

typedef struct gpio_plugin {
	const char *name;
	/* CGTP_ERR_NOT_FOUND when the key is not this plugin's. */
	cgtp_err (*setting)(struct gpio *g, const char *key, const char *value, char *why, size_t cap);
	/* Checks settings that depend on each other, after all were read. */
	int (*validate)(struct gpio *g, char *why, size_t cap);
	/* Appends tool definitions for what is configured. */
	void (*describe)(struct gpio *g);
	/* Returns 1 for a tool of this plugin; then 0 in `*ok` means refused
	 * with the reason in `why`. */
	int (*check)(struct gpio *g, const char *tool, const cgtp_json *in, struct gpio_request *req,
	             int *ok, char *why, size_t cap);
} gpio_plugin;

extern const gpio_plugin gpio_plugin_pins;
extern const gpio_plugin gpio_plugin_uart;
extern const gpio_plugin gpio_plugin_bus;
extern const gpio_plugin gpio_plugin_media;
extern const gpio_plugin gpio_plugin_avr;

/* Helpers shared by the plugins. */
int gpio_parse_long(const char *s, size_t n, long lo, long hi, long *out);
int gpio_get_int(const cgtp_json *in, const char *key, long lo, long hi, long *out);
/* Comma separated [a-z0-9_] names. */
int gpio_parse_names(const char *s, char (*names)[GPIO_NAME_LEN], size_t *count);
int gpio_has_name(char (*names)[GPIO_NAME_LEN], size_t count, const char *name);
void gpio_add_def(struct gpio *g, const char *name, const char *schema, const char *fmt, ...)
	GPIO_PRINTF(4, 5);
void gpio_arg(struct gpio_request *req, const char *fmt, ...) GPIO_PRINTF(2, 3);

#endif /* CGTP_GPIO_INTERNAL_H */
