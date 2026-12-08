#!/usr/bin/env python3
# Copyright (c) 2026 NimRTC contributors.
# SPDX-License-Identifier: MIT
"""Self-test for tools/measure_loss_layers.py (R7).

Same discipline as `tools/check_v14x_plan_status.py --self-test`: the verdict
and extraction machinery are pinned against a *synthetic* corpus, not the
real artifact.  The v1.4 §10 lesson is that a criterion which only passes
when the results look good is *silent* when they do not -- so the self-test
proves the "does not lose" judgement gives the right answer in both
directions: when the rows hold, and when any of them loses.

Usage:
    python tools/test_measure_loss_layers.py
"""

from __future__ import annotations

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import measure_loss_layers as m  # noqa: E402


def check(condition: bool, message: str, failures: list) -> None:
    if not condition:
        failures.append(message)


def _base(freeze=300, p95=250.0, nack=0.05, fec=0, switches=0) -> dict:
    return {"rtx_only": {"freeze_count": freeze, "p95_latency_ms": p95,
                         "nack_rate": nack, "fec_recovered": fec,
                         "layer_switches": switches}}


def _fec(freeze=40, p95=140.0, nack=0.008, fec=290, switches=0) -> dict:
    return {"rtx_fec": {"freeze_count": freeze, "p95_latency_ms": p95,
                        "nack_rate": nack, "fec_recovered": fec,
                        "layer_switches": switches}}


def _sim(freeze=35, p95=142.0, nack=0.009, fec=240, switches=6) -> dict:
    return {"rtx_fec_simulcast": {"freeze_count": freeze,
                                  "p95_latency_ms": p95, "nack_rate": nack,
                                  "fec_recovered": fec,
                                  "layer_switches": switches}}


def main() -> int:
    failures: list = []

    # ------------------------------------------------------------------
    # The "does not lose" verdict -- both directions.
    # ------------------------------------------------------------------

    # Holds: rtx_fec and simulcast are better (or equal) on every row, the
    # baseline recovers nothing and the simulcast run switches layers.
    good = {}
    good.update(_base())
    good.update(_fec())
    good.update(_sim())
    holds, msgs = m.verdict(good)
    check(holds is True,
          "a corpus where the second/third configs do not lose must hold; "
          "got holds=%s msgs=%s" % (holds, msgs), failures)

    # Fails: p95 above the +2% tolerance (baseline 250 -> limit 255).
    bad_p95 = {}
    bad_p95.update(_base())
    bad_p95.update(_fec(p95=258.0))
    bad_p95.update(_sim())
    holds, _ = m.verdict(bad_p95)
    check(holds is False,
          "a p95 above the +2%% tolerance must fail the headline",
          failures)

    # Fails: freeze count above the baseline.
    bad_freeze = {}
    bad_freeze.update(_base())
    bad_freeze.update(_fec(freeze=350))
    bad_freeze.update(_sim())
    holds, _ = m.verdict(bad_freeze)
    check(holds is False,
          "a freeze count above the baseline must fail the headline",
          failures)

    # Fails: NACK rate above the baseline.
    bad_nack = {}
    bad_nack.update(_base())
    bad_nack.update(_fec(nack=0.06))
    bad_nack.update(_sim())
    holds, _ = m.verdict(bad_nack)
    check(holds is False,
          "a NACK rate above the baseline must fail the headline",
          failures)

    # Fails: the RTX-only baseline recovers packets (it has no FEC).
    bad_fec_base = {}
    bad_fec_base.update(_base(fec=5))
    bad_fec_base.update(_fec())
    bad_fec_base.update(_sim())
    holds, _ = m.verdict(bad_fec_base)
    check(holds is False,
          "a non-zero baseline fec_recovered must fail the headline",
          failures)

    # Fails: rtx_fec recovered nothing.
    bad_fec_zero = {}
    bad_fec_zero.update(_base())
    bad_fec_zero.update(_fec(fec=0))
    bad_fec_zero.update(_sim())
    holds, _ = m.verdict(bad_fec_zero)
    check(holds is False,
          "an rtx_fec run that recovers nothing must fail the headline",
          failures)

    # Fails: the simulcast run never switched layers.
    bad_switches = {}
    bad_switches.update(_base())
    bad_switches.update(_fec())
    bad_switches.update(_sim(switches=0))
    holds, _ = m.verdict(bad_switches)
    check(holds is False,
          "a simulcast run with zero layer switches must fail the headline",
          failures)

    # Boundary: exactly at the tolerance still holds (250 x 1.02 = 255).
    edge = {}
    edge.update(_base())
    edge.update(_fec(p95=255.0))
    edge.update(_sim())
    holds, _ = m.verdict(edge)
    check(holds is True,
          "a p95 exactly at the tolerance boundary must hold (limit is "
          "not exceeded)", failures)

    # ------------------------------------------------------------------
    # Metric extraction from the artifact's results table.
    # ------------------------------------------------------------------

    synthetic_md = """# synthetic

## Results

| Metric | rtx_only | rtx_fec | rtx_fec_simulcast |
|---|---|---|---|
| freeze_count | 300 | 40 | 35 |
| p95_latency_ms | 250.0 | 140.0 | 142.0 |
| nack_rate | 0.05 | 0.008 | 0.009 |
| fec_recovered | 0 | 290 | 240 |
| layer_switches | 0 | 0 | 6 |
"""
    parsed = m.parse_results_table(synthetic_md)
    check(parsed["freeze_count"] == {
        "rtx_only": 300.0, "rtx_fec": 40.0, "rtx_fec_simulcast": 35.0},
        "the extraction must read freeze_count with all three columns; "
        "got %s" % parsed.get("freeze_count"), failures)
    check(parsed["nack_rate"]["rtx_only"] == 0.05,
          "the extraction must read nack_rate as a float; got %s"
          % parsed.get("nack_rate"), failures)
    check(len(parsed) == 5,
          "the extraction must recover all five metrics; got %s"
          % sorted(parsed), failures)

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

    if failures:
        print("FAIL -- the self-test caught a misclassification:")
        for f in failures:
            print("  - %s" % f)
        return 1
    print("PASS -- the self-test confirms both directions of the verdict "
          "and the extraction.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
