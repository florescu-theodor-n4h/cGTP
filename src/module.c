/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "module.h"

#include <ltdl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "build_config.h"

#if defined(_WIN32)
#define PATH_LIST_SEP ';'
#else
#define PATH_LIST_SEP ':'
#endif

struct cgtp_module {
	lt_dlhandle handle;
	const cgtp_module_info *info;
	int initialized;
	struct cgtp_module *next; /* most recently opened first */
};

struct cgtp_loader {
	char *search_path;
	char error[512];
	cgtp_module *modules;
};

const char *cgtp_strerror(cgtp_err err)
{
	switch (err) {
	case CGTP_OK: return "success";
	case CGTP_ERR_NOMEM: return "out of memory";
	case CGTP_ERR_INVALID: return "invalid argument or state";
	case CGTP_ERR_IO: return "I/O error";
	case CGTP_ERR_PARSE: return "malformed input";
	case CGTP_ERR_NOT_FOUND: return "not found";
	case CGTP_ERR_MODULE: return "module could not be loaded";
	case CGTP_ERR_ABI: return "module interface version mismatch";
	case CGTP_ERR_STORAGE: return "storage error";
	case CGTP_ERR_NETWORK: return "network error";
	case CGTP_ERR_HTTP: return "HTTP error";
	case CGTP_ERR_AUTH: return "authentication error";
	case CGTP_ERR_RATE_LIMIT: return "rate limited";
	case CGTP_ERR_PROTOCOL: return "malformed provider response";
	case CGTP_ERR_CANCELLED: return "cancelled";
	case CGTP_ERR_BUSY: return "a request is already in progress";
	case CGTP_ERR_UNSUPPORTED: return "unsupported";
	case CGTP_ERR_INTERNAL: return "internal error";
	}
	return "unknown error";
}

static void set_error(cgtp_loader *loader, const char *fmt, const char *a, const char *b)
{
	snprintf(loader->error, sizeof loader->error, fmt, a ? a : "", b ? b : "");
}

static int is_sep(char c)
{
	return c == '/' || c == '\\';
}

/* Writes the directory of the running executable into `out`; returns 0 on success. */
static int executable_dir(const char *argv0, char *out, size_t cap)
{
	size_t len;
	size_t i;

	if (!argv0 || !*argv0)
		return -1;

	len = strlen(argv0);
	for (i = len; i > 0; i--) {
		if (is_sep(argv0[i - 1])) {
			if (i > cap)
				return -1;
			memcpy(out, argv0, i - 1 ? i - 1 : 1);
			out[i - 1 ? i - 1 : 1] = '\0';
			return 0;
		}
	}

	/* Bare command name: look it up in PATH using plain stdio. */
	{
		const char *path = getenv("PATH");
		const char *p = path;

		while (p && *p) {
			const char *end = strchr(p, PATH_LIST_SEP);
			size_t dirlen = end ? (size_t)(end - p) : strlen(p);
			char candidate[1024];
			FILE *fp;

			if (dirlen == 0 || dirlen + len + 2 > sizeof candidate) {
				p = end ? end + 1 : NULL;
				continue;
			}
			memcpy(candidate, p, dirlen);
			candidate[dirlen] = '/';
			memcpy(candidate + dirlen + 1, argv0, len + 1);
			fp = fopen(candidate, "rb");
			if (fp) {
				fclose(fp);
				if (dirlen + 1 > cap)
					return -1;
				memcpy(out, p, dirlen);
				out[dirlen] = '\0';
				return 0;
			}
			p = end ? end + 1 : NULL;
		}
	}
	return -1;
}

static cgtp_err build_search_path(cgtp_loader *loader, const char *argv0)
{
	char exe_dir[1024];
	const char *env = getenv("CGTP_MODULE_PATH");
	size_t cap = 4096;
	char *buf = malloc(cap);
	size_t used = 0;

	if (!buf)
		return CGTP_ERR_NOMEM;
	buf[0] = '\0';

#define APPEND(...) \
	do { \
		int n_ = snprintf(buf + used, cap - used, __VA_ARGS__); \
		if (n_ < 0 || (size_t)n_ >= cap - used) { \
			free(buf); \
			return CGTP_ERR_INVALID; \
		} \
		used += (size_t)n_; \
	} while (0)

	if (env && *env)
		APPEND("%s%c", env, PATH_LIST_SEP);

	if (executable_dir(argv0, exe_dir, sizeof exe_dir) == 0) {
		APPEND("%s/../%s%c", exe_dir, CGTP_LIBDIR_REL, PATH_LIST_SEP);
		APPEND("%s%c", exe_dir, PATH_LIST_SEP);
		APPEND("%s/../tui%c", exe_dir, PATH_LIST_SEP);
		APPEND("%s/../providers/anthropic%c", exe_dir, PATH_LIST_SEP);
		APPEND("%s/../providers/openai%c", exe_dir, PATH_LIST_SEP);
		APPEND("%s/../modules%c", exe_dir, PATH_LIST_SEP);
		APPEND("%s/../modules/coreutils%c", exe_dir, PATH_LIST_SEP);
		APPEND("%s/../modules/remote%c", exe_dir, PATH_LIST_SEP);
		APPEND("%s/../modules/gdb%c", exe_dir, PATH_LIST_SEP);
		APPEND("%s/../modules/lsp%c", exe_dir, PATH_LIST_SEP);
		APPEND("%s/../modules/fetch%c", exe_dir, PATH_LIST_SEP);
	}
	APPEND("%s", CGTP_MODULE_DIR);
#undef APPEND

	loader->search_path = buf;
	return CGTP_OK;
}

