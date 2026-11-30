#!/usr/bin/env python3
"""UI development server for web/index.html - NO QNX, fake numbers.

    python3 tools/mock_dashd.py 8090

Serves the dashboard with a crude imitation of /api/state so the page can be
styled without booting a target. Everything real lives in src/dashd/main.c.
SPDX-License-Identifier: MIT
"""
import json
import math
import random
import sys
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

HTML = (Path(__file__).resolve().parent.parent / "web" / "index.html").read_bytes()
T0 = time.time()
st = {"run": 1, "storm": 0, "occlude": 0, "ai": "sporadic", "misses": 0, "state": "INFUSING",
      "onset": None, "alarm_after": -1, "events": ["  0.120 guardian up: pid 4103 (MOCK DATA)"]}


def state():
    t = time.time() - T0
    if st["storm"] and st["ai"] == "fifo" and st["state"] == "INFUSING":
        st["misses"] += 400
        if st["misses"] > 50:
            st["state"] = "FAILSAFE"
    p = 30 + 2 * math.sin(t * 6) + random.gauss(0, 1.2)
    if st["onset"]:
        age = t - st["onset"]
        p = 30 + 585 * (1 - math.exp(-age / 8))
        if age > 0.5 and st["state"] == "INFUSING":
            st["state"], st["alarm_after"] = "OCCLUSION", age
    hist = [0] * 101
    hist[1] = 50000
    hist[2] = 3000
    hist[11] = 9000
    hist[100] = st["misses"]
    return {
        "t": t, "os": {"sysname": "QNX", "release": "8.0.0 (mock)", "machine": "x86pc", "cpus": 2},
        "ctl": {"state": st["state"], "alarm_by": "copilot" if st["state"] == "OCCLUSION" else "",
                "rate_set": 100, "rate_actual": 100 if st["state"] == "INFUSING" else 0,
                "delivered": t * 100 / 3600, "vtbi": 0, "pressure": p, "limit": 300,
                "period_us": 10000, "deadline_us": 5000, "sample_us": 2000, "hist_bucket_us": 100, "ticks": int(t * 100), "misses": st["misses"],
                "worst_run": 0, "lat_us": 12, "lat_max_us": 85, "resp_us": 210, "resp_max_us": 290,
                "pid": 4110, "gen": 1, "occluded": st["occlude"],
                "onset_age": (t - st["onset"]) if st["onset"] else -1, "alarm_after": st["alarm_after"],
                "hist": hist},
        "cmd": {"ai_policy": st["ai"], "storm": st["storm"], "occlude": st["occlude"], "run": st["run"]},
        "ai": {"pid": 4120, "windows": int(t * 62), "passes": int(t * 80), "backlog": 0, "skipped": 0,
               "p": 0.99 if st["onset"] else 0.01, "sd": 0.01, "cost_ms": 0.3, "age": 0.01, "alarms": 0},
        "guard": {"tamper": 0, "budget_us": 2000, "repl_us": 10000, "pid": 4103, "hb": int(t * 500), "starvations": 0, "restarts": 0, "failover_ms": 0,
                  "inhibit": 0, "ai_policy": "SCHED_SPORADIC" if st["ai"] == "sporadic" else "SCHED_FIFO",
                  "ai_prio": 45, "ai_cpu": (30 if st["ai"] == "sporadic" else 98) if st["storm"] else 4,
                  "ctl_cpu": 9},
        "pressure": [30 + 2 * math.sin(i / 5) + random.gauss(0, 1) for i in range(256)],
        "events": st["events"][-24:],
    }


class H(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def send(self, code, ctype, body):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path.startswith("/api/state"):
            self.send(200, "application/json", json.dumps(state()).encode())
        else:
            self.send(200, "text/html", HTML)

    def do_POST(self):
        cmd = self.rfile.read(int(self.headers.get("Content-Length", 0))).decode().strip()
        w = cmd.split()
        if w[:1] == ["storm"]:
            st["storm"] = int(w[1] == "on")
        elif w[:1] == ["occlude"]:
            st["occlude"] = int(w[1] == "on")
            st["onset"] = time.time() - T0 if st["occlude"] else None
        elif w[:1] == ["ai"]:
            st["ai"] = w[1]
        elif w[:1] == ["reset"]:
            st.update(misses=0, state="STOPPED", onset=None, occlude=0, alarm_after=-1)
        elif w[:1] == ["start"]:
            st["state"] = "INFUSING"
        st["events"].append(f"{time.time() - T0:7.3f} resmgr   {cmd} (mock)")
        self.send(200, "text/plain", b"ok\n")


ThreadingHTTPServer(("127.0.0.1", int(sys.argv[1]) if len(sys.argv) > 1 else 8090), H).serve_forever()
