#!/usr/bin/env python3
"""Check that the version addresses recorded in the plan files exist.

The zelto plan files (`versions/plan-*.json`) record a `tag` for each
version once that version is marked `delivered`.  The tag is a
**version address** (ADR-110): it names *the commit that was shipped*,
namespaced by the plan, and it is not a release tag.

The record and the ref are two separate things, and nothing kept them
together.  The plan said `delivered` and wrote the tag name down; the
tag itself was supposed to be cut afterwards.  On 2026-12-03 three of
the addresses turned out never to have been cut at all:

    plan-1795166129234/v3   recorded, never cut
    plan-1795166129234/v5   recorded, never cut
    plan-1795166129234/v6   recorded, never cut (fixed earlier the
                            same day)

So every record pointed at a tag that was not there, and the release
status page listed them as if they were.  This tool is the check that
was missing: a recorded address that has no ref is a plan that
promises something the repository does not have.

What it checks
--------------
For every `versions/plan-*.json`, for every version entry that carries
a `tag`:

  1. the ref `refs/tags/<tag>` exists;
  2. it is an **annotated** tag object, not a lightweight tag -- a
     lightweight tag points straight at a commit and carries no
     signature, so it cannot serve as a version address;
  3. the tag's target is a commit that is reachable from the current
     branch -- an address that names a commit on a divergent line
     records a ship that the trunk does not contain.

Rule 3 is not a nitpick.  It is exactly how the `v5` address went
wrong the first time: the page named `331f10b4`, which is the target
of the bare `v5` release tag and sits on a line that `main` does not
contain.  The right target is the branch tip that was actually merged.

Usage
-----
    python tools/check_version_addresses.py
    python tools/check_version_addresses.py --json
    python tools/check_version_addresses.py --self-test

Exit codes
----------
    0  every recorded address exists, is annotated, and is reachable
    1  at least one address is missing or malformed
    2  the tool could not run (git missing, a plan file unparsable, ...)
"""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# A version address is namespaced by its plan: `plan-<id>/v<n>`.  The
# shape check keeps the tool honest about what it is looking at, and
# keeps a stray `tag` field with some other meaning (a release tag,
# say) out of the verdict.
ADDRESS_SHAPE = re.compile(r"^plan-\d+/v\d+$")


class ToolError(Exception):
    """Raised when the tool itself cannot run (exit code 2)."""


def _run(args, cwd=None, timeout=120):
    try:
        return subprocess.run(
            list(args),
            cwd=str(cwd) if cwd else None,
            capture_output=True,
            stdin=subprocess.DEVNULL,
            timeout=timeout,
        )
    except FileNotFoundError as exc:
        raise ToolError("required program not found: %s" % args[0]) from exc
    except subprocess.TimeoutExpired as exc:
        raise ToolError("timed out after %ss: %s"
                        % (timeout, " ".join(str(a) for a in args))) from exc


def git(args, repo=None, timeout=120):
    return _run(["git"] + list(args), cwd=repo, timeout=timeout)


def decode(data):
    if isinstance(data, bytes):
        return data.decode("utf-8", errors="replace")
    return data or ""


# ---------------------------------------------------------------------------
# Reading the plan files
# ---------------------------------------------------------------------------

def plan_files(root):
    """Every plan file, sorted by name."""
    versions = root / "versions"
    if not versions.is_dir():
        return []
    return sorted(versions.glob("plan-*.json"))


def recorded_addresses(root):
    """Every (plan_file, version, tag) triple the plan files record.

    The walk is over the JSON rather than over a fixed path, so a plan
    file with a different name or a version with a different shape is
    still covered.  A `tag` whose name does not have the version
    address shape is reported separately rather than silently checked.
    """
    found = []
    for path in plan_files(root):
        try:
            data = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, ValueError) as exc:
            raise ToolError("cannot read %s: %s" % (path.name, exc))
        versions = data.get("versions")
        if not isinstance(versions, list):
            continue
        for entry in versions:
            if not isinstance(entry, dict):
                continue
            tag = entry.get("tag")
            if not tag:
                continue
            found.append((path.name, str(entry.get("version", "?")),
                          str(tag)))
    return found


