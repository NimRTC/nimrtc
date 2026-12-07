#!/usr/bin/env python3
"""check_install_tree_vendor_closure.py — the vendored archives in the install tree.

`check_install_tree_module_closure.py` covers the `nimrtc_*` **module**
archives: the set a downstream host must carry to link `nimrtc::engine`.

It deliberately excludes the `vendor` namespace (see that tool's module
docstring), so the **vendored third-party** archives are a second,
separate closure — and until 2026-11-28 nothing checked it.  Three of
them were missing from the installed bundle:

  - `nimrtc_vendor_dav1d` — the av1 module links it PRIVATE, so the
    installed `nimrtc_av1.lib` referenced eight `dav1d_*` symbols that
    no installed archive provided.
  - `nimrtc_vendor_libsamplerate` — the audio-device module links it
    PRIVATE, so the installed `nimrtc_audio_device.lib` referenced five
    `src_*` symbols that no installed archive provided.
  - `yuv` — upstream libyuv's own archive name (the wrapper's NimRTC
    target is INTERFACE and links upstream's `yuv`), so the installed
    `nimrtc_video_frame.lib` referenced `I420Scale` with nothing behind
    it.

A downstream host that links `nimrtc::engine` from such a bundle fails
with LNK2019 — the binary is there, the symbols are not.

What this tool checks
--------------------
Every vendored archive that a module links PRIVATE must appear in BOTH:

  - `cmake/NimRTCInstall.cmake` — so it is *installed* into <prefix>/lib/
  - `cmake/NimRTCConfig.cmake.in` — so the installed config *chains* it
    onto the consumer's final link line

Both halves are needed.  An archive that is installed but not chained
is just dead weight in the bundle; an archive that is chained but not
installed is a `find_library()` miss, silently skipped.

The archive-to-module mapping is read from the tree (the
`nimrtc_link_*` helper calls in each module's CMakeLists.txt), and the
helper-to-archive mapping is the table below — the helpers live in
`cmake/NimRTHwPlugins.cmake` and `cmake/NimRTCVendored.cmake` and are
called from module CMakeLists rather than from `target_link_libraries`,
so a pure `target_link_libraries` scan cannot see them.

Read-only, deterministic, no build required.

Exit status: 0 = every vendored archive is installed and chained,
1 = at least one gap.
"""

import argparse
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent

MODULES_DIR = "src/modules"
INSTALL_CMAKE = "cmake/NimRTCInstall.cmake"
CONFIG_CMAKE = "cmake/NimRTCConfig.cmake.in"

