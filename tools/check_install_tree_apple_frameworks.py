#!/usr/bin/env python3
"""check_install_tree_apple_frameworks.py — the Apple frameworks the
install tree's link line must carry.

`check_install_tree_vendor_closure.py` proves that every vendored
archive a module links PRIVATE ends up **installed** and **chained**.
It says nothing about the **system frameworks** those archives
reference — and a static archive keeps the object code but *not* the
link properties, so the framework names vanish from the installed
bundle's link line exactly the way a Windows SDK import library does.

The hole this tool exists for (found by the macOS leg of PR #217,
2026-12-08): the installed config's `elseif(APPLE)` branch named the
frameworks the **closure modules** need (Metal, AVFoundation, …) but
NOT the ones the **vendored archives** need.  A downstream host that
linked `nimrtc::engine` from the installed bundle got:

    ld: Undefined symbols for architecture arm64:
      "_AudioComponentFindNext", referenced from:
         _OpenAndSetupOneAudioUnit in libnimrtc_vendor_portaudio.a[15]
      "_SecCertificateCopyData", referenced from:
         _LoadSystemCaCertsMac in libwolfssl.a[37](ssl.c.o)
    ld: symbol(s) not found for architecture arm64

So this tool asks, for the Apple platform:

  1. which frameworks does each **shipped** vendored archive reference
     in its Apple branch?
  2. does the installed config's Apple branch name all of them?

The derivation is read out of the tree, not spelled out here:
`-framework <Name>` literals and `find_library(<var>_FRAMEWORK <Name>)`
calls inside an Apple branch of a vendor wrapper's CMakeLists.txt.

Condition-awareness
-------------------
A framework reference can sit behind a build option:

    if (ENABLE_SM4_CL)               # default OFF
        target_link_libraries(gmssl "-framework OpenCL")
    endif()

Naming an option-gated framework unconditionally would break a host
that lacks it; NOT naming it would leave a latent hole if the option is
ever turned on.  So the tool distinguishes:

  - a framework whose gate **defaults ON** — it is needed, so the
    config must name it (a gap is a FAIL);
  - a framework whose gate **defaults OFF** — it is not needed today,
    so its absence is reported as a NOTE, not a failure.

Option defaults are read from the vendor trees' own `option()` /
`add_option()` declarations, so a vendor that flips a default is
followed automatically.

The submodule caveat
---------------------
Several vendored trees are git submodules.  When a submodule is not
checked out, its upstream CMakeLists is not on disk, so the frameworks
it references cannot be discovered.  That is NOT a gap — it is the
"vendor tree not populated" case the sibling tool already handles —
so it is reported as a NOTE and the tool stays green.

Read-only, deterministic, no build required, no network.

Exit status: 0 = every needed framework is named by the installed
config, 1 = at least one gap.

Modes
-----
    default        the check on the repository tree.
    --self-test    build synthetic trees and assert the verdicts —
                   the tool cannot be "always green".
    --repo ROOT    repository root (default: derived from this file).
"""

import argparse
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent

CONFIG_CMAKE = "cmake/NimRTCConfig.cmake.in"
VENDOR_DIR = "src/third_party"

# The archives the bundle ships.  Read out of the installed config's
# `_nimrtc_vendor_names` list at run time — this set is only the
# FALLBACK for a tree that has no such list.
DEFAULT_SHIPPED = (
    "opus", "srtp3", "juice", "wolfssl", "msquic", "msquic_platform",
    "nimrtc_vendor_portaudio", "nimrtc_vendor_dav1d",
    "nimrtc_vendor_libsamplerate", "nimrtc_vendor_gmssl",
    "nimrtc_vendor_libvpx", "yuv", "SvtAv1Enc",
)

# Directories inside a vendor tree that never contribute objects to a
# shipped archive: upstream's own examples, tests, fuzzers, docs.
# A framework named there is not a dependency of the shipped archive.
NO_ARCHIVE_DIRS = frozenset({
    "examples", "example", "samples", "sample", "tests", "test",
    "unittest", "unittests", "fuzz", "fuzzing", "programs", "benchmark",
    "bench", "doc", "docs", "perf", "media_samples", "coverage",
    "cmake", "ci", "scripts", "tools",
})

