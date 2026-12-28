/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Unified diffs of two texts, so a change is reviewed as a change. The
 * output is the usual format that patch(1) and git apply understand.
 */
#ifndef CGTP_DIFF_H
#define CGTP_DIFF_H

#include <stddef.h>

#include "common.h"
#include "json.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Appends the diff from `before` to `after` with three lines of context.
 * `before` may be NULL for a new file. Nothing is appended when the texts
 * are equal.
 */
CGTP_API cgtp_err cgtp_diff_unified(const char *name, const char *before, size_t before_len,
                                    const char *after, size_t after_len, cgtp_buf *out);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_DIFF_H */
