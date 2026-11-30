/*
 * eval_detector.c - host replay benchmark for the occlusion copilot.
 *
 * Runs the pump plant at 500 Hz with the copilot exactly as copilotd does
 * (same copilot_core.c, same weights) and reports, per infusion rate:
 *   - median / worst time from occlusion onset to the AI alarm
 *   - time to the classic 300 mmHg pressure-limit alarm (or "never")
 *   - false alarms per hour on open lines, with and without patient motion
 *
 *   make eval
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include "plant.h"
#include "copilot_core.h"

#define TICK 0.002
#define LIMIT 300.0

static int cmpd(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

/* Returns seconds from onset to AI alarm (or -1) and fills *thr_s. */
static double run_occlusion(double rate, uint64_t seed, int storm, double *thr_s)
{
    struct plant pl; struct copilot cp;
    plant_init(&pl, seed); copilot_init(&cp, seed * 3 + 1);
    pl.storm = storm;
    float raw[MLP_DECIM]; int k = 0;
    double onset = 4.0, ai = -1; *thr_s = -1;
    for (double t = 0; t < 120.0; t += TICK) {
        pl.occluded = t >= onset;
        plant_step(&pl, rate, TICK);
        double p = plant_pressure(&pl);
        if (pl.occluded && *thr_s < 0 && p > LIMIT) *thr_s = t - onset;
        raw[k++] = (float)p;
        if (k == MLP_DECIM) {
            struct mlp_result r;
            k = 0;
            if (copilot_feed(&cp, raw, (float)rate, 0, &r) && copilot_alarm(&cp) && ai < 0 && t > 1.5) {
                ai = t - onset;
                if (ai < 0) return -2;            /* false alarm before onset */
            }
        }
        if (ai >= 0 && (*thr_s >= 0 || t - onset > 60)) break;
    }
    return ai;
}

static double false_alarms_per_hour(int storm, double hours, uint64_t seed)
{
    struct plant pl; struct copilot cp;
    plant_init(&pl, seed); copilot_init(&cp, seed + 99);
    pl.storm = storm;
    uint64_t rng = seed;
    double rate = 100, alarms = 0, next_change = 30;
    float raw[MLP_DECIM]; int k = 0; int latched = 0;
    for (double t = 0; t < hours * 3600; t += TICK) {
        if (t > next_change) { rate = 5 + 245 * dw_randu(&rng); next_change = t + 30 + 120 * dw_randu(&rng); }
        plant_step(&pl, rate, TICK);
        raw[k++] = (float)plant_pressure(&pl);
        if (k == MLP_DECIM) {
            struct mlp_result r;
            k = 0;
            if (copilot_feed(&cp, raw, (float)rate, 0, &r) && t > 1.5) {
                if (copilot_alarm(&cp) && !latched) { alarms++; latched = 1; }
                if (!copilot_alarm(&cp)) latched = 0;
            }
        }
    }
    return alarms / hours;
}

int main(int argc, char **argv)
{
    int trials = argc > 1 ? atoi(argv[1]) : 40;
    const double rates[] = { 10, 25, 50, 100, 250 };
    printf("| Rate (mL/h) | AI alarm, median | AI alarm, worst | 300 mmHg limit alarm | AI missed |\n");
    printf("|---:|---:|---:|---:|---:|\n");
    for (unsigned r = 0; r < sizeof rates / sizeof *rates; r++) {
        double ai[512], thr[512]; int n = 0, missed = 0, thr_never = 0;
        for (int i = 0; i < trials && n < 512; i++) {
            double th;
            double a = run_occlusion(rates[r], 1000 + i * 17 + r, i & 1, &th);
            if (a < 0) { missed++; continue; }
            ai[n] = a; thr[n] = th; n++;
            if (th < 0) thr_never++;
        }
        qsort(ai, n, sizeof *ai, cmpd);
        double thr_med = -1;
        int m = 0; double tv[512];
        for (int i = 0; i < n; i++) if (thr[i] >= 0) tv[m++] = thr[i];
        if (m) { qsort(tv, m, sizeof *tv, cmpd); thr_med = tv[m / 2]; }
        char thr_s[64];
        if (thr_med < 0) snprintf(thr_s, sizeof thr_s, "never (line tops out below limit)");
        else snprintf(thr_s, sizeof thr_s, "%.2f s%s", thr_med, thr_never ? " (some never)" : "");
        printf("| %.0f | %.2f s | %.2f s | %s | %d/%d |\n", rates[r],
               n ? ai[n / 2] : -1.0, n ? ai[n - 1] : -1.0, thr_s, missed, trials);
    }
    double hours = argc > 2 ? atof(argv[2]) : 2.0;
    printf("\nFalse alarms on an open line, %.1f simulated hours each:\n", hours);
    printf("- calm patient:   %.2f per hour\n", false_alarms_per_hour(0, hours, 5));
    printf("- patient motion: %.2f per hour\n", false_alarms_per_hour(1, hours, 6));
    return 0;
}
