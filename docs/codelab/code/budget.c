/*
 * budget.c - codelab steps 5-7: a tiny supervisor. Puts ANOTHER process's
 * thread under a sporadic-server budget with SchedSet(), watches its CPU use
 * through the thread's CPU-time clock (ClockId + ClockTime), and puts the
 * budget back if the thread changes its own scheduling.
 *
 *   ./budget <pid> <tid> <budget_ms> <period_ms> [low_prio]
 *   ./budget 1234 1 1 10        # 1 ms of priority 45 per 10 ms, then 5
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/neutrino.h>

int main(int argc, char **argv)
{
    if (argc < 5) {
        fprintf(stderr, "usage: %s pid tid budget_ms period_ms [low_prio]\n", argv[0]);
        return 2;
    }
    pid_t pid = atoi(argv[1]);
    int tid = atoi(argv[2]);
    long budget_ms = atol(argv[3]), period_ms = atol(argv[4]);
    int low = argc > 5 ? atoi(argv[5]) : 5;

    static struct sched_param p;
    memset(&p, 0, sizeof p);
    p.sched_priority = 45;                       /* while it has budget  */
    p.sched_ss_low_priority = low;               /* once budget is spent */
    p.sched_ss_max_repl = 8;                     /* pending replenishments */
    p.sched_ss_repl_period.tv_nsec = period_ms * 1000000L;
    p.sched_ss_init_budget.tv_nsec = budget_ms * 1000000L;
    if (SchedSet(pid, tid, SCHED_SPORADIC, &p) == -1) {
        fprintf(stderr, "SchedSet: %s\n", strerror(errno));
        return 1;
    }
    printf("pid %d tid %d is now SCHED_SPORADIC: prio 45 for %ld ms every %ld ms, else %d\n",
           pid, tid, budget_ms, period_ms, low);

    clockid_t clk = ClockId(pid, tid);           /* that thread's CPU-time clock */
    uint64_t prev = 0, cur = 0;
    ClockTime(clk, NULL, &prev);
    struct timespec w0, w1;                      /* measure the wall time too: */
    clock_gettime(CLOCK_MONOTONIC, &w0);         /* usleep(10000) rounds up to */
                                                 /* the tick, so 100 of them   */
                                                 /* take longer than 1 s       */
    for (int tick = 0;; tick++) {
        /* Every 10 ms: has the thread escaped its budget? Put it back. */
        struct sched_param now;
        if (SchedGet(pid, tid, &now) != SCHED_SPORADIC) {
            SchedSet(pid, tid, SCHED_SPORADIC, &p);
            printf("thread left SCHED_SPORADIC: budget re-imposed\n");
            fflush(stdout);
        }
        usleep(10000);
        if (tick % 100 != 99) continue;              /* report once a second */
        if (ClockTime(clk, NULL, &cur) == -1) { perror("ClockTime"); return 1; }
        clock_gettime(CLOCK_MONOTONIC, &w1);
        double wall_ns = (w1.tv_sec - w0.tv_sec) * 1e9 + (w1.tv_nsec - w0.tv_nsec);
        struct sched_param q;
        int pol = SchedGet(pid, tid, &q);
        printf("thread CPU %5.1f%%   policy %s   current prio %d\n",
               100.0 * (double)(cur - prev) / wall_ns,
               pol == SCHED_SPORADIC ? "SPORADIC" : pol == SCHED_FIFO ? "FIFO" : "other",
               q.sched_curpriority);
        fflush(stdout);
        prev = cur;
        w0 = w1;
    }
}
