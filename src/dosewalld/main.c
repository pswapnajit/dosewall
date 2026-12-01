/*
 * dosewalld - the Dosewall infusion controller (QNX OS 8.0).
 *
 * Two threads:
 *
 *   control  SCHED_FIFO 40, pinned to CPU 0. Woken every 10 ms by a timer
 *            PULSE on a private channel (timer_create + SIGEV_PULSE). Each
 *            period it applies pending commands, then for each of the five
 *            2 ms sensor samples steps the syringe drive, reads line
 *            pressure and checks the deterministic occlusion limit; it
 *            measures its own release jitter and response time, and sends a
 *            heartbeat pulse to the guardian.
 *
 *   resmgr   The main thread: a QNX resource manager at /dev/dosewall.
 *            `cat /dev/dosewall` returns live status; `echo rate 120 >
 *            /dev/dosewall` sends a command. Clients reach it with plain
 *            open/read/write, i.e. MsgSend() under the hood, so the thread
 *            serving a request runs at the CLIENT's priority (priority
 *            inheritance): the AI can't borrow priority through IPC.
 *
 * State lives in the "/dosewall" shared-memory object so that if this
 * process dies, the guardian can respawn it and dosing resumes from the
 * same delivered volume.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <process.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>

#include "dosewall.h"
#include "plant.h"

static struct dw_shm *S;
static int64_t period_ns = (int64_t)DW_PERIOD_US * 1000;
static int64_t deadline_ns = (int64_t)DW_DEADLINE_US * 1000;
static int verbose;

/* ------------------------------------------------------------------------ */
/* Control thread                                                           */
/* ------------------------------------------------------------------------ */

struct ctl_local {
    uint32_t seen_reset, seen_alarm;
    int guard_coid; uint32_t guard_pid;
    int ai_coid;    uint32_t ai_pid;
    double rate_ema;
};

static int connect_to(uint32_t pid, uint32_t chid, int *coid, uint32_t *cached_pid)
{
    if (pid == 0) return -1;
    if (*coid >= 0 && *cached_pid == pid) return *coid;
    if (*coid >= 0) ConnectDetach(*coid);
    *coid = ConnectAttach(0, (pid_t)pid, (int)chid, _NTO_SIDE_CHANNEL, 0);
    *cached_pid = (*coid >= 0) ? pid : 0;
    return *coid;
}

static void apply_commands(struct ctl_local *L, struct dw_ctl_block *c)
{
    const struct dw_cmd_block *k = &S->cmd;

    if (k->crash_req) {
        /* A hard fault: the process vanishes at once (like kill -9 or a
         * watchdog reset). abort() would also work, but the dumper keeps
         * the process alive while it writes a core file, and the guardian
         * then rightly treats it as a HANG: interlock first, respawn after. */
        dw_event(S, "dosewall", "crash requested: killing controller (pid %u)", c->pid);
        kill(getpid(), SIGKILL);
    }
    if (k->reset_gen != L->seen_reset) {
        L->seen_reset = k->reset_gen;
        c->misses = c->consec_misses = c->worst_consec = 0;
        c->lat_max_ns = c->resp_max_ns = 0;
        memset(c->hist, 0, sizeof c->hist);
        c->alarm_ns = 0; c->alarm_by[0] = 0;
        if (c->state == DW_ALARM_OCCLUSION || c->state == DW_FAILSAFE)
            c->state = DW_STOPPED;
    }
    c->rate_set_mlh = k->rate_req;
    c->vtbi_ml = k->vtbi_req;

    int alarm_new = (k->alarm_gen != L->seen_alarm);
    L->seen_alarm = k->alarm_gen;

    if (c->state == DW_ALARM_OCCLUSION || c->state == DW_FAILSAFE) {
        /* latched: only "reset" leaves an alarm state */
    } else if (alarm_new && c->state == DW_INFUSING) {
        c->state = DW_ALARM_OCCLUSION;
        c->alarm_ns = dw_now_ns();
        snprintf(c->alarm_by, sizeof c->alarm_by, "copilot");
        double lat = c->occlusion_onset_ns ? (c->alarm_ns - c->occlusion_onset_ns) / 1e9 : -1;
        dw_event(S, "dosewall", "STOP: copilot occlusion alarm p=%.2f at %.0f mmHg (%.2f s after onset)",
                 k->alarm_p, c->pressure_mmhg, lat);
    } else if (k->run_req && c->state == DW_STOPPED) {
        c->state = DW_INFUSING;
        dw_event(S, "dosewall", "infusion started at %.1f mL/h", c->rate_set_mlh);
    } else if (!k->run_req && c->state == DW_INFUSING) {
        c->state = DW_STOPPED;
        dw_event(S, "dosewall", "infusion stopped by operator");
    }
}

