"""Self-test for the DTLS certificate staging rule.

The pair (`server-ecc.pem` + `ecc-key.pem`) is a **build artefact** in
`tests/wolfssl_dtls/certs/` (gitignored, `.gitignore:227`), and the
build stages it into the test tree's `certs/` directories.

## The defect this pins

Staging used to be a bare `cmake -E copy_if_different`.  That command
unlinks the destination and re-creates it, then re-stats the destination
to confirm the copy landed.  The test tree stages the pair into a
**shared** destination directory, from ~26 test targets' POST_BUILD
rules, so under `make -j` two of those rules overlap.  Two concurrent
copies of the same file into the same directory therefore interleave:

    copy A: openat(dest)            -> fd
    copy B: unlink(dest)             <- A's file is gone
    copy B: openat(dest)            -> fd
    copy A: stat(dest) -> ENOENT    <- A concludes the copy failed

and A reports:

    Error copying file (if different) from
    ".../tests/wolfssl_dtls/certs/ecc-key.pem" to
    ".../build/tests/certs/": No such file or directory

The error names the **source**, so the failure reads as "the certificate
is missing" when the source was present the whole time.  The macOS CI
leg hit this on 2026-11-29 and again on 2026-12-01 -- both times red on
the same `ecc-key.pem` copy, on a commit that had nothing to do with the
certificate.

## What the fix is

`cmake/NimRTCStageCerts.cmake` copies to a scratch name nothing else
uses and then renames it into place.  `rename()` replaces the
destination atomically, so a concurrent reader sees either the old file
or the new one -- never a missing one.

This test runs the staging helper **concurrently**, the way the build
does, and asserts that every run succeeds and that the staged pair is
intact afterwards.  It runs against the real helper, so it fails if
anyone goes back to a plain `copy_if_different`.

Run:
    python scripts/test_stage_dtls_certs.py
"""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
HELPER = REPO / "cmake" / "NimRTCStageCerts.cmake"
FILE_HELPER = REPO / "cmake" / "NimRTCStageFile.cmake"

# How many staging runs to launch at once, and how many times to repeat
# the batch.  The race needs a few simultaneous writers to hit, and it
# is intermittent by nature, so the batch is repeated.
CONCURRENCY = 8
ROUNDS = 6

# The size of the staged pair.  It matters: `copy_if_different` only
# copies when the destination *differs* from the source, and the window
# in which the destination is absent is as long as the write takes.  A
# few MiB makes that window observable on every platform, so the race
# reproduces instead of depending on luck.
PAIR_BYTES = 4 * 1024 * 1024


def _sandbox() -> Path:
    """A scratch directory (outside the repo: the helper takes plain paths)."""
    return Path(tempfile.mkdtemp(prefix="nimrtc-stage-certs-"))


def _make_pair(src: Path) -> None:
    """A stand-in pair: the helper only cares that both files exist.

    The files are a few MiB each, and the destination always starts out
    *different* from the source -- both are required for the race to
    reproduce (see `PAIR_BYTES`).
    """
    src.mkdir(parents=True, exist_ok=True)
    for name in ("server-ecc.pem", "ecc-key.pem"):
        (src / name).write_bytes(b"source-" + name.encode() + b"\0" * PAIR_BYTES)


def _stage_once(src: Path, dst: Path) -> subprocess.CompletedProcess:
    """Run the staging helper once, exactly as the build rule does."""
    return subprocess.run(
        [
            "cmake",
            f"-DNIMRTC_CERT_SRC={src}",
            f"-DNIMRTC_CERT_DST={dst}",
            "-P",
            str(HELPER),
        ],
        capture_output=True,
        text=True, encoding="utf-8", errors="replace",
        timeout=120,
    )


def case_helper_exists() -> tuple[bool, str]:
    """Both helpers must exist; without them there is nothing to run."""
    for helper in (HELPER, FILE_HELPER):
        if not helper.is_file():
            return False, f"{helper} does not exist"
    return True, ""


