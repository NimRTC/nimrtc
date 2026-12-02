#!/usr/bin/env python3
"""Run the Gate B item-1 evidence session.

One process on the Windows host (the **device** machine: the real screen
capture and the real microphone) and one process inside the WSL
network namespace `peer-nat` (behind a real kernel NAT, so its host
candidates are unreachable from the Windows host).

The two are joined by a plain line relay -- **no candidate filtering**.
That is the point: the CI leg simulates a NAT by hiding the non-relay
candidates in the bridge; here the NAT is real (a SNAT rule in the
namespace), so the bridge must not simulate anything, or the evidence
would prove the simulation rather than the network.

Both sides reach each other only through the TLS-only TURN relay.

The I/O is **binary** on purpose: the peers write UTF-8 logs, and this
host's default codec (GBK) cannot decode them -- a text-mode reader
dies on the first byte it cannot decode and silently swallows the rest
of the log, which is exactly the log that says whether the call
connected.
"""

import argparse
import json
import os
import subprocess
import sys
import threading
import time

RELAY = "turn.nimrtc.local"
RELAY_PORT = "5349"
TURN_USER = "nimrtc"
TURN_PASS = "nimrtc-test-secret"
CA_WIN = r"D:\MyOpen\nimrtc-v14\examples\turn-server\secrets\ca\ca.pem"
CA_WSL = "/mnt/d/MyOpen/nimrtc-v14/examples/turn-server/secrets/ca/ca.pem"
WIN_EXE = r"D:\MyOpen\nimrtc-v14\build\examples\Release\device-call-evidence.exe"
PEER_BIN = "/root/nimrtc-linux/build/examples/device-call-evidence"
WSL_OUT = "/root/evidence/peer_nat.json"
WIN_OUT = r"D:\MyOpen\nimrtc-v14\build\evidence\device_windows.json"


def pump(src, dst, log_path, tag, lock):
    """Forward every newline-delimited line from src to dst, verbatim."""
    buf = b""
    with open(log_path, "ab") as log:
        while True:
            chunk = src.readline()
            if not chunk:
                break
            buf += chunk
            if not chunk.endswith(b"\n"):
                continue
            line, buf = buf, b""
            with lock:
                log.write(f"[{tag}] ".encode() + line)
                log.flush()
            if dst is None:
                continue
            try:
                dst.write(line)
                dst.flush()
            except (BrokenPipeError, ValueError, OSError):
                break


def drain(stream, path):
    """Copy a peer's stderr to a file, byte for byte."""
    with open(path, "ab") as f:
        while True:
            chunk = stream.read(4096)
            if not chunk:
                break
            f.write(chunk)
            f.flush()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--duration", type=int, default=25)
    ap.add_argument("--out-dir", default=r"D:\MyOpen\nimrtc-v14\build\evidence")
    ap.add_argument("--timeout", type=int, default=90)
    ap.add_argument(
        "--audio-device",
        default="",
        help=(
            "the capture device id on the device machine (e.g. 'portaudio:27'). "
            "Empty = the backend's default device.  This host's default input "
            "is a virtual ToDesk mic at 44.1 kHz, while the engine's PCM "
            "contract is 48 kHz, so the hardware mic has to be named."
        ),
    )
    ap.add_argument(
        "--bind-address",
        default="",
        help=(
            "the address the device machine binds and gathers host candidates "
            "on.  Empty = every interface, which includes this host's "
            "physical LAN address -- and the peer can reach THAT directly, "
            "so a direct pair can be nominated even when the relay is the "
            "only path the NAT leaves open.  Binding to the WSL vNIC "
            "(172.25.80.1) leaves the relay as the one usable path."
        ),
    )
    args = ap.parse_args()

    os.makedirs(args.out_dir, exist_ok=True)
    signal_log = os.path.join(args.out_dir, "signal.log")

    win_cmd = [
        WIN_EXE,
        "--role", "caller",
        "--turn-host", RELAY,
        "--turn-port", RELAY_PORT,
        "--turn-user", TURN_USER,
        "--turn-pass", TURN_PASS,
        "--turn-ca", CA_WIN,
        "--turn-sni", RELAY,
        "--duration", str(args.duration),
        "--out", WIN_OUT,
        "--capture", "auto",
        "--audio", "auto",
        "--content-hint", "text",
    ]
    if args.audio_device:
        win_cmd += ["--audio-device", args.audio_device]
    if args.bind_address:
        win_cmd += ["--bind-address", args.bind_address]

    peer_cmd = [
        "wsl", "-d", "Ubuntu-22.04", "--",
        "ip", "netns", "exec", "peer-nat",
        "env", f"NIMRTC_ICE_VERBOSE={os.environ.get('NIMRTC_ICE_VERBOSE', '')}",
        PEER_BIN,
        "--role", "callee",
        "--turn-host", RELAY,
        "--turn-port", RELAY_PORT,
        "--turn-user", TURN_USER,
        "--turn-pass", TURN_PASS,
        "--turn-ca", CA_WSL,
        "--turn-sni", RELAY,
        "--duration", str(args.duration),
        "--out", WSL_OUT,
        "--no-video",
        "--no-audio",
    ]

    print("=== the device machine (Windows) ===")
    print("   ", " ".join(win_cmd))
    print("=== the peer behind the NAT (Linux / peer-nat) ===")
    print("   ", " ".join(peer_cmd))

    win = subprocess.Popen(win_cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, bufsize=0)
    peer = subprocess.Popen(peer_cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, bufsize=0)

    lock = threading.Lock()
    threading.Thread(target=pump, args=(win.stdout, peer.stdin, signal_log, b"win->peer", lock),
                     daemon=True).start()
    threading.Thread(target=pump, args=(peer.stdout, win.stdin, signal_log, b"peer->win", lock),
                     daemon=True).start()
    threading.Thread(target=drain, args=(win.stderr,
                        os.path.join(args.out_dir, "device_windows.stderr")), daemon=True).start()
    threading.Thread(target=drain, args=(peer.stderr,
                        os.path.join(args.out_dir, "peer_nat.stderr")), daemon=True).start()

    # A watchdog: a peer that does not exit on its own (a device teardown
    # that hangs) must not turn the run into an indefinite wait.  The
    # timeout is reported, not hidden -- a timed-out run is not a pass.
    deadline = time.time() + args.timeout
    timed_out = False
    while win.poll() is None or peer.poll() is None:
        if time.time() > deadline:
            timed_out = True
            print(f"!! the run exceeded {args.timeout}s -- the peers are killed")
            win.kill()
            peer.kill()
            break
        time.sleep(0.5)

    rc_win = win.wait()
    rc_peer = peer.wait()
    time.sleep(0.5)

    result = {
        "record": "nimrtc-device-call-run/1",
        "timed_out": timed_out,
        "device_machine": {"cmd": win_cmd, "exit_code": rc_win,
                           "evidence": WIN_OUT},
        "nat_peer": {"cmd": peer_cmd, "exit_code": rc_peer,
                     "evidence": "wsl:/root/evidence/peer_nat.json"},
    }
    with open(os.path.join(args.out_dir, "run.json"), "w", encoding="utf-8") as f:
        json.dump(result, f, indent=2)
    print(json.dumps(result, indent=2))
    return 0 if (rc_win == 0 and rc_peer == 0 and not timed_out) else 1


if __name__ == "__main__":
    sys.exit(main())
