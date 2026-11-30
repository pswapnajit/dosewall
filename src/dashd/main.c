/*
 * dashd - Dosewall's live dashboard, served from the QNX target itself.
 *
 *   GET  /            the single-page dashboard (web/index.html, embedded)
 *   GET  /api/state   JSON snapshot of the shared-memory telemetry
 *   POST /api/cmd     body is one command line, forwarded to /dev/dosewall
 *
 * Runs at priority 10, far below everything safety-related. A slow browser
 * can never delay the pump: dashd only reads shared memory, and its
 * commands reach the resource manager at dashd's own (low) priority.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/utsname.h>
#include <sys/syspage.h>

#include "dosewall.h"
#include "index_html.h"     /* generated from web/index.html by tools/embed.py */

static struct dw_shm *S;

struct buf { char *p; size_t len, cap; };

static void bprintf(struct buf *b, const char *fmt, ...)
{
    va_list ap;
    for (;;) {
        va_start(ap, fmt);
        int n = vsnprintf(b->p + b->len, b->cap - b->len, fmt, ap);
        va_end(ap);
        if (n < 0) return;
        if (b->len + (size_t)n < b->cap) { b->len += (size_t)n; return; }
        size_t nc = b->cap * 2 + (size_t)n;
        char *np = realloc(b->p, nc);
        if (!np) return;
        b->p = np; b->cap = nc;
    }
}

static void json_str(struct buf *b, const char *s)
{
    bprintf(b, "\"");
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') bprintf(b, "\\%c", c);
        else if (c < 0x20) bprintf(b, "\\u%04x", c);
        else bprintf(b, "%c", c);
    }
    bprintf(b, "\"");
}

static void render_state(struct buf *b)
{
    struct dw_ctl_block c;
    dw_ctl_snapshot(S, &c);
    struct utsname u;
    uname(&u);
    double now = (dw_now_ns() - S->boot_ns) / 1e9;

    bprintf(b, "{\"t\":%.3f,\"os\":{\"sysname\":", now);
    json_str(b, u.sysname);
    bprintf(b, ",\"release\":"); json_str(b, u.release);
    bprintf(b, ",\"machine\":"); json_str(b, u.machine);
    bprintf(b, ",\"cpus\":%d},", _syspage_ptr->num_cpu);

    bprintf(b, "\"ctl\":{\"state\":\"%s\",\"alarm_by\":", dw_state_name(c.state));
    json_str(b, c.alarm_by);
    bprintf(b, ",\"rate_set\":%.2f,\"rate_actual\":%.2f,\"delivered\":%.4f,\"vtbi\":%.2f,"
               "\"pressure\":%.2f,\"limit\":%.1f,\"period_us\":%u,\"deadline_us\":%u,"
               "\"ticks\":%llu,\"misses\":%llu,\"worst_run\":%llu,\"lat_us\":%.1f,\"lat_max_us\":%.1f,"
               "\"resp_us\":%.1f,\"resp_max_us\":%.1f,\"pid\":%u,\"gen\":%u,"
               "\"occluded\":%d,\"onset_age\":%.3f,\"alarm_after\":%.3f,\"sample_us\":%d,\"hist_bucket_us\":%d,\"hist\":[",
            c.rate_set_mlh, c.rate_actual_mlh, c.delivered_ml, c.vtbi_ml,
            c.pressure_mmhg, c.threshold_mmhg, c.period_us, c.deadline_us,
            (unsigned long long)c.ticks, (unsigned long long)c.misses,
            (unsigned long long)c.worst_consec, c.lat_last_ns / 1e3, c.lat_max_ns / 1e3,
            c.resp_last_ns / 1e3, c.resp_max_ns / 1e3, c.pid, c.generation,
            S->cmd.occlude,
            c.occlusion_onset_ns ? (dw_now_ns() - c.occlusion_onset_ns) / 1e9 : -1.0,
            (c.alarm_ns && c.occlusion_onset_ns) ? (c.alarm_ns - c.occlusion_onset_ns) / 1e9 : -1.0,
            DW_SAMPLE_US, DW_HIST_BUCKET_US);
    for (int i = 0; i < DW_HIST_BUCKETS; i++)
        bprintf(b, "%s%llu", i ? "," : "", (unsigned long long)c.hist[i]);
    bprintf(b, "]},");

    bprintf(b, "\"cmd\":{\"ai_policy\":\"%s\",\"storm\":%d,\"occlude\":%d,\"run\":%d},",
            S->cmd.ai_policy == DW_AI_FIFO ? "fifo" : "sporadic", S->cmd.storm,
            S->cmd.occlude, S->cmd.run_req);

    bprintf(b, "\"ai\":{\"pid\":%u,\"windows\":%llu,\"passes\":%llu,\"backlog\":%llu,"
               "\"skipped\":%llu,\"p\":%.4f,\"sd\":%.4f,\"cost_ms\":%.3f,\"age\":%.3f,\"alarms\":%llu},",
            S->ai.pid, (unsigned long long)S->ai.windows, (unsigned long long)S->ai.passes,
            (unsigned long long)S->ai.backlog, (unsigned long long)S->ai.skipped,
            S->ai.p_occlusion, S->ai.uncertainty, S->ai.infer_cost_ns / 1e6,
            S->ai.last_infer_ns ? (dw_now_ns() - S->ai.last_infer_ns) / 1e9 : -1.0,
            (unsigned long long)S->ai.alarms);

    const char *pol = S->guard.ai_policy_applied == SCHED_SPORADIC ? "SCHED_SPORADIC" :
                      S->guard.ai_policy_applied == SCHED_FIFO ? "SCHED_FIFO" :
                      S->guard.ai_policy_applied == SCHED_RR ? "SCHED_RR" : "other";
    bprintf(b, "\"guard\":{\"tamper\":%llu,\"pid\":%u,\"hb\":%llu,\"starvations\":%llu,\"restarts\":%llu,"
               "\"failover_ms\":%.2f,\"inhibit\":%d,\"ai_policy\":\"%s\",\"ai_prio\":%d,"
               "\"ai_cpu\":%.1f,\"ctl_cpu\":%.1f,\"budget_us\":%u,\"repl_us\":%u},",
            (unsigned long long)S->guard.tamper_reverts, S->guard.pid, (unsigned long long)S->guard.heartbeats,
            (unsigned long long)S->guard.starvations, (unsigned long long)S->guard.restarts,
            S->guard.last_failover_us / 1000.0, S->guard.motor_inhibit, pol,
            S->guard.ai_prio_now, S->guard.ai_cpu_pct, S->guard.ctl_cpu_pct,
            S->guard.ai_budget_us, S->guard.ai_repl_us);

    /* recent pressure, decimated x8 (last ~4 s) */
    unsigned long long head = atomic_load(&S->ring.head);
    bprintf(b, "\"pressure\":[");
    int first = 1;
    for (long long i = (long long)head - 2048; i < (long long)head; i += 8) {
        if (i < 0) continue;
        bprintf(b, "%s%.1f", first ? "" : ",", S->ring.p[i % DW_RING_LEN]);
        first = 0;
    }
    bprintf(b, "],\"events\":[");
    unsigned eh = atomic_load(&S->ev_head);
    first = 1;
    for (unsigned i = eh > DW_EVENTS ? eh - DW_EVENTS : 0; i < eh; i++) {
        const char *e = S->events[i % DW_EVENTS];
        if (!*e) continue;
        if (!first) bprintf(b, ",");
        json_str(b, e);
        first = 0;
    }
    bprintf(b, "]}");
}

