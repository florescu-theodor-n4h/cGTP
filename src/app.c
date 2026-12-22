/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "app.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "build_config.h"
#include "tui.h"

static int app_run(cgtp_loader *loader, int argc, char **argv)
{
	cgtp_module *tui_mod = NULL;
	const cgtp_tui_iface *ui;
	cgtp_tui *tui = NULL;
	cgtp_tui_options options = { "dark", 1 };
	cgtp_ui_event ev;
	cgtp_err err;
	int running = 1;

	(void)argc;
	(void)argv;

	err = cgtp_loader_open(loader, "tui", CGTP_MODULE_TUI, CGTP_TUI_IFACE_VERSION, &tui_mod);
	if (err != CGTP_OK) {
		fprintf(stderr, "cgtp: %s\n", cgtp_loader_last_error(loader));
		return 1;
	}
	ui = cgtp_module_iface(tui_mod);
	err = ui->open(&options, &tui);
	if (err != CGTP_OK) {
		fprintf(stderr, "cgtp: cannot start the terminal UI: %s\n", cgtp_strerror(err));
		return 1;
	}
	ui->set_status(tui, "cgtp " CGTP_VERSION);

	while (running) {
		if (!ui->poll(tui, 50, &ev))
			continue;
		switch (ev.type) {
		case CGTP_UI_EV_SUBMIT:
			ui->add_message(tui, CGTP_UI_USER, ev.text, strlen(ev.text), time(NULL));
			ui->add_message(tui, CGTP_UI_ASSISTANT, ev.text, strlen(ev.text), time(NULL));
			break;
		case CGTP_UI_EV_QUIT:
			running = 0;
			break;
		default:
			break;
		}
	}
	ui->close(tui);
	return 0;
}

static const cgtp_app_iface app_iface = { app_run };

static const cgtp_module_info app_info = {
	CGTP_MODULE_ABI_VERSION,
	CGTP_MODULE_APP,
	"app",
	CGTP_APP_IFACE_VERSION,
	NULL,
	NULL,
	&app_iface
};

CGTP_MODULE_ENTRY(&app_info)
