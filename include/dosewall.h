/*
 * dosewall.h - shared definitions for the Dosewall infusion-pump controller.
 *
 * Every Dosewall process (dosewalld, guardian, copilotd, dashd) maps one
 * shared-memory object, "/dosewall", laid out as struct dw_shm below.
 * Ownership rule: each block of fields has exactly ONE writer process.
 * Readers that need a consistent view of the controller block use the
 * seqlock in dw_ctl_begin_read()/dw_ctl_retry().
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DOSEWALL_H
#define DOSEWALL_H

#include <stdint.h>
#include <stdatomic.h>
#include "plant.h"

#define DW_SHM_NAME        "/dosewall"
#define DW_DEV_PATH        "/dev/dosewall"      /* resource manager path   */
#define DW_GUARDIAN_NAME   "dosewall-guardian"  /* name_attach() channel   */
#define DW_COPILOT_NAME    "dosewall-copilot"   /* name_attach() channel   */
#define DW_MAGIC           0x444f5357u          /* "DOSW"                  */
#define DW_VERSION         3u

/* ---- Scheduling plan (QNX priorities, 1..63 for user threads) ------------ */
#define DW_PRIO_GUARDIAN        50  /* watchdog + scheduling supervisor        */
#define DW_PRIO_AI_HIGH         45  /* copilot while it has sporadic budget    */
#define DW_PRIO_CONTROL         40  /* 100 Hz dosing loop                      */
#define DW_PRIO_RESMGR          20  /* /dev/dosewall (inherits client prio)    */
#define DW_PRIO_DASH            10  /* HTTP dashboard                          */
#define DW_PRIO_AI_LOW           5  /* copilot after its budget is spent       */

/* Sporadic server defaults for the AI: 1 ms of high priority every 10 ms.
 * QNX enforces the budget at clock-tick (1 ms) granularity, so the control
 * loop can be held off for up to about budget + 1 tick. */
#define DW_AI_BUDGET_US       1000
#define DW_AI_PERIOD_US      10000

/* ---- Control loop timing ------------------------------------------------- */
/* The pressure sensor is sampled at 500 Hz (an ADC with a small FIFO); the
 * control task runs at 100 Hz and consumes the 5 new samples each period.
 * Why not run the task at 500 Hz? QNX OS 8.0 timers expire on the 1 ms
 * system tick (ClockPeriod() can't change it on 8.0), and under QEMU on a
 * cloud VM the tick phase wanders: a 2 ms timer measured 0-1.1 ms late and
 * 1.2-4 ms between wakeups even on an idle target (see results/). A 10 ms
 * period with a 5 ms deadline leaves honest margin for that. */
#define DW_SAMPLE_US          2000  /* sensor sample period: 500 Hz            */
#define DW_PERIOD_US         10000  /* control task: 100 Hz                    */
#define DW_DEADLINE_US        5000  /* must finish within 5 ms of release      */
#define DW_HB_TIMEOUT_TICKS      5  /* guardian: 5 missed heartbeats = fault   */
#define DW_FAILSAFE_MISSES      10  /* controller: 10 misses in a row = stop   */

/* Response-time histogram: 100 us buckets, 0..10 ms, last is overflow. */
#define DW_HIST_BUCKET_US      100
#define DW_HIST_BUCKETS        101

/* Pressure samples published for the AI (one per sensor sample). */
#define DW_RING_LEN           4096
#define DW_WINDOW               64  /* samples per AI inference window        */

#define DW_EVENTS               24
#define DW_EVENT_LEN           112

/* Pulse codes (must be > _PULSE_CODE_MINAVAIL on QNX). */
#define DW_PULSE_TICK          1
#define DW_PULSE_HEARTBEAT     2
#define DW_PULSE_DATA          3
#define DW_PULSE_CHECK         4

enum dw_pump_state {
    DW_STOPPED = 0,
    DW_INFUSING,
    DW_ALARM_OCCLUSION,   /* stopped because an occlusion was detected       */
    DW_FAILSAFE,          /* stopped because timing could not be guaranteed   */
};