# The name of a target/alias/install rule that provides an archive.
# Used to map an archive name to the vendor wrapper that builds it.
_TARGET_PATTERNS = (
    r"add_library\s*\(\s*%s\b",
    r"add_library\s*\(\s*[A-Za-z0-9_]+\s+ALIAS\s+%s\b",
    r"install\s*\(\s*TARGETS\s+[^\)]*\b%s\b",
    r"target_link_libraries\s*\(\s*[^\)]*\b%s\b",
    r"set_target_properties\s*\(\s*%s\b",
)


# ---------------------------------------------------------------------------
# Small helpers
# ---------------------------------------------------------------------------
def read(path: Path) -> str:
    return path.read_text(encoding="utf-8", errors="replace")


def strip_comments(text: str) -> str:
    """Drop `# ...` comments (to end of line) from CMake text."""
    return re.sub(r"#[^\n]*", "", text)


if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
if hasattr(sys.stderr, "reconfigure"):
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")


# ---------------------------------------------------------------------------
# The vendored archives the bundle ships
# ---------------------------------------------------------------------------
def shipped_archives(repo: Path):
    """The archive names the installed config chains.

    Read out of `_nimrtc_vendor_names` — the same list the config
    actually uses — so the tool follows the bundle rather than a
    hand-maintained copy of it.
    """
    cfg = repo / CONFIG_CMAKE
    if not cfg.exists():
        return list(DEFAULT_SHIPPED)
    text = strip_comments(read(cfg))
    m = re.search(r"set\s*\(\s*_nimrtc_vendor_names(.*?)\n\s*\)", text, re.S)
    if not m:
        return list(DEFAULT_SHIPPED)
    names = re.findall(r"[A-Za-z0-9_]+", m.group(1))
    return names or list(DEFAULT_SHIPPED)


# ---------------------------------------------------------------------------
# Which wrapper provides an archive
# ---------------------------------------------------------------------------
def vendor_wrappers(repo: Path):
    """The vendor wrapper directories, sorted."""
    base = repo / VENDOR_DIR
    if not base.is_dir():
        return []
    return sorted(d for d in base.iterdir() if d.is_dir())


def wrapper_for(repo: Path, archive: str):
    """The wrapper directory that builds `archive`, or None.

    Matched by TARGET name (an `add_library`, an `ALIAS`, an
    `install(TARGETS ...)`, a `target_link_libraries` or a
    `set_target_properties`), not by a directory listing: the archive
    name and the wrapper directory name are unrelated
    (`nimrtc_vendor_portaudio` lives in `portaudio/`, `yuv` in
    `libyuv/`).
    """
    for wrapper in vendor_wrappers(repo):
        for cmake in sorted(wrapper.rglob("CMakeLists.txt")):
            text = read(cmake)
            for pattern in _TARGET_PATTERNS:
                if re.search(pattern % re.escape(archive), text):
                    return wrapper
    return None


# ---------------------------------------------------------------------------
# The Apple branch of a CMake file
# ---------------------------------------------------------------------------
def apple_blocks(text: str):
    """Yield (line_number, body, header) for each Apple branch.

    An "Apple branch" is the body of an `if(APPLE)` / `elseif(APPLE)`
    / `if(... Darwin ...)` construct.  The body is taken by
    indentation: it runs until a non-blank line at the same or lower
    indentation, which is how CMake's block structure reads.
    """
    lines = strip_comments(text).split("\n")
    out = []
    for i, line in enumerate(lines):
        if not re.search(r"\b(if|elseif)\b", line):
            continue
        if not re.search(r"\bAPPLE\b|\bDarwin\b|\bdarwin\b", line):
            continue
        indent = len(line) - len(line.lstrip())
        body = []
        for j in range(i + 1, len(lines)):
            s = lines[j]
            if not s.strip():
                body.append(s)
                continue
            if len(s) - len(s.lstrip()) <= indent:
                break
            body.append(s)
        out.append((i + 1, "\n".join(body), line))
    return out


