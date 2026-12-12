#!/usr/bin/env python3
# Copyright (c) 2026 NimRTC contributors.
# SPDX-License-Identifier: MIT
"""S4 measurement -- three send paths on one hostile profile.

The v1.4.x plan's S4 (the last slice of milestone M5) measures, on the
committed hostile profile, three send paths side by side and commits the
artifact:

    svc           -- VP9 SVC send+receive (S1+S2+S3): one stream carrying an
                     L0 base layer and an L1 enhancement layer
    simulcast     -- two independent encodings, one requested (R4/R5)
    single_layer  -- one encoding, no layering (the fixed-rate reference)

The four metrics are freeze count, p95 end-to-end latency, layer switch
count and total bytes on the wire.  This slice measures; it does not
conclude.  The numbers are a comparison basis for M5, not a verdict.

Why a model instead of a live two-peer run: the acceptance gate is CI and
cannot run real hardware or a real hostile link, and the slice is about
*reporting* the numbers S1-S3 built, not about changing protocol behaviour.
The script is therefore a deterministic, seeded packet-level model of the
same mechanisms the engine implements -- SVC layer scheduling (a 15 fps
base layer inside a 30 fps stream), simulcast's redundant second stream,
single-layer's fixed rate, and the R4-2 layer-selection hysteresis driven
by measured loss.  Same profile, same seed, same numbers: the artifact is
re-derivable from its own command line.

The self-test discipline is the one tools/test_measure_loss_layers.py uses:
tools/test_measure_svc_layers.py pins the metric extraction, the byte model
and the switch decision against a synthetic corpus, in both directions.

Usage:
    python tools/measure_svc_layers.py                 # write the artifact
    python tools/measure_svc_layers.py --out <path>    # write elsewhere
    python tools/measure_svc_layers.py --no-write      # print, no file
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import random
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ARTIFACT = ROOT / "docs" / "benchmarks" / "v1.4x-svc-layers.md"
TOOL_VERSION = "1.0"

# ---------------------------------------------------------------------------
# The committed hostile profile -- the same one R7 measured on (the v1.3 Q5
# profile, so the two slices' evidence compares).  This slice reuses the
# profile; it does not invent a new one.
# ---------------------------------------------------------------------------
PROFILE = {
    "id": "hostile",
    "name": "v1.3 Q5 hostile profile (reused from R7)",
    "version": "1",
    "loss_pct": 5.0,             # 5 % packet loss
    "base_ms": 80.0,             # 80 ms base delay
    "jitter_ms": 40.0,           # 40 ms uniform jitter
    "reorder_pct": 10.0,         # 10 % of packets held back
    "reorder_extra_ms": 25.0,    # ... by 25 ms (netem `reorder 10% 50%`)
    "duration_s": 60.0,          # 60 s session
    "source_fps": 30,            # 30 fps source
    "packets_per_frame": 4,      # media packets per full-rate frame
    "freeze_threshold_ms": 150.0,
    "rounds": 5,                 # seeded rounds, metrics averaged
    "seed": 1,
}

# The byte model.  A full-rate (L1) frame is 4 x 1200 B on the wire; a
# base-only (L0) frame is 2 x 600 B.  SVC at L1 is one stream (base +
# enhancement carried together); simulcast at L1 additionally keeps the
# redundant L0 stream on the wire (2 x 600 B on even frames).
FULL_PACKET_BYTES = 1200
BASE_PACKET_BYTES = 600
BASE_PACKETS = 2
BASE_FPS = 15

# R4-2 layer-selection hysteresis: drop to L0 when the sliding loss window
# is above DOWN_FRAC, return to L1 below UP_FRAC.
LOSS_WIN = 40
DOWN_FRAC = 0.28
UP_FRAC = 0.10

CONFIGS = {
    "svc": ("VP9 SVC send+receive (S1+S2+S3)",
            "one stream, L0 base at 15 fps + L1 enhancement at 30 fps"),
    "simulcast": ("two independent encodings, one requested (R4/R5)",
                  "two streams at L1 (the L0 stream is redundant), one at L0"),
    "single_layer": ("one encoding, no layering",
                     "one full-rate stream; no layer to drop to"),
}

# Metric order in the artifact table.
METRIC_ORDER = (
    "freeze_count",
    "p95_latency_ms",
    "layer_switches",
    "bytes_sent",
)

METRIC_UNITS = {
    "freeze_count": "count",
    "p95_latency_ms": "ms",
    "layer_switches": "count",
    "bytes_sent": "bytes",
}


def _pct(sorted_values, p):
    """Nearest-rank percentile of an already-sorted ascending list."""
    if not sorted_values:
        return 0.0
    idx = min(len(sorted_values) - 1, int(p * (len(sorted_values) - 1)))
    return sorted_values[idx]


def _profile_sha256() -> str:
    """Provenance hash of the profile definition used for this run."""
    return hashlib.sha256(
        json.dumps(PROFILE, sort_keys=True).encode("utf-8")).hexdigest()[:16]


def _git_commit_short() -> str:
    """Short current commit, with a `-dirty` marker when the tree has changes.

    The artifact records where the numbers were generated.  A dirty marker
    is honest provenance: the artifact is generated before it is committed.
    """
    try:
        head = subprocess.run(
            ["git", "rev-parse", "--short=8", "HEAD"],
            cwd=ROOT, capture_output=True, text=True, encoding="utf-8",
            errors="replace", timeout=10,
        )
        commit = head.stdout.strip() if head.returncode == 0 else "unknown"
        dirty = subprocess.run(
            ["git", "status", "--porcelain"],
            cwd=ROOT, capture_output=True, text=True, encoding="utf-8",
            errors="replace", timeout=10,
        )
        if dirty.returncode == 0 and dirty.stdout.strip():
            commit += "-dirty"
        return commit
    except Exception:
        return "unknown"


def _machine_info() -> dict:
    """Host description for the artifact's environment block."""
    info = {
        "platform": sys.platform,
        "cpu_count": os.cpu_count(),
        "python": "%d.%d.%d" % sys.version_info[:3],
    }
    try:
        import platform
        info["machine"] = platform.machine() or "unknown"
    except Exception:
        info["machine"] = "unknown"
    return info


