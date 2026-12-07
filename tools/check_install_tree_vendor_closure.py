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
    # Remote-desktop plan B11: the optional software VP8/VP9 encoder.
    # The wrapper compiles upstream's sources directly (upstream ships a
    # hand-rolled `configure` script, not CMake), so
    # cmake/NimRTCInstall.cmake installs it.  The vp9 module links it
    # PRIVATE, so the installed `nimrtc_vp9.lib` carries the `vpx_*`
    # references with nothing behind them.  The option is OFF by
    # default, so the default build never noticed the hole -- which is
    # exactly why the table has to carry it.
    "nimrtc_link_libvpx": (
        ["nimrtc_vendor_libvpx"],
        "src/third_party/libvpx/CMakeLists.txt"),
}

# The helper call itself: `nimrtc_link_xxx(nimrtc_yyy)`.
_HELPER_RE = re.compile(
    r"\b(nimrtc_link_[A-Za-z0-9_]+)\s*\(\s*(nimrtc_[A-Za-z0-9_]+)\s*\)")

# A module that reaches a vendored archive **directly**, without going
# through a `nimrtc_link_*` helper:
#
#     target_link_libraries(nimrtc_ice PRIVATE nimrtc_vendor_libjuice)
#
# The helper table above cannot see that shape: it only matches helper
# CALLS.  A module that links a vendor directly therefore contributes
# nothing to the closure, and if that archive is missing from the
# install list and the chained list the tool stays GREEN while a
# downstream host hits LNK2019.  (Verified: a synthetic tree with a
# direct vendor link and no listing produced "vendored archives pulled in
# by modules: 0" and exit code 0.)
#
# So the scan has to cover both shapes.  This regex catches the direct
# one; the archive name it yields is the *target* name, which for an
# INTERFACE wrapper is NOT the archive that lands in the bundle (the
# wrapper points at upstream's own target -- `opus`, `juice`, `wolfssl`,
# `yuv`, ...).  `vendor_archives()` resolves a target to the archive(s)
# it really provides.
_DIRECT_VENDOR_RE = re.compile(
    r"target_link_libraries\s*\(([^)]*nimrtc_vendor_[A-Za-z0-9_]+[^)]*)\)",
    re.S)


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


def resolve_helper_archives(repo: Path, helper: str):
    """The archive(s) a `nimrtc_link_*` helper pulls in, read from its definition.

    The helper table (HELPER_ARCHIVES) is the fast path, but a helper
    that is not in the table is still a real dependency.  Rather than
    dropping it, read its own definition: the definition names the
    vendor target it links, and `vendor_archives()` resolves that target
    to the archive it really provides.

    A helper that links only **system** libraries contributes no archive
    to the bundle -- the hardware-acceleration helpers do exactly that
    (`nimrtc_link_amf` -> `NimRTC::amf`, `nimrtc_link_nvenc` ->
    `NimRTC::nvenc`, `nimrtc_link_dxva` -> the DirectX Media Foundation
    DLLs).  Those are SDK imports, not vendored archives: the host
    already has them, and there is nothing to install or chain.  So
    such a helper resolves to an empty set -- which is a *resolved*
    answer, not an unknown one.

    Returns an empty set when the helper cannot be resolved -- the
    caller then surfaces it as an UNKNOWN helper.  The caller tells
    the two apart by asking `helper_links_system_only()`.
    """
    for cmake in sorted((repo / "cmake").glob("*.cmake")) + [repo / "CMakeLists.txt"]:
        if not cmake.exists():
            continue
        text = strip_comments(read(cmake))
        m = re.search(
            r"function\(\s*%s\b[^)]*\)(.*?)\nendfunction" % re.escape(helper),
            text, re.S)
        if not m:
            continue
        body = m.group(1)
        archives = set()
        for t in re.findall(r"nimrtc_vendor_[A-Za-z0-9_]+", body):
            archives |= vendor_archives(repo, t)
        # A helper may delegate: `nimrtc_link_dav1d` calls
        # `nimrtc_link_vendor_dav1d`.  Resolve the delegation too.
        for inner in re.findall(r"\b(nimrtc_link_[A-Za-z0-9_]+)\s*\(", body):
            if inner == helper:
                continue
            inner_archives = HELPER_ARCHIVES.get(inner)
            if inner_archives is not None:
                archives.update(inner_archives[0])
            else:
                archives |= resolve_helper_archives(repo, inner)
        return archives
    return set()


