/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Application module: the chat controller. It is the only module the
 * executable loads directly; it in turn loads the TUI and the provider.
 */
#ifndef CGTP_APP_H
#define CGTP_APP_H

#include "module.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CGTP_APP_IFACE_VERSION 1u

typedef struct cgtp_app_iface {
	/* Runs the application until the user quits. Returns a process exit code. */
	int (*run)(cgtp_loader *loader, int argc, char **argv);
} cgtp_app_iface;

#ifdef __cplusplus
}
#endif

#endif /* CGTP_APP_H */
