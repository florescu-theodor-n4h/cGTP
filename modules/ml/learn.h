/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Learning algorithms behind the ml tool module, in plain ISO C. Inputs
 * are untrusted (they come from the model or from sandboxed programs) and
 * are validated and bounded here. Results are text for the model.
 */
#ifndef CGTP_ML_LEARN_H
#define CGTP_ML_LEARN_H

#include "json.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CGTP_ML_MAX_STATES 4096
#define CGTP_ML_MAX_ACTIONS 16
#define CGTP_ML_MAX_TRANSITIONS 100000

/* {"x":[[..]..],"y":[..],"ridge":0,"intercept":true} -> weights, RMSE, R^2 */
CGTP_API cgtp_err cgtp_ml_linear_fit(const cgtp_json *in, cgtp_buf *out, int *is_error);

/*
 * Reinforcement learning on a model printed by an environment program:
 *
 *   start S
 *   T s a p s2 r done      (probabilities of each (s, a) sum to 1)
 *
 * Blank lines and lines starting with '#' are ignored. Runs epsilon-greedy
 * Q-learning episodes sampled from the model (`params`: episodes,
 * max_steps, alpha, gamma, epsilon, seed) and compares the result with
 * exact value iteration.
 */
CGTP_API cgtp_err cgtp_ml_q_learning(const char *model, size_t len, const cgtp_json *params,
                                     cgtp_buf *out, int *is_error);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_ML_LEARN_H */
