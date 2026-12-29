#!/usr/bin/env python3
"""Cancel workflow runs that have been *queued* for longer than a limit.

## The problem this solves

GitHub's `timeout-minutes` covers a job that has **started**: from the
moment a runner picks it up.  It does not cover the wait for a runner.
A job asking for a label no runner carries -- in this repository,
`hardware.yml` asks for `[self-hosted, windows, gpu-nvenc]` -- stays
`queued` indefinitely: there is no queue timeout, no "give up" attempt
counter for self-hosted labels, and nothing on the run ever moves it to
a conclusion.

That matters because a queued job is a `check_run` with
`conclusion: null`.  On `main` it makes the commit's check summary read
"pending" forever, so a release pre-flight or a post-merge verification
that asks "is `main` green?" cannot get a yes, and a reader has no way
to tell "still running" from "will never run".  Observed on 2026-12-29:
run 9d87efc1's `hardware` job, queued since 2026-12-28T13:39Z with no
runner in sight.

## What this does, and what it deliberately does not

It cancels a run only when **all** of the following hold:

  * the run's `status` is exactly `queued` (not `in_progress`: a run
    that has a runner is making progress, however slowly, and its own
    `timeout-minutes` is the right instrument);
  * the run has been queued longer than `--max-age-minutes`;
  * the run is not the run this script is executing inside (the
    watchdog must not cancel itself -- `GITHUB_RUN_ID`).

Cancelling is not a fix, it is a *termination*: it converts "pending
forever" into "cancelled, with a timestamp", which is a statement the
check summary can carry.  The fix -- a runner, or a workflow that does
not ask for a label nobody serves -- is a separate decision.  That is
why the run is cancelled and logged rather than silently ignored.

## Usage

    python tools/cancel_stale_queued_runs.py --repo owner/name
    python tools/cancel_stale_queued_runs.py --repo owner/name --dry-run
    python tools/cancel_stale_queued_runs.py --self-test

The token comes from `GITHUB_TOKEN` (or `GH_TOKEN`).  It needs
`actions: write` on the repository.

Exit code 0 when nothing needed cancelling or every cancellation was
accepted, 1 on an unrecoverable API error.  A quiet path is success: a
watchdog that fails when there is nothing to do is noise of its own.
"""

from __future__ import annotations

import argparse
import datetime as _dt
import json
import os
import sys
import urllib.error
import urllib.request

API_ROOT = "https://api.github.com"
API_VERSION = "2022-11-28"

# Cancel is a state transition on a run that is not moving; a 5xx here is
# the platform wobbling, not a decision we should abandon.
RETRYABLE_HTTP = frozenset([429, 500, 502, 503, 504])


# ---------------------------------------------------------------------------
# Time handling
# ---------------------------------------------------------------------------

def parse_timestamp(value: str) -> _dt.datetime:
    """Parse GitHub's `2026-12-28T13:39:21Z` into an aware datetime."""
    text = value.strip()
    if text.endswith("Z"):
        text = text[:-1] + "+00:00"
    return _dt.datetime.fromisoformat(text)


def queued_minutes(run: dict, now: _dt.datetime) -> float:
    """How long @p run has been queued, in minutes.

    A run without `created_at` is treated as freshly queued: refusing to
    cancel is the safe direction for a watchdog, because a run we cannot
    date is a run we cannot call stale.
    """
    created = run.get("created_at")
    if not created:
        return 0.0
    try:
        started = parse_timestamp(created)
    except ValueError:
        return 0.0
    delta = (now - started).total_seconds() / 60.0
    return max(delta, 0.0)


def is_stale(run: dict, now: _dt.datetime, max_age_minutes: float,
             own_run_id: str = "") -> bool:
    """Whether @p run is a queued run that should be cancelled."""
    if (run.get("status") or "") != "queued":
        return False
    if own_run_id and str(run.get("id")) == str(own_run_id):
        return False
    return queued_minutes(run, now) >= max_age_minutes


def select_stale(runs: list, now: _dt.datetime, max_age_minutes: float,
                 own_run_id: str = "") -> list:
    """The subset of @p runs that `is_stale` accepts, in input order."""
    return [r for r in runs if is_stale(r, now, max_age_minutes, own_run_id)]


# ---------------------------------------------------------------------------
# The API
# ---------------------------------------------------------------------------

def _request(method: str, url: str, token: str, body: dict | None = None,
             retries: int = 3) -> tuple:
    """Issue one API call, returning (status, parsed-or-empty body).

    The transport is deliberately inline and dependency-free: this runs
    on a stock runner with nothing installed, and a watchdog that needs
    `pip install` is a watchdog that stops running.
    """
    payload = None
    headers = {
        "Authorization": "Bearer " + token,
        "Accept": "application/vnd.github+json",
        "X-GitHub-Api-Version": API_VERSION,
        "User-Agent": "nimrtc-stale-queue-watchdog/1.0",
    }
    if body is not None:
        payload = json.dumps(body).encode("utf-8")
        headers["Content-Type"] = "application/json"

    last_error = ""
    for attempt in range(retries + 1):
        request = urllib.request.Request(url, data=payload, headers=headers,
                                         method=method)
        try:
            with urllib.request.urlopen(request, timeout=30) as response:
                raw = response.read().decode("utf-8", errors="replace")
                return response.status, (json.loads(raw) if raw.strip() else {})
        except urllib.error.HTTPError as error:
            if error.code not in RETRYABLE_HTTP or attempt == retries:
                return error.code, {}
            last_error = "HTTP %d" % error.code
        except Exception as error:  # network, DNS, TLS
            if attempt == retries:
                return 0, {}
            last_error = str(error)
        time_sleep(1.5 * (attempt + 1))
    return 0, {"error": last_error}


