# The PREEMPT_RT baseline

This guide is the real-time half of the embodied-AI story: how to run
NimRTC's media and control threads on a Linux box so their wakeup jitter is
bounded, and how to *measure* that jitter so a claim about it is evidence
rather than folklore.

The alternative -- porting the engine to an RTOS -- was considered and
rejected: the SoC runs Linux for the camera / codec / network stack, the
motor loop lives on an MCU, and what the Linux side needs is not an RTOS
but a *bounded* scheduler delay.  That is what PREEMPT_RT plus the three
knobs below provide.

## What jitter you are fighting

A media or control thread asks the kernel to wake it at a deadline.  The
time between the deadline and the moment the thread actually runs is the
**wakeup latency**, and it has several independent sources:

| Source | What it looks like | What removes it |
|---|---|---|
| Involuntary preemption -- the kernel is in a non-preemptible section | a multi-millisecond spike, rare | a `PREEMPT_RT` kernel (turns most spinlocks into sleeping locks) |
| Other tasks on the same CPU | a broad tail (p99), not a spike | CPU isolation (`isolcpus` / `cpuset`) |
| Timer granularity | a floor of ~1–15 ms on an untuned host | a high-resolution timer + the RT kernel |
| Page faults / memory reclaim inside the loop | a spike when the loop first touches a buffer | `mlockall()` |
| Scheduler fairness -- the loop competes with normal tasks | a fat p99 | `SCHED_FIFO` |
| Device / driver IRQs | a periodic spike tied to a device | IRQ affinity away from the isolated CPU |

Each knob below addresses one row.  Applying only some of them gives a
partial result, which is why the measurement reports p50 / p99 / max
separately: p50 tells you the loop is running, p99 tells you whether
another task is stealing the CPU, and max tells you whether a
non-preemptible section or a page fault bit you.

## The kernel

Use a kernel built with `CONFIG_PREEMPT_RT=y`.  Most distributions ship
one (`linux-image-rt-amd64` on Debian/Ubuntu, `kernel-rt` on Fedora), and
mainline Linux has carried the RT patch set.  Check it with:

```bash
uname -v | grep -i -e preempt_rt -e "PREEMPT RT" || echo "not an RT kernel"
cat /sys/kernel/realtime 2>/dev/null   # 1 on a PREEMPT_RT kernel
```

Without an RT kernel everything else still helps (isolation, `SCHED_FIFO`,
`mlockall`), but the max latency stays capped by the longest
non-preemptible section in the kernel -- typically hundreds of microseconds
to a few milliseconds, and occasionally much worse.

## 1. Isolate a CPU

Reserve one CPU for the real-time threads so the scheduler never has to
choose between them and ordinary work.

`/etc/default/grub`:

```bash
GRUB_CMDLINE_LINUX="isolcpus=3,4 nohz_full=3,4 rcu_nocbs=3,4 irqaffinity=0-2"
```

then `update-grub` and reboot.  Each parameter does one thing:

- `isolcpus=3,4` -- removes CPUs 3 and 4 from the general scheduler's load
  balancing; nothing else is scheduled there unless pinned.
- `nohz_full=3,4` -- stops the periodic scheduler tick on those CPUs, so
  the tick cannot interrupt the loop.
- `rcu_nocbs=3,4` -- moves RCU callback processing off them.
- `irqaffinity=0-2` -- keeps device IRQs on the other CPUs.

Verify:

```bash
cat /sys/devices/system/cpu/isolated    # 3,4
```

If you cannot reboot, a `cpuset` cgroup achieves the same for a process
tree:

```bash
mkdir -p /sys/fs/cgroup/rt
echo 3 > /sys/fs/cgroup/rt/cpuset.cpus
echo 0 > /sys/fs/cgroup/rt/cpuset.mems
echo $$ > /sys/fs/cgroup/rt/cgroup.procs
```

## 2. `SCHED_FIFO` for the media / control threads

The default `SCHED_OTHER` scheduler is fair: a compile job will happily
preempt a control loop.  `SCHED_FIFO` is priority-ordered and never
preempted by a lower-priority task.