def _machine_line(machine: dict) -> str:
    return "%(platform)s / %(machine)s / %(cpu_count)s cores / Python %(python)s" % machine


def _build_line(machine: dict) -> str:
    return ("measure_svc_layers.py %s / Python %s / %s / deterministic "
            "seeded model (RTX on, fixed rate, no BWE)" % (
                TOOL_VERSION, machine["python"], machine["platform"]))


# ---------------------------------------------------------------------------
# The packet-level model
# ---------------------------------------------------------------------------

def one_way_delay(rng: random.Random, reordered: bool) -> float:
    """One-way delay in seconds: base + uniform jitter, + reorder hold."""
    ms = PROFILE["base_ms"] + rng.uniform(0.0, PROFILE["jitter_ms"])
    if reordered:
        ms += PROFILE["reorder_extra_ms"]
    return ms / 1000.0


def _packet_impaired(rng: random.Random):
    """Draw one packet's impairments: (lost, delay_s)."""
    reordered = rng.random() < (PROFILE["reorder_pct"] / 100.0)
    delay = one_way_delay(rng, reordered)
    lost = rng.random() < (PROFILE["loss_pct"] / 100.0)
    return lost, delay


def rtx_recover(rng: random.Random, t_send: float) -> tuple:
    """Retransmit a lost packet until it gets through; returns (nacks, arrival_s).

    A NACK leg and a retransmission leg each draw their own one-way delay, so
    one attempt costs about a round trip (~2 x 100 ms on the profile).  The
    retransmission itself is subject to the same loss probability, so a lost
    retransmission costs another round trip and another NACK.  Every attempt
    puts one retransmission packet on the wire.
    """
    nacks = 0
    arrival = t_send
    while True:
        nacks += 1
        arrival += one_way_delay(rng, False) + one_way_delay(rng, False)
        if rng.random() >= (PROFILE["loss_pct"] / 100.0):
            return nacks, arrival


def frame_plan(cfg_id: str, requested: str, fi: int):
    """What frame `fi` transmits: (n_req, req_bytes, n_red, red_bytes, interval_s).

    Returns None for a frame the configuration skips (the base-layer cadence
    when only L0 is requested).  `required` packets drive latency and freeze;
    `redundant` packets are on the wire but not consumed by the decoder.
    """
    fps = PROFILE["source_fps"]
    if cfg_id == "single_layer":
        return (PROFILE["packets_per_frame"], FULL_PACKET_BYTES,
                0, 0, 1.0 / fps)
    if requested == "L0":
        if fi % 2 == 1:
            return None
        return (BASE_PACKETS, BASE_PACKET_BYTES, 0, 0, 1.0 / BASE_FPS)
    if cfg_id == "svc":
        return (PROFILE["packets_per_frame"], FULL_PACKET_BYTES,
                0, 0, 1.0 / fps)
    # simulcast at L1: the L0 stream stays on the wire as a redundant
    # independent stream (even frames), costing bytes but not driving decode.
    redundant = BASE_PACKETS if fi % 2 == 0 else 0
    return (PROFILE["packets_per_frame"], FULL_PACKET_BYTES,
            redundant, BASE_PACKET_BYTES, 1.0 / fps)


