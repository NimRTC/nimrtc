#!/usr/bin/env python3
"""check_engine_layering.py — the ADR-025 Layering Invariant 4 guard.

`AGENTS.md` L4 says the engine "only orchestrates plugins; it does not
directly include any concrete module's header".  That sentence was not
true of the code for a long time, and ADR-025 rewrote it into something
that *is* true: the engine may include a **named, enumerated set** of
concrete modules, and everything else goes through a `plugins::I*` seam.

The point of naming the set is that the question "does `src/engine/`
include anything outside the table and the `plugins::` seams?" then has
a finite answer, and a reviewer -- or this script -- can check it
mechanically.  Before ADR-025 the invariant was violated on every
screen, so it had no reviewing power at all.

This guard *is* that mechanical check.  It walks the engine's
translation units, collects every `#include <nimrtc/...>` and
classifies it:

  * `nimrtc/core/...`, `nimrtc/plugins/...`, `nimrtc/engine/...` — the
    stable type layer and the seams.  Always allowed.
  * The exempted modules (below).  Allowed, and *named*, so the
    exemption is visible rather than implied.
  * Anything else — a violation.

A second rule runs on top of the first.  ADR-025 Decision 4 says the
engine's concrete `rtp::` *wire use* is concentrated in one of two
files -- the RTP packet building in `rtp_packetizer.cpp`, and (since
the v1-rtcp-processor-collaborator slice) the RTCP wire handling in
`rtcp_processor.cpp` -- so that the engine's exemption has a visible
boundary.  The module-level rule cannot enforce that on its own --
`nimrtc/rtp/packet.hpp` is allowed *everywhere* as far as the exemption
list is concerned -- so the guard checks the concentration separately,
at the symbol level: `rtp::PacketBuilder` may be named in exactly one
engine file, and each concrete RTCP type may be named in exactly one
engine file too (with the one scratch exemption recorded below).

A third rule guards the *size* of the engine's internal state header.
The remediation plan §4.3 (D1) split `engine_impl.hpp` from 1076 lines
down to under 400, and the line has already been pushed back over
twice by unrelated features -- the remote-desktop multi-stream work
took it to 423, the QoE collector to 391.  A budget that lives only in
a prose document is a budget that evaporates the next time a feature
lands; this rule makes the line count a *checkable* property.

A fourth rule (v1-transport-manager-tick) guards the *concentration* of
the concrete transport backends.  The A4 slices moved the engine's
transport plane into the private `detail::TransportManager` collaborator,
so `engine_transport.cpp` is left with forwarding stubs and the concrete
ICE / DTLS / SRTP type names have exactly one legitimate home:
`transport_manager.cpp`.  Like the Decision 4 rule this is a symbol-level
scan, and it reads `.cpp` files only (spec §二) -- so the `.hpp` forward
declarations in `transport_manager.hpp` and the engine-impl's
`unique_ptr<SrtpContext>` member are out of its reach.

Two things make the guard worth having rather than merely nice:

  * A violation is a **new** concrete dependency, and it is exactly the
    kind of drift that a code review does not catch by eye: a
    `#include` is one line, and the coupling it creates is not.
  * The check is cheap and needs no build, so it runs on every push.

The exemption list is the one ADR-025 Decision 1 enumerates, plus the
three modules that the Phase 4.2 / D2 work added concrete engine
includes to (`video_frame`, `video_sdp_attributes`, `video_stats`).
Those three are *not* silently permitted: they are listed here, in the
guard, so a reader can see that the engine reaches into them, and a
future change that removes one of them gets the list updated rather
than the exemption quietly growing.

Usage:
    python tools/check_engine_layering.py [--repo-root ROOT] [--verbose]
    python tools/check_engine_layering.py --self-test

Exit code 0 when every include is allowed, 1 otherwise.

`--self-test` builds a synthetic engine tree and asserts that the
checker classifies each shape correctly.  A guard that cannot fail is
a decoration, so the self-test runs in CI.
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

# ---------------------------------------------------------------------------
# The rules
# ---------------------------------------------------------------------------

# `#include <nimrtc/<module>/<rest>` or `#include "nimrtc/<module>/<rest>"`.
INCLUDE_RE = re.compile(
    r'^\s*#\s*include\s*[<"](nimrtc/([a-z0-9_]+)/[^">]+)[">]',
    re.MULTILINE,
)

# The header prefixes that are always allowed: the stable type layer, the
# plugin seams, and the engine's own public headers.
ALWAYS_ALLOWED = frozenset({"core", "plugins", "engine"})

# ADR-025 Decision 1's enumerated exemption, plus the three modules the
# Phase 4.2 / D2 work added a concrete engine include to.
#
# The ADR's own table reads:
#
#   sdp::   — the session description is the contract everything is
#             written against
#   rtp::   — the packet builder is on the zero-allocation hot path
#   ice::   — the ICE transport's concrete state and role enums
#   dtls::  — the DTLS session's address / role / state types
#   srtp::  — the SRTP context's crypto-suite enum
#   audio3a::  — the 3A pipeline's config and frame types
#   transport:: — the transport-stack / selector / strategy types
#   web_transport:: — the WebTransport session's config and factory types
#
# and the three added by D2:
#
#   video_frame:: — the engine stages the caller's frame into a
#                   VideoFrameBuffer, so it builds the concrete type
#   video_sdp_attributes:: — the SDP attribute vocabulary the video
#                   negotiation path reads and writes
#   video_stats:: — the quality counters, behind the
#                   `video_stats_bridge.hpp` adapter
#   rtx::    — the RFC 4588 retransmission *payload format* (the two-octet
#              OSN header) and the `apt=` SDP parameter.  The engine
#              reads the peer's `apt=` line to learn which payload type
#              carries the retransmissions, and writes its own — the
#              same role `video_sdp_attributes` plays for the codec
#              format parameters: an SDP attribute vocabulary the
#              negotiation path reads and writes.
#
# `h264` is deliberately *not* in this list.  It used to be included
# behind `NIMRTC_HAS_H264` purely as a link-time registration
# convenience; ADR-025 Decision 1 said the include was "scheduled for
# removal when the engine's default-registrar table (D1) is split out
# of engine_impl.hpp".  That split has landed -- the registrar table
# lives in `src/core/src/pal_default_registrars.cpp` -- so the include
# is gone, and re-adding it fails this guard.
EXEMPT_MODULES = frozenset({
    "sdp",
    "rtp",
    "rtx",
    "ice",
    "dtls",
    "srtp",
    "audio3a",
    "transport",
    "web_transport",
    "video_frame",
    "video_sdp_attributes",
    "video_stats",
})

# ---------------------------------------------------------------------------
# The ADR-025 Decision 4 rule: the concrete `rtp::` wire use is
# concentrated in one of two files.
# ---------------------------------------------------------------------------
#
# ADR-025 Decision 1 exempts the `rtp` module from Layout Invariant 4,
# and Decision 4 says the exemption is only honest if the concrete use
# is *concentrated*: a reader must be able to look at one file and see
# every place the engine touches the RTP wire format.
#
# The rule this guard enforces is **symbol-level**, not include-level:
#
#   * `rtp::PacketBuilder` -- the outbound RTP packet constructor --
#     may be *named* in exactly one engine file: `rtp_packetizer.cpp`.
#   * the RTCP wire handling -- the report / XR / TMMBR types below --
#     may be *named* in exactly one engine file: `rtcp_processor.cpp`
#     (the v1-rtcp-processor-collaborator slice), apart from the one
#     scratch exemption recorded with the map.
#
# Why the symbol and not the header: the engine legitimately uses the
# RTP module for two different concerns, and the plan gives each of
# them its own collaborator (§4.3):
#
#   * **building** outbound packets -- `RtpPacketizer`.  The engine
#     must not hand-assemble an RTP header anywhere else: a fix to the
#     header format has to land in one place, or the audio path and
#     the video path drift apart.
#   * **parsing** inbound packets and RTCP -- `RtcpProcessor`, which
#     owns the demux, the receiver report, the XR blocks and the
#     TMMBR / TMMBN plane, so a fix to the RTCP wire format lands in
#     one place too.
#
# An include-level rule ("only `rtp_packetizer.cpp` may include
# `nimrtc/rtp/packet.hpp`") would forbid the receive side too, which is
# not what the ADR asks for -- and it would force the receive-side
# parser to be reached through a header that names it anyway.  The
# symbol-level rule checks the thing the ADR actually cares about:
# that the engine touches the wire format in the two places the plan
# names.
#
# This is the failure mode the guard exists to catch.  The module-level
# rule answers "is this module allowed?"; this one answers "is this
# *use* of the module in the one place the ADR says it is?".

# The concrete `rtp::` symbols that may be named in exactly one engine
# file, and the file that owns them.
#
# ADR-025 Decision 4 concentrated the *outbound* RTP packet building in
# `rtp_packetizer.cpp`.  v1.4 plan A3 (the `RtcpProcessor` collaborator)
# extends the same shape to the *RTCP* vocabulary: the compound-packet
# demultiplex, the report builders and the RFC 3611 / RFC 5104 parsers
# all live in `rtcp_processor.cpp`.
#
# The two sides are separate rules on purpose: an include-level rule
# would forbid the *legal* half of each side.  What the rule really
# says is "a given piece of the `rtp` module's vocabulary has ONE owner
# in the engine", and the owner is named here.
CONCENTRATED_SYMBOLS = {
    # ---- The send side (ADR-025 Decision 4) ---------------------------
    "rtp::PacketBuilder": "rtp_packetizer.cpp",
    # The RTCP wire handling (v1.4 plan A3): the sibling of the
    # packet-builder rule, for the receive / report side.  Each type is
    # one the ADR-025 exemption permits, and each is *named* only in
    # `rtcp_processor.cpp` (plus the scratch exemption below).
    #
    # The demultiplex of a compound RTCP datagram (RFC 3550 §6.1).
    "rtp::demux_rtcp": "rtcp_processor.cpp",
    # The vocabulary of the demultiplexed blocks.
    "rtp::RtcpBlock": "rtcp_processor.cpp",
    "rtp::RtcpBlockKind": "rtcp_processor.cpp",
    # The two report builders (RFC 3550 §6.4.1 / §6.4.2).
    "rtp::SrBuilder": "rtcp_processor.cpp",
    "rtp::RrBuilder": "rtcp_processor.cpp",
    "rtp::ReportBlock": "rtcp_processor.cpp",
    # The Sender Report itself.  It is the one piece of the RTCP
    # vocabulary the media path touches: the RTCP processor parses it, and
    # the timeline seam hands it over as an opaque pointer.  Registering it
    # is what makes that handover an *exception* rather than an
    # unregistered hole (ZD-054: it used to be in neither list).
    "rtp::SenderReport": "rtcp_processor.cpp",
    # The RFC 3611 extended report: the blocks, the builders and the
    # parser.
    "rtp::XrBlock": "rtcp_processor.cpp",
    "rtp::XrBlockType": "rtcp_processor.cpp",
    "rtp::XrDlrrSubReport": "rtcp_processor.cpp",
    "rtp::XrStatisticsSummary": "rtcp_processor.cpp",
    "rtp::XrPacket": "rtcp_processor.cpp",
    "rtp::build_xr": "rtcp_processor.cpp",
    "rtp::parse_xr_packet": "rtcp_processor.cpp",
    # The RFC 5104 TMMBR / TMMBN exchange.
    "rtp::TmmbrEntry": "rtcp_processor.cpp",
    "rtp::build_tmmbr": "rtcp_processor.cpp",
    "rtp::build_tmmbn": "rtcp_processor.cpp",
    "rtp::parse_tmmbr_message": "rtcp_processor.cpp",
    "rtp::ntp64_from_system_clock": "rtcp_processor.cpp",
}

# The narrow exemptions.  Each entry is (file, symbol): that one file may
# name that one symbol, and nothing else.
#
# This table is the SINGLE SOURCE OF TRUTH for what the engine is allowed to
# name outside a symbol's owner (ZD-054, decision "opt3").  The slice specs
# that describe the guard quote *this* table instead of restating it in
# prose -- two copies of the same list, synced by hand, is how an exception
# ends up registered in neither (the `engine_media.cpp x rtp::SenderReport`
# case: the spec's acceptance point listed four symbols, this table had a
# different four, and `SenderReport` was in neither).
CONCENTRATION_EXEMPTIONS = frozenset({
    # `engine_scratch.hpp` carries the receive path's reusable demultiplex
    # buffer, which must be a concrete `rtp::RtcpBlock` vector (the
    # zero-allocation hot path -- the block type is what `rtp::demux_rtcp`
    # fills).
    ("engine_scratch.hpp", "rtp::RtcpBlock"),
    # `engine_media.cpp` hands the peer's Sender Report to the timeline
    # tracker through an opaque `const void*` callback, and the callback --
    # the only place that names the concrete type -- casts it back with
    # `static_cast<const rtp::SenderReport*>`.  The type cannot be named
    # anywhere else without the collaborator's header growing the concrete
    # `rtp::` vocabulary it is deliberately free of.
    ("engine_media.cpp", "rtp::SenderReport"),
})

# ---------------------------------------------------------------------------
# The v1-transport-manager-tick rule: the concrete transport backend types
# are concentrated in TransportManager.
# ---------------------------------------------------------------------------
#
# The A4 slices (A4b1-A4b6) moved the engine's transport plane into the
# private `detail::TransportManager` collaborator, so the concrete ICE /
# DTLS / SRTP backends have exactly one legitimate window onto the engine:
# `transport_manager.cpp`.  `engine_transport.cpp` is left with forwarding
# stubs, and every other engine file must reach the backends through the
# `plugins::I*` seams or through `TransportManager`.
#
# Like the Decision 4 rule this is **symbol-level**, not include-level:
# the concrete backend *type names* below may be named in exactly one
# engine `.cpp` file -- `transport_manager.cpp` -- apart from the one
# scratch exemption recorded with the map.  (An include-level rule would
# be wrong twice: `engine_impl.hpp` legitimately holds a
# `unique_ptr<SrtpContext>` member, and the `.hpp` forward declarations
# in `transport_manager.hpp` are declarations, not uses.)
#
# The scan reads **`.cpp` files only** (spec §二): naming the type in a
# `.hpp` is exempt.  This is what keeps both the forward declarations in
# `transport_manager.hpp` (`class SrtpContext;`) and the engine-impl
# member `unique_ptr<srtp::SrtpContext> srtp;` out of the rule's reach --
# the former is a pure declaration shape the spec allows, and the latter
# is the engine's own held state (A4b1: "the engine still owns the five
# transport members; the manager holds references").  Comments and string
# literals are stripped first, so a doc-comment mention is not a use.

# The concrete transport backend types that may be named in exactly one
# engine `.cpp` file, and the file that owns them.
TRANSPORT_CONCENTRATED_SYMBOLS = {
    "ice::IceTransport": "transport_manager.cpp",
    "DtlsSessionWolfSSL": "transport_manager.cpp",
    "DtlsSession": "transport_manager.cpp",
    "SrtpContext": "transport_manager.cpp",
}

# One narrow exemption.  `engine_transport_stats.cpp` reaches the concrete
# DTLS type for the single state-name map
# (`nimrtc::dtls::DtlsSession::state_name(...)`, the one code-level use
# that survived the move); that one file may name `DtlsSession`, and
# nothing else.  Every other transport backend type stays concentrated in
# `transport_manager.cpp`.
TRANSPORT_CONCENTRATION_EXEMPTIONS = frozenset({
    ("engine_transport_stats.cpp", "DtlsSession"),
})

# ---------------------------------------------------------------------------
# The v1.4 plan A1 rule: the *video plane's* concrete vocabulary is
# concentrated in one file.
# ---------------------------------------------------------------------------
#
# The `video_frame` / `video_sdp_attributes` / `video_stats` modules are
# on the module-level exemption list, so the engine may include their
# headers anywhere.  That exemption is only honest if the *use* of those
# modules is concentrated the way ADR-025 Decision 4 concentrates the
# RTP vocabulary -- and after the A1 slice it is: the video plane's
# orchestration lives in `detail::VideoPipeline`, and the concrete video
# types are named in `video_pipeline.cpp` only.
#
# Without this rule the exemption is a licence to spread: any engine
# file could name `video_frame::VideoFrameBuffer` again, and the
# collaborator would stop being the single owner of the video plane.
#
# The symbols below are the concrete video types the engine builds, and
# the file (or files) that own them.
#
# A symbol with **one** owner is a symbol the A1 slice concentrated:
# before the slice, the engine named the decoded frame's layout and the
# GPU surface types wherever it liked; now `video_pipeline.cpp` is the
# only file that names them, and this rule keeps it that way.
#
# A symbol with **two** owners has a second owner that is *not* a
# layering violation but a genuine second concern:
#
#   * `engine_video_staging.hpp` owns the *staging* vocabulary — the
#     buffer type the caller's frame is staged into, and the colour
#     conversions that staging performs.  It is the adapter, and the
#     adapter is what the collaborator calls.
#   * `engine_video_params.hpp` owns the *scaling* vocabulary — the
#     ROI's scale factor.
#   * `engine_scratch.hpp` owns the *pool* — the buffer the staging
#     adapter draws from.
#   * `engine_gpu_mailbox.hpp` and `engine_video_pump.cpp` own the
#     *extra-stream* GPU surface — the mailbox that carries a capture
#     device's surface to the tick thread.
#   * `video_stats_bridge.hpp` owns the *quality counters* — it is the
#     adapter that makes the `video_stats` module optional.
#   * `video_negotiation.hpp` and `engine_signaling.cpp` own the *SDP
#     attribute* vocabulary — the format parameters the negotiation
#     path reads and writes.  Negotiation is not the video *plane*.
#
# The rule's value is the same for both kinds: a symbol that already
# has an owner may not acquire a *new* one.  A new file that names
# `video_frame::VideoFrameBuffer` is a violation, which is exactly the
# drift the A1 slice set out to stop.
#
# The rule is symbol-level, for the same reason ADR-025 Decision 4's is:
# an include-level rule would forbid the *legal* half of each use (the
# plugin seams are named everywhere), and the question the rule really
# asks is "does this piece of the video vocabulary have ONE owner in the
# engine?".
#
# `nimrtc::video_pipeline::` (the *module*) is deliberately NOT in this
# list: it is a plugin-implementation module, reached through the
# `plugins::IVideo*` seams, and the engine names none of its types.
VIDEO_CONCENTRATED_SYMBOLS = {
    # ---- The A1 slice's own concentrations (one owner each) -----------
    "video_frame::VideoFrameLayout": ("video_pipeline.cpp",),
    "video_frame::is_planar_yuv_420": ("video_pipeline.cpp",),
    "video_frame::GpuHandle": ("video_pipeline.cpp",),
    "video_frame::GpuBackend": ("video_pipeline.cpp",),

    # ---- The staging adapter's vocabulary -----------------------------
    "video_frame::VideoFrameBuffer": ("video_pipeline.cpp",
                                      "engine_video_staging.hpp"),
    "video_frame::VideoFrameBufferPool": ("engine_video_staging.hpp",
                                           "engine_scratch.hpp"),
    "video_frame::convert_bgra_to_i420": ("engine_video_staging.hpp",),
    "video_frame::convert_nv12_to_i420": ("engine_video_staging.hpp",),
    "video_frame::compute_layout": ("engine_video_staging.hpp",),

    # ---- The ROI scaling vocabulary -----------------------------------
    "video_frame::scale_region": ("engine_video_params.hpp",),

    # ---- The extra-stream GPU surface ---------------------------------
    "video_frame::GpuBuffer": ("video_pipeline.cpp",
                               "engine_gpu_mailbox.hpp",
                               "engine_video_pump.cpp"),

    # ---- The SDP attribute vocabulary (the negotiation path) ----------
    "video_sdp_attributes::": ("video_negotiation.hpp",
                               "engine_signaling.cpp"),

    # ---- The quality counters (behind the adapter) --------------------
    "video_stats::": ("video_stats_bridge.hpp",),
}

# ---------------------------------------------------------------------------
# The v1.4 plan A2 rule: the *audio plane's* concrete vocabulary is
# concentrated in one file.
# ---------------------------------------------------------------------------
#
# The `audio3a` module is on the module-level exemption list (it is one of
# the ADR-025 EXEMPT modules), so the engine may include its header
# anywhere.  That exemption is only honest if the *use* of the module is
# concentrated the way ADR-025 Decision 4 concentrates the RTP vocabulary
# -- and after the A2 slice it is: the audio plane's orchestration lives
# in `detail::AudioPipeline`, and the concrete fallback types are named in
# `audio_pipeline.cpp` only.
#
# The symbols below are the concrete `audio3a` types the engine builds
# when no 3A plugin was registered (`AudioPipeline::init_audio_modules`).
# The *interface* (`audio3a::IAudio3A`) is deliberately NOT here -- it is
# the module's own seam shape, the same precedent as `IDtlsSession` on the
# transport side, and the engine names it nowhere at all after A2 (the
# type-erased `shared_ptr<void>` in `engine_impl.hpp` hides it).
AUDIO_CONCENTRATED_SYMBOLS = {
    # The no-3A fallback the engine installs when the configured backend
    # was not registered.
    "audio3a::NullAudio3A": "audio_pipeline.cpp",
    # The fallback's configuration (sample rate and channel counts).
    "audio3a::Config": "audio_pipeline.cpp",
    # The fallback's capture / render frame shape.
    "audio3a::Frame": "audio_pipeline.cpp",
}

# ---------------------------------------------------------------------------
# The remediation plan §4.3 (D1) rule: the engine's internal state header
# must stay under its line budget.
# ---------------------------------------------------------------------------
#
# `engine_impl.hpp` is the engine's private state header.  It used to be
# a 1076-line catch-all; D1 split it into "the engine's own composition"
# plus named collaborators, and the acceptance criterion was that the
# header drops below 400 lines.
#
# The criterion was met -- and then broken twice, by features that had
# nothing to do with the engine's structure:
#
#   * the remote-desktop multi-stream / sync / control planes took it
#     from 394 back up to 423;
#   * the QoE collector took it up to 391.
#
# Both were fixed by moving the offending state into a collaborator, and
# both fixes were the *right* fix -- the header was growing because new
# state was being added to it rather than next to it.  But the fix
# depended on someone noticing.  This rule is that noticing, automated.
#
# Why the budget is a *line count* and not something more precise: the
# point of the rule is not to police the header's contents (that is what
# the collaborator split is for), it is to make the header's growth
# *visible at review time*.  A member count would be a worse proxy --
# it would move when a comment moves -- and a "no new member in Impl"
# rule would duplicate a judgement a reviewer makes better by reading
# the header.
#
# The budget counts lines the way `wc -l` does: the number of newline
# characters.  That is the measure the plan's own history recorded
# (1076 / 394 / 423 / 391 / 381), so the guard and the document agree.
#
# What to do when the guard fires: the new state belongs in a named
# collaborator under `src/engine/src/`, next to the state it belongs
# with -- `engine_audio_state.hpp`, `engine_video_state.hpp`,
# `engine_feedback_state.hpp` and the rest.  See
# `docs/plan/architecture-remediation-plan.md` §4.3.

# The header the budget applies to, relative to the repository root.
STATE_HEADER = Path("src/engine/src/engine_impl.hpp")

# The maximum number of lines the header may have.
STATE_HEADER_MAX_LINES = 400

# The engine's own source root, relative to the repository root.
ENGINE_DIR = Path("src/engine")

# The source suffixes the guard reads.
SOURCE_SUFFIXES = (".cpp", ".hpp", ".h", ".cc")


def _read_text(path: Path) -> str:
    """Read a text file, tolerating a file that vanished mid-scan.

    A concurrent build (or a `git checkout` / branch switch) can remove
    a file between the moment the checker lists it and the moment it
    reads it.  A guard that dies on a race is a guard that gets
    disabled, so a missing file reads as empty and the checker moves
    on.
    """
    try:
        return path.read_text(encoding="utf-8", errors="replace")
    except (FileNotFoundError, IsADirectoryError, PermissionError, OSError):
        return ""


def _iter_engine_sources(root: Path) -> list[Path]:
    """Return every source file under the engine's source root."""
    engine_root = root / ENGINE_DIR
    if not engine_root.is_dir():
        return []
    out = [p for p in sorted(engine_root.rglob("*"))
           if p.is_file() and p.suffix in SOURCE_SUFFIXES]
    return out