static void send_all(int fd, const char *p, size_t n)
{
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w <= 0) { if (errno == EINTR) continue; return; }
        p += w; n -= (size_t)w;
    }
}

static void respond(int fd, int code, const char *type, const char *body, size_t len)
{
    char h[256];
    int n = snprintf(h, sizeof h,
        "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
        "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
        code, code == 200 ? "OK" : code == 404 ? "Not Found" : "Bad Request", type, len);
    send_all(fd, h, (size_t)n);
    send_all(fd, body, len);
}

static void handle(int fd)
{
    char req[4096];
    size_t got = 0;
    struct timeval tv = { 2, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    for (;;) {
        ssize_t r = read(fd, req + got, sizeof req - 1 - got);
        if (r <= 0) break;
        got += (size_t)r;
        req[got] = 0;
        char *hdr_end = strstr(req, "\r\n\r\n");
        if (!hdr_end) { if (got >= sizeof req - 1) break; continue; }
        char *cl = strcasestr(req, "Content-Length:");
        size_t want = cl ? (size_t)atoi(cl + 15) : 0;
        size_t have = got - (size_t)(hdr_end + 4 - req);
        if (have >= want || got >= sizeof req - 1) break;
    }
    req[got] = 0;

    if (strncmp(req, "GET / ", 6) == 0 || strncmp(req, "GET /index.html", 15) == 0) {
        respond(fd, 200, "text/html; charset=utf-8", (const char *)index_html, index_html_len);
    } else if (strncmp(req, "GET /api/state", 14) == 0) {
        struct buf b = { malloc(16384), 0, 16384 };
        if (!b.p) return;
        render_state(&b);
        respond(fd, 200, "application/json", b.p, b.len);
        free(b.p);
    } else if (strncmp(req, "POST /api/cmd", 13) == 0) {
        char *body = strstr(req, "\r\n\r\n");
        body = body ? body + 4 : req + got;
        size_t n = strlen(body);
        if (n == 0 || n > 200) { respond(fd, 400, "text/plain", "bad command\n", 12); return; }
        int dev = open(DW_DEV_PATH, O_WRONLY);
        char line[256];
        int ln = snprintf(line, sizeof line, "%s\n", body);
        int ok = dev >= 0 && write(dev, line, (size_t)ln) == ln;
        int err = errno;
        if (dev >= 0) close(dev);
        if (ok) respond(fd, 200, "text/plain", "ok\n", 3);
        else {
            char m[128];
            int mn = snprintf(m, sizeof m, "rejected: %s\n", strerror(err));
            respond(fd, 400, "text/plain", m, (size_t)mn);
        }
    } else {
        respond(fd, 404, "text/plain", "not found\n", 10);
    }
}

int main(int argc, char **argv)
{
    int port = argc > 1 ? atoi(argv[1]) : 8080;
    signal(SIGPIPE, SIG_IGN);
    struct sched_param sp = { .sched_priority = DW_PRIO_DASH };
    pthread_setschedparam(pthread_self(), SCHED_RR, &sp);

    for (int i = 0; i < 100 && !S; i++) { S = dw_shm_open(0); if (!S) usleep(100000); }
    if (!S) { fprintf(stderr, "dashd: no shared memory\n"); return 1; }

    int s = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port),
                             .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (bind(s, (struct sockaddr *)&a, sizeof a) < 0 || listen(s, 16) < 0) {
        perror("dashd: bind/listen");
        return 1;
    }
    dw_event(S, "dashd", "dashboard on http://<target>:%d/", port);
    for (;;) {
        int c = accept(s, NULL, NULL);
        if (c < 0) continue;
        handle(c);
        close(c);
    }
}
