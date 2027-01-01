/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "learn.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_ROWS 10000
#define MAX_COLS 32
#define MAX_EPISODES 5000
#define MAX_STEPS 1000
#define MAX_TOTAL_STEPS 500000
#define VI_MAX_ITER 10000

static int finite_number(const cgtp_json *node, double *out)
{
	double d = cgtp_json_number(node);

	if (cgtp_json_typeof(node) != CGTP_JSON_NUMBER || d - d != 0)
		return 0;
	*out = d;
	return 1;
}

static cgtp_err say(cgtp_buf *out, const char *fmt, double a, double b, double c)
{
	char line[160];

	snprintf(line, sizeof line, fmt, a, b, c);
	return cgtp_buf_append_str(out, line);
}

/* ------------------------------------------------------------------ */
/* Linear regression                                                  */
/* ------------------------------------------------------------------ */

/* Solves a (n x n, row major) w = b in place; -1 when singular. */
static int solve(double *a, double *b, size_t n)
{
	size_t col, row, k;

	for (col = 0; col < n; col++) {
		size_t pivot = col;

		for (row = col + 1; row < n; row++) {
			if (fabs(a[row * n + col]) > fabs(a[pivot * n + col]))
				pivot = row;
		}
		if (fabs(a[pivot * n + col]) < 1e-12)
			return -1;
		for (k = 0; pivot != col && k < n; k++) {
			double t = a[col * n + k];

			a[col * n + k] = a[pivot * n + k];
			a[pivot * n + k] = t;
		}
		if (pivot != col) {
			double t = b[col];

			b[col] = b[pivot];
			b[pivot] = t;
		}
		for (row = col + 1; row < n; row++) {
			double f = a[row * n + col] / a[col * n + col];

			for (k = col; k < n; k++)
				a[row * n + k] -= f * a[col * n + k];
			b[row] -= f * b[col];
		}
	}
	for (row = n; row-- > 0;) {
		double s = b[row];

		for (k = row + 1; k < n; k++)
			s -= a[row * n + k] * b[k];
		b[row] = s / a[row * n + row];
	}
	return 0;
}

cgtp_err cgtp_ml_linear_fit(const cgtp_json *in, cgtp_buf *out, int *is_error)
{
	const cgtp_json *x = cgtp_json_get(in, "x");
	const cgtp_json *y = cgtp_json_get(in, "y");
	const cgtp_json *icpt = cgtp_json_get(in, "intercept");
	size_t rows = cgtp_json_size(x);
	size_t feats = cgtp_json_size(cgtp_json_at(x, 0));
	int intercept = icpt ? cgtp_json_bool(icpt) : 1;
	size_t d = feats + (size_t)intercept;
	double ridge = 0;
	double *a = NULL, *b = NULL, *row = NULL;
	double sse = 0, sum = 0, sst = 0;
	size_t i, j, k;
	cgtp_err err = CGTP_OK;

	*is_error = 1;
	if (cgtp_json_get(in, "ridge") &&
	    (!finite_number(cgtp_json_get(in, "ridge"), &ridge) || ridge < 0))
		return cgtp_buf_append_str(out, "Refused: ridge must be a non-negative number");
	if (cgtp_json_typeof(x) != CGTP_JSON_ARRAY || rows == 0 || rows > MAX_ROWS ||
	    rows != cgtp_json_size(y) || feats == 0 || d > MAX_COLS)
		return cgtp_buf_append_str(out, "Refused: need 1..10000 rows of 1..31 numbers, one y per row");
	a = calloc(d * d, sizeof *a);
	b = calloc(d, sizeof *b);
	row = calloc(d, sizeof *row);
	if (!a || !b || !row) {
		err = CGTP_ERR_NOMEM;
		goto out;
	}
	for (i = 0; i < rows; i++) {
		const cgtp_json *xi = cgtp_json_at(x, i);
		double yi;

		if (cgtp_json_size(xi) != feats || !finite_number(cgtp_json_at(y, i), &yi)) {
			err = cgtp_buf_append_str(out, "Refused: rows must be equally long and numeric");
			goto out;
		}
		for (j = 0; j < feats; j++) {
			if (!finite_number(cgtp_json_at(xi, j), &row[j])) {
				err = cgtp_buf_append_str(out, "Refused: x must contain numbers only");
				goto out;
			}
		}
		if (intercept)
			row[feats] = 1;
		for (j = 0; j < d; j++) {
			for (k = 0; k < d; k++)
				a[j * d + k] += row[j] * row[k];
			b[j] += row[j] * yi;
		}
		sum += yi;
	}
	/* The intercept is not penalised. */
	for (j = 0; j < feats; j++)
		a[j * d + j] += ridge;
	if (solve(a, b, d) != 0) {
		err = cgtp_buf_append_str(out, "The features are collinear; add ridge > 0");
		goto out;
	}
	for (i = 0; i < rows; i++) {
		const cgtp_json *xi = cgtp_json_at(x, i);
		double yi = cgtp_json_number(cgtp_json_at(y, i));
		double pred = intercept ? b[feats] : 0;
		double mean = sum / (double)rows;

		for (j = 0; j < feats; j++)
			pred += b[j] * cgtp_json_number(cgtp_json_at(xi, j));
		sse += (yi - pred) * (yi - pred);
		sst += (yi - mean) * (yi - mean);
	}
	*is_error = 0;
	err = cgtp_buf_append_str(out, "weights:");
	for (j = 0; err == CGTP_OK && j < feats; j++)
		err = say(out, " %.10g", b[j], 0, 0);
	if (err == CGTP_OK)
		err = say(out, "\nintercept: %.10g\nrmse: %.6g\nr2: %.6g", intercept ? b[feats] : 0.0,
		          sqrt(sse / (double)rows), sst > 0 ? 1 - sse / sst : 1.0);
out:
	free(a);
	free(b);
	free(row);
	return err;
}

