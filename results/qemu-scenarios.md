# Dosewall on QNX 8.0.0 (x86pc, 2 CPUs, QEMU/KVM)

Measured with `tools/scenarios.py`. Control task: 100 Hz, deadline 5 ms after release, pinned to CPU 0 together with the AI. Response time = release to end of the period's work.

| Scenario | State | Periods | Missed | Worst run | p50 / p99 / p99.9 / max response (µs) | AI policy | AI CPU % | Ctl CPU % | Guardian |
|---|---|---|---|---|---|---|---|---|---|
| 1 baseline, infusing 100 mL/h | INFUSING | 6071 | 0 | 0 | 1100 / 1200 / 1300 / 1619 | SCHED_SPORADIC | 0 | 0.2 | - |
| 2 AI storm, SCHED_SPORADIC budget | INFUSING | 6077 | 0 | 0 | 1100 / 3200 / 3300 / 3666 | SCHED_SPORADIC | 98 | 0.2 | - |
| 3 AI storm, plain SCHED_FIFO | FAILSAFE | 1198 | 983 | 983 | 10100 / 10100 / 10100 / 9506 | SCHED_FIFO | 100 | 0.1 | 1 starvation(s), motor inhibited |
| 4 AI storm + AI escapes its budget | INFUSING | 2078 | 0 | 0 | 1100 / 3200 / 3200 / 3232 | SCHED_SPORADIC | 98 | 0.1 | 1 escape(s) undone |
| 5 controller killed (SIGKILL) and respawned | INFUSING | 1071 | 0 | 0 | 1100 / 1200 / 1300 / 1232 | SCHED_SPORADIC | 0 | 0.4 | respawned, failover 20.0 ms |
| 6 occlusion at 100 mL/h | OCCLUSION | 902 | 0 | 0 | 1100 / 1200 / 2800 / 2792 | SCHED_SPORADIC | 1 | 0.3 | stopped by copilot 0.31 s after onset; pressure at stop 53 mmHg |
| 7 occlusion at 100 mL/h during AI storm | OCCLUSION | 1030 | 0 | 0 | 1100 / 3200 / 3200 / 3210 | SCHED_SPORADIC | 98 | 0.1 | stopped by copilot 1.53 s after onset; pressure at stop 131 mmHg |
| 8 occlusion at 25 mL/h | OCCLUSION | 933 | 0 | 0 | 1100 / 1200 / 1300 / 1226 | SCHED_SPORADIC | 1 | 0.3 | stopped by copilot 0.57 s after onset; pressure at stop 31 mmHg |
