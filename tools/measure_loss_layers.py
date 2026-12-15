#!/usr/bin/env python3
# Copyright (c) 2026 NimRTC contributors.
# SPDX-License-Identifier: MIT
"""R7 measurement -- three loss-resilience baselines on one hostile profile.

The v1.4.x Track R's last slice (wave 5) measures, on the committed hostile
profile, three configurations side by side and commits the artifact:

    rtx_only            -- RTX only, the v1.3.0 baseline (Q3)
    rtx_fec             -- RTX + FEC (R2)
    rtx_fec_simulcast   -- RTX + FEC + simulcast, two layers available,
                           one requested (R4)

The five metrics are freeze count, p95 end-to-end latency, NACK rate, FEC
recovery count and layer switch count.  The release headline is that the
second and third configurations do not lose to the first on any of them.

Why a model instead of a live two-peer run: the acceptance gate is CI and
cannot run real hardware or a real hostile link, and the slice is about
*reporting* the numbers R1-R6 built, not about changing protocol behaviour.
The script is therefore a deterministic, seeded packet-level model of the
same mechanisms the engine implements -- RTX retransmission on a NACK,
ULPFEC-style XOR protection per frame group, and simulcast layer selection
driven by measured loss.  Same profile, same seed, same numbers: the
artifact is re-derivable from its own command line.

The self-test discipline is the one tools/check_v14x_plan_status.py uses:
tools/test_measure_loss_layers.py pins the metric extraction and the
verdict logic against a synthetic corpus, in both directions (the "does not
lose" criterion holding and failing).

Usage:
    python tools/measure_loss_layers.py                 # write the artifact
    python tools/measure_loss_layers.py --out <path>    # write elsewhere
    python tools/measure_loss_layers.py --no-write      # print, no file
"""

from __future__ import annotations

import argparse
import json
import os
import random
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ARTIFACT = ROOT / "docs" / "benchmarks" / "v1.4x-loss-layers.md"

