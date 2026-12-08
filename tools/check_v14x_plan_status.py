# -*- coding: utf-8 -*-
"""Check the v1.4.x plan's claims against the tree.

`docs/plan/v1.4x-loss-layers-plan.md` section 10 lists the claims as a verification
table.  Each row is a `git grep` a person is meant to run by hand, and
hand-run checks drift: the tree moves, the plan does not, and the next
reader follows a table that describes a tree that no longer exists.

So the table is *executed* here.  Every row is a probe -- a search that
must come back empty (the feature is absent) or non-empty (it is
present) -- and the report is the verdict per row.

The discipline is the one `tools/check_v14_plan_status.py` established:

  - a row's expectation flips when its item lands.  A row that keeps
    asserting the absence of a thing that now exists reports STALE
    forever, and a permanent false alarm is how a checker teaches
    people to ignore it.
  - the self-test pins the verdict machinery (all four cases of
    expectation x found) and the one rule that keeps the table true:
    every item the plan marks CLOSED must have its rows expecting
    "present".  It deliberately does NOT pin any row's current value.

Usage:
    python tools/check_v14x_plan_status.py            # the report
    python tools/check_v14x_plan_status.py --json
    python tools/check_v14x_plan_status.py --strict   # non-zero on STALE
    python tools/check_v14x_plan_status.py --self-test

Same flags, same meanings as `check_v14_plan_status.py`.  The two used
to differ -- `--json` and `--strict` here, neither there -- which meant
"run the plan checker" was two commands with different outcomes, and a
CI step that ran one was not running the other.  CI runs both the same
way now, and neither with `--strict`: a plan that has moved on is a
documentation task, not a build failure.
"""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PLAN = ROOT / "docs" / "plan" / "v1.4x-loss-layers-plan.md"

# A plan row that marks an item CLOSED, in any of the write shapes the
# plan uses: the id cell (bare or **bold**), any number of middle cells,
# and a cell that *is* CLOSED.  The id class needs two uppercase
# characters after the first so `RTP` is not an id.  (The cell class
# excludes `*`, so a bold id's `**` cannot be mistaken for a cell.)
#
# The id cell is followed by *optional prose* before the cell ends, and
# the prose may carry a second id: the plan writes rows like
#
#     | **R5** (the multi-encoding ladder split) · **R6** (the second receive) | ...
#
# -- so the cell is matched up to its closing pipe, and every id in it
# is extracted.  A guard that only understood a bare id cell would not
# see R5 or R6 as closed, and so would not protect their rows: the very
# check that keeps a landed item's row flipped to "present" would go
# blind on exactly the rows the plan writes in its own shape.
#
# The id class is `[A-Z][A-Z0-9]+` -- two uppercase characters after the
# first -- so `RTP` is not an id.
#
# The id is **bold** in the plan's own rows (`**R5**`), and only the id
# itself is bold -- the prose that follows it in the same cell is not.
# The cell is therefore matched up to its closing pipe, and the ids are
# the **bold** tokens inside it.  Requiring the bold markers is what
# keeps a prose word out: `RED` in `**R1** (RED + the redundancy seam)`
# is not bold, so it is not an id.
CLOSED_ROW = (r"\|\s*((?:\s*\*{0,2}[A-Z][A-Z0-9]+\*{0,2}"
              r"[^\n|]*?)+)\|"
              r"(?:[^|\n]*\|){1,}\s*\*{0,2}CLOSED\.?\*{0,2}\s*\|")

# An id inside a cell, with its optional bold markers.
_ITEM_ID = r"\*{0,2}([A-Z][A-Z0-9]+)\*{0,2}"