def helper_links_system_only(repo: Path, helper: str):
    """Does this helper link ONLY system libraries (no vendored archive)?

    The hardware-acceleration helpers link the vendor SDK -- NVENC,
    AMF, oneVPL, VA-API, DirectX Media Foundation -- and those are
    **imported** targets the host already has.  They contribute no
    archive to the installed bundle, so the closure must not ask for
    one.

    The test is structural rather than a hardcoded list: the helper's
    body names no `nimrtc_vendor_*` target and no `nimrtc_link_*` call
    that would, so there is nothing vendored behind it.
    """
    for cmake in sorted((repo / "cmake").glob("*.cmake")) + [repo / "CMakeLists.txt"]:
        if not cmake.exists():
            continue
        text = strip_comments(read(cmake))
        m = re.search(
            r"function\(\s*%s\b[^)]*\)(.*?)\nendfunction" % re.escape(helper),
            text, re.S)
        if not m:
            continue
        body = m.group(1)
        if re.search(r"nimrtc_vendor_[A-Za-z0-9_]+", body):
            return False
        # A delegation to another helper means the dependency is that
        # helper's, not a system library's.
        for inner in re.findall(r"\b(nimrtc_link_[A-Za-z0-9_]+)\s*\(", body):
            if inner == helper:
                continue
            if not helper_links_system_only(repo, inner):
                return False
        return True
    return False


def module_helper_calls(repo: Path):
    """Map each module to the vendored archives its helper calls pull in.

    Only the top-level `src/modules/<dir>/CMakeLists.txt` files are read
    (tests/ excluded) — the same shape the module-closure tool uses.

    A helper whose vendor tree is *not populated* contributes nothing: the
    wrapper declares an INTERFACE stub and the helper is a no-op, so no
    archive exists to install.  Those helpers are reported separately, so
    "the vendor was not built" and "the archive was built but not
    installed" stay distinguishable.

    A helper that is NOT in the table is resolved from its own
    definition (see `resolve_helper_archives`), so a new helper cannot
    silently drop out of the closure.  The ones that cannot be resolved
    at all come back in the third return value, so they can be
    surfaced.
    """
    used = {}
    skipped = {}
    unknown = {}
    table_gap = {}
    system_only = {}
    for cmake in sorted((repo / MODULES_DIR).glob("*/CMakeLists.txt")):
        text = strip_comments(read(cmake))
        for helper, target in _HELPER_RE.findall(text):
            entry = HELPER_ARCHIVES.get(helper)
            if entry is None:
                # A helper this table does not know about.
                #
                # The comment used to say "it is reported" -- but the
                # code did NOT report it: `used.setdefault(target,
                # set())` added an EMPTY set, the per-archive PASS lines
                # are printed from the flattened closure, and an empty
                # set contributes nothing to it.  So the helper's
                # archive was simply not checked, and nothing in the
                # output said so.  That is how `nimrtc_link_libvpx`
                # stayed invisible: its archive (`nimrtc_vendor_libvpx`)
                # was in neither the install list nor the chained list,
                # and the tool still said "OK".
                #
                # So the helper is resolved from its own definition
                # instead: the definition names the vendor target it
                # links, and `vendor_archives()` resolves that target
                # to the archive it really provides.  If the helper
                # cannot be resolved at all, it is surfaced as an
                # UNKNOWN helper -- visible, so a human can put it in
                # the table.
                # (the comment above explains why this branch exists)
                resolved = resolve_helper_archives(repo, helper)
                if resolved:
                    used.setdefault(target, set()).update(resolved)
                    # The archive is covered, but the table still does
                    # not know the helper -- so the helper stays
                    # visible, as a TABLE GAP rather than a coverage
                    # gap.  It is not a failure: the archive was found
                    # and checked.
                    table_gap.setdefault(helper, set()).add(target)
                elif helper_links_system_only(repo, helper):
                    # A helper that links only the vendor SDK (NVENC,
                    # AMF, oneVPL, VA-API, DirectX MF): the host already
                    # has those, so there is no archive to install or
                    # chain.  Resolved -- not a gap.
                    system_only.setdefault(helper, set()).add(target)
                else:
                    # Genuinely unresolved: the helper's archive is not
                    # covered by this check at all.
                    unknown.setdefault(helper, set()).add(target)
                continue
            archives, wrapper_rel = entry
            if not vendor_is_populated(repo, wrapper_rel):
                # The submodule is absent: the wrapper's stub target is
                # what exists, and it has no archive.
                skipped.setdefault(helper, set()).update(archives)
                continue
            used.setdefault(target, set()).update(archives)
    return used, skipped, unknown, table_gap, system_only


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


