/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include <stdio.h>
#include <string.h>

#include "depgraph.h"

static int failures;

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
			failures++; \
		} \
	} while (0)

int main(void)
{
	cgtp_depgraph *g = NULL;
	size_t test, build, setup, lint, other;
	size_t order[CGTP_DEPGRAPH_MAX];
	size_t n = 0;
	cgtp_vertex_set cycle = 0;

	CHECK(cgtp_depgraph_new(&g) == CGTP_OK);
	if (!g)
		return 1;
	/* Inserted against the order, so linearization has work to do. */
	CHECK(cgtp_depgraph_vertex(g, "test", &test) == CGTP_OK);
	CHECK(cgtp_depgraph_vertex(g, "build", &build) == CGTP_OK);
	CHECK(cgtp_depgraph_vertex(g, "setup", &setup) == CGTP_OK);
	CHECK(cgtp_depgraph_vertex(g, "lint", &lint) == CGTP_OK);
	CHECK(cgtp_depgraph_vertex(g, "test", &other) == CGTP_OK && other == test);
	CHECK(cgtp_depgraph_order_of(g) == 4);
	CHECK(cgtp_depgraph_edge(g, build, test) == CGTP_OK);
	CHECK(cgtp_depgraph_edge(g, setup, build) == CGTP_OK);
	CHECK(cgtp_depgraph_edge(g, setup, setup) == CGTP_ERR_INVALID);
	CHECK(cgtp_depgraph_edge(g, setup, 9) == CGTP_ERR_INVALID);
	CHECK(cgtp_depgraph_acyclic(g, NULL));

	CHECK(cgtp_depgraph_linearize(g, order) == CGTP_OK);
	CHECK(order[0] == setup && order[1] == build && order[2] == test && order[3] == lint);
	CHECK(cgtp_depgraph_ancestors(g, test) == (cgtp_vertex(build) | cgtp_vertex(setup)));
	CHECK(cgtp_depgraph_schedule(g, test, 0, order, &n) == CGTP_OK && n == 2 &&
	      order[0] == setup && order[1] == build);
	CHECK(cgtp_depgraph_schedule(g, test, cgtp_vertex(build), order, &n) == CGTP_OK && n == 1 &&
	      order[0] == setup);
	CHECK(cgtp_depgraph_schedule(g, setup, 0, order, &n) == CGTP_OK && n == 0);

	CHECK(cgtp_depgraph_edge(g, test, setup) == CGTP_OK);
	CHECK(!cgtp_depgraph_acyclic(g, &cycle));
	CHECK(cycle == (cgtp_vertex(test) | cgtp_vertex(build) | cgtp_vertex(setup)));
	CHECK(cgtp_depgraph_linearize(g, order) == CGTP_ERR_INVALID);
	CHECK(cgtp_depgraph_schedule(g, test, 0, order, &n) == CGTP_ERR_INVALID);
	cgtp_depgraph_free(g);

	if (failures)
		return 1;
	printf("dependency graph tests passed\n");
	return 0;
}