def frameworks_in(text: str):
    """The framework names a CMake fragment references."""
    out = [m.group(1) for m in re.finditer(r"-framework\s+([A-Za-z0-9_]+)", text)]
    out += [m.group(2) for m in re.finditer(
        r"find_library\s*\(\s*([A-Za-z0-9_]*_FRAMEWORK)\s+([A-Za-z0-9_]+)", text)]
    return out


# ---------------------------------------------------------------------------
# Option defaults
# ---------------------------------------------------------------------------
def option_defaults(repo: Path):
    """Every option() / add_option() default in the vendored trees.

    The value is (default, where_it_was_declared).
    """
    out = {}
    base = repo / VENDOR_DIR
    if not base.is_dir():
        return out
    for cmake in base.rglob("CMakeLists.txt"):
        text = read(cmake)
        for m in re.finditer(
                r'option\s*\(\s*([A-Za-z0-9_]+)\s+"[^"]*"\s*([A-Za-z0-9_]+)\s*\)',
                text):
            out.setdefault(m.group(1),
                           (m.group(2), cmake.relative_to(repo).as_posix()))
        for m in re.finditer(
                r'add_option\s*\(\s*"([A-Za-z0-9_]+)"\s+"[^"]*"\s*"([^"]*)"',
                text):
            out.setdefault(m.group(1),
                           (m.group(2), cmake.relative_to(repo).as_posix()))
    return out


def gate_options(text: str, defaults):
    """The options that gate the framework references in `text`.

    A gate is an `if(<OPTION>)` whose option has a known default.
    The PLATFORM conditions (`APPLE`, `CX_PLATFORM`, …) are not gates:
    the tool already looks at the Apple branch.
    """
    out = []
    for m in re.finditer(r"if\s*\(\s*([A-Za-z0-9_]+)\s*\)", text):
        name = m.group(1)
        if name in defaults and name not in out:
            out.append(name)
    return out


def option_is_on(name: str, defaults):
    """Is the option's default "on"?

    CMake's truthy spellings: ON / YES / TRUE / Y / 1.  Everything
    else is off.  An option with no known default is treated as ON —
    the conservative direction: the tool then demands the framework,
    and a missing one is a real gap.
    """
    entry = defaults.get(name)
    if entry is None:
        return True
    return entry[0].strip().upper() in ("ON", "YES", "TRUE", "Y", "1")


# ---------------------------------------------------------------------------
# The scan
# ---------------------------------------------------------------------------
def archive_frameworks(repo: Path, archive: str, defaults):
    """The Apple frameworks the archive that `archive` provides needs.

    Returns (needed, gated_off, unpopulated).

      needed        frameworks that are needed now (their gate defaults
                    ON, or they are not gated at all);
      gated_off     frameworks whose gate defaults OFF — not needed
                    today, reported as a note;
      unpopulated   True when the vendor tree is not on disk, so the
                    scan could not see anything.
    """
    wrapper = wrapper_for(repo, archive)
    if wrapper is None:
        return set(), set(), True

    # The wrapper's own CMakeLists is the file that names the target.
    # If the tree is not checked out, it is not there at all.
    candidates = []
    for cmake in sorted(wrapper.rglob("CMakeLists.txt")):
        rel = cmake.relative_to(wrapper)
        if any(p.lower() in NO_ARCHIVE_DIRS for p in rel.parts[:-1]):
            continue
        candidates.append(cmake)

    if not candidates:
        return set(), set(), True

    needed = set()
    gated_off = set()
    for cmake in candidates:
        text = strip_comments(read(cmake))
        for _lineno, body, _header in apple_blocks(text):
            refs = frameworks_in(body)
            if not refs:
                continue
            gates = gate_options(body, defaults)
            for name in refs:
                # A framework behind a gate is needed only if EVERY
                # gate that covers it is on.  A single off gate makes
                # the reference inactive.
                if gates and not all(option_is_on(g, defaults) for g in gates):
                    gated_off.add(name)
                else:
                    needed.add(name)
    return needed, gated_off, False