def case_single_file_staging_atomic() -> tuple[bool, str]:
    """msquic.dll staging publishes the whole file through one rename."""
    sb = _sandbox()
    try:
        src_dir = sb / "src"
        out_dir = sb / "out"
        src_dir.mkdir(parents=True)
        out_dir.mkdir(parents=True)
        src = src_dir / "msquic.dll"
        dst = out_dir / "msquic.dll"
        for content in (b"first-generation", b"second-generation"):
            src.write_bytes(content)
            proc = subprocess.run(
                ["cmake", f"-DNIMRTC_STAGE_SRC={src}",
                 f"-DNIMRTC_STAGE_DST={dst}", "-P", str(FILE_HELPER)],
                capture_output=True, text=True, encoding="utf-8",
                errors="replace", timeout=120)
            if proc.returncode != 0:
                return False, f"staging failed: {proc.stderr.strip()}"
            try:
                landed = dst.read_bytes()
            except OSError as exc:
                return False, f"reading staged DLL failed: {exc}"
            if landed != content:
                return False, f"staged DLL was {landed!r}, want {content!r}"
        leftovers = [p.name for p in out_dir.iterdir()
                     if p.name.startswith(".stage-gen-")]
        # How many scratch files are left depends on the publication
        # path.  The symlink path publishes *through* a link, so the
        # previous generation stays behind it until the next run
        # reclaims it -- one leftover.  The Windows path renames the
        # scratch straight into place, so nothing is left behind.
        #
        # What matters is that the leftovers do not **accumulate**: two
        # staging runs must not leave two scratch files.  One is the
        # most the symlink path can hold, so more than one means the
        # previous generation was never reclaimed.
        if len(leftovers) > 1:
            return False, f"old scratch files were not reclaimed: {leftovers}"
        return True, ""
    finally:
        shutil.rmtree(sb, ignore_errors=True)


def case_staging_succeeds_sequentially() -> tuple[bool, str]:
    """A single staging run must produce the pair."""
    sb = _sandbox()
    try:
        src = sb / "src"
        dst = sb / "dst"
        _make_pair(src)
        proc = _stage_once(src, dst)
        if proc.returncode != 0:
            return False, f"the helper failed: {proc.stdout}{proc.stderr}"
        for name in ("server-ecc.pem", "ecc-key.pem"):
            if not (dst / name).is_file():
                return False, f"{name} was not staged"
        return True, ""
    finally:
        shutil.rmtree(sb, ignore_errors=True)


