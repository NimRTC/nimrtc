# modules/CMakeLists.txt
# ----------------------------------------------------------------------------
# Container directory: each module is its own subdirectory and may be
# enabled/disabled independently. Modules are isolated: they declare their
# own dependencies via target_link_libraries, and may NOT depend on each
# other (except where a documented cross-module header is required, e.g.
# `src/modules/jb` may include `src/modules/rtp/include/nimrtc/rtp/packet.hpp`).
#
# All modules link nimrtc::plugins (header-only) so they can:
#   - implement plugin interfaces (ITransport, IRTP, etc.)
#   - register themselves with PluginRegistry
#
# NOTE: NIMRTC_MODULE_* cache variables are *declared* at the TOP LEVEL
# (CMakeLists.txt) — not here — so that src/core/CMakeLists.txt, which
# runs earlier in the dependency order, can read them and propagate
# NIMRTC_HAS_*=1 into pal_default_registrars.cpp via nimrtc_core_objects.
# This file only consumes the cache values via the if(add_subdirectory)
# guards below.

# -----------------------------------------------------------------------------
# Module targets — order is irrelevant; each is self-contained.
# -----------------------------------------------------------------------------
if(NIMRTC_MODULE_RTP)
    add_subdirectory(rtp)
endif()

if(NIMRTC_MODULE_SDP)
    add_subdirectory(sdp)
endif()

# Shared adaptive JB strategy (v1.3 Q2) — consumed by jb and video_jb.
# NOTE: jb_strategy must come before jb: nimrtc_jb links
# nimrtc::jb_strategy, so the target has to exist first.
if(NIMRTC_MODULE_JB_STRATEGY)
    add_subdirectory(jb_strategy)
endif()

if(NIMRTC_MODULE_JB)
    if(NOT NIMRTC_MODULE_JB_STRATEGY)
        message(FATAL_ERROR
            "NIMRTC_MODULE_JB requires NIMRTC_MODULE_JB_STRATEGY "
            "(shared RFC 3550 jitter estimator)")
    endif()
    add_subdirectory(jb)
endif()

if(NIMRTC_MODULE_BWE)
    add_subdirectory(bwe)
endif()

# v1.2.0 M3 (P1): the token-bucket pacer.  It must come before sched:
# nimrtc_sched links nimrtc::pacing, so the target has to exist first.
# This is the documented cross-module dependency pattern (same shape as
# modules/jb using modules/jb_strategy).
if(NIMRTC_MODULE_PACING)
    add_subdirectory(pacing)
endif()

if(NIMRTC_MODULE_SCHED)
    if(NOT NIMRTC_MODULE_PACING)
        message(FATAL_ERROR
            "NIMRTC_MODULE_SCHED requires NIMRTC_MODULE_PACING "
            "(the token-bucket pacer that shapes the outbound traffic)")
    endif()
    add_subdirectory(sched)
endif()

# v1.2.0 M1 (F2): the receiver-side network-feedback collector.  It links
# nimrtc::rtp for the RTCP wire formats — the documented cross-module
# dependency pattern (same shape as modules/jb using modules/rtp).
if(NIMRTC_MODULE_NET_FEEDBACK)
    add_subdirectory(net_feedback)
endif()

if(NIMRTC_MODULE_AUDIO3A)
    add_subdirectory(audio3a)
endif()

if(NIMRTC_MODULE_ICE)
    add_subdirectory(ice)
endif()

if(NIMRTC_MODULE_SRTP)
    add_subdirectory(srtp)
endif()

# -----------------------------------------------------------------------------
# Transport-layer seam families (Transport PAL Slices 4-8).
#
# These five modules used to live at the top level of `src/` (src/dtls/,
# src/sctp/, src/raw_udp/, src/transport/, src/web_transport/).  The
# v1.2 directory unification (architecture remediation plan §4.1 / Q5)
# moved them under `src/modules/` — the include paths
# (`<nimrtc/dtls/...>`, `<nimrtc/sctp/...>`, …) and the CMake target
# names (`nimrtc::dtls_seam`, `nimrtc::sctp`, `nimrtc::raw_udp`,
# `nimrtc::transport`, `nimrtc::web_transport`) are UNCHANGED, so no
# downstream consumer needs a source change.
#
# ORDER MATTERS — the seam families have a strict dependency chain:
#
#   dtls      ──▶ (nothing above it needs a seam below)
#   sctp      ──▶ datachannel (links nimrtc::sctp)
#   raw_udp   ──▶ transport
#   dtls_seam ──▶ transport (links nimrtc::dtls_seam)
#   transport ──▶ the engine (links nimrtc::transport)
#
# `dtls` must therefore come before `transport`, and `sctp` before
# `datachannel` (which is added further down in this file).
# -----------------------------------------------------------------------------
if(NIMRTC_MODULE_DTLS)
    add_subdirectory(dtls)
