# Dosewall

**An infusion-pump controller for QNX OS 8.0 that keeps its dosing deadline while an on-device AI shares its CPU core, catches IV-line occlusions seconds before the classic pressure alarm, and stops the pump safely when the AI or the controller misbehaves.**

Built for the QNX Global Hackathon (Robotics & Medical). Runs on **QNX OS 8.0 in QEMU** (x86_64); every number below was measured on that target.

▶ **Demo video (under 3 min):** https://youtu.be/6ezrSlfRNnU
📘 **Codelab:** [Give a runaway thread a CPU budget on QNX OS 8.0, without APS](docs/codelab/README.md)

![Dosewall dashboard served by the QNX target](docs/img/dashboard.png)

## The problem

Bedside devices are getting on-device AI: occlusion prediction, anomaly detection, smarter alarms. AI inference has a property that control loops hate: **its runtime is data-dependent and unbounded**. Monte-Carlo dropout, beam search or a retry storm can turn a 1 ms inference into 100 ms exactly when the input gets strange, and strange inputs are when the patient needs the pump to be steady.

The usual answer is "put the AI on a second processor". That costs a board revision, power and a second safety argument. Dosewall asks what a real-time OS lets you do instead: **put the untrusted AI on the same core as the dosing loop and prove the loop still meets its deadline.**

The AI is worth having. An IV-line occlusion at low flow builds pressure slowly: at 25 mL/h the line never reaches the classic 300 mmHg limit at all, and at 100 mL/h it takes about 5 s. Dosewall's on-device model recognises the *shape* of the pressure rise:

| Occlusion at | Classic 300 mmHg limit | Dosewall copilot (on QNX, measured) |
|---|---|---|
| 100 mL/h | 4.9 s | **0.31 s** (53 mmHg) |
| 100 mL/h, AI under a CPU storm | 4.9 s | **1.53 s** (131 mmHg) |
| 25 mL/h | never fires | **0.57 s** (31 mmHg) |

Model accuracy on held-out traces and false-alarm rates are in [`results/detector-eval.md`](results/detector-eval.md) (0 missed occlusions in 40 trials per rate; 0 false alarms per hour on a calm patient, 0.33/h with patient motion).

## What runs on the target

Four processes, started at boot by the image ([`image/post_start.custom`](image/post_start.custom)), plus one QEMU-only helper:

```
guardian   FIFO 50   watchdog + scheduling supervisor          (any CPU)
dosewalld  FIFO 40   100 Hz dosing loop, 500 Hz sensor samples (CPU 0)
           RR 20     resource manager /dev/dosewall
copilotd   SPORADIC  45 for 1 ms per 10 ms, then 5             (CPU 0)
dashd      RR 10     HTTP dashboard on :8080, served by QNX    (any CPU)
vmidle     FIFO 1    QEMU only: keeps CPU 0's vCPU from halting (CPU 0)
```

The AI (`copilotd`) and the dosing loop are deliberately pinned to the **same core**, as on a single-core safety MCU. The AI never chooses its own scheduling: the guardian imposes it from outside and takes it back if the AI tries to change it.

## QNX OS 8.0 features used, and where