def closed_items(text: str) -> set[str]:
    """The items the plan's tables declare CLOSED.

    A row's id cell may name one item or several, and it may carry
    prose around them.  Every id in the cell of a row that marks CLOSED
    is returned, so a slice that closes two items at once protects both
    of their rows.

    An id is a **bold** token in the plan's own rows.  Requiring the
    bold markers is what keeps a prose word out of the result:
    `**R1** (RED + the redundancy seam)` names **R1**, not `RED`.
    A cell that carries no bold token at all is a bare id cell
    (`| R6 | ... |`), and that one is taken whole.
    """
    found: set[str] = set()
    for match in re.finditer(CLOSED_ROW, text):
        cell = match.group(1)
        bold = re.findall(r"\*\*{1,2}([A-Z][A-Z0-9]+)\*{1,2}", cell)
        if bold:
            found.update(bold)
            continue
        bare = cell.strip().strip("*").strip()
        if re.fullmatch(r"[A-Z][A-Z0-9]+", bare):
            found.add(bare)
    return found


# --------------------------------------------------------------------------
# The probes
# --------------------------------------------------------------------------
#
# Each row is: (id, what the plan claims, expect, search-where, pattern)
#
#   expect "absent"  -- the pattern must NOT be found
#   expect "present" -- the pattern must be found
#
# The order follows section 10 of the plan.  The rows below are the
# baseline state (the 1.4.x line has not started), so most expect "absent"; the
# "F" rows are the foundations this plan builds on and must stay "present".