# The helper call -> the archives it brings into the module's link.
#
# The helpers are the only way a module pulls in a vendored archive: they
# are functions in cmake/NimRTHwPlugins.cmake / cmake/NimRTCVendored.cmake,
# called as `nimrtc_link_<x>(nimrtc_<module>)`, so a scan of
# `target_link_libraries` alone would never see the dependency.
#
# Each entry maps the helper's name to the *archive names* the helper
# links.  `yuv` is upstream libyuv's own name (the wrapper's NimRTC
# target is INTERFACE and links upstream's `yuv`), which is why it does
# not carry the `nimrtc_vendor_` prefix.
#
# The second element is the wrapper's own CMakeLists.txt, which decides
# whether the vendor is *populated* at all: every wrapper declares an
# INTERFACE stub target when its submodule is absent, and the helper is
# then a no-op.  An unpopulated vendor contributes no archive to the
# bundle, so it must not be reported as a gap — the check is "when the
# vendor IS built, is its archive installed and chained?".
#
# The populated-ness is read from the wrapper's OWN `if(NOT EXISTS ...)`
# guard rather than from a path spelled out here: each wrapper names its
# source root differently (`_dav1d_root`, `_lsr_dir`, `_src_dir`,
# `_pa_dir`), and a hand-maintained copy of those paths is exactly the
# kind of thing that silently rots.
HELPER_ARCHIVES = {
    "nimrtc_link_vendor_portaudio": (
        ["nimrtc_vendor_portaudio"],
        "src/third_party/portaudio/CMakeLists.txt"),
    "nimrtc_link_vendor_libsamplerate": (
        ["nimrtc_vendor_libsamplerate"],
        "src/third_party/libsamplerate/CMakeLists.txt"),
    "nimrtc_link_vendor_libyuv": (
        ["yuv"],
        "src/third_party/libyuv/CMakeLists.txt"),
    "nimrtc_link_dav1d": (
        ["nimrtc_vendor_dav1d"],
        "src/third_party/dav1d/CMakeLists.txt"),
    "nimrtc_link_svt_av1": (
        # Upstream SVT-AV1 installs the archive through its OWN
        # install() rules (src/third_party/svt-av1/src/Source/Lib/
        # CMakeLists.txt does `install(TARGETS SvtAv1Enc ...)`), so the
        # archive lands in <prefix>/lib/ under upstream's own name
        # without NimRTC's install logic touching it.
        ["SvtAv1Enc"],
        "src/third_party/svt-av1/CMakeLists.txt"),
    "nimrtc_link_openh264": (
        ["nimrtc_vendor_openh264_encoder",
         "nimrtc_vendor_openh264_decoder",
         "nimrtc_vendor_openh264_common"],
        "src/third_party/openh264/CMakeLists.txt"),
    # ADR-013 / ADR-081: the GmSSL vendor archive.  The DTLS seam links
    # it PRIVATE via `nimrtc_link_gmssl`, so the installed
    # `nimrtc_dtls_seam.lib` carries the `sm3_*` / `sm4_*` / `tls_*`
    # references and the archive has to be behind them.  The wrapper
    # compiles upstream's sources directly (upstream ships a Makefile),
    # so cmake/NimRTCInstall.cmake installs it.
    "nimrtc_link_gmssl": (
        ["nimrtc_vendor_gmssl"],
        "src/third_party/gmssl/CMakeLists.txt"),
}

# The helper call itself: `nimrtc_link_xxx(nimrtc_yyy)`.
_HELPER_RE = re.compile(
    r"\b(nimrtc_link_[A-Za-z0-9_]+)\s*\(\s*(nimrtc_[A-Za-z0-9_]+)\s*\)")


def read(path: Path) -> str:
    try:
        return path.read_text(encoding="utf-8", errors="replace")
    except OSError:
        # A file that is not there reads as empty: the callers all ask
        # "does this tree mention X?", and a tree that does not exist
        # mentions nothing.  This keeps the self-test's synthetic trees
        # from having to carry every vendor wrapper.
        return ""


def strip_comments(text: str) -> str:
    """Drop `# ...` comments (to end of line) from CMake text."""
    return re.sub(r"#[^\n]*", "", text)


def vendor_is_populated(repo: Path, wrapper_rel: str):
    """Is the vendor's source tree present?

    Read from the wrapper's own guard.  Every wrapper has exactly one
    `if(NOT EXISTS "<root>/<probe>")` that decides whether the real
    target or a stub is declared, and the root is spelled with a
    variable whose value is `set(<var> "${CMAKE_CURRENT_SOURCE_DIR}/<dir>")`.

    So the probe is resolved by reading the root variable out of the
    wrapper and joining it with the wrapper's directory — which keeps
    this tool honest if a wrapper ever moves its sources.

    Returns True when the tree is present (or when the wrapper has no
    guard at all, which is not this tool's business to judge).
    """
    wrapper = (repo / wrapper_rel).resolve()
    text = read(wrapper)

    m = re.search(r'if\(NOT EXISTS "([^"]+)"\)', text)
    if not m:
        # No guard: the wrapper always builds the real target, so the
        # vendor is populated by construction.
        return True

    expr = m.group(1)
    root_var = re.match(r"\$\{([A-Za-z0-9_]+)\}(/.*)?$", expr)
    if not root_var:
        # A guard this tool cannot resolve.  Report it as populated so
        # the archive is still checked — a false "not populated" would
        # silently skip a real gap.
        return True

    var = root_var.group(1)
    rest = root_var.group(2) or ""

    root = re.search(
        r'set\(\s*' + re.escape(var) +
        r'\s+"\$\{CMAKE_CURRENT_SOURCE_DIR\}([^"]*)"\s*\)', text)
    if not root:
        return True

    rel = (root.group(1) + rest).lstrip("/")
    # `wrapper` is resolved, so the joined path is absolute and the
    # existence check does not depend on the process's cwd.
    return (wrapper.parent / rel).resolve().exists()


