/*
 * plant.c - first-order model of an IV line downstream of a syringe pump.
 *
 *   P_target = P_venous + R * flow            (R grows 40x when occluded)
 *   dP/dt    = (P_target - P) / tau           (tau = line compliance * R)
 *
 * Time is compressed: a real occlusion at 100 mL/h takes minutes to reach
 * the alarm limit; here it takes a few seconds so the demo fits in a video.
 * The *ratio* between "AI sees the trend" and "threshold trips" is what the
 * demo is about, and that ratio is kept realistic (~5-10x).
 *
 * SPDX-License-Identifier: MIT
 */
#include "plant.h"
#include <math.h>

#define P_VENOUS     15.0    /* mmHg */
#define R_OPEN        0.15   /* mmHg per mL/h, open line */
#define R_OCCLUDED    6.0    /* mmHg per mL/h, occluded line */
#define TAU_OPEN_S    0.25
#define TAU_OCCL_S    8.0
#define NOISE_MMHG    1.2
#define RIPPLE_MMHG   2.0
#define MOTOR_TAU_S   0.05   /* drive mechanics lag */

uint64_t dw_rand(uint64_t *s)
{
    uint64_t x = *s ? *s : 0x9E3779B97F4A7C15ull;
    x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
    *s = x;
    return x * 0x2545F4914F6CDD1Dull;
}

double dw_randu(uint64_t *s) { return (double)(dw_rand(s) >> 11) * (1.0 / 9007199254740992.0); }

double dw_randn(uint64_t *s)
{
    double u1 = dw_randu(s), u2 = dw_randu(s);
    if (u1 < 1e-12) u1 = 1e-12;
    return sqrt(-2.0 * log(u1)) * cos(6.283185307179586 * u2);
}

void plant_init(struct plant *pl, uint64_t seed)
{
    pl->p_mmhg = P_VENOUS;
    pl->flow_mlh = 0;
    pl->delivered_ml = 0;
    pl->occluded = 0;
    pl->storm = 0;
    pl->transient = 0;
    pl->transient_left_s = 0;
    pl->phase = 0;
    pl->rng = seed ? seed : 1;
}

void plant_step(struct plant *pl, double cmd_mlh, double dt)
{
    /* Drive mechanics: flow follows the command with a short lag. */
    pl->flow_mlh += (cmd_mlh - pl->flow_mlh) * (dt / (MOTOR_TAU_S + dt));
    if (pl->flow_mlh < 0) pl->flow_mlh = 0;

    /* An occluded line stores volume in its compliance instead of the
     * patient; we still count it as "pushed by the motor". */
    pl->delivered_ml += pl->flow_mlh * dt / 3600.0;

    double r   = pl->occluded ? R_OCCLUDED : R_OPEN;
    double tau = pl->occluded ? TAU_OCCL_S : TAU_OPEN_S;
    double target = P_VENOUS + r * pl->flow_mlh;
    pl->p_mmhg += (target - pl->p_mmhg) * (dt / (tau + dt));

    /* Patient-motion transients: short pressure bumps that look like the
     * start of an occlusion. Only generated in "storm" mode. */
    if (pl->transient_left_s > 0) {
        pl->transient_left_s -= dt;
        if (pl->transient_left_s <= 0) pl->transient = 0;
    } else if (pl->storm && dw_randu(&pl->rng) < dt * 2.5) {
        pl->transient = 15.0 + 30.0 * dw_randu(&pl->rng);
        pl->transient_left_s = 0.15 + 0.35 * dw_randu(&pl->rng);
    }

    /* Syringe-drive ripple, frequency proportional to flow. */
    pl->phase += dt * (0.5 + pl->flow_mlh / 40.0) * 6.283185307179586;
    if (pl->phase > 6.283185307179586) pl->phase -= 6.283185307179586;
}

double plant_pressure(struct plant *pl)
{
    double ripple = (pl->flow_mlh > 0.1) ? RIPPLE_MMHG * sin(pl->phase) : 0.0;
    return pl->p_mmhg + pl->transient + ripple + NOISE_MMHG * dw_randn(&pl->rng);
}