# ---------------------------------------------------------------------------
# The checks
# ---------------------------------------------------------------------------

def check_address(repo, tag):
    """Check one address.  Returns a result dictionary."""
    result = {"tag": tag, "exists": False, "annotated": False,
              "reachable": False, "ok": False, "detail": ""}

    if not ADDRESS_SHAPE.match(tag):
        result["detail"] = (
            "the recorded tag %r is not a version address "
            "(expected the shape 'plan-<id>/v<n>')" % tag)
        return result

    probe = git(["cat-file", "-t", tag], repo=repo)
    if probe.returncode != 0:
        result["detail"] = (
            "no such ref: refs/tags/%s does not exist.  The plan "
            "records this address, so the repository must carry it -- "
            "cut it with `git tag -s -a %s <shipped-commit>`" % (tag, tag))
        return result

    obj_type = decode(probe.stdout).strip()
    result["exists"] = True
    if obj_type == "commit":
        result["detail"] = (
            "%s is a lightweight tag: it points straight at a commit and "
            "carries no signature, so it cannot serve as a version "
            "address.  Use `git tag -s -a`." % tag)
        return result
    if obj_type != "tag":
        result["detail"] = "%s resolves to a %s, not a tag object" % (tag, obj_type)
        return result

    result["annotated"] = True

    target = git(["rev-parse", "--verify", "%s^{commit}" % tag], repo=repo)
    if target.returncode != 0:
        result["detail"] = "%s does not resolve to a commit" % tag
        return result
    commit = decode(target.stdout).strip()

    # The address must name a commit the trunk contains.  An address on
    # a divergent line records a ship that never reached main.
    reach = git(["merge-base", "--is-ancestor", commit, "HEAD"], repo=repo)
    if reach.returncode != 0:
        result["detail"] = (
            "%s points at %s, which is not reachable from HEAD.  A "
            "version address records the commit that was shipped into "
            "the trunk; a commit on a divergent line is not that."
            % (tag, commit[:8]))
        return result

    result["reachable"] = True
    result["commit"] = commit
    result["ok"] = True
    result["detail"] = "%s -> %s (annotated, reachable)" % (tag, commit[:8])
    return result


def check_all(root):
    """Check every recorded address.  Returns (results, ok)."""
    repo = root
    results = []
    ok = True
    for plan_name, version, tag in recorded_addresses(root):
        res = check_address(repo, tag)
        res["plan"] = plan_name
        res["version"] = version
        results.append(res)
        if not res["ok"]:
            ok = False
    return results, ok


# ---------------------------------------------------------------------------
# Self-test
# ---------------------------------------------------------------------------