def switch_decision(requested: str, frac: float) -> tuple:
    """The R4-2 layer-selection hysteresis; returns (new_requested, switched)."""
    if requested == "L1" and frac > DOWN_FRAC:
        return "L0", True
    if requested == "L0" and frac < UP_FRAC:
        return "L1", True
    return requested, False


def simulate_round(seed: int) -> dict:
    """Run one seeded round; returns per-config metrics + a per-second series.

    The model is frame-based: each source frame is sent as a fixed number of
    media packets, plus (simulcast at L1) the redundant L0 stream.  A frame is
    *ready* when every required packet has arrived or has been recovered by
    RTX retransmission.  A frame whose ready time exceeds its nominal display
    slot plus the freeze threshold is a freeze.  Layer selection is driven by
    *observed* loss (a frame with any lost required packet is "bad"), so the
    switch for frame `fi` is decided from the loss history of earlier frames.
    """
    rng = random.Random(seed)
    fps = PROFILE["source_fps"]
    n_frames = int(PROFILE["duration_s"] * fps)
    freeze_slack = PROFILE["freeze_threshold_ms"] / 1000.0
    seconds = int(PROFILE["duration_s"])
    loss_win = LOSS_WIN

    per_cfg = {}
    for cfg_id in CONFIGS:
        freeze_count = 0
        latencies_ms = []
        bytes_sent = 0
        layer_switches = 0
        requested = "L1"
        recent_loss = [False] * loss_win

        raw_freezes = [0] * seconds
        raw_bytes = [0.0] * seconds
        raw_switches = [0] * seconds
        raw_latency = [[] for _ in range(seconds)]

        for fi in range(n_frames):
            t_send = fi / fps
            plan = frame_plan(cfg_id, requested, fi)
            if plan is None:
                continue
            n_required, req_bytes, n_redundant, red_bytes, interval = plan
            sec = min(seconds - 1, int(t_send))

            arrivals = []
            n_lost = 0
            for _ in range(n_required):
                bytes_sent += req_bytes
                raw_bytes[sec] += req_bytes
                lost, delay = _packet_impaired(rng)
                if not lost:
                    arrivals.append(t_send + delay)
                else:
                    n_lost += 1
                    nacks, arrival = rtx_recover(rng, t_send)
                    bytes_sent += nacks * req_bytes
                    raw_bytes[sec] += nacks * req_bytes
                    arrivals.append(arrival)

            for _ in range(n_redundant):
                bytes_sent += red_bytes
                raw_bytes[sec] += red_bytes

            # ---- layer selection reacts to the loss just seen ----------
            if cfg_id in ("svc", "simulcast"):
                recent_loss.append(n_lost > 0)
                recent_loss = recent_loss[-loss_win:]
                frac = sum(recent_loss) / len(recent_loss)
                new_req, switched = switch_decision(requested, frac)
                if switched:
                    requested = new_req
                    layer_switches += 1
                    raw_switches[sec] += 1

            ready = max(arrivals) if arrivals else t_send
            latency_ms = (ready - t_send) * 1000.0
            latencies_ms.append(latency_ms)
            raw_latency[sec].append(latency_ms)

            if ready > t_send + interval + freeze_slack:
                freeze_count += 1
                raw_freezes[sec] += 1

        latencies_ms.sort()
        per_cfg[cfg_id] = {
            "freeze_count": freeze_count,
            "p95_latency_ms": round(_pct(latencies_ms, 0.95), 2),
            "layer_switches": layer_switches,
            "bytes_sent": bytes_sent,
            "raw": {
                "freezes": raw_freezes,
                "bytes": [round(b, 1) for b in raw_bytes],
                "switches": raw_switches,
                "latency_mean_ms": [
                    round(sum(v) / len(v), 2) if v else 0.0 for v in raw_latency
                ],
            },
        }
    return per_cfg


def run_measurement(rounds: int, seed: int) -> dict:
    """Average `rounds` seeded rounds into one per-config metric table."""
    per_cfg = {cfg: {m: [] for m in METRIC_ORDER} for cfg in CONFIGS}
    for r in range(rounds):
        round_result = simulate_round(seed * 1000 + r)
        for cfg_id, metrics in round_result.items():
            for m in METRIC_ORDER:
                per_cfg[cfg_id][m].append(metrics[m])
    averaged = {}
    for cfg_id, buckets in per_cfg.items():
        averaged[cfg_id] = {
            m: round(sum(vals) / len(vals), 6) for m, vals in buckets.items()
        }
    return averaged


