/*
 * gen_traces.c - host tool: generate labelled training windows for the
 * occlusion detector from the SAME plant model the pump runs (plant.c).
 *
 *   cc -O2 -Isrc/common tools/gen_traces.c src/common/plant.c -lm -o build/gen_traces
 *   build/gen_traces 4000 1 > build/train.csv
 *
 * Output CSV columns: label, rate_mlh, 64 decimated pressure samples.
 * label = 1 when an occlusion is present AND physically visible
 * (true pressure > 5 mmHg above the open-line steady state), 0 when the
 * line is open (including storm transients and rate changes, which are the
 * hard negatives), and the window is skipped in between.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include "plant.h"

#define TICK_S   0.002
#define DECIM    8
#define WIN      64
#define STRIDE   4

int main(int argc, char **argv)
{
    int episodes = argc > 1 ? atoi(argv[1]) : 2000;
    uint64_t seed = argc > 2 ? strtoull(argv[2], NULL, 10) : 1;
    uint64_t rng = seed * 7919 + 17;

    for (int e = 0; e < episodes; e++) {
        struct plant pl;
        plant_init(&pl, dw_rand(&rng));
        double rate = 5 + 245 * dw_randu(&rng);
        double dur = 8 + 12 * dw_randu(&rng);
        pl.storm = dw_randu(&rng) < 0.5;
        double t_occ = dw_randu(&rng) < 0.5 ? 3 + (dur - 3) * dw_randu(&rng) : 1e9;
        double t_rate = dw_randu(&rng) < 0.4 ? 2 + (dur - 2) * dw_randu(&rng) : 1e9;
        double new_rate = 5 + 245 * dw_randu(&rng);

        float dec[4096];
        int nd = 0, k = 0;
        double acc = 0;
        int labels[4096];
        float rates[4096];

        for (double t = 0; t < dur && nd < 4096; t += TICK_S) {
            if (t >= t_rate) { rate = new_rate; t_rate = 1e9; }
            pl.occluded = t >= t_occ;
            plant_step(&pl, rate, TICK_S);
            acc += plant_pressure(&pl);
            if (++k == DECIM) {
                dec[nd] = (float)(acc / DECIM);
                double open_ss = 15.0 + 0.15 * pl.flow_mlh;
                if (!pl.occluded) labels[nd] = 0;
                else if (pl.p_mmhg - open_ss > 5.0) labels[nd] = 1;
                else labels[nd] = -1;
                rates[nd] = (float)rate;
                nd++; k = 0; acc = 0;
            }
        }
        /* skip the first 1.5 s: the line is still filling */
        for (int end = WIN + 94; end <= nd; end += STRIDE) {
            int lab = labels[end - 1];
            if (lab < 0) continue;
            printf("%d,%.2f", lab, rates[end - 1]);
            for (int i = end - WIN; i < end; i++) printf(",%.3f", dec[i]);
            putchar('\n');
        }
    }
    return 0;
}