enum dw_ai_policy {
    DW_AI_SPORADIC = 0,   /* budgeted: SCHED_SPORADIC imposed by guardian     */
    DW_AI_FIFO,           /* unbudgeted: plain SCHED_FIFO at the same priority */
};

struct dw_ctl_block {          /* writer: dosewalld control thread */
    atomic_uint seq;            /* seqlock: odd while being written */
    uint32_t pid;               /* controller pid                   */
    uint32_t tid;               /* control thread id                */
    uint32_t generation;        /* incremented by each controller start */
    int64_t  first_tick_ns;     /* first period of this generation   */
    uint32_t period_us, deadline_us;
    uint64_t ticks;             /* control periods elapsed          */
    uint64_t misses;            /* periods that finished late or were skipped */
    uint64_t consec_misses, worst_consec;
    int64_t  lat_last_ns;       /* release jitter of the last period */
    int64_t  lat_max_ns;
    int64_t  resp_last_ns;      /* release -> completion of the last period */
    int64_t  resp_max_ns;
    uint64_t hist[DW_HIST_BUCKETS];  /* response-time histogram */
    int32_t  state;             /* enum dw_pump_state */
    float    rate_set_mlh;      /* programmed rate, mL/h             */
    float    rate_actual_mlh;   /* delivered rate over last second   */
    double   delivered_ml;      /* total volume delivered            */
    double   vtbi_ml;           /* volume to be infused (0 = none)   */
    float    pressure_mmhg;     /* simulated downstream line pressure */
    float    threshold_mmhg;    /* deterministic occlusion alarm limit */
    int64_t  occlusion_onset_ns;/* when the simulated occlusion began, 0 = none */
    int64_t  alarm_ns;          /* when the pump stopped for occlusion */
    char     alarm_by[16];      /* "copilot" or "threshold"            */
};

/* Commands are written by the resource manager thread and applied by the
 * control thread at the next period boundary - never in the middle of one. */
struct dw_cmd_block {          /* writer: dosewalld resource manager */
    int32_t  ai_policy;         /* enum dw_ai_policy, applied by guardian */
    int32_t  storm;             /* 1 = patient-motion transients -> AI overload */
    int32_t  occlude;           /* 1 = simulate a downstream occlusion       */
    int32_t  run_req;           /* 1 = infuse, 0 = stop                       */
    float    rate_req;          /* mL/h                                       */
    float    vtbi_req;          /* mL, 0 = unlimited                          */
    uint32_t reset_gen;         /* bumped by "reset" (clears alarms + stats)  */
    uint32_t alarm_gen;         /* bumped by "alarm" from the copilot         */
    float    alarm_p;           /* model confidence that raised the alarm     */
    int32_t  crash_req;         /* 1 = controller aborts (failover demo)      */
    uint32_t escape_gen;        /* bumped by "ai escape": AI raises its own priority */
    uint32_t gen;               /* bumped on every accepted command           */
};

/* Parsed form of one line written to /dev/dosewall. */
enum dw_cmd_kind {
    DW_CMD_BAD = 0, DW_CMD_START, DW_CMD_STOP, DW_CMD_RATE, DW_CMD_VTBI,
    DW_CMD_OCCLUDE, DW_CMD_STORM, DW_CMD_AI, DW_CMD_ALARM, DW_CMD_RESET,
    DW_CMD_CRASH, DW_CMD_ESCAPE,
};
struct dw_cmd { int kind; float value; int flag; };
int dw_parse_cmd(const char *line, struct dw_cmd *out);

struct dw_ai_block {           /* writer: copilotd */
    uint32_t pid, tid;
    uint32_t chid;              /* copilot's fixed-priority channel */
    uint64_t alarms;
    uint64_t windows;           /* inference windows evaluated */
    uint64_t passes;            /* forward passes (MC dropout) */
    uint64_t backlog;           /* samples waiting to be analysed */
    uint64_t skipped;           /* stale windows dropped to stay current */
    atomic_int waiting;         /* 1 while blocked in MsgReceive for new data */
    float    p_occlusion;       /* latest model output */
    float    uncertainty;       /* std-dev across MC passes */
    int64_t  last_infer_ns;     /* wall time of last window */
    int64_t  infer_cost_ns;     /* CPU cost of the last window */
};

