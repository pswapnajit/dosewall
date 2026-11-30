/*
 * copilotd - on-device AI occlusion detector for Dosewall (QNX OS 8.0).
 *
 * Reads the pressure stream the controller publishes in shared memory,
 * runs a small MLP with Monte-Carlo dropout on a sliding 1-second window,
 * and, if it is confident there is an occlusion, tells the controller by
 * writing "alarm <p>" to /dev/dosewall (a MsgSend() to the resource manager).
 *
 * It is deliberately NOT trusted with the CPU:
 *   - its scheduling is imposed from outside by the guardian (SchedSet);
 *   - it shares CPU 0 with the dosing loop (runmask), so overload is real;
 *   - it waits on a channel created with _NTO_CHF_FIXED_PRIORITY, so the
 *     controller's "new data" pulse can't raise its priority;
 *   - when it falls behind it drops stale windows and analyses the newest
 *     data first.
 *
 * "storm on" injects the AI's worst case: patient-motion transients plus a
 * full Monte-Carlo uncertainty estimate on every window. The pass count is
 * calibrated at start-up so that worst-case demand is 200% of one core on
 * whatever machine this runs on - the demo doesn't depend on QEMU speed.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <process.h>
#include <sys/neutrino.h>

#include "dosewall.h"
#include "copilot_core.h"

static int64_t thread_cpu_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

/* Passes needed so that one window costs `factor` window-periods of CPU. */
static int calibrate_storm_passes(double factor)
{
    float x[MLP_IN];
    for (int i = 0; i < MLP_IN; i++) x[i] = 0.01f * (float)i;
    uint64_t rng = 42;
    volatile float sink = 0;
    for (int i = 0; i < 200; i++) sink += mlp_forward(x, mlp_dropout, &rng);   /* warm up */
    int64_t t0 = thread_cpu_ns();
    for (int i = 0; i < 2000; i++) sink += mlp_forward(x, mlp_dropout, &rng);
    double per_pass = (double)(thread_cpu_ns() - t0) / 2000.0;
    if (per_pass < 50) per_pass = 50;
    double window_ns = (double)MLP_DECIM * DW_SAMPLE_US * 1000.0;
    int n = (int)(factor * window_ns / per_pass);
    (void)sink;
    return n < 100 ? 100 : n;
}