def module_helper_calls(repo: Path):
    """Map each module to the vendored archives its helper calls pull in.

    Only the top-level `src/modules/<dir>/CMakeLists.txt` files are read
    (tests/ excluded) — the same shape the module-closure tool uses.

    A helper whose vendor tree is *not populated* contributes nothing: the
    wrapper declares an INTERFACE stub and the helper is a no-op, so no
    archive exists to install.  Those helpers are reported separately, so
    "the vendor was not built" and "the archive was built but not
    installed" stay distinguishable.
    """
    used = {}
    skipped = {}
    for cmake in sorted((repo / MODULES_DIR).glob("*/CMakeLists.txt")):
        text = strip_comments(read(cmake))
        for helper, target in _HELPER_RE.findall(text):
            entry = HELPER_ARCHIVES.get(helper)
            if entry is None:
                # A helper this table does not know about.  That is not
                # itself a gap (the module closure tool covers the
                # module-archive side), but it must not be mistaken for
                # "no vendored dependency", so it is reported.
                used.setdefault(target, set())
                continue
            archives, wrapper_rel = entry
            if not vendor_is_populated(repo, wrapper_rel):
                # The submodule is absent: the wrapper's stub target is
                # what exists, and it has no archive.
                skipped.setdefault(helper, set()).update(archives)
                continue
            used.setdefault(target, set()).update(archives)
    return used, skipped


def short_list(path: Path, var: str):
    """Parse `set(<var> ...)` from a cmake file into a set of names.

    A `set(...)` whose body is a single quoted string (rather than a
    newline-separated list) is handled too: the vendor list in
    `NimRTCConfig.cmake.in` is one name per line, but the install list is
    built the same way, and a future edit could reasonably collapse
    either into one line.
    """
    text = read(path)
    m = re.search(r"set\(" + re.escape(var) + r"(.*?)\n\s*\)", text, re.S)
    if not m:
        return None
    body = strip_comments(m.group(1))
    names = set(re.findall(r"[A-Za-z0-9_]+", body))
    return names


def upstream_installed_archives(repo: Path):
    """The archives a vendor's own tree installs.

    SVT-AV1 is the case: its upstream tree does
    `install(TARGETS SvtAv1Enc ...)`, so the archive lands in
    <prefix>/lib/ under upstream's own name without NimRTC's install
    logic touching it.  The names are read out of the vendor trees
    rather than spelled here, so a vendor that changes its target name
    does not make this check lie.
    """
    names = set()
    for wrapper_rel in {
        "src/third_party/svt-av1/CMakeLists.txt",
    }:
        wrapper_dir = (repo / wrapper_rel).parent
        for cmake in wrapper_dir.rglob("CMakeLists.txt"):
            text = strip_comments(read(cmake))
            for m in re.finditer(
                    r"install\s*\(\s*TARGETS\s+([A-Za-z0-9_]+)", text):
                names.add(m.group(1))
    return names


def openh264_property_archives(repo: Path):
    """The OpenH264 archives the wrapper publishes as a GLOBAL property.

    The OpenH264 wrapper owns its three archives and their link order
    (NIMRTC_OPENH264_LINK_ARCHIVES), and the install logic reads that
    property rather than naming the targets itself.  So the *wrapper* is
    where those archive names are written down, and the check has to
    read them from there.
    """
    wrapper = repo / "src/third_party/openh264/CMakeLists.txt"
    text = strip_comments(read(wrapper))
    m = re.search(
        r"set_property\s*\(\s*GLOBAL\s+PROPERTY\s+"
        r"NIMRTC_OPENH264_LINK_ARCHIVES(.*?)\)",
        text, re.S)
    if not m:
        return set()
    return set(re.findall(r"[A-Za-z0-9_]+", m.group(1)))


