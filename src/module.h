/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Runtime module loader and stable module ABI.
 *
 * Ownership rules
 *  - The loader owns every cgtp_module it hands out. Modules are shut down
 *    and unloaded in reverse load order by cgtp_loader_free().
 *  - A module's `iface` pointer is valid until the module is closed.
 *  - init() is called exactly once after the ABI check succeeds; shutdown()
 *    is called exactly once, and only if init() succeeded.
 *  - Modules never call back into the loader after shutdown().
 */
#ifndef CGTP_MODULE_H
#define CGTP_MODULE_H

#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CGTP_MODULE_ABI_VERSION 1u
#define CGTP_MODULE_ENTRY_SYMBOL "cgtp_module_entry"

typedef enum cgtp_module_kind {
	CGTP_MODULE_APP = 1,
	CGTP_MODULE_TUI = 2,
	CGTP_MODULE_PROVIDER = 3,
	CGTP_MODULE_CLIPBOARD = 4,
	CGTP_MODULE_TOOLS = 5,
	CGTP_MODULE_PICTURES = 6
} cgtp_module_kind;

typedef struct cgtp_loader cgtp_loader;
typedef struct cgtp_module cgtp_module;

/* Descriptor exported by every loadable module through cgtp_module_entry(). */
typedef struct cgtp_module_info {
	uint32_t abi_version;   /* must equal CGTP_MODULE_ABI_VERSION */
	cgtp_module_kind kind;
	const char *name;       /* e.g. "app", "tui", "provider_anthropic" */
	uint32_t iface_version; /* version of the kind-specific interface */
	cgtp_err (*init)(cgtp_loader *host);
	void (*shutdown)(void);
	const void *iface;      /* kind-specific vtable */
} cgtp_module_info;

typedef const cgtp_module_info *(*cgtp_module_entry_fn)(void);

/* Declares the mandatory entry point inside a module. */
#define CGTP_MODULE_ENTRY(info_ptr) \
	CGTP_API const cgtp_module_info *cgtp_module_entry(void); \
	const cgtp_module_info *cgtp_module_entry(void) { return (info_ptr); }

/*
 * Creates a loader. `argv0` is used to locate the installation relative to
 * the executable and may be NULL. Module search order:
 *   $CGTP_MODULE_PATH, <exe>/../<libdir>/cgtp, build tree directories
 *   next to the executable, and the compiled-in install directory.
 */
CGTP_API cgtp_err cgtp_loader_new(const char *argv0, cgtp_loader **out);

/* Shuts down and unloads every module, then releases the loader. */
CGTP_API void cgtp_loader_free(cgtp_loader *loader);

/* Colon separated (semicolon on Windows) search path in use. */
CGTP_API const char *cgtp_loader_search_path(const cgtp_loader *loader);

/* Last human readable loader error, never NULL. */
CGTP_API const char *cgtp_loader_last_error(const cgtp_loader *loader);

/*
 * Loads module `name` (file "cgtp_<name>"), validates ABI, kind and
 * interface version, then runs its init(). Opening a module twice returns
 * the already loaded instance.
 */
CGTP_API cgtp_err cgtp_loader_open(cgtp_loader *loader, const char *name,
                                   cgtp_module_kind kind,
                                   uint32_t iface_version,
                                   cgtp_module **out);

/* Shuts down and unloads one module early. */
CGTP_API void cgtp_loader_close(cgtp_loader *loader, cgtp_module *module);

CGTP_API const void *cgtp_module_iface(const cgtp_module *module);
CGTP_API const cgtp_module_info *cgtp_module_get_info(const cgtp_module *module);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_MODULE_H */