# The slice spec that describes the concentration guard.  It must not
# restate the symbol / exemption lists -- that is how the
# `engine_media.cpp x rtp::SenderReport` exception ended up registered in
# neither copy (ZD-054).
CONCENTRATION_SPEC = Path("specs/slices/v1-rtcp-processor-collaborator.md")


def check_spec_parity(root: Path) -> list[str]:
    """Return every exception the spec and the guard disagree on.

    The guard's ``CONCENTRATION_EXEMPTIONS`` is the single source of
    truth, and the spec is prose that references it.  This check makes a
    *second* list loud instead of silent: any ``(file, symbol)`` pair the
    spec spells out must be exactly one the table registers.  A spec that
    names an exception the guard does not know about is the drift that
    hid `rtp::SenderReport`.

    The other direction is deliberately NOT checked by demanding the spec
    name every table entry -- that would recreate the duplicate list.  It
    is covered by ``check_stale_exemptions`` instead: an entry nothing in
    the tree needs anymore is just as wrong as a missing one.

    A missing spec is not a violation: the rule is about two lists
    agreeing, and a repository without the spec has only one.
    """
    spec = root / CONCENTRATION_SPEC
    if not spec.is_file():
        return []
    text = _read_text(spec)

    problems: list[str] = []
    pair_re = re.compile(r"([A-Za-z0-9_.-]+\.(?:cpp|hpp|h|cc))\s*[×x]\s*"
                         r"(rtp::[A-Za-z0-9_]+)")
    for m in pair_re.finditer(text):
        pair = (m.group(1), m.group(2))
        if pair not in CONCENTRATION_EXEMPTIONS:
            problems.append(
                f"{pair[0]} x {pair[1]} is named in "
                f"{CONCENTRATION_SPEC.as_posix()} but is NOT in "
                f"CONCENTRATION_EXEMPTIONS")
    return problems


