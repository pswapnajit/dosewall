# Codelab: Give a runaway thread a CPU budget on QNX OS 8.0, without APS

**Duration:** about 45 minutes · **Level:** intermediate C · **Target:** QNX OS 8.0 on QEMU x86_64 (any QNX 8.0 target works)

On QNX 7.x you would put a greedy component in an **adaptive partition** (APS) and give it, say, 30% of the CPU. **QNX OS 8.0 has no APS.** So how do you stop a high-priority thread that wants more CPU than exists, such as an AI inference loop, from starving your control loop?

In this codelab you will:

1. Build a **100 Hz periodic task** driven by a **timer pulse**, which counts the periods it misses.
2. Start a **runaway thread** above it and watch the loop starve.
3. Put the runaway thread under a **sporadic-server budget** (`SCHED_SPORADIC`) with `SchedSet()`, **from another process**, with no cooperation from the thread.
4. **Prove** the budget holds with the thread's **CPU-time clock** (`ClockId()` + `ClockTime()`), and learn why the worst case is about 2 ms rather than 1 ms: **QNX 8.0 timers and budgets work on the clock tick**.
5. Catch the thread **escaping** its budget by changing its own scheduling, and put the budget back.
6. Avoid one trap: **pulse priority inheritance** quietly undoing your scheduling.

These are the mechanisms the Dosewall infusion controller in this repository uses. You don't need Dosewall to follow along: the three programs live in [`code/`](code/). **Every output below is real**, captured on QNX OS 8.0.0 in QEMU. The raw capture is in [`captured-output.txt`](captured-output.txt).

---

## What you need