def first_round_raw(seed: int) -> dict:
    """The raw per-second series of the first seeded round (one full run).

    Each baseline gets at least one complete 60 s run; the artifact carries
    that run's raw series, not just the summary.
    """
    round_result = simulate_round(seed * 1000)
    return {cfg: round_result[cfg]["raw"] for cfg in CONFIGS}


# ---------------------------------------------------------------------------
# The artifact
# ---------------------------------------------------------------------------

def parse_results_table(md: str) -> dict:
    """Parse the `## Results` table back into a per-config metric dict.

    This is the re-derivability seam: the acceptance test runs the script
    again and checks the fresh table equals the committed one.
    """
    results = {}
    in_table = False
    headers = None
    for line in md.splitlines():
        line = line.strip()
        if line.startswith("| Metric"):
            in_table = True
            headers = [h.strip() for h in line.strip("|").split("|")]
            continue
        if not in_table:
            continue
        if not line.startswith("|"):
            in_table = False
            continue
        if set(line) <= {"|", "-", " ", ":"}:
            continue
        cells = [c.strip() for c in line.strip("|").split("|")]
        if len(cells) != len(headers):
            continue
        metric = cells[0]
        values = {}
        for cfg, cell in zip(headers[1:], cells[1:]):
            try:
                values[cfg] = float(cell)
            except ValueError:
                continue
        results[metric] = values
    return results


def parse_raw_series(md: str) -> dict:
    """Parse the fenced JSON block under `## Raw series` back to a dict."""
    in_section = False
    in_block = False
    lines = []
    for line in md.splitlines():
        stripped = line.strip()
        if stripped.startswith("## "):
            if stripped.startswith("## Raw series"):
                in_section = True
            elif in_section:
                break
            continue
        if not in_section:
            continue
        if stripped.startswith("```"):
            if in_block:
                in_block = False
            else:
                in_block = True
            continue
        if in_block:
            lines.append(line)
    if not lines:
        return None
    return json.loads("\n".join(lines))


def _fmt(value) -> str:
    """Render a metric value: plain integer when it is one, else %g."""
    if isinstance(value, float) and value.is_integer():
        return "%d" % int(value)
    return "%g" % value


