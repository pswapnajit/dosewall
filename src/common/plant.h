/*
 * plant.h - simulated infusion hardware (syringe drive + pressure sensor).
 *
 * This is the only part of Dosewall that stands in for hardware. On a real
 * pump it would be replaced by a stepper-motor driver and an ADC read; the
 * control loop calls exactly two functions (plant_step, plant_pressure) so
 * the swap is local. Pure C99, no OS calls, so it is unit-tested on the host.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DW_PLANT_H
#define DW_PLANT_H

#include <stdint.h>

struct plant {
    double   p_mmhg;          /* true line pressure                    */
    double   flow_mlh;        /* motor flow actually delivered          */
    double   delivered_ml;
    int      occluded;        /* downstream occlusion present           */
    int      storm;           /* ambiguous transients (patient motion)  */
    double   transient;       /* current transient amplitude, mmHg      */
    double   transient_left_s;
    double   phase;           /* syringe-drive ripple phase             */
    uint64_t rng;
};

void   plant_init(struct plant *pl, uint64_t seed);
/* Advance the model by dt seconds with the motor commanded to cmd_mlh. */
void   plant_step(struct plant *pl, double cmd_mlh, double dt);
/* What the pressure sensor reads now (true pressure + noise). */
double plant_pressure(struct plant *pl);

/* Shared tiny PRNG (xorshift64*), deterministic for tests. */
uint64_t dw_rand(uint64_t *s);
double   dw_randu(uint64_t *s);      /* uniform [0,1)   */
double   dw_randn(uint64_t *s);      /* standard normal */

#endif