/* ------------------------------------------------------------------ */
/* Model parsing                                                      */
/* ------------------------------------------------------------------ */

struct trans {
	int s, a, s2, done;
	double p, r;
};

struct model {
	struct trans *t;
	size_t n;
	size_t *first; /* per (s, a): first transition, `n` when none */
	size_t *end;
	int start;
	int states, actions;
};

static int by_state_action(const void *x, const void *y)
{
	const struct trans *a = x;
	const struct trans *b = y;

	if (a->s != b->s)
		return a->s < b->s ? -1 : 1;
	if (a->a != b->a)
		return a->a < b->a ? -1 : 1;
	return 0;
}

static void model_free(struct model *m)
{
	free(m->t);
	free(m->first);
	free(m->end);
}

/* Returns NULL on success, else why the model was rejected. */
static const char *parse_model(const char *text, size_t len, struct model *m)
{
	size_t pos = 0;
	size_t cap = 0;
	size_t i;
	int line_no = 0;

	memset(m, 0, sizeof *m);
	m->start = -1;
	while (pos < len) {
		char line[256];
		size_t n = 0;
		struct trans t;
		char extra;

		while (pos < len && text[pos] != '\n') {
			if (n + 1 < sizeof line)
				line[n++] = text[pos];
			pos++;
		}
		pos++;
		line[n] = '\0';
		line_no++;
		if (n == 0 || line[0] == '#')
			continue;
		if (sscanf(line, "start %d %c", &m->start, &extra) == 1) {
			if (m->start < 0 || m->start >= CGTP_ML_MAX_STATES)
				return "start state out of range";
			continue;
		}
		if (sscanf(line, "T %d %d %lf %d %lf %d %c", &t.s, &t.a, &t.p, &t.s2, &t.r, &t.done,
		           &extra) != 6)
			return "expected 'start S' or 'T s a p s2 r done'";
		if (t.s < 0 || t.s >= CGTP_ML_MAX_STATES || t.s2 < 0 || t.s2 >= CGTP_ML_MAX_STATES ||
		    t.a < 0 || t.a >= CGTP_ML_MAX_ACTIONS || !(t.p > 0 && t.p <= 1) || t.r - t.r != 0 ||
		    fabs(t.r) > 1e6 || (t.done != 0 && t.done != 1))
			return "transition values out of range";
		if (m->n == CGTP_ML_MAX_TRANSITIONS)
			return "too many transitions (limit 100000)";
		if (m->n == cap) {
			size_t ncap = cap ? cap * 2 : 256;
			struct trans *nt = realloc(m->t, ncap * sizeof *nt);

			if (!nt)
				return "out of memory";
			m->t = nt;
			cap = ncap;
		}
		m->t[m->n++] = t;
		if (t.s + 1 > m->states)
			m->states = t.s + 1;
		if (t.s2 + 1 > m->states)
			m->states = t.s2 + 1;
		if (t.a + 1 > m->actions)
			m->actions = t.a + 1;
	}
	if (m->start < 0 || m->n == 0)
		return "the model needs a start line and at least one transition";
	if (m->start + 1 > m->states)
		m->states = m->start + 1;
	qsort(m->t, m->n, sizeof *m->t, by_state_action);
	m->first = malloc((size_t)m->states * (size_t)m->actions * sizeof *m->first);
	m->end = malloc((size_t)m->states * (size_t)m->actions * sizeof *m->end);
	if (!m->first || !m->end)
		return "out of memory";
	for (i = 0; i < (size_t)m->states * (size_t)m->actions; i++)
		m->first[i] = m->end[i] = m->n;
	for (i = 0; i < m->n;) {
		size_t k = (size_t)m->t[i].s * (size_t)m->actions + (size_t)m->t[i].a;
		size_t j = i;
		double total = 0;

		while (j < m->n && m->t[j].s == m->t[i].s && m->t[j].a == m->t[i].a)
			total += m->t[j++].p;
		if (fabs(total - 1) > 1e-3)
			return "probabilities of a state and action must sum to 1";
		m->first[k] = i;
		m->end[k] = j;
		i = j;
	}
	return NULL;
}

