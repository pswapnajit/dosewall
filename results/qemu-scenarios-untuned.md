# Dosewall on QNX 8.0.0 (x86pc, 2 CPUs, QEMU/KVM) — WITHOUT vmidle

> Same build without `vmidle` (the QEMU-only idle-poll helper). Kept for comparison: the extra outliers are host-side vCPU wake-ups, see the README.

Measured with `tools/scenarios.py`. Control task: 100 Hz, deadline 5 ms after release, pinned to CPU 0 together with the AI. Response time = release to end of the period's work.

| Scenario | State | Periods | Missed | Worst run | p50 / p99 / p99.9 / max response (µs) | AI policy | AI CPU % | Ctl CPU % | Guardian |
|---|---|---|---|---|---|---|---|---|---|
| 1 baseline, infusing 100 mL/h | INFUSING | 6071 | 0 | 0 | 1100 / 1600 / 3200 / 4026 | SCHED_SPORADIC | 0 | 0.4 | - |
| 2 AI storm, SCHED_SPORADIC budget | INFUSING | 6077 | 0 | 0 | 1000 / 3100 / 3200 / 4382 | SCHED_SPORADIC | 97 | 0.2 | - |
| 3 AI storm, plain SCHED_FIFO | FAILSAFE | 1124 | 907 | 907 | 10100 / 10100 / 10100 / 9938 | SCHED_FIFO | 100 | 0.0 | 1 starvation(s), motor inhibited |
| 4 AI storm + AI escapes its budget | INFUSING | 2078 | 0 | 0 | 1000 / 3100 / 3300 / 3860 | SCHED_SPORADIC | 98 | 0.2 | 1 escape(s) undone |
| 5 controller killed (SIGKILL) and respawned | INFUSING | 1071 | 0 | 0 | 1100 / 1300 / 2300 / 3165 | SCHED_SPORADIC | 0 | 0.5 | respawned, failover 20.0 ms |
| 6 occlusion at 100 mL/h | OCCLUSION | 912 | 0 | 0 | 1000 / 1300 / 3500 / 3426 | SCHED_SPORADIC | 0 | 0.3 | stopped by copilot 0.36 s after onset; pressure at stop 56 mmHg |
| 7 occlusion at 100 mL/h during AI storm | OCCLUSION | 989 | 0 | 0 | 1000 / 3100 / 3800 / 3717 | SCHED_SPORADIC | 97 | 0.1 | stopped by copilot 1.13 s after onset; pressure at stop 110 mmHg |
| 8 occlusion at 25 mL/h | OCCLUSION | 933 | 0 | 0 | 1100 / 1500 / 2100 / 2096 | SCHED_SPORADIC | 2 | 0.5 | stopped by copilot 0.61 s after onset; pressure at stop 30 mmHg |
