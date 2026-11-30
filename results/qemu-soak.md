# Soak runs on QNX 8.0.0 (2 vCPUs, QEMU/KVM)

Deadline 5 ms after each 10 ms release. Measured with `tools/soak.py`.

| Run | Length | Periods | Missed | p99 (µs) | p99.9 (µs) | Max (µs) | AI CPU % |
|---|---|---|---|---|---|---|---|
| baseline, infusing 100 mL/h | 10 min | 60015 | 1 | 300 | 500 | 6946 | 0 |
| AI storm, SCHED_SPORADIC 1 ms / 10 ms | 10 min | 60020 | 1 | 2300 | 2400 | 5237 | 98 |