endif()

# The SCTP seam (Transport PAL Slice 5).  The stub factory (id="stub") is
# the only registered SCTP backend; the usrsctp backend was removed in
# v1.2.0 (plan E7).  See src/modules/sctp/CMakeLists.txt.
add_subdirectory(sctp)

# The raw-UDP bypass seam (Transport PAL Slice 6).
add_subdirectory(raw_udp)

# The transport-stack + selector (Transport PAL Slice 7).  Links
# nimrtc::dtls_seam / nimrtc::sctp / nimrtc::raw_udp → must come after
# the three of them.
add_subdirectory(transport)

# The WebTransport / QUIC seam (v0.14.0-beta.1, ADR-014).  Self-contained
# (links only core + plugins + the vendored msquic).
#
# v1.4.x Track C: the directory is always entered.  NIMRTC_MODULE_WEB_TRANSPORT
# gates only the msquic-backed target inside it; the browser (wasm32)
# adapter links core + plugins alone and must exist even when msquic is off.
add_subdirectory(web_transport)

if(NIMRTC_MODULE_OPUS)
    add_subdirectory(opus)
endif()

# v1.2.0 (audio pipeline): the audio receive pipeline. Self-contained
# module -- it depends on nimrtc::core and nimrtc::plugins only; the
# jitter buffer and the decoder are injected through the plugin seams.
if(NIMRTC_MODULE_AUDIO_RX)
    add_subdirectory(audio_rx)
endif()

if(NIMRTC_MODULE_SESSION)
    add_subdirectory(session)
endif()

# v1.2.0 (session capability plan D1 / D2): the RFC 4733 telephone-event
# codec.  Self-contained -- it depends on nimrtc::core and nimrtc::plugins
# only.
if(NIMRTC_MODULE_DTMF)
    add_subdirectory(dtmf)
endif()

if(NIMRTC_MODULE_ASSEMBLY)
    add_subdirectory(assembly)
endif()

if(NIMRTC_MODULE_DATACHANNEL)
    add_subdirectory(datachannel)
endif()

# -----------------------------------------------------------------------------
# Video modules — must come after core, before any video consumer.
# -----------------------------------------------------------------------------
if(NIMRTC_MODULE_VIDEO_FRAME)
    add_subdirectory(video_frame)
endif()

if(NIMRTC_MODULE_VIDEO_PAYLOAD)
    add_subdirectory(video_payload)
endif()

if(NIMRTC_MODULE_VIDEO_JB)
    if(NOT NIMRTC_MODULE_JB_STRATEGY)
        message(FATAL_ERROR
            "NIMRTC_MODULE_VIDEO_JB requires NIMRTC_MODULE_JB_STRATEGY "
            "(shared RFC 3550 jitter estimator)")
    endif()
    add_subdirectory(video_jb)
endif()

# v1.3 (video plan C4 / C8): the shared NVIDIA codec module.  It owns the
# NVENC / NVDEC driver integration and exposes it through
# codec-parameterised entry points, so the H.264, H.265 and AV1 codec
# modules share one copy of the driver code instead of triplicating it.
# NOTE: nvcodec must come before h264 — nimrtc_h264 links nimrtc::nvcodec,
# so the target has to exist first.  This is the documented cross-module
# dependency pattern (same shape as modules/jb using modules/jb_strategy).
if(NIMRTC_MODULE_NVCODEC)
    add_subdirectory(nvcodec)
endif()

if(NIMRTC_MODULE_H264)
    add_subdirectory(h264)
endif()

