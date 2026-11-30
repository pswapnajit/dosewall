# Dosewall

**An infusion-pump controller for QNX OS 8.0 that keeps its 500 Hz dosing deadline while an on-device AI shares the CPU, and stops the pump safely when the AI or the controller misbehaves.**

> Status: work in progress during the QNX Global Hackathon (Nov–Dec 2026). The QEMU results, screenshots and video link will be added here once they are measured on QNX 8.0.

Bedside devices are getting on-device AI: occlusion prediction, anomaly detection, smarter alarms. AI inference has a property that control loops hate: its **runtime is data-dependent and unbounded**. When an AI runs on the same processor as a dosing loop, a confusing input can make it eat the CPU exactly when the patient needs the pump to be steady.

Dosewall shows how QNX OS 8.0 lets both live on one core:

| Piece | What it does | QNX OS 8.0 feature |
|---|---|---|
| `dosewalld` control thread | 500 Hz syringe-drive loop with a 1 ms response deadline, its own jitter and deadline-miss histogram, and a 300 mmHg pressure-limit backstop | Timer **pulses** (`timer_create` + `SIGEV_PULSE`), `MsgReceivePulse`, `SCHED_FIFO`, runmask |
| `/dev/dosewall` | `cat` for status, `echo rate 120 >` for commands; commands apply at a period boundary | **Resource manager** (`resmgr_attach`, iofunc); client-priority inheritance |
| `guardian` | Watchdog on heartbeat pulses: respawns a dead controller, or drops the motor interlock if the controller is starved | Separate process (**microkernel isolation**), `posix_spawn`, `_NTO_CHF_FIXED_PRIORITY` channel |
| `guardian` (supervisor) | Imposes the AI's CPU budget from outside, then measures it | **`SCHED_SPORADIC`** via `SchedSet()`, per-thread **CPU-time clocks** `ClockId()`/`ClockTime()` |
| `copilotd` | MLP occlusion detector with Monte-Carlo dropout on the live pressure stream; drops stale windows when behind | Fixed-priority channel so a "new data" pulse can't raise its priority |
| `dashd` | Live dashboard served **from the QNX target** at priority 10 | io-sock BSD sockets |
| `scripts/build-image.sh` | Boot image that starts the guardian at boot | **`mkqnximage`** snippets, QEMU target |

QNX OS 8.0 dropped the adaptive partitioning scheduler (APS) that 7.x used for CPU budgets. Dosewall uses what the 8.0 kernel offers instead: a sporadic server, imposed by a supervisor, and verified with thread CPU-time clocks.

## Build and run (QNX SDP 8.0, QEMU x86_64)

- **QNX version:** QNX OS 8.0 / QNX SDP 8.0 (free QNX Everywhere licence)
- **Target:** QEMU x86_64 guest built with `mkqnximage --type=qemu` (aarch64le also builds: `make ARCH=aarch64le`)
- **Toolchain:** `qcc -Vgcc_ntox86_64` (GCC 12, from SDP 8.0) on an Ubuntu 22.04 x86_64 host

```bash
scripts/setup-sdp.sh                 # once: installs SDP 8.0 (asks for your myQNX login)
source ~/qnx800/qnxsdp-env.sh
make                                 # build/x86_64/{dosewalld,guardian,copilotd,dashd}
scripts/build-image.sh               # QNX 8.0 QEMU image that boots into Dosewall
scripts/run-qemu.sh                  # boots it; prints the dashboard URL
```

A GitHub Codespace definition is in `.devcontainer/`. Host-only checks (no QNX needed): `make test eval`.

## License

MIT. See [LICENSE](LICENSE).