def check_stale_exemptions(root: Path) -> list[str]:
    """Return every exemption the tree no longer needs.

    An exemption is a hole in a guard.  A hole nothing uses is worse than
    no hole: it silently permits a future use nobody reviewed.  So each
    ``(file, symbol)`` in the table must still be *needed* -- with that one
    entry ignored, the tree must produce exactly a violation for it.
    """
    engine_root = root / ENGINE_DIR
    if not engine_root.is_dir():
        return []

    needed: set[tuple[str, str]] = set()
    for path in _iter_engine_sources(root):
        name = path.name
        for lineno, line in enumerate(
                _strip_comments_and_strings(_read_text(path)), 1):
            for symbol, allowed in CONCENTRATED_SYMBOLS.items():
                if name == allowed:
                    continue
                if re.search(r"\b" + re.escape(symbol) + r"\b", line):
                    if (name, symbol) in CONCENTRATION_EXEMPTIONS:
                        needed.add((name, symbol))

    return [
        f"{filename} x {symbol} is exempted but nothing in the tree needs it "
        f"-- remove it from CONCENTRATION_EXEMPTIONS"
        for filename, symbol in sorted(CONCENTRATION_EXEMPTIONS - needed)
    ]


def classify(module: str) -> str:
    """Classify a `nimrtc/<module>/...` include.

    Returns "allowed" or "violation".
    """
    if module in ALWAYS_ALLOWED or module in EXEMPT_MODULES:
        return "allowed"
    return "violation"


