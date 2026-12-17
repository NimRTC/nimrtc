#!/usr/bin/env python3
"""measure_rt_latency.py -- measure the wakeup latency of a real-time loop.

This is the measurement half of the PREEMPT_RT baseline (embodied-AI P2).
It runs two periodic workers for a fixed duration and records how *late*
each wakeup was, then reports p50 / p99 / max per path as JSON:

  - the **control** path: a short period (default 1 ms), the shape of a
    teleoperation / motor-command loop;
  - the **media** path: a longer period (default 16.6 ms = 60 Hz), the
    shape of the capture / encode / send loop.

Why wakeup lateness is the right number: a periodic loop asks to sleep
until its next deadline; the time between the deadline and the moment the
thread actually runs is the scheduler's delay -- exactly what CPU
isolation, ``SCHED_FIFO`` and ``mlockall`` reduce, and exactly what a
control loop feels as jitter.  The measurement is the same on every kernel;
the *values* differ (a PREEMPT_RT kernel with a tuned setup gives a much
tighter tail), which is why the tool reports numbers rather than pass/fail.

Usage::

    python tools/measure_rt_latency.py --seconds 10
    python tools/measure_rt_latency.py --seconds 10 --realtime --cpu 3

``--realtime`` tries ``SCHED_FIFO`` and ``mlockall`` (needs privileges;
without them it reports what it could not do and keeps measuring on the
normal scheduler).  ``--cpu`` pins both workers to one CPU.

The output is one JSON object on stdout::

    {"seconds": 10.0, "control": {"period_ms": 1.0, "samples": 9900,
     "p50_us": ..., "p99_us": ..., "max_us": ...}, "media": {...},
     "realtime": {"requested": false, ...}}

Anything diagnostic goes to stderr, so the JSON stays parseable.
"""

from __future__ import annotations

import argparse
import json
import os
import platform
import statistics
import sys
import threading
import time

try:  # POSIX only -- the scheduling knobs do not exist on Windows.
    import resource  # noqa: F401  (imported for the mlockall half below)
except ImportError:  # pragma: no cover - Windows
    resource = None


def _percentile(sorted_values: list[float], fraction: float) -> float:
    """The nearest-rank percentile of an already sorted list."""
    if not sorted_values:
        return 0.0
    index = int(round(fraction * (len(sorted_values) - 1)))
    return sorted_values[max(0, min(index, len(sorted_values) - 1))]


def _summarise(latenesses_us: list[float], period_ms: float) -> dict:
    ordered = sorted(latenesses_us)
    return {
        "period_ms": period_ms,
        "samples": len(ordered),
        "p50_us": round(_percentile(ordered, 0.50), 1),
        "p99_us": round(_percentile(ordered, 0.99), 1),
        "max_us": round(ordered[-1], 1) if ordered else 0.0,
    }


def _pin_to_cpu(cpu: int) -> bool:
    """Pin the calling thread to @p cpu.  False when the platform cannot."""
    if cpu < 0:
        return False
    try:
        if hasattr(os, "sched_setaffinity"):  # Linux
            os.sched_setaffinity(0, {cpu})
            return True
        if sys.platform == "win32":
            # Windows has no portable thread-affinity call through `os`;
            # the value of the flag is on the Linux target anyway.
            return False
    except OSError:
        return False
    return False


def _try_realtime(priority: int) -> dict:
    """Try SCHED_FIFO + mlockall.  Reports what it achieved, honestly."""
    result = {"requested": True, "sched_fifo": False, "mlockall": False}
    # SCHED_FIFO
    try:
        param = os.sched_param(priority)
        os.sched_setscheduler(0, os.SCHED_FIFO, param)
        result["sched_fifo"] = True
    except (AttributeError, OSError) as exc:
        result["sched_fifo_error"] = str(exc)
    # mlockall -- keep the loop's pages resident so no page fault lands
    # inside a period.
    try:
        import ctypes
        libc = ctypes.CDLL("libc.so.6", use_errno=True)
        mcl_current, mcl_future = 1, 2
        if libc.mlockall(mcl_current | mcl_future) == 0:
            result["mlockall"] = True
        else:
            result["mlockall_error"] = os.strerror(ctypes.get_errno())
    except (OSError, AttributeError, ImportError) as exc:
        result["mlockall_error"] = str(exc)
    return result


def _worker(period_s: float, stop: threading.Event,
            lateness_us: list[float]) -> None:
    """Wake every @p period_s and record how late each wakeup was."""
    clock = time.perf_counter
    next_deadline = clock()
    while not stop.is_set():
        next_deadline += period_s
        now = clock()
        remaining = next_deadline - now
        if remaining > 0:
            time.sleep(remaining)
        now = clock()
        lateness_us.append(max(0.0, (now - next_deadline) * 1e6))
        # If we fell more than a period behind (the machine was busy),
        # re-anchor instead of accumulating a catch-up burst.
        if now - next_deadline > period_s:
            next_deadline = now


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(
        description="Measure the wakeup latency of a periodic loop "
                    "(the PREEMPT_RT baseline).")
    parser.add_argument("--seconds", type=float, default=10.0,
                        help="measurement duration (default: 10)")
    parser.add_argument("--control-period-ms", type=float, default=1.0,
                        help="control path period (default: 1.0)")
    parser.add_argument("--media-period-ms", type=float, default=16.6,
                        help="media path period (default: 16.6, 60 Hz)")
    parser.add_argument("--realtime", action="store_true",
                        help="try SCHED_FIFO + mlockall (needs privileges)")
    parser.add_argument("--priority", type=int, default=80,
                        help="SCHED_FIFO priority for --realtime (default: 80)")
    parser.add_argument("--cpu", type=int, default=-1,
                        help="pin both workers to this CPU (default: none)")
    parser.add_argument("--json-out", default="",
                        help="also write the JSON here (default: stdout only)")
    args = parser.parse_args(argv)

    if args.seconds <= 0:
        parser.error("--seconds must be positive")
    if args.control_period_ms <= 0 or args.media_period_ms <= 0:
        parser.error("periods must be positive")

    realtime = {"requested": False}
    if args.realtime:
        realtime = _try_realtime(args.priority)
    pinned = _pin_to_cpu(args.cpu)

    stop = threading.Event()
    control_us: list[float] = []
    media_us: list[float] = []
    control = threading.Thread(
        target=_worker,
        args=(args.control_period_ms / 1000.0, stop, control_us),
        name="control-path")
    media = threading.Thread(
        target=_worker,
        args=(args.media_period_ms / 1000.0, stop, media_us),
        name="media-path")

    started = time.perf_counter()
    control.start()
    media.start()
    time.sleep(args.seconds)
    stop.set()
    control.join()
    media.join()
    elapsed = time.perf_counter() - started

    report = {
        "seconds": round(elapsed, 3),
        "kernel": platform.release(),
        "os": platform.system(),
        "control": _summarise(control_us, args.control_period_ms),
        "media": _summarise(media_us, args.media_period_ms),
        "realtime": realtime,
        "cpu_pinned": pinned,
    }
    text = json.dumps(report, indent=2, sort_keys=True)
    print(text)
    if args.json_out:
        with open(args.json_out, "w", encoding="utf-8") as handle:
            handle.write(text + "\n")
    if control_us:
        print(f"[measure_rt_latency] control median "
              f"{statistics.median(control_us):.1f} us", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
