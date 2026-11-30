# Codelab: Give a runaway thread a CPU budget on QNX OS 8.0, without APS

**Duration:** about 45 minutes · **Level:** intermediate C · **Target:** QNX OS 8.0 on QEMU x86_64 (any QNX 8.0 target works)

On QNX 7.x you would put a greedy component in an **adaptive partition** (APS) and give it, say, 30% of the CPU. **QNX OS 8.0 has no APS.** Its new scheduler guarantees constant-time, low-latency scheduling, and APS did not fit that design. So how do you stop a high-priority thread that wants more CPU than exists, such as an AI inference loop, from starving your control loop?

In this codelab you will:

1. Build a **500 Hz periodic task** driven by a **timer pulse**, which counts the periods it misses.
2. Start a **runaway thread** above it and watch the loop starve.
3. Write a 60-line **supervisor** that puts the runaway thread under a **sporadic-server budget** (`SCHED_SPORADIC`) with `SchedSet()`, from another process, with no cooperation from the thread.
4. **Prove** the budget holds with the thread's **CPU-time clock** (`ClockId()` + `ClockTime()`).
5. Avoid one trap: **pulse priority inheritance** quietly undoing your scheduling. `_NTO_CHF_FIXED_PRIORITY` prevents it.

These are the same mechanisms the Dosewall infusion controller in this repository uses. You don't need Dosewall to follow along: the three programs live in [`code/`](code/).

---

## What you need