cgtp_err cgtp_loader_new(const char *argv0, cgtp_loader **out)
{
	cgtp_loader *loader;
	cgtp_err err;

	if (!out)
		return CGTP_ERR_INVALID;
	*out = NULL;

	loader = calloc(1, sizeof *loader);
	if (!loader)
		return CGTP_ERR_NOMEM;

	err = build_search_path(loader, argv0);
	if (err != CGTP_OK) {
		free(loader);
		return err;
	}

	if (lt_dlinit() != 0) {
		free(loader->search_path);
		free(loader);
		return CGTP_ERR_MODULE;
	}
	if (lt_dlsetsearchpath(loader->search_path) != 0) {
		lt_dlexit();
		free(loader->search_path);
		free(loader);
		return CGTP_ERR_NOMEM;
	}

	*out = loader;
	return CGTP_OK;
}

static void module_release(cgtp_module *module)
{
	if (module->initialized && module->info->shutdown)
		module->info->shutdown();
	if (module->handle)
		lt_dlclose(module->handle);
	free(module);
}

void cgtp_loader_close(cgtp_loader *loader, cgtp_module *module)
{
	cgtp_module **link;

	if (!loader || !module)
		return;
	for (link = &loader->modules; *link; link = &(*link)->next) {
		if (*link == module) {
			*link = module->next;
			module_release(module);
			return;
		}
	}
}

void cgtp_loader_free(cgtp_loader *loader)
{
	if (!loader)
		return;
	while (loader->modules) {
		cgtp_module *module = loader->modules;

		loader->modules = module->next;
		module_release(module);
	}
	lt_dlexit();
	free(loader->search_path);
	free(loader);
}

const char *cgtp_loader_search_path(const cgtp_loader *loader)
{
	return loader && loader->search_path ? loader->search_path : "";
}

const char *cgtp_loader_last_error(const cgtp_loader *loader)
{
	return loader ? loader->error : "no loader";
}

cgtp_err cgtp_loader_open(cgtp_loader *loader, const char *name,
                          cgtp_module_kind kind, uint32_t iface_version,
                          cgtp_module **out)
{
	char file[256];
	cgtp_module *module;
	cgtp_module_entry_fn entry = NULL;
	void *symbol;
	cgtp_err err;

	if (!loader || !name || !*name || !out)
		return CGTP_ERR_INVALID;
	*out = NULL;

	for (module = loader->modules; module; module = module->next) {
		if (strcmp(module->info->name, name) == 0) {
			*out = module;
			return CGTP_OK;
		}
	}

	if (snprintf(file, sizeof file, "cgtp_%s", name) >= (int)sizeof file)
		return CGTP_ERR_INVALID;

	module = calloc(1, sizeof *module);
	if (!module)
		return CGTP_ERR_NOMEM;

	module->handle = lt_dlopenext(file);
	if (!module->handle) {
		set_error(loader, "cannot load module '%s': %s", name, lt_dlerror());
		free(module);
		return CGTP_ERR_MODULE;
	}

	symbol = lt_dlsym(module->handle, CGTP_MODULE_ENTRY_SYMBOL);
	if (!symbol) {
		set_error(loader, "module '%s' has no entry point (%s)", name, lt_dlerror());
		err = CGTP_ERR_MODULE;
		goto fail;
	}
	memcpy(&entry, &symbol, sizeof entry);
	module->info = entry();

	if (!module->info || module->info->abi_version != CGTP_MODULE_ABI_VERSION) {
		set_error(loader, "module '%s' was built for a different ABI version", name, NULL);
		err = CGTP_ERR_ABI;
		goto fail;
	}
	if (module->info->kind != kind || !module->info->name ||
	    strcmp(module->info->name, name) != 0 || !module->info->iface) {
		set_error(loader, "module '%s' has an invalid descriptor", name, NULL);
		err = CGTP_ERR_ABI;
		goto fail;
	}
	if (module->info->iface_version != iface_version) {
		set_error(loader, "module '%s' implements an unsupported interface version", name, NULL);
		err = CGTP_ERR_ABI;
		goto fail;
	}

	if (module->info->init) {
		err = module->info->init(loader);
		if (err != CGTP_OK) {
			set_error(loader, "module '%s' failed to initialize: %s", name, cgtp_strerror(err));
			goto fail;
		}
	}
	module->initialized = 1;

	module->next = loader->modules;
	loader->modules = module;
	*out = module;
	return CGTP_OK;

fail:
	module_release(module);
	return err;
}

const void *cgtp_module_iface(const cgtp_module *module)
{
	return module ? module->info->iface : NULL;
}

const cgtp_module_info *cgtp_module_get_info(const cgtp_module *module)
{
	return module ? module->info : NULL;
}
