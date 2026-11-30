/*
 * guardian - Dosewall's independent supervisor (QNX OS 8.0).
 *
 * A separate process, so a fault in the controller or the AI can't take it
 * down (microkernel isolation: separate address spaces, no shared locks).
 * It runs at the highest priority in the system and has three jobs:
 *
 *  1. WATCHDOG. The control thread sends a heartbeat pulse every period.
 *     The guardian's channel is created with _NTO_CHF_DISCONNECT, so when
 *     the controller process dies for any reason the KERNEL sends the
 *     guardian a _PULSE_CODE_DISCONNECT pulse: no waiting for a timeout.
 *     The guardian also checks every 2 ms (its own timer pulse):
 *       - controller process gone  -> respawn it (posix_spawn); dosing
 *         resumes from the state kept in shared memory. We measure the gap.
 *       - controller alive but silent for DW_HB_TIMEOUT_TICKS periods
 *         (starved or hung) -> drop the motor-enable interlock and latch
 *         FAILSAFE. Safe, but therapy stops until an operator resets.
 *
 *  2. SCHEDULING SUPERVISOR. The AI never chooses its own scheduling. The
 *     guardian imposes it from outside with SchedSet():
 *       - "sporadic": SCHED_SPORADIC, priority 45 for at most 1 ms in every
 *         10 ms, then priority 5. QNX OS 8.0 has no adaptive partitioning;
 *         a sporadic server is the 8.0-native way to cap a high-priority
 *         thread, and it needs no cooperation from the AI.
 *       - "fifo": plain SCHED_FIFO 45, no budget (the naive configuration).
 *
 *     It re-reads the AI's policy with SchedGet() on every 2 ms check and
 *     re-imposes it if the AI changed it itself (tamper detection).
 *
 *  3. CPU ACCOUNTING. It reads the AI and control threads' CPU-time clocks
 *     (ClockId(pid, tid) + ClockTime) to show the budget being enforced.
 *
 * Its channel is created with _NTO_CHF_FIXED_PRIORITY so that receiving a
 * pulse never changes the guardian's own priority.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>

#include "dosewall.h"

extern char **environ;

static struct dw_shm *S;
static const char *ctl_path = "/system/bin/dosewalld";
static int64_t check_ns = 2000000;          /* 2 ms */
static long ai_budget_us = DW_AI_BUDGET_US, ai_repl_us = DW_AI_PERIOD_US;

struct cpu_meter { uint32_t pid, tid; clockid_t clk; uint64_t last_ns; int64_t last_wall; };

static float cpu_pct(struct cpu_meter *m, uint32_t pid, uint32_t tid)
{
    if (!pid || !tid) return 0;
    if (m->pid != pid || m->tid != tid) {
        m->pid = pid; m->tid = tid;
        m->clk = ClockId((pid_t)pid, (int)tid);
        m->last_ns = 0; m->last_wall = 0;
        if (m->clk == -1) { m->pid = 0; return 0; }
    }
    uint64_t t = 0;
    if (ClockTime(m->clk, NULL, &t) == -1) { m->pid = 0; return 0; }
    int64_t w = dw_now_ns();
    float pct = 0;
    if (m->last_wall && w > m->last_wall)
        pct = (float)(100.0 * (double)(t - m->last_ns) / (double)(w - m->last_wall));
    m->last_ns = t; m->last_wall = w;
    return pct;
}

static int apply_ai_policy(uint32_t pid, uint32_t tid, int policy)
{
    struct sched_param p;
    memset(&p, 0, sizeof p);
    p.sched_priority = DW_PRIO_AI_HIGH;
    int pol = SCHED_FIFO;
    if (policy == DW_AI_SPORADIC) {
        pol = SCHED_SPORADIC;
        p.sched_ss_low_priority = DW_PRIO_AI_LOW;
        p.sched_ss_max_repl = 8;
        p.sched_ss_repl_period.tv_sec = 0;
        p.sched_ss_repl_period.tv_nsec = ai_repl_us * 1000L;
        p.sched_ss_init_budget.tv_sec = 0;
        p.sched_ss_init_budget.tv_nsec = ai_budget_us * 1000L;
    }
    if (SchedSet((pid_t)pid, (int)tid, pol, &p) == -1) return -1;
    return 0;
}