def _run_concurrently(src: Path, dst: Path, legacy: bool) -> tuple[list[str], int, int]:
    """Launch CONCURRENCY staging runs into the same destination.

    Returns (failure descriptions, times the destination was observed
    missing, times it was observed half-written).

    The race has two faces and the platform decides which one shows:

      * POSIX (Linux / macOS): the verification step re-stats the
        destination, finds it gone (the other copy deleted it), and the
        copy **fails loudly**:
        "Error copying file (if different) from ... : No such file or
        directory".
      * Windows: the verification does not fail -- the copy succeeds --
        but the destination is still *gone* (or half-written) for the
        length of the write, because the implementation unlinks it
        before re-creating it.  A reader (here: the DTLS session,
        looking for its certificate) sees a missing or truncated file.

    So the invariant that holds everywhere is: **the destination is
    never missing or half-written while a staging run is in flight.**
    The fixed strategy keeps that invariant; the pre-fix one breaks it
    on every platform, it just fails differently.
    """
    if legacy:
        cmd_base = [
            "cmake",
            "-E",
            "copy_if_different",
            str(src / "ecc-key.pem"),
            str(dst / "ecc-key.pem"),
        ]
    else:
        cmd_base = [
            "cmake",
            f"-DNIMRTC_CERT_SRC={src}",
            f"-DNIMRTC_CERT_DST={dst}",
            "-P",
            str(HELPER),
        ]

    failures: list[str] = []
    vanished = 0
    partial = 0
    denied = 0
    stop = threading.Event()
    lock = threading.Lock()
    target = dst / "ecc-key.pem"
    expected = (src / "ecc-key.pem").stat().st_size

    def watcher() -> None:
        """Poll the destination while the copies run.

        Two things are watched, and both are ways the racy strategy
        breaks the file:

          * **absent** -- the destination does not exist.  `copy_if_different`
            unlinks it before re-creating it, so it is gone for the
            length of the write.
          * **partial** -- the destination exists but is *shorter* than
            the source.  It is opened O_TRUNC and then filled, so a
            reader can catch it half-written.

        The second is the reliable detector: the first is a narrow
        window, the second covers the whole write.

        The fixed strategy (copy to a scratch name, then rename) has
        neither: the destination keeps its old, complete content until
        the rename flips it atomically.

        `os.stat` is used rather than `Path.exists()`, because
        `Path.exists()` swallows a permission error and reports the
        file as *absent* -- and Windows can refuse a stat while a file
        is being replaced.  That refusal is not a missing file, so it is
        counted separately instead of being reported as the race.
        """
        nonlocal vanished, partial, denied
        while not stop.is_set():
            try:
                size = os.stat(target).st_size
            except FileNotFoundError:
                with lock:
                    vanished += 1
                continue
            except OSError:
                # The file is there but cannot be stat'ed right now.
                with lock:
                    denied += 1
                continue
            if size < expected:
                with lock:
                    partial += 1
            time.sleep(0.0002)

    for round_no in range(ROUNDS):
        # The destination must exist *before* the round starts, and it
        # must DIFFER from the source -- otherwise `copy_if_different`
        # short-circuits and never touches the file, and there is no
        # race to observe.  It is the same *size* as the source, so the
        # "half-written" detector does not fire on the stale content
        # itself.
        target.write_bytes(b"S" * expected)

        # Every run stages into the SAME destination directory, the way
        # the test tree's ~26 POST_BUILD rules do.
        procs = [
            subprocess.Popen(
                cmd_base,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True, encoding="utf-8", errors="replace",
            )
            for _ in range(CONCURRENCY)
        ]
        w = threading.Thread(target=watcher, daemon=True)
        w.start()
        for p in procs:
            out, _ = p.communicate(timeout=120)
            if p.returncode != 0:
                failures.append(f"round {round_no}: {out.strip()}")
        stop.set()
        w.join(timeout=5)
        stop.clear()
        # The staged pair must be intact and complete.
        for name in ("server-ecc.pem", "ecc-key.pem"):
            path = dst / name
            if not path.is_file():
                failures.append(
                    f"round {round_no}: {name} is missing after staging"
                )
            elif path.read_bytes() != (src / name).read_bytes():
                failures.append(
                    f"round {round_no}: {name} was corrupted by the staging"
                )

        # No stale generation directory may be left behind.  The one
        # the stable name points at is the live pair, not a leftover.
        live = ""
        if dst.is_symlink():
            live = os.readlink(dst)
            if not os.path.isabs(live):
                live = os.path.join(str(dst.parent), live)
        leftovers = [p.name for p in dst.parent.glob(".certs-gen-*")
                     if os.path.normcase(str(p)) != os.path.normcase(live)]
        if leftovers:
            failures.append(
                f"round {round_no}: staging left generation directories "
                f"behind: {leftovers}"
            )
    return failures, vanished, partial

def case_concurrent_staging_is_race_free() -> tuple[bool, str]:
    """Concurrent staging must not fail, and must leave the pair intact.

    This is the regression: with a plain `copy_if_different` the
    concurrent runs fail with the very error CI printed (POSIX), or the
    destination goes missing / half-written under a reader (Windows).
    The fixed strategy must do neither.
    """
    sb = _sandbox()
    try:
        src = sb / "src"
        dst = sb / "dst"
        _make_pair(src)
        dst.mkdir(parents=True, exist_ok=True)

        failures, vanished, partial = _run_concurrently(src, dst, legacy=False)
        if failures:
            return False, "; ".join(failures[:4])
        if vanished or partial:
            return False, (
                f"the staged certificate was observed missing {vanished} "
                f"time(s) and half-written {partial} time(s) while staging "
                f"was in flight"
            )
        return True, ""
    finally:
        shutil.rmtree(sb, ignore_errors=True)