PROBES: list[tuple[str, str, str, str, str]] = [
    # -- F: foundations (already in the tree; not this plan's work) ----------
    ("F", "the RTX module parses the RFC 4588 payload", "present",
     "src/modules/rtx", r"ParsedPayload"),
    ("F", "the video RTX negotiation is wired", "present",
     "src/engine/src", "video_rtx_negotiation"),
    # The limiter lives with the video pipeline module, not with the
    # RTCP feedback surface -- checked 2026-11-26.
    ("F", "the keyframe limiter exists", "present",
     "src/modules/video_pipeline", "KeyframeLimiter"),
    ("F", "the bandwidth split rule exists", "present",
     "src/engine/src", "compute_video_stream_shares|bandwidth_allocation"),
    ("F", "the multi-stream model states the room for encodings",
     "present", "src/engine/src/video_stream_set.hpp", "several encodings"),
    ("F", "RtpPacketizer is the one landed collaborator", "present",
     "src/engine/src", "rtp_packetizer"),

    # -- R1: RED and the redundancy seam --------------------------------
    #
    # The claims read as **positive affirmations** of what landed, not
    # as negations.  A row whose text says "there is no X" while its
    # expectation is `present` is a lie on its face: the report prints
    # "ok  R1  there is no redundancy codec seam", which reads as "the
    # seam is absent" and is exactly backwards.  The prose is the part
    # a reader skims, so it has to say what the row actually asserts.
    ("R1", "the redundancy codec seam exists", "present",
     "src/plugins", "IRedundancyCodec"),
    # The SDP *parser* already reads a peer's `a=rtpmap:63 red/48000/2`
    # (a Chrome offer in its test); R1 added the RED *writer* and a RED
    # payload type of our own.  The probe looks for the write side only,
    # so the parser's fixture does not answer for it.
    ("R1", "the SDP writer emits a RED payload type", "present",
     "src/modules/sdp/src", r"red/"),
    # `git grep -w`-like: the opus plugin's "redundancy hint" comments
    # (in-band FEC percentage) are not a redundancy module.  Probe the
    # module directory's own name instead.
    ("R1", "the redundancy module exists", "present",
     "src/modules", r"modules/redundancy"),

    # -- R2: FEC ---------------------------------------------------------
    # R2 landed (`src/modules/fec/`): ULPFEC (RFC 5109) and FlexFEC
    # (RFC 8627) behind the R1 seam.  The row now expects it.
    ("R2", "the FEC schemes exist", "present",
     "src", "ulpfec|flexfec"),
    # The SDP still emits NO FEC attributes, and that is deliberate:
    # R2 negotiates the FEC payload type through the R1 seam rather
    # than writing FEC attributes into the SDP.  This row asserts a
    # property that still holds -- flipping it would make the table lie.
    ("R2", "the SDP emits no FEC attributes", "absent",
     "src/modules/sdp", "ulpfec|flexfec"),

    # -- R3: the layering model ------------------------------------------
    # The encoding list replaced the single-encoding field (the real
    # field name is `encodings`); the row now expects it.
    ("R3", "a stream still carries exactly one encoding", "present",
     "src/engine/src/video_stream_set.hpp", r"encodings"),

    # -- R4: simulcast negotiation ---------------------------------------
    ("R4", "the SDP negotiates simulcast", "present",
     "src/modules/sdp", r"a=simulcast|a=rid"),
    ("R4", "the engine negotiates simulcast", "present",
     "src/engine/src", "video_simulcast_negotiation"),

    # -- R5: the second split level --------------------------------------
    # R5 landed: `allocate_encoding_shares()` in engine_video_state.hpp
    # splits a stream's share among its encodings (the same
    # largest-remainder rule the session split uses).
    ("R5", "the engine splits a share per encoding", "present",
     "src/engine/src", "encoding_share|per_encoding_share"),

    # -- R6: SVC receive --------------------------------------------------
    # R6 landed: `src/modules/vp9/{include,src}/.../svc.*` parses the
    # VP9 payload descriptor and the Scalability Structure and computes
    # the ancestor dependency closure.
    ("R6", "the SVC spatial-layer receive exists", "present",
     "src/modules/vp9", "spatial_layer|ss_structure|dependency_descriptor"),

    # -- R7: the measurement ---------------------------------------------
    # R7 landed: `docs/benchmarks/v1.4x-loss-layers.md` -- the committed
    # artifact with the three baselines side by side.  It carries the
    # `rtx_only` / `fec_recovered` markers the plan's probe looks for.
    ("R7", "the committed loss artifact exists", "present",
     "docs/benchmarks", "rtx_only|fec_recovered"),

    # -- V2: the software AV1 encoder --------------------------------------
    # V2 landed (`slice/v2-svt-av1-roundtrip`): the vendored SVT-AV1
    # encoder is real behind `NIMRTC_VENDORED_SVT_AV1` (default OFF), so
    # the plan's §10 row is **CLOSED**.  The row is a **conjunction** --
    # the factory function *and* the implementation file must both be in
    # the tree, or the row goes STALE.
    ("V2", "the SVT-AV1 software AV1 encoder exists",
     "present",
     [("src/modules/av1/src", "make_svt_av1_encoder"),
      ("src/modules/av1/src", "svt_av1_encoder.cpp")],
     ""),

    # -- V3: the dav1d default posture -----------------------------------
    # V3 decided (plan section 8, V3-1): dav1d stays **OFF** by default
    # and ships as a documented opt-in variant.  The row is a
    # **conjunction** -- the README's posture line *and* the build
    # option must both say so.  Either half alone is not the posture.
    #
    # The README part matches the option's own table row, and requires
    # the row's *default cell* to be OFF.  The cell boundary matters:
    # a pattern that merely looked for "default" and "OFF" somewhere on
    # the line would keep matching a row that says "default ON" but
    # mentions OFF later in its prose -- a false ok, which is the one
    # failure mode a checker like this cannot afford.  So the pattern
    # pins the cell between the option's cell and the next one.
    #
    # The CMake part is the option declaration itself, and requires the
    # OFF that follows the option's name on the same line -- so a
    # `NIMRTC_PLUGINS_DAV1D` mentioned somewhere else in the file
    # cannot stand in for the declaration.
    ("V3", "the dav1d default posture is decided and agrees across the tree",
     "present",
     [("README.md",
       r"NIMRTC_PLUGINS_DAV1D`? \| \*{0,2}OFF\*{0,2} \(default\)"),
      ("CMakeLists.txt", r"option\(NIMRTC_PLUGINS_DAV1D.*OFF")],
     ""),

    # -- V5: the parallel-enablement slice --------------------------------
    # V5 moves the per-feature config keys out of `engine.hpp` and into
    # owner headers, so a later slice's write set no longer has to name
    # `engine.hpp`.  The row is a **conjunction** on purpose:
    #
    #   · the owner headers must EXIST (the move landed), and
    #   · each owner header must hold its own key.
    #
    # A half-done move -- headers created but empty -- therefore reads
    # as STALE rather than as progress, which is the honest verdict for
    # "not finished".
    ("V5", "the per-feature config keys live in owner headers",
     "present",
     [("src/engine/include/nimrtc/engine/fec_config.hpp",
       r"fec_scheme_name"),
      ("src/engine/include/nimrtc/engine/redundancy_config.hpp",
       r"redundancy_codec_name"),
      ("src/engine/include/nimrtc/engine/simulcast_config.hpp",
       r"simulcast_enabled"),
      ("src/engine/include/nimrtc/engine/svc_config.hpp",
       r"svc_receive_enabled")],
     ""),

    # The **negative** half of V5: `engine.hpp` must no longer *declare*
    # those keys.  It is a separate row because the two halves fail
    # independently -- the owner headers can exist while `engine.hpp`
    # still declares everything (the common half-done state), and a
    # single conjunction would report only "some part did not match"
    # without saying which.
    #
    # `expect` is "absent": the declaration shape must NOT be found in
    # `engine.hpp`.  The shape is `type + key + ;`, so the keys may
    # still be *mentioned* in `engine.hpp` (they must be -- the flat
    # `EngineConfig` fields stay for compatibility), but they may not be
    # *declared* there any more.
    ("V5", "engine.hpp no longer declares the per-feature config keys",
     "absent",
     "src/engine/include/nimrtc/engine/engine.hpp",
     r"std::string\s+fec_scheme_name\s*;|std::string\s+redundancy_codec_name\s*;|bool\s+simulcast_enabled\s*=|bool\s+svc_receive_enabled\s*="),
]


