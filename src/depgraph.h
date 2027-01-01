/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Finite directed dependency graphs (C11).
 *
 * A graph G = (V, E) has |V| <= CGTP_DEPGRAPH_MAX named vertices. An edge
 * (u, v) in E reads "u precedes v": v may be performed only after u. A set
 * of vertices is represented by its characteristic bit vector
 * (cgtp_vertex_set), so union, difference and membership are O(1).
 *
 * The relation is a strict partial order exactly when G is acyclic. A
 * directed cycle exists iff some strongly connected component has more than
 * one vertex (self loops are rejected on insertion), which Tarjan's
 * algorithm decides in O(|V| + |E|). For an acyclic G, Kahn's algorithm
 * yields a linear extension; ties are broken by the least vertex index, so
 * the extension is unique and reproducible.
 *
 * The prerequisites of v are its ancestors, the transitive closure of the
 * converse relation restricted to v. Listing those not yet satisfied in the
 * order of a linear extension gives a valid schedule.
 *
 * Failure atomicity: an operation that fails leaves the graph unchanged.
 */
#ifndef CGTP_DEPGRAPH_H
#define CGTP_DEPGRAPH_H

#include <stddef.h>
#include <stdint.h>

#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CGTP_DEPGRAPH_MAX 64
#define CGTP_DEPGRAPH_NAME_MAX 128

typedef uint64_t cgtp_vertex_set;

typedef struct cgtp_depgraph cgtp_depgraph;

static inline cgtp_vertex_set cgtp_vertex(size_t v)
{
	return v < CGTP_DEPGRAPH_MAX ? (cgtp_vertex_set)1 << v : 0;
}

CGTP_API cgtp_err cgtp_depgraph_new(cgtp_depgraph **out);
CGTP_API void cgtp_depgraph_free(cgtp_depgraph *graph);

/*
 * Inserts the vertex `name`, or finds it if present, and stores its index.
 * CGTP_ERR_BUSY when V is full, CGTP_ERR_INVALID for an empty or overlong
 * name.
 */
CGTP_API cgtp_err cgtp_depgraph_vertex(cgtp_depgraph *graph, const char *name, size_t *out);

/* Non-zero and `*out` set when `name` is a vertex. */
CGTP_API int cgtp_depgraph_find(const cgtp_depgraph *graph, const char *name, size_t *out);

CGTP_API size_t cgtp_depgraph_order_of(const cgtp_depgraph *graph); /* |V| */
/* NULL when v is not a vertex. */
CGTP_API const char *cgtp_depgraph_name(const cgtp_depgraph *graph, size_t v);

/*
 * Adds (before, after) to E. CGTP_ERR_INVALID for a self loop or an unknown
 * vertex. Longer cycles are permitted here and found by
 * cgtp_depgraph_acyclic(), so that edges may arrive in any order.
 */
CGTP_API cgtp_err cgtp_depgraph_edge(cgtp_depgraph *graph, size_t before, size_t after);

/*
 * Returns non-zero iff G is acyclic. Otherwise `*cycle` (may be NULL)
 * receives the vertex set of one nontrivial strongly connected component.
 */
CGTP_API int cgtp_depgraph_acyclic(const cgtp_depgraph *graph, cgtp_vertex_set *cycle);

/*
 * Writes a linear extension of G into `order`, which holds at least |V|
 * entries. CGTP_ERR_INVALID when G has a cycle.
 */
CGTP_API cgtp_err cgtp_depgraph_linearize(const cgtp_depgraph *graph, size_t *order);

/* The strict ancestors of v. */
CGTP_API cgtp_vertex_set cgtp_depgraph_ancestors(const cgtp_depgraph *graph, size_t v);

/*
 * The ancestors of v outside `satisfied`, in schedule order, into `plan`
 * (at least |V| entries); `*count` is their number. An ancestor reached only
 * through satisfied vertices is still listed, since satisfaction of a vertex
 * is a claim about that vertex alone. CGTP_ERR_INVALID on a cycle or an
 * unknown vertex.
 */
CGTP_API cgtp_err cgtp_depgraph_schedule(const cgtp_depgraph *graph, size_t v,
                                         cgtp_vertex_set satisfied, size_t *plan, size_t *count);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_DEPGRAPH_H */