struct dw_guard_block {        /* writer: guardian */
    uint32_t pid;
    uint64_t heartbeats;
    uint64_t starvations;       /* controller alive but silent */
    uint64_t tamper_reverts;    /* AI changed its own scheduling; guardian undid it */
    uint64_t restarts;          /* controller died and was respawned */
    int64_t  last_failover_us;  /* detection -> new controller's first tick */
    uint32_t chid;              /* guardian's fixed-priority channel */
    int32_t  ai_policy_applied; /* what SchedGet() reports for the AI thread */
    int32_t  ai_prio_now;       /* current effective priority of the AI thread */
    int32_t  motor_inhibit;     /* simulated hardware interlock: motor enable low */
    int64_t  inhibit_ns;
    uint32_t ai_budget_us, ai_repl_us; /* sporadic budget the guardian imposes */
    float    ai_cpu_pct;        /* AI thread CPU share, from its thread CPU clock */
    float    ctl_cpu_pct;       /* control thread CPU share */
};

struct dw_ring {               /* writer: dosewalld control thread */
    atomic_ullong head;         /* total samples written */
    float    p[DW_RING_LEN];
    uint8_t  occl_label[DW_RING_LEN]; /* ground truth, for evaluation only */
};

struct dw_shm {
    uint32_t magic, version;
    int64_t  boot_ns;
    struct plant plant;         /* simulated hardware: survives a controller crash */
    struct dw_ctl_block   ctl;
    struct dw_cmd_block   cmd;
    struct dw_ai_block    ai;
    struct dw_guard_block guard;
    struct dw_ring        ring;
    atomic_uint ev_head;
    char events[DW_EVENTS][DW_EVENT_LEN];
};

/* ---- helpers shared by all processes (header-only) ----------------------- */
#include <time.h>
#include <stdio.h>
#include <stdarg.h>

static inline int64_t dw_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static inline void dw_ctl_write_begin(struct dw_ctl_block *c)
{
    atomic_fetch_add_explicit(&c->seq, 1, memory_order_acq_rel);
    atomic_thread_fence(memory_order_release);
}

static inline void dw_ctl_write_end(struct dw_ctl_block *c)
{
    atomic_thread_fence(memory_order_release);
    atomic_fetch_add_explicit(&c->seq, 1, memory_order_acq_rel);
}

/* Copy the controller block consistently. Returns number of retries. */
static inline int dw_ctl_snapshot(const struct dw_shm *s, struct dw_ctl_block *out)
{
    int tries = 0;
    for (;;) {
        unsigned a = atomic_load_explicit(&((struct dw_shm *)s)->ctl.seq, memory_order_acquire);
        if (a & 1u) { tries++; continue; }
        __builtin_memcpy(out, &s->ctl, sizeof *out);
        atomic_thread_fence(memory_order_acquire);
        unsigned b = atomic_load_explicit(&((struct dw_shm *)s)->ctl.seq, memory_order_acquire);
        if (a == b) return tries;
        if (++tries > 1000) return tries;   /* writer starved: accept a torn copy */
    }
}

static inline void dw_event(struct dw_shm *s, const char *who, const char *fmt, ...)
{
    unsigned i = atomic_fetch_add(&s->ev_head, 1) % DW_EVENTS;
    int64_t t = dw_now_ns() - s->boot_ns;
    int n = snprintf(s->events[i], DW_EVENT_LEN, "%7.3f %-8s ",
                     (double)t / 1e9, who);
    va_list ap;
    va_start(ap, fmt);
    if (n > 0 && n < DW_EVENT_LEN)
        vsnprintf(s->events[i] + n, DW_EVENT_LEN - n, fmt, ap);
    va_end(ap);
}

const char *dw_state_name(int state);
struct dw_shm *dw_shm_open(int create);

#endif /* DOSEWALL_H */