/* ------------------------------------------------------------------ */
/* Learning                                                           */
/* ------------------------------------------------------------------ */

struct params {
	long episodes, max_steps, seed;
	double alpha, gamma, epsilon;
};

static int param_int(const cgtp_json *in, const char *key, long def, long lo, long hi, long *out)
{
	const cgtp_json *n = cgtp_json_get(in, key);
	double d;

	*out = def;
	if (!n)
		return 1;
	if (!finite_number(n, &d) || d < (double)lo || d > (double)hi || d != floor(d))
		return 0;
	*out = (long)d;
	return 1;
}

static int param_rate(const cgtp_json *in, const char *key, double def, double *out)
{
	const cgtp_json *n = cgtp_json_get(in, key);

	*out = def;
	return !n || (finite_number(n, out) && *out >= 0 && *out <= 1);
}

static int read_params(const cgtp_json *in, struct params *p)
{
	return param_int(in, "episodes", 500, 1, MAX_EPISODES, &p->episodes) &&
	       param_int(in, "max_steps", 100, 1, MAX_STEPS, &p->max_steps) &&
	       param_int(in, "seed", 1, 0, 2147483647L, &p->seed) &&
	       param_rate(in, "alpha", 0.1, &p->alpha) && param_rate(in, "gamma", 0.95, &p->gamma) &&
	       param_rate(in, "epsilon", 0.1, &p->epsilon) &&
	       p->episodes * p->max_steps <= MAX_TOTAL_STEPS;
}

static unsigned long long next_random(unsigned long long *s)
{
	*s ^= *s << 13;
	*s ^= *s >> 7;
	*s ^= *s << 17;
	return *s;
}

static double uniform(unsigned long long *s)
{
	return (double)(next_random(s) >> 11) / 9007199254740992.0;
}

static int valid(const struct model *m, int s, int a)
{
	return m->first[(size_t)s * (size_t)m->actions + (size_t)a] != m->n;
}

/* Greedy among valid actions; -1 for a terminal state. */
static int greedy(const struct model *m, const double *q, int s)
{
	int best = -1;
	int a;

	for (a = 0; a < m->actions; a++) {
		if (valid(m, s, a) && (best < 0 || q[(size_t)s * (size_t)m->actions + (size_t)a] >
		                                   q[(size_t)s * (size_t)m->actions + (size_t)best]))
			best = a;
	}
	return best;
}

static double state_value(const struct model *m, const double *q, int s)
{
	int a = greedy(m, q, s);

	return a < 0 ? 0 : q[(size_t)s * (size_t)m->actions + (size_t)a];
}

static const struct trans *sample(const struct model *m, int s, int a, unsigned long long *rng)
{
	size_t k = (size_t)s * (size_t)m->actions + (size_t)a;
	double u = uniform(rng);
	size_t i;

	for (i = m->first[k]; i + 1 < m->end[k]; i++) {
		u -= m->t[i].p;
		if (u < 0)
			break;
	}
	return &m->t[i];
}