/* One sensor sample (2 ms): drive + sensor + deterministic checks. */
static void sample_step(struct ctl_local *L, struct dw_ctl_block *c, int publish)
{
    struct plant *pl = &S->plant;
    const double dt = DW_SAMPLE_US / 1e6;

    pl->occluded = S->cmd.occlude;
    pl->storm = S->cmd.storm;
    if (pl->occluded && !c->occlusion_onset_ns) c->occlusion_onset_ns = dw_now_ns();
    if (!pl->occluded) c->occlusion_onset_ns = 0;

    if (S->guard.motor_inhibit && c->state == DW_INFUSING) {
        c->state = DW_FAILSAFE;
        dw_event(S, "dosewall", "FAILSAFE: guardian interlock is holding the motor");
    }
    double cmd = (c->state == DW_INFUSING && !S->guard.motor_inhibit) ? c->rate_set_mlh : 0.0;

    plant_step(pl, cmd, dt);
    float p = (float)plant_pressure(pl);
    c->pressure_mmhg = p;
    c->delivered_ml = pl->delivered_ml;
    L->rate_ema += (pl->flow_mlh - L->rate_ema) * (dt / 1.0);
    c->rate_actual_mlh = (float)L->rate_ema;

    if (publish) {
        unsigned long long h = atomic_load_explicit(&S->ring.head, memory_order_relaxed);
        S->ring.p[h % DW_RING_LEN] = p;
        S->ring.occl_label[h % DW_RING_LEN] = (uint8_t)pl->occluded;
        atomic_store_explicit(&S->ring.head, h + 1, memory_order_release);
    }

    /* Deterministic backstop: classic pressure-limit occlusion alarm. */
    if (c->state == DW_INFUSING && p > c->threshold_mmhg) {
        c->state = DW_ALARM_OCCLUSION;
        c->alarm_ns = dw_now_ns();
        snprintf(c->alarm_by, sizeof c->alarm_by, "threshold");
        double lat = c->occlusion_onset_ns ? (c->alarm_ns - c->occlusion_onset_ns) / 1e9 : -1;
        dw_event(S, "dosewall", "STOP: pressure limit %.0f mmHg exceeded (%.2f s after onset)",
                 c->threshold_mmhg, lat);
    }
    if (c->state == DW_INFUSING && c->vtbi_ml > 0 && c->delivered_ml >= c->vtbi_ml) {
        c->state = DW_STOPPED;
        dw_event(S, "dosewall", "VTBI %.1f mL reached", c->vtbi_ml);
    }
}

/* One control period: consume the samples that arrived since the last one. */
static void control_step(struct ctl_local *L, struct dw_ctl_block *c, int publish)
{
    for (int64_t i = 0; i < period_ns / (DW_SAMPLE_US * 1000LL); i++) sample_step(L, c, publish);
}

static void record_timing(struct dw_ctl_block *c, int64_t lat, int64_t resp, int64_t skipped)
{
    c->lat_last_ns = lat;
    if (lat > c->lat_max_ns) c->lat_max_ns = lat;
    c->resp_last_ns = resp;
    if (resp > c->resp_max_ns) c->resp_max_ns = resp;
    long b = (long)(resp / (DW_HIST_BUCKET_US * 1000LL));
    if (b < 0) b = 0;
    if (b >= DW_HIST_BUCKETS) b = DW_HIST_BUCKETS - 1;
    c->hist[b]++;
    if (skipped > 0) c->hist[DW_HIST_BUCKETS - 1] += (uint64_t)skipped;

    uint64_t missed = (uint64_t)(skipped > 0 ? skipped : 0) + (resp > deadline_ns ? 1u : 0u);
    if (missed) {
        c->misses += missed;
        c->consec_misses += missed;
        if (c->consec_misses > c->worst_consec) c->worst_consec = c->consec_misses;
    } else {
        c->consec_misses = 0;
    }
    if (c->consec_misses >= DW_FAILSAFE_MISSES && c->state == DW_INFUSING) {
        c->state = DW_FAILSAFE;
        dw_event(S, "dosewall", "FAILSAFE: %llu consecutive deadline misses",
                 (unsigned long long)c->consec_misses);
    }
}

/* One-shot timer at absolute CLOCK_MONOTONIC time at_ns. If at_ns is already
 * past (we overran), it fires at once and the loop counts the skipped
 * periods from the clock. */
