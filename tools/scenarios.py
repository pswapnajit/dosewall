#!/usr/bin/env python3
"""Run Dosewall's fault scenarios against a live QNX target and record results.

    python3 tools/scenarios.py <target-ip> [results/qemu-scenarios.md]

Talks only to the target's dashboard API (GET /api/state, POST /api/cmd), so
everything it reports was measured on the QNX side: response times by the
control thread itself, CPU shares by the guardian via ClockId()/ClockTime(),
failover by the guardian's own clock.
SPDX-License-Identifier: MIT
"""
import json
import sys
import time
import urllib.request

T = sys.argv[1]
OUT = sys.argv[2] if len(sys.argv) > 2 else "results/qemu-scenarios.md"
BASE = f"http://{T}:8080"


def state():
    with urllib.request.urlopen(BASE + "/api/state", timeout=5) as r:
        return json.load(r)


def cmd(c):
    req = urllib.request.Request(BASE + "/api/cmd", data=c.encode(), method="POST")
    with urllib.request.urlopen(req, timeout=5) as r:
        r.read()
    time.sleep(0.05)


def pct(hist, bucket, q):
    n = sum(hist)
    if not n:
        return 0
    acc = 0
    for i, v in enumerate(hist):
        acc += v
        if acc >= q * n:
            return (i + 1) * bucket
    return len(hist) * bucket


BASE_G = {}


def snap(label, s, extra=""):
    """Guardian counters are cumulative on the target; report this scenario's delta."""
    c, g, a = s["ctl"], s["guard"], s["ai"]
    d = {k: g[k] - BASE_G.get(k, 0) for k in ("tamper", "starvations", "restarts")}
    h, b = c["hist"], c["hist_bucket_us"]
    return {
        "scenario": label, "state": c["state"], "periods": sum(h), "misses": c["misses"],
        "worst_run": c["worst_run"], "p50": pct(h, b, .5), "p99": pct(h, b, .99),
        "p999": pct(h, b, .999), "max_us": round(c["resp_max_us"]), "ai_policy": g["ai_policy"],
        "ai_cpu": g["ai_cpu"], "ctl_cpu": g["ctl_cpu"], "ai_windows": a["windows"],
        "ai_skipped": a["skipped"], "tamper": d["tamper"], "starv": d["starvations"],
        "restarts": d["restarts"], "failover_ms": g["failover_ms"], "inhibit": g["inhibit"], "ticks": c["ticks"],
        "alarm_by": c["alarm_by"], "alarm_after": c["alarm_after"], "extra": extra,
        "events": s["events"][-8:],
    }


def fresh(ai="sporadic", rate=100):
    cmd("storm off"); cmd("occlude off"); cmd(f"ai {ai}"); cmd("stop")
    time.sleep(3)                       # let line pressure relax
    cmd("reset"); cmd(f"rate {rate}")
    time.sleep(0.5)
    BASE_G.update({k: v for k, v in state()["guard"].items() if k in ("tamper", "starvations", "restarts")})


def wait_for(pred, timeout):
    t0 = time.time()
    while time.time() - t0 < timeout:
        s = state()
        if pred(s):
            return s
        time.sleep(0.1)
    return state()


rows = []
info = state()["os"]
print(f"target {T}: {info}")

# 1. Baseline: infusing, AI under its sporadic budget, no storm.
fresh(); cmd("start"); time.sleep(60)
rows.append(snap("1 baseline, infusing 100 mL/h", state()))

# 2. AI inference storm (200 % of a core), AI budgeted with SCHED_SPORADIC.
fresh(); cmd("start"); cmd("storm on"); time.sleep(60)
rows.append(snap("2 AI storm, SCHED_SPORADIC budget", state()))

# 3. Same storm, AI as plain SCHED_FIFO 45 (no budget): the loop starves.
fresh(); cmd("start"); time.sleep(1); cmd("ai fifo"); time.sleep(0.3); cmd("storm on"); time.sleep(10)
rows.append(snap("3 AI storm, plain SCHED_FIFO", state()))
cmd("storm off"); cmd("ai sporadic"); time.sleep(1)

# 4. The AI escapes its budget by itself (pthread_setschedparam FIFO 45).
fresh(); cmd("start"); cmd("storm on"); time.sleep(5); cmd("ai escape"); time.sleep(15)
rows.append(snap("4 AI storm + AI escapes its budget", state()))

# 5. Controller crash: guardian respawns it; failover measured by guardian.
fresh(); cmd("start"); time.sleep(5); cmd("crash")
s = wait_for(lambda s: s["guard"]["restarts"] > 0 and s["ctl"]["state"] != "", 10)
time.sleep(5)
rows.append(snap("5 controller killed (SIGKILL) and respawned", state()))

# 6/7/8. Occlusion detection: copilot vs. 300 mmHg pressure limit.
for label, rate, storm in [("6 occlusion at 100 mL/h", 100, False),
                           ("7 occlusion at 100 mL/h during AI storm", 100, True),
                           ("8 occlusion at 25 mL/h", 25, False)]:
    fresh(rate=rate); cmd("start")
    if storm:
        cmd("storm on")
    time.sleep(8)                        # let the copilot see a normal line first
    cmd("occlude on")
    s = wait_for(lambda s: s["ctl"]["state"] in ("OCCLUSION", "FAILSAFE"), 30)
    rows.append(snap(label, s, f"pressure at stop {s['ctl']['pressure']:.0f} mmHg"))

fresh(); cmd("start")

with open(OUT.replace(".md", ".json"), "w") as f:
    json.dump({"target": info, "rows": rows}, f, indent=1)

hdr = ("| Scenario | State | Periods | Missed | Worst run | p50 / p99 / p99.9 / max response (µs) "
       "| AI policy | AI CPU % | Ctl CPU % | Guardian |\n|---|---|---|---|---|---|---|---|---|---|\n")
lines = []
for r in rows:
    guard = []
    if r["tamper"]: guard.append(f"{r['tamper']} escape(s) undone")
    if r["starv"]: guard.append(f"{r['starv']} starvation(s), motor inhibited")
    if r["restarts"]: guard.append(f"respawned, failover {r['failover_ms']:.1f} ms")
    if r["alarm_by"]: guard.append(f"stopped by {r['alarm_by']} {r['alarm_after']:.2f} s after onset; {r['extra']}")
    lines.append(f"| {r['scenario']} | {r['state']} | {r['periods']} | {r['misses']} | {r['worst_run']} "
                 f"| {r['p50']} / {r['p99']} / {r['p999']} / {r['max_us']} | {r['ai_policy']} "
                 f"| {r['ai_cpu']:.0f} | {r['ctl_cpu']:.1f} | {'; '.join(guard) or '-'} |")
with open(OUT, "w") as f:
    f.write(f"# Dosewall on {info['sysname']} {info['release']} ({info['machine']}, {info['cpus']} CPUs, QEMU/KVM)\n\n")
    f.write("Measured with `tools/scenarios.py`. Control task: 100 Hz, deadline 5 ms after release, "
            "pinned to CPU 0 together with the AI. Response time = release to end of the period's work.\n\n")
    f.write(hdr + "\n".join(lines) + "\n")
print(open(OUT).read())
