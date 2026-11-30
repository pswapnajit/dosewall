/*
 * test_host.c - host-side unit tests for Dosewall's OS-independent code.
 *   make test
 * SPDX-License-Identifier: MIT
 */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "dosewall.h"
#include "plant.h"
#include "mlp.h"
#include "copilot_core.h"
#include "mlp_vectors.h"

static int fails, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { fails++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void test_parser(void)
{
    struct dw_cmd c;
    CHECK(dw_parse_cmd("start", &c) == DW_CMD_START, "start");
    CHECK(dw_parse_cmd("  stop \n", &c) == DW_CMD_STOP, "stop with spaces");
    CHECK(dw_parse_cmd("rate 120.5", &c) == DW_CMD_RATE && fabsf(c.value - 120.5f) < 1e-4, "rate");
    CHECK(dw_parse_cmd("rate 0", &c) == DW_CMD_BAD, "rate below range rejected");
    CHECK(dw_parse_cmd("rate 5000", &c) == DW_CMD_BAD, "rate above range rejected");
    CHECK(dw_parse_cmd("rate abc", &c) == DW_CMD_BAD, "rate non-numeric rejected");
    CHECK(dw_parse_cmd("rate 10 20", &c) == DW_CMD_BAD, "trailing garbage rejected");
    CHECK(dw_parse_cmd("occlude on", &c) == DW_CMD_OCCLUDE && c.flag == 1, "occlude on");
    CHECK(dw_parse_cmd("storm off", &c) == DW_CMD_STORM && c.flag == 0, "storm off");
    CHECK(dw_parse_cmd("ai fifo", &c) == DW_CMD_AI && c.flag == DW_AI_FIFO, "ai fifo");
    CHECK(dw_parse_cmd("ai sporadic", &c) == DW_CMD_AI && c.flag == DW_AI_SPORADIC, "ai sporadic");
    CHECK(dw_parse_cmd("ai rr", &c) == DW_CMD_BAD, "unknown policy rejected");
    CHECK(dw_parse_cmd("ai escape", &c) == DW_CMD_ESCAPE, "ai escape");
    CHECK(dw_parse_cmd("alarm 0.97", &c) == DW_CMD_ALARM, "alarm");
    CHECK(dw_parse_cmd("alarm 1.5", &c) == DW_CMD_BAD, "alarm p>1 rejected");
    CHECK(dw_parse_cmd("starts", &c) == DW_CMD_BAD, "prefix match rejected");
    CHECK(dw_parse_cmd("", &c) == DW_CMD_BAD, "empty rejected");
}

static void test_plant(void)
{
    struct plant pl;
    plant_init(&pl, 1);
    for (int i = 0; i < 5000; i++) plant_step(&pl, 100, 0.002);      /* 10 s */
    CHECK(fabs(pl.flow_mlh - 100) < 0.5, "flow settles to command: %f", pl.flow_mlh);
    CHECK(fabs(pl.p_mmhg - 30) < 1.0, "open-line pressure ~30 mmHg at 100 mL/h: %f", pl.p_mmhg);
    double v = pl.delivered_ml;
    CHECK(fabs(v - 100.0 * 10 / 3600) < 0.01, "delivered volume ~0.278 mL: %f", v);

    pl.occluded = 1;
    double t = 0;
    while (pl.p_mmhg < 300 && t < 60) { plant_step(&pl, 100, 0.002); t += 0.002; }
    CHECK(t > 4.0 && t < 6.0, "occluded line reaches 300 mmHg in ~5 s: %f", t);

    struct plant lo;
    plant_init(&lo, 2);
    lo.occluded = 1;
    for (int i = 0; i < 60000; i++) plant_step(&lo, 25, 0.002);
    CHECK(lo.p_mmhg < 300, "at 25 mL/h an occlusion never reaches the 300 mmHg limit: %f", lo.p_mmhg);
}

static void test_mlp_parity(void)
{
    for (int i = 0; i < MLP_NVEC; i++) {
        float p = mlp_forward(mlp_vec_x[i], 0, NULL);
        CHECK(fabsf(p - mlp_vec_p[i]) < 1e-4, "C forward pass matches NumPy (vec %d: %f vs %f)",
              i, p, mlp_vec_p[i]);
    }
}

static void test_copilot(void)
{
    /* Open line, 20 s: no alarm. Then occlusion: alarm within 2 s. */
    struct plant pl; struct copilot cp;
    plant_init(&pl, 77); copilot_init(&cp, 5);
    float raw[MLP_DECIM]; int k = 0, alarm_open = 0;
    double t = 0, alarm_t = -1;
    for (; t < 30; t += 0.002) {
        pl.occluded = t >= 20;
        plant_step(&pl, 100, 0.002);
        raw[k++] = (float)plant_pressure(&pl);
        if (k == MLP_DECIM) {
            struct mlp_result r; k = 0;
            if (copilot_feed(&cp, raw, 100, 0, &r) && copilot_alarm(&cp)) {
                if (t < 20) alarm_open = 1;
                else if (alarm_t < 0) alarm_t = t - 20;
            }
        }
    }
    CHECK(!alarm_open, "no false alarm on an open line");
    CHECK(alarm_t > 0 && alarm_t < 2.0, "occlusion detected within 2 s: %f", alarm_t);

    /* Storm passes add work but must not change the decision on a clear case. */
    struct copilot c2; copilot_init(&c2, 9);
    struct mlp_result r = {0};
    float flat[MLP_DECIM];
    for (int i = 0; i < MLP_DECIM; i++) flat[i] = 30;
    for (int i = 0; i < 70; i++) copilot_feed(&c2, flat, 100, 50, &r);
    CHECK(r.passes >= 51, "storm adds MC passes: %d", r.passes);
    CHECK(r.p < 0.5, "flat signal is not an occlusion: %f", r.p);
}

static void test_seqlock(void)
{
    static struct dw_shm s;
    memset(&s, 0, sizeof s);
    dw_ctl_write_begin(&s.ctl);
    CHECK(atomic_load(&s.ctl.seq) & 1u, "seq odd while writing");
    s.ctl.ticks = 42;
    dw_ctl_write_end(&s.ctl);
    struct dw_ctl_block c;
    int tries = dw_ctl_snapshot(&s, &c);
    CHECK(tries == 0 && c.ticks == 42, "snapshot after write: %d tries, ticks %llu",
          tries, (unsigned long long)c.ticks);
}

int main(void)
{
    test_parser();
    test_plant();
    test_mlp_parity();
    test_copilot();
    test_seqlock();
    printf("%d/%d checks passed\n", checks - fails, checks);
    return fails ? 1 : 0;
}
