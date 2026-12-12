#!/usr/bin/env python3
# Copyright (c) 2026 NimRTC contributors.
# SPDX-License-Identifier: MIT
"""Self-test for tools/measure_svc_layers.py (S4).

Same discipline as `tools/test_measure_loss_layers.py` (and
`tools/check_v14x_plan_status.py --self-test`): the extraction and the
model's decision machinery are pinned against a *synthetic* corpus, not the
real artifact.  This slice measures rather than judges, so there is no
verdict to confirm -- what the self-test pins instead is that the four
metrics are extracted whole, the byte model is the committed one, the
layer-selection hysteresis gives the right answer in **both directions**
(drop to L0 and return to L1), and the model reproduces itself.

Usage:
    python tools/test_measure_svc_layers.py
"""

from __future__ import annotations

import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import measure_svc_layers as m  # noqa: E402


def check(condition: bool, message: str, failures: list) -> None:
    if not condition:
        failures.append(message)


def main() -> int:
    failures: list = []

    # ------------------------------------------------------------------
    # Metric extraction from the artifact's results table.
    # ------------------------------------------------------------------

    synthetic_md = """# synthetic

## Results

| Metric | svc | simulcast | single_layer |
|---|---|---|---|
| freeze_count | 208.2 | 219.6 | 277.6 |
| p95_latency_ms | 212.228 | 211.012 | 214.152 |
| layer_switches | 10.0 | 8.0 | 0.0 |
| bytes_sent | 6777360.0 | 7992840.0 | 9101280.0 |
"""
    parsed = m.parse_results_table(synthetic_md)
    check(parsed["freeze_count"] == {
        "svc": 208.2, "simulcast": 219.6, "single_layer": 277.6},
        "the extraction must read freeze_count with all three columns; "
        "got %s" % parsed.get("freeze_count"), failures)
    check(parsed["bytes_sent"]["single_layer"] == 9101280.0,
          "the extraction must read bytes_sent as a float; got %s"
          % parsed.get("bytes_sent"), failures)
    check(set(parsed) == set(m.METRIC_ORDER),
          "the extraction must recover all four metrics; got %s"
          % sorted(parsed), failures)
    for metric, cols in parsed.items():
        check(set(cols) == set(m.CONFIGS),
              "%s must carry exactly the three configurations; got %s"
              % (metric, sorted(cols)), failures)

    # ------------------------------------------------------------------
    # Raw-series extraction from the artifact's fenced JSON block.
    # ------------------------------------------------------------------

    synthetic_raw = {
        "svc": {"freezes": [0] * 60, "bytes": [1.0] * 60,
                "switches": [0] * 60, "latency_mean_ms": [0.0] * 60},
        "simulcast": {"freezes": [0] * 60, "bytes": [2.0] * 60,
                      "switches": [0] * 60, "latency_mean_ms": [0.0] * 60},
        "single_layer": {"freezes": [0] * 60, "bytes": [3.0] * 60,
                         "switches": [0] * 60, "latency_mean_ms": [0.0] * 60},
    }
    raw_md = ("# synthetic\n\n## Raw series\n\nPer-second series:\n\n"
              "```json\n%s\n```\n" % json.dumps(synthetic_raw, indent=2))
    check(m.parse_raw_series(raw_md) == synthetic_raw,
          "the extraction must parse the fenced JSON raw series back "
          "whole; got %s" % m.parse_raw_series(raw_md), failures)
    check(m.parse_raw_series("no raw series here") is None,
          "a document without a Raw series block must extract to None",
          failures)

    # ------------------------------------------------------------------
    # The byte model -- the committed frame costs.
    # ------------------------------------------------------------------

    # single_layer: every frame is a full-rate frame.
    plan = m.frame_plan("single_layer", "L1", 0)
    check(plan == (4, 1200, 0, 0, 1.0 / 30),
          "single_layer must send 4 x 1200 B at 30 fps; got %s" % (plan,),
          failures)
    plan = m.frame_plan("single_layer", "L0", 2)
    check(plan == (4, 1200, 0, 0, 1.0 / 30),
          "single_layer must ignore the requested layer (it has no layer "
          "to drop to); got %s" % (plan,), failures)

    # svc at L1: one stream, full-rate frames.
    plan = m.frame_plan("svc", "L1", 0)
    check(plan == (4, 1200, 0, 0, 1.0 / 30),
          "svc at L1 must send 4 x 1200 B; got %s" % (plan,), failures)
    # svc at L0: the base layer only -- 2 x 600 B on even frames.
    plan = m.frame_plan("svc", "L0", 0)
    check(plan == (2, 600, 0, 0, 1.0 / 15),
          "svc at L0 must send 2 x 600 B at 15 fps; got %s" % (plan,),
          failures)
    check(m.frame_plan("svc", "L0", 1) is None,
          "svc at L0 must skip the odd frames (the base-layer cadence)",
          failures)

    # simulcast at L1: the full stream plus the redundant L0 stream on even
    # frames -- the honest byte cost of independent encodings.
    plan = m.frame_plan("simulcast", "L1", 0)
    check(plan == (4, 1200, 2, 600, 1.0 / 30),
          "simulcast at L1 must carry the redundant L0 stream on even "
          "frames (4 x 1200 + 2 x 600); got %s" % (plan,), failures)
    plan = m.frame_plan("simulcast", "L1", 1)
    check(plan[:3] == (4, 1200, 0),
          "simulcast at L1 must not duplicate the redundant stream on odd "
          "frames; got %s" % (plan,), failures)
    plan = m.frame_plan("simulcast", "L0", 0)
    check(plan == (2, 600, 0, 0, 1.0 / 15),
          "simulcast at L0 must send only the base stream; got %s"
          % (plan,), failures)

    # ------------------------------------------------------------------
    # The layer-selection hysteresis -- both directions.
    # ------------------------------------------------------------------

    check(m.switch_decision("L1", 0.40) == ("L0", True),
          "a loss fraction above the drop threshold must switch L1 -> L0",
          failures)
    check(m.switch_decision("L1", 0.10) == ("L1", False),
          "a loss fraction below the drop threshold must hold L1",
          failures)
    check(m.switch_decision("L0", 0.02) == ("L1", True),
          "a loss fraction below the return threshold must switch L0 -> L1",
          failures)
    check(m.switch_decision("L0", 0.20) == ("L0", False),
          "a loss fraction above the return threshold must hold L0",
          failures)
    check(m.switch_decision("L1", 0.28) == ("L1", False),
          "the drop threshold is strict (> 0.28); exactly at it must hold",
          failures)

    # ------------------------------------------------------------------
    # Percentile helper and determinism.
    # ------------------------------------------------------------------

    check(m._pct([1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0], 0.95)
          == 9.0,
          "the p95 of 1..10 must be 9 (nearest rank); got %s"
          % m._pct(list(range(1, 11)), 0.95), failures)
    check(m._pct([], 0.95) == 0.0,
          "the p95 of an empty list must be 0", failures)

    first = m.simulate_round(1000)
    second = m.simulate_round(1000)
    check(first == second,
          "the same seed must give identical per-round metrics; a model "
          "that cannot reproduce itself is not a measurement", failures)
    check(set(first) == set(m.CONFIGS),
          "a round must report every configuration", failures)
    for cfg in m.CONFIGS:
        check(set(m.METRIC_ORDER) <= set(first[cfg]),
              "a round must report every metric for %s; got %s"
              % (cfg, sorted(first[cfg])), failures)
        raw = first[cfg]["raw"]
        check(len(raw["bytes"]) == int(m.PROFILE["duration_s"])
              and len(raw["freezes"]) == int(m.PROFILE["duration_s"]),
              "%s's raw series must span the full session" % cfg, failures)

    if failures:
        print("FAIL -- the self-test caught a misclassification:")
        for f in failures:
            print("  - %s" % f)
        return 1
    print("PASS -- the self-test confirms the extraction, the byte model "
          "and the layer-selection hysteresis in both directions.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
