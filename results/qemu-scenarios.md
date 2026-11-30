# Dosewall on QNX 8.0.0 (x86pc, 2 CPUs, QEMU/KVM)

Measured with `tools/scenarios.py`. Control task: 100 Hz, deadline 5 ms after release, pinned to CPU 0 together with the AI. Response time = release to end of the period's work.

| Scenario | State | Periods | Missed | Worst run | p50 / p99 / p99.9 / max response (µs) | AI policy | AI CPU % | Ctl CPU % | Guardian |
|---|---|---|---|---|---|---|---|---|---|
| 1 baseline, infusing 100 mL/h | INFUSING | 6070 | 0 | 0 | 300 / 400 / 400 / 1038 | SCHED_SPORADIC | 0 | 0.2 | - |
| 2 AI storm, SCHED_SPORADIC budget | INFUSING | 6076 | 0 | 0 | 300 / 2300 / 2400 / 2501 | SCHED_SPORADIC | 98 | 0.1 | - |
| 3 AI storm, plain SCHED_FIFO | FAILSAFE | 1126 | 909 | 909 | 10100 / 10100 / 10100 / 9637 | SCHED_FIFO | 99 | 0.0 | 1 starvation(s), motor inhibited |
| 4 AI storm + AI escapes its budget | INFUSING | 2078 | 0 | 0 | 300 / 2300 / 2400 / 2362 | SCHED_SPORADIC | 98 | 0.2 | 1 escape(s) undone |
| 5 controller killed (SIGKILL) and respawned | INFUSING | 1071 | 0 | 0 | 300 / 400 / 400 / 344 | SCHED_SPORADIC | 0 | 0.2 | respawned, failover 19.9 ms |
| 6 occlusion at 100 mL/h | OCCLUSION | 902 | 0 | 0 | 300 / 400 / 600 / 511 | SCHED_SPORADIC | 1 | 0.3 | stopped by copilot 0.33 s after onset; pressure at stop 55 mmHg |
| 7 occlusion at 100 mL/h during AI storm | OCCLUSION | 1071 | 0 | 0 | 300 / 2400 / 2400 / 4319 | SCHED_SPORADIC | 97 | 0.2 | stopped by copilot 1.92 s after onset; pressure at stop 196 mmHg |
| 8 occlusion at 25 mL/h | OCCLUSION | 933 | 0 | 0 | 300 / 400 / 600 / 594 | SCHED_SPORADIC | 0 | 0.2 | stopped by copilot 0.63 s after onset; pressure at stop 31 mmHg |