- A Linux x86_64 host (Ubuntu 22.04/24.04) with **QNX SDP 8.0** installed. The free non-commercial licence from [QNX Everywhere](https://www.qnx.com/products/everywhere/) is enough. [`scripts/setup-sdp.sh`](../../scripts/setup-sdp.sh) does an unattended install. A GitHub Codespace works too: this repository's [devcontainer](../../.devcontainer/devcontainer.json) has everything else.
- `qemu-system-x86` from your distribution, ideally with KVM.
- This repository.

```bash
source ~/qnx800/qnxsdp-env.sh
cd docs/codelab/code && make            # builds loop, hog, budget with qcc
```

## Step 1: Boot a QNX OS 8.0 target in QEMU

`mkqnximage` ships with SDP 8.0 and builds a ready-to-boot VM image in the current directory. The default VM has **2 CPUs**, which this codelab relies on: the programs fight over CPU 0, and the supervisor watches from CPU 1.

```bash
mkdir -p ~/qnx-vm && cd ~/qnx-vm
mkqnximage --type=qemu --arch=x86_64 --build
nohup mkqnximage --run=-h > run.log 2>&1 &        # headless, in the background
TARGET=$(mkqnximage --getip)                       # needs ping; or read the DHCP lease
scp ~/dosewall/docs/codelab/code/{loop,hog,budget} root@$TARGET:/data/home/root/   # password: root
ssh root@$TARGET
```

> mkqnximage images are deliberately insecure (root/root, root ssh) because they're meant for experiments. Never ship one.

## Step 2: A periodic task on a timer pulse

Open [`code/loop.c`](code/loop.c). The core of it is a handful of QNX calls:

```c
int chid = ChannelCreate(_NTO_CHF_PRIVATE);              // a channel only we can use
int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);

struct sigevent ev;
SIGEV_PULSE_INIT(&ev, coid, 40, 1, 0);                   // deliver a PULSE, priority 40
timer_create(CLOCK_MONOTONIC, &ev, &t);
arm(t, t0);                                              // one-shot, absolute time
...
MsgReceivePulse(chid, &p, sizeof p, NULL);               // block until the next period
arm(t, t0 + (k + 1) * PERIOD_NS);                        // re-arm from the ideal grid
```

where `arm()` is `timer_settime(t, TIMER_ABSTIME, ...)` with `it_interval` left at zero.

Why a pulse rather than a signal or `nanosleep()`? A pulse is a tiny, non-blocking message. The timer can't be blocked by the receiver, the receiver wakes at the pulse's priority, and the same receive loop can later take other events (heartbeats, commands). This is the idiomatic QNX event loop.

Why re-arm a one-shot timer instead of setting `it_interval` once? A periodic timer reloads itself, and its expiries are only as anchored as that reload. In Dosewall on QNX 8.0 in QEMU, a controller restarted by its watchdog had its periodic timer settle a constant **2.9 ms** after the grid it was started on, and stay there. That is more than a 1 ms tick, so the grid itself had shifted, and under load those 2.9 ms pushed it past its deadline. Re-arming from `t0 + (k+1) × period` costs one kernel call per period, and a late expiry can't carry over. Every restart since has released within about 1 ms of the grid.

The loop works out **which period it is in** from the clock, so a period it never got to run is counted as missed instead of being silently absorbed:

```c
int64_t k = (wake - t0) / PERIOD_NS;
if (k <= last_k) continue;                 // stale pulse queued during a stall
missed += k - last_k - 1;                  // periods that never ran
```

It runs at `SCHED_FIFO` priority 40 and pins itself to CPU 0 (`ThreadCtl(_NTO_TCTL_RUNMASK, 0x1)`), so the next steps contend for one core, as on a small single-core controller. Run it:

```text
# ./loop
periods   100  missed 0  release delay: mean  909 us, worst 1357 us
periods   200  missed 0  release delay: mean  892 us, worst  948 us
periods   300  missed 0  release delay: mean  888 us, worst  953 us
periods   400  missed 0  release delay: mean  892 us, worst  993 us
periods   500  missed 0  release delay: mean  891 us, worst  989 us
```

**Release delay** is how long after the ideal release time (t0 + k × period) the thread actually woke. Why a steady 0.9 ms, and never close to zero?

### The tick lesson

On QNX OS 8.0 a timer expires on the **system clock tick** (1 ms on this target), not at the exact nanosecond you asked for. The release comes on a tick after the programmed time, plus the time to deliver the pulse and switch to the thread. Where the ticks fall relative to your whole-millisecond grid is fixed for a boot but differs between boots, so your mean may be anywhere from about 0.2 to 1.1 ms; we've seen both. `ClockPeriod()`, which changed the tick on earlier releases, returned "Not supported" on our 8.0 target. Now try a 2 ms period:

```text
# ./loop 2
periods   500  missed 2  release delay: mean  875 us, worst 1458 us
periods  1000  missed 2  release delay: mean  853 us, worst  935 us
periods  1500  missed 2  release delay: mean  856 us, worst  947 us
```

Missed periods on an idle target, though the mean is the same 0.85 ms. Run it a few times and you'll see 0 to 5 missed in 3 seconds, with worst delays of 1.7 to 1.9 ms: once in a while an expiry lands a tick later than usual. At 10 ms that is noise; at 2 ms the extra tick plus the phase is a whole period. So: **choose periods that are many ticks long, and give the deadline at least one tick of slack beyond the phase.** That's why Dosewall runs its control law at 100 Hz with a 5 ms deadline, sampling the pressure sensor 5 times per period.

## Step 3: Add a runaway "AI"

[`code/hog.c`](code/hog.c) is the worst kind of neighbour. It runs at priority **45**, above the loop's 40, on the same CPU, and never blocks. Real AI code does this when a data-dependent loop (beam search, sampling, a retry storm) runs long.

In a second ssh session (or with `&`):

```text
# ./hog &
hog: pid 913427 tid 1, spinning at priority 45 on CPU 0
```

The loop's output **stops**. It isn't printing slowly; it gets no CPU at all, because a higher-priority ready thread always wins on that core. Kill the hog after 4 seconds (`slay hog`) and the loop reports what it lost:

```text
periods   200  missed 0    release delay: mean  899 us, worst  972 us
periods   649  missed 399  release delay: mean 1056 us, worst 9114 us
periods   749  missed 399  release delay: mean  896 us, worst  954 us
```

399 periods, 4 seconds of no dosing. Lowering the hog's priority would "fix" this, but often the AI must preempt the loop briefly: an occlusion alarm has to get through quickly. What you want is **high priority, but only for a bounded share of the CPU**.

## Step 4: Impose a sporadic-server budget from outside

`SCHED_SPORADIC` (the POSIX sporadic server) gives a thread two priorities and a budget:

- it runs at `sched_priority` (45) until it has used `sched_ss_init_budget` (1 ms) of CPU;
- then it drops to `sched_ss_low_priority` (5) until that budget is replenished, `sched_ss_repl_period` (10 ms) after it was consumed.

So the hog gets at most **1 ms in every 10 at high priority**, and anything else at priority 5, below everything that matters.

The key point is that **the hog doesn't have to cooperate**. On QNX, `SchedSet()` can change any thread's scheduling given its pid and tid (and the `PROCMGR_AID_PRIORITY` ability, which root has). From [`code/budget.c`](code/budget.c):

```c
static struct sched_param p;
p.sched_priority        = 45;              // while it has budget
p.sched_ss_low_priority = 5;               // once the budget is spent
p.sched_ss_max_repl     = 8;               // pending replenishments
p.sched_ss_repl_period.tv_nsec = 10 * 1000000L;
p.sched_ss_init_budget.tv_nsec =  1 * 1000000L;
SchedSet(pid, tid, SCHED_SPORADIC, &p);
```

Start `loop`, then `hog`, then the supervisor two seconds later:

```text
# ./budget 987155 1 1 10 &
pid 987155 tid 1 is now SCHED_SPORADIC: prio 45 for 1 ms every 10 ms, else 5
```

The loop comes back, and `missed` stops growing:

```text
periods   200  missed 0    release delay: mean  913 us, worst 1277 us
periods   450  missed 201  release delay: mean  964 us, worst 2893 us   <- the 2 s before budget ran
periods   550  missed 201  release delay: mean 1120 us, worst 2976 us
periods   650  missed 201  release delay: mean 1147 us, worst 2986 us
periods   750  missed 201  release delay: mean 1145 us, worst 3008 us
periods   850  missed 201  release delay: mean 1142 us, worst 3028 us
```

## Step 5: Prove it with the thread's CPU-time clock

A budget you can't measure is a hope. Every QNX thread has a CPU-time clock, and `ClockId(pid, tid)` gives you its id from another process:

```c
clockid_t clk = ClockId(pid, tid);
ClockTime(clk, NULL, &cur);                // nanoseconds of CPU this thread has used
```

`budget` divides that by the measured wall time once a second, next to `SchedGet()`, which also reports the thread's **current** priority (`sched_curpriority`):

```text
thread CPU  97.8%   policy SPORADIC   current prio 45
thread CPU  98.0%   policy SPORADIC   current prio 5
thread CPU  97.3%   policy SPORADIC   current prio 5
thread CPU  97.4%   policy SPORADIC   current prio 5
```

Read the two outputs together:

- **The hog still gets about 98% of CPU 0.** It runs at priority 45 for 1 ms per 10, and at priority 5 the rest of the time, which on this core is everything the loop doesn't use. The budget costs the AI almost nothing.
- **The loop misses nothing.** Its release delay grows from about 0.9 ms to a worst of about 3.0 ms, because it sometimes wakes during the hog's high-priority slice.
- **Why 3.0 ms and not 1.9 ms?** Budget consumption is accounted on the clock tick too, so a slice can run on to the next tick: up to about 2 ms, plus the 0.9 ms baseline. Size your deadline for **budget + one tick + baseline delay**. Dosewall's 5 ms deadline leaves room for that.

> Measuring `CPU / 1 s` instead of `CPU / measured wall time` gives about 107%: 100 calls to `usleep(10000)` take about 1.07 s, because each sleep also rounds up to the tick. The tick again.

## Step 6: When the thread escapes its budget

The hog can undo all this with one call. Run `./hog escape`: after 5 seconds it does what a misbehaving runtime might,

```c
pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);   // back to plain FIFO 45
```

and the kernel allows it: a thread may set its own scheduling. So `budget` checks every 10 ms with `SchedGet()`, and re-imposes the budget if the policy has changed:

```c
if (SchedGet(pid, tid, &now) != SCHED_SPORADIC) {
    SchedSet(pid, tid, SCHED_SPORADIC, &p);
    printf("thread left SCHED_SPORADIC: budget re-imposed\n");
}
```

This time start the hog and budget it first, then start the loop:

```text
# ./hog escape & ./budget <pid> 1 1 10 & ./loop
hog: set myself back to SCHED_FIFO 45
thread CPU  97.6%   policy SPORADIC   current prio 5
thread CPU  97.5%   policy SPORADIC   current prio 5
thread left SCHED_SPORADIC: budget re-imposed
thread CPU  98.0%   policy SPORADIC   current prio 5
...
periods   400  missed 0  release delay: mean 1137 us, worst 2977 us
periods   500  missed 0  release delay: mean 1138 us, worst 2917 us
periods   600  missed 0  release delay: mean 1148 us, worst 2938 us
periods   700  missed 0  release delay: mean 1141 us, worst 2928 us
periods   800  missed 0  release delay: mean 1136 us, worst 2952 us
```

Zero missed periods across the escape. Two details make this work:

- **The supervisor must be able to run while the escaped thread spins.** Here it runs on CPU 1. On a single core it would need a priority above the AI's (Dosewall's guardian runs at FIFO 50).
- **The check interval bounds the damage.** An escaped thread can hold the core until the next check. 10 ms is a whole period of this loop, so a badly timed escape could still cost one. Dosewall's guardian checks every **2 ms** to keep that window well inside its 5 ms deadline.