| Need | QNX mechanism | Where |
|---|---|---|
| Drift-free 100 Hz release | `timer_create` + `SIGEV_PULSE_INIT`, a one-shot `TIMER_ABSTIME` timer re-armed from the ideal grid every period, `MsgReceivePulse` on a `_NTO_CHF_PRIVATE` channel | `control_thread()` in [`src/dosewalld/main.c`](src/dosewalld/main.c) |
| Cap a high-priority AI without APS (gone in 8.0) | **`SCHED_SPORADIC`** imposed from another process with `SchedSet(pid, tid, …)` | `apply_ai_policy()` in [`src/guardian/main.c`](src/guardian/main.c) |
| Catch the AI escaping its budget | `SchedGet()` every 2 ms, re-impose on change | guardian main loop |
| Prove the budget holds | per-thread CPU-time clocks `ClockId()` + `ClockTime()` | `cpu_pct()` in the guardian |
| Instant crash detection | channel with **`_NTO_CHF_DISCONNECT`**: the kernel sends `_PULSE_CODE_DISCONNECT` when the controller dies | guardian main loop |
| Restart without losing therapy state | `posix_spawn`; state in a POSIX shared-memory object with a seqlock | `spawn_controller()`, [`src/common/shm.c`](src/common/shm.c) |
| Pulses that can't move a server's priority | `ChannelCreate(_NTO_CHF_FIXED_PRIORITY)`; clients `ConnectAttach` by pid/chid | guardian and [`src/copilotd/main.c`](src/copilotd/main.c) |
| Device-file control plane; no priority borrowing | **resource manager** `/dev/dosewall` (`resmgr_attach`, `iofunc_func_init`, `io_read`/`io_write`); the server thread runs at the client's priority | `main()`, `io_read()`, `io_write()` in dosewalld |
| Isolation | separate processes (microkernel): the AI, the dashboard and the controller can each crash alone | whole design |
| Single-core contention on purpose | `ThreadCtl(_NTO_TCTL_RUNMASK, 0x1)` | dosewalld, copilotd |
| Boot straight into the system | `mkqnximage` snippets (`system_files.custom`, `post_start.custom`) | [`scripts/build-image.sh`](scripts/build-image.sh), [`image/`](image/) |

## Results on QNX OS 8.0 (QEMU/KVM)

Measured with [`tools/scenarios.py`](tools/scenarios.py) against the running target, 10 to 60 s per scenario ([table](results/qemu-scenarios.md), [raw JSON](results/qemu-scenarios.json)). The control task's deadline is 5 ms after each 10 ms release. Response time is release to end of that period's work, measured by the control thread itself; CPU shares come from the guardian's thread CPU-time clocks.

| # | Scenario | Periods | Missed | Response p50 / p99.9 / max (µs) | AI CPU | Guardian / outcome |
|---|---|---|---|---|---|---|
| 1 | Baseline, infusing 100 mL/h | 6,071 | **0** | 1,100 / 1,300 / 1,619 | 0% | – |
| 2 | AI storm under `SCHED_SPORADIC`, 1 ms per 10 ms | 6,077 | **0** | 1,100 / 3,300 / 3,666 | **98%** | – |
| 3 | AI storm as plain `SCHED_FIFO` 45 | 1,198 | **983** | starved | 100% | starvation detected, motor inhibited, FAILSAFE |
| 4 | AI storm, AI escapes its budget | 2,078 | **0** | 1,100 / 3,200 / 3,232 | 98% | 1 escape undone |
| 5 | Controller killed (`SIGKILL`) | 1,071 | **0** | 1,100 / 1,300 / 1,232 | 0% | respawned; control gap **20.0 ms** |
| 6 | Occlusion at 100 mL/h | 902 | 0 | 1,100 / 2,800 / 2,792 | 1% | stopped by copilot **0.31 s** after onset (53 mmHg) |
| 7 | Occlusion at 100 mL/h during AI storm | 1,030 | 0 | 1,100 / 3,200 / 3,210 | 98% | stopped **1.53 s** after onset (131 mmHg) |
| 8 | Occlusion at 25 mL/h | 933 | 0 | 1,100 / 1,300 / 1,226 | 1% | stopped **0.57 s** after onset (31 mmHg) |