def time_sleep(seconds: float) -> None:
    """Indirection so `--self-test` can run without waiting."""
    import time
    time.sleep(seconds)


def list_queued_runs(repo: str, token: str, max_pages: int = 3) -> list:
    """Every `queued` run on @p repo, newest first."""
    runs: list = []
    for page in range(1, max_pages + 1):
        url = ("%s/repos/%s/actions/runs?status=queued&per_page=100&page=%d"
               % (API_ROOT, repo, page))
        status, data = _request("GET", url, token)
        if status != 200:
            raise RuntimeError("listing runs failed: HTTP %s" % status)
        batch = data.get("workflow_runs") or []
        runs.extend(batch)
        if len(batch) < 100:
            break
    return runs


def cancel_run(repo: str, run_id, token: str) -> int:
    url = "%s/repos/%s/actions/runs/%s/cancel" % (API_ROOT, repo, run_id)
    status, _ = _request("POST", url, token)
    return status


# ---------------------------------------------------------------------------
# The self-test
# ---------------------------------------------------------------------------

def _run(run_id=1, name="hardware", status="queued", created="2026-12-28T13:39:21Z"):
    return {"id": run_id, "name": name, "status": status, "created_at": created}


def _self_test() -> int:
    now = parse_timestamp("2026-12-29T04:00:00Z")
    failures = []

    def check(condition: bool, label: str) -> None:
        if not condition:
            failures.append(label)

    # Age arithmetic: 2026-12-28T13:39:21Z is 14h20m39s before `now`.
    age = queued_minutes(_run(), now)
    check(abs(age - 860.65) < 0.1, "queued_minutes computes 860.65 (got %.2f)" % age)

    # A queued run past the limit is stale.
    check(is_stale(_run(), now, 120), "a 14h-old queued run is stale")
    # A queued run inside the limit is not.
    check(not is_stale(_run(created="2026-12-29T03:30:00Z"), now, 120),
          "a 30m-old queued run is not stale")

    # in_progress is never ours: its own timeout-minutes applies.
    check(not is_stale(_run(status="in_progress"), now, 120),
          "an in_progress run is not cancelled")
    check(not is_stale(_run(status="completed"), now, 120),
          "a completed run is not cancelled")

    # The watchdog must not cancel itself.
    check(not is_stale(_run(run_id=42), now, 120, own_run_id="42"),
          "the watchdog's own run is skipped")

    # A run with no created_at is undatable, therefore not ours.
    check(not is_stale(_run(created=None), now, 120),
          "a run without created_at is not cancelled")
    check(queued_minutes({"id": 1}, now) == 0.0,
          "an undatable run reports age 0")

    # A future created_at (clock skew between GitHub and the runner) is
    # clamped to 0 rather than going negative.
    check(queued_minutes(_run(created="2026-12-29T09:00:00Z"), now) == 0.0,
          "a future created_at clamps to 0")

    # The Z suffix and an explicit offset parse to the same instant.
    check(parse_timestamp("2026-12-28T13:39:21Z") ==
          parse_timestamp("2026-12-28T21:39:21+08:00"),
          "Z and +08:00 parse to the same instant")

    # Selection keeps input order and skips the non-matches.
    runs = [_run(run_id=1), _run(run_id=2, created="2026-12-29T03:55:00Z"),
            _run(run_id=3, status="in_progress")]
    picked = [r["id"] for r in select_stale(runs, now, 120)]
    check(picked == [1], "select_stale picks only the stale queued run (got %r)" % picked)

    if failures:
        for failure in failures:
            print("FAIL: " + failure)
        return 1
    print("self-test: all checks passed")
    return 0


# ---------------------------------------------------------------------------
# The entry point
# ---------------------------------------------------------------------------

def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--repo", default=os.environ.get("GITHUB_REPOSITORY", ""),
                        help="owner/name (default: $GITHUB_REPOSITORY)")
    parser.add_argument("--max-age-minutes", type=float, default=120.0,
                        help="how long a run may stay queued before it is "
                             "cancelled (default: 120)")
    parser.add_argument("--dry-run", action="store_true",
                        help="report what would be cancelled, cancel nothing")
    parser.add_argument("--self-test", action="store_true",
                        help="run the pure-logic checks and exit")
    args = parser.parse_args(argv)

    if args.self_test:
        return _self_test()

    if not args.repo:
        print("ERROR: --repo (or $GITHUB_REPOSITORY) is required")
        return 1
    token = os.environ.get("GITHUB_TOKEN") or os.environ.get("GH_TOKEN")
    if not token:
        print("ERROR: GITHUB_TOKEN (or GH_TOKEN) is required")
        return 1

    own = os.environ.get("GITHUB_RUN_ID", "")
    now = _dt.datetime.now(_dt.timezone.utc)

    try:
        runs = list_queued_runs(args.repo, token)
    except RuntimeError as error:
        print("ERROR: %s" % error)
        return 1

    stale = select_stale(runs, now, args.max_age_minutes, own)
    if not stale:
        print("nothing to cancel: %d queued run(s), none older than %g min"
              % (len(runs), args.max_age_minutes))
        return 0

    failures = 0
    for run in stale:
        name = run.get("name") or "<unnamed>"
        age = queued_minutes(run, now)
        if args.dry_run:
            print("would cancel %s (run %s), queued %.0f min"
                  % (name, run.get("id"), age))
            continue
        status = cancel_run(args.repo, run.get("id"), token)
        if status in (200, 202):
            print("cancelled %s (run %s), queued %.0f min"
                  % (name, run.get("id"), age))
        else:
            failures += 1
            print("ERROR: cancelling %s (run %s) failed: HTTP %s"
                  % (name, run.get("id"), status))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