def search(where, pattern: str = "") -> list[str]:
    """Every match of `pattern` under `where`, as repo-relative paths.

    `where` may also be a **list** of (scope, pattern) parts, which is a
    conjunction: the row holds only when **every** part matches.

    For a conjunction the returned list names the parts that did
    **not** match -- it is the *failures*, not the hits.  For a single
    scope it is the matching paths, which is what its callers (and the
    self-test's fixtures) expect.  `probe_holds` is the one place that
    asks the question both shapes can answer.
    """
    if isinstance(where, list):
        failed: list[str] = []
        for scope, part in where:
            if not search(scope, part):
                failed.append("%s: %s" % (scope, part))
        return failed
    # A path with no wildcard and no `*.[ch]pp` suffix is a prefix
    # scope (a directory or a file); one with `*.ext` is a pathspec.
    # `git grep -- docs/benchmarks` would look for a *file* by that
    # name and silently match nothing, so the second shape matters.
    if "*" in where:
        pathspec = where
    elif re.search(r"\.(h|hpp|c|cc|cpp|md|py|json|txt)$", where):
        pathspec = where
    elif (ROOT / where).is_dir():
        pathspec = where.rstrip("/") + "/"
    else:
        pathspec = where
    proc = subprocess.run(
        ["git", "grep", "-l", "-E", pattern, "--", pathspec],
        cwd=ROOT, capture_output=True, text=True, encoding="utf-8",
        errors="replace")
    hits = []
    if proc.returncode in (0, 1):
        hits = [ln for ln in proc.stdout.splitlines() if ln.strip()]

    # `git grep` only sees **tracked** files.  A slice's new files are
    # untracked until they are committed -- which is exactly the window
    # in which a probe must be able to answer "did the item land?".
    # Without this, the row for a *new* header would report STALE for
    # the whole life of the slice and only turn green after the commit,
    # i.e. the probe would be reporting the commit rather than the work.
    #
    # The untracked files are searched with the same regex, over the
    # same scope, and their paths are added to the hit list.  The scope
    # is honoured by hand because `git grep` cannot be pointed at
    # untracked files.
    untracked = _untracked_files()
    if untracked:
        rx = re.compile(pattern)
        for rel in untracked:
            if not _in_scope(rel, where):
                continue
            try:
                text = (ROOT / rel).read_text(encoding="utf-8", errors="replace")
            except OSError:
                continue
            if rx.search(text):
                hits.append(rel)
    return hits


