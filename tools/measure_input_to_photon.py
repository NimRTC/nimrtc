#!/usr/bin/env python3
# Copyright (c) 2026 NimRTC contributors.
# SPDX-License-Identifier: MIT
"""Measure input-to-photon latency on a real loopback session (plan J6).

The input-to-photon latency is the number that decides how a remote
desktop *feels*: from the instant the operator's input event is accepted
by the control plane to the instant the frame that reflects it is
presented.  This tool measures it over a **real loopback session** — the
device and the viewer run as two separate processes on 127.0.0.1 and
talk over real UDP (ICE / DTLS / SRTP), so the only difference from a
genuine two-machine run is the loopback address.  Nothing is simulated
inside the harness.

The timestamps come from the engine's ADR-017 **timeline**: the viewer
stamps the event at the instant `send_input_event()` accepts it, the
device applies it to the synthetic whack-a-mole game source, and the
viewer's QoE collector pairs the event with the first presented frame
whose ref-frame id is strictly greater (or the next presented frame for
an unbound event), taking the delta against the frame's render instant.
The engine half of this pairing is pinned by `tests/test_engine_qoe.cpp`;
this tool is the real-session half.

The viewer publishes the collector's percentiles on its periodic report
(`input_to_photon_p50=…` in ms today, `input_to_photon_p95_us=…` when a
viewer that prints it is built).  This tool reports p50/p95 in
milliseconds and parses both columns forward-compatibly.

Honest SKIPPED: when the measurement cannot run, the tool says
``SKIPPED`` with the reason — the remote-desktop binaries are not built
(`NIMRTC_BUILD_EXAMPLES=OFF`), or this host cannot generate input events
(a non-Windows host, or a session with no interactive desktop).  A SKIP
is not a failure and exits 0.

Usage:

    python tools/measure_input_to_photon.py
    python tools/measure_input_to_photon.py --duration 15
    python tools/measure_input_to_photon.py --build-dir build --json
"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
#: The signalling service and the clients live in the example directory.
EXAMPLE_DIR = os.path.abspath(os.path.join(HERE, "..", "examples", "remote-desktop"))
ROOT = os.path.abspath(os.path.join(HERE, ".."))

#: The markers the media binaries print when the session is over.  The
#: signalling clients keep running after this, so the marker — not the
#: client's exit code — is what ends the run (same set as tools/rd_lan.py).
MEDIA_END_MARKERS = ("state: closed", "engine open failed",
                     "error 0x", "the signalling channel closed")


class Skip(Exception):
    """The measurement cannot run on this host; str(e) is the reason."""


# ---------------------------------------------------------------------------
# Input generation
#
# The viewer polls the operator's local mouse and keyboard (GetCursorPos
# / GetAsyncKeyState) and coalesces pointer motion to the display rate.
# To measure input-to-photon the session needs a stream of *real* input,
# so this tool moves the actual cursor on the interactive desktop.  Any
# motion counts as liveness for the device's dead-man watchdog, so the
# jitter keeps the session alive as well as producing samples.
# ---------------------------------------------------------------------------

class _Jitter:
    """A small cursor jitter that produces a steady stream of motion."""

    # The 3x3 neighbourhood, walked in a cycle.  A few pixels is enough:
    # GetCursorPos reports integer coordinates, so a 1px step can
    # quantise to nothing; 6px always changes the position.
    STEPS = [(6, 0), (0, 6), (-6, 0), (0, -6)]

    def __init__(self):
        import ctypes
        self._ctypes = ctypes
        self._user32 = ctypes.windll.user32
        class Point(ctypes.Structure):
            _fields_ = [("x", ctypes.c_long), ("y", ctypes.c_long)]
        self._point = Point()
        if not self._user32.GetCursorPos(ctypes.byref(self._point)):
            raise Skip("no interactive desktop: GetCursorPos() failed")
        self._x = int(self._point.x)
        self._y = int(self._point.y)
        self._origin = (self._x, self._y)
        # Prove the cursor is movable before committing to the run: a
        # secure desktop or a session without input rights would produce
        # a session that measures nothing.
        self._probe()

    def _probe(self) -> None:
        probe_x, probe_y = self._x, self._y
        if not self._user32.SetCursorPos(probe_x + 1, probe_y + 1):
            raise Skip("SetCursorPos() failed — no input rights on this session")
        self._point.x = 0
        self._point.y = 0
        self._user32.GetCursorPos(self._ctypes.byref(self._point))
        if (self._point.x, self._point.y) == (probe_x, probe_y):
            raise Skip("SetCursorPos() did not move the cursor — "
                       "the desktop is not interactive")
        # Back where the run starts.
        self._user32.SetCursorPos(probe_x, probe_y)

    def step(self, index: int) -> None:
        dx, dy = self.STEPS[index % len(self.STEPS)]
        self._x += dx
        self._y += dy
        self._user32.SetCursorPos(self._x, self._y)

    def restore(self) -> None:
        """Return the cursor to where it was before the run."""
        self._user32.SetCursorPos(self._origin[0], self._origin[1])


def make_input_driver():
    """Return a _Jitter when real input can be produced, else raise Skip."""
    if os.name != "nt":
        raise Skip("input generation is Windows-only (GetCursorPos / "
                   "SetCursorPos); a non-Windows host has no input device "
                   "to poll")
    return _Jitter()


# ---------------------------------------------------------------------------
# The session
# ---------------------------------------------------------------------------

def start_service(port: int, host: str = "127.0.0.1"):
    return subprocess.Popen(
        [sys.executable, os.path.join(EXAMPLE_DIR, "signalling.py"),
         "--host", host, "--port", str(port)],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )


def start_client(role: str, url: str, extra, log_path: str):
    cmd = [sys.executable, os.path.join(EXAMPLE_DIR, "client.py"),
           "--role", role, "--url", url] + extra
    # stdout and stderr both go to the log: the pairing code is printed
    # on stdout and the media binary's diagnostics on stderr.  The media
    # binaries are found through client.py's `--binary`, which accepts an
    # explicit exe path for each role.
    env = dict(os.environ, PYTHONUNBUFFERED="1")
    log = open(log_path, "w", encoding="utf-8")
    return subprocess.Popen(cmd, stdout=log, stderr=log, text=True, env=env)


def read_pairing_code(log_path: str, timeout: float = 20.0) -> str:
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            with open(log_path, "r", encoding="utf-8") as fh:
                text = fh.read()
        except OSError:
            text = ""
        match = re.search(r"pairing code:\s*(\d{6})", text)
        if match:
            return match.group(1)
        time.sleep(0.3)
    raise RuntimeError("the device never printed a pairing code")


def media_session_finished(log_path: str) -> bool:
    try:
        with open(log_path, "r", encoding="utf-8", errors="replace") as fh:
            text = fh.read()
    except OSError:
        return False
    return any(marker in text for marker in MEDIA_END_MARKERS)


def wait_for_media_end(proc, log_path: str, timeout: float) -> int:
    """Wait until the *media* session is over, then stop the client."""
    deadline = time.time() + timeout
    while time.time() < deadline:
        if proc.poll() is not None:
            return 0 if media_session_finished(log_path) else (proc.returncode or 1)
        if media_session_finished(log_path):
            return 0
        time.sleep(0.3)
    return wait_for(proc, 1)


def wait_for(proc, timeout: float) -> int:
    try:
        return proc.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        proc.terminate()
        try:
            return proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
            return -1


def terminate(proc) -> None:
    if proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()


# ---------------------------------------------------------------------------
# The QoE report parsing
# ---------------------------------------------------------------------------

def _read_log(log_path: str) -> str:
    try:
        with open(log_path, "r", encoding="utf-8", errors="replace") as fh:
            return fh.read()
    except OSError:
        return ""


def _last(pattern: str, text: str):
    matches = re.findall(pattern, text)
    return matches[-1] if matches else None


def parse_viewer_report(viewer_log: str) -> dict:
    """Extract the last QoE numbers from the viewer's periodic report.

    The report line is::

        [rd_viewer] latency_ms p50=… p95=… input_to_photon_p50=…
        presented=… freeze_count=…

    `latency_ms` is the frame pipeline's capture→render latency.  The
    `input_to_photon_p50` is the engine-published input-to-photon p50 in
    milliseconds.  A viewer that also prints the collector's p95 emits it
    as `input_to_photon_p95_us=` (microseconds); the parse is
    forward-compatible with that column.
    """
    text = _read_log(viewer_log)

    def _f(pattern: str):
        value = _last(pattern, text)
        return float(value) if value is not None else None

    def _i(pattern: str):
        value = _last(pattern, text)
        return int(value) if value is not None else None

    return {
        "input_to_photon_p50_ms": _f(r"input_to_photon_p50=([0-9.]+)"),
        "input_to_photon_p95_us": _i(r"input_to_photon_p95_us=(\d+)"),
        "frame_p50_ms": _f(r"latency_ms p50=([0-9.-]+) p95="),
        "frame_p95_ms": _f(r"latency_ms p50=[0-9.-]+ p95=([0-9.-]+)"),
        "presented": _i(r"presented=(\d+)"),
        "freeze_count": _i(r"freeze_count=(\d+)"),
    }


def fmt_ms(value) -> str:
    if value is None:
        return "n/a"
    return f"{value:.1f}"


# ---------------------------------------------------------------------------
# Binary location
# ---------------------------------------------------------------------------

def find_rd_binaries(build_dir: str):
    """Locate rd_device / rd_viewer under a build tree, newest first.

    Both the flat layout (`<build>/examples/Debug/rd_device.exe`) and the
    per-target layout (`<build>/examples/rd_device/rd_device.exe`) are
    searched, plus a recursive sweep for any other layout.  Returns
    (device_exe, viewer_exe), or None when either is missing.
    """
    exe = ".exe" if os.name == "nt" else ""
    found = {}
    for name in ("rd_device", "rd_viewer"):
        target = name + exe
        candidates = []
        if os.path.isdir(build_dir):
            for tree in sorted(os.listdir(build_dir)):
                base = os.path.join(build_dir, tree)
                if not os.path.isdir(base):
                    continue
                candidates += [
                    os.path.join(base, "examples", target),
                    os.path.join(base, "examples", name, target),
                    os.path.join(base, "examples", "Debug", target),
                    os.path.join(base, "examples", "Release", target),
                    os.path.join(base, "Debug", "examples", target),
                    os.path.join(base, "Release", "examples", target),
                ]
            for path, dirs, files in os.walk(build_dir):
                if target in files:
                    candidates.append(os.path.join(path, target))
        hits = [c for c in candidates if os.path.isfile(c)]
        if not hits:
            return None
        found[name] = max(hits, key=os.path.getmtime)
    return found["rd_device"], found["rd_viewer"]


# ---------------------------------------------------------------------------
# The measurement
# ---------------------------------------------------------------------------

def run_session(args, device_exe: str, viewer_exe: str, jitter):
    log_dir = os.path.join(ROOT, "build", "e2e")
    os.makedirs(log_dir, exist_ok=True)
    device_log = os.path.join(log_dir, "measure_input_to_photon_device.log")
    viewer_log = os.path.join(log_dir, "measure_input_to_photon_viewer.log")

    url = f"ws://127.0.0.1:{args.port}"
    service = start_service(args.port)
    time.sleep(1.5)

    device = start_client("device", url, [
        "--media", "rd", "--duration", str(args.duration),
        "--no-stun", "--game-source", "--inject", "--binary", device_exe,
    ], device_log)

    viewer = None
    jitter_thread = None
    stop_jitter = None
    device_rc = viewer_rc = -1
    try:
        code = read_pairing_code(device_log)

        viewer = start_client("viewer", url, [
            "--media", "rd", "--duration", str(args.duration),
            "--no-stun", "--code", code, "--binary", viewer_exe,
        ], viewer_log)

        # The input stream starts once the viewer is up, so the events
        # land on a live control plane.
        stop_jitter = threading.Event()
        jitter_thread = threading.Thread(
            target=jitter_loop, args=(jitter, stop_jitter), daemon=True)
        jitter_thread.start()

        device_rc = wait_for_media_end(device, device_log, args.duration + 30)
        viewer_rc = wait_for_media_end(viewer, viewer_log, 30)
    finally:
        if stop_jitter is not None:
            stop_jitter.set()
        if jitter_thread is not None:
            jitter_thread.join(timeout=3)
        service.terminate()
        try:
            service.wait(timeout=5)
        except subprocess.TimeoutExpired:
            service.kill()
        for proc in (device, viewer):
            if proc is not None:
                terminate(proc)
        jitter.restore()
    return device_log, viewer_log, device_rc, viewer_rc


def jitter_loop(jitter, stop: threading.Event) -> None:
    # The viewer polls every ~5ms and the pointer coalescer caps the
    # stream at the display rate; 12ms (≈80Hz) is comfortably above that,
    # so the coalescer is always full.
    index = 0
    while not stop.wait(0.012):
        jitter.step(index)
        index += 1


def measure(args) -> int:
    build_dir = args.build_dir or os.environ.get("NIMRTC_BUILD_DIR") \
        or os.path.join(ROOT, "build")
    build_dir = os.path.abspath(build_dir)

    binaries = find_rd_binaries(build_dir)
    if binaries is None:
        print(f"SKIPPED: no rd_device / rd_viewer binaries under {build_dir}")
        print("  The input-to-photon measurement needs the remote-desktop")
        print("  examples (NIMRTC_BUILD_EXAMPLES=ON).  With the default")
        print("  examples-off build this is expected; pass --build-dir to")
        print("  point at a tree that built them.")
        return 0

    try:
        jitter = make_input_driver()
    except Skip as exc:
        print(f"SKIPPED: cannot generate real input events on this host - {exc}")
        print("  The input-to-photon measurement needs a Windows session")
        print("  with an interactive desktop; without input events the QoE")
        print("  collector has nothing to pair.")
        return 0

    print(f"[measure] real loopback session: {binaries[0]} <-> {binaries[1]}")
    print(f"[measure] device captures the synthetic whack-a-mole game source; "
          f"the viewer sends real input and pairs it on the ADR-017 timeline")

    device_log, viewer_log, device_rc, viewer_rc = run_session(args, *binaries, jitter)

    report = parse_viewer_report(viewer_log)
    return publish_verdict(args, report, device_rc, viewer_rc, device_log, viewer_log)


def publish_verdict(args, report: dict, device_rc: int, viewer_rc: int,
                    device_log: str, viewer_log: str) -> int:
    print("=" * 70)
    print("--- device log (tail) ---")
    print(_read_log(device_log)[-3000:])
    print("--- viewer log (tail) ---")
    print(_read_log(viewer_log)[-3000:])
    print("=" * 70)
    print(f"rc device={device_rc} viewer={viewer_rc}")

    presented = report["presented"]
    if presented is None:
        print("FAIL: the viewer never reported a QoE line - the media plane")
        print("      did not come up (see the viewer log tail above)")
        return 1
    if presented <= 0:
        print("FAIL: no frame was presented - the media plane did not deliver")
        print("      a picture (see the viewer log tail above)")
        return 1

    p50 = report["input_to_photon_p50_ms"]
    p95_us = report["input_to_photon_p95_us"]
    p95 = p95_us / 1000.0 if p95_us is not None else None

    print(f"frames presented: {presented}  freeze_count: "
          f"{report['freeze_count'] if report['freeze_count'] is not None else 'n/a'}")
    if p50 is None:
        print("input-to-photon: p50=n/a p95=n/a  - no input event was paired with")
        print("  a presented frame.  Check that the viewer sent input and that the")
        print("  device injected it (the run uses --inject --game-source).")
        return 1
    print(f"input-to-photon: p50={fmt_ms(p50)} ms  p95={fmt_ms(p95)} ms")
    if p95 is None:
        print("  (p95 n/a: the current rd_viewer publishes only p50; the collector's")
        print("   snapshot carries input_to_photon_p95_us, and a viewer that prints")
        print("   it is parsed forward-compatibly - no tool change needed)")
    print(f"frame pipeline latency (context, not input-to-photon): "
          f"p50={fmt_ms(report['frame_p50_ms'])} ms  "
          f"p95={fmt_ms(report['frame_p95_ms'])} ms")

    verdict = {
        "measured_at": time.strftime("%Y-%m-%d %H:%M:%S"),
        "loopback": "127.0.0.1 real UDP (ICE/DTLS/SRTP)",
        "device": "rd_device --game-source",
        "viewer": "rd_viewer (default input)",
        "timeline": "ADR-017 cross-end timestamps (event accept -> frame render)",
        "frames_presented": presented,
        "freeze_count": report["freeze_count"],
        "input_to_photon_p50_ms": p50,
        "input_to_photon_p95_ms": p95,
        "input_to_photon_p95_published": p95_us is not None,
        "frame_pipeline_p50_ms": report["frame_p50_ms"],
        "frame_pipeline_p95_ms": report["frame_p95_ms"],
    }
    out = os.path.join(ROOT, "build", "e2e", "measure_input_to_photon.json")
    with open(out, "w", encoding="utf-8") as fh:
        json.dump(verdict, fh, indent=2, sort_keys=True)
    print(f"wrote {out}")

    if args.json:
        print(json.dumps(verdict, indent=2, sort_keys=True))
    return 0


def main() -> int:
    # A non-UTF-8 console (e.g. the Windows GBK code page) cannot encode
    # the checkmarks the media binaries print; replacing rather than
    # crashing keeps the verdict printable on any host.
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(errors="replace")
        except (AttributeError, ValueError):
            pass
    parser = argparse.ArgumentParser(
        description="Measure input-to-photon latency on a real loopback "
                    "session (plan J6).")
    parser.add_argument("--duration", type=int, default=15,
                        help="session length in seconds (default 15)")
    parser.add_argument("--port", type=int, default=8766,
                        help="signalling service port (default 8766)")
    parser.add_argument("--build-dir", default=None,
                        help="the build tree holding the rd binaries "
                             "(default: <repo>/build, or NIMRTC_BUILD_DIR)")
    parser.add_argument("--json", action="store_true",
                        help="also print the verdict as JSON")
    args = parser.parse_args()
    return measure(args)


if __name__ == "__main__":
    sys.exit(main())
