#!/usr/bin/env python3
"""Long soak runs on a live target: baseline and budgeted AI storm.

    python3 tools/soak.py <target-ip> [minutes] [results/qemu-soak.md]
SPDX-License-Identifier: MIT
"""
import json
import sys
import time
import urllib.request

T, MIN = sys.argv[1], float(sys.argv[2]) if len(sys.argv) > 2 else 10
OUT = sys.argv[3] if len(sys.argv) > 3 else "results/qemu-soak.md"
B = f"http://{T}:8080"


def state():
    return json.load(urllib.request.urlopen(B + "/api/state", timeout=5))


def cmd(c):
    urllib.request.urlopen(urllib.request.Request(B + "/api/cmd", data=c.encode(), method="POST"), timeout=5).read()
    time.sleep(0.05)


def pct(h, b, q):
    n, acc = sum(h), 0
    for i, v in enumerate(h):
        acc += v
        if acc >= q * n:
            return (i + 1) * b
    return len(h) * b


rows = []
for label, storm in [("baseline, infusing 100 mL/h", False), ("AI storm, SCHED_SPORADIC 1 ms / 10 ms", True)]:
    for c in ("storm off", "occlude off", "ai sporadic", "stop"):
        cmd(c)
    time.sleep(3)
    cmd("reset"); cmd("rate 100"); cmd("start")
    if storm:
        cmd("storm on")
    time.sleep(MIN * 60)
    s = state(); c, g = s["ctl"], s["guard"]
    h, b = c["hist"], c["hist_bucket_us"]
    rows.append(f"| {label} | {MIN:g} min | {sum(h)} | {c['misses']} | {pct(h, b, .99)} | {pct(h, b, .999)} "
                f"| {round(c['resp_max_us'])} | {g['ai_cpu']:.0f} |")
    print(rows[-1], flush=True)
cmd("storm off")
info = state()["os"]
with open(OUT, "w") as f:
    f.write(f"# Soak runs on {info['sysname']} {info['release']} ({info['cpus']} vCPUs, QEMU/KVM)\n\n"
            "Deadline 5 ms after each 10 ms release. Measured with `tools/soak.py`.\n\n"
            "| Run | Length | Periods | Missed | p99 (µs) | p99.9 (µs) | Max (µs) | AI CPU % |\n"
            "|---|---|---|---|---|---|---|---|\n" + "\n".join(rows) + "\n")
print(open(OUT).read())