static int arm_release(timer_t tid, int64_t at_ns)
{
    struct itimerspec its = {
        .it_value = { (time_t)(at_ns / 1000000000LL), (long)(at_ns % 1000000000LL) },
    };
    return timer_settime(tid, TIMER_ABSTIME, &its, NULL);
}

static void *control_thread(void *arg)
{
    (void)arg;
    /* Share one core with the AI on purpose: this models a single-core
     * safety MCU budget and makes CPU contention real. */
    if (ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)0x1) == -1)
        perror("ThreadCtl(RUNMASK)");

    int chid = ChannelCreate(_NTO_CHF_PRIVATE);
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (chid < 0 || coid < 0) { perror("channel"); exit(1); }

    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, DW_PRIO_CONTROL, DW_PULSE_TICK, 0);
    timer_t tid;
    if (timer_create(CLOCK_MONOTONIC, &ev, &tid) == -1) { perror("timer_create"); exit(1); }

    /* Release times are t0 + k*period on CLOCK_MONOTONIC. We arm a ONE-SHOT
     * absolute timer for each release instead of a periodic one: on QNX 8.0
     * in QEMU we saw a periodic timer's expiries settle a constant 2.9 ms
     * after the grid it was started on (more than a 1 ms tick, so the grid
     * itself had shifted), and stay there. Re-arming from the ideal grid
     * every period means a late expiry can never carry over to the next. */
    int64_t now = dw_now_ns();
    int64_t t0 = (now / period_ns + 2) * period_ns;
    if (arm_release(tid, t0) == -1) { perror("timer_settime"); exit(1); }

    struct ctl_local L = { .guard_coid = -1, .ai_coid = -1 };
    struct dw_ctl_block *c = &S->ctl;
    L.seen_reset = S->cmd.reset_gen;
    L.seen_alarm = S->cmd.alarm_gen;
    L.rate_ema = S->plant.flow_mlh;
    int64_t last_k = -1;

    dw_ctl_write_begin(c);
    c->pid = (uint32_t)getpid();
    c->tid = (uint32_t)gettid();
    c->generation++;
    c->first_tick_ns = 0;
    c->period_us = (uint32_t)(period_ns / 1000);
    c->deadline_us = (uint32_t)(deadline_ns / 1000);
    c->consec_misses = 0;
    dw_ctl_write_end(c);
    dw_event(S, "dosewall", "controller gen %u up: pid %u, %u Hz, deadline %u us, state %s",
             c->generation, c->pid, (unsigned)(1000000000LL / period_ns), c->deadline_us,
             dw_state_name(c->state));

    for (;;) {
        struct _pulse pulse;
        if (MsgReceivePulse(chid, &pulse, sizeof pulse, NULL) == -1) continue;
        if (pulse.code != DW_PULSE_TICK) continue;

        int64_t wake = dw_now_ns();
        int64_t k = (wake - t0) / period_ns;
        if (k <= last_k) {                    /* early or duplicate pulse: */
            arm_release(tid, t0 + (last_k + 1) * period_ns);   /* keep the chain */
            continue;
        }
        int64_t skipped = last_k < 0 ? 0 : k - last_k - 1;
        int64_t release = t0 + k * period_ns;
        last_k = k;
        arm_release(tid, release + period_ns);   /* next release, from the grid */

        dw_ctl_write_begin(c);
        if (!c->first_tick_ns) c->first_tick_ns = wake;
        apply_commands(&L, c);
        /* Periods we never got to run still happened in the real world:
         * the drive kept moving and the sensor kept sampling. */
        for (int64_t i = 0; i < skipped && i < 1000; i++) control_step(&L, c, 1);
        control_step(&L, c, 1);
        c->ticks += (uint64_t)(skipped + 1);
        int64_t done = dw_now_ns();
        record_timing(c, wake - release, done - release, skipped);
        dw_ctl_write_end(c);

        /* Heartbeat to the guardian (fixed-priority channel on its side). */
        if (connect_to(S->guard.pid, S->guard.chid, &L.guard_coid, &L.guard_pid) >= 0) {
            if (MsgSendPulse(L.guard_coid, -1, DW_PULSE_HEARTBEAT, (int)(k & 0x7fffffff)) == -1) {
                ConnectDetach(L.guard_coid); L.guard_coid = -1; L.guard_pid = 0;
            }
        }
        /* Wake the copilot only if it is idle: never more than one pulse
         * pending, so a busy AI can't make the kernel queue grow. */
        if (atomic_exchange(&S->ai.waiting, 0) == 1) {
            if (connect_to(S->ai.pid, S->ai.chid, &L.ai_coid, &L.ai_pid) >= 0)
                if (MsgSendPulse(L.ai_coid, -1, DW_PULSE_DATA, 0) == -1) {
                    ConnectDetach(L.ai_coid); L.ai_coid = -1; L.ai_pid = 0;
                }
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------------ */
/* Resource manager: /dev/dosewall                                          */
/* ------------------------------------------------------------------------ */

static resmgr_connect_funcs_t connect_funcs;
static resmgr_io_funcs_t io_funcs;
static iofunc_attr_t dev_attr;
static char status_buf[4096];
static size_t status_len;

static size_t render_status(char *b, size_t n)
{
    struct dw_ctl_block c;
    dw_ctl_snapshot(S, &c);
    double up = (dw_now_ns() - S->boot_ns) / 1e9;
    int o = snprintf(b, n,
        "state:          %s%s%s\n"
        "rate_set_mlh:   %.1f\n"
        "rate_actual:    %.1f\n"
        "delivered_ml:   %.3f\n"
        "vtbi_ml:        %.1f\n"
        "pressure_mmhg:  %.1f (limit %.0f)\n"
        "period_us:      %u (deadline %u)\n"
        "ticks:          %llu\n"
        "deadline_miss:  %llu (worst run %llu)\n"
        "jitter_us:      last %.1f  max %.1f\n"
        "response_us:    last %.1f  max %.1f\n"
        "ai_policy:      %s (applied: %s, prio now %d)\n"
        "ai_cpu_pct:     %.1f\n"
        "ai_p_occlusion: %.3f +/- %.3f\n"
        "ai_backlog:     %llu\n"
        "guardian:       hb %llu starvations %llu restarts %llu failover_us %lld\n"
        "controller:     pid %u gen %u\n"
        "uptime_s:       %.1f\n",
        dw_state_name(c.state), c.alarm_by[0] ? " by " : "", c.alarm_by,
        c.rate_set_mlh, c.rate_actual_mlh, c.delivered_ml, c.vtbi_ml,
        c.pressure_mmhg, c.threshold_mmhg, c.period_us, c.deadline_us,
        (unsigned long long)c.ticks, (unsigned long long)c.misses,
        (unsigned long long)c.worst_consec,
        c.lat_last_ns / 1e3, c.lat_max_ns / 1e3, c.resp_last_ns / 1e3, c.resp_max_ns / 1e3,
        S->cmd.ai_policy == DW_AI_FIFO ? "fifo" : "sporadic",
        S->guard.ai_policy_applied == SCHED_SPORADIC ? "SCHED_SPORADIC" :
        S->guard.ai_policy_applied == SCHED_FIFO ? "SCHED_FIFO" : "?",
        S->guard.ai_prio_now, S->guard.ai_cpu_pct,
        S->ai.p_occlusion, S->ai.uncertainty, (unsigned long long)S->ai.backlog,
        (unsigned long long)S->guard.heartbeats, (unsigned long long)S->guard.starvations,
        (unsigned long long)S->guard.restarts, (long long)S->guard.last_failover_us,
        c.pid, c.generation, up);
    return o < 0 ? 0 : ((size_t)o >= n ? n - 1 : (size_t)o);
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (status != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;

    if (ocb->offset == 0) status_len = render_status(status_buf, sizeof status_buf);
    size_t off = (size_t)ocb->offset;
    size_t n = off < status_len ? status_len - off : 0;
    if (n > msg->i.nbytes) n = msg->i.nbytes;
    _IO_SET_READ_NBYTES(ctp, n);
    if (n == 0) return _RESMGR_NPARTS(0);
    SETIOV(ctp->iov, status_buf + off, n);
    ocb->offset += n;
    ocb->attr->flags |= IOFUNC_ATTR_ATIME | IOFUNC_ATTR_DIRTY_TIME;
    return _RESMGR_NPARTS(1);
}

static int handle_line(const char *line)
{
    struct dw_cmd c;
    struct dw_cmd_block *k = &S->cmd;
    switch (dw_parse_cmd(line, &c)) {
    case DW_CMD_START:   k->run_req = 1; break;
    case DW_CMD_STOP:    k->run_req = 0; break;
    case DW_CMD_RATE:    k->rate_req = c.value; break;
    case DW_CMD_VTBI:    k->vtbi_req = c.value; break;
    case DW_CMD_OCCLUDE: k->occlude = c.flag;
        dw_event(S, "resmgr", "fault injection: occlusion %s", c.flag ? "ON" : "off"); break;
    case DW_CMD_STORM:   k->storm = c.flag;
        dw_event(S, "resmgr", "fault injection: AI storm %s", c.flag ? "ON" : "off"); break;
    case DW_CMD_AI:      k->ai_policy = c.flag;
        dw_event(S, "resmgr", "AI policy -> %s", c.flag == DW_AI_FIFO ? "FIFO (no budget)" : "SPORADIC (budgeted)"); break;
    case DW_CMD_ALARM:   k->alarm_p = c.value; k->alarm_gen++; break;
    case DW_CMD_RESET:   k->reset_gen++; k->run_req = 0; k->occlude = 0;
        dw_event(S, "resmgr", "reset: alarms cleared, pump stopped"); break;
    case DW_CMD_CRASH:   k->crash_req = 1; break;
    case DW_CMD_ESCAPE:  k->escape_gen++;
        dw_event(S, "resmgr", "fault injection: AI runtime will try to escape its budget"); break;
    default:             return EINVAL;
    }
    k->gen++;
    return EOK;
}

static int io_write(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_write_verify(ctp, msg, ocb, NULL);
    if (status != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;

    size_t nbytes = _IO_WRITE_GET_NBYTES(msg);
    char buf[256];
    if (nbytes >= sizeof buf) return E2BIG;
    if (resmgr_msgget(ctp, buf, nbytes, sizeof(msg->i)) == -1) return errno;
    buf[nbytes] = 0;

    /* Accept several newline-separated commands in one write. */
    char *save = NULL;
    for (char *line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        if (!*line) continue;
        int rc = handle_line(line);
        if (rc != EOK) return rc;
    }
    _IO_SET_WRITE_NBYTES(ctp, nbytes);
    if (nbytes) ocb->attr->flags |= IOFUNC_ATTR_MTIME | IOFUNC_ATTR_CTIME;
    return _RESMGR_NPARTS(0);
}

static void usage(const char *argv0)
{
    fprintf(stderr, "usage: %s [-p period_us] [-d deadline_us] [-v]\n", argv0);
    exit(2);
}

int main(int argc, char **argv)
{
    int opt;
    while ((opt = getopt(argc, argv, "p:d:v")) != -1) {
        switch (opt) {
        case 'p': period_ns = strtoll(optarg, NULL, 10) * 1000; break;
        case 'd': deadline_ns = strtoll(optarg, NULL, 10) * 1000; break;
        case 'v': verbose = 1; break;
        default: usage(argv[0]);
        }
    }
    if (period_ns < DW_SAMPLE_US * 1000LL || period_ns % (DW_SAMPLE_US * 1000LL) ||
        deadline_ns <= 0 || deadline_ns > period_ns) usage(argv[0]);

    S = dw_shm_open(1);
    if (!S) { perror("shm " DW_SHM_NAME); return 1; }

    S->cmd.crash_req = 0;   /* a respawned controller must not re-crash */

    /* Control thread: explicit SCHED_FIFO at DW_PRIO_CONTROL. */
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setinheritsched(&a, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&a, SCHED_FIFO);
    struct sched_param sp = { .sched_priority = DW_PRIO_CONTROL };
    pthread_attr_setschedparam(&a, &sp);
    pthread_t th;
    int rc = pthread_create(&th, &a, control_thread, NULL);
    if (rc != 0) { fprintf(stderr, "pthread_create: %s\n", strerror(rc)); return 1; }
    pthread_setname_np(th, "dw-control");

    /* Resource manager on the main thread. */
    sp.sched_priority = DW_PRIO_RESMGR;
    pthread_setschedparam(pthread_self(), SCHED_RR, &sp);

    dispatch_t *dpp = dispatch_create();
    if (!dpp) { perror("dispatch_create"); return 1; }
    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof rattr);
    rattr.nparts_max = 1;
    rattr.msg_max_size = 2048;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.read = io_read;
    io_funcs.write = io_write;
    iofunc_attr_init(&dev_attr, S_IFNAM | 0666, NULL, NULL);
    if (resmgr_attach(dpp, &rattr, DW_DEV_PATH, _FTYPE_ANY, 0,
                      &connect_funcs, &io_funcs, &dev_attr) == -1) {
        perror("resmgr_attach " DW_DEV_PATH);
        return 1;
    }
    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    if (verbose) fprintf(stderr, "dosewalld: serving %s\n", DW_DEV_PATH);
    for (;;) {
        dispatch_context_t *c2 = dispatch_block(ctp);
        if (!c2) { if (errno == EINTR) continue; perror("dispatch_block"); return 1; }
        ctp = c2;
        dispatch_handler(ctp);
    }
}
