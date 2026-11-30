/*
 * mlp.c - forward pass and Monte-Carlo dropout for the occlusion detector.
 * SPDX-License-Identifier: MIT
 */
#include "mlp.h"
#include "plant.h"      /* dw_randu */
#include "model_weights.h"
#include <math.h>
#include <stddef.h>

const float mlp_dropout = MLP_DROPOUT;

void mlp_features(const float *win, float rate_mlh, float *x)
{
    /* Baseline = mean of the 8 oldest samples, so the model sees the
     * *shape* of the last second, plus two absolute context features. */
    float base = 0;
    for (int i = 0; i < 8; i++) base += win[i];
    base *= 0.125f;
    for (int i = 0; i < 64; i++) x[i] = (win[i] - base) / 20.0f;
    x[64] = (win[63] - 30.0f) / 100.0f;
    x[65] = rate_mlh / 200.0f;
}

static inline float relu(float v) { return v > 0 ? v : 0; }

float mlp_forward(const float *x, float drop, uint64_t *rng)
{
    float h1[MLP_H1], h2[MLP_H2];
    const float keep_scale = drop > 0 ? 1.0f / (1.0f - drop) : 1.0f;

    for (int j = 0; j < MLP_H1; j++) {
        float a = mlp_b1[j];
        const float *w = mlp_w1[j];
        for (int i = 0; i < MLP_IN; i++) a += w[i] * x[i];
        a = relu(a);
        if (drop > 0) a = (dw_randu(rng) < drop) ? 0.0f : a * keep_scale;
        h1[j] = a;
    }
    for (int j = 0; j < MLP_H2; j++) {
        float a = mlp_b2[j];
        const float *w = mlp_w2[j];
        for (int i = 0; i < MLP_H1; i++) a += w[i] * h1[i];
        a = relu(a);
        if (drop > 0) a = (dw_randu(rng) < drop) ? 0.0f : a * keep_scale;
        h2[j] = a;
    }
    float z = mlp_b3;
    for (int i = 0; i < MLP_H2; i++) z += mlp_w3[i] * h2[i];
    return 1.0f / (1.0f + expf(-z));
}

struct mlp_result mlp_infer(const float *x, float se_target, int max_passes,
                            uint64_t *rng)
{
    struct mlp_result r;
    float p0 = mlp_forward(x, 0, NULL);
    r.p = p0; r.stddev = 0; r.passes = 1;
    if (p0 < 0.15f || p0 > 0.85f || max_passes <= 1)
        return r;                         /* confident: one pass is enough */

    double sum = 0, sum2 = 0;
    int n = 0;
    while (n < max_passes) {
        float p = mlp_forward(x, mlp_dropout, rng);
        sum += p; sum2 += (double)p * p; n++;
        if (n >= 16) {
            double mean = sum / n;
            double var = sum2 / n - mean * mean;
            if (var < 0) var = 0;
            if (sqrt(var / n) < se_target) break;
        }
    }
    double mean = sum / n;
    double var = sum2 / n - mean * mean;
    r.p = (float)mean;
    r.stddev = (float)sqrt(var > 0 ? var : 0);
    r.passes = n + 1;
    return r;
}
