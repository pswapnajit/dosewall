# Dosewall on QNX 8.0.0 (x86pc, 2 CPUs, QEMU/KVM) — WITHOUT vmidle

> Same build without `vmidle` (the QEMU-only idle-poll helper). Kept for comparison: the extra outliers are host-side vCPU wake-ups, see the README.

Measured with `tools/scenarios.py`. Control task: 100 Hz, deadline 5 ms after release, pinned to CPU 0 together with the AI. Response time = release to end of the period's work.

| Scenario | State | Periods | Missed | Worst run | p50 / p99 / p99.9 / max response (µs) | AI policy | AI CPU % | Ctl CPU % | Guardian |
|---|---|---|---|---|---|---|---|---|---|
| 1 baseline, infusing 100 mL/h | INFUSING | 6065 | 5 | 1 | 1200 / 1700 / 4300 / 5628 | SCHED_SPORADIC | 0 | 0.7 | - |
| 2 AI storm, SCHED_SPORADIC budget | INFUSING | 6076 | 0 | 0 | 1100 / 3200 / 3200 / 3237 | SCHED_SPORADIC | 97 | 0.2 | - |
| 3 AI storm, plain SCHED_FIFO | FAILSAFE | 1134 | 916 | 916 | 10100 / 10100 / 10100 / 9803 | SCHED_FIFO | 99 | 0.0 | 1 starvation(s), motor inhibited |
| 4 AI storm + AI escapes its budget | INFUSING | 2077 | 0 | 0 | 1100 / 3200 / 3200 / 3201 | SCHED_SPORADIC | 98 | 0.1 | 1 escape(s) undone |
| 5 controller killed (SIGKILL) and respawned | INFUSING | 1071 | 0 | 0 | 1200 / 1900 / 3500 / 4849 | SCHED_SPORADIC | 0 | 0.4 | respawned, failover 19.9 ms |
| 6 occlusion at 100 mL/h | OCCLUSION | 912 | 0 | 0 | 1200 / 1600 / 3800 / 3751 | SCHED_SPORADIC | 0 | 0.3 | stopped by copilot 0.37 s after onset; pressure at stop 60 mmHg |
| 7 occlusion at 100 mL/h during AI storm | OCCLUSION | 1040 | 0 | 0 | 1100 / 3200 / 3300 / 3279 | SCHED_SPORADIC | 97 | 0.2 | stopped by copilot 1.59 s after onset; pressure at stop 155 mmHg |
| 8 occlusion at 25 mL/h | OCCLUSION | 964 | 1 | 1 | 1200 / 2300 / 7400 / 7339 | SCHED_SPORADIC | 0 | 0.3 | stopped by copilot 0.87 s after onset; pressure at stop 36 mmHg |
