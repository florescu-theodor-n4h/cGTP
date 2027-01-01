/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * A small search pattern language meant to be typed without thinking. Plain
 * text finds itself; a few symbols do the rest:
 *
 *   *  anything on the same line      ?  any one character
 *   #  a number                       @  a word
 *   |  either side                    ^  start of line, $  end of line
 *   \  the next symbol taken literally
 *
 * A pattern written in lower case ignores case. No input is a syntax error.
 * Matching never crosses a line and takes time linear in pattern and text.
 */
#ifndef CGTP_MATCH_H
#define CGTP_MATCH_H

#include <stddef.h>

#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CGTP_MATCH_HELP "* any  ? one  # number  @ word  | or  ^ start  $ end  \\ literal"

typedef struct cgtp_match cgtp_match;

/* CGTP_ERR_INVALID for an empty or overlong pattern. */
CGTP_API cgtp_err cgtp_match_new(const char *pattern, cgtp_match **out);
CGTP_API void cgtp_match_free(cgtp_match *match);

/*
 * Finds the leftmost match at or after `from`. Returns non-zero and sets the
 * byte range [*start, *end); matches are never empty.
 */
CGTP_API int cgtp_match_find(const cgtp_match *match, const char *text, size_t len, size_t from,
                             size_t *start, size_t *end);
/* Number of non-overlapping matches. */
CGTP_API size_t cgtp_match_count(const cgtp_match *match, const char *text, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_MATCH_H */