# ---------------------------------------------------------------------------
# The installed config's Apple framework list
# ---------------------------------------------------------------------------
def config_frameworks(repo: Path):
    """The frameworks the installed config names on the Apple branch.

    Returns (named, has_branch).
    """
    cfg = repo / CONFIG_CMAKE
    if not cfg.exists():
        return set(), False
    text = strip_comments(read(cfg))
    # The Apple branch of the config: `elseif(APPLE)` .. `elseif(UNIX)`.
    m = re.search(r"elseif\s*\(\s*APPLE\s*\)(.*?)elseif\s*\(\s*UNIX\s*\)",
                  text, re.S)
    if not m:
        # No Apple branch at all: the config has never carried the
        # frameworks.  That is a gap, not an absence of one.
        return set(), False
    body = m.group(1)
    return set(frameworks_in(body)), True


# ---------------------------------------------------------------------------
# The check
# ---------------------------------------------------------------------------
def check_frameworks(repo: Path):
    """Compare the archives' frameworks against the installed config."""
    results = []
    defaults = option_defaults(repo)
    named, has_branch = config_frameworks(repo)

    if not has_branch:
        results.append((False,
                        "the installed config has no Apple branch, so it "
                        "names no framework at all (see %s)" % CONFIG_CMAKE))

    results.append((True,
                    "the installed config names %d Apple framework(s)"
                    % len(named)))
    for name in sorted(named):
        results.append((True, "config names: " + name))

    archives = shipped_archives(repo)
    results.append((True,
                    "shipped vendored archives examined: %d" % len(archives)))

    for archive in archives:
        needed, gated_off, unpopulated = archive_frameworks(
            repo, archive, defaults)
        if unpopulated:
            results.append((True,
                            "%s: its vendor tree is not populated, so no "
                            "Apple framework can be required of it"
                            % archive))
            continue
        missing = sorted(needed - named)
        if missing:
            results.append((False,
                            "%s needs the Apple framework(s) %s, but the "
                            "installed config does not name them (see %s)"
                            % (archive, ", ".join(missing), CONFIG_CMAKE)))
        else:
            results.append((True,
                            "%s needs %d Apple framework(s), all named"
                            % (archive, len(needed))))
        for name in sorted(gated_off - needed):
            results.append((True,
                            "NOTE %s would need the Apple framework %s, but "
                            "it is behind a build option that defaults OFF "
                            "-- naming it would break a host that lacks it"
                            % (archive, name)))

    return results


def run_checks(results):
    """Print every check; return the exit code."""
    all_ok = True
    for ok, msg in results:
        if not ok:
            all_ok = False
        print("%s %s" % ("PASS" if ok else "FAIL", msg))
    if all_ok:
        print("OK — every Apple framework a shipped vendored archive "
              "needs is named by the installed config")
        return 0
    print("FAIL — a shipped vendored archive needs an Apple framework the "
          "installed config does not name", file=sys.stderr)
    return 1


# ---------------------------------------------------------------------------
# The self-test
# ---------------------------------------------------------------------------
def _write(path: Path, text: str):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")


def _synthetic_tree(root: Path, *, config_frameworks=(),
                    wrapper_frameworks=(), gate=None):
    """Build a minimal tree the checker can read.

    `config_frameworks` names the frameworks the installed config
    names; `wrapper_frameworks` names the frameworks the vendor
    wrapper's Apple branch names; `gate` is an option name that gates
    the wrapper's reference (with a default OFF).
    """
    cfg = ["elseif(APPLE)"]
    for name in config_frameworks:
        cfg.append('  list(APPEND _nimrtc_found_libs "-framework %s")' % name)
    cfg.append("elseif(UNIX)")
    cfg.append("  list(APPEND _nimrtc_found_libs pthread dl m)")
    cfg.append("endif()")
    _write(root / "cmake" / "NimRTCConfig.cmake.in",
           "set(_nimrtc_vendor_names\n  nimrtc_vendor_portaudio\n)\n"
           + "\n".join(cfg) + "\n")

    wrapper = root / VENDOR_DIR / "portaudio" / "CMakeLists.txt"
    body = ["if(APPLE)"]
    for name in wrapper_frameworks:
        body.append('  target_link_libraries(nimrtc_vendor_portaudio PUBLIC '
                    '"-framework %s")' % name)
    body.append("endif()")
    _write(wrapper, "\n".join(body) + "\n")
    return root