def _untracked_files() -> list[str]:
    """Every untracked, non-ignored file, as repo-relative paths."""
    proc = subprocess.run(
        ["git", "ls-files", "--others", "--exclude-standard"],
        cwd=ROOT, capture_output=True, text=True, encoding="utf-8",
        errors="replace")
    if proc.returncode != 0:
        return []
    return [ln for ln in proc.stdout.splitlines() if ln.strip()]


def _in_scope(rel: str, where) -> bool:
    """Does `rel` fall under the row's scope?

    Mirrors the pathspec shapes `search()` builds for `git grep`:
    a directory scope matches by prefix, a file scope matches
    exactly, and a wildcard scope matches by `fnmatch`.
    """
    if isinstance(where, list):
        return any(_in_scope(rel, (scope, "")) for scope, _ in where)
    if "*" in where:
        import fnmatch
        return fnmatch.fnmatch(rel, where)
    if re.search(r"\.(h|hpp|c|cc|cpp|md|py|json|txt)$", where):
        return rel == where
    if (ROOT / where).is_dir():
        return rel.startswith(where.rstrip("/") + "/")
    return rel == where


def probe_holds(where, pattern: str, expect: str) -> tuple[bool, list[str]]:
    """Does the row hold, and -- when it does not -- why not.

    A single-scope row holds when its pattern is found (`present`) or
    not (`absent`).  A conjunction holds when **every** part matched --
    and the note lists the parts that did not, so the report can say
    *which* half of the claim broke instead of shrugging.

    The two shapes are kept apart on purpose: a conjunction's empty
    failure list means "all parts matched", while a single scope's
    empty hit list means "nothing found".  Collapsing the two into one
    list would make every conjunction report `absent`.
    """
    if isinstance(where, list):
        failed = search(where, pattern)
        holds = not failed
        if expect == "absent":
            # A conjunction that expects absence asserts that *some*
            # part is absent -- that is the shape an "absent" row
            # wants.  It is rare, but it must not be silently wrong.
            holds = bool(failed)
        return holds, failed
    hits = search(where, pattern)
    found = bool(hits)
    return (expect == "present") == found, hits


def report_lines(
    probes: list[tuple[str, str, str, str, str]] | None = None,
) -> tuple[list[str], list[str]]:
    """The verdict per row, and the list of rows that no longer hold."""
    lines: list[str] = []
    stale: list[str] = []
    used = PROBES if probes is None else probes
    for item, claim, expect, where, pattern in used:
        ok, hits = probe_holds(where, pattern, expect)
        mark = "ok   " if ok else "STALE"
        note = ""
        if not ok:
            note = "   <- %s" % ", ".join(hits[:3])
            stale.append("%s: %s" % (item, claim))
        lines.append("  %s %-4s %s%s" % (mark, item, claim, note))
    return lines, stale


