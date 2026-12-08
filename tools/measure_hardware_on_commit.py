#!/usr/bin/env python3
"""Measure the hardware-encode evidence on a clean checkout of a commit.

Why this exists
---------------

`RELEASING.md` §3.3 requires, before a tag is cut, a hardware-encode
record **measured on the tree being tagged**.  `scripts/check-release-freeze.sh`
refuses a record that was measured on a dirty tree or on a different
commit:

    elif [ "$hw_dirty" = "yes" ]; then
        notes="the newest PASS hardware record is on a DIRTY tree ..."
    elif [ -n "$candidate" ] && [ "$hw_commit" != "$candidate" ]; then
        # A PASS on another tree.  Report it, but do not count it:

So the record has to come from a **clean checkout of the exact commit
being tagged**.  On a developer machine that is awkward in two ways:

1. The working tree usually carries work in progress, so any record
   taken from it is dirty and therefore worthless to the gate.
2. The GmSSL submodule is dirty **by design** (ADR-082 carries the
   `use_srtp` change as a versioned patch applied at build time), which
   is why `tools/run_hardware_e2e.py` exempts exactly that patch set
   and nothing else.

This tool does the whole thing: it materialises a throwaway worktree at
the target commit, restores the submodules from the **local** object
stores (no network fetch), pins each submodule to the commit the
parent's gitlink records, applies the ADR-082 patch, builds `hw-e2e`,
runs the harness with `--require-hardware`, and copies the resulting
record into the main repo's `build/hardware/` archive.

Ordering rule
--------------

A hardware record is **per-commit**.  Tagging a commit does not change
its SHA, so a record measured on commit `X` stays valid once `X` is
tagged -- but any commit landed *after* the measurement moves the tip
to `Y != X`, and the record no longer answers the question the gate
asks.  So at tag time the order is:

    land every remaining commit  ->  measure  ->  tag

Measuring and then committing invalidates the measurement.

Usage
-----

    python tools/measure_hardware_on_commit.py --commit HEAD
    python tools/measure_hardware_on_commit.py --commit v1.4.0 --keep
    python tools/measure_hardware_on_commit.py --self-test
"""

from __future__ import annotations

import argparse
import configparser
import json
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent

# The submodules whose local object store the tool can read.  Two of
# them (`openh264` and `svt-av1`) are *partial* clones upstream, so
# their stores carry no blobs and cannot be cloned from offline; the
# tool reports those as skipped rather than as failures, because the
# `hw-e2e` build leaves the plugins they back switched off.
GITLINK_PREFIX = "src/third_party"

# The CMake options that switch off the plugins backed by the
# partial-clone submodules.  `NIMRTC_PLUGINS_OPENH264` and
# `NIMRTC_PLUGINS_DAV1D` are explicit; the SVT-AV1 software encoder is
# gated by `NIMRTC_VENDORED_SVT_AV1`, which defaults to OFF.
#
# These are the *same* flags the build below passes, so the self-test's
# claim -- "every partial-clone submodule is one the build disables" --
# is a claim about the build this tool actually performs, not about a
# list maintained separately.
HW_E2E_CMAKE_FLAGS = [
    "-DNIMRTC_BUILD_TESTS=OFF",
    "-DNIMRTC_BUILD_EXAMPLES=ON",
    "-DNIMRTC_PLUGINS_NVENC=ON",
    "-DNIMRTC_PLUGINS_NVDEC=ON",
    "-DNIMRTC_PLUGINS_OPENH264=OFF",
    "-DNIMRTC_PLUGINS_DAV1D=OFF",
    "-DNIMRTC_VENDORED_SVT_AV1=OFF",
]

# The submodule paths whose plugins the `hw-e2e` build leaves off.  A
# partial-clone store for any of these can be skipped without changing
# what the measurement measures.
PLUGIN_DISABLED_SUBMODULES = {
    "src/third_party/openh264/src",   # NIMRTC_PLUGINS_OPENH264=OFF
    "src/third_party/dav1d/src",       # NIMRTC_PLUGINS_DAV1D=OFF
    "src/third_party/svt-av1/src",     # NIMRTC_VENDORED_SVT_AV1=OFF
}