int main(int argc, char **argv)
{
    double storm_factor = 2.0;
    int opt;
    while ((opt = getopt(argc, argv, "f:")) != -1) {
        if (opt == 'f') storm_factor = atof(optarg);
        else { fprintf(stderr, "usage: %s [-f storm_cpu_factor]\n", argv[0]); return 2; }
    }

    struct dw_shm *S = NULL;
    for (int i = 0; i < 50 && !S; i++) { S = dw_shm_open(0); if (!S) usleep(100000); }
    if (!S) { fprintf(stderr, "copilotd: no %s (is dosewalld running?)\n", DW_SHM_NAME); return 1; }

    if (ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)0x1) == -1)
        perror("ThreadCtl(RUNMASK)");

    int chid = ChannelCreate(_NTO_CHF_FIXED_PRIORITY);
    if (chid < 0) { perror("ChannelCreate"); return 1; }

    int storm_passes = calibrate_storm_passes(storm_factor);

    S->ai.chid = (uint32_t)chid;
    S->ai.tid = (uint32_t)gettid();
    atomic_store(&S->ai.waiting, 0);
    S->ai.pid = (uint32_t)getpid();          /* publish last: guardian keys on pid */
    dw_event(S, "copilot", "up: pid %d, MLP 66-32-16-1, storm worst case = %d MC passes/window",
             getpid(), storm_passes);

    struct copilot cp;
    copilot_init(&cp, (uint64_t)dw_now_ns());
    unsigned long long consumed = atomic_load(&S->ring.head);
    int fd = -1;
    uint32_t seen_reset = S->cmd.reset_gen;
    uint32_t seen_escape = S->cmd.escape_gen;
    int alarm_sent = 0;

    for (;;) {
        unsigned long long head = atomic_load_explicit(&S->ring.head, memory_order_acquire);
        if (head < consumed) consumed = head;             /* controller restarted */
        unsigned long long backlog = head - consumed;
        S->ai.backlog = backlog;

        if (backlog < MLP_DECIM) {
            /* Idle: announce that we wait, re-check, then block. */
            atomic_store(&S->ai.waiting, 1);
            if (atomic_load_explicit(&S->ring.head, memory_order_acquire) - consumed >= MLP_DECIM) {
                atomic_store(&S->ai.waiting, 0);
                continue;
            }
            struct _pulse p;
            MsgReceivePulse(chid, &p, sizeof p, NULL);
            continue;
        }

        /* Fallen behind by more than ~0.25 s: jump to the newest full window.
         * Fresh data beats complete data for a safety alarm. */
        if (backlog > (unsigned long long)MLP_DECIM * 16) {
            unsigned long long target = head - (unsigned long long)MLP_DECIM * 64;
            if (target > consumed) {
                S->ai.skipped += (target - consumed) / MLP_DECIM;
                /* rebuild history from the newest 64 decimated samples */
                for (unsigned long long c = target; c + MLP_DECIM <= head - MLP_DECIM; c += MLP_DECIM) {
                    float raw[MLP_DECIM];
                    for (int i = 0; i < MLP_DECIM; i++) raw[i] = S->ring.p[(c + i) % DW_RING_LEN];
                    copilot_push_only(&cp, raw);
                }
                consumed = head - MLP_DECIM;
            }
        }

        if (S->cmd.escape_gen != seen_escape) {
            /* Fault injection: a buggy or compromised model runtime decides
             * it deserves more CPU and switches itself to unbudgeted FIFO. */
            seen_escape = S->cmd.escape_gen;
            struct sched_param sp = { .sched_priority = DW_PRIO_AI_HIGH };
            int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
            dw_event(S, "copilot", "escape attempt: set myself to SCHED_FIFO %d -> %s",
                     DW_PRIO_AI_HIGH, rc ? strerror(rc) : "accepted by kernel");
        }

        float raw[MLP_DECIM];
        for (int i = 0; i < MLP_DECIM; i++) raw[i] = S->ring.p[(consumed + i) % DW_RING_LEN];
        consumed += MLP_DECIM;

        int64_t c0 = thread_cpu_ns();
        struct mlp_result r;
        int storm = S->cmd.storm;
        if (!copilot_feed(&cp, raw, S->ctl.rate_set_mlh, storm ? storm_passes : 0, &r))
            continue;
        S->ai.infer_cost_ns = thread_cpu_ns() - c0;
        S->ai.windows++;
        S->ai.passes += (uint64_t)r.passes;
        S->ai.p_occlusion = r.p;
        S->ai.uncertainty = r.stddev;
        S->ai.last_infer_ns = dw_now_ns();

        if (S->cmd.reset_gen != seen_reset) { seen_reset = S->cmd.reset_gen; alarm_sent = 0; cp.consec = 0; }

        if (copilot_alarm(&cp) && !alarm_sent && S->ctl.state == DW_INFUSING) {
            if (fd < 0) fd = open(DW_DEV_PATH, O_WRONLY);
            char msg[48];
            int n = snprintf(msg, sizeof msg, "alarm %.3f\n", r.p);
            if (fd >= 0 && write(fd, msg, (size_t)n) == n) {
                alarm_sent = 1;
                S->ai.alarms++;
                dw_event(S, "copilot", "occlusion detected: p=%.3f +/- %.3f over %d windows",
                         r.p, r.stddev, COPILOT_CONSEC);
            } else {
                if (fd >= 0) { close(fd); fd = -1; }   /* controller may be restarting */
            }
        }
        if (S->ctl.state == DW_STOPPED) alarm_sent = 0;
    }
}
