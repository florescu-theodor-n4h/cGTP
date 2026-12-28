/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Optional translations of user interface texts. Catalogs are a subset of
 * gettext .po files (msgid / msgstr pairs with C escapes). A translation is
 * only accepted when its printf conversions match those of the original,
 * so a broken or hostile catalog cannot crash the program.
 *
 * Load once on the UI thread before other threads start; lookups are then
 * read-only. Without a catalog cgtp_tr() returns its argument.
 */
#ifndef CGTP_I18N_H
#define CGTP_I18N_H

#include <stddef.h>

#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Replaces the active catalog. `*rejected` counts unsafe entries. */
CGTP_API cgtp_err cgtp_i18n_load(const char *path, size_t *rejected);

/*
 * Loads "<lang>.po" from $CGTP_LOCALE_DIR or the installed locale
 * directory. "en" unloads; "auto" uses LC_ALL, LC_MESSAGES or LANG.
 */
CGTP_API cgtp_err cgtp_i18n_set_language(const char *lang, size_t *rejected);
CGTP_API void cgtp_i18n_unload(void);

CGTP_API const char *cgtp_tr(const char *msgid);

/* Non-zero when both strings contain the same printf conversions. */
CGTP_API int cgtp_i18n_same_formats(const char *a, const char *b);

#define T(s) cgtp_tr(s)

#ifdef __cplusplus
}
#endif

#endif /* CGTP_I18N_H */
