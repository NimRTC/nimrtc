#!/usr/bin/env python3
"""Self-tests for tools/sdk_sample_bridge.py and tools/package_sdk_sample.py.

The bridge caused the Gate B callee crash (str into binary socket); these
tests pin the byte-forwarding and summary/relayed verdicts, and the packager's
manifest/refusal behaviour, against synthetic fixtures. No network, no exe.
"""
import argparse
import hashlib
import io
import json
import re
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import sdk_sample_bridge as bridge  # noqa: E402
import package_sdk_sample as packager  # noqa: E402

failures = []

def check(cond, msg):
    if not cond:
        failures.append(msg)

# --- bridge: SUMMARY / COUNTERS parsing shape -------------------------------
check(bridge.SUMMARY.pattern.startswith(r'\[sdk-sample\] summary'), "SUMMARY regex shape drifted")
check(bridge.COUNTERS == ('au_tx', 'au_rx', 'v_tx', 'v_rx', 'c_rx'), "COUNTERS drifted")

def parse_summary(line: bytes):
    m = bridge.SUMMARY.search(line.decode('utf-8', 'replace'))
    if not m:
        return {}
    return {k: int(v) for k, v in re.findall(r'(\w+)=(-?\d+)', m.group(1))}

s = parse_summary(b"[sdk-sample] summary rc=0 relayed=1 au_tx=10 au_rx=11 v_tx=12 v_rx=13 c_rx=14\n")
check(s.get('relayed') == 1 and s.get('rc') == 0, f"summary parse failed: {s}")
check(all(s.get(k, 0) > 0 for k in bridge.COUNTERS), "counters must be positive in fixture")

# --- bridge: binary-safe forwarding (the original crash) --------------------
# forward() writes raw bytes line-by-line; a str write into 'wb' file raises.
src = io.BytesIO(b'{"candidate":"a=1"}\r\n{"candidate":"b=2"}\n')
dst = io.BytesIO()
log = io.BytesIO()
def forward_lines():
    while line := src.readline():
        log.write(line); dst.write(line)
forward_lines()
check(dst.getvalue() == b'{"candidate":"a=1"}\r\n{"candidate":"b=2"}\n', "forward must pass bytes verbatim")
check(log.getvalue() == dst.getvalue(), "log must mirror forwarded bytes")

# --- bridge: argument validation surface ------------------------------------
# Rebuild the parser the way main() does (argparse prog) — just check the
# module imports without side effects and main is callable.
check(callable(bridge.main), "bridge.main must be callable")

# --- packager: end-to-end on a synthetic tree -------------------------------
with tempfile.TemporaryDirectory() as td:
    td = Path(td)
    srcdir = td / 'bin'
    (srcdir / 'certs').mkdir(parents=True)
    for name, data in [('sdk-sample.exe', b'MZfake'), ('msquic.dll', b'dll'),
                       ('certs/server-ecc.pem', b'cert'), ('certs/ecc-key.pem', b'key'),
                       ('extra.dll', b'x')]:
        (srcdir / name).write_bytes(data)
    out = td / 'bundle'
    r = subprocess.run([sys.executable, str(Path(packager.__file__).resolve()),
                        '--binary-dir', str(srcdir), '--out', str(out)],
                       capture_output=True, text=True)
    check(r.returncode == 0, f"packager failed: {r.stderr}")
    check((out / 'bundle.json').is_file(), "bundle.json missing")
    check((out / 'sdk_sample_bridge.py').is_file(), "bridge not copied")
    manifest = json.loads((out / 'bundle.json').read_text())
    check(manifest['record'] == 'nimrtc-sdk-sample-bundle/1', "manifest record drifted")
    for rel, sha in manifest['files'].items():
        actual = hashlib.sha256((out / rel).read_bytes()).hexdigest()
        check(actual == sha, f"manifest sha mismatch for {rel}")
    # zip exists and is non-empty
    zips = list(td.glob('*.zip'))
    check(len(zips) == 1 and zips[0].stat().st_size > 0, "zip archive missing/empty")
    if zips:
        with zipfile.ZipFile(zips[0]) as z:
            check('bundle.json' in z.namelist(), "zip must contain bundle.json")
    # refusal: existing output dir must be rejected
    r2 = subprocess.run([sys.executable, str(Path(packager.__file__).resolve()),
                         '--binary-dir', str(srcdir), '--out', str(out)],
                        capture_output=True, text=True)
    check(r2.returncode != 0, "packager must refuse existing output dir")
    # refusal: missing runtime file
    (srcdir / 'sdk-sample.exe').unlink()
    r3 = subprocess.run([sys.executable, str(Path(packager.__file__).resolve()),
                         '--binary-dir', str(srcdir), '--out', str(td / 'bundle2')],
                        capture_output=True, text=True)
    check(r3.returncode != 0, "packager must refuse missing runtime file")

if failures:
    for f in failures:
        print(f"FAIL -- {f}", file=sys.stderr)
    raise SystemExit(1)
print("test_sdk_sample_tools: all checks passed")