def _run(args, cwd=None, check=False):
    proc = subprocess.run(
        args, cwd=str(cwd) if cwd else None, capture_output=True,
        text=True, errors="replace")
    if check and proc.returncode != 0:
        raise SystemExit(
            f"failed: {' '.join(args)}\n{proc.stdout}\n{proc.stderr}")
    return proc


def _local_store(path: str) -> Path:
    """The main repo's object store for the submodule at `path`."""
    return REPO_ROOT / ".git" / "modules" / path


def _is_partial_clone(store: Path) -> bool:
    """Whether `store` is a *partial* clone (a promisor remote).

    A submodule cloned with `--filter=blob:none` holds the commits but not
    the blobs, and fetches the missing blobs on demand from a promisor
    remote.  Cloning **from** such a store does not work offline: the
    clone asks the store for blobs it does not have, the store tries to
    fetch them over the network, and the clone dies with "possible
    repository corruption on the remote side".

    Two submodules in this repo are in that state upstream (`openh264`
    and `svt-av1`), so the failure is expected rather than a defect --
    but it still has to be *reported* as what it is, instead of as a
    bare "FAILED to pin" that reads like the measurement is broken.
    """
    if not store.is_dir():
        return False
    # Ask git where the git dir is, rather than assuming `HEAD` sits at
    # the top of `store`: for a submodule under `.git/modules/` the store
    # *is* the git dir, but for a plain checkout it is `<store>/.git`.
    probe = _run(["git", "-C", str(store), "rev-parse", "--git-dir"])
    if probe.returncode != 0:
        return False
    gitdir = Path(probe.stdout.strip())
    if not gitdir.is_absolute():
        gitdir = (store / gitdir).resolve()
    if not (gitdir / "HEAD").exists():
        return False
    out = _run(["git", "-C", str(store), "config", "--get",
                "remote.origin.promisor"])
    return out.returncode == 0 and out.stdout.strip() == "true"


def _gitlink_commits(root: Path) -> dict:
    """The commit each submodule is pinned to, by the parent's index."""
    out = _run(["git", "-C", str(root), "ls-files", "-s",
                GITLINK_PREFIX])
    pinned = {}
    for line in out.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 4 and parts[0] == "160000":
            pinned[parts[3]] = parts[1]
    return pinned


def _point_urls_at_local_stores(worktree: Path) -> int:
    """Redirect each submodule's URL at the main repo's object store.

    The upstream URLs are ssh/https.  Cloning thirteen submodules over
    the network just to record one measurement is wasteful when every
    object store is already local -- and on a machine without an ssh
    key it does not work at all.
    """
    cfg = configparser.ConfigParser()
    cfg.read(REPO_ROOT / ".gitmodules", encoding="utf-8")
    redirected = 0
    for section in cfg.sections():
        name = section.split('"')[1]
        path = cfg[section].get("path", "").strip()
        if not path:
            continue
        store = _local_store(path)
        if not (store / "HEAD").exists():
            continue
        _run(["git", "-C", str(worktree), "config",
              f"submodule.{name}.url", str(store)])
        redirected += 1
    return redirected