/* Q-values of the optimal policy, by value iteration. */
static void value_iteration(const struct model *m, double gamma, double *q)
{
	size_t sa = (size_t)m->states * (size_t)m->actions;
	int iter;

	memset(q, 0, sa * sizeof *q);
	for (iter = 0; iter < VI_MAX_ITER; iter++) {
		double delta = 0;
		int s, a;

		for (s = 0; s < m->states; s++) {
			for (a = 0; a < m->actions; a++) {
				size_t k = (size_t)s * (size_t)m->actions + (size_t)a;
				double v = 0;
				size_t i;

				if (!valid(m, s, a))
					continue;
				for (i = m->first[k]; i < m->end[k]; i++)
					v += m->t[i].p * (m->t[i].r + (m->t[i].done ? 0 :
					                  gamma * state_value(m, q, m->t[i].s2)));
				if (fabs(v - q[k]) > delta)
					delta = fabs(v - q[k]);
				q[k] = v;
			}
		}
		if (delta < 1e-9)
			break;
	}
}

cgtp_err cgtp_ml_q_learning(const char *text, size_t len, const cgtp_json *in, cgtp_buf *out,
                            int *is_error)
{
	struct model m;
	struct params p;
	const char *why;
	double *q = NULL;
	double *opt = NULL;
	double chunks[10] = { 0 };
	long chunk_n[10] = { 0 };
	unsigned long long rng;
	long episode;
	long agree = 0, decided = 0;
	size_t sa;
	int s;
	cgtp_err err = CGTP_OK;

	*is_error = 1;
	if (!read_params(in, &p))
		return cgtp_buf_append_str(out, "Refused: parameters out of range (episodes 1..5000, "
		                                "max_steps 1..1000, episodes*max_steps <= 500000, "
		                                "alpha, gamma, epsilon 0..1)");
	why = parse_model(text, len, &m);
	if (why) {
		model_free(&m);
		err = cgtp_buf_append_str(out, "Rejected model: ");
		return err == CGTP_OK ? cgtp_buf_append_str(out, why) : err;
	}
	sa = (size_t)m.states * (size_t)m.actions;
	q = calloc(sa, sizeof *q);
	opt = calloc(sa, sizeof *opt);
	if (!q || !opt) {
		err = CGTP_ERR_NOMEM;
		goto out;
	}
	rng = (unsigned long long)p.seed * 2654435761ULL + 88172645463325252ULL;
	for (episode = 0; episode < p.episodes; episode++) {
		double ret = 0;
		double discount = 1;
		long step;

		s = m.start;
		for (step = 0; step < p.max_steps; step++) {
			int a = greedy(&m, q, s);
			const struct trans *t;
			size_t k;

			if (a < 0)
				break;
			if (uniform(&rng) < p.epsilon) {
				do
					a = (int)(next_random(&rng) % (unsigned long long)m.actions);
				while (!valid(&m, s, a));
			}
			t = sample(&m, s, a, &rng);
			k = (size_t)s * (size_t)m.actions + (size_t)a;
			q[k] += p.alpha * (t->r + (t->done ? 0 : p.gamma * state_value(&m, q, t->s2)) - q[k]);
			ret += discount * t->r;
			discount *= p.gamma;
			s = t->s2;
			if (t->done)
				break;
		}
		chunks[episode * 10 / p.episodes] += ret;
		chunk_n[episode * 10 / p.episodes]++;
	}
	value_iteration(&m, p.gamma, opt);
	for (s = 0; s < m.states; s++) {
		int a = greedy(&m, q, s);
		int b = greedy(&m, opt, s);

		if (b < 0)
			continue;
		decided++;
		agree += a >= 0 && fabs(opt[(size_t)s * (size_t)m.actions + (size_t)a] -
		                        opt[(size_t)s * (size_t)m.actions + (size_t)b]) < 1e-9;
	}

	*is_error = 0;
	err = say(out, "model: %.0f states, %.0f actions, %.0f transitions\n", m.states, m.actions,
	          (double)m.n);
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, "mean discounted return per tenth of training:");
	for (s = 0; err == CGTP_OK && s < 10; s++) {
		if (chunk_n[s])
			err = say(out, " %.4g", chunks[s] / (double)chunk_n[s], 0, 0);
	}
	if (err == CGTP_OK)
		err = say(out, "\nstart value: learned %.6g, optimal %.6g\n",
		          state_value(&m, q, m.start), state_value(&m, opt, m.start), 0);
	if (err == CGTP_OK)
		err = say(out, "greedy policy matches the optimal one in %.0f of %.0f states\n",
		          (double)agree, (double)decided, 0);
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, "learned policy (state:action):");
	for (s = 0; err == CGTP_OK && s < m.states && s < 64; s++) {
		int a = greedy(&m, q, s);

		if (a >= 0)
			err = say(out, " %.0f:%.0f", s, a, 0);
	}
out:
	free(q);
	free(opt);
	model_free(&m);
	return err;
}