def self_test(tmp: Path):
    """Assert the checker's verdicts on synthetic trees."""
    failures = []

    def check(ok, msg):
        if not ok:
            failures.append(msg)

    # 1. A config that names every needed framework is green.
    tree = _synthetic_tree(tmp / "complete",
                           config_frameworks=["CoreAudio", "Security"],
                           wrapper_frameworks=["CoreAudio", "Security"])
    results = check_frameworks(tree)
    check(all(ok for ok, _ in results),
          "a complete tree must be green, but got: %s"
          % [m for ok, m in results if not ok])

    # 2. A framework the archive needs but the config does not name is
    #    RED, and the message names both.
    tree = _synthetic_tree(tmp / "missing",
                           config_frameworks=["CoreAudio"],
                           wrapper_frameworks=["CoreAudio", "Security"])
    bad = [m for ok, m in check_frameworks(tree) if not ok]
    check(bool(bad), "a missing framework must be red")
    check(any("Security" in m for m in bad),
          "the failure must name the missing framework, but got: %s" % bad)

    # 3. A framework behind an option that defaults OFF is a NOTE, not
    #    a failure: naming it unconditionally would break a host that
    #    lacks the framework.
    tree = _synthetic_tree(tmp / "gated_off",
                           config_frameworks=["CoreAudio"],
                           wrapper_frameworks=["CoreAudio", "OpenCL"])
    _write(tree / VENDOR_DIR / "portaudio" / "CMakeLists.txt",
           'option(ENABLE_OPENCL "Enable OpenCL" OFF)\n'
           'if(APPLE)\n'
           '  if(ENABLE_OPENCL)\n'
           '    target_link_libraries(nimrtc_vendor_portaudio PUBLIC '
           '"-framework OpenCL")\n'
           '  endif()\n'
           'endif()\n')
    results = check_frameworks(tree)
    bad = [m for ok, m in results if not ok]
    check(not bad,
          "a framework behind an option that defaults OFF must not be a "
          "failure, but got: %s" % bad)
    check(any("NOTE" in m and "OpenCL" in m for _ok, m in results),
          "the gated-off framework must be reported as a note, but got: %s"
          % [m for _ok, m in results])

    # 4. And when the gate defaults ON, the framework IS needed, so the
    #    absence is a real gap.
    tree = _synthetic_tree(tmp / "gated_on",
                           config_frameworks=["CoreAudio"],
                           wrapper_frameworks=["CoreAudio", "OpenCL"])
    _write(tree / VENDOR_DIR / "portaudio" / "CMakeLists.txt",
           'option(ENABLE_OPENCL "Enable OpenCL" ON)\n'
           'if(APPLE)\n'
           '  if(ENABLE_OPENCL)\n'
           '    target_link_libraries(nimrtc_vendor_portaudio PUBLIC '
           '"-framework OpenCL")\n'
           '  endif()\n'
           'endif()\n')
    bad = [m for ok, m in check_frameworks(tree) if not ok]
    check(any("OpenCL" in m for m in bad),
          "a framework behind an option that defaults ON must be red "
          "when the config does not name it, but got: %s" % bad)

    # 5. A vendor tree that is not populated contributes nothing and is
    #    not a false alarm.
    tree = _synthetic_tree(tmp / "unpopulated",
                           config_frameworks=["CoreAudio"],
                           wrapper_frameworks=[])
    for cmake in (tree / VENDOR_DIR / "portaudio").rglob("CMakeLists.txt"):
        cmake.unlink()
    results = check_frameworks(tree)
    bad = [m for ok, m in results if not ok]
    check(not bad,
          "an unpopulated vendor tree must not be reported as a gap, "
          "but got: %s" % bad)

    if failures:
        print("FAIL -- the self-test caught a misclassification:")
        for f in failures:
            print("  - %s" % f)
        return 1
    print("PASS -- the self-test confirms every classification.")
    return 0


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--repo", default=str(REPO), help="repository root")
    ap.add_argument("--self-test", action="store_true",
                    help="check the checker")
    args = ap.parse_args(argv)
    if args.self_test:
        import tempfile
        with tempfile.TemporaryDirectory() as td:
            return self_test(Path(td))

    repo = Path(args.repo)
    return run_checks(check_frameworks(repo))


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