def check(root: Path) -> list[tuple[Path, int, str, str]]:
    """Return every violating include as (path, line, module, header)."""
    violations: list[tuple[Path, int, str, str]] = []
    for path in _iter_engine_sources(root):
        text = _read_text(path)
        for lineno, line in enumerate(text.splitlines(), 1):
            m = INCLUDE_RE.match(line)
            if not m:
                continue
            header, module = m.group(1), m.group(2)
            if classify(module) == "violation":
                violations.append((path, lineno, module, header))
    return violations


def check_concentration(root: Path) -> list[tuple[Path, int, str, str]]:
    """Return every *misplaced* concentrated symbol.

    ADR-025 Decision 4 concentrates the engine's concrete `rtp::` wire
    use: the RTP packet building in `rtp_packetizer.cpp`, and the RTCP
    wire handling in `rtcp_processor.cpp`.  A concentrated symbol named
    anywhere else is a violation of that decision -- and the
    module-level exemption would not catch it, because the module itself
    is allowed.

    The scan strips comments and string literals first, so a symbol
    mentioned in a doc comment ("the old code used `rtp::PacketBuilder`
    directly") is not a violation.  What matters is the *code*.

    Returns (path, line, symbol, allowed_file) tuples.
    """
    violations: list[tuple[Path, int, str, str]] = []
    for path in _iter_engine_sources(root):
        text = _read_text(path)
        name = path.name
        for lineno, line in enumerate(_strip_comments_and_strings(text), 1):
            for symbol, allowed in CONCENTRATED_SYMBOLS.items():
                if name == allowed:
                    continue
                if (name, symbol) in CONCENTRATION_EXEMPTIONS:
                    continue
                if re.search(r"\b" + re.escape(symbol) + r"\b", line):
                    violations.append((path, lineno, symbol, allowed))
            # The video plane's vocabulary (v1.4 plan A1) has one owner per
            # symbol, exactly like the `rtp::` vocabulary above.  This check
            # lives here -- not in the transport rule -- because it scans
            # every engine source, headers included: the owners are mostly
            # `.hpp` files, and an `.hpp` that named one of these types
            # would be a violation too.
            for symbol, allowed in VIDEO_CONCENTRATED_SYMBOLS.items():
                if name in allowed:
                    continue
                # A symbol that is a *prefix* of a longer one must not
                # match the longer one: `video_frame::VideoFrameBuffer`
                # must not fire on `video_frame::VideoFrameBufferPool`.
                # The lookahead is what tells them apart.
                tail = "" if symbol.endswith("::") else r"(?!\w)"
                if re.search(re.escape(symbol) + tail, line):
                    violations.append((path, lineno, symbol, allowed[0]))
            # The audio plane's concrete fallback vocabulary (v1.4 plan
            # A2) has one owner, exactly like the video plane's above.
            # The `audio3a` module itself is exempt -- the module header
            # may be included anywhere -- but naming one of these concrete
            # types outside `audio_pipeline.cpp` would mean the fallback
            # logic escaped its collaborator.
            for symbol, allowed in AUDIO_CONCENTRATED_SYMBOLS.items():
                if name == allowed:
                    continue
                # Same prefix discipline as the video loop: `audio3a::Config`
                # must not fire on `audio3a::ConfigX`.
                tail = "" if symbol.endswith("::") else r"(?!\w)"
                if re.search(re.escape(symbol) + tail, line):
                    violations.append((path, lineno, symbol, allowed))
    return violations


def check_transport_concentration(root: Path) -> list[tuple[Path, int, str, str]]:
    """Return every *misplaced* concrete transport backend type name.

    The v1-transport-manager-tick rule concentrates the concrete transport
    backend types in `transport_manager.cpp`: `ice::IceTransport`,
    `DtlsSessionWolfSSL`, `DtlsSession` and `SrtpContext` may be named in
    exactly one engine `.cpp` file.  A concrete backend named anywhere
    else is a violation -- the engine must reach the backends through the
    `plugins::I*` seams or the `TransportManager` collaborator.

    The scan reads `.cpp` files only and strips comments and string
    literals first (spec §二), so a `.hpp` forward declaration or a
    doc-comment mention is not a use.

    Returns (path, line, symbol, allowed_file) tuples.
    """
    violations: list[tuple[Path, int, str, str]] = []
    for path in _iter_engine_sources(root):
        if path.suffix != ".cpp":
            continue
        text = _read_text(path)
        name = path.name
        for lineno, line in enumerate(_strip_comments_and_strings(text), 1):
            for symbol, allowed in TRANSPORT_CONCENTRATED_SYMBOLS.items():
                if name == allowed:
                    continue
                if (name, symbol) in TRANSPORT_CONCENTRATION_EXEMPTIONS:
                    continue
                if re.search(r"\b" + re.escape(symbol) + r"\b", line):
                    violations.append((path, lineno, symbol, allowed))
    return violations


