/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "depgraph.h"

#include <stdlib.h>
#include <string.h>

_Static_assert(CGTP_DEPGRAPH_MAX <= 8 * sizeof(cgtp_vertex_set),
               "a vertex set needs one bit per vertex");

/* Invariant: v is in succ[u] iff u is in pred[v] iff (u, v) is in E, and no
 * set contains a vertex with index >= n. */
struct cgtp_depgraph {
	size_t n;
	char name[CGTP_DEPGRAPH_MAX][CGTP_DEPGRAPH_NAME_MAX];
	cgtp_vertex_set succ[CGTP_DEPGRAPH_MAX];
	cgtp_vertex_set pred[CGTP_DEPGRAPH_MAX];
};

cgtp_err cgtp_depgraph_new(cgtp_depgraph **out)
{
	if (!out)
		return CGTP_ERR_INVALID;
	*out = calloc(1, sizeof **out);
	return *out ? CGTP_OK : CGTP_ERR_NOMEM;
}

void cgtp_depgraph_free(cgtp_depgraph *graph)
{
	free(graph);
}

int cgtp_depgraph_find(const cgtp_depgraph *graph, const char *name, size_t *out)
{
	for (size_t v = 0; graph && name && v < graph->n; v++) {
		if (strcmp(graph->name[v], name) == 0) {
			if (out)
				*out = v;
			return 1;
		}
	}
	return 0;
}

cgtp_err cgtp_depgraph_vertex(cgtp_depgraph *graph, const char *name, size_t *out)
{
	if (!graph || !name || !*name || strlen(name) >= CGTP_DEPGRAPH_NAME_MAX)
		return CGTP_ERR_INVALID;
	if (cgtp_depgraph_find(graph, name, out))
		return CGTP_OK;
	if (graph->n == CGTP_DEPGRAPH_MAX)
		return CGTP_ERR_BUSY;
	strcpy(graph->name[graph->n], name);
	if (out)
		*out = graph->n;
	graph->n++;
	return CGTP_OK;
}

size_t cgtp_depgraph_order_of(const cgtp_depgraph *graph)
{
	return graph ? graph->n : 0;
}

const char *cgtp_depgraph_name(const cgtp_depgraph *graph, size_t v)
{
	return graph && v < graph->n ? graph->name[v] : NULL;
}

cgtp_err cgtp_depgraph_edge(cgtp_depgraph *graph, size_t before, size_t after)
{
	if (!graph || before >= graph->n || after >= graph->n || before == after)
		return CGTP_ERR_INVALID;
	graph->succ[before] |= cgtp_vertex(after);
	graph->pred[after] |= cgtp_vertex(before);
	return CGTP_OK;
}

/* State of Tarjan's depth first search; recursion depth is bounded by |V|. */
struct tarjan {
	const cgtp_depgraph *graph;
	size_t clock;
	size_t index[CGTP_DEPGRAPH_MAX]; /* discovery time + 1, 0: unvisited */
	size_t low[CGTP_DEPGRAPH_MAX];
	size_t stack[CGTP_DEPGRAPH_MAX];
	size_t depth;
	cgtp_vertex_set on_stack;
	cgtp_vertex_set cycle;
};

static void connect(struct tarjan *t, size_t v)
{
	t->index[v] = t->low[v] = ++t->clock;
	t->stack[t->depth++] = v;
	t->on_stack |= cgtp_vertex(v);

	for (size_t w = 0; w < t->graph->n; w++) {
		if (!(t->graph->succ[v] & cgtp_vertex(w)))
			continue;
		if (!t->index[w]) {
			connect(t, w);
			if (t->low[w] < t->low[v])
				t->low[v] = t->low[w];
		} else if ((t->on_stack & cgtp_vertex(w)) && t->index[w] < t->low[v]) {
			t->low[v] = t->index[w];
		}
	}

	/* v is the root of its component. */
	if (t->low[v] == t->index[v]) {
		cgtp_vertex_set component = 0;
		size_t size = 0;
		size_t w;

		do {
			w = t->stack[--t->depth];
			t->on_stack &= ~cgtp_vertex(w);
			component |= cgtp_vertex(w);
			size++;
		} while (w != v);
		if (size > 1 && !t->cycle)
			t->cycle = component;
	}
}

int cgtp_depgraph_acyclic(const cgtp_depgraph *graph, cgtp_vertex_set *cycle)
{
	struct tarjan t = { .graph = graph };

	for (size_t v = 0; graph && v < graph->n; v++) {
		if (!t.index[v])
			connect(&t, v);
	}
	if (cycle)
		*cycle = t.cycle;
	return t.cycle == 0;
}

cgtp_err cgtp_depgraph_linearize(const cgtp_depgraph *graph, size_t *order)
{
	cgtp_vertex_set done = 0;

	if (!graph || !order)
		return CGTP_ERR_INVALID;
	/* A vertex is a source of the remaining subgraph iff all its
	 * predecessors are done; an acyclic nonempty graph always has one. */
	for (size_t k = 0; k < graph->n; k++) {
		size_t v = 0;

		while (v < graph->n && ((done & cgtp_vertex(v)) || (graph->pred[v] & ~done)))
			v++;
		if (v == graph->n)
			return CGTP_ERR_INVALID;
		order[k] = v;
		done |= cgtp_vertex(v);
	}
	return CGTP_OK;
}

cgtp_vertex_set cgtp_depgraph_ancestors(const cgtp_depgraph *graph, size_t v)
{
	cgtp_vertex_set seen = 0;
	cgtp_vertex_set frontier;

	if (!graph || v >= graph->n)
		return 0;
	/* Fixed point of the predecessor map. */
	frontier = graph->pred[v];
	while (frontier) {
		cgtp_vertex_set next = 0;

		seen |= frontier;
		for (size_t u = 0; u < graph->n; u++) {
			if (frontier & cgtp_vertex(u))
				next |= graph->pred[u];
		}
		frontier = next & ~seen;
	}
	return seen & ~cgtp_vertex(v);
}

cgtp_err cgtp_depgraph_schedule(const cgtp_depgraph *graph, size_t v, cgtp_vertex_set satisfied,
                                size_t *plan, size_t *count)
{
	size_t order[CGTP_DEPGRAPH_MAX];
	cgtp_vertex_set wanted;

	if (!graph || v >= graph->n || !plan || !count)
		return CGTP_ERR_INVALID;
	cgtp_err err = cgtp_depgraph_linearize(graph, order);

	if (err != CGTP_OK)
		return err;
	wanted = cgtp_depgraph_ancestors(graph, v) & ~satisfied;
	*count = 0;
	for (size_t k = 0; k < graph->n; k++) {
		if (wanted & cgtp_vertex(order[k]))
			plan[(*count)++] = order[k];
	}
	return CGTP_OK;
}