def check_vendor_closure(repo: Path):
    """Compare the vendored closure against the install and config lists."""
    results = []
    used, skipped = module_helper_calls(repo)

    # The flat list of every archive some module pulls in.
    needed = set()
    for archives in used.values():
        needed.update(archives)

    results.append((True,
                    "vendored archives pulled in by modules: %d"
                    % len(needed)))
    for name in sorted(needed):
        results.append((True, "vendored: " + name))

    for helper, archives in sorted(skipped.items()):
        results.append((True,
                        "skipped (vendor tree not populated): %s -> %s"
                        % (helper, " ".join(sorted(archives)))))

    # The install side has two shapes, and the check has to accept
    # either:
    #
    #   1. NimRTC's own install logic -- the `foreach(_vtgt ...)` block
    #      and the `yuv` one -- which names the archive;
    #   2. the OpenH264 block, which installs the three upstream archives
    #      through a GLOBAL property (NIMRTC_OPENH264_LINK_ARCHIVES)
    #      and a link-order manifest, so the *target* names never appear
    #      in an install() call in the install file;
    #   3. upstream's own install() rules (SVT-AV1 installs
    #      `SvtAv1Enc` itself), which live in the vendor's tree.
    #
    # So the installed set is: every name the install file mentions,
    # plus every archive the OpenH264 wrapper publishes, plus every
    # archive any vendor wrapper's tree installs.
    install_text = strip_comments(read(repo / INSTALL_CMAKE))
    installed = set(re.findall(r"[A-Za-z0-9_]+", install_text))
    installed |= openh264_property_archives(repo)
    installed |= upstream_installed_archives(repo)

    for name in sorted(needed):
        if name in installed:
            continue
        results.append((False,
                        "install rules do not install %s "
                        "(a consumer needs it on the final link "
                        "line; see %s)" % (name, INSTALL_CMAKE)))

    # The config side has the same two shapes: the flat vendor list, and
    # the OpenH264 link-order manifest the installed config reads.
    config_names = short_list(repo / CONFIG_CMAKE, "_nimrtc_vendor_names")
    if config_names is None:
        results.append((False,
                        "config source: _nimrtc_vendor_names parseable"))
    else:
        chained = set(config_names)
        chained |= openh264_property_archives(repo)
        for name in sorted(needed):
            if name in chained:
                continue
            results.append((False,
                            "installed config does not chain %s "
                            "(a consumer that chains the module needs "
                            "its symbols; see %s)"
                            % (name, CONFIG_CMAKE)))

    return results


def run_checks(results):
    """Print every check; return exit code."""
    all_ok = True
    for ok, msg in results:
        tag = "PASS" if ok else "FAIL"
        if not ok:
            all_ok = False
        print(f"{tag} {msg}")
    if all_ok:
        print("OK — every vendored archive a module links is installed "
              "and chained")
        return 0
    print("FAIL — a vendored archive is missing from the install tree",
          file=sys.stderr)
    return 1


# --------------------------------------------------------------------------
# The self-test
# --------------------------------------------------------------------------
#
# A checker that can only say "green" is worthless: it would be green
# forever, whether or not it still detects the thing it was written for.
# So the self-test builds *synthetic* trees and asserts the verdict on
# each:
#
#   - a complete tree is green;
#   - an archive that is neither installed nor chained is red, and the
#     message names it;
#   - an archive that is installed but NOT chained is red (this is the
#     exact half that was broken);
#   - an archive that is chained but NOT installed is red (the other
#     half);
#   - a vendor whose tree is not populated contributes nothing and is
#     not a false alarm.
#
# The trees are synthetic rather than copies of the real one, so the
# self-test keeps holding whatever the real tree's wording becomes.
# --------------------------------------------------------------------------
def _write(path: Path, text: str):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")