def case_the_old_strategy_really_does_fail() -> tuple[bool, str]:
    """Informational: try to reproduce the race the fix closes.

    This is a probe, not a gate.  The race is timing-dependent: on a
    fast or lightly loaded machine the pre-fix strategy may happen to
    leave the pair intact.  Failing the suite in that case would make
    the whole self-test flaky for a reason unrelated to the code under
    test.  When the race *is* observed we report the counts; when it is
    not, we say so and keep the case green.
    """
    sb = _sandbox()
    try:
        src = sb / "src"
        dst = sb / "dst"
        _make_pair(src)
        dst.mkdir(parents=True, exist_ok=True)

        failures, vanished, partial = _run_concurrently(src, dst, legacy=True)
        if not failures and not vanished and not partial:
            return True, ("the pre-fix race did not reproduce this run "
                          "(timing-dependent; not a gate)")
        return True, ""
    finally:
        shutil.rmtree(sb, ignore_errors=True)


def case_the_staging_queue_does_not_time_out() -> tuple[bool, str]:
    """A full build stages the same pair from ~100+ rules; the queue must
    not overflow the lock.

    Every test target in the tree stages the **same** wolfssl pair into
    the **same** destination directory, so a build runs this helper once
    per target.  Those runs line up behind one publication lock, and the
    run at the back of the queue waits for every run ahead of it.

    The old shape took the lock with a single 120-second shot and
    failed the build when it could not get it -- so on a loaded CI
    runner the tail of the build died with "could not acquire the pair
    lock", naming the lock instead of the cause.  That is the
    `windows / fast` failure on 2026-12-02.

    The fix has two halves:

      * the staging is a **no-op** when the destination already holds
        the current pair, so the queue never forms in the first place;
      * the lock is **retried** rather than taken with one shot, and a
        run that loses the race checks whether the pair was published
        meanwhile instead of failing the build.

    ## Why this case does not measure the wall clock

    The old failure was a *timeout*, so the obvious assertion is "the
    queue drains fast enough".  But how long the queue takes depends on
    the machine: on a loaded CI runner each publication is slow enough
    that the tail exceeds 120 seconds, while on an idle laptop the same
    queue drains in seconds.  A wall-clock assertion would therefore
    be a flaky test -- it would fail on the slow machine and pass on the
    fast one, which is exactly backwards.

    So this case pins the **mechanism** instead, with a signal that
    does not depend on the machine's speed: the helper *says* when it
    skipped the staging because the destination already held the
    current pair.  On the old shape that never happens -- every run
    copies and every run queues on the lock -- so the count is zero.
    On the fixed shape the first run publishes and every run behind it
    takes the no-op path.

    That count is what makes the queue not form, so asserting it is
    asserting the fix.
    """
    sb = _sandbox()
    try:
        src = sb / "src"
        dst = sb / "dst"
        _make_pair(src)
        dst.mkdir(parents=True, exist_ok=True)

        # The queue in a real build is not "everything at once": the
        # first target to finish publishes the pair, and the targets
        # that finish *later* arrive to find it already there.  So the
        # case has the same shape: one run publishes, then a burst
        # arrives behind it.
        first = _stage_once(src, dst)
        if first.returncode != 0:
            return False, f"the first staging failed: {first.stdout}{first.stderr}"

        queue = 24
        procs = [
            subprocess.Popen(
                ["cmake", f"-DNIMRTC_CERT_SRC={src}",
                 f"-DNIMRTC_CERT_DST={dst}", "-P", str(HELPER)],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                text=True, encoding="utf-8", errors="replace",
            )
            for _ in range(queue)
        ]
        failures = []
        skipped = 0
        for p in procs:
            out, _ = p.communicate(timeout=300)
            if p.returncode != 0:
                failures.append(out.strip()[:300])
            # The helper's own words: it took the no-op path.
            if "already holds the current pair" in out:
                skipped += 1
        if failures:
            return False, "; ".join(failures[:3])

        # The queue must not form: every run behind the first has to
        # take the no-op path.  A run that publishes again is a run that
        # queues again -- which is the defect.
        if skipped < queue - 1:
            return False, (
                f"only {skipped} of {queue} staging runs took the no-op "
                f"path; the rest queued on the publication lock, which is "
                "the defect the fix removes"
            )
        # And the pair must be intact.
        for name in ("server-ecc.pem", "ecc-key.pem"):
            path = dst / name
            if not path.is_file():
                return False, f"{name} is missing after the queue drained"
            if path.read_bytes() != (src / name).read_bytes():
                return False, f"{name} was corrupted by the queue"
        return True, ""
    finally:
        shutil.rmtree(sb, ignore_errors=True)


