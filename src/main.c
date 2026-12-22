/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Thin bootstrap: creates the module loader, loads the application module
 * at runtime and hands control to it.
 */
#include <stdio.h>

#include "app.h"
#include "module.h"

int main(int argc, char **argv)
{
	cgtp_loader *loader = NULL;
	cgtp_module *app = NULL;
	const cgtp_app_iface *iface;
	cgtp_err err;
	int rc;

	err = cgtp_loader_new(argc > 0 ? argv[0] : NULL, &loader);
	if (err != CGTP_OK) {
		fprintf(stderr, "cgtp: cannot start module loader: %s\n", cgtp_strerror(err));
		return 1;
	}

	err = cgtp_loader_open(loader, "app", CGTP_MODULE_APP, CGTP_APP_IFACE_VERSION, &app);
	if (err != CGTP_OK) {
		fprintf(stderr, "cgtp: %s\n  search path: %s\n",
		        cgtp_loader_last_error(loader), cgtp_loader_search_path(loader));
		cgtp_loader_free(loader);
		return 1;
	}

	iface = cgtp_module_iface(app);
	rc = iface->run(loader, argc, argv);

	cgtp_loader_free(loader);
	return rc;
}
