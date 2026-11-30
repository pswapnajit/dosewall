# Soak runs on QNX 8.0.0 (2 vCPUs, QEMU/KVM) — WITHOUT vmidle

> Same build without `vmidle` (the QEMU-only idle-poll helper). Kept for comparison: the extra outliers are host-side vCPU wake-ups, see the README.

Deadline 5 ms after each 10 ms release. Measured with `tools/soak.py`.

| Run | Length | Periods | Missed | p99 (µs) | p99.9 (µs) | Max (µs) | AI CPU % |
|---|---|---|---|---|---|---|---|
| baseline, infusing 100 mL/h | 10 min | 60016 | 13 | 1700 | 3400 | 7919 | 0 |
| AI storm, SCHED_SPORADIC 1 ms / 10 ms | 10 min | 60024 | 3 | 3100 | 3100 | 5188 | 97 |