Percentiles come from the controller's 100 µs histogram buckets (upper edge), so a p99.9 can read above an exact max. On this boot about 1.0 ms of every response is the clock tick's phase (see [the tick lesson](#what-qnx-80-taught-us-timers-fire-on-the-tick)).

What the rows show:

1. **Baseline:** the loop meets every deadline.
2. **AI storm under the sporadic budget:** the AI asks for 200% of a core and still gets **98% of CPU 0**, but only 1 ms per 10 ms at priority 45. The loop meets every deadline; its worst response grows from 1.6 ms to 3.7 ms, inside the 5 ms deadline.
3. **The same storm with the AI as plain `SCHED_FIFO` 45:** the loop starves. Within 50 ms the guardian sees the heartbeats stop while the process is still alive, drops the motor interlock, and the controller latches FAILSAFE. Safe, but therapy stops. This is the failure Dosewall exists to prevent.
4. **The AI tries to escape** (`pthread_setschedparam` to FIFO 45; the kernel accepts it): the guardian notices within one 2 ms check and re-imposes the budget. In the event log the budget was back within the same millisecond as the escape (both logged at 313.715 s); no deadline was missed.
5. **`kill -9` on the controller:** the kernel's disconnect pulse reaches the guardian 0.3 ms after the last heartbeat; it respawns the controller, which resumes the infusion from shared memory. Control gap: **20.0 ms**, two periods.
6. to 8. **Occlusions** are stopped by the copilot's alarm, sent through `/dev/dosewall`, long before the pressure limit. Under the storm (row 7) the copilot is slower, because it is itself held to its budget, but it still stops the pump 3.4 s before the limit would.

### Ten minutes at a time

Short runs can hide rare misses, so [`tools/soak.py`](tools/soak.py) runs 10 minutes of each ([results](results/qemu-soak.md)):

| Run (10 min) | Periods | Missed | p99 / p99.9 / max response (µs) | AI CPU |
|---|---|---|---|---|
| Baseline, infusing 100 mL/h | 60,026 | 1 | 1,200 / 1,500 / 5,339 | 0% |
| AI storm under `SCHED_SPORADIC` | 60,030 | **0** | 3,200 / 3,200 / 4,768 | 98% |

**No misses in 60,030 periods of AI storm.** The one miss in the baseline run, with no AI load at all, is a single 5.3 ms outlier from the host. QEMU runs inside a cloud VM here, so a vCPU can be descheduled by two hypervisors.

### A QEMU-only helper: `vmidle`

When a QEMU vCPU has nothing to run it halts, and waking it for the next timer tick sometimes takes milliseconds. [`src/vmidle`](src/vmidle/main.c) is a priority-1 FIFO thread that spins (with `pause`) on CPU 0, so that vCPU never halts. It runs below everything, so it only ever uses idle time. Without it ([untuned soak](results/qemu-soak-untuned.md), [untuned scenarios](results/qemu-scenarios-untuned.md)):

| 10 min | Missed with `vmidle` | Missed without | p99.9 with | p99.9 without |
|---|---|---|---|---|
| Baseline | 1 | 3 | 1,500 µs | 2,900 µs |
| AI storm, sporadic | 0 | 3 | 3,200 µs | 3,100 µs |

Under the storm the AI keeps CPU 0 busy anyway, so `vmidle` matters only when the core would otherwise go idle; it still removed the storm run's misses. On real hardware you would delete that line from the image; `slay vmidle` on the target shows the difference live. We also tried pinning QEMU's vCPU threads with `SCHED_FIFO` on the host: it made things worse (53% misses), so it isn't in the scripts.

### What QNX 8.0 taught us: timers fire on the tick

Our first build ran the loop at 500 Hz with a 1 ms deadline. On QNX 8.0 in QEMU it missed **43% of its deadlines on an idle target**. Timer expiries are processed on the 1 ms system clock tick, and `ClockPeriod()` returns "Not supported" on 8.0, so the tick can't be shortened. A timer due exactly on a tick boundary was handled on that tick or the next one; under nested virtualisation (KVM inside a cloud VM) the phase wanders, and we measured 0 to 1.1 ms lateness and 1.2 to 4 ms between wakeups for a 2 ms timer. `TIMER_PRECISE` didn't change it. So the control task now runs at 100 Hz with a 5 ms deadline, while the sensor is still sampled every 2 ms (5 samples per period, as from an ADC FIFO), and the AI's sporadic budget is sized knowing it is enforced per tick: a 1 ms budget can hold the core for up to about 2 ms, which is why the storm adds about 2 ms to the worst response (rows 2, 4 and 7).

A second lesson came from the recording session for the video. The controller first used a periodic timer (`it_interval` = 10 ms). After a `kill -9` and respawn, the new controller's periodic timer settled a constant **2.9 ms** after its grid, more than one tick, and stayed there; under the AI storm that pushed responses past 5 ms. The control thread now arms a **one-shot absolute timer for every release**, computed from `t0 + k × period`, so a late expiry can't carry over. Five consecutive respawns after the change all released within about 1 ms of the grid, and every measurement in this README was retaken on that build.

The tick's phase relative to `CLOCK_MONOTONIC` is fixed for a boot but differs between boots. With releases on whole 10 ms boundaries, the median release delay was 0.3 ms on an earlier boot and 1.1 ms on the boot measured above: the same tight distribution, shifted by the phase. Both are far inside the deadline; a production build could phase-align its release grid to the tick. The [codelab](docs/codelab/README.md) walks through all of this with real output.

## Build and run

- **QNX version:** QNX OS 8.0.0 / QNX SDP 8.0 (free non-commercial licence from QNX Everywhere)
- **Target:** QEMU x86_64 guest built with `mkqnximage --type=qemu` (2 vCPUs, KVM)
- **Toolchain:** `qcc -Vgcc_ntox86_64` (GCC 12.2.0, from SDP 8.0) on an Ubuntu x86_64 host (GitHub Codespace, 4 cores, KVM)

```bash
scripts/setup-sdp.sh                 # once: installs SDP 8.0 (asks for your myQNX login)
source ~/qnx800/qnxsdp-env.sh
make                                 # build/x86_64/{dosewalld,guardian,copilotd,dashd}
scripts/build-image.sh               # QNX 8.0 QEMU image that boots into Dosewall
scripts/run-qemu.sh                  # boots it headless and prints the dashboard URL
python3 tools/scenarios.py <target-ip>   # reruns every measurement above
```

`aarch64le` also builds (`make ARCH=aarch64le`). The repository includes a GitHub Codespace definition ([`.devcontainer/`](.devcontainer/)) with KVM, QEMU and the bridge networking `mkqnximage` needs; that is where these results were measured. Host-only checks that need no QNX: `make test eval` (36 unit checks, including C-vs-NumPy parity of the model).

On the target:

```
# cat /dev/dosewall            live status from the resource manager
# echo "rate 120" > /dev/dosewall
# echo "storm on" > /dev/dosewall    fault injection; also: occlude on, ai fifo|sporadic|escape, crash
# pidin -F "%a %b %N %p %J"         priorities: 50f, 40f, 45s (sporadic), ...
# slay vmidle                       compare QEMU timing without the vCPU idle helper
```

## The copilot model

A 66-32-16-1 MLP over features of the last 64 pressure samples, trained in NumPy on traces from the same IV-line model the target runs ([`tools/train_occlusion.py`](tools/train_occlusion.py)), exported to a C header and checked for bit-level parity with the NumPy forward pass. It uses Monte-Carlo dropout: clear cases need one pass, ambiguous ones run up to 400 passes until the standard error is under 0.01. That makes its runtime **data-dependent by design**, which is exactly the property the scheduling has to contain. The "AI storm" fault forces a worst case of about 10,000 passes per window, 200% of a core.

The copilot only ever *asks* the controller to stop (a write to `/dev/dosewall`); it can't drive the motor. The 300 mmHg pressure limit stays in the control loop as a deterministic backstop.

## Limits, honestly

- QEMU on a cloud VM is not a pump. Absolute latencies would be lower and steadier on real hardware; the relative result (budgeted AI: deadlines met; unbudgeted AI: loop starves) is the point.
- The IV line, sensor and syringe drive are simulated in-process; the model is trained on that simulator, not on clinical data.
- The guardian is a single process. A production design would add a hardware watchdog and a motor interlock in hardware.
- Dosewall is a research demo, not a medical device.

## Repository map

```
src/dosewalld  controller + resource manager      src/guardian   watchdog + scheduling supervisor
src/copilotd   on-device occlusion model          src/dashd      HTTP dashboard (web/index.html)
src/common     plant model, MLP, shm, parser      tests/         host unit tests
image/         mkqnximage snippets                scripts/       SDP install, image build, QEMU run
tools/         training, evaluation, scenarios    docs/codelab   the codelab and its programs
```

## License

MIT. See [LICENSE](LICENSE).