# The upstream archives NimRTC's install / chain lists carry by name.
# A vendor target that points at one of these provides that archive; a
# vendor target that points at anything else is a system SDK import
# (ws2_32, winmm, d3d11, ...) that the host already has.
KNOWN_UPSTREAM_ARCHIVES = frozenset({
    "opus", "juice", "srtp3", "wolfssl", "yuv", "SvtAv1Enc",
})


def is_system_library(name: str):
    """Is this a SYSTEM library (an SDK import), not a vendored archive?

    A Windows SDK DLL -- `ws2_32`, `winmm`, `d3d11`, `mfplat`, ... --
    is resolved by the linker from the system, not shipped in the
    bundle.  So it must not be asked for in the install list or the
    chained list.

    The test is by shape, not by a hardcoded list: a NimRTC vendor
    target is always spelled `nimrtc_vendor_*`, and so is every
    vendored archive NimRTC installs.  Anything else that a vendor
    target points at is either an upstream archive (opus, juice, yuv,
    ...) or a system library -- and the upstream archives are exactly
    the ones the install / chain lists carry.
    """
    if name.startswith("nimrtc_vendor_"):
        return False
    # The upstream archives that NimRTC's own lists carry by name.
    if name in KNOWN_UPSTREAM_ARCHIVES:
        return False
    return True


