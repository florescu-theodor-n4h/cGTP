/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "app.h"

#include <stdio.h>

#include "build_config.h"

static int app_run(cgtp_loader *loader, int argc, char **argv)
{
	(void)argc;
	(void)argv;
	printf("cgtp %s\nmodule search path: %s\n", CGTP_VERSION,
	       cgtp_loader_search_path(loader));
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
