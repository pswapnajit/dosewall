/*
 * loop.c - codelab step 2: a periodic task driven by a timer PULSE, counting
 * the periods it misses and how late each release was. One line per second.
 *
 *   qcc -Vgcc_ntox86_64 -O2 -o loop loop.c
 *   ./loop            # 10 ms period (100 Hz), SCHED_FIFO 40 on CPU 0
 *   ./loop 2          # 2 ms period (500 Hz)
 *
 * SPDX-License-Identifier: MIT
 */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>

static int64_t PERIOD_NS = 10000000LL;      /* 10 ms = 100 Hz */

static int64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

/* One-shot timer at absolute CLOCK_MONOTONIC time at_ns (fires at once if
 * that time has already passed). */
static void arm(timer_t t, int64_t at_ns)
{
    struct itimerspec its = { .it_value = { at_ns / 1000000000LL, at_ns % 1000000000LL } };
    timer_settime(t, TIMER_ABSTIME, &its, NULL);
}

int main(int argc, char **argv)
{
    if (argc > 1) PERIOD_NS = atoll(argv[1]) * 1000000LL;
    struct sched_param sp = { .sched_priority = 40 };
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)0x1);      /* CPU 0 only */

    /* 1. A private channel and a connection to it. */
    int chid = ChannelCreate(_NTO_CHF_PRIVATE);
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);

    /* 2. A timer that delivers a pulse (not a signal). It is a ONE-SHOT
     *    absolute timer, re-armed for t0 + (k+1)*period each time it fires,
     *    so every release is computed from the ideal grid: a late expiry
     *    can't shift the ones after it. */
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, 40, 1, 0);
    timer_t t;
    timer_create(CLOCK_MONOTONIC, &ev, &t);
    int64_t t0 = (now_ns() / PERIOD_NS + 2) * PERIOD_NS;      /* absolute start */
    arm(t, t0);

    /* 3. Wait for each pulse; work out which period we are in. */
    int64_t last_k = -1, missed = 0, worst_us = 0, k_report = 0, sum_us = 0, n = 0;
    int64_t per_sec = 1000000000LL / PERIOD_NS;
    for (;;) {
        struct _pulse p;
        MsgReceivePulse(chid, &p, sizeof p, NULL);
        int64_t wake = now_ns();
        int64_t k = (wake - t0) / PERIOD_NS;
        if (k <= last_k) { arm(t, t0 + (last_k + 1) * PERIOD_NS); continue; }
        arm(t, t0 + (k + 1) * PERIOD_NS);          /* the next release        */
        if (last_k >= 0) missed += k - last_k - 1; /* periods that never ran   */
        last_k = k;
        int64_t late_us = (wake - (t0 + k * PERIOD_NS)) / 1000;
        if (late_us > worst_us) worst_us = late_us;
        sum_us += late_us; n++;
        if (k - k_report >= per_sec) {
            printf("periods %5lld  missed %lld  release delay: mean %4lld us, worst %4lld us\n",
                   (long long)k, (long long)missed, (long long)(sum_us / n), (long long)worst_us);
            fflush(stdout);
            k_report = k; worst_us = 0; sum_us = 0; n = 0;
        }
    }
}