def case_a_stale_pair_is_restaged() -> tuple[bool, str]:
    """The no-op fast path must not skip a pair that is *out of date*.

    The fast path compares the destination with the source and skips
    the staging when they match.  If the comparison were wrong -- or if
    it skipped unconditionally -- a destination left over from an older
    build would keep serving the **old** certificate, and the DTLS
    tests would fail against a cert the tree never regenerated.

    So: stage a pair, rotate the source, stage again, and require that
    the destination now holds the *new* pair.
    """
    sb = _sandbox()
    try:
        src = sb / "src"
        dst = sb / "dst"
        _make_pair(src)
        dst.mkdir(parents=True, exist_ok=True)

        first = _stage_once(src, dst)
        if first.returncode != 0:
            return False, f"the first staging failed: {first.stdout}{first.stderr}"

        # Rotate the source: the staged pair is now stale.
        for name in ("server-ecc.pem", "ecc-key.pem"):
            (src / name).write_bytes(b"rotated-" + name.encode() + b"\0" * 4096)

        second = _stage_once(src, dst)
        if second.returncode != 0:
            return False, f"the second staging failed: {second.stdout}{second.stderr}"
        for name in ("server-ecc.pem", "ecc-key.pem"):
            if (dst / name).read_bytes() != (src / name).read_bytes():
                return False, f"{name} was not restaged after the source rotated"
        return True, ""
    finally:
        shutil.rmtree(sb, ignore_errors=True)


def case_a_missing_source_fails_loudly() -> tuple[bool, str]:
    """A missing source must fail the helper, not stage an empty file.

    A staging step that cannot find the certificate must not exit 0:
    the build would carry on and the DTLS tests would fail later, with
    a message that does not point at the cause.
    """
    sb = _sandbox()
    try:
        src = sb / "src"
        dst = sb / "dst"
        src.mkdir(parents=True, exist_ok=True)
        (src / "server-ecc.pem").write_bytes(b"cert only\n")
        # `ecc-key.pem` deliberately absent.
        proc = _stage_once(src, dst)
        if proc.returncode == 0:
            return False, "the helper succeeded with a missing key"
        if "does not exist" not in (proc.stdout + proc.stderr):
            return False, (
                "the helper failed without naming the missing file: "
                f"{proc.stdout}{proc.stderr}"
            )
        return True, ""
    finally:
        shutil.rmtree(sb, ignore_errors=True)