def count_lines(text: str) -> int:
    """Count the lines of a source file the way `wc -l` does.

    That is: the number of newline characters.  A file that ends with a
    newline therefore has no trailing empty line, and a file that does
    not ends with one still counts its last (unterminated) line.

    This is the measure the remediation plan's own history recorded
    (1076 / 394 / 423 / 391 / 381 lines for `engine_impl.hpp`), so the
    guard and the document talk about the same number.
    """
    return text.count("\n")


def check_state_header(root: Path) -> tuple[int, int]:
    """Return the state header's line count and the budget it must meet.

    A *missing* header is not a violation: the check is about the
    header's size, and a repository without the header has no D1
    problem to report.  (0, budget) is returned in that case, which
    passes.
    """
    path = root / STATE_HEADER
    if not path.is_file():
        return 0, STATE_HEADER_MAX_LINES
    return count_lines(_read_text(path)), STATE_HEADER_MAX_LINES


def _strip_comments_and_strings(text: str) -> list[str]:
    """Return the source's code lines, with comments and literals blanked.

    A guard that fires on a *mention* is a guard people learn to
    silence with a reworded comment, so the scan looks at code only.
    Each removed span is replaced by spaces, which keeps the line
    numbers of the surviving code intact.
    """
    out: list[str] = []
    in_block = False
    for raw in text.split("\n"):
        line: list[str] = []
        i = 0
        n = len(raw)
        while i < n:
            if in_block:
                if raw.startswith("*/", i):
                    in_block = False
                    line.append("  ")
                    i += 2
                else:
                    line.append(" ")
                    i += 1
                continue
            if raw.startswith("//", i):
                line.append(" " * (n - i))
                break
            if raw.startswith("/*", i):
                in_block = True
                line.append("  ")
                i += 2
                continue
            ch = raw[i]
            if ch in ('"', "'"):
                quote = ch
                line.append(" ")
                i += 1
                while i < n:
                    if raw[i] == "\\":
                        line.append(" ")
                        i += 1
                        if i < n:
                            line.append(" ")
                            i += 1
                        continue
                    if raw[i] == quote:
                        line.append(" ")
                        i += 1
                        break
                    line.append(" ")
                    i += 1
                continue
            line.append(ch)
            i += 1
        out.append("".join(line))
    return out


# ---------------------------------------------------------------------------
# Reporting
# ---------------------------------------------------------------------------

def _rel(path: Path, root: Path) -> str:
    try:
        return str(path.relative_to(root)).replace("\\", "/")
    except ValueError:
        return str(path)


def report(root: Path, violations, verbose: bool) -> int:
    if violations:
        print("Layering Invariant 4 (ADR-025) violated: the engine includes "
              "a concrete module header that is not in the exemption list.\n",
              file=sys.stderr)
        for path, lineno, module, header in violations:
            print(f"  {_rel(path, root)}:{lineno}: "
                  f"#include <{header}>  -- module '{module}' is not exempt",
                  file=sys.stderr)
        print(
            "\nEither reach the module through its `plugins::I*` seam, or add "
            "it to\nEXEMPT_MODULES in tools/check_engine_layering.py -- with a "
            "reason.\nThe exemption list is the ADR-025 Decision 1 table: an "
            "exemption that\ngrows silently is how the invariant stopped "
            "meaning anything in the\nfirst place.  See "
            "docs/adr/ADR-025-sdp-rtp-not-pluggable.md.",
            file=sys.stderr,
        )
        return 1

    if verbose:
        sources = _iter_engine_sources(root)
        print(f"Layering Invariant 4 (ADR-025): OK "
              f"({len(sources)} engine source files scanned)")
    return 0


def report_concentration(root: Path, violations, verbose: bool) -> int:
    """Report the ADR-025 Decision 4 concentration violations."""
    if violations:
        print("ADR-025 Decision 4 violated: the RTP / RTCP vocabulary is "
              "not concentrated.\n",
              file=sys.stderr)
        for path, lineno, symbol, allowed in violations:
            print(f"  {_rel(path, root)}:{lineno}: "
                  f"{symbol}  -- only {allowed} may name it",
                  file=sys.stderr)
        print(
            "\nThe outbound RTP packet building is concentrated in "
            "src/engine/src/rtp_packetizer.cpp, and the RTCP\n"
            "vocabulary (the demux, the report builders, the RFC 3611 / "
            "RFC 5104\nparsers) in src/engine/src/rtcp_processor.cpp, so that "
            "the engine's exemption\nfrom Layout Invariant 4 has a visible "
            "boundary on both sides.  The video plane's\nconcrete vocabulary "
            "(the `video_frame::` types, the SDP attribute\nvocabulary, the "
            "quality counters) is concentrated in\n"
            "src/engine/src/video_pipeline.cpp.  Route the packet through "
            "the\n`detail::RtpPacketizer` / `detail::RtcpProcessor` / "
            "`detail::VideoPipeline`\ncollaborators instead of naming the "
            "concrete types here.  See\n"
            "docs/adr/ADR-025-sdp-rtp-not-pluggable.md (Decision 4).",
            file=sys.stderr,
        )
        return 1

    if verbose:
        print("ADR-025 Decision 4 (rtp:: concentration): OK "
              "(the RTP builder is named in rtp_packetizer.cpp only; the "
              "RTCP vocabulary in rtcp_processor.cpp only; the video "
              "vocabulary in video_pipeline.cpp only)")
    return 0


def report_transport_concentration(root: Path, violations, verbose: bool) -> int:
    """Report the v1-transport-manager-tick transport concentration violations."""
    if violations:
        print("TransportManager concentration violated: the concrete transport "
              "backend types are named outside src/engine/src/transport_manager.cpp.\n",
              file=sys.stderr)
        for path, lineno, symbol, allowed in violations:
            print(f"  {_rel(path, root)}:{lineno}: "
                  f"{symbol}  -- only {allowed} may name it",
                  file=sys.stderr)
        print(
            "\nThe ICE / DTLS / SRTP orchestration is concentrated in the private\n"
            "detail::TransportManager collaborator, so the engine reaches the\n"
            "concrete backends in exactly one place.  Route the step through the\n"
            "plugins::I* seam or a TransportManager method instead of naming the\n"
            "concrete type here.  See docs/adr/ADR-025-sdp-rtp-not-pluggable.md.",
            file=sys.stderr,
        )
        return 1

    if verbose:
        print("TransportManager concentration: OK "
              "(the concrete transport backends are named in "
              "transport_manager.cpp only)")
    return 0


def report_state_header(root: Path, lines: int, budget: int,
                        verbose: bool) -> int:
    """Report the §4.3 state-header line budget."""
    if lines > budget:
        over = lines - budget
        print(
            "Remediation plan §4.3 (D1) violated: the engine's internal "
            "state header is over its line budget.\n",
            file=sys.stderr,
        )
        print(f"  {_rel(STATE_HEADER, root)}: {lines} lines "
              f"-- the budget is {budget} (over by {over})",
              file=sys.stderr)
        print(
            "\nThe header holds the engine's own composition; every other "
            "feature's state\nlives in a named collaborator next to it.  The "
            "new state that grew the\nheader belongs in one of those "
            "collaborators -- not in `Impl`.\nSee docs/plan/architecture-"
            "remediation-plan.md §4.3 and the header's own\nfile comment "
            "(the collaborator table) for where each concern lives.",
            file=sys.stderr,
        )
        return 1

    if verbose:
        print(f"Remediation plan §4.3 (D1): OK "
              f"({_rel(STATE_HEADER, root)} is {lines} lines, budget {budget})")
    return 0