## Step 7: The trap: pulses can undo your scheduling

Say your AI thread blocks in `MsgReceivePulse()` waiting for "new data" pulses from the control loop. By default, **a thread that receives a message or pulse is moved to the sender's priority**. That is QNX's priority inheritance, and it is usually what you want. Here it means:

- a pulse sent at priority 40 drags a budget-exhausted AI from 5 **up** to 40, around your sporadic budget;
- a pulse at a low priority could drag your watchdog **down**.

Create the receiving channel with `_NTO_CHF_FIXED_PRIORITY`, and receiving a pulse never changes the receiver's priority:

```c
int chid = ChannelCreate(_NTO_CHF_FIXED_PRIORITY);
```

`name_attach()` can't create such a channel. So Dosewall publishes `pid` + `chid` in shared memory, and clients `ConnectAttach()` to it directly.

Priority inheritance is the right default for **commands**, though. When the AI writes `alarm 0.97` to Dosewall's resource manager (`/dev/dosewall`), the resource-manager thread serves the request **at the AI's current priority**. The AI can't borrow priority by asking someone else to do its work.

## Recap

| Need | QNX OS 8.0 tool |
|---|---|
| Wake every N ms, drift-free | `timer_create` + `SIGEV_PULSE` + `TIMER_ABSTIME`, `MsgReceivePulse` |
| Plan for timer granularity | periods in whole ticks, deadline ≥ one tick of slack |
| Bound a high-priority thread's CPU (no APS in 8.0) | `SCHED_SPORADIC` |
| Do it from outside, without trusting the thread | `SchedSet(pid, tid, ...)` |
| Measure any thread's CPU use | `ClockId(pid, tid)` + `ClockTime()` |
| See a thread's effective priority, catch an escape | `SchedGet()` → policy and `sched_curpriority` |
| Stop pulses moving a thread's priority | `ChannelCreate(_NTO_CHF_FIXED_PRIORITY)` |
| Contend for one core on purpose | `ThreadCtl(_NTO_TCTL_RUNMASK, mask)` |

**Next:** see all of this in a complete system in the [Dosewall README](../../README.md). There, a guardian applies the budget to an on-device occlusion-detection model, catches escapes within 2 ms, restarts a killed controller in 20 ms, and a dashboard served from the QNX target shows the loop's response-time histogram live.

*Written for QNX SDP 8.0 by Swapnajit Patra, December 2026. MIT licence.*