- A Linux x86_64 host (Ubuntu 22.04/24.04) with **QNX SDP 8.0** installed. The free [QNX Everywhere](https://www.qnx.com/products/everywhere/) licence is enough. [`scripts/setup-sdp.sh`](../../scripts/setup-sdp.sh) does an unattended install.
- `qemu-system-x86` from your distribution.
- This repository.

```bash
source ~/qnx800/qnxsdp-env.sh
cd docs/codelab/code && make            # builds loop, hog, budget with qcc
```

## Step 1: Boot a QNX OS 8.0 target in QEMU

`mkqnximage` ships with SDP 8.0 and builds a ready-to-boot VM image in the current directory:

```bash
mkdir -p ~/qnx-vm && cd ~/qnx-vm
mkqnximage --type=qemu --arch=x86_64 --run=-h     # headless; keeps running in the background
TARGET=$(mkqnximage --getip)
scp ~/dosewall/docs/codelab/code/{loop,hog,budget} root@$TARGET:/data/home/root/   # password: root
ssh root@$TARGET
```

> mkqnximage images are deliberately insecure (root/root, root ssh) because they're meant for experiments. Never ship one.

## Step 2: A periodic task on a timer pulse

Open [`code/loop.c`](code/loop.c). The core of it is three QNX calls:

```c
int chid = ChannelCreate(_NTO_CHF_PRIVATE);              // a channel only we can use
int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);

struct sigevent ev;
SIGEV_PULSE_INIT(&ev, coid, 40, 1, 0);                   // deliver a PULSE, priority 40
timer_create(CLOCK_MONOTONIC, &ev, &t);
timer_settime(t, TIMER_ABSTIME, &its, NULL);             // absolute: no drift
...
MsgReceivePulse(chid, &p, sizeof p, NULL);               // block until the next period
```

Why a pulse rather than a signal or `nanosleep()`? A pulse is a tiny, non-blocking message. The timer can't be blocked by the receiver, the receiver wakes at the pulse's priority, and the same `MsgReceive` loop can later accept other events (heartbeats, commands). This is the idiomatic QNX "event loop".

The loop works out **which period it is in** from the clock. A period it never got to run is counted as missed, instead of being silently absorbed:

```c
int64_t k = (wake - t0) / PERIOD_NS;
if (k <= last_k) continue;                 // stale pulse queued during a stall
missed += k - last_k - 1;                  // periods that never ran
```

Run it on the target:

```text
# ./loop
periods 500  missed 0  worst release delay ... us
periods 1000  missed 0  worst release delay ... us
```

The loop pins itself to CPU 0 (`ThreadCtl(_NTO_TCTL_RUNMASK, 0x1)`) so that the next step contends for one core, as on a small single-core controller.

## Step 3: Add a runaway "AI"

[`code/hog.c`](code/hog.c) is the worst kind of neighbour. It runs at priority **45**, above the loop's 40, on the same CPU, and never blocks. Real AI code does this when a data-dependent loop (beam search, Monte-Carlo sampling, a retry storm) runs long.

In a second ssh session:

```text
# ./hog
hog: pid 1234567 tid 1, spinning at priority 45 on CPU 0
```

The loop's output stops. It is not printing slowly; **it gets no CPU at all**, because a higher-priority ready thread always wins on that core. When you kill the hog, the loop reports how many periods it lost:

```text
periods 4500  missed 3480  worst release delay ... us
```

Lowering the hog's priority would "fix" this. But often the AI must preempt the loop briefly: an occlusion alarm has to get through quickly. What you want is **high priority, but only for a bounded share of the CPU**.

## Step 4: Impose a sporadic-server budget from outside

`SCHED_SPORADIC` (POSIX sporadic server) gives a thread two priorities and a budget:

- it runs at `sched_priority` (45) until it has used `sched_ss_init_budget` (3 ms) of CPU;
- then it drops to `sched_ss_low_priority` (5) until its budget is replenished, `sched_ss_repl_period` (10 ms) after it was consumed.

So the hog gets at most **30% of the CPU at high priority**, and anything else at priority 5, below everything that matters.

The key point is that **the hog doesn't have to cooperate**. On QNX, `SchedSet()` can change any thread's scheduling, given its pid and tid (and the `PROCMGR_AID_PRIORITY` ability, which root has). [`code/budget.c`](code/budget.c):

```c
struct sched_param p = {0};
p.sched_priority        = 45;              // while it has budget
p.sched_ss_low_priority = 5;               // once the budget is spent
p.sched_ss_max_repl     = 8;
p.sched_ss_repl_period.tv_nsec = 10 * 1000000L;
p.sched_ss_init_budget.tv_nsec =  3 * 1000000L;
SchedSet(pid, tid, SCHED_SPORADIC, &p);
```

With `loop` and `hog` both running:

```text
# ./budget 1234567 1 3 10
pid 1234567 tid 1 is now SCHED_SPORADIC: prio 45 for 3 ms every 10 ms, else 5
```

The loop starts printing again with `missed` no longer growing.

## Step 5: Prove it with the thread's CPU-time clock

A budget you can't measure is a hope. Every QNX thread has a CPU-time clock, and `ClockId(pid, tid)` gives you its id from another process:

```c
clockid_t clk = ClockId(pid, tid);
ClockTime(clk, NULL, &cur);                // nanoseconds of CPU this thread has used
```

`budget` samples it every second next to `SchedGet()`, which also reports the thread's **current** priority (`sched_curpriority`):

```text
thread CPU  ...%   policy SPORADIC   current prio 5
```

Here is how to read it. The hog wants 100% of a core. Under the budget it runs about 30% at priority 45, plus whatever is left over at priority 5. On an otherwise idle core that is everything the loop doesn't use. The loop still gets every period, because during the hog's priority-45 slices the loop simply runs a little later. With a 3 ms budget and a 2 ms period, size the deadline to tolerate that; Dosewall's is 1 ms after release.

## Step 6: The trap: pulses can undo your scheduling

Say your AI thread blocks in `MsgReceivePulse()` waiting for "new data" pulses from the control loop. By default, **a server thread that receives a message or pulse is moved to the sender's priority**. That is QNX's priority inheritance, and it is usually what you want. Here it means:

- a pulse sent at priority 40 drags a budget-exhausted AI from 5 **up** to 40, around your sporadic budget;
- a pulse at a low priority could drag your watchdog **down**.

Create the receiving channel with `_NTO_CHF_FIXED_PRIORITY`, and receiving a pulse never changes the receiver's priority:

```c
int chid = ChannelCreate(_NTO_CHF_FIXED_PRIORITY);
```

`name_attach()` can't create such a channel. So Dosewall publishes `pid` + `chid` in shared memory, and clients `ConnectAttach()` to it directly.

Priority inheritance is the right default for **commands**, though. When the AI writes `alarm 0.97` to Dosewall's resource manager (`/dev/dosewall`), the resource-manager thread serves the request **at the AI's current priority**. The AI cannot borrow priority by asking someone else to do its work.

## Recap

| Need | QNX OS 8.0 tool |
|---|---|
| Wake every N ms, drift-free | `timer_create` + `SIGEV_PULSE` + `TIMER_ABSTIME`, `MsgReceivePulse` |
| Bound a high-priority thread's CPU (no APS in 8.0) | `SCHED_SPORADIC` |
| Do it from outside, without trusting the thread | `SchedSet(pid, tid, ...)` |
| Measure any thread's CPU use | `ClockId(pid, tid)` + `ClockTime()` |
| See a thread's effective priority | `SchedGet()` → `sched_curpriority` |
| Stop pulses moving a thread's priority | `ChannelCreate(_NTO_CHF_FIXED_PRIORITY)` |
| Contend for one core on purpose | `ThreadCtl(_NTO_TCTL_RUNMASK, mask)` |

**Next:** see all of this in a complete system in the [Dosewall README](../../README.md), where a supervisor applies the budget to an on-device occlusion-detection model and a dashboard shows the loop's deadline-miss histogram live.

*Written for QNX SDP 8.0 by Swapnajit Patra, December 2026. MIT licence.*
