/*
 * budget.c - codelab step 4: a tiny supervisor. Puts ANOTHER process's
 * thread under a sporadic-server budget with SchedSet(), then watches its
 * CPU use through the thread's CPU-time clock (ClockId + ClockTime).
 *
 *   ./budget <pid> <tid> <budget_ms> <period_ms> [low_prio]
 *   ./budget 1234 1 2 10        # 2 ms of priority 45 per 10 ms, then 5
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

    struct sched_param p;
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
    for (;;) {
        sleep(1);
        if (ClockTime(clk, NULL, &cur) == -1) { perror("ClockTime"); return 1; }
        struct sched_param q;
        int pol = SchedGet(pid, tid, &q);
        printf("thread CPU %5.1f%%   policy %s   current prio %d\n",
               (double)(cur - prev) / 1e7,
               pol == SCHED_SPORADIC ? "SPORADIC" : pol == SCHED_FIFO ? "FIFO" : "other",
               q.sched_curpriority);
        fflush(stdout);
        prev = cur;
    }
}