From the shell for a whole process (needs `CAP_SYS_NICE`, i.e. root or a
`RLIMIT_RTPRIO`/`rtprio` limit for the user):

```bash
chrt -f 80 ./your_app
```

or in-process (`--realtime` in the measurement tool does this):

```c
struct sched_param p = { .sched_priority = 80 };
sched_setscheduler(0, SCHED_FIFO, &p);
```

**Risk:** a busy `SCHED_FIFO` loop at priority 80 can starve the whole
system -- including the shell you would use to kill it.  Give the
watchdog more priority than the workers, never busy-wait in an RT thread,
and prefer a bounded priority (50–80) over the maximum.  Never give an RT
thread a lock that a normal-priority thread holds: that is classic
priority inversion, and the RT thread will wait on it (the RT kernel's PI
mutexes mitigate but do not remove it).

## 3. `mlockall()`

A page fault inside the loop is a multi-millisecond stall: the thread
sleeps while the kernel reads a page back from disk.  Lock the process's
memory:

```c
mlockall(MCL_CURRENT | MCL_FUTURE);
```

`MCL_CURRENT` locks what is mapped now, `MCL_FUTURE` what is mapped later
(so a growing jitter buffer stays resident).  It needs `CAP_IPC_LOCK` or a
`memlock` ulimit:

```bash
ulimit -l unlimited        # or set LimitMEMLOCK in the systemd unit
```

**Risk:** with `MCL_FUTURE` every later allocation is locked too, so a
memory leak becomes a system-wide allocation failure rather than a slow
process.  Cap the process's memory with `MemoryMax=` in its unit.

## 4. Measure it

`tools/measure_rt_latency.py` runs a periodic control loop (default 1 ms)
and a periodic media loop (default 16.6 ms = 60 Hz) for a fixed duration,
recording how late each wakeup was, and prints p50 / p99 / max per path as
JSON:

```bash
# On the target, pinned to the isolated CPU, with RT scheduling:
sudo python3 tools/measure_rt_latency.py \
    --seconds 60 --cpu 3 --realtime --json-out build/rt_latency.json

# On an ordinary desktop (the numbers are the desktop's, not the target's):
python tools/measure_rt_latency.py --seconds 10
```

The tool runs on any kernel; what changes is the number.  On Windows and
macOS the default timer granularity dominates (a ~15 ms floor is normal),
which is exactly the point: the comparison *is* the evidence for the tuning.

### How to read the result

A tuned PREEMPT_RT box with a 1 ms control period typically lands around:

| Metric | Tuned RT kernel | Untuned desktop |
|---|---|---|
| p50 | tens of microseconds | milliseconds |
| p99 | a few hundred microseconds | tens of milliseconds |
| max | well under 1 ms | tens of milliseconds |

The exact values depend on the board, the drivers and the load -- do not
treat those bands as a pass/fail threshold.  What matters is the *shape*:
a p99 that is far above p50 means another task competes for the CPU
(isolation or `SCHED_FIFO` missing); a max far above p99 means a
non-preemptible section or a page fault (RT kernel or `mlockall` missing).

## Checklist

- [ ] `PREEMPT_RT` kernel (`/sys/kernel/realtime` = 1)
- [ ] one CPU isolated (`isolcpus` / `nohz_full` / `rcu_nocbs`)
- [ ] IRQs kept off it (`irqaffinity`)
- [ ] media / control threads pinned to it and under `SCHED_FIFO`
- [ ] `mlockall(MCL_CURRENT | MCL_FUTURE)` with a memory cap
- [ ] `measure_rt_latency.py --realtime --cpu <N>` and the p99 recorded

## Where this sits

The Linux side of a robot gets *bounded* jitter from this baseline; the
hard real-time motor loop (the ~1 kHz current loop) belongs on the MCU of
the SoC's real-time core, not in this process.  This guide makes the Linux
half good enough to be a reliable peer, not to replace that loop.