def _synthetic_tree(root: Path, *, install=(), chained=(), populated=True):
    """Build a minimal tree the checker can read.

    `install` names the archives the install file mentions; `chained`
    names the archives the config chains; `populated` decides whether
    the dav1d vendor tree is there.
    """
    _write(root / "cmake" / "NimRTCInstall.cmake",
           "set(_nimrtc_install_shorts\n  engine\n)\n"
           "foreach(_vtgt %s)\n"
           "  install(TARGETS ${_vtgt} ARCHIVE DESTINATION lib)\n"
           "endforeach()\n" % (" ".join(install),))
    _write(root / "cmake" / "NimRTCConfig.cmake.in",
           "set(_nimrtc_module_shorts\n  engine\n)\n"
           "set(_nimrtc_vendor_names\n%s\n)\n" % ("\n".join(chained),))

    _write(root / "src" / "modules" / "av1" / "CMakeLists.txt",
           "add_library(nimrtc_av1 STATIC src/decoder.cpp)\n"
           "nimrtc_link_dav1d(nimrtc_av1)\n")
    _write(root / "src" / "modules" / "h264" / "CMakeLists.txt",
           "add_library(nimrtc_h264 STATIC src/decoder.cpp)\n")

    wrapper = root / "src" / "third_party" / "dav1d" / "CMakeLists.txt"
    _write(wrapper,
           'set(_dav1d_root "${CMAKE_CURRENT_SOURCE_DIR}/src")\n'
           'if(NOT EXISTS "${_dav1d_root}/include/dav1d/dav1d.h")\n'
           "  add_library(nimrtc_vendor_dav1d INTERFACE)\n"
           "endif()\n"
           "add_library(nimrtc_vendor_dav1d STATIC src/decode.c)\n")
    if populated:
        _write(wrapper.parent / "src" / "include" / "dav1d" / "dav1d.h",
               "/* probe */\n")
    return root


def self_test(tmp: Path):
    """Assert the checker's verdicts on synthetic trees."""
    failures = []

    def check(ok, msg):
        if not ok:
            failures.append(msg)

    # 1. A complete tree is green.
    tree = _synthetic_tree(tmp / "complete",
                           install=["nimrtc_vendor_dav1d"],
                           chained=["nimrtc_vendor_dav1d"])
    results = check_vendor_closure(tree)
    check(all(ok for ok, _ in results),
          "a complete tree must be green, but got: %s"
          % [m for ok, m in results if not ok])

    # 2. An archive that is neither installed nor chained is red, and
    #    the message names it.
    tree = _synthetic_tree(tmp / "missing")
    results = check_vendor_closure(tree)
    bad = [m for ok, m in results if not ok]
    check(bool(bad), "an archive that is neither installed nor chained "
                     "must be red")
    check(any("nimrtc_vendor_dav1d" in m for m in bad),
          "the failure must name the missing archive, but got: %s" % bad)

    # 3. Installed but NOT chained is red.  This is the exact half that
    #    was broken in the real tree: the archive shipped in the bundle
    #    but nothing put it on the consumer's link line.
    tree = _synthetic_tree(tmp / "not_chained",
                           install=["nimrtc_vendor_dav1d"],
                           chained=[])
    bad = [m for ok, m in check_vendor_closure(tree) if not ok]
    check(any("does not chain" in m and "nimrtc_vendor_dav1d" in m
              for m in bad),
          "an installed-but-unchained archive must be red, but got: %s"
          % bad)

    # 4. Chained but NOT installed is red.  This is the other half: a
    #    find_library() miss is silently skipped, so the consumer's link
    #    line quietly loses the archive.
    tree = _synthetic_tree(tmp / "not_installed",
                           install=[],
                           chained=["nimrtc_vendor_dav1d"])
    bad = [m for ok, m in check_vendor_closure(tree) if not ok]
    check(any("do not install" in m and "nimrtc_vendor_dav1d" in m
              for m in bad),
          "a chained-but-not-installed archive must be red, but got: %s"
          % bad)

    # 5. A vendor whose tree is NOT populated contributes nothing and is
    #    not a false alarm.
    tree = _synthetic_tree(tmp / "not_populated",
                           install=[], chained=[], populated=False)
    results = check_vendor_closure(tree)
    check(all(ok for ok, _ in results),
          "an unpopulated vendor must not be reported as a gap, but got: %s"
          % [m for ok, m in results if not ok])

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
    return run_checks(check_vendor_closure(Path(args.repo)))


# -- 输出编码：必须显式钉死 UTF-8 -----------------------------------------
#
# Same reason as check_install_tree_module_closure.py: the tool's output
# is consumed by a Node acceptance test that decodes it as UTF-8, and
# Python's default stdout encoding on a Chinese Windows host is GBK —
# so the em-dash in "OK — ..." would arrive as replacement characters
# and the consumer's regex would not match.
if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
if hasattr(sys.stderr, "reconfigure"):
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