def report_exemption_hygiene(root: Path, spec_problems: list[str],
                             stale: list[str], verbose: bool) -> int:
    """Report the exception-table hygiene violations (ZD-054)."""
    if spec_problems or stale:
        print("The concentration exception table drifted.\n", file=sys.stderr)
        for p in spec_problems + stale:
            print(f"  {p}", file=sys.stderr)
        print(
            "\nCONCENTRATION_EXEMPTIONS in tools/check_engine_layering.py is "
            "the single source of\ntruth for what the engine may name outside "
            "a symbol's owner.  A second copy of\nthat list (in a spec, in "
            "prose) drifts from it, and the drift is invisible until\nsomeone "
            "reads both.  An unused entry is a hole in the guard nobody "
            "reviewed.\nSee docs/zelto-defects-index.md (ZD-054).",
            file=sys.stderr,
        )
        return 1

    if verbose:
        print("Concentration exception hygiene: OK "
              "(the spec adds no second list; every exemption is still needed)")
    return 0


# ---------------------------------------------------------------------------
# Self-test
# ---------------------------------------------------------------------------

def _write(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")


def self_test(root: Path) -> int:
    """Build a synthetic engine tree and assert the checker's verdicts."""
    import tempfile

    failures: list[str] = []

    def check_case(name: str, header: str, expect_violation: bool) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = Path(tmp)
            _write(tmp_root / ENGINE_DIR / "src" / "probe.cpp",
                   f"#include {header}\n")
            violations = check(tmp_root)
            got = bool(violations)
            if got != expect_violation:
                failures.append(
                    f"{name}: {header} -> "
                    f"{'violation' if got else 'allowed'}, "
                    f"expected {'violation' if expect_violation else 'allowed'}")

    # Always-allowed prefixes.
    check_case("core header", "<nimrtc/core/registry.hpp>", False)
    check_case("plugin seam", "<nimrtc/plugins/transport.hpp>", False)
    check_case("engine header", "<nimrtc/engine/engine.hpp>", False)

    # The enumerated exemption.
    check_case("sdp", "<nimrtc/sdp/session_description.hpp>", False)
    check_case("rtp", "<nimrtc/rtp/packet.hpp>", False)
    check_case("ice", "<nimrtc/ice/ice.hpp>", False)
    check_case("dtls", "<nimrtc/dtls/dtls.hpp>", False)
    check_case("srtp", "<nimrtc/srtp/srtp.hpp>", False)
    check_case("audio3a", "<nimrtc/audio3a/audio3a.hpp>", False)
    check_case("transport", "<nimrtc/transport/transport_stack.hpp>", False)
    check_case("web_transport",
               "<nimrtc/web_transport/web_transport_config.hpp>", False)
    check_case("video_frame", "<nimrtc/video_frame/frame.hpp>", False)
    check_case("video_sdp_attributes",
               "<nimrtc/video_sdp_attributes/video_sdp_attributes.hpp>", False)
    check_case("video_stats", "<nimrtc/video_stats/video_stats.hpp>", False)

    # The modules that are NOT exempt.
    check_case("h264", "<nimrtc/h264/codec_plugin.hpp>", True)
    check_case("h265", "<nimrtc/h265/codec_plugin.hpp>", True)
    check_case("opus", "<nimrtc/opus/opus.hpp>", True)
    check_case("jb", "<nimrtc/jb/jitter_buffer.hpp>", True)
    check_case("bwe", "<nimrtc/bwe/bwe.hpp>", True)
    check_case("web_transport module header",
               "<nimrtc/web_transport_extra/thing.hpp>", True)

    # A quoted include is the same include.
    check_case("quoted include", '"nimrtc/h264/codec_plugin.hpp"', True)

    # ---- The ADR-025 Decision 4 concentration rule --------------------
    def check_concentration_case(name: str, filename: str, body: str,
                                 expect_violation: bool) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = Path(tmp)
            _write(tmp_root / ENGINE_DIR / "src" / filename, body)
            violations = check_concentration(tmp_root)
            got = bool(violations)
            if got != expect_violation:
                failures.append(
                    f"{name}: {filename} -> "
                    f"{'violation' if got else 'allowed'}, "
                    f"expected {'violation' if expect_violation else 'allowed'}")

    # The one file that may name the concrete builder.
    check_concentration_case(
        "the packetizer owns the RTP builder",
        "rtp_packetizer.cpp",
        "rtp::PacketBuilder pb;\n", False)

    # Everywhere else, it is a violation -- even though the *module* is
    # exempt, which is the whole point of the second rule.
    check_concentration_case(
        "another engine file naming the RTP builder",
        "engine_media.cpp",
        "rtp::PacketBuilder pb;\n", True)
    check_concentration_case(
        "an engine header naming the RTP builder",
        "engine_impl.hpp",
        "    rtp::PacketBuilder pb;\n", True)

    # ---- The RTCP side (v1.4 plan A3) ---------------------------------
    #
    # The RTCP vocabulary has one owner: `rtcp_processor.cpp`.
    check_concentration_case(
        "the RTCP processor owns the demux",
        "rtcp_processor.cpp",
        "rtp::demux_rtcp(view, blocks);\n", False)
    check_concentration_case(
        "the RTCP processor owns the report builders",
        "rtcp_processor.cpp",
        "rtp::RrBuilder rr;\nrtp::SrBuilder sr;\n", False)
    check_concentration_case(
        "the RTCP processor owns the XR vocabulary",
        "rtcp_processor.cpp",
        "rtp::XrBlock block;\nrtp::build_xr(ssrc, blocks);\n", False)
    check_concentration_case(
        "the RTCP processor owns the TMMBR vocabulary",
        "rtcp_processor.cpp",
        "rtp::build_tmmbr(ssrc, {entry});\nrtp::parse_tmmbr_message(pkt);\n",
        False)

    # Everywhere else, the RTCP vocabulary is a violation -- even though
    # the `rtp` module itself is exempt.
    check_concentration_case(
        "another engine file naming the RTCP demux",
        "engine_media.cpp",
        "rtp::demux_rtcp(compound, out);\n", True)
    check_concentration_case(
        "another engine file naming the receiver-report builder",
        "engine_rtcp.cpp",
        "rtp::RrBuilder rr;\n", True)
    check_concentration_case(
        "another engine file naming the sender-report builder",
        "engine_timeline.cpp",
        "rtp::SrBuilder sr;\n", True)
    check_concentration_case(
        "an engine header naming the RTCP block vocabulary",
        "engine_impl.hpp",
        "    rtp::RtcpBlockKind kind;\n", True)
    check_concentration_case(
        "another engine file naming the XR builder",
        "engine_rtcp_xr.cpp",
        "rtp::build_xr(ssrc, blocks);\n", True)

    # A mention in a *comment* is not a use.  A guard that fires on a
    # mention is a guard people learn to silence with a reworded
    # comment.
    check_concentration_case(
        "a comment naming the RTP builder",
        "engine_media.cpp",
        "// the old code used rtp::PacketBuilder directly\n", False)
    check_concentration_case(
        "a block comment naming the RTP builder",
        "engine_media.cpp",
        "/* rtp::PacketBuilder was here once */\n", False)
    check_concentration_case(
        "a string literal naming the RTP builder",
        "engine_media.cpp",
        'const char* s = "rtp::PacketBuilder";\n', False)
    check_concentration_case(
        "a comment naming the RTCP demux",
        "engine_media.cpp",
        "// the old code used rtp::demux_rtcp directly\n", False)

    # The receive-side *parser* is a different concern and is not
    # concentrated; the RTCP demux now is (v1-rtcp-processor-collaborator).
    check_concentration_case(
        "the receive-side parser is not concentrated",
        "engine_media.cpp",
        "rtp::Parser rp;\n", False)
    check_concentration_case(
        "the processor owns the RTCP demux",
        "rtcp_processor.cpp",
        "rtp::demux_rtcp(compound, out);\n", False)
    check_concentration_case(
        "another engine file naming the RTCP demux",
        "engine_media.cpp",
        "rtp::demux_rtcp(compound, out);\n", True)

    # The RTCP concentration rule is the same "one file" boundary as the
    # packet builder, applied to the wire handling.
    check_concentration_case(
        "the processor owns the RR builder",
        "rtcp_processor.cpp",
        "rtp::RrBuilder rr;\n", False)
    check_concentration_case(
        "another engine file naming the RR builder",
        "engine_media.cpp",
        "rtp::RrBuilder rr;\n", True)
    check_concentration_case(
        "another engine file naming an XR type",
        "engine_media.cpp",
        "rtp::XrStatisticsSummary summary;\n", True)
    check_concentration_case(
        "the processor owns the TMMBR entry",
        "rtcp_processor.cpp",
        "rtp::TmmbrEntry entry;\n", False)
    check_concentration_case(
        "another engine file naming the XR builder",
        "engine_media.cpp",
        "rtp::build_xr(ssrc, blocks);\n", True)

    # The one scratch exemption: engine_scratch.hpp may name
    # `rtp::RtcpBlock` for its reusable demux buffer, and nothing else.
    check_concentration_case(
        "the scratch buffer names the demux block type",
        "engine_scratch.hpp",
        "std::vector<rtp::RtcpBlock> rtcp_blocks_scratch;\n", False)
    check_concentration_case(
        "the scratch exemption does not cover other RTCP types",
        "engine_scratch.hpp",
        "rtp::RrBuilder rb;\n", True)

    # A mention in a *comment* is not a use, even for the new symbols.
    check_concentration_case(
        "a comment naming an RTCP symbol",
        "engine_media.cpp",
        "// the old code used rtp::demux_rtcp directly\n", False)
    check_concentration_case(
        "a comment naming the XR builder",
        "engine_media.cpp",
        "/* rtp::build_xr was here once */\n", False)

    # The Sender Report exception (ZD-054): the media path hands it over as
    # an opaque pointer and casts it back, so it may name the type -- but
    # only there.
    check_concentration_case(
        "the media path names the Sender Report it hands over",
        "engine_media.cpp",
        "*static_cast<const rtp::SenderReport*>(sr), recv_us);\n", False)
    check_concentration_case(
        "the Sender Report exemption does not leak to another file",
        "engine_timeline.cpp",
        "rtp::SenderReport sr{};\n", True)

    # ---- Exception-table hygiene (ZD-054) --------------------------------
    #
    # The spec must not carry a second copy of the exception list, and the
    # table must not carry a hole nothing needs.
    def check_parity_case(name: str, spec_text: str | None,
                          expect_problem: bool) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = Path(tmp)
            if spec_text is not None:
                _write(tmp_root / CONCENTRATION_SPEC, spec_text)
            problems = check_spec_parity(tmp_root)
            got = bool(problems)
            if got != expect_problem:
                failures.append(
                    f"{name}: parity -> {'drift' if got else 'ok'}, "
                    f"expected {'drift' if expect_problem else 'ok'}")

    # A spec that just references the table is fine.
    check_parity_case(
        "a spec that references the table", "见 CONCENTRATION_EXEMPTIONS。", False)
    # A spec that restates a registered exception is fine.
    check_parity_case(
        "a spec naming a registered exception",
        "engine_scratch.hpp × rtp::RtcpBlock 是唯一的例外。", False)
    # A spec that invents one is the drift that hid SenderReport.
    check_parity_case(
        "a spec naming an unregistered exception",
        "engine_media.cpp × rtp::Ntp64 是例外。", True)
    # No spec at all: nothing to disagree with.
    check_parity_case("no spec", None, False)

    def check_stale_case(name: str, files: dict[str, str],
                         expect_stale: set[tuple[str, str]]) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = Path(tmp)
            for filename, body in files.items():
                _write(tmp_root / ENGINE_DIR / "src" / filename, body)
            stale = check_stale_exemptions(tmp_root)
            # 判据是全表对全树：合成树里没出现的例外当然算「没人用」，
            # 所以这里比对的是**具体哪几条**，不是「有没有」。
            got = {
                (m.group(1), m.group(2))
                for m in (re.match(r"(\S+) x (\S+) is exempted", s) for s in stale)
                if m
            }
            if got != expect_stale:
                failures.append(
                    f"{name}: stale -> {sorted(got)}, "
                    f"expected {sorted(expect_stale)}")

    # The tree uses the Sender Report exemption -> that one is not stale,
    # and the scratch one (absent from this synthetic tree) is.
    check_stale_case(
        "a needed exemption is not stale",
        {"engine_media.cpp": "rtp::SenderReport sr{};\n"},
        {("engine_scratch.hpp", "rtp::RtcpBlock")})
    # Nothing names the symbol anymore -> the hole must be removed.
    check_stale_case(
        "an unused exemption is stale",
        {"engine_media.cpp": "int b;\n"},
        {("engine_scratch.hpp", "rtp::RtcpBlock"),
         ("engine_media.cpp", "rtp::SenderReport")})

    # ---- The TransportManager concentration rule -------------------------
    def check_transport_case(name: str, filename: str, body: str,
                             expect_violation: bool) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = Path(tmp)
            _write(tmp_root / ENGINE_DIR / "src" / filename, body)
            violations = check_transport_concentration(tmp_root)
            got = bool(violations)
            if got != expect_violation:
                failures.append(
                    f"{name}: {filename} -> "
                    f"{'violation' if got else 'allowed'}, "
                    f"expected {'violation' if expect_violation else 'allowed'}")

    # The one file that may name the concrete backends.
    check_transport_case(
        "the manager owns the ICE transport type",
        "transport_manager.cpp",
        "ice::IceTransport* ice;\n", False)
    check_transport_case(
        "the manager owns the DTLS session type",
        "transport_manager.cpp",
        "DtlsSessionWolfSSL dtls;\n", False)
    check_transport_case(
        "the manager owns the SRTP context type",
        "transport_manager.cpp",
        "std::make_unique<srtp::SrtpContext>(backend);\n", False)

    # Everywhere else it is a violation, even though the *module* is
    # exempt -- the same shape as the Decision 4 rule.
    check_transport_case(
        "another engine file naming the ICE transport",
        "engine_transport.cpp",
        "ice::IceTransport* ice;\n", True)
    check_transport_case(
        "another engine file naming the DTLS session",
        "engine_media.cpp",
        "DtlsSessionWolfSSL dtls;\n", True)
    check_transport_case(
        "another engine file naming the SRTP context",
        "engine_media.cpp",
        "srtp::SrtpContext ctx;\n", True)

    # The scan is .cpp-only: a .hpp naming the type (a member or a
    # forward declaration) is not a violation (spec §二).
    check_transport_case(
        "an engine header member naming the SRTP context is exempt",
        "engine_impl.hpp",
        "std::unique_ptr<srtp::SrtpContext> srtp;\n", False)
    check_transport_case(
        "an engine header forward declaration is exempt",
        "transport_manager.hpp",
        "namespace nimrtc::srtp { class SrtpContext; }\n", False)

    # A mention in a *comment* or a string is not a use.
    check_transport_case(
        "a comment naming the SRTP context",
        "engine_media.cpp",
        "// the old code used srtp::SrtpContext directly\n", False)
    check_transport_case(
        "a string literal naming the DTLS session",
        "engine_media.cpp",
        'const char* s = "DtlsSessionWolfSSL";\n', False)

    # An interface that merely *contains* the word is not the concrete
    # type -- the word-boundary match excludes IDtlsSession and the test
    # fakes that derive from it.
    check_transport_case(
        "the IDtlsSession interface is not the concrete type",
        "engine_media.cpp",
        "std::shared_ptr<dtls::IDtlsSession> d;\n", False)
    check_transport_case(
        "a test fake is not the concrete type",
        "engine_media.cpp",
        "class FakeDtlsSession final : public IDtlsSession { };\n", False)

    # The one scratch exemption: engine_transport_stats.cpp may name
    # DtlsSession for the state-name map, and nothing else.
    check_transport_case(
        "the stats file names DtlsSession::state_name",
        "engine_transport_stats.cpp",
        "nimrtc::dtls::DtlsSession::state_name(state);\n", False)
    check_transport_case(
        "the stats exemption does not cover the SRTP context",
        "engine_transport_stats.cpp",
        "srtp::SrtpContext ctx;\n", True)
    check_transport_case(
        "the stats exemption does not cover the WolfSSL session",
        "engine_transport_stats.cpp",
        "DtlsSessionWolfSSL dtls;\n", True)

    # ---- The video plane (v1.4 plan A1) --------------------------------
    #
    # The video plane's concrete vocabulary has one owner per symbol.
    check_concentration_case(
        "the video pipeline owns the frame-layout type",
        "video_pipeline.cpp",
        "video_frame::VideoFrameLayout layout;\n", False)
    check_concentration_case(
        "the video pipeline owns the GPU surface type",
        "video_pipeline.cpp",
        "video_frame::GpuHandle surface{};\n", False)
    check_concentration_case(
        "the staging adapter owns the buffer type",
        "engine_video_staging.hpp",
        "std::shared_ptr<video_frame::VideoFrameBuffer> buf;\n", False)
    check_concentration_case(
        "the quality-counter adapter owns the counters",
        "video_stats_bridge.hpp",
        "video_stats::Counter c;\n", False)
    check_concentration_case(
        "the negotiation path owns the SDP attribute vocabulary",
        "video_negotiation.hpp",
        "video_sdp_attributes::ParsedFmtp p;\n", False)

    # Everywhere else, the video vocabulary is a violation -- even
    # though the *modules* themselves are exempt.
    check_concentration_case(
        "another engine file naming the frame-layout type",
        "engine_media.cpp",
        "video_frame::VideoFrameLayout layout;\n", True)
    check_concentration_case(
        "another engine file naming the GPU surface type",
        "engine_video_pump.cpp",
        "video_frame::GpuHandle surface{};\n", True)
    check_concentration_case(
        "an engine header naming the SDP attribute vocabulary",
        "engine_impl.hpp",
        "    video_sdp_attributes::Attr a;\n", True)
    check_concentration_case(
        "another engine file naming the quality counters",
        "engine_stats.cpp",
        "video_stats::Counter c;\n", True)

    # A *longer* symbol does not trip the shorter one's rule: the
    # buffer pool is the staging adapter's, and the buffer type is the
    # staging adapter's too -- but `VideoFrameBufferPool` must not be
    # reported as a use of `VideoFrameBuffer` in a file that owns only
    # the pool.
    check_concentration_case(
        "the scratch buffer owns the pool without owning the buffer",
        "engine_scratch.hpp",
        "video_frame::VideoFrameBufferPool pool;\n", False)

    # A mention in a *comment* is not a use -- the same rule the RTP
    # side follows.
    check_concentration_case(
        "a comment naming the frame-layout type",
        "engine_media.cpp",
        "// the old code used video_frame::VideoFrameLayout directly\n",
        False)

    # ---- The audio plane (v1.4 plan A2) --------------------------------
    #
    # The audio plane's concrete fallback vocabulary has one owner.
    check_concentration_case(
        "the audio pipeline owns the NullAudio3A fallback",
        "audio_pipeline.cpp",
        "auto c = std::make_shared<audio3a::NullAudio3A>();\n", False)
    check_concentration_case(
        "the audio pipeline owns the 3A config type",
        "audio_pipeline.cpp",
        "audio3a::Config cfg;\n", False)
    check_concentration_case(
        "the audio pipeline owns the 3A frame type",
        "audio_pipeline.cpp",
        "audio3a::Frame frame;\n", False)

    # Everywhere else, the concrete audio vocabulary is a violation --
    # even though the `audio3a` module itself is exempt.
    check_concentration_case(
        "another engine file naming the NullAudio3A fallback",
        "engine_media.cpp",
        "audio3a::NullAudio3A* c;\n", True)
    check_concentration_case(
        "another engine file naming the 3A config type",
        "engine_media.cpp",
        "audio3a::Config cfg;\n", True)
    check_concentration_case(
        "an engine header naming the 3A frame type",
        "engine_impl.hpp",
        "    audio3a::Frame frame;\n", True)

    # The *interface* is not the concrete type -- the word-boundary match
    # excludes `IAudio3A`, the same precedent as `IDtlsSession` on the
    # transport side.
    check_concentration_case(
        "the IAudio3A interface is not a concentrated concrete type",
        "engine_media.cpp",
        "std::unique_ptr<audio3a::IAudio3A> p;\n", False)

    # A mention in a *comment* is not a use, for the audio plane too.
    check_concentration_case(
        "a comment naming the 3A config type",
        "engine_media.cpp",
        "// the old code used audio3a::Config directly\n", False)

    # ---- The §4.3 state-header line budget -----------------------------
    def check_budget_case(name: str, body: str, expect_violation: bool,
                          budget: int = 10) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = Path(tmp)
            _write(tmp_root / STATE_HEADER, body)
            lines, lim = check_state_header(tmp_root)
            # The synthetic case uses a 10-line budget, so the check
            # reads the count and compares it against *that* limit.
            got = lines > lim if budget == STATE_HEADER_MAX_LINES \
                else lines > budget
            if got != expect_violation:
                failures.append(
                    f"{name}: {lines} lines -> "
                    f"{'violation' if got else 'allowed'}, "
                    f"expected {'violation' if expect_violation else 'allowed'}")

    # Under the budget: fine.
    check_budget_case("a small state header", "x\n" * 5, False)
    # Exactly at the budget: still fine (the rule is "under", i.e. the
    # count must not *exceed* the budget).
    check_budget_case("a state header exactly at the budget",
                      "x\n" * 10, False)
    # One line over: a violation.
    check_budget_case("a state header one line over the budget",
                      "x\n" * 11, True)

    # The line count is the `wc -l` measure: the number of newlines.
    # A file whose last line is not newline-terminated still counts it.
    with tempfile.TemporaryDirectory() as tmp:
        tmp_root = Path(tmp)
        _write(tmp_root / STATE_HEADER, "a\nb\nc")
        lines, _ = check_state_header(tmp_root)
        if lines != 2:
            failures.append(
                f"the line count must be the wc -l measure: "
                f"3 lines with no trailing newline counted as {lines}")

    # A missing header is not a violation -- the rule is about the
    # header's size, and a repository without it has no D1 problem.
    with tempfile.TemporaryDirectory() as tmp:
        tmp_root = Path(tmp)
        lines, lim = check_state_header(tmp_root)
        if lines > lim:
            failures.append("a missing state header must not be a violation")

    if failures:
        print("self-test FAILED:", file=sys.stderr)
        for f in failures:
            print(f"  {f}", file=sys.stderr)
        return 1

    print("self-test OK: the layering guard distinguishes allowed "
          "includes from violations")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Check Layout Invariant 4 (ADR-025) in src/engine/.")
    parser.add_argument("--repo-root", default=".",
                        help="repository root (default: the current directory)")
    parser.add_argument("--verbose", action="store_true",
                        help="report success, not just failures")
    parser.add_argument("--self-test", action="store_true",
                        help="self-test the checker and exit")
    args = parser.parse_args(argv)

    root = Path(args.repo_root).resolve()

    if args.self_test:
        return self_test(root)

    # Four rules, all reported: the module-level exemption list, the
    # Decision 4 concentration, the §4.3 state-header line budget, and the
    # TransportManager transport concentration.  A failure in any of them
    # is a failure.
    rc = report(root, check(root), args.verbose)
    rc |= report_concentration(root, check_concentration(root), args.verbose)
    lines, budget = check_state_header(root)
    rc |= report_state_header(root, lines, budget, args.verbose)
    rc |= report_transport_concentration(
        root, check_transport_concentration(root), args.verbose)
    # The exception table must not drift from the spec that describes it,
    # and must not carry holes nothing needs (ZD-054).
    rc |= report_exemption_hygiene(
        root, check_spec_parity(root), check_stale_exemptions(root), args.verbose)
    return rc


if __name__ == "__main__":
    sys.exit(main())
