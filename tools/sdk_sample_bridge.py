#!/usr/bin/env python3
"""TCP NDJSON signalling for one SDK sample per LAN host (Python 3.10+).

The listener accepts one trusted peer. No candidate filtering is performed.
Use --require-relay to reject direct ICE paths; this does not force a relay.
"""
import argparse
import hashlib
import json
import platform
import re
import socket
import subprocess
import threading
import time
from datetime import datetime, timezone
from pathlib import Path


SUMMARY = re.compile(r'\[sdk-sample\] summary (.*)')
COUNTERS = ('au_tx', 'au_rx', 'v_tx', 'v_rx', 'c_rx')


def now():
    return datetime.now(timezone.utc).isoformat()


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--role', choices=['caller', 'callee'], required=True)
    ap.add_argument('--mode', choices=['listen', 'connect'], required=True)
    ap.add_argument('--host', required=True, help='Listen address or remote bridge IPv4 address')
    ap.add_argument('--port', type=int, default=9000)
    ap.add_argument('--exe', required=True)
    ap.add_argument('--bind-address', default='0.0.0.0', help='Local ICE bind address')
    ap.add_argument('--out', required=True, help='New evidence directory')
    ap.add_argument('--timeout', type=float, default=60)
    for name in ('host', 'user', 'pass', 'ca', 'sni'):
        ap.add_argument('--turn-' + name)
    ap.add_argument('--turn-port', type=int, default=5349)
    ap.add_argument('--turn-no-verify', action='store_true')
    ap.add_argument('--require-relay', action='store_true')
    args = ap.parse_args()
    if args.timeout <= 0 or not 0 < args.port < 65536:
        ap.error('timeout must be positive and port must be 1..65535')
    out = Path(args.out).resolve()
    if out.exists():
        ap.error('Evidence directory already exists; use a new --out')
    out.mkdir(parents=True)
    exe = Path(args.exe).resolve()
    evidence = {
        'record': 'nimrtc-sdk-sample-bridge/1', 'start_ts': now(),
        'role': args.role, 'mode': args.mode, 'host': args.host, 'port': args.port,
        'bind_address': args.bind_address, 'host_identity': platform.node(),
        'exe': str(exe), 'require_relay': args.require_relay,
        'turn': {'host': args.turn_host, 'port': args.turn_port,
                 'sni': args.turn_sni, 'verify_peer': not args.turn_no_verify},
        'success': False, 'timed_out': False, 'process_exit_code': None,
        'summary': {}, 'errors': [],
        'note': 'Per-host evidence only; physical-host identity and TLS-only relay logs must be verified separately.',
    }
    conn = server = proc = None
    streams = []
    threads = []
    errors = evidence['errors']
    closing = threading.Event()

    def forward(src, dst, log):
        try:
            while line := src.readline():
                log.write(line)
                log.flush()
                dst.write(line)
                dst.flush()
        except (OSError, ValueError) as exc:
            if not closing.is_set() and proc.poll() is None:
                errors.append('signalling: ' + str(exc))

    def drain(src, log):
        for line in src:
            log.write(line)
            log.flush()

    try:
        evidence['exe_sha256'] = hashlib.sha256(exe.read_bytes()).hexdigest()
        if args.mode == 'listen':
            server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            server.bind((args.host, args.port))
            server.listen(1)
            server.settimeout(args.timeout)
            conn, _ = server.accept()
        else:
            deadline = time.monotonic() + args.timeout
            while conn is None:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError('Timed out connecting to signalling peer')
                try:
                    conn = socket.create_connection((args.host, args.port), timeout=min(2, remaining))
                except OSError:
                    time.sleep(min(0.2, max(0, deadline - time.monotonic())))
        conn.settimeout(None)
        evidence['local_address'] = conn.getsockname()
        evidence['peer_address'] = conn.getpeername()
        cmd = [str(exe), '--role', args.role, '--bind-address', args.bind_address]
        for name in ('host', 'port', 'user', 'pass', 'ca', 'sni'):
            value = getattr(args, 'turn_' + name)
            if value is not None:
                if name == 'ca':
                    value = str(Path(value).resolve())
                cmd += ['--turn-' + name, str(value)]
        if args.turn_no_verify:
            cmd.append('--turn-no-verify')
        proc = subprocess.Popen(cmd, cwd=exe.parent, stdin=subprocess.PIPE,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        reader, writer = conn.makefile('rb'), conn.makefile('wb')
        stdout_log = (out / 'child.stdout.log').open('wb')
        incoming_log = (out / 'peer.stdout.log').open('wb')
        stderr_log = (out / 'child.stderr.log').open('wb')
        streams += [reader, writer, stdout_log, incoming_log, stderr_log]
        for target, arguments in (
            (forward, (proc.stdout, writer, stdout_log)),
            (forward, (reader, proc.stdin, incoming_log)),
            (drain, (proc.stderr, stderr_log)),
        ):
            thread = threading.Thread(target=target, args=arguments, daemon=True)
            thread.start()
            threads.append(thread)
        try:
            evidence['process_exit_code'] = proc.wait(timeout=args.timeout)
        except subprocess.TimeoutExpired:
            evidence['timed_out'] = True
            errors.append('Sample exceeded timeout')
            proc.kill()
            evidence['process_exit_code'] = proc.wait()
    except Exception as exc:
        errors.append(type(exc).__name__ + ': ' + str(exc))
        if isinstance(exc, TimeoutError):
            evidence['timed_out'] = True
    finally:
        closing.set()
        if proc is not None and proc.poll() is None:
            proc.kill()
            evidence['process_exit_code'] = proc.wait()
        # Drain child stdout/stderr before unblocking the socket reader. Closing
        # a makefile while another thread reads it can deadlock on its lock.
        for index in (0, 2):
            if len(threads) > index:
                threads[index].join(timeout=3)
        if conn is not None:
            try:
                conn.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
        for thread in threads:
            thread.join(timeout=3)
        if proc is not None:
            streams += [proc.stdin, proc.stdout, proc.stderr]
        for stream in streams:
            try:
                stream.close()
            except OSError:
                # Windows pipes can report EINVAL when the child already closed.
                pass
        for sock in (conn, server):
            if sock is not None:
                sock.close()
        stderr = out / 'child.stderr.log'
        if stderr.exists():
            for line in stderr.read_text(encoding='utf-8', errors='replace').splitlines():
                match = SUMMARY.search(line)
                if match:
                    evidence['summary'] = {k: int(v) for k, v in
                                           re.findall(r'(\w+)=(-?\d+)', match.group(1))}
        summary = evidence['summary']
        evidence['success'] = (not errors and not evidence['timed_out']
                               and evidence['process_exit_code'] == 0
                               and summary.get('rc') == 0
                               and all(summary.get(k, 0) > 0 for k in COUNTERS)
                               and (not args.require_relay or summary.get('relayed') == 1))
        evidence['end_ts'] = now()
        (out / 'evidence.json').write_text(json.dumps(evidence, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(evidence, indent=2))
    return 0 if evidence['success'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
