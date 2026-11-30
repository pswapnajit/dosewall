/*
 * mlp.h - the occlusion detector: a 66-32-16-1 multilayer perceptron with
 * Monte-Carlo dropout for an uncertainty estimate.
 *
 * Weights come from tools/train_occlusion.py, which trains on traces that
 * tools/gen_traces.c produces with the very same plant model the pump runs.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DW_MLP_H
#define DW_MLP_H

#include <stdint.h>

#define MLP_IN   66
#define MLP_H1   32
#define MLP_H2   16
#define MLP_DECIM 8          /* AI looks at every 8th control sample (62.5 Hz) */

/* Build the input vector from 64 decimated pressure samples (oldest first)
 * and the programmed rate. */
void  mlp_features(const float *win, float rate_mlh, float *x);

/* One forward pass. drop = 0 gives the deterministic output; drop > 0
 * applies (inverted) dropout to both hidden layers using *rng. */
float mlp_forward(const float *x, float drop, uint64_t *rng);

struct mlp_result {
    float p;          /* mean P(occlusion) */
    float stddev;     /* spread across MC passes (0 if one pass) */
    int   passes;
};

/* Deterministic pass first. If the answer is ambiguous, run MC-dropout
 * passes until the standard error of the mean falls below se_target or
 * max_passes is reached. Runtime is therefore DATA-DEPENDENT - exactly the
 * property that makes an unbudgeted AI dangerous next to a control loop. */
struct mlp_result mlp_infer(const float *x, float se_target, int max_passes,
                            uint64_t *rng);

extern const float mlp_dropout;

#endif