# v1.3 (video plan C4 / C8): the H.265 codec module.  It links
# nimrtc::nvcodec — the shared lower-level module that owns the NVIDIA
# driver integration (NVENC / NVDEC) and exposes it through
# codec-parameterised entry points.  This is the documented
# cross-module dependency pattern (same shape as modules/jb using
# modules/jb_strategy).
if(NIMRTC_MODULE_H265 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/h265/CMakeLists.txt")
    if(NOT NIMRTC_MODULE_NVCODEC)
        message(FATAL_ERROR
            "NIMRTC_MODULE_H265 requires NIMRTC_MODULE_NVCODEC "
            "(the shared NVIDIA NVENC / NVDEC backend module)")
    endif()
    add_subdirectory(h265)
endif()

# v1.3 (video plan C6 / C8): the AV1 codec module.  Same cross-module
# dependency on nimrtc::nvcodec as the H.265 module above.
if(NIMRTC_MODULE_AV1 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/av1/CMakeLists.txt")
    if(NOT NIMRTC_MODULE_NVCODEC)
        message(FATAL_ERROR
            "NIMRTC_MODULE_AV1 requires NIMRTC_MODULE_NVCODEC "
            "(the shared NVIDIA NVENC / NVDEC backend module)")
    endif()
    add_subdirectory(av1)
endif()

# Remote-desktop plan B11 — the VP9 codec module.  It carries the
# *optional* software VP9 encoder (the vendored libvpx, which is
# option-gated behind NIMRTC_VENDORED_LIBVPX and defaults OFF).  The
# module itself is self-contained: it depends on nimrtc::core,
# nimrtc::plugins and nimrtc::video_frame only.
if(NIMRTC_MODULE_VP9 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/vp9/CMakeLists.txt")
    add_subdirectory(vp9)
endif()

# Embedded SoC hardware codec backend (V4L2 Memory-to-Memory).  Self-contained:
# it depends on nimrtc::core, nimrtc::plugins and nimrtc::video_frame only.
# Default OFF, like every other hardware backend.
if(NIMRTC_MODULE_VIDEO_CODEC_V4L2M2M AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/video_codec_v4l2m2m/CMakeLists.txt")
    add_subdirectory(video_codec_v4l2m2m)
endif()

# -----------------------------------------------------------------------------
# Video R2 modules — must each be self-contained, no cross-module deps
# unless explicitly listed in the module's own CMakeLists.txt.
# Each add_subdirectory is guarded by EXISTS so a not-yet-implemented
# module directory doesn't break the build; flip the option to ON once
# the module gains its CMakeLists.txt and sources.
# -----------------------------------------------------------------------------
if(NIMRTC_MODULE_VIDEO_SDP_ATTRIBUTES)
    add_subdirectory(video_sdp_attributes)
endif()

if(NIMRTC_MODULE_VIDEO_SOURCE)
    add_subdirectory(video_source)
endif()

# Remote-desktop plan A1 / A2: the capture-*device* layer.  It is a
# sibling of video_source, not a child: a capture device enumerates
# devices and negotiates a format, and the source seam turns its output
# into the frame stream the engine already knows how to pump.
if(NIMRTC_MODULE_VIDEO_CAPTURE)
    add_subdirectory(video_capture)
endif()

if(NIMRTC_MODULE_VIDEO_STATS
        AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/video_stats/CMakeLists.txt")
    add_subdirectory(video_stats)
endif()

if(NIMRTC_MODULE_VIDEO_RTCP_FEEDBACK
        AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/video_rtcp_feedback/CMakeLists.txt")
    add_subdirectory(video_rtcp_feedback)
endif()

# v1.3 Q3 (video plan T1): the RFC 4588 retransmission payload format.
#
# Self-contained: it depends on nimrtc::core only (byte spans and
# results).  It is a *format* module -- the two-octet OSN header and the
# `apt=` SDP parameter.
#
# Two consumers link it:
#
#   * the video pipeline, which frames and unwraps the retransmission
#     payload; and
#   * the engine, which needs the `apt=` parameter to *negotiate* the
#     retransmission stream and the `rtx/90000` encoding name to write
#     the `a=rtpmap:` line.
#
# The engine's dependency is the same kind as its `rtp` / `sdp` one: a
# wire contract, not a replaceable implementation (ADR-025 / the L4
# exception in AGENTS.md).
if(NIMRTC_MODULE_RTX AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/rtx/CMakeLists.txt")
    add_subdirectory(rtx)
endif()

if(NIMRTC_MODULE_VIDEO_PIPELINE
        AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/video_pipeline/CMakeLists.txt")
    if(NOT NIMRTC_MODULE_VIDEO_RTCP_FEEDBACK)
        message(FATAL_ERROR
            "NIMRTC_MODULE_VIDEO_PIPELINE requires NIMRTC_MODULE_VIDEO_RTCP_FEEDBACK "
            "(the v1.3 Q3 feedback bridge encodes NACK/PLI for the video pipeline)")
    endif()
    if(NOT NIMRTC_MODULE_RTX)
        message(FATAL_ERROR
            "NIMRTC_MODULE_VIDEO_PIPELINE requires NIMRTC_MODULE_RTX "
            "(the v1.3 Q3 retransmission payload format: RFC 4588)")
    endif()
    add_subdirectory(video_pipeline)
endif()

if(NIMRTC_MODULE_VIDEO_SINK)
    add_subdirectory(video_sink)
endif()

# -----------------------------------------------------------------------------
# v1.3 Q6 (remote-desktop plan R3): the render-clock module — the video half
# of the A/V-sync correction.
#
# Self-contained: it depends on nimrtc::core + nimrtc::plugins (the seam it
# implements) and on nothing else.  The engine wiring — resolving the clock
# through the registry and feeding it the ADR-017 skew — lives in the engine.
# -----------------------------------------------------------------------------
if(NIMRTC_MODULE_VIDEO_SYNC)
    add_subdirectory(video_sync)
endif()

# -----------------------------------------------------------------------------
# Remote-desktop control plane — the input module (plan Track G).
#
# Self-contained: it depends on nimrtc::core only, and it registers no
# plugin (G3 says it is "a module, not a seam" — the transport is a
# DataChannel and only the payload format is NimRTC's).  The engine wiring
# for the control path is a separate item (G1 / G2) and does not live here.
# -----------------------------------------------------------------------------
if(NIMRTC_MODULE_RD_INPUT)
    add_subdirectory(rd_input)
endif()

# -----------------------------------------------------------------------------
# Remote-desktop control plane — the input-injection module (plan Track G).
#
# The device side of the control plane: the module that actually makes the
# remote operating system believe that a key was pressed.  It consumes the
# rd_input vocabulary and depends on nothing else, so it is self-contained.
# -----------------------------------------------------------------------------
if(NIMRTC_MODULE_RD_INPUT_INJECT)
    add_subdirectory(rd_input_inject)
endif()

# -----------------------------------------------------------------------------
# Remote-desktop session guard — the "is this workstation capturable?" probe.
#
# Self-contained: it depends on nimrtc::core only, and it registers no
# plugin (the engine never resolves it — the device-side example does).
# -----------------------------------------------------------------------------
if(NIMRTC_MODULE_RD_SESSION)
    add_subdirectory(rd_session)
endif()

# -----------------------------------------------------------------------------
# Remote-desktop plan Track D — the video rate controller (D1 / D2 / D3 / D4).
#
# Self-contained: it depends on nimrtc::core + nimrtc::plugins (the seam it
# implements) and on nothing else.  The engine wiring — resolving the
# controller through the registry and pushing its level into the encoder's
# parameter set — lives in the engine.
# -----------------------------------------------------------------------------
if(NIMRTC_MODULE_VIDEO_BITRATE_CONTROL)
    add_subdirectory(video_bitrate_control)
endif()

# -----------------------------------------------------------------------------
# Remote-desktop plan Track J — the QoE metrics module (J3 / J6).
#
# The *metrics* are self-contained (they depend on nimrtc::core only), but
# the engine may not include a concrete module's header (Layout Invariant 4
# / ADR-025), so the module also ships a thin adapter that implements the
# `plugins::IQoeCollector` seam from src/plugins/.  The adapter adds no
# policy: it is a translation layer, so there is exactly one implementation
# of each metric in the tree.
#
# The engine resolves the adapter through the registry's qoe-collector slot
# (`EngineConfig::qoe_collector_name`) and pushes the presented-frame
# events into it.
# -----------------------------------------------------------------------------
if(NIMRTC_MODULE_RD_QOE)
    add_subdirectory(rd_qoe)
endif()

# -----------------------------------------------------------------------------
# Remote-desktop plan Track F — the audio-device module (F1's seams are in
# src/plugins/; this is their implementation).
#
# Self-contained: it depends on nimrtc::core + nimrtc::plugins (the seams
# it implements) and on the vendored PortAudio.  The engine wiring for the
# audio-device path (plan F3 — reporting the played-out samples to the 3A)
# is a separate item and does not live here.
# -----------------------------------------------------------------------------
if(NIMRTC_MODULE_AUDIO_DEVICE)
    add_subdirectory(audio_device)
endif()

# -----------------------------------------------------------------------------
# v1.3 plan Q5 — the network simulation module (the simulated NAT + the
# impairment shaper).
#
# A *test* facility, not an engine seam: its only consumers are the soak
# harness (`examples/soak-p2p`) and its own unit tests.  It stands apart
# from the engine on purpose — L4 forbids the engine from including a
# concrete module, and the soak is a host which drives two engines, so it
# may link the module directly the same way `examples/` may link any module.
# -----------------------------------------------------------------------------
if(NIMRTC_MODULE_NET_SIM AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/net_sim/CMakeLists.txt")
    add_subdirectory(net_sim)
endif()

# CTest discovery: enable_testing() at this level so that each module's
# tests subdirectory (added via add_subdirectory(tests) in the module's
# own CMakeLists.txt) appears in the src/modules/CTestTestfile.cmake.
# The root-level subdirs("src/modules") entry then recurses into it.
if(NIMRTC_BUILD_TESTS)
    enable_testing()
    if(NOT DEFINED OPUS_UNIT_TESTS)
        set(OPUS_UNIT_TESTS 1)
    endif()
endif()

# Future modules:
# if(NIMRTC_MODULE_FOO) add_subdirectory(foo) endif()