def _restore_checkout(sub: Path, want: str) -> bool:
    """Pin `sub` to `want` and make its index agree.

    Two artefacts of cloning from a local object store have to be
    undone:

    * the working tree may be **empty** (the clone populated the index
      but not the files), and
    * the index may hold every file as a **staged addition**, because
      there is no commit for it to be compared against.

    Both are fixed by resetting the submodule to the pinned commit and
    then re-pointing the index at it.  `git reset` (without `--hard`)
    touches only the index, so the working tree -- which is already
    correct -- is left alone.
    """
    # A clone whose working tree is empty: restore it.
    try:
        entries = [e for e in sub.iterdir() if e.name != ".git"]
    except OSError:
        return False
    if not entries:
        _run(["git", "-C", str(sub), "reset", "-q", "--hard", "HEAD"])

    result = _run(["git", "-C", str(sub), "reset", "-q", "--hard", want])
    if result.returncode != 0:
        # The object may live only in the main repo's store -- add it
        # as an alternate (a *read* of that store; nothing is copied
        # into it and nothing is written back) and retry.
        dotgit = sub / ".git"
        if dotgit.is_file():
            raw = dotgit.read_text(encoding="utf-8", errors="replace")
            raw = raw.strip().split(":", 1)[-1].strip()
            gitdir = Path(raw)
            if not gitdir.is_absolute():
                gitdir = (sub / gitdir).resolve()
            alt = gitdir / "objects" / "info" / "alternates"
            alt.parent.mkdir(parents=True, exist_ok=True)
            alt.write_bytes(
                str((_local_store(_rel_to_parent(sub)) / "objects").resolve())
                .encode("utf-8") + b"\n")
            result = _run(["git", "-C", str(sub), "reset", "-q", "--hard",
                           want])
    if result.returncode != 0:
        return False

    # The index still holds every file as a staged addition.
    _run(["git", "-C", str(sub), "reset", "-q", want])
    return True


def _rel_to_parent(sub: Path) -> str:
    return sub.relative_to(REPO_ROOT).as_posix()


def _materialise_submodules(worktree: Path) -> dict:
    """Check out every submodule, pinned to the commit the parent records."""
    redirected = _point_urls_at_local_stores(worktree)
    _run(["git", "-C", str(worktree), "-c", "protocol.file.allow=always",
          "submodule", "update", "--init", "--recursive"])

    pinned = _gitlink_commits(worktree)
    status = _run(["git", "-C", str(worktree), "submodule", "status"])

    report = {"redirected": redirected, "pinned": [], "failed": [],
              "partial": []}
    for line in status.stdout.splitlines():
        if not line.strip():
            continue
        path = line[1:].split(" ", 1)[1].split(" (")[0]
        sub = worktree / path
        if not sub.is_dir():
            continue
        want = pinned.get(path)
        if not want:
            continue
        if _restore_checkout(sub, want):
            report["pinned"].append(path)
        elif _is_partial_clone(_local_store(path)):
            # The local store is a partial clone, so it cannot serve the
            # blobs this submodule needs.  Expected upstream, and harmless
            # for the measurement: the `hw-e2e` build disables exactly
            # the plugins these two back.
            report["partial"].append(path)
        else:
            report["failed"].append(path)
    return report


def _copy_records(src_dir: Path, dst_dir: Path) -> int:
    """Copy the measured records from `src_dir` into the archive `dst_dir`.

    The archive is **appended** to, not replaced: the earlier records
    are the history the summary window is computed from.
    """
    dst_dir.mkdir(parents=True, exist_ok=True)
    copied = 0
    for src in sorted(src_dir.glob("*.jsonl")):
        dst = dst_dir / src.name
        existing = []
        if dst.exists():
            existing = [l for l in
                        dst.read_text(encoding="utf-8").splitlines()
                        if l.strip()]
        seen = set()
        for line in existing:
            try:
                entry = json.loads(line)
            except json.JSONDecodeError:
                continue
            seen.add((entry.get("git_commit"), entry.get("timestamp_utc")))
        for line in src.read_text(encoding="utf-8").splitlines():
            if not line.strip():
                continue
            try:
                entry = json.loads(line)
            except json.JSONDecodeError:
                continue
            key = (entry.get("git_commit"), entry.get("timestamp_utc"))
            if key in seen:
                continue
            existing.append(line)
            seen.add(key)
            copied += 1
        dst.write_text("\n".join(existing) + "\n", encoding="utf-8")
    return copied


