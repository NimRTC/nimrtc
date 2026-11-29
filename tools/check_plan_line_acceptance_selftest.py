#!/usr/bin/env python3
"""Prove the acceptance file's assertions can fail.

An acceptance file that only passes is not an acceptance file -- it reads
as coverage.  This script copies the tree's plan documents into a scratch
directory, re-introduces the real 2026-11-28 contradiction into them, and
runs the acceptance file's *document-level* assertions against the mutated
documents.

The acceptance file reads from the repository root, so the scratch copy is
arranged as a full fake root: `docs/plan/` holds the mutated documents and
`tools/` holds the checker.  The acceptance file's git-dependent and
CI-dependent cases are skipped here (they are about the repository, not
about the documents); what is exercised is exactly the class of defect
this slice exists to catch.
"""
import io
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# The A2/A3 swap -- the first half of the 2026-11-28 contradiction.
MUTATIONS = [
    ("docs/plan/v1.4x-loss-layers-plan.md",
     "| §5.2.3 `RtcpProcessor` | **A3 — `v1.4-plan.md` §11.4.1** | idem |",
     "| §5.2.3 `RtcpProcessor` | **A2 — `v1.4-plan.md` §11.4.1** | idem |"),
    ("docs/plan/v1.4x-loss-layers-plan.md",
     "| §5.2.2 `AudioPipeline` | **A2 — `v1.4-plan.md` §11.4.1** | idem; its blocker (D1) landed in v1.4 |",
     "| §5.2.2 `AudioPipeline` | **A3 — `v1.4-plan.md` §11.4.1** | idem; its blocker (D1) landed in v1.4 |"),
    ("docs/plan/post-v1.4-gap-inventory.md",
     "| **A2** | 5.2.2 `AudioPipeline` 协作类 |",
     "| **A3** | 5.2.2 `AudioPipeline` 协作类 |"),
    ("docs/plan/post-v1.4-gap-inventory.md",
     "| **A3** | 5.2.3 `RtcpProcessor` 协作类 |",
     "| **A2** | 5.2.3 `RtcpProcessor` 协作类 |"),
]


def main() -> int:
    failures = []

    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp) / "tree"
        (root / "docs" / "plan").mkdir(parents=True)
        (root / "tools").mkdir(parents=True)
        (root / "tests" / "acceptance").mkdir(parents=True)

        for name in ("v1.4-plan.md", "v1.4x-loss-layers-plan.md",
                     "post-v1.4-gap-inventory.md", "release-status-v1.4.md"):
            shutil.copy(ROOT / "docs" / "plan" / name,
                        root / "docs" / "plan" / name)
        shutil.copy(ROOT / "tools" / "check_plan_line_consistency.py",
                    root / "tools" / "check_plan_line_consistency.py")
        shutil.copy(ROOT / "tools" / "check_plan_line_consistency_mutation.py",
                    root / "tools" / "check_plan_line_consistency_mutation.py")

        # The acceptance file, with the repository-dependent cases removed.
        # Those cases (git write-set, CI wiring, CHANGELOG, spec) are about
        # the repository; the ones exercised here are about the documents,
        # and those are the ones this slice is about.
        source = (ROOT / "tests" / "acceptance" /
                  "v1-plan-line-reconciliation" /
                  "acceptance.test.cjs").read_text(encoding="utf-8")

        # Cut the cases that need the real repository (git, CI, CHANGELOG).
        keep_markers = ("判据 1：", "判据 2：", "判据 3-4：", "判据 5：",
                        "判据 6：")
        source = _keep_only(source, keep_markers)

        target = (root / "tests" / "acceptance" /
                  "v1-plan-line-reconciliation" /
                  "acceptance.test.cjs")
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(source, encoding="utf-8")

        # -- the unmutated copy must pass -----------------------------
        ok = _run_node(root, target)
        if ok.returncode != 0:
            failures.append(
                "the unmutated copy must pass, but it failed:\n%s"
                % (ok.stdout + ok.stderr))

        # -- now mutate -----------------------------------------------
        for rel, old, new in MUTATIONS:
            path = root / rel
            text = path.read_text(encoding="utf-8")
            if old not in text:
                failures.append("the mutation target is missing: %r" % old[:70])
                continue
            path.write_text(text.replace(old, new, 1), encoding="utf-8")

        bad = _run_node(root, target)
        if bad.returncode == 0:
            failures.append(
                "the mutated documents must make the acceptance file fail, "
                "but it passed:\n%s" % (bad.stdout + bad.stderr))
        else:
            out = bad.stdout + bad.stderr
            # node --test 的失败标记随版本与 locale 变（"not ok" /
            # "# fail" / "AssertionError"），所以判据落在**有一例真的失败**
            # 上，而不是某一个标记字面量上。
            if not re.search(r"AssertionError|#\s*fail\s+[1-9]|\bfail\s+[1-9]",
                             out):
                failures.append(
                    "the mutated documents must make a *case* fail:\n%s" % out)

    if failures:
        print("FAIL -- the acceptance file cannot go red:")
        for failure in failures:
            print("  - %s" % failure)
        return 1
    print("PASS -- the acceptance file fails when the documents contradict.")
    return 0


def _run_node(root: Path, target: Path):
    return subprocess.run(
        ["node", "--test", str(target)],
        cwd=root, capture_output=True, text=True, encoding="utf-8",
        errors="replace", timeout=600)


def _keep_only(source: str, markers) -> str:
    """Keep only the test() blocks whose title contains one of `markers`.

    The file is a sequence of `test('...', () => { ... });` blocks.  The
    blocks are separated by top-level `test(` occurrences, so splitting on
    that boundary and keeping the pieces that name a wanted marker is
    enough -- no JavaScript parsing needed.
    """
    pieces = re.split(r"(?m)^(?=test\()", source)
    kept = []
    for piece in pieces:
        if not piece.startswith("test("):
            # The preamble (requires, helpers) is always kept.
            kept.append(piece)
            continue
        if any(marker in piece.split("\n", 1)[0] for marker in markers):
            kept.append(piece)
    return "".join(kept)


if __name__ == "__main__":
    sys.exit(main())