def self_test() -> int:
    """The fixture proves the checker can report stale, and cannot lie.

    A checker that always passes is worse than no checker: the next
    reader trusts it.  So the self-test pins the *verdict machinery*
    (the four cases of expectation x found) and the one property that
    makes the table true (a CLOSED item's rows expect "present").  It
    does not pin any row's current value -- rows flip as items land,
    and a self-test that failed when the tree improved would train
    people to ignore it.
    """
    failures = []

    def check(condition: bool, message: str) -> None:
        if not condition:
            failures.append(message)

    # A search that cannot match must find nothing, and a directory
    # that does not exist must not raise.
    check(search("src/engine", "zzz_no_such_symbol_zzz") == [],
          "a search for a symbol that does not exist must come back empty")
    check(search("zzz_no_such_dir", "anything") == [],
          "a search in a directory that does not exist must come back empty")
    # A search for something that does must find it.
    check(search("src/modules/rtx", "ParsedPayload") != [],
          "a search for a symbol that exists must come back non-empty")
    # A directory scope must search inside it, not for a file by its
    # name (`git grep -- docs/plan` searches a file called `plan` and
    # finds nothing).  This is the R7 shape: the directory exists, the
    # artifact does not.
    check(search("docs/plan", r"Plan opened") != [],
          "a directory scope must search inside it, not for a file "
          "by its name")
    check(search("docs/benchmarks/*.json", r"\"t_s\"") != [],
          "a pathspec scope must search only the files it names")

    # The report runs and reports every probe.
    lines, stale = report_lines()
    check(len(lines) == len(PROBES), "every probe must be reported")
    check(isinstance(stale, list), "the report must return a stale list")

    # The verdict machinery: all four cases, each with the verdict
    # written out by hand.
    present_symbol = "video_rtx_negotiation"
    missing_symbol = "zzz_no_such_symbol_zzz"
    cases = [
        ("present", present_symbol, False),
        ("present", missing_symbol, True),
        ("absent", present_symbol, True),
        ("absent", missing_symbol, False),
    ]
    for expect, pattern, must_be_stale in cases:
        probes = [("ZZ", "synthetic", expect, "src/engine", pattern)]
        case_lines, case_stale = report_lines(probes)
        check(len(case_lines) == 1,
              "the synthetic probe must produce exactly one row")
        reported = bool(case_stale)
        check(reported == must_be_stale,
              "expect=%s, pattern=%r: the row must be %s, but the "
              "checker reported %s"
              % (expect, pattern,
                 "stale" if must_be_stale else "ok",
                 "stale" if reported else "ok"))
        marker_stale = case_lines[0].lstrip().startswith("STALE")
        check(marker_stale == reported,
              "the printed marker and the stale list must agree "
              "(expect=%s, pattern=%r)" % (expect, pattern))

    # The **conjunction** verdict, pinned the same way: a row whose
    # scope is a list of (scope, pattern) parts holds only when
    # *every* part matched.
    #
    # This is V3's row (and V2's), and it is the case a single-scope
    # probe cannot express: the posture is a claim about two files
    # agreeing.  The self-test has to pin it, because a conjunction
    # that silently degraded into "any part matched" would report
    # `ok` while the README and the build configuration had drifted
    # apart -- a false ok, which is exactly the failure the row exists
    # to catch.
    conjunction_cases = [
        # (parts, expect, must_be_stale)
        ([("src/modules/rtx", "ParsedPayload"),
          ("src/engine/src", "video_rtx_negotiation")], "present", False),
        # one part missing -> the whole row must go stale
        ([("src/modules/rtx", "ParsedPayload"),
          ("src/engine/src", "zzz_no_such_symbol_zzz")], "present", True),
        # the other part missing -> same
        ([("src/modules/rtx", "zzz_no_such_symbol_zzz"),
          ("src/engine/src", "video_rtx_negotiation")], "present", True),
        # both missing -> same
        ([("src/modules/rtx", "zzz_no_such_symbol_zzz"),
          ("src/engine/src", "zzz_no_such_symbol_zzz")], "present", True),
    ]
    for parts, expect, must_be_stale in conjunction_cases:
        probes = [("ZZ", "synthetic conjunction", expect, parts, "")]
        case_lines, case_stale = report_lines(probes)
        check(len(case_lines) == 1,
              "the synthetic conjunction must produce exactly one row")
        reported = bool(case_stale)
        check(reported == must_be_stale,
              "a conjunction with %d part(s) matching must be %s, but the "
              "checker reported %s"
              % (sum(1 for scope, pat in parts if search(scope, pat)),
                 "stale" if must_be_stale else "ok",
                 "stale" if reported else "ok"))
        marker_stale = case_lines[0].lstrip().startswith("STALE")
        check(marker_stale == reported,
              "the printed marker and the stale list must agree for a "
              "conjunction")

    # A conjunction that fails must say **which** part failed.  A
    # report that just says STALE leaves the reader guessing which
    # file drifted, and the whole point of the row is to name it.
    probes = [("ZZ", "synthetic conjunction",
               "present",
               [("src/modules/rtx", "ParsedPayload"),
                ("src/engine/src", "zzz_no_such_symbol_zzz")], "")]
    case_lines, _ = report_lines(probes)
    check("src/engine/src" in case_lines[0],
          "a failing conjunction must name the part that failed")

    # The table must agree with the plan: an item the plan declares
    # CLOSED must have its rows expecting "present".  The extraction
    # runs against a synthetic plan, not the real one -- if it ran
    # against the real one the check would be vacuous today (nothing
    # is closed) and would silently stop working the day the plan's
    # wording changed.
    # Two write shapes: the plan's own table splits the ID across
    # `**R4**` / `CLOSED` with a middle column between them, so the
    # section is matched anywhere in the row.  The class deliberately
    # requires two uppercase letters after the first, so `RTP` is not an
    # id.
    #
    # The other two shapes are the ones the plan actually writes:
    # the id cell carries prose after the id, and one row carries two
    # ids separated by a middle dot.  A guard that missed either would
    # not protect that row's items.
    synthetic = (
        "| **R4** | some claim | CLOSED |\n"
        "| R6 | some claim | CLOSED |\n"
        "| **R1** (RED + the redundancy seam) | some claim | **CLOSED.** | x |\n"
        "| **R5** (the ladder split) \xc2\xb7 **R6** (the second receive) "
        "| some claim | **CLOSED.** | x |\n"
        "| R5 | still open | absent |\n"
    )
    closed = closed_items(synthetic)
    check(closed == {"R1", "R4", "R5", "R6"},
          "the CLOSED extraction must find R1, R4, R5 and R6 in the "
          "synthetic plan -- an id cell with prose after the id and a "
          "cell with two ids must both yield their ids -- but found %s"
          % sorted(closed))
    # The rule is *corpus-shaped*: stale rows for closed items, per the
    # clause.  Today's R4 / R6 rows expect "absent" (their items are not
    # closed), so the synthetic plan must be judged against a synthetic
    # corpus, not against PROBES -- otherwise the self-test would fail
    # on a plan that is merely *behind* and pass on one that is
    # permanently wrong.
    corpus = {
        "R4": [("R4", "no simulcast (sdp)", "absent", "sdp", "x"),
               ("R4", "no simulcast (engine)", "present", "e", "x")],
        "R6": [("R6", "no spatial layers", "absent", "vp9", "x")],
        "R5": [("R5", "no share", "absent", "e", "x")],
        "R1": [("R1", "no redundancy seam", "absent", "e", "x")],
    }
    clause_failures: list[str] = []
    for item in sorted(closed):
        rows = corpus.get(item, [])
        if not rows:
            clause_failures.append("%s has no rows" % item)
        for _, _, expect, _, _ in rows:
            if expect != "present":
                clause_failures.append("%s: %s" % (item, expect))
    check(clause_failures == ["R1: absent", "R4: absent", "R5: absent",
                              "R6: absent"],
          "the CLOSED clause must flag every row of a closed item that "
          "does not expect 'present', and only those; it flagged %s"
          % clause_failures)
    skip = set(closed)
    for item, rows in corpus.items():
        if item in skip:
            continue
        check(all(r[2] == "absent" for r in rows),
              "an open item's rows must not be flagged")
    # The SDP row is *deliberately* still `absent`: R2 negotiates the FEC
    # payload type through the R1 seam and writes NO FEC attribute into
    # the SDP.  It asserts a property that still holds, not the mere
    # existence of a thing -- so it is exempt from "closed => present".
    #
    # The exemption is a per-row declaration, not a wildcard: it names
    # the one row it applies to, and it says WHY (the property).  A
    # blanket exemption would turn the rule off; this keeps it on for
    # every other row.
    ABSENT_OK_WHEN_CLOSED = {
        ("R2", "the SDP emits no FEC attributes"):
            "R2 negotiates the FEC payload type through the R1 seam "
            "and deliberately writes no FEC attribute into the SDP",
        ("V5", "engine.hpp no longer declares the per-feature config keys"):
            "V5 moved the config keys' DECLARATION into the owner "
            "headers; the keys are still mentioned in engine.hpp (the "
            "flat EngineConfig fields stay for compatibility), so this "
            "row asserts the declaration is gone -- a property that "
            "still holds, not the existence of a thing",
    }

    # The clause, applied to the real plan: every item it marks CLOSED
    # must have a row here that expects "present".  R1, R3 and R4 are
    # CLOSED there (`version/v7`), so the clause now holds their rows
    # to "present"; the corpus above pins the same behaviour for the
    # items still open, so it cannot rot silently until the day it
    # first matters.
    if PLAN.exists():
        text = PLAN.read_text(encoding="utf-8")
        for item in sorted(closed_items(text)):
            rows = [p for p in PROBES if p[0] == item]
            check(bool(rows),
                  "the real plan declares %s CLOSED, but the checker has "
                  "no row for it" % item)
            for _, claim, expect, _, _ in rows:
                if expect == "present":
                    continue
                exempt = ABSENT_OK_WHEN_CLOSED.get((item, claim))
                if exempt is None:
                    check(False,
                          "the real plan declares %s CLOSED, so every row "
                          "must expect 'present'; a row that still expects "
                          "'absent' is a permanent false alarm" % item)
                else:
                    # An exemption must itself still be true: the property
                    # it names has to hold in the tree, or the exemption
                    # has rotted into a licence to lie.
                    scope = [p for p in PROBES
                             if p[0] == item and p[1] == claim][0][3]
                    check(search(scope, [p for p in PROBES
                                         if p[0] == item
                                         and p[1] == claim][0][4]) == [],
                          "the exemption for %s's %r row is no longer true: "
                          "%s still matches under %s"
                          % (item, claim, exempt, scope))

    if failures:
        print("FAIL -- the self-test caught a misclassification:")
        for f in failures:
            print("  - %s" % f)
        return 1
    print("PASS -- the self-test confirms every classification.")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--self-test", action="store_true",
                        help="check the checker")
    parser.add_argument("--json", action="store_true",
                        help="machine-readable output")
    parser.add_argument("--strict", action="store_true",
                        help="exit non-zero on any STALE row")
    args = parser.parse_args()

    if args.self_test:
        return self_test()

    lines, stale = report_lines()

    if args.json:
        print(json.dumps({
            "claims": len(lines),
            "stale": len(stale),
            "rows": [ln.strip() for ln in lines],
        }, indent=2))
    else:
        print("v1.4.x plan status -- %d claim(s) checked against the tree"
              % len(lines))
        for line in lines:
            print(line)
        if stale:
            print()
            print("%d claim(s) in the plan no longer hold:" % len(stale))
            for row in stale:
                print("  - %s" % row)
            print()
            print("The plan's section 10 describes a tree that has moved")
            print("on.  Flip the row (docs/plan/v1.4x-loss-layers-plan.md) or the next")
            print("reader follows a table that is not true.")

    if stale and args.strict:
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