def measure(commit: str, worktree: Path, config: str, keep: bool) -> int:
    """Run the whole measurement.  Returns a process exit code."""
    if worktree.exists():
        _run(["git", "-C", str(REPO_ROOT), "worktree", "remove",
              str(worktree), "--force"])

    print(f"worktree: {worktree} at {commit}")
    _run(["git", "-C", str(REPO_ROOT), "worktree", "add", str(worktree),
          "--detach", commit], check=True)

    try:
        print("materialising the submodules")
        report = _materialise_submodules(worktree)
        for path in report["pinned"]:
            print(f"  pinned {path}")
        for path in report["partial"]:
            print(f"  skipped {path} -- its local store is a partial clone "
                  "(no blobs); the hw-e2e build disables this plugin")
        for path in report["failed"]:
            print(f"  FAILED to pin {path}")

        print("applying the ADR-082 GmSSL patch")
        _run([sys.executable, "tools/apply_gmssl_patches.py"],
             cwd=worktree)

        state = _run(["git", "-C", str(worktree), "status", "--porcelain"])
        print(f"tree state: {state.stdout.strip() or '(clean)'}")

        print("configuring and building hw-e2e")
        result = _run([
            "cmake", "-S", ".", "-B", "build",
            "-G", "Visual Studio 17 2022", "-A", "x64",
            *HW_E2E_CMAKE_FLAGS,
        ], cwd=worktree)
        if result.returncode != 0:
            print(result.stdout[-2000:])
            print(result.stderr[-2000:])
            print("configure failed")
            return 1
        result = _run(["cmake", "--build", "build", "--config", config,
                       "--target", "hw-e2e", "--", "/m:4"], cwd=worktree)
        if result.returncode != 0:
            print(result.stdout[-3000:])
            print("build failed")
            return 1

        print("measuring")
        result = _run([sys.executable, "tools/run_hardware_e2e.py",
                       "--binary", f"build/examples/{config}/hw-e2e.exe",
                       "--require-hardware"], cwd=worktree)
        print(result.stdout.strip())
        if result.returncode != 0:
            print(result.stderr.strip())
            print("the hardware measurement failed")
            return result.returncode

        copied = _copy_records(worktree / "build" / "hardware",
                               REPO_ROOT / "build" / "hardware")
        print(f"copied {copied} record(s) into build/hardware")
        return 0
    finally:
        if not keep:
            print("removing the worktree")
            _run(["git", "-C", str(REPO_ROOT), "worktree", "remove",
                  str(worktree), "--force"])


