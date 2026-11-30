/*
 * copilot_core.c - windowing, inference and alarm debouncing for the AI
 * occlusion copilot. No OS calls.
 * SPDX-License-Identifier: MIT
 */
#include "copilot_core.h"
#include "plant.h"
#include <string.h>

void copilot_init(struct copilot *cp, uint64_t seed)
{
    memset(cp, 0, sizeof *cp);
    cp->rng = seed ? seed : 7;
}

void copilot_push_only(struct copilot *cp, const float *raw8)
{
    float a = 0;
    for (int i = 0; i < MLP_DECIM; i++) a += raw8[i];
    cp->hist[cp->n % 64] = a / MLP_DECIM;
    cp->n++;
}

int copilot_feed(struct copilot *cp, const float *raw8, float rate_mlh,
                 int storm_passes, struct mlp_result *out)
{
    copilot_push_only(cp, raw8);
    if (cp->n < 64) return 0;

    float win[64], x[MLP_IN];
    for (int i = 0; i < 64; i++) win[i] = cp->hist[(cp->n + i) % 64];
    mlp_features(win, rate_mlh, x);

    struct mlp_result r = mlp_infer(x, COPILOT_SE_TARGET, COPILOT_MAX_PASSES, &cp->rng);
    if (storm_passes > 0) {
        /* Worst case: full Monte-Carlo uncertainty estimate on every window. */
        double s = 0, s2 = 0;
        for (int i = 0; i < storm_passes; i++) {
            double p = mlp_forward(x, mlp_dropout, &cp->rng);
            s += p; s2 += p * p;
        }
        double mean = s / storm_passes, var = s2 / storm_passes - mean * mean;
        r.p = (float)mean;
        r.stddev = (float)(var > 0 ? __builtin_sqrt(var) : 0);
        r.passes += storm_passes;
    }
    cp->consec = (r.p >= COPILOT_P_ALARM) ? cp->consec + 1 : 0;
    *out = r;
    return 1;
}