def vendor_archives(repo: Path, target: str):
    """The archive(s) a `nimrtc_vendor_*` target really puts in the bundle.

    A NimRTC vendor target is often an INTERFACE wrapper:

        add_library(nimrtc_vendor_libopus INTERFACE)
        target_link_libraries(nimrtc_vendor_libopus INTERFACE opus)

    The archive that lands in <prefix>/lib/ is upstream's `opus`, not
    `nimrtc_vendor_libopus`.  So the *target* name and the *archive* name
    differ, and a check that compares the target name against the
    install list would report a false gap.

    This resolves the target to the archive(s):

      - a STATIC target provides itself;
      - an INTERFACE target provides whatever it points at (upstream's
        own target name);
      - an ALIAS target provides the target it aliases (the wolfSSL
        wrapper does `add_library(nimrtc_vendor_wolfssl ALIAS wolfssl)`);
      - a wrapper that delegates to upstream's own CMake project
        (`add_subdirectory(...)`) provides whatever upstream installs --
        that is the libopus / libjuice / libsrtp / wolfssl shape, and
        upstream's install() rules are picked up by
        `upstream_installed_archives()`.

    The resolution is read out of the wrapper's own CMakeLists.txt
    rather than spelled here, so a vendor that renames its target does
    not make this check lie.
    """
    # Find the wrapper that declares the target.
    for wrapper in sorted((repo / "src/third_party").glob("*/CMakeLists.txt")):
        text = strip_comments(read(wrapper))
        if target not in text:
            continue

        archives = set()

        # A STATIC target provides itself.
        if re.search(r"add_library\(\s*%s\s+STATIC" % re.escape(target), text):
            archives.add(target)

        # An IMPORTED target is a prebuilt archive the build points at
        # by path -- its basename is the archive that ships.  The
        # WebRTC APM is this shape: `add_library(nimrtc_vendor_webrtc_apm
        # STATIC IMPORTED GLOBAL)` with IMPORTED_LOCATION set to the
        # Meson-built archive.
        if re.search(r"add_library\(\s*%s\s+STATIC\s+IMPORTED" % re.escape(target),
                     text):
            # The APM's location is a *variable* (`${_apm_lib}`), filled
            # in from the Meson build's link-order manifest -- so the
            # literal basename is not knowable from the repository tree
            # alone.  In that case the target name itself is the
            # sentinel: the APM mechanism (the GLOBAL property + the
            # manifest) covers it.
            literal = False
            for m in re.finditer(
                    r"IMPORTED_LOCATION\s+\"?([^\"\)\s]+)", text):
                value = m.group(1)
                if value.startswith("$"):
                    continue
                archives.add(value.split("/")[-1].split("\\")[-1])
                literal = True
            if not literal:
                archives.add(target)

        # An ALIAS target provides the target it aliases.
        for m in re.finditer(
                r"add_library\(\s*%s\s+ALIAS\s+([A-Za-z0-9_:]+)" % re.escape(target),
                text):
            archives.add(m.group(1).split("::")[-1])

        # An INTERFACE target provides whatever it points at.  The
        # `target_link_libraries` call sits AFTER the `add_library` line
        # (not inside its parentheses), so it is scanned across the
        # whole wrapper text rather than the add_library body:
        #
        #     add_library(nimrtc_vendor_libopus INTERFACE)
        #     target_link_libraries(nimrtc_vendor_libopus INTERFACE opus)
        #
        # A system library (a Windows SDK DLL like `ws2_32` / `winmm`)
        # is NOT an archive the bundle ships -- the host already has
        # it -- so it is left out.
        for m in re.finditer(
                r"target_link_libraries\s*\(\s*%s\b[^)]*INTERFACE\s+([A-Za-z0-9_]+)"
                % re.escape(target), text):
            lib = m.group(1)
            if is_system_library(lib):
                continue
            archives.add(lib)

        if archives:
            return archives

    # The target may be declared in a nested directory of the wrapper's
    # tree (the OpenH264 wrapper publishes its three archives that way).
    for wrapper in sorted((repo / "src/third_party").glob("*/CMakeLists.txt")):
        text = strip_comments(read(wrapper))
        if target not in text:
            continue
        archives = set()
        for m in re.finditer(
                r"add_library\(\s*%s\s+(STATIC|INTERFACE|ALIAS)(.*?)\n\)"
                % re.escape(target), text, re.S):
            kind, body = m.group(1), m.group(2)
            if kind == "STATIC":
                archives.add(target)
            elif kind == "ALIAS":
                m2 = re.match(r"\s*([A-Za-z0-9_:]+)", body)
                if m2:
                    archives.add(m2.group(1).split("::")[-1])
            for t in re.findall(
                    r"target_link_libraries\s*\([^)]*INTERFACE\s+([A-Za-z0-9_]+)",
                    body):
                archives.add(t)
        if archives:
            return archives

    return {target}


def module_direct_vendor_links(repo: Path):
    """Map each module to the vendored archives it links DIRECTLY.

    A module may reach a vendored archive without a helper:

        target_link_libraries(nimrtc_ice PRIVATE nimrtc_vendor_libjuice)

    The helper table cannot see that shape, so it has to be scanned
    separately -- otherwise a directly-linked archive that is missing
    from the install list and the chained list is invisible to this
    check.  (See `_DIRECT_VENDOR_RE`.)
    """
    used = {}
    for cmake in sorted((repo / MODULES_DIR).glob("*/CMakeLists.txt")):
        target = cmake.parent.name
        text = strip_comments(read(cmake))
        for m in _DIRECT_VENDOR_RE.finditer(text):
            for t in re.findall(r"nimrtc_vendor_[A-Za-z0-9_]+", m.group(1)):
                for archive in vendor_archives(repo, t):
                    used.setdefault(target, set()).add(archive)
    return used


def upstream_installed_archives(repo: Path):
    """The archives a vendor's own tree installs.

    Several wrappers delegate to upstream's own CMake project with
    `add_subdirectory(...)`, and upstream's install() rules put the
    archive into <prefix>/lib/ under **upstream's own name** -- without
    NimRTC's install logic touching it:

      - libopus    -> upstream installs `opus`
      - libjuice   -> upstream installs `juice`
      - libsrtp    -> upstream installs `srtp3`
      - wolfssl    -> upstream installs `wolfssl`
      - svt-av1    -> upstream installs `SvtAv1Enc`

    The names are read out of the vendor trees rather than spelled
    here, so a vendor that changes its target name does not make this
    check lie.
    """
    names = set()
    for wrapper_rel in {
        "src/third_party/svt-av1/CMakeLists.txt",
        "src/third_party/libopus/CMakeLists.txt",
        "src/third_party/libjuice/CMakeLists.txt",
        "src/third_party/libsrtp/CMakeLists.txt",
        "src/third_party/wolfssl/CMakeLists.txt",
    }:
        wrapper_dir = (repo / wrapper_rel).parent
        for cmake in wrapper_dir.rglob("CMakeLists.txt"):
            text = strip_comments(read(cmake))
            for m in re.finditer(
                    r"install\s*\(\s*TARGETS\s+([A-Za-z0-9_]+)", text):
                names.add(m.group(1))
    return names