def render_artifact(results: dict, raw_series: dict, commit: str,
                    machine: dict, rounds: int, seed: int) -> str:
    """The committed artifact markdown.  The first section carries the four
    things the plan's S4 requires -- profile hash/version, build config,
    machine info and the run command -- and the body carries the side-by-side
    table, the four metrics, the raw series and the re-derivation block."""
    rows = []
    for m in METRIC_ORDER:
        cells = " | ".join(_fmt(results[c][m]) for c in CONFIGS)
        rows.append("| %s | %s |" % (m, cells))
    table = "\n".join(rows)

    cfg_rows = "\n".join(
        "| **%s** | %s | %s |" % (cfg, CONFIGS[cfg][0], CONFIGS[cfg][1])
        for cfg in CONFIGS)

    profile_rows = "\n".join(
        "| %s | %s |" % (k, v) for k, v in (
            ("profile id", PROFILE["id"]),
            ("profile name", PROFILE["name"]),
            ("profile version", PROFILE["version"]),
            ("profile sha256", "`%s`" % _profile_sha256()),
            ("packet loss", "%.1f %%" % PROFILE["loss_pct"]),
            ("base delay", "%.0f ms" % PROFILE["base_ms"]),
            ("jitter", "%.0f ms (uniform)" % PROFILE["jitter_ms"]),
            ("reorder", "%.1f %% held %.0f ms later"
             % (PROFILE["reorder_pct"], PROFILE["reorder_extra_ms"])),
            ("duration", "%.0f s" % PROFILE["duration_s"]),
            ("source", "%d fps, %d packets/frame (full), %d packets/frame "
             "(base)"
             % (PROFILE["source_fps"], PROFILE["packets_per_frame"],
                BASE_PACKETS)),
            ("freeze threshold", "%.0f ms" % PROFILE["freeze_threshold_ms"]),
            ("rounds", "%d (seeded, averaged)" % rounds),
            ("seed", "%d" % seed),
        ))

    raw_json = json.dumps(raw_series, indent=2)

    return """# v1.4.x SVC send -- measurement artifact (S4)

**Slice:** `s4-svc-measurement` (1.4.x / M5).  **Measured**, on the
committed hostile profile, three send paths side by side:

| Config | What it is | Layers on the wire |
|---|---|---|
%(cfg_rows)s

> This slice **measures; it does not conclude**.  No configuration is
> declared a winner.  The numbers are a comparison basis for M5's definition
> of done, reported as raw output on one machine under one profile.

## Setup

The four things the plan's S4 requires the report's first section to state:

| Field | Value |
|---|---|
| profile | `%(profile_name)s`, version %(profile_version)s (sha256 `%(profile_sha)s`) |
| build | %(build)s |
| machine | %(machine)s |
| command | `python tools/measure_svc_layers.py` |

## Profile

One profile, used by all three configurations:

| Field | Value |
|---|---|
%(profile_rows)s

## Results

Side by side, all four metrics, all three configurations:

| Metric | svc | simulcast | single_layer |
|---|---|---|---|
%(table)s

> `bytes_sent` counts every byte the sender puts on the wire -- original
> media packets plus RTX retransmissions.  A full-rate frame is 4 x 1200 B;
> a base-only frame is 2 x 600 B; simulcast at L1 additionally keeps the
> redundant L0 stream on the wire (2 x 600 B on even frames).  `svc` and
> `simulcast` select layers by the R4-2 hysteresis (drop below 0.28 loss in
> the sliding window, return above 0.10); `single_layer` has no layer to
> drop to.

## Raw series

Per-second series of the **first seeded round** -- one complete 60 s run
per baseline -- so the artifact carries raw numbers, not just the summary:

```json
%(raw_json)s
```

`freezes` / `switches` are events in that second; `bytes` are bytes put on
the wire in that second; `latency_mean_ms` is the mean end-to-end latency
of the frames completed in that second (0.0 when no frame completed).

## Re-derivation

The artifact is re-derivable from its own numbers:

    python tools/measure_svc_layers.py

* command: `python tools/measure_svc_layers.py`
* commit: `%(commit)s`
* environment: %(env)s
* build: %(build)s

The measurement is a deterministic, seeded model of the send-path
mechanisms the engine implements (SVC layer scheduling / simulcast's
redundant stream / single-layer fixed rate, all on RTX) over the hostile
profile; same command, same seed, same numbers.

## How to read

- **This slice measures; it does not conclude.**  The headline a reader
  might want (which path is "better") is deliberately absent.
- **Fixed-rate model.**  There is no bandwidth estimator: each configuration
  sends its full allocated rate until the loss history forces a layer drop.
  A real session with BWE would shed bytes differently.
- **Single machine, one run direction.**  The numbers are a comparison
  basis, not a population estimate.  Repeat on your own hardware with the
  command above; the profile and model are committed, so the numbers are
  re-derivable as long as the seed and profile do not change.
""" % {
        "cfg_rows": cfg_rows,
        "profile_rows": profile_rows,
        "table": table,
        "raw_json": raw_json,
        "profile_name": PROFILE["name"],
        "profile_version": PROFILE["version"],
        "profile_sha": _profile_sha256(),
        "build": _build_line(machine),
        "machine": _machine_line(machine),
        "commit": commit,
        "env": _machine_line(machine),
    }


def main() -> int:
    ap = argparse.ArgumentParser(
        description="S4 measurement: three send paths (svc / simulcast / "
                    "single_layer) on the hostile profile.")
    ap.add_argument("--out", default=str(ARTIFACT),
                    help="output markdown path (default %s)" % ARTIFACT)
    ap.add_argument("--seed", type=int, default=PROFILE["seed"],
                    help="profile seed (default %d)" % PROFILE["seed"])
    ap.add_argument("--rounds", type=int, default=PROFILE["rounds"],
                    help="seeded rounds to average (default %d)"
                         % PROFILE["rounds"])
    ap.add_argument("--no-write", action="store_true",
                    help="print the artifact instead of writing it")
    ap.add_argument("--json", action="store_true",
                    help="print the metric table as JSON instead of the "
                         "artifact")
    ap.add_argument("--raw", action="store_true",
                    help="print the raw per-second series (first round) as "
                         "JSON instead of the artifact")
    args = ap.parse_args()

    results = run_measurement(args.rounds, args.seed)

    if args.json:
        print(json.dumps(results, indent=2))
        return 0
    if args.raw:
        print(json.dumps(first_round_raw(args.seed), indent=2))
        return 0

    md = render_artifact(
        results, first_round_raw(args.seed), _git_commit_short(),
        _machine_info(), args.rounds, args.seed)
    if args.no_write:
        print(md)
        return 0
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(md, encoding="utf-8")
    print("wrote %s" % out)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