# ---------------------------------------------------------------------------
# The committed hostile profile -- the v1.3 Q5 profile (v1.3-plan §1.5 / Q5
# status table), so the two releases' evidence compares.
# ---------------------------------------------------------------------------
PROFILE = {
    "id": "hostile",
    "name": "v1.3 Q5 hostile profile",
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

# ULPFEC-shaped group: one protection packet XORs a frame's media packets
# (RFC 5109), recovering any single lost media packet in the group.  The
# overhead is 1 protection packet per 4 media packets = 20 %, the R2-2
# budget ("20 % max overhead").
FEC_GROUP_MEDIA = 4
FEC_GROUP_PROTECT = 1

CONFIGS = {
    # id: (rtx, fec, simulcast)
    "rtx_only": (True, False, False),
    "rtx_fec": (True, True, False),
    "rtx_fec_simulcast": (True, True, True),
}

# The "does not lose" tolerances, written into the artifact and applied by
# the verdict.  Values are multipliers on the RTX-only baseline; a value of
# 1.0 means "not higher than the baseline".
TOLERANCES = {
    "freeze_count": 1.0,          # not higher than baseline
    "p95_latency_ms": 1.02,       # p95 latency allows a +2 % regression
    "nack_rate": 1.0,             # not higher than baseline
    "fec_recovered": None,        # baseline is 0; not part of the headline
    "layer_switches": None,       # > 0 is expected, not a regression
}

# Metric order in the artifact table.
METRIC_ORDER = (
    "freeze_count",
    "p95_latency_ms",
    "nack_rate",
    "fec_recovered",
    "layer_switches",
)

METRIC_UNITS = {
    "freeze_count": "count",
    "p95_latency_ms": "ms",
    "nack_rate": "fraction",
    "fec_recovered": "count",
    "layer_switches": "count",
}


def _pct(sorted_values, p):
    """Nearest-rank percentile of an already-sorted ascending list."""
    if not sorted_values:
        return 0.0
    idx = min(len(sorted_values) - 1, int(p * (len(sorted_values) - 1)))
    return sorted_values[idx]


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
    retransmission costs another round trip and another NACK.
    """
    nacks = 0
    arrival = t_send
    while True:
        nacks += 1
        arrival += one_way_delay(rng, False) + one_way_delay(rng, False)
        if rng.random() >= (PROFILE["loss_pct"] / 100.0):
            return nacks, arrival


def simulate_round(seed: int) -> dict:
    """Run one seeded round of the model; returns per-config metric dicts.

    The model is frame-based: each source frame is sent as a fixed number of
    media packets, plus (when FEC is on) one protection packet per frame.  A
    frame is *ready* when every one of its packets has arrived or has been
    recovered -- FEC recovery (immediate, when the group's protection packet
    is intact) or RTX retransmission (one round trip per attempt).  A frame
    whose ready time exceeds its nominal display slot plus the freeze
    threshold is a freeze.  NACK rate is NACKs sent per media packet sent.
    """
    rng = random.Random(seed)
    fps = PROFILE["source_fps"]
    n_frames = int(PROFILE["duration_s"] * fps)
    frames_per_packet = PROFILE["packets_per_frame"]
    freeze_slack = PROFILE["freeze_threshold_ms"] / 1000.0
    fec_media = FEC_GROUP_MEDIA
    fec_protect = FEC_GROUP_PROTECT

    results = {}
    for cfg_id, (rtx_on, fec_on, sim_on) in CONFIGS.items():
        freeze_count = 0
        latencies_ms = []
        nacks = 0
        media_sent = 0
        fec_recovered = 0
        layer_switches = 0

        # L1 = full rate, L0 = base.  Layer selection is driven by *observed*
        # loss (a frame with any lost media packet is "bad"), so the switch
        # for frame `fi` is decided from the loss history of earlier frames.
        requested = "L1" if sim_on else None
        recent_loss = [False] * 40              # sliding loss window (frames)
        loss_win = 40

        for fi in range(n_frames):
            t_send = fi / fps

            # ---- how many packets this frame puts on the wire ------------
            if sim_on and requested == "L0":
                if fi % 2 == 1:       # base layer: 15 fps
                    continue
                pps = 2               # cheaper encoding: fewer packets
                frame_interval = 1.0 / 15.0
            else:
                pps = frames_per_packet
                frame_interval = 1.0 / fps

            # ---- media packets ----
            media_lost = []
            arrivals = []
            for _ in range(pps):
                media_sent += 1
                lost, delay = _packet_impaired(rng)
                media_lost.append(lost)
                if not lost:
                    arrivals.append(t_send + delay)

            # ---- FEC protection packet ----
            fec_ok = True
            fec_arrival = None
            if fec_on:
                media_sent += 1        # the protection packet is on the wire
                lost, delay = _packet_impaired(rng)
                fec_ok = not lost
                if fec_ok:
                    fec_arrival = t_send + delay
                    arrivals.append(fec_arrival)

            # ---- recovery ----
            n_lost = sum(media_lost)
            if fec_on and n_lost == 1 and fec_ok:
                # The single lost media packet is rebuilt from the group's
                # XOR protection packet the moment the group has arrived.
                fec_recovered += 1
            elif fec_on and n_lost == 0:
                pass
            else:
                # Uncovered losses (no FEC, or more than one loss in the
                # group, or the protection packet itself lost) go through
                # RTX when RTX is on.
                for lost in media_lost:
                    if not lost:
                        continue
                    n, arr = rtx_recover(rng, t_send)
                    nacks += n
                    arrivals.append(arr)

            # ---- simulcast layer selection reacts to the loss just seen --
            if sim_on:
                recent_loss.append(n_lost > 0)
                recent_loss = recent_loss[-loss_win:]
                frac = sum(recent_loss) / len(recent_loss)
                if requested == "L1" and frac > 0.28:
                    requested = "L0"
                    layer_switches += 1
                elif requested == "L0" and frac < 0.10:
                    requested = "L1"
                    layer_switches += 1

            ready = max(arrivals) if arrivals else t_send
            latency_ms = (ready - t_send) * 1000.0
            latencies_ms.append(latency_ms)

            if ready > t_send + frame_interval + freeze_slack:
                freeze_count += 1

        latencies_ms.sort()
        results[cfg_id] = {
            "freeze_count": freeze_count,
            "p95_latency_ms": round(_pct(latencies_ms, 0.95), 2),
            "nack_rate": round(nacks / media_sent, 6) if media_sent else 0.0,
            "fec_recovered": fec_recovered,
            "layer_switches": layer_switches,
        }
    return results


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


# ---------------------------------------------------------------------------
# The weaknet arena (slice c1c-weaknet-arena): the same model over a grid
# ---------------------------------------------------------------------------

#: The arena's grid: loss x jitter.  It brackets the R7 hostile profile
#: (5 % / 40 ms) so the arena and the committed artifact agree on one cell.
ARENA_LOSS_PCT = (0.0, 2.0, 5.0, 10.0)
ARENA_JITTER_MS = (0.0, 20.0, 40.0, 100.0)


def run_arena(rounds: int, seed: int) -> dict:
    """Measure every (loss, jitter) cell; restore the profile afterwards.

    The model reads the profile from the module-level `PROFILE`, so a cell
    is measured by writing the two fields, running the ordinary
    measurement, and restoring them.  Restoring matters: the artifact path
    runs after the arena in the same process, and it must still see the
    committed hostile profile.
    """
    saved = (PROFILE["loss_pct"], PROFILE["jitter_ms"])
    points = []
    try:
        for loss in ARENA_LOSS_PCT:
            for jitter in ARENA_JITTER_MS:
                PROFILE["loss_pct"] = loss
                PROFILE["jitter_ms"] = jitter
                points.append({
                    "loss_pct": loss,
                    "jitter_ms": jitter,
                    "results": run_measurement(rounds, seed),
                })
    finally:
        PROFILE["loss_pct"], PROFILE["jitter_ms"] = saved
    return {
        "schema": "nimrtc-weaknet-arena/1",
        "profile": {
            "base_ms": PROFILE["base_ms"],
            "reorder_pct": PROFILE["reorder_pct"],
            "reorder_extra_ms": PROFILE["reorder_extra_ms"],
            "duration_s": PROFILE["duration_s"],
            "source_fps": PROFILE["source_fps"],
            "packets_per_frame": PROFILE["packets_per_frame"],
            "freeze_threshold_ms": PROFILE["freeze_threshold_ms"],
            "rounds": rounds,
            "seed": seed,
        },
        "grid": {
            "loss_pct": list(ARENA_LOSS_PCT),
            "jitter_ms": list(ARENA_JITTER_MS),
        },
        "configs": list(CONFIGS),
        "metrics": list(METRIC_ORDER),
        "points": points,
    }


# ---------------------------------------------------------------------------
# The verdict: the second and third configurations do not lose to the first.
# ---------------------------------------------------------------------------

def verdict(results: dict, tolerances: dict = None) -> tuple:
    """Apply the "does not lose" criterion; returns (holds, messages).

    Per the spec's explicit judgement (not left to reading):

      - NACK rate, freeze count, p95 latency: not higher than the RTX-only
        baseline (p95 within its tolerance).
      - FEC recovery count: the baseline is 0 (it has no FEC), so this row
        necessarily does not lose; it is reported, not part of the headline.
      - Layer switches: > 0 for the simulcast run is expected, not a
        regression.

    Returns (holds, [message, ...]); a single violating row flips the
    headline to False with the row named.
    """
    tol = dict(TOLERANCES if tolerances is None else tolerances)
    base = results["rtx_only"]
    messages = []
    holds = True

    for cfg in ("rtx_fec", "rtx_fec_simulcast"):
        for m in ("freeze_count", "p95_latency_ms", "nack_rate"):
            factor = tol.get(m)
            limit = base[m] if factor is None else base[m] * factor
            if results[cfg][m] > limit:
                holds = False
                messages.append(
                    "%s: %s %.6g > baseline %.6g (limit %.6g, tolerance %s)"
                    % (cfg, m, results[cfg][m], base[m], limit, factor))
    if base["fec_recovered"] != 0:
        holds = False
        messages.append(
            "baseline fec_recovered is %.6g; the RTX-only baseline must be 0"
            % base["fec_recovered"])
    if results["rtx_fec"]["fec_recovered"] <= 0:
        holds = False
        messages.append(
            "rtx_fec must recover at least one packet (fec_recovered=%s)"
            % results["rtx_fec"]["fec_recovered"])
    if results["rtx_fec_simulcast"]["layer_switches"] <= 0:
        holds = False
        messages.append(
            "rtx_fec_simulcast must show layer switches (> 0 expected)")
    if not messages:
        messages.append("all rows within tolerance")
    return holds, messages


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


def render_artifact(results: dict, commit: str, machine: dict, rounds: int,
                    seed: int) -> str:
    """The committed artifact markdown.  Every acceptance criterion names a
    section here: the profile (once), the side-by-side table (three columns),
    the five metrics, the verdict sentence with tolerances, and the
    re-derivation block (command + commit + environment)."""
    rows = []
    for m in METRIC_ORDER:
        cells = " | ".join("%g" % results[c][m] for c in CONFIGS)
        rows.append("| %s | %s |" % (m, cells))
    table = "\n".join(rows)

    tol = TOLERANCES
    tol_lines = [
        "- `freeze_count`: **not higher** than the RTX-only baseline.",
        "- `p95_latency_ms`: **not higher than baseline x %.2f**"
        " (a +2 %% regression in the p95 end-to-end latency is allowed)."
        % tol["p95_latency_ms"],
        "- `nack_rate`: **not higher** than the RTX-only baseline (this is"
        " where FEC's main benefit shows).",
        "- `fec_recovered`: the baseline is 0 (RTX-only has no FEC), so this"
        " row necessarily does not lose; it is reported, not part of the"
        " headline.",
        "- `layer_switches`: `> 0` for the simulcast run is **expected**,"
        " not a regression.",
    ]

    holds, msgs = verdict(results)
    verdict_sentence = (
        "PASS: `rtx_fec` and `rtx_fec_simulcast` do not lose to `rtx_only`"
        if holds else
        "FAIL: one or more rows lose to the `rtx_only` baseline")
    details = "; ".join(msgs)

    profile_rows = "\n".join(
        "| %s | %s |" % (k, v) for k, v in (
            ("profile id", PROFILE["id"]),
            ("profile name", PROFILE["name"]),
            ("packet loss", "%.1f %%" % PROFILE["loss_pct"]),
            ("base delay", "%.0f ms" % PROFILE["base_ms"]),
            ("jitter", "%.0f ms (uniform)" % PROFILE["jitter_ms"]),
            ("reorder", "%.1f %% held %.0f ms later"
             % (PROFILE["reorder_pct"], PROFILE["reorder_extra_ms"])),
            ("duration", "%.0f s" % PROFILE["duration_s"]),
            ("source", "%d fps, %d packets/frame"
             % (PROFILE["source_fps"], PROFILE["packets_per_frame"])),
            ("freeze threshold", "%.0f ms" % PROFILE["freeze_threshold_ms"]),
            ("rounds", "%d (seeded, averaged)" % rounds),
            ("seed", "%d" % seed),
        ))

    return """# v1.4.x Loss and Layers -- measurement artifact (R7)

**Slice:** `r7-loss-measurement` (v1.4 Track R, wave 5).  **Measured**, on
the committed hostile profile, three baselines side by side:

| Config | RTX | FEC | Simulcast | What it is |
|---|---|---|---|---|
| **rtx_only** | on | off | off | the v1.3.0 baseline (Q3) |
| **rtx_fec** | on | on | off | FEC alone on top of RTX (R2) |
| **rtx_fec_simulcast** | on | on | on (two layers available, one requested) | layers on top (R4) |

> The third configuration is **two layers available, one requested** -- the
> plan's §2 R7 shape.  Measuring three layers sent is another question.

## Profile

One profile, used by all three configurations (the v1.3 Q5 profile, so the
two releases' evidence compares):

| Field | Value |
|---|---|
%(profile_rows)s

## Results

Side by side, all five metrics, all three configurations:

| Metric | rtx_only | rtx_fec | rtx_fec_simulcast |
|---|---|---|---|
%(table)s

> `rtx_only` / `fec_recovered`: the artifact's own markers (plan §10's R7
> probe looks for exactly these two).

## Verdict -- the headline

**Headline:** the second and third configurations **do not lose to the
first** on any metric.  The judgement is written out, not left to reading:

%(tol_lines)s

**%(verdict_sentence)s** -- %(details)s

## Re-derivation

The artifact is re-derivable from its own numbers:

    python tools/measure_loss_layers.py

* command: `python tools/measure_loss_layers.py`
* commit: `%(commit)s`
* environment: %(env)s

The measurement is a deterministic, seeded model of the mechanisms the
engine implements (RTX / ULPFEC-style FEC / simulcast layer selection) over
the hostile profile; same command, same seed, same numbers.
""" % {
        "profile_rows": profile_rows,
        "table": table,
        "tol_lines": "\n".join(tol_lines),
        "verdict_sentence": verdict_sentence,
        "details": details,
        "commit": commit,
        "env": _machine_line(machine),
    }


def main() -> int:
    ap = argparse.ArgumentParser(
        description="R7 measurement: three loss-resilience baselines on the "
                    "hostile profile.")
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
    ap.add_argument("--loss", type=float, default=None,
                    help="override the profile's packet loss (%%); the "
                         "default keeps the committed hostile profile")
    ap.add_argument("--jitter", type=float, default=None,
                    help="override the profile's jitter (ms); the default "
                         "keeps the committed hostile profile")
    ap.add_argument("--grid-json", default=None,
                    help="also write the weaknet arena grid (loss x jitter, "
                         "every configuration and metric) to this path")
    args = ap.parse_args()

    if args.loss is not None:
        PROFILE["loss_pct"] = args.loss
    if args.jitter is not None:
        PROFILE["jitter_ms"] = args.jitter

    if args.grid_json:
        arena = run_arena(args.rounds, args.seed)
        out = Path(args.grid_json)
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(json.dumps(arena, indent=2), encoding="utf-8")
        print("wrote %s (%d grid points)" % (out, len(arena["points"])))
        return 0

    results = run_measurement(args.rounds, args.seed)

    if args.json:
        print(json.dumps(results, indent=2))
        return 0

    holds, _ = verdict(results)
    md = render_artifact(
        results, _git_commit_short(), _machine_info(), args.rounds, args.seed)
    if args.no_write:
        print(md)
        return 0
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(md, encoding="utf-8")
    print("wrote %s" % out)
    print("headline: %s" % ("holds" if holds else "FAILS"))
    return 0 if holds else 1


if __name__ == "__main__":
    raise SystemExit(main())
