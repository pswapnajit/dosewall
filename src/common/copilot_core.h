/*
 * copilot_core.h - OS-independent part of the AI occlusion copilot, shared
 * by copilotd (on QNX) and tools/eval_detector.c (host replay benchmark).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DW_COPILOT_CORE_H
#define DW_COPILOT_CORE_H

#include <stdint.h>
#include "mlp.h"

#ifndef COPILOT_P_ALARM
#define COPILOT_P_ALARM     0.95f   /* per-window probability to count as positive */
#endif
#ifndef COPILOT_CONSEC
#define COPILOT_CONSEC      12      /* consecutive positive windows (192 ms) to alarm */
#endif
#define COPILOT_SE_TARGET   0.01f   /* MC-dropout stop criterion (normal mode)      */
#define COPILOT_MAX_PASSES  400

struct copilot {
    float    hist[64];       /* decimated pressure, ring */
    unsigned n;              /* samples pushed so far    */
    int      consec;         /* consecutive positive windows */
    uint64_t rng;
};

void copilot_init(struct copilot *cp, uint64_t seed);

/* Push MLP_DECIM raw control-rate samples (averaged into one). Returns 1
 * if a window was evaluated (and fills *out), 0 if history is still short.
 * storm_passes > 0 forces that many extra MC passes: the AI's worst case. */
int copilot_feed(struct copilot *cp, const float *raw8, float rate_mlh,
                 int storm_passes, struct mlp_result *out);

/* Same, but only update the history without evaluating (used when the
 * copilot is behind and drops stale windows to stay current). */
void copilot_push_only(struct copilot *cp, const float *raw8);

/* 1 when the last COPILOT_CONSEC windows were all positive. */
static inline int copilot_alarm(const struct copilot *cp) { return cp->consec >= COPILOT_CONSEC; }

#endif