def apm_sentinel_names(repo: Path):
    """The APM's sentinel target name.

    The APM's archives are prebuilt out-of-tree with Meson, so their
    basenames are not knowable from the repository tree -- the link
    order comes from the Meson build's own manifest at build time.

    So the check cannot compare the APM's archive by name.  What it CAN
    compare is the mechanism: the install logic reads the GLOBAL
    property NIMRTC_APM_LINK_ARCHIVES and installs every archive in it,
    and the installed config reads the link-order manifest beside them.
    The sentinel target name (`nimrtc_vendor_webrtc_apm`) stands for
    that whole set, so it counts as installed and chained when the
    property exists.
    """
    wrapper = repo / "src/third_party/webrtc_audio_processing/CMakeLists.txt"
    text = strip_comments(read(wrapper))
    if "NIMRTC_APM_LINK_ARCHIVES" not in text:
        return set()
    return {"nimrtc_vendor_webrtc_apm"}


def apm_property_archives(repo: Path):
    """The WebRTC APM archives the build publishes as a GLOBAL property.

    The APM is prebuilt out-of-tree with Meson, so it has no upstream
    install() rules and no CMake target at all.  The install logic reads
    the archive set from the GLOBAL property NIMRTC_APM_LINK_ARCHIVES,
    so that is where the names live.

    The archives land in <libdir>/webrtc_apm/ (not <libdir>/), and the
    installed config picks them up through the link-order manifest --
    the same shape as the OpenH264 block.
    """
    wrapper = repo / "src/third_party/webrtc_audio_processing/CMakeLists.txt"
    text = strip_comments(read(wrapper))
    m = re.search(
        r"set_property\s*\(\s*GLOBAL\s+PROPERTY\s+"
        r"NIMRTC_APM_LINK_ARCHIVES(.*?)\)", text, re.S)
    if not m:
        return set()
    return {n for n in re.findall(r"[A-Za-z0-9_]+", m.group(1))
            if not n.startswith("nimrtc_")}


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
    used, skipped, unknown, table_gap, system_only = module_helper_calls(repo)

    # The flat list of every archive some module pulls in.
    needed = set()
    for archives in used.values():
        needed.update(archives)

    # A module may also reach a vendored archive DIRECTLY, without a
    # helper.  The helper table cannot see that shape, so the direct
    # links are scanned separately and their archives join the closure.
    # Without this, a directly-linked archive that is missing from both
    # lists would be invisible to this check -- the tool would stay
    # green while a downstream host hit LNK2019.
    direct = module_direct_vendor_links(repo)
    for archives in direct.values():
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

    # A helper the table does not know about is a hole in THIS check:
    # the archive it pulls in is not covered by the install / chain
    # comparison below, so it must be surfaced rather than dropped.
    #
    # Three cases, kept apart:
    #   - the helper's archive was resolved from its definition, so it
    #     IS covered: the archive joined `needed` and was checked.  The
    #     table entry is still missing, so it is reported as a table
    #     gap -- visible, but not a failure.
    #   - the helper links only the vendor SDK (NVENC / AMF / oneVPL /
    #     VA-API / DirectX MF): the host already has those, so there is
    #     no archive to install or chain.  Nothing to report.
    #   - the helper could not be resolved at all: its archive is not
    #     covered by this check.  That IS a failure.
    for helper, targets in sorted(table_gap.items()):
        results.append((True,
                        "helper resolved from its definition (add it to "
                        "HELPER_ARCHIVES): %s (used by %s)"
                        % (helper, " ".join(sorted(targets)))))

    for helper, targets in sorted(unknown.items()):
        results.append((False,
                        "unknown helper %s (used by %s): its vendored "
                        "archive is not covered by this check -- add it "
                        "to HELPER_ARCHIVES"
                        % (helper, " ".join(sorted(targets)))))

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
    #      `SvtAv1Enc` itself, libopus installs `opus`, libjuice
    #      installs `juice`, ...), which live in the vendor's tree;
    #   4. the WebRTC APM block, which installs the prebuilt archives
    #      from the GLOBAL property NIMRTC_APM_LINK_ARCHIVES.
    #
    # So the installed set is: every name the install file mentions,
    # plus every archive the OpenH264 wrapper publishes, plus every
    # archive any vendor wrapper's tree installs, plus the APM set.
    install_text = strip_comments(read(repo / INSTALL_CMAKE))
    installed = set(re.findall(r"[A-Za-z0-9_]+", install_text))
    installed |= openh264_property_archives(repo)
    installed |= upstream_installed_archives(repo)
    installed |= apm_property_archives(repo)
    # The APM's archives are installed from the GLOBAL property, and
    # the property's *names* are the archive basenames -- so the
    # sentinel target name is covered by that mechanism too.
    installed |= apm_sentinel_names(repo)

    for name in sorted(needed):
        if name in installed:
            continue
        results.append((False,
                        "install rules do not install %s "
                        "(a consumer needs it on the final link "
                        "line; see %s)" % (name, INSTALL_CMAKE)))

    # The config side has the same shapes: the flat vendor list, plus
    # the OpenH264 and APM link-order manifests the installed config
    # reads.
    config_names = short_list(repo / CONFIG_CMAKE, "_nimrtc_vendor_names")
    if config_names is None:
        results.append((False,
                        "config source: _nimrtc_vendor_names parseable"))
    else:
        chained = set(config_names)
        chained |= openh264_property_archives(repo)
        chained |= apm_property_archives(repo)
        chained |= apm_sentinel_names(repo)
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

    # 6. A module that links a vendored archive DIRECTLY (no
    #    `nimrtc_link_*` helper) must still put that archive into the
    #    closure.  This is the blind spot that let `nimrtc_link_libvpx`
    #    (and the direct `nimrtc_vendor_libjuice` link) escape the
    #    check: the helper table could not see that shape, so the tool
    #    said "OK" while the archive was in neither list.
    tree = _synthetic_tree(tmp / "direct",
                           install=["nimrtc_vendor_dav1d"],
                           chained=["nimrtc_vendor_dav1d"])
    _write(tree / "src" / "modules" / "ice" / "CMakeLists.txt",
           "add_library(nimrtc_ice STATIC src/ice.cpp)\n"
           "target_link_libraries(nimrtc_ice PRIVATE "
           "nimrtc_vendor_libjuice)\n")
    _write(tree / "src" / "third_party" / "libjuice" / "CMakeLists.txt",
           "add_library(nimrtc_vendor_libjuice INTERFACE)\n"
           "target_link_libraries(nimrtc_vendor_libjuice INTERFACE juice)\n")
    results = check_vendor_closure(tree)
    check(any("juice" in m for _, m in results),
          "a directly-linked vendor archive must appear in the closure, "
          "but got: %s" % [m for _, m in results])
    bad = [m for ok, m in results if not ok]
    check(any("juice" in m for m in bad),
          "a directly-linked archive that is in neither list must be "
          "red, but got: %s" % bad)

    # 7. A helper that is NOT in the table must be resolved from its own
    #    definition, so its archive joins the closure.  The old code
    #    claimed to report such a helper but silently dropped it --
    #    which is how the libvpx hole survived.
    tree = _synthetic_tree(tmp / "unknown_helper",
                           install=["nimrtc_vendor_dav1d",
                                    "nimrtc_vendor_libvpx"],
                           chained=["nimrtc_vendor_dav1d",
                                    "nimrtc_vendor_libvpx"])
    _write(tree / "src" / "modules" / "vp9" / "CMakeLists.txt",
           "add_library(nimrtc_vp9 STATIC src/decoder.cpp)\n"
           "nimrtc_link_libvpx(nimrtc_vp9)\n")
    _write(tree / "src" / "third_party" / "libvpx" / "CMakeLists.txt",
           'set(_src_dir "${CMAKE_CURRENT_SOURCE_DIR}/src")\n'
           'if(NOT EXISTS "${_src_dir}/vpx/vpx_encoder.h")\n'
           "  add_library(nimrtc_vendor_libvpx INTERFACE)\n"
           "endif()\n"
           "add_library(nimrtc_vendor_libvpx STATIC src/decode.c)\n")
    _write(tree / "cmake" / "NimRTCVendored.cmake",
           "function(nimrtc_link_libvpx target)\n"
           "  if(TARGET nimrtc_vendor_libvpx)\n"
           "    target_link_libraries(${target} PRIVATE "
           "nimrtc_vendor_libvpx)\n"
           "  endif()\n"
           "endfunction()\n")
    # The vendor tree has to be POPULATED, or the helper is a no-op and
    # there is no archive to miss.
    _write(tree / "src" / "third_party" / "libvpx" / "src" / "vpx"
           / "vpx_encoder.h", "/* probe */\n")
    results = check_vendor_closure(tree)
    check(any("nimrtc_vendor_libvpx" in m for _, m in results),
          "a helper absent from the table must still contribute its "
          "archive to the closure, but got: %s"
          % [m for _, m in results])

    # 8. And the reverse: an unknown helper whose archive is in NEITHER
    #    list must be red.  This is the exact hole: the old code said
    #    "it is reported" and did not.
    tree = _synthetic_tree(tmp / "unknown_helper_unlisted",
                           install=["nimrtc_vendor_dav1d"],
                           chained=["nimrtc_vendor_dav1d"])
    _write(tree / "src" / "modules" / "vp9" / "CMakeLists.txt",
           "add_library(nimrtc_vp9 STATIC src/decoder.cpp)\n"
           "nimrtc_link_libvpx(nimrtc_vp9)\n")
    _write(tree / "src" / "third_party" / "libvpx" / "CMakeLists.txt",
           'set(_src_dir "${CMAKE_CURRENT_SOURCE_DIR}/src")\n'
           'if(NOT EXISTS "${_src_dir}/vpx/vpx_encoder.h")\n'
           "  add_library(nimrtc_vendor_libvpx INTERFACE)\n"
           "endif()\n"
           "add_library(nimrtc_vendor_libvpx STATIC src/decode.c)\n")
    _write(tree / "cmake" / "NimRTCVendored.cmake",
           "function(nimrtc_link_libvpx target)\n"
           "  if(TARGET nimrtc_vendor_libvpx)\n"
           "    target_link_libraries(${target} PRIVATE "
           "nimrtc_vendor_libvpx)\n"
           "  endif()\n"
           "endfunction()\n")
    _write(tree / "src" / "third_party" / "libvpx" / "src" / "vpx"
           / "vpx_encoder.h", "/* probe */\n")
    bad = [m for ok, m in check_vendor_closure(tree) if not ok]
    check(any("nimrtc_vendor_libvpx" in m for m in bad),
          "an unlisted archive behind an unknown helper must be red, "
          "but got: %s" % bad)

    # 9. A helper that links only the vendor SDK (NVENC / AMF /
    #    oneVPL / VA-API / DirectX MF) contributes no archive: the host
    #    already has those.  It must not be reported as a gap.
    tree = _synthetic_tree(tmp / "system_only",
                           install=["nimrtc_vendor_dav1d"],
                           chained=["nimrtc_vendor_dav1d"])
    _write(tree / "src" / "modules" / "nvcodec" / "CMakeLists.txt",
           "add_library(nimrtc_nvcodec STATIC src/decoder.cpp)\n"
           "nimrtc_link_nvenc(nimrtc_nvcodec)\n")
    _write(tree / "cmake" / "NimRTHwPlugins.cmake",
           "function(nimrtc_link_nvenc target)\n"
           "  if(NIMRTC_HW_HAVE_NVENC)\n"
           "    target_link_libraries(${target} PRIVATE NimRTC::nvenc)\n"
           "  endif()\n"
           "endfunction()\n")
    results = check_vendor_closure(tree)
    check(all(ok for ok, _ in results),
          "a helper that links only the vendor SDK must not be reported "
          "as a gap, but got: %s"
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