def self_test() -> int:
    """Pin the behaviour that matters, without touching the tree.

    The assertions are about the *mechanism*:

    * the archive copy is **additive** and **idempotent** -- copying
      the same record twice does not duplicate it;
    * a record is identified by (commit, timestamp), so a re-measurement
      on the same commit is kept as a separate record.
    """
    failures = 0

    def check(condition: bool, label: str) -> None:
        nonlocal failures
        if condition:
            print(f"[OK  ] {label}")
        else:
            print(f"[FAIL] {label}")
            failures += 1

    # 1. The gitlink reader sees the pinned commits.
    pinned = _gitlink_commits(REPO_ROOT)
    check(bool(pinned),
          "the parent's index records submodule gitlinks")
    check(all(len(sha) == 40 for sha in pinned.values()),
          "every recorded pin is a full SHA")

    # 2. The archive copy is additive and idempotent.
    import tempfile
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        src = root / "src"
        dst = root / "dst"
        src.mkdir()
        record = {"git_commit": "a" * 40,
                  "timestamp_utc": "2026-12-07T00:00:00Z",
                  "status": "PASS"}
        (src / "windows-2026-12-07.jsonl").write_text(
            json.dumps(record) + "\n", encoding="utf-8")

        copied = _copy_records(src, dst)
        check(copied == 1,
              "a new record is copied into the archive")
        copied_again = _copy_records(src, dst)
        check(copied_again == 0,
              "copying the same record again copies nothing")
        lines = (dst / "windows-2026-12-07.jsonl").read_text(
            encoding="utf-8").splitlines()
        check(len(lines) == 1,
              "the archive holds the record exactly once")

    # 3. A record with a different timestamp on the same commit is a
    #    separate record -- a re-measurement is not a duplicate.
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        src = root / "src"
        dst = root / "dst"
        src.mkdir()
        for stamp in ("2026-12-07T00:00:00Z", "2026-12-07T01:00:00Z"):
            with (src / "windows-2026-12-07.jsonl").open(
                    "a", encoding="utf-8") as handle:
                handle.write(json.dumps({
                    "git_commit": "a" * 40, "timestamp_utc": stamp,
                    "status": "PASS"}) + "\n")
        _copy_records(src, dst)
        _copy_records(src, dst)
        lines = (dst / "windows-2026-12-07.jsonl").read_text(
            encoding="utf-8").splitlines()
        check(len(lines) == 2,
              "two measurements of the same commit are two records")

    # 4. A *partial* clone store is recognised as such.  Two submodules
    #    in this repo are partial clones upstream, so their stores hold
    #    no blobs and cannot be cloned from offline.  The tool has to
    #    tell that case apart from a genuine pin failure: the first is
    #    expected (the `hw-e2e` build disables those plugins), the
    #    second would mean the measurement ran on the wrong tree.
    import tempfile
    with tempfile.TemporaryDirectory() as tmp:
        store = Path(tmp) / "store"
        store.mkdir()
        _run(["git", "-C", str(store), "init", "-q"])

        check(not _is_partial_clone(store),
              "a plain store is not reported as a partial clone")

        _run(["git", "-C", str(store), "config", "remote.origin.promisor",
              "true"])
        check(_is_partial_clone(store),
              "a promisor store is recognised as a partial clone")

        _run(["git", "-C", str(store), "config", "--unset",
              "remote.origin.promisor"])
        check(not _is_partial_clone(store),
              "clearing the promisor flag makes it a plain store again")

    # 5. The real repo's stores: every partial one must be a submodule
    #    the `hw-e2e` build switches off, so skipping it cannot change
    #    what the measurement measures.
    partial = {p for p in _gitlink_commits(REPO_ROOT)
               if _is_partial_clone(_local_store(p))}
    check(partial <= PLUGIN_DISABLED_SUBMODULES,
          "every partial-clone submodule is one the hw-e2e build disables "
          f"(found: {sorted(partial)})")

    # 6. The disabled-submodule list and the CMake flags that justify it
    #    are kept in step: each entry names a plugin the build really
    #    does switch off.  A list maintained separately is a list that
    #    drifts, and a drift here would mean a skipped submodule whose
    #    plugin was in fact compiled in.
    flags = " ".join(HW_E2E_CMAKE_FLAGS)
    for path, option in (
        ("src/third_party/openh264/src", "NIMRTC_PLUGINS_OPENH264=OFF"),
        ("src/third_party/dav1d/src", "NIMRTC_PLUGINS_DAV1D=OFF"),
        ("src/third_party/svt-av1/src", "NIMRTC_VENDORED_SVT_AV1=OFF"),
    ):
        check(path in PLUGIN_DISABLED_SUBMODULES,
              f"{path} is listed as disabled")
        check(option in flags,
              f"the build really passes {option}")

    print(f"self-test: {failures} failure(s)")
    return 1 if failures else 0


def main() -> int:
    parser = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--commit", default="HEAD",
                        help="the commit to measure on (default: HEAD)")
    parser.add_argument("--worktree", default=r"D:\MyOpen\_wthw",
                        help="where the throwaway worktree is put")
    parser.add_argument("--config", default="Release",
                        help="the CMake configuration to build (default: Release)")
    parser.add_argument("--keep", action="store_true",
                        help="keep the worktree for inspection")
    parser.add_argument("--self-test", action="store_true",
                        help="run the built-in self-test and exit")
    args = parser.parse_args()

    if args.self_test:
        return self_test()

    return measure(args.commit, Path(args.worktree), args.config, args.keep)


if __name__ == "__main__":
    sys.exit(main())