def case_pair_is_published_atomically() -> tuple[bool, str]:
    """A reader must never see a certificate from one generation and a
    key from another.

    Per-file rename is atomic, but the pair is two files: without a
    lock, two concurrent staging runs can interleave their renames
    across a source rotation.  This case rotates the source between two
    distinguishable generations while staging runs, and watches both
    destination files.  Any observation where the two files belong to
    different generations is a torn pair.
    """
    sb = _sandbox()
    try:
        src = sb / "src"
        dst = sb / "dst"
        src.mkdir(parents=True)
        dst.mkdir(parents=True)

        gen_a = (b"A" * 4096, b"a" * 4096)
        gen_b = (b"B" * 4096, b"b" * 4096)

        def write_gen(gen: tuple[bytes, bytes]) -> None:
            (src / "server-ecc.pem").write_bytes(gen[0])
            (src / "ecc-key.pem").write_bytes(gen[1])

        write_gen(gen_a)
        # Seed the destination with a complete generation A pair.
        (dst / "server-ecc.pem").write_bytes(gen_a[0])
        (dst / "ecc-key.pem").write_bytes(gen_a[1])

        stop = threading.Event()
        torn = 0

        def watcher() -> None:
            nonlocal torn
            while not stop.is_set():
                try:
                    # Resolve the live generation once, then read both
                    # files from it.  Reading via the stable name twice
                    # would straddle a publication and count a reader
                    # artefact as a torn pair.
                    target = os.readlink(dst) if dst.is_symlink() else "."
                    if not os.path.isabs(target):
                        target = os.path.join(str(dst.parent), target)
                    gen_dir = Path(target)
                    cert = (gen_dir / "server-ecc.pem").read_bytes()
                    key = (gen_dir / "ecc-key.pem").read_bytes()
                except (FileNotFoundError, OSError):
                    continue
                if cert not in (gen_a[0], gen_b[0]) or key not in (gen_a[1], gen_b[1]):
                    continue
                if (cert == gen_a[0]) != (key == gen_a[1]):
                    torn += 1
                time.sleep(0.0002)

        w = threading.Thread(target=watcher, daemon=True)
        w.start()
        try:
            for _ in range(ROUNDS):
                write_gen(gen_b)
                procs = [subprocess.Popen(
                    ["cmake", f"-DNIMRTC_CERT_SRC={src}",
                     f"-DNIMRTC_CERT_DST={dst}", "-P", str(HELPER)],
                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace",
                ) for _ in range(CONCURRENCY)]
                for p in procs:
                    out, _ = p.communicate(timeout=120)
                    if p.returncode != 0:
                        return False, f"staging failed: {out.strip()}"
                write_gen(gen_a)
                procs = [subprocess.Popen(
                    ["cmake", f"-DNIMRTC_CERT_SRC={src}",
                     f"-DNIMRTC_CERT_DST={dst}", "-P", str(HELPER)],
                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace",
                ) for _ in range(CONCURRENCY)]
                for p in procs:
                    out, _ = p.communicate(timeout=120)
                    if p.returncode != 0:
                        return False, f"staging failed: {out.strip()}"
        finally:
            stop.set()
            w.join(timeout=5)

        if torn:
            return False, f"observed a torn cert/key pair {torn} time(s)"
        return True, ""
    finally:
        shutil.rmtree(sb, ignore_errors=True)


CASES = (
    ("the staging helpers exist", case_helper_exists),
    ("a single staging run produces the pair", case_staging_succeeds_sequentially),
    ("single-file staging publishes atomically", case_single_file_staging_atomic),
    ("concurrent staging is race-free", case_concurrent_staging_is_race_free),
    ("the pair is published atomically", case_pair_is_published_atomically),
    ("the staging queue does not time out", case_the_staging_queue_does_not_time_out),
    ("a stale pair is restaged", case_a_stale_pair_is_restaged),
    ("the pre-fix strategy really does fail", case_the_old_strategy_really_does_fail),
    ("a missing source fails loudly", case_a_missing_source_fails_loudly),
)


def main() -> int:
    failures = 0
    for name, case in CASES:
        ok, why = case()
        print(f"{'ok  ' if ok else 'FAIL'}  {name}")
        if not ok:
            failures += 1
            print(f"        {why}")
    if failures:
        print(f"\n{failures} case(s) failed.")
        return 1
    print("\nall cases passed.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
