# Soak runs on QNX 8.0.0 (2 vCPUs, QEMU/KVM)

Deadline 5 ms after each 10 ms release. Measured with `tools/soak.py`.

| Run | Length | Periods | Missed | p99 (µs) | p99.9 (µs) | Max (µs) | AI CPU % |
|---|---|---|---|---|---|---|---|
| baseline, infusing 100 mL/h | 10 min | 60026 | 1 | 1200 | 1500 | 5339 | 0 |
| AI storm, SCHED_SPORADIC 1 ms / 10 ms | 10 min | 60030 | 0 | 3200 | 3200 | 4768 | 98 |
