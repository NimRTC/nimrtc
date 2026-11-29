#!/usr/bin/env python3
"""Prove the checker would have caught the 2026-11-29 defect.

This is a mutation test, not a unit test: it takes the *real* tree,
reintroduces the exact contradiction that was there on 2026-11-28, and
requires the checker to say FAIL.  A checker that only passes on the
fixed tree is a checker that might always pass.
"""
import io
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

V14X = "docs/plan/v1.4x-loss-layers-plan.md"

# The original defect: A2 and A3 swapped in the cross-reference table.
MUTATION = (
    ("| §5.2.3 `RtcpProcessor` | **A3 — `v1.4-plan.md` §11.4.1** | idem |",
     "| §5.2.3 `RtcpProcessor` | **A2 — `v1.4-plan.md` §11.4.1** | idem |"),
    ("| §5.2.2 `AudioPipeline` | **A2 — `v1.4-plan.md` §11.4.1** | idem; its blocker (D1) landed in v1.4 |",
     "| §5.2.2 `AudioPipeline` | **A3 — `v1.4-plan.md` §11.4.1** | idem; its blocker (D1) landed in v1.4 |"),
)

# The other half of the original defect: the gap inventory carried the
# opposite numbering.
INV_MUTATION = (
    ("| **A2** | 5.2.2 `AudioPipeline` 协作类 |",
     "| **A3** | 5.2.2 `AudioPipeline` 协作类 |"),
    ("| **A3** | 5.2.3 `RtcpProcessor` 协作类 |",
     "| **A2** | 5.2.3 `RtcpProcessor` 协作类 |"),
)

# The other half of the deadlock: an item the tag waits for, scheduled
# after the tag.  The gap map's A1 row is changed from "extracted before
# the `v1.4.0` tag" to "after the `v1.4.0` tag" -- which is exactly
# what the old v1.5 plan said about A1 / A2.
DEADLOCK_MUTATION = (
    ("| §5.2.1 `VideoPipeline` | **A1 — `v1.4-plan.md` §11.4.1** | "
     "Gate A: extracted before the `v1.4.0` tag |",
     "| §5.2.1 `VideoPipeline` | **A1 — `v1.4-plan.md` §11.4.1** | "
     "shipped after the `v1.4.0` tag |"),
)


def run_checker(root: Path) -> tuple[int, str]:
    proc = subprocess.run(
        [sys.executable,
         str(root / "tools" / "check_plan_line_consistency.py"),
         "--strict"],
        cwd=root, capture_output=True, text=True, encoding="utf-8",
        errors="replace")
    return proc.returncode, proc.stdout + proc.stderr


def main() -> int:
    failures = []

    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp) / "tree"
        # A minimal tree: the tool only needs the three documents.
        (root / "tools").mkdir(parents=True)
        (root / "docs" / "plan").mkdir(parents=True)
        shutil.copy(ROOT / "tools" / "check_plan_line_consistency.py",
                    root / "tools" / "check_plan_line_consistency.py")
        for name in ("v1.4-plan.md", "v1.4x-loss-layers-plan.md",
                     "post-v1.4-gap-inventory.md"):
            shutil.copy(ROOT / "docs" / "plan" / name,
                        root / "docs" / "plan" / name)

        # -- the unmutated tree must be green --------------------------
        code, out = run_checker(root)
        if code != 0:
            failures.append(
                "the unmutated tree must pass the checker, but it exited %d:\n%s"
                % (code, out))

        # -- mutation 1: the swapped A2/A3 ----------------------------
        path = root / V14X
        text = path.read_text(encoding="utf-8")
        for old, new in MUTATION:
            if old not in text:
                failures.append("the mutation target is missing: %r" % old[:60])
                continue
            text = text.replace(old, new, 1)
        path.write_text(text, encoding="utf-8")

        code, out = run_checker(root)
        if code == 0:
            failures.append(
                "the swapped A2/A3 must make the checker fail, but it "
                "passed:\n%s" % out)
        elif "collision" not in out:
            failures.append(
                "the swapped A2/A3 must be reported as a collision:\n%s" % out)

        # -- mutation 2: the gap inventory's opposite numbering -------
        path = root / "docs" / "plan" / "post-v1.4-gap-inventory.md"
        text = path.read_text(encoding="utf-8")
        for old, new in INV_MUTATION:
            if old not in text:
                failures.append("the inventory mutation target is missing: %r"
                                % old[:60])
                continue
            text = text.replace(old, new, 1)
        path.write_text(text, encoding="utf-8")

        code, out = run_checker(root)
        if code == 0:
            failures.append(
                "the inverted gap-inventory numbering must make the checker "
                "fail, but it passed:\n%s" % out)

        # -- mutation 3: the deadlock --------------------------------
        # Fresh copies of both documents, so the deadlock is tested on its
        # own rather than on top of the collisions.
        shutil.copy(ROOT / V14X, root / V14X)
        shutil.copy(ROOT / "docs" / "plan" / "post-v1.4-gap-inventory.md",
                    root / "docs" / "plan" / "post-v1.4-gap-inventory.md")
        path = root / V14X
        text = path.read_text(encoding="utf-8")
        for old, new in DEADLOCK_MUTATION:
            if old not in text:
                failures.append("the deadlock mutation target is missing: %r"
                                % old[:60])
                continue
            text = text.replace(old, new, 1)
        path.write_text(text, encoding="utf-8")

        code, out = run_checker(root)
        if code == 0:
            failures.append(
                "a Gate A item scheduled after the tag must make the checker "
                "fail, but it passed:\n%s" % out)
        elif "deadlock" not in out:
            failures.append(
                "a Gate A item scheduled after the tag must be reported as a "
                "deadlock:\n%s" % out)

    if failures:
        print("FAIL -- the mutation test caught a gap:")
        for failure in failures:
            print("  - %s" % failure)
        return 1
    print("PASS -- the checker catches the 2026-11-29 contradiction.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
