#!/usr/bin/env python3
"""The signalling bridge for the device-call evidence run.

Two processes, one on each side of a real NAT, exchange their SDP and
their ICE candidates through this bridge.  The bridge is a **relay**, not
a filter: it forwards every line verbatim, in both directions.

That is the whole point of the contrast with the CI leg, whose bridge
*hides* the non-relay candidates to simulate a NAT.  Here the NAT is
real -- a kernel MASQUERADE in a WSL network namespace -- so the bridge
must not simulate anything, or the evidence would prove the simulation
rather than the network.

Usage:
    device_call_bridge.py --peer-a <cmd...> --peer-b <cmd...> --out <dir>

The bridge spawns both peers, connects their stdins/stdout, and writes
whatever each peer wrote to stderr into the output directory.
"""

import argparse
import json
import os
import subprocess
import sys
import threading
import time


def pump(src, dst, log_path, tag, lock):
    """Forward every newline-delimited line from src to dst."""
    buf = ""
    with open(log_path, "a", encoding="utf-8") as log:
        while True:
            chunk = src.readline()
            if not chunk:
                break
            buf += chunk
            if not chunk.endswith("\n"):
                continue
            line = buf
            buf = ""
            with lock:
                log.write(f"[{tag}] {line}")
                log.flush()
            if dst is None:
                continue
            try:
                dst.write(line)
                dst.flush()
            except (BrokenPipeError, ValueError):
                # The peer is gone; the exit codes are what judge the run.
                break


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--peer-a", nargs=argparse.REMAINDER, required=True)
    ap.add_argument("--peer-b", nargs=argparse.REMAINDER, required=True)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()

    os.makedirs(args.out, exist_ok=True)

    a_cmd, b_cmd = args.peer_a, args.peer_b
    # argparse.REMAINDER captures the separator; drop a leading '--'.
    if a_cmd and a_cmd[0] == "--":
        a_cmd = a_cmd[1:]
    if b_cmd and b_cmd[0] == "--":
        b_cmd = b_cmd[1:]

    a = subprocess.Popen(a_cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE, text=True, encoding="utf-8",
                         errors="replace", bufsize=1)
    b = subprocess.Popen(b_cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE, text=True, encoding="utf-8",
                         errors="replace", bufsize=1)

    lock = threading.Lock()
    t1 = threading.Thread(target=pump, args=(a.stdout, b.stdin,
                                             os.path.join(args.out, "signal.log"),
                                             "a->b", lock), daemon=True)
    t2 = threading.Thread(target=pump, args=(b.stdout, a.stdin,
                                             os.path.join(args.out, "signal.log"),
                                             "b->a", lock), daemon=True)
    t1.start()
    t2.start()

    def drain(stream, path):
        with open(path, "a", encoding="utf-8") as f:
            for line in stream:
                f.write(line)
                f.flush()

    d1 = threading.Thread(target=drain, args=(a.stderr,
                        os.path.join(args.out, "peer_a.stderr")), daemon=True)
    d2 = threading.Thread(target=drain, args=(b.stderr,
                        os.path.join(args.out, "peer_b.stderr")), daemon=True)
    d1.start()
    d2.start()

    rc_a = a.wait()
    rc_b = b.wait()
    time.sleep(0.3)

    result = {
        "record": "nimrtc-device-call-run/1",
        "peer_a": {"cmd": a_cmd, "exit_code": rc_a},
        "peer_b": {"cmd": b_cmd, "exit_code": rc_b},
    }
    with open(os.path.join(args.out, "run.json"), "w", encoding="utf-8") as f:
        json.dump(result, f, indent=2)

    print(json.dumps(result, indent=2))
    return 0 if (rc_a == 0 and rc_b == 0) else 1


if __name__ == "__main__":
    sys.exit(main())
