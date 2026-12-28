/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "usage.h"

#include <stdlib.h>
#include <string.h>

#define MAX_AMOUNT 1e9

static int amount(const char *s, const char **end, double *out)
{
	char *stop;
	double v;

	if (*s < '0' || *s > '9')
		return -1;
	v = strtod(s, &stop);
	/* The comparison also rejects NaN. */
	if (stop == s || !(v >= 0 && v <= MAX_AMOUNT))
		return -1;
	*out = v;
	*end = stop;
	return 0;
}

cgtp_err cgtp_price_parse(const char *value, cgtp_price *out)
{
	double v[4];
	const char *s = value;
	int n = 0;

	if (!value || !out)
		return CGTP_ERR_INVALID;
	for (;;) {
		if (n == 4 || amount(s, &s, &v[n]) != 0)
			return CGTP_ERR_PARSE;
		n++;
		if (*s == '\0')
			break;
		if (*s++ != ':')
			return CGTP_ERR_PARSE;
	}
	if (n != 2 && n != 4)
		return CGTP_ERR_PARSE;
	out->input = v[0];
	out->output = v[1];
	/* The usual cache multipliers when none are given. */
	out->cache_read = n == 4 ? v[2] : v[0] * 0.1;
	out->cache_write = n == 4 ? v[3] : v[0] * 1.25;
	return CGTP_OK;
}

double cgtp_price_cost(const cgtp_price *price, const cgtp_tokens *t)
{
	return (price->input * (double)t->input + price->output * (double)t->output +
	        price->cache_read * (double)t->cache_read +
	        price->cache_write * (double)t->cache_write) / 1e6;
}

void cgtp_budget_defaults(cgtp_budget *budget)
{
	memset(budget, 0, sizeof *budget);
	budget->warn_percent = 80;
	budget->tool_rounds = 12;
}

cgtp_err cgtp_budget_set(cgtp_budget *budget, const char *key, const char *value)
{
	double v;
	double *money = NULL;
	int *number = NULL;
	const char *end;
	long limit = 0;

	if (!budget || !key || !value)
		return CGTP_ERR_INVALID;
	if (strcmp(key, "request") == 0)
		money = &budget->request;
	else if (strcmp(key, "conversation") == 0)
		money = &budget->conversation;
	else if (strcmp(key, "day") == 0)
		money = &budget->day;
	else if (strcmp(key, "warn_percent") == 0)
		number = &budget->warn_percent, limit = 100;
	else if (strcmp(key, "tool_rounds") == 0)
		number = &budget->tool_rounds, limit = 100;
	else if (strcmp(key, "seconds") == 0)
		number = &budget->seconds, limit = 86400;
	else
		return CGTP_ERR_NOT_FOUND;
	if (amount(value, &end, &v) != 0 || *end)
		return CGTP_ERR_PARSE;
	if (money) {
		*money = v;
		return CGTP_OK;
	}
	if (v > (double)limit || v != (double)(long)v)
		return CGTP_ERR_PARSE;
	*number = (int)v;
	return CGTP_OK;
}

static double stricter(double a, double b)
{
	if (a <= 0)
		return b;
	return b > 0 && b < a ? b : a;
}

void cgtp_budget_tighten(cgtp_budget *budget, const cgtp_budget *other)
{
	budget->request = stricter(budget->request, other->request);
	budget->conversation = stricter(budget->conversation, other->conversation);
	budget->day = stricter(budget->day, other->day);
	budget->seconds = (int)stricter(budget->seconds, other->seconds);
	budget->tool_rounds = (int)stricter(budget->tool_rounds, other->tool_rounds);
}

cgtp_budget_state cgtp_budget_check(const cgtp_budget *budget, double request,
                                    double conversation, double day, const char **which)
{
	const double limits[3] = { budget->request, budget->conversation, budget->day };
	const double spent[3] = { request, conversation, day };
	static const char *const names[3] = { "request", "conversation", "day" };
	cgtp_budget_state state = CGTP_BUDGET_OK;
	const char *name = NULL;
	int i;

	for (i = 0; i < 3; i++) {
		if (limits[i] <= 0)
			continue;
		if (spent[i] >= limits[i]) {
			state = CGTP_BUDGET_STOP;
			name = names[i];
			break;
		}
		if (state == CGTP_BUDGET_OK && budget->warn_percent > 0 &&
		    spent[i] >= limits[i] * budget->warn_percent / 100.0) {
			state = CGTP_BUDGET_WARN;
			name = names[i];
		}
	}
	if (which)
		*which = name;
	return state;
}