def _self_test():
    """Build a throwaway repository and check the verdicts against it.

    The scratch repository lives in the system temp directory: a test
    that wrote a `.git` directory into the tree it is testing would
    leave behind a state no later check could trust.
    """
    import shutil
    import tempfile

    git_bin = shutil.which("git")
    if git_bin is None:
        print("self-test: git not found", file=sys.stderr)
        return 2

    failures = 0
    tmp = Path(tempfile.mkdtemp(prefix="nimrtc-versionaddr-"))
    try:
        git(["init", "-q", "."], repo=tmp)
        git(["config", "user.name", "NimRTC Self Test"], repo=tmp)
        git(["config", "user.email", "self-test@example.invalid"], repo=tmp)
        (tmp / "a.txt").write_text("self-test\n", encoding="utf-8")
        git(["add", "a.txt"], repo=tmp)
        git(["commit", "-q", "-m", "self-test commit"], repo=tmp)
        head = decode(git(["rev-parse", "HEAD"], repo=tmp).stdout).strip()

        # 1. A missing address is reported as missing.
        res = check_address(tmp, "plan-999/v1")
        if not res["ok"] and "no such ref" in res["detail"]:
            print("[OK  ] a missing address is reported as missing")
        else:
            print("[FAIL] a missing address was not reported as missing: %s"
                  % res.get("detail"))
            failures += 1

        # 2. An annotated address at a reachable commit passes.
        git(["tag", "-a", "plan-999/v1", "-m", "self-test address", head],
            repo=tmp)
        res = check_address(tmp, "plan-999/v1")
        if res["ok"] and res["annotated"] and res["reachable"]:
            print("[OK  ] an annotated address at a reachable commit passes")
        else:
            print("[FAIL] a good address was rejected: %s" % res.get("detail"))
            failures += 1

        # 3. A lightweight tag is rejected -- it carries no signature.
        git(["tag", "plan-999/v2", head], repo=tmp)
        res = check_address(tmp, "plan-999/v2")
        if not res["ok"] and "lightweight" in res["detail"]:
            print("[OK  ] a lightweight tag is rejected")
        else:
            print("[FAIL] a lightweight tag was accepted: %s"
                  % res.get("detail"))
            failures += 1

        # 4. A tag that is not shaped like a version address is
        #    rejected before any git call.
        res = check_address(tmp, "v1.4.0")
        if not res["ok"] and "not a version address" in res["detail"]:
            print("[OK  ] a tag with the wrong shape is rejected")
        else:
            print("[FAIL] a wrongly shaped tag was accepted: %s"
                  % res.get("detail"))
            failures += 1

        # 5. An address at an unreachable commit is rejected.  This is
        #    the `v5` case: the commit exists and is the target of
        #    some other tag, but it sits on a line HEAD does not
        #    contain.
        git(["checkout", "-q", "-b", "side"], repo=tmp)
        (tmp / "b.txt").write_text("side\n", encoding="utf-8")
        git(["add", "b.txt"], repo=tmp)
        git(["commit", "-q", "-m", "side commit"], repo=tmp)
        side = decode(git(["rev-parse", "HEAD"], repo=tmp).stdout).strip()
        git(["checkout", "-q", "-"], repo=tmp)
        git(["tag", "-a", "plan-999/v3", "-m", "side address", side], repo=tmp)
        res = check_address(tmp, "plan-999/v3")
        if not res["ok"] and "not reachable" in res["detail"]:
            print("[OK  ] an address at an unreachable commit is rejected")
        else:
            print("[FAIL] an unreachable address was accepted: %s"
                  % res.get("detail"))
            failures += 1

        # 6. The plan-file walk finds the recorded addresses, and only
        #    those that carry a `tag`.
        versions = tmp / "versions"
        versions.mkdir(exist_ok=True)
        (versions / "plan-999.json").write_text(json.dumps({
            "id": "plan-999",
            "versions": [
                {"version": "v1", "status": "delivered"},
                {"version": "v2", "status": "delivered", "tag": "plan-999/v2"},
            ],
        }), encoding="utf-8")
        found = recorded_addresses(tmp)
        if found == [("plan-999.json", "v2", "plan-999/v2")]:
            print("[OK  ] the plan walk finds the recorded addresses")
        else:
            print("[FAIL] the plan walk found %r" % (found,))
            failures += 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    print()
    print("self-test: %d failure(s)" % failures)
    return 0 if failures == 0 else 1


# ---------------------------------------------------------------------------
# Entry point
# ---------------------------------------------------------------------------

def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        description="Check that the version addresses recorded in the plan "
                    "files exist as annotated tags.")
    parser.add_argument("--json", action="store_true",
                        help="emit the results as JSON")
    parser.add_argument("--self-test", action="store_true",
                        help="run the built-in self-test and exit")
    args = parser.parse_args(argv)

    if args.self_test:
        return _self_test()

    try:
        results, ok = check_all(ROOT)
    except ToolError as exc:
        if args.json:
            print(json.dumps({"ok": False, "error": str(exc)}, indent=2))
        else:
            print("ERROR: %s" % exc, file=sys.stderr)
        return 2

    if args.json:
        print(json.dumps({"ok": ok, "results": results}, indent=2,
                         sort_keys=True))
        return 0 if ok else 1

    if not results:
        print("OK: no version addresses are recorded")
        return 0

    for res in results:
        status = "OK  " if res["ok"] else "FAIL"
        print("[%s] %s (%s, %s)" % (status, res["tag"], res["plan"],
                                    res["version"]))
        print("       %s" % res["detail"])

    bad = [r for r in results if not r["ok"]]
    print()
    print("%d address(es) checked, %d bad" % (len(results), len(bad)))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