static pid_t spawn_controller(void)
{
    char *argv[] = { (char *)ctl_path, NULL };
    pid_t pid;
    int rc = posix_spawn(&pid, ctl_path, NULL, NULL, argv, environ);
    if (rc != 0) {
        dw_event(S, "guardian", "spawn %s failed: %s", ctl_path, strerror(rc));
        return -1;
    }
    return pid;
}

static int alive(uint32_t pid) { return pid && (kill((pid_t)pid, 0) == 0 || errno != ESRCH); }

int main(int argc, char **argv)
{
    int opt;
    while ((opt = getopt(argc, argv, "c:b:T:")) != -1) {
        if (opt == 'c') ctl_path = optarg;
        else if (opt == 'b') ai_budget_us = atol(optarg);
        else if (opt == 'T') ai_repl_us = atol(optarg);
        else {
            fprintf(stderr, "usage: %s [-c dosewalld] [-b ai_budget_us] [-T ai_repl_period_us]\n", argv[0]);
            return 2;
        }
    }
    if (ai_budget_us <= 0 || ai_repl_us <= ai_budget_us || ai_repl_us >= 1000000) {
        fprintf(stderr, "guardian: need 0 < budget < replenishment period < 1 s\n");
        return 2;
    }
    signal(SIGCHLD, SIG_IGN);             /* children are reaped automatically */

    struct sched_param sp = { .sched_priority = DW_PRIO_GUARDIAN };
    if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) != 0)
        fprintf(stderr, "guardian: cannot raise priority\n");

    S = dw_shm_open(1);
    if (!S) { perror("shm"); return 1; }

    /* Not _NTO_CHF_PRIVATE: other processes must be able to connect. */
    int chid = ChannelCreate(_NTO_CHF_FIXED_PRIORITY | _NTO_CHF_DISCONNECT);
    int self = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (chid < 0 || self < 0) { perror("channel"); return 1; }
    /* Others reach us by pid + chid published in shared memory (name_attach()
     * would be the usual discovery route, but it can't make a fixed-priority
     * channel). */
    S->guard.chid = (uint32_t)chid;
    S->guard.pid = (uint32_t)getpid();
    S->guard.motor_inhibit = 0;
    S->guard.ai_budget_us = (uint32_t)ai_budget_us;
    S->guard.ai_repl_us = (uint32_t)ai_repl_us;

    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, self, DW_PRIO_GUARDIAN, DW_PULSE_CHECK, 0);
    timer_t tm;
    timer_create(CLOCK_MONOTONIC, &ev, &tm);
    struct itimerspec its = { { 0, (long)check_ns }, { 0, (long)check_ns } };
    timer_settime(tm, 0, &its, NULL);

    dw_event(S, "guardian", "up: pid %d prio %d, watchdog %d ms, AI budget %ld us per %ld us",
             getpid(), DW_PRIO_GUARDIAN, DW_HB_TIMEOUT_TICKS * DW_PERIOD_US / 1000,
             ai_budget_us, ai_repl_us);

    int64_t last_hb = dw_now_ns();
    int64_t gap_start = 0;            /* last heartbeat of a controller that died */
    uint32_t gen_before = S->ctl.generation;
    int64_t spawned_at = 0;
    uint32_t seen_reset = S->cmd.reset_gen;
    uint32_t ai_pid = 0, ai_tid = 0; int ai_policy = -1;
    struct cpu_meter m_ai = {0}, m_ctl = {0};
    unsigned checks = 0;
    int ctl_lost = 0;                 /* kernel said the controller disconnected */

    if (!alive(S->ctl.pid)) {
        spawn_controller();
        spawned_at = dw_now_ns();
    }

    for (;;) {
        struct _pulse p;
        if (MsgReceivePulse(chid, &p, sizeof p, NULL) == -1) continue;
        int64_t now = dw_now_ns();

        if (p.code == DW_PULSE_HEARTBEAT) {
            S->guard.heartbeats++;
            last_hb = now;
            continue;
        }
        if (p.code == _PULSE_CODE_DISCONNECT) {
            /* The only client of this channel is the controller: all its
             * connections are gone, i.e. the process exited or was killed. */
            ConnectDetach(p.scoid);
            ctl_lost = 1;
            dw_event(S, "guardian", "kernel: controller pid %u disconnected (%.1f ms after its last heartbeat)",
                     S->ctl.pid, (now - last_hb) / 1e6);
        } else if (p.code != DW_PULSE_CHECK) {
            continue;
        }
        checks++;

        /* Operator reset releases the interlock. */
        if (S->cmd.reset_gen != seen_reset) {
            seen_reset = S->cmd.reset_gen;
            if (S->guard.motor_inhibit)
                dw_event(S, "guardian", "interlock released by operator reset");
            S->guard.motor_inhibit = 0;
        }

        /* Failover bookkeeping: a new controller generation has ticked. */
        if (gap_start && S->ctl.generation != gen_before && S->ctl.first_tick_ns) {
            S->guard.last_failover_us = (S->ctl.first_tick_ns - gap_start) / 1000;
            dw_event(S, "guardian", "controller gen %u ticking again: control gap %.1f ms",
                     S->ctl.generation, S->guard.last_failover_us / 1000.0);
            gap_start = 0;
            gen_before = S->ctl.generation;
        }

        int64_t silent = now - last_hb;
        int64_t timeout = (int64_t)DW_HB_TIMEOUT_TICKS * S->ctl.period_us * 1000;
        int gone = (ctl_lost || silent > timeout) && !alive(S->ctl.pid);
        if (gone && now - spawned_at > 20000000LL) {
            gap_start = last_hb;
            gen_before = S->ctl.generation;
            S->guard.restarts++;
            dw_event(S, "guardian", "controller pid %u is GONE (%.1f ms silent): respawning",
                     S->ctl.pid, silent / 1e6);
            spawn_controller();
            spawned_at = now;
            last_hb = now;
            ctl_lost = 0;
        } else if (silent > timeout && now - spawned_at > 200000000LL && alive(S->ctl.pid)) {
            if (!S->guard.motor_inhibit && S->ctl.state == DW_INFUSING) {
                S->guard.motor_inhibit = 1;
                S->guard.inhibit_ns = now;
                S->guard.starvations++;
                dw_event(S, "guardian", "controller STARVED (%.1f ms without heartbeat): motor interlock OFF",
                         silent / 1e6);
            }
        }

        /* Every check (2 ms): impose the AI's scheduling, and re-impose it if
         * the AI changed it itself (tamper detection). Every 250 ms: CPU use. */
        {
            uint32_t pid = S->ai.pid, tid = S->ai.tid;
            int want = S->cmd.ai_policy;
            int want_pol = want == DW_AI_SPORADIC ? SCHED_SPORADIC : SCHED_FIFO;
            if (pid && alive(pid)) {
                struct sched_param q;
                int pol = SchedGet((pid_t)pid, (int)tid, &q);
                int changed_cfg = (pid != ai_pid || tid != ai_tid || want != ai_policy);
                int tampered = !changed_cfg && pol != -1 && pol != want_pol;
                if (changed_cfg || tampered) {
                    if (apply_ai_policy(pid, tid, want) == 0) {
                        if (tampered) {
                            S->guard.tamper_reverts++;
                            dw_event(S, "guardian", "AI changed its own scheduling (policy %d): re-imposed %s",
                                     pol, want == DW_AI_SPORADIC ? "SCHED_SPORADIC" : "SCHED_FIFO");
                        } else {
                            dw_event(S, "guardian", "AI pid %u tid %u -> %s", pid, tid,
                                     want == DW_AI_SPORADIC ? "SCHED_SPORADIC 45->5 (budgeted)" :
                                                              "SCHED_FIFO 45, no budget");
                        }
                    } else {
                        dw_event(S, "guardian", "SchedSet on AI failed: %s", strerror(errno));
                    }
                    ai_pid = pid; ai_tid = tid; ai_policy = want;
                    pol = SchedGet((pid_t)pid, (int)tid, &q);
                }
                if (pol != -1) {
                    S->guard.ai_policy_applied = pol;
                    S->guard.ai_prio_now = q.sched_curpriority;
                }
            }
        }
        if (checks % 125 == 0) {
            uint32_t pid = S->ai.pid, tid = S->ai.tid;
            S->guard.ai_cpu_pct = cpu_pct(&m_ai, pid, tid);
            S->guard.ctl_cpu_pct = cpu_pct(&m_ctl, S->ctl.pid, S->ctl.tid);
        }
    }
}
