/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Cost arithmetic and spending limits. Prices are never built in: they come
 * from "price.<model>=INPUT:OUTPUT[:CACHE_READ:CACHE_WRITE]" settings, in
 * currency units per million tokens. A model without a price has no cost,
 * only token counts.
 */
#ifndef CGTP_USAGE_H
#define CGTP_USAGE_H

#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct cgtp_tokens {
	long input, output, cache_read, cache_write;
} cgtp_tokens;

typedef struct cgtp_price {
	double input, output, cache_read, cache_write;
} cgtp_price;

/* Zero means "no limit" everywhere except warn_percent. */
typedef struct cgtp_budget {
	double request, conversation, day;
	int warn_percent;
	int tool_rounds; /* per reply */
	int seconds;     /* per reply */
} cgtp_budget;

typedef enum cgtp_budget_state {
	CGTP_BUDGET_OK = 0,
	CGTP_BUDGET_WARN,
	CGTP_BUDGET_STOP
} cgtp_budget_state;

CGTP_API cgtp_err cgtp_price_parse(const char *value, cgtp_price *out);
CGTP_API double cgtp_price_cost(const cgtp_price *price, const cgtp_tokens *tokens);

CGTP_API void cgtp_budget_defaults(cgtp_budget *budget);
/* Applies one "budget.<key>" setting; `key` without the prefix. */
CGTP_API cgtp_err cgtp_budget_set(cgtp_budget *budget, const char *key, const char *value);
/* Keeps the stricter limit of the two, so a local setting cannot loosen. */
CGTP_API void cgtp_budget_tighten(cgtp_budget *budget, const cgtp_budget *other);
/* `which` receives "request", "conversation" or "day" (or NULL). */
CGTP_API cgtp_budget_state cgtp_budget_check(const cgtp_budget *budget, double request,
                                             double conversation, double day,
                                             const char **which);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_USAGE_H */
