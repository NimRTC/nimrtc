// Note: This file intentionally saved as UTF-8 with BOM so that MSVC
// (compiling with a non-UTF-8 code page such as CP936/GBK on Chinese Windows)
// does not emit C4819 for any future non-ASCII characters in comments.

/**
 * @file tests/test_api_classification.cpp
 * @brief v1.0.0-alpha.1 Sec.12.3.1 DoD gate #6 (extension) -- public header
 *        classification coverage check.
 *
 * ## What this test verifies
 *
 * Per ADR-015 (`docs/adr/ADR-015-api-stability-policy.md`) and
 * `docs/plan/v1.0-plan.md` Sec.12.3.1, every public symbol under
 * `src/<mod>/include/nimrtc/<mod>/<name>.hpp` must carry a stability
 * classification.  In v1.0.0-alpha.1 that means every public
 * header file must contain at least one `NIMRTC_API_STABLE` or
 * `NIMRTC_API_UNSTABLE` marker.
 *
 * This test walks the source tree at runtime and asserts:
 *
 * 1. `every_header_has_at_least_one_marker` -- for every `.hpp`
 *    under `<root>/src/<mod>/include/nimrtc/<mod>` (excluding
 *    `<root>/src/third_party/<mod>`), the file content contains at
 *    least one occurrence of `NIMRTC_API_STABLE` or
 *    `NIMRTC_API_UNSTABLE`.  Failures print the full missing list
 *    so the next PR can apply the missing markers mechanically.
 *
 * 2. `total_header_count_matches_baseline` -- the count of public
 *    headers equals the v1.0.0-beta.1 baseline of 100.  A drift
 *    here signals that new public headers were added without
 *    updating the classification sweep; bump the baseline in the
 *    same PR that adds the header.
 *
 * 3. `header_set_matches_manifest` -- the public-header *set* equals
 *    the checked-in `docs/api/public_headers.manifest`.  Test 2 checks
 *    the cardinality; a count cannot tell a swap from a change
 *    (deleting `a.hpp` and adding `b.hpp` in the same PR leaves the
 *    count untouched, so CI would stay green while the public surface
 *    moved).  ADR-015 calls the surface a *contract*, and a contract
 *    needs the actual list, not its cardinality.
 *
 * ## Why runtime (not compile-time) check
 *
 * `NIMRTC_API_STABLE` and `NIMRTC_API_UNSTABLE` are empty macros
 * in v1.0.0-alpha.1 (visual markers only).  A compile-time check
 * cannot detect "header X has no markers" because the preprocessor
 * erases them.  A runtime filesystem walk is the authoritative
 * way to count marker occurrences per file.
 *
 * ## Configuration
 *
 * `NIMRTC_SOURCE_ROOT` is injected by CMake
 * (`target_compile_definitions(... NIMRTC_SOURCE_ROOT=${CMAKE_SOURCE_DIR})`).
 * The test must not hardcode any path; it only uses the compile-time
 * injection so the same binary runs unmodified from any build
 * directory.
 *
 * ## Platform coverage
 *
 * Windows MSVC / Linux GCC / macOS Clang.  Uses C++17 `<filesystem>`.
 * No network access.
 */

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#ifndef NIMRTC_SOURCE_ROOT
    #error "NIMRTC_SOURCE_ROOT must be defined via CMake target_compile_definitions"
#endif

namespace fs = std::filesystem;

namespace {

// -----------------------------------------------------------------------------
// Filesystem walker
// -----------------------------------------------------------------------------

/// Recursively collect every `.hpp` under `<root>/src/<mod>/include/nimrtc/<mod>`
/// that is NOT under `<root>/src/third_party/<mod>`.
///
/// Returns paths sorted lexicographically (stable ordering for ctest output).
std::vector<fs::path> collect_public_headers(const fs::path& root) {
    std::vector<fs::path> result;
    fs::path src = root / "src";
    if (!fs::exists(src) || !fs::is_directory(src)) {
        return result;
    }
    for (auto entry = fs::recursive_directory_iterator(
                 src, fs::directory_options::skip_permission_denied);
         entry != fs::recursive_directory_iterator();
         ++entry) {
        if (!entry->is_regular_file()) {
            continue;
        }
        const fs::path& p = entry->path();
        // Normalize path separators to '/' for substring matching so the
        // check works identically on Windows (backslash) and POSIX (slash).
        std::string path_str = p.generic_string();
        // Must live under .../include/nimrtc/...
        if (path_str.find("/include/nimrtc/") == std::string::npos) {
            continue;
        }
        // Must not live under src/third_party/.
        if (path_str.find("/third_party/") != std::string::npos) {
            continue;
        }
        if (p.extension() != ".hpp") {
            continue;
        }
        result.push_back(p);
    }
    std::sort(result.begin(), result.end());
    return result;
}

// -----------------------------------------------------------------------------
// Marker counter (per file)
// -----------------------------------------------------------------------------

struct MarkerCounts {
    int stable     = 0;
    int unstable   = 0;
    int deprecated = 0;
};

/// Count occurrences of NIMRTC_API_STABLE / UNSTABLE / DEPRECATED in `file`.
///
/// `std::regex` is used (not <regex> std::search) so the match is anchored
/// at a word boundary and avoids false positives in unrelated identifiers
/// (e.g. `NIMRTC_API_STABLE_FOO`).
MarkerCounts count_markers(const fs::path& file) {
    std::ifstream f(file);
    if (!f) {
        return {};
    }
    std::ostringstream ss;
    ss << f.rdbuf();
    const std::string content = ss.str();

    auto count = [&content](const char* pat) -> int {
        // The sregex_iterator constructor takes a const std::basic_regex&,
        // not an rvalue, so we must store the regex in a named local.
        // Passing a temporary `std::regex(pat)` directly triggers C2280
        // ("attempting to reference a deleted function") on MSVC.
        const std::regex re(pat);
        const auto begin = std::sregex_iterator(content.begin(), content.end(), re);
        const auto end = std::sregex_iterator();
        return static_cast<int>(std::distance(begin, end));
    };

    MarkerCounts c;
    c.stable     = count(R"(NIMRTC_API_STABLE\b)");
    c.unstable   = count(R"(NIMRTC_API_UNSTABLE\b)");
    c.deprecated = count(R"(NIMRTC_API_DEPRECATED\b)");
    return c;
}

} // namespace

// -----------------------------------------------------------------------------
// Test 1 -- every public header has >=1 stability classification marker
// -----------------------------------------------------------------------------

TEST(public_header_classification, every_header_has_at_least_one_marker) {
    const fs::path root = fs::path(NIMRTC_SOURCE_ROOT);
    const auto headers = collect_public_headers(root);

    ASSERT_FALSE(headers.empty())
        << "No public headers found under " << root
        << "/src/<mod>/include/nimrtc/<mod>.  Check NIMRTC_SOURCE_ROOT and the "
        << "include-directory layout in the project.";

    std::vector<fs::path> missing;
    int total_stable = 0;
    int total_unstable = 0;
    int total_deprecated = 0;

    for (const auto& h : headers) {
        const MarkerCounts c = count_markers(h);
        total_stable     += c.stable;
        total_unstable   += c.unstable;
        total_deprecated += c.deprecated;
        if (c.stable == 0 && c.unstable == 0) {
            missing.push_back(h);
        }
    }

    // Print a human-readable summary to stdout so ctest -V shows it on
    // both pass and fail runs.  Engineers triaging the sweep can read the
    // exact list without rerunning with -V -V.
    std::cout << "[classification] source_root=" << root.generic_string() << '\n'
              << "[classification] headers=" << headers.size()
              << " stable=" << total_stable
              << " unstable=" << total_unstable
              << " deprecated=" << total_deprecated
              << " missing_markers=" << missing.size() << '\n';

    if (!missing.empty()) {
        std::cout << "[classification] missing files (" << missing.size()
                  << "):\n";
        for (const auto& m : missing) {
            // Strip the source-root prefix for readability.
            std::string rel = m.generic_string();
            const std::string root_prefix =
                std::string(root.generic_string()) + "/";
            if (rel.rfind(root_prefix, 0) == 0) {
                rel = rel.substr(root_prefix.size());
            }
            std::cout << "  " << rel << '\n';
        }
    }

    EXPECT_TRUE(missing.empty())
        << missing.size() << " of " << headers.size()
        << " public headers have no NIMRTC_API_STABLE/UNSTABLE marker. "
        << "See the [classification] section above for the full list. "
        << "Per ADR-015, every public symbol must carry a stability "
        << "classification; apply NIMRTC_API_STABLE to all public "
        << "declarations in the missing files.";
}

// -----------------------------------------------------------------------------
// Test 2 -- total header count matches the v1.0.0-alpha.1 baseline
// -----------------------------------------------------------------------------

TEST(public_header_classification, total_header_count_matches_baseline) {
    const fs::path root = fs::path(NIMRTC_SOURCE_ROOT);
    const auto headers = collect_public_headers(root);

    // v1.0.0-alpha.2 baseline: 97 public headers (89 from alpha.1
    // plus 8 new headers landing with v0.14.0 alpha.2:
    //   7 new headers under src/web_transport/include/nimrtc/
    //   web_transport/ (the WebTransport / QUIC seam, per
    //   ADR-014 + v0.14-plan.md section 2.1.1 WT-SEAM):
    //     - web_transport_session_iface.hpp
    //     - web_transport_session_factory.hpp
    //     - bidi_stream_iface.hpp
    //     - uni_stream_iface.hpp
    //     - datagram_facade.hpp
    //     - web_transport_config.hpp
    //     - web_transport_state.hpp
    //   1 new header under src/modules/dtls/include/nimrtc/dtls/
    //     (the DTLS handshake reassembler seam):
    //     - dtls_handshake_reassembler.hpp
    // Verified 2026-10-16 by the alpha.2 classification sweep;
    // see docs/plan/v0.14-plan.md section 3.1 Gate #2 (the alpha.2
    // seam compile-only test pins the same header set).
    //
    // v0.14.0-beta.1 bump: +2 public headers (97 -> 99) for the
    //   `WebTransportDataChannel` data-plane landing (DC-1 /
    //   ADR-014):
    //     - web_transport_data_channel.hpp
    //     - web_transport_plugin.hpp
    //
    // v0.14.0-beta.2 bump: +1 public header (99 -> 100) for the
    //   WebTransport server seam (Case E / WT-SEVER):
    //     - web_transport_server.hpp
    //
    // ADR-017 bump: +1 public header (100 -> 101) for the
    //   NTP <-> RTP-TS timeline seam:
    //     - rtp/timeline.hpp
    //
    // v0.15.0 bump: +1 public header (101 -> 102) for the
    //   SCTP DCEP codec (DATA_CHANNEL_OPEN/ACK encode/decode):
    //     - sctp/dcep.hpp
    //
    // v1.1 M2 bump: +1 public header (102 -> 103) for the
    //   StrategyValidator p99 budget enforcement helper:
    //     - transport/strategy_validator.hpp
    //
    // v1.1 Q2 bump: +1 public header (103 -> 104) for the shared
    //   adaptive jitter-buffer strategy (audio + video front-ends):
    //     - jb_strategy/adaptive_delay.hpp
    //
    // v1.1 X2 bump: +2 public headers (104 -> 106) for the SRTP
    //   backend seam (seam only, SM4-GCM out of scope for v1.1):
    //     - plugins/srtp_backend.hpp (ISrtpSessionBackend + factory)
    //     - srtp/libsrtp_backend.hpp (libsrtp-backed seam adapter)
    //
    // v1.2.0 bump: +3 public headers (106 -> 109) for the audio
    //   pipeline's two plugin seams and the audio_rx module header
    //   (spec E-8; audio-pipeline plan WP-1 / WP-3):
    //     - plugins/audio_decoder.hpp (IAudioDecoder + factory)
    //     - plugins/audio_receiver.hpp (IAudioReceiver + factory)
    //     - audio_rx/audio_rx.hpp (the module's public header)
    //
    // v1.2.0 M1 bump: +1 public header (109 -> 110) for the RTCP
    //   compound-packet / REMB demux types:
    //     - rtp/rtcp.hpp
    //
    // v1.2.0 M1 bump: +2 public headers (110 -> 112) for the
    //   receiver-side network-feedback seam and its module header
    //   (video-pipeline plan F2):
    //     - plugins/net_feedback.hpp (INetFeedback + factory)
    //     - net_feedback/net_feedback.hpp (the module's public header)
    //
    // P1 hardening bump (2026-11-09): +1 public header (112 -> 113)
    //   for the registry umbrella that replaces the seam includes
    //   that used to live at the bottom of nimrtc/core/registry.hpp:
    //     - plugins/registry.hpp (the registry + the 13 nimrtc/plugins/
    //       seam interfaces; the optional-module seams stay out of it)
    //
    // v1.2.0 bump (2026-11-10): +4 public headers (113 -> 117) for the
    //   session-model seam, the session module's model header, and the
    //   RFC 4733 (DTMF) seam (session capability plan N1 / T1 / D1):
    //     - plugins/session.hpp (ISession + factory) -- the seam the
    //       engine drives to build the SDP media list; the concrete
    //       model stays in src/modules/session/ and is reached through
    //       the registry, not by including the module's headers.
    //     - session/session_model.hpp (the module's public header --
    //       the `plugins::ISession` implementation the engine drives)
    //     - plugins/dtmf.hpp (IDtmfCodec -- the RFC 4733
    //       telephone-event seam; DTMF is off by default, see the
    //       session capability plan's decision OD-B)
    //     - dtmf/dtmf.hpp (the DTMF module's own public header -- the
    //       concrete RFC 4733 codec; the seam above is what the engine
    //       resolves through the registry)
    //
    // v1.2.0 M3 bump: +1 public header (117 -> 118) for the token-bucket
    //   pacer (video-pipeline plan P1):
    //     - pacing/pacing.hpp (the token bucket on a monotonic clock)
    //
    //
    // v1.3 bump: +2 public headers (121 -> 123) for the H.265 / AV1 RTP
    //   payload formats (video plan C4 / C6):
    //     - video_payload/h265.hpp (RFC 7798 Single NAL / AP / FU)
    //     - video_payload/av1.hpp (draft-ietf-payload-av1 framing)
    //
    // v1.3 bump: +3 public headers (123 -> 126) for the shared `nvcodec`
    //   module -- the NVIDIA driver integration (NVENC / NVDEC) that the
    //   H.264, H.265 and AV1 codec modules consume:
    //     - nvcodec/nv_codec_kind.hpp (the codec descriptor table)
    //     - nvcodec/nv_backends.hpp (the codec-generic NVENC / NVDEC
    //       entry points)
    //     - plugins/hw_composite_codec.hpp (the encoder+decoder adapter)
    //
    // v1.3 bump: +6 public headers (126 -> 132) for the H.265 and AV1
    //   codec modules (video plan C4 / C8) — the codec-specific halves
    //   that sit on top of the shared `nvcodec` driver integration:
    //     - h265/codec_plugin.hpp (the H.265 plugin factory)
    //     - h265/decoder.hpp (the H.265 software decoder)
    //     - h265/hw_backends.hpp (the H.265 NVENC / NVDEC backend ids)
    //     - av1/codec_plugin.hpp (the AV1 plugin factory)
    //     - av1/decoder.hpp (the AV1 software decoder)
    //     - av1/hw_backends.hpp (the AV1 NVENC / NVDEC backend ids)
    //
    // v1.2.0 (session capability plan X1 / X3) bump: +4 public headers
    //   (118 -> 122) for the RTCP Extended Report seam and the TMMBR
    //   messages:
    //     - plugins/xr_report.hpp (IXrReport + factory -- the RFC 3611
    //       seam the engine routes the inbound XR sub-packets into)
    //     - rtp/rtcp_xr.hpp (the RFC 3611 XR block parser / builder)
    //     - rtp/rtcp_tmmbr.hpp (the RFC 5104 TMMBR / TMMBN messages)
    //     - rtp/xr_report_plugin.hpp (the module-side adapter that puts
    //       the XR parser behind the seam)
    //
    // v1.3 bump: +3 public headers (122 -> 125) for the shared `nvcodec`
    //   module -- the NVIDIA driver integration (NVENC / NVDEC) that the
    //   H.264, H.265 and AV1 codec modules consume:
    //     - nvcodec/nv_codec_kind.hpp (the codec descriptor table)
    //     - nvcodec/nv_backends.hpp (the codec-generic NVENC / NVDEC
    //       entry points)
    //     - plugins/hw_composite_codec.hpp (the encoder+decoder adapter)
    //
    // v1.3 bump: +2 public headers (125 -> 127) for the H.265 / AV1 RTP
    //   payload formats (video plan C4 / C6):
    //     - video_payload/h265.hpp (RFC 7798 Single NAL / AP / FU)
    //     - video_payload/av1.hpp (draft-ietf-payload-av1 framing)
    //
    // v1.3 bump: +6 public headers (127 -> 133) for the H.265 and AV1
    //   codec modules (video plan C4 / C8) — the codec-specific halves
    //   that sit on top of the shared `nvcodec` driver integration:
    //     - h265/codec_plugin.hpp (the H.265 plugin factory)
    //     - h265/decoder.hpp (the H.265 software decoder)
    //     - h265/hw_backends.hpp (the H.265 NVENC / NVDEC backend ids)
    //     - av1/codec_plugin.hpp (the AV1 plugin factory)
    //     - av1/decoder.hpp (the AV1 software decoder)
    //     - av1/hw_backends.hpp (the AV1 NVENC / NVDEC backend ids)
    //
    // `session/track.hpp` already existed at v1.1.0 and is part of the
    // 113 baseline; it is only listed above because the two session
    // headers that are new are siblings of it.
    //
    // v1.3 bump: +3 public headers (133 -> 136) for the video-capture
    //   layer (remote-desktop plan A2 / A2b) — the bounded frame queue
    //   the capture backends hand frames to, and the plugin seam the
    //   engine resolves the capture device through:
    //     - plugins/video_capture.hpp (IVideoCapture + factory seam)
    //     - video_capture/capture_queue.hpp (the portable bounded queue)
    //     - video_capture/synthetic_capture.hpp (the synthetic device)
    //
    // v1.2.0 bump: +1 public header (136 -> 137) for the SRTP
    //   crypto-backend seam's registration entry point (architecture
    //   remediation plan B7 / Q3) — the module-side entry point that
    //   publishes the built-in backend into the registry's SRTP slot:
    //     - srtp/srtp_plugin.hpp (register_default_plugins() for the
    //       SRTP backend family; mirrors the DTLS seam's
    //       dtls_plugin.hpp)
    //
    // Remote-desktop plan A6 / A10 / A3 bump: +4 public headers
    // (136 -> 140) for the capture layer's cursor seam, the shared
    // capture -> frame-stream adapter, and the Windows display-capture
    // backend:
    //     - video_capture/cursor_compositor.hpp (the pluggable cursor
    //       layer: ICursorSource / ICursorCompositor)
    //     - video_capture/capture_source_adapter.hpp (the shared
    //       capture -> VideoSourceFrame adapter)
    //     - video_capture/dxgi_desktop_dup.hpp (the Windows DXGI
    //       Desktop Duplication device and its factory)
    //     - video_capture/win_cursor_source.hpp (the Windows cursor
    //       source: GetCursorInfo + GetIconInfo pointer extraction)
    //
    // Remote-desktop plan A3 bump: +1 public header (140 -> 141) for
    // the Windows Graphics Capture backend:
    //     - video_capture/wgc_capture.hpp (the Windows Graphics
    //       Capture device and its factory)
    //
    // Remote-desktop plan A5 bump: +3 public headers (141 -> 144) for
    // the Linux capture backends:
    //     - video_capture/x11_capture.hpp (the X11 XGetImage display
    //       capture device and its factory)
    //     - video_capture/x11_cursor_source.hpp (the X11 cursor
    //       source: XFixesGetCursorImage pointer extraction)
    //     - video_capture/portal_capture.hpp (the XDG Desktop Portal +
    //       PipeWire capture device and its factory)
    //
    // Remote-desktop plan A4 bump: +1 public header (144 -> 145) for
    // the macOS ScreenCaptureKit capture backend:
    //     - video_capture/screen_capture_kit.hpp (the ScreenCaptureKit
    //       capture device and its factory)
    //
    // Logged baseline values from the alpha.1 dry run:
    //     2/2 PASS, headers=89 stable=107 unstable=6 deprecated=8
    //     missing_markers=0.
    // Bump this constant in the same PR that intentionally adds/removes
    // a public header.
    //
    // v1.3.0 (M1, remote-desktop): +11 headers on top of main's 137 --
    // the GPU device registry
    // (src/core/include/nimrtc/core/gpu_device_registry.hpp) and the
    // ten capture-layer headers:
    //     - video_capture/capture_source_adapter.hpp
    //     - video_capture/cursor_compositor.hpp
    //     - video_capture/dirty_rect_diff.hpp
    //     - video_capture/dxgi_desktop_dup.hpp
    //     - video_capture/portal_capture.hpp
    //     - video_capture/screen_capture_kit.hpp
    //     - video_capture/wgc_capture.hpp
    //     - video_capture/win_cursor_source.hpp
    //     - video_capture/x11_capture.hpp
    //     - video_capture/x11_cursor_source.hpp
    //
    // NOTE: the count is 148 and not 137 + 11 = 148 by coincidence --
    // it is simply the number of public headers the merged tree
    // actually has.  main moved the dtls / raw_udp / sctp / transport /
    // web_transport headers under src/modules/ (Phase 4 §4.1), which
    // relocated 33 headers without adding or removing any, so the
    // merged tree's count is main's count plus this branch's additions.
    // v1.2.0 bump: +0 public *headers* for the scheduler's real C ABI
    //   (architecture remediation plan D5 / ADR-026) — the `extern "C"`
    //   surface an embedded / FFI host can actually include and link:
    //     - sched/sched_c.h (the pure-C11 S-family entry points)
    //
    //   NOTE: this sweep counts `.hpp` only (see collect_public_headers()),
    //   and `sched_c.h` is a `.h` — so the count does NOT move.  The C
    //   header is still a public, installed header, so it is covered by
    //   the ADR-015 *symbol* freeze (scripts/api_freeze_scan.js walks
    //   `.hpp` too — but the C header carries no C++ symbols, so it has
    //   nothing to classify) and by the CI check that every installed
    //   public header is C-clean.
    //
    // v1.2.0 bump: +2 public headers (137 -> 139) for the `assembly`
    //   module's bridges (architecture remediation plan §4.2 / D2 — the
    //   `assembly` disposition).  Until these existed the `assembly`
    //   module was a complete implementation with a full test suite
    //   that **nothing in the product ever called** — a Profile was
    //   parsed, serialised and round-tripped, and then dropped on the
    //   floor:
    //     - assembly/engine_bridge.hpp (Profile -> EngineConfig — the
    //       single authority for the mapping; the transport strategy id
    //       and the per-instance media p99 budget now reach the engine)
    //     - assembly/transport_bridge.hpp (TransportSection ->
    //       ProfileTransportInput -> TransportRequirements — the adapter
    //       between the assembly-layer shape and the transport-side
    //       mirror; header-only, so it adds no link-time dependency)
    //
    // Bump this constant in the same PR that intentionally adds/removes
    // a public header.
    //
    // v1.3 bump: +1 public header (139 -> 140) for the Windows D3D11 /
    //   DXGI presentation sink (remote-desktop plan E2) — the renderer
    //   track's Windows leg, the first concrete `plugins::IVideoSink`
    //   that consumes the GPU delivery path added alongside it:
    //     - video_sink/d3d11_renderer.hpp (the DXGI swap-chain sink)
    //
    // WP-C bump: +1 public header (140 -> 141) for the Windows capture
    //   backends (remote-desktop plan A3) -- the DXGI Desktop Duplication
    //   + WGC thin adapters over the portable capture layer:
    //     - video_capture/windows_capture.hpp (WindowsCapture device)
    //
    // Track C bump: +1 public header (141 -> 142) for the libyuv-backed
    //   scaler (remote-desktop plan C2) -- the SIMD I420 scaling and
    //   BGRA <-> I420 conversion the capture -> encode and display paths
    //   use:
    //     - video_frame/scaler.hpp (VideoFrameScaler / ScaleFilter)
    //
    // Track G bump: +4 public headers (142 -> 146) for the remote-desktop
    //   input module (remote-desktop plan G3 / G4 / G7) -- the module
    //   `src/modules/rd_input/`, which does not exist before this change:
    //     - rd_input/input_event.hpp (the input event vocabulary)
    //     - rd_input/event_codec.hpp (the compact, versioned binary codec)
    //     - rd_input/coalescer.hpp (the pointer coalescer + rate limiter)
    //     - rd_input/safety_filter.hpp (the allow / deny safety filter)
    //
    // Track F bump: +6 public headers (146 -> 152) for the audio-device
    //   layer (remote-desktop plan F1 / F2) -- the capture / playback
    //   seams and the module that implements them:
    //     - plugins/audio_device.hpp (the shared device vocabulary)
    //     - plugins/audio_source.hpp (IAudioSource + factory seam)
    //     - plugins/audio_sink.hpp (IAudioSink + factory seam)
    //     - audio_device/audio_device.hpp (the module's public API)
    //     - audio_device/ring_buffer.hpp (the shared PCM ring buffer)
    //     - audio_device/synthetic_device.hpp (the CI-testable backend)
    //
    // Track D bump: +4 public headers (152 -> 156) for the video rate
    //   controller (remote-desktop plan D1 / D2 / D3 / D4) -- the seam
    //   the engine resolves the ladder through and the module that owns
    //   the ladder policy:
    //     - plugins/video_bitrate_controller.hpp (the seam + factory)
    //     - video_bitrate_control/controller.hpp (the controller)
    //     - video_bitrate_control/factory.hpp (the plugin factory)
    //     - video_bitrate_control/ladder.hpp (the ladder itself)
    //
    // Track J bump: +7 public headers (156 -> 163):
    //   - rd_qoe/qoe_metrics.hpp (the QoE metrics module's public API --
    //     the percentile estimator, the sharpness estimator and the
    //     collector; remote-desktop plan J3 / J6)
    //   - video_capture/unix_capture.hpp, video_capture/unix_capture_core.hpp
    //     (the Unix capture backends -- remote-desktop plan A3 / A4)
    //   - video_sink/egl_renderer.hpp, video_sink/metal_renderer.hpp,
    //     video_sink/presenter_core.hpp, video_sink/scale_to_fit.hpp
    //     (the presentation sinks -- remote-desktop plan E2 / E5)
    //
    // Track K bump: +4 public headers (163 -> 167):
    //   - audio_device/playback_progress.hpp (the playback progress
    //     callback surface for the audio device module)
    //   - audio_device/aec_delay.hpp (the AEC delay estimator surface)
    //   - video_pipeline/keyframe_limiter.hpp (the keyframe limiter)
    //   - video_rtcp_feedback/video_rtcp_feedback.hpp (the region-refresh
    //     RTCP APP packet surface)
    //
    // Track L bump: +1 public header (167 -> 168):
    //   - video_pipeline/incremental_encode.hpp (the dirty-rect incremental
    //     encode controller / driver -- remote-desktop plan B9)
    //
    // Track F bump: +1 public header (the explicit sample-rate
    //   converter -- remote-desktop plan F5):
    //   - audio_device/resampler.hpp
    //
    // Track F bump: +2 public headers (the system-audio (loopback)
    //   capture device and the two-source mixer -- remote-desktop plan
    //   F6):
    //   - audio_device/system_audio.hpp (the system-audio loopback
    //     source: the factory, the device identity, the synthetic
    //     CI-testable device)
    //   - audio_device/mixer.hpp (the two-source mixer: the mix /
    //     separate configuration and the deterministic saturating
    //     add)
    //
    // Track A6/A9 bump: the three headers this track added are already
    //   counted in the 180 total above (they landed before the Track
    //   F bump that set it):
    //   - video_capture/cursor_compositor.hpp (the portable cursor
    //     compositing core -- remote-desktop plan A6)
    //   - video_capture/cursor_source.hpp (the platform cursor source
    //     seam and the pinned fallback -- remote-desktop plan A6)
    //   - video_capture/camera_capture.hpp (the portable camera capture
    //     layer and the synthetic camera -- remote-desktop plan A9)
    //
    // Concurrent bump: +2 public headers (180 -> 182) landed while
    // this track was in flight -- the control-channel seam headers
    // (`plugins/control_channel.hpp` and
    // `rd_input/control_channel.hpp`), added by the track that owns
    // the remote-desktop control channel.
    //
    // Video plan B11 bump: +3 public headers (182 -> 185) for the
    // optional VP9 codec module (`src/modules/vp9/`, the remote-desktop
    // plan B11 / video plan C6 leg), which carries the vendored libvpx
    // software VP9 encoder / decoder and its HW-backend table:
    //   - vp9/codec_plugin.hpp (the VP9 plugin factory)
    //   - vp9/decoder.hpp (the VP9 software decoder)
    //   - vp9/hw_backends.hpp (the VP9 HW backend ids)
    //
    // Remote-desktop plan Track J (J3 / J6) bump: +1 public header
    // (185 -> 186) for the QoE-collector seam:
    //   - plugins/qoe_collector.hpp (the IQoeCollector seam + its
    //     factory, the config and the snapshot value types)
    //
    // Remote-desktop plan Track G (the device side of the control
    // plane) bump: +2 public headers (186 -> 188) for the OS
    // input-injection module (`src/modules/rd_input_inject/`, the
    // plan's Track G device leg):
    //   - rd_input_inject/input_injector.hpp (the InputInjector seam
    //     and its factory: the injection backends and the result
    //     vocabulary)
    //   - rd_input_inject/key_map.hpp (the platform-neutral key
    //     layout and its translation into the OS virtual-key numbers)
    //
    // M1C bump: +1 public header (189 -> 190) for the M1C platform
    //   capture layer that landed on `main` and was merged into this
    //   branch:
    //     - video_capture/dirty_rect_diff.hpp (the dirty-rectangle
    //       detector -- the frame-difference core the platform backends
    //       share)
    //
    //   The same merge also brought in
    //   `core/gpu_device_registry.hpp` (the GPU device registry) and
    //   dropped `video_capture/capture_source_adapter.hpp` (the
    //   intermediary adapter this branch does not need -- the engine
    //   polls `IVideoCapture::pop_frame()` directly), so the net move
    //   is +1.
    //
    // Session-guard bump: +1 public header (190 -> 191) for the
    //   remote-desktop session-guard module
    //   (`src/modules/rd_session/`, the plan's "is this interactive
    //   desktop session still capturable?" module -- the locked
    //   workstation detection and the console-session recovery):
    //     - rd_session/session_guard.hpp (the module's public API --
    //       the guard state vocabulary, the query and the recovery)
    //
    // v1.2.0 (plan E7): -2 public headers (191 -> 189).  The usrsctp
    //   backend was deleted together with its vendored tree, so its two
    //   `@deprecated` public headers are gone:
    //     - sctp/usrsctp_factory.hpp (the opt-in factory)
    //     - sctp/usrsctp_socket.hpp  (the opt-in socket)
    //
    // v1.2.0 (plan Track S / S1, design plan DS-1) bump: +1 public
    //   header (189 -> 190) for the statistics registry -- the named,
    //   snapshot-able view of a session's counters, with the timestamp
    //   and the interval semantics the flat `Engine::Stats` struct
    //   could not express:
    //     - core/stats_registry.hpp (the registry, the snapshot and
    //       the delta -- a `src/core/` type, because every layer has
    //       to speak it: Layout Invariant 1)
    //
    // v1.3 Q3 (video plan T1) bump: +1 public header (190 -> 191) for
    // the RFC 4588 retransmission payload format -- the two-octet OSN
    // header and the `apt=` SDP parameter, the one place both ends of
    // a retransmission agree on the framing:
    //   - rtx/rtx.hpp (the retransmission payload format -- the OSN
    //     framing and the `apt=` / `rtx-time=` parameters)
    //
    // v1.3 Q6 (remote-desktop plan R3) bump: +3 public headers
    // (191 -> 194) for the render clock -- the video half of the
    // A/V-sync correction:
    //   - plugins/video_sync.hpp (the IVideoSyncController seam -- the
    //     one the engine drives, so the engine never names a concrete
    //     module: Layout Invariant 4 / ADR-025)
    //   - video_sync/render_clock.hpp (the module's public API -- the
    //     clock itself: the tolerance band, the present / drop / delay
    //     mapping and the bounded-hold bookkeeping)
    //   - video_sync/video_sync.hpp (the module's public API -- the
    //     registration entry point the default-registrar table calls)
    //
    // v1.3 bump: +1 public header (196 -> 197) for the *borrowed* combined
    //   view over the split codec seam (remote-desktop plan B1).  The
    //   owning composite (`plugins/hw_composite_codec.hpp`) already
    //   counted; this one is the non-owning counterpart the engine hands
    //   out through the deprecated `Engine::video_codec()` accessor:
    //     - plugins/video_codec_view.hpp (the borrowed encoder+decoder view)
    //
    // The baseline above is the total on disk.  Several track bumps
    // landed concurrently (Track J / K / L / F), so the per-track
    // ranges above do not simply add up to it -- the total is what the
    // walker measures and what this constant must match.
    //
    // v1.4 Q? (v1-device-policy D4) bump: +1 public header (196 -> 197)
    // for the capture-device change seam -- the optional interface a
    // capture backend implements when it can report device-list changes
    // natively, so the engine can detect hotplug without polling:
    //   - plugins/capture_device_events.hpp (the ICaptureDeviceEventSource
    //     seam -- a **separate** interface, NOT a new pure virtual on
    //     IVideoCapture, which is STABLE and must not break external
    //     implementors; see ADR-015)
    //
    // v2-ice bump: +1 public header (197 -> 198) for the ICE-over-TCP
    // candidate shape (RFC 6544, slice specs/slices/v2-ice.md §接口约定 3) --
    // the gathered host TCP candidate carries a `tcptype` (active/passive)
    // and its SDP serialisation, both of which the UDP-only libjuice ICE
    // layer cannot express:
    //   - ice/tcp_candidate.hpp (TcpCandidate + TcpCandidateRole + to_sdp)
    // The v1.4 convergence bump: 198 -> 199.  Two public headers land on top
    // of the v2-ice baseline:
    //   - plugins/capture_device_events.hpp (the capture device's hot-plug
    //     event vocabulary -- remote-desktop plan D4)
    //   - plugins/video_codec_view.hpp (the split codec seam's read-only
    //     view over the encode / decode halves)
    //
    // v1.4 (ADR-081) bump: +1 public header (199 -> 200) for the SM4-GCM
    // SRTP backend -- the national-crypto backend implements the
    // `ISrtpSessionBackend` seam without touching libsrtp:
    //   - srtp/sm4gcm_backend.hpp (Sm4GcmBackend + Sm4GcmBackendFactory,
    //     registered under the id "gmssl-sm4")
    //
    // v1.4 R1 redundancy slice (specs/slices/r1-redundancy-seam.md) bump:
    // +3 public headers (200 -> 203) for the RFC 2198 RED redundancy seam
    // and its SDP helpers:
    //   - plugins/redundancy_codec.hpp (IRedundancyCodec + factory +
    //     resolve_redundancy_codec(), registered under id "red")
    //   - modules/sdp/redundancy.hpp (the RED rtpmap/fmtp writers and the
    //     payload-type association parser)
    //   - modules/redundancy/redundancy.hpp (the RFC 2198 block framing --
    //     build_payload / parse_payload)
    //
    // v1.4 R4 simulcast slice (specs/slices/r4-simulcast-negotiation.md):
    // NO bump (203 stays 203) -- the R4 public surface is additive *fields*
    // on already-listed headers, no new header files:
    //   - EngineConfig: simulcast_enabled / simulcast_max_layer /
    //     simulcast_hysteresis_bps
    //   - VideoEncodingStats: is_active / send_rate_percent
    //   - VideoStreamStats: active_rid / active_encoding_id
    // The SDP module's a=rid / a=simulcast model lives on the already-listed
    // sdp/session_description.hpp.
    //
    // v1.4 R2 FEC slice (specs/slices/r2-fec-ulpfec-flexfec.md) bump:
    // +1 public header (203 -> 204) for the RFC 5109 / RFC 8627 FEC payload
    // formats:
    //   - modules/fec/fec.hpp (build_ulpfec_repair / recover_ulpfec /
    //     build_flexfec_repair / recover_flexfec + the wire-format
    //     constants + register_default_plugins(); the seam itself --
    //     plugins/redundancy_codec.hpp -- was already listed by R1, and the
    //     engine's FEC surface is additive fields / accessors on the
    //     already-listed engine/engine.hpp)
    //
    // v1.4 R5 ladder-split slice (specs/slices/r5-ladder-split.md):
    // NO bump (204 stays 204) -- the R5 public surface is additive *fields*
    // on the already-listed engine/engine.hpp, no new header files:
    //   - EngineConfig: encoding_split_enabled (default false)
    //   - VideoEncodingConfig: encoding_resolution_floor (default 0)
    //   - VideoEncodingStats: allocated_bps / ladder_level
    // The second-level split itself (allocate_encoding_shares, the
    // per-encoding ladder levels and the resolution-floor rule) lives in
    // the engine-private video_stream_set.hpp / engine_video_state.hpp,
    // which are not public headers.
    //
    // v1.4 R6 SVC-receive slice (specs/slices/r6-svc-receive-vp9.md):
    // +1 public header (204 -> 205) -- the VP9 SVC receive-side landing
    // adds the authoritative wire parser to the already-listed vp9
    // module (the engine's receive gate uses an engine-private inline
    // SID parse instead, per ADR-025 -- the engine never includes the
    // vp9 module):
    //   - vp9/svc.hpp (the RFC 9559 payload descriptor + Scalability
    //     Structure parser and the spatial-layer dependency closure)
    // The rest of the R6 surface is additive *fields* / one runtime
    // accessor on the already-listed engine/engine.hpp:
    //   - EngineConfig: svc_receive_enabled (default false) /
    //     svc_max_layer (default 0)
    //   - VideoStreamStats: decoded_layer / decoded_frames_per_spatial_layer
    //   - NimRTCEngine::set_video_receive_max_layer (std::string_view
    //     stream_id, std::uint32_t max_layer)
    //
    // v1.4x V5 parallel-enablement slice
    // (specs/slices/v1-4x-parallel-enablement.md) bump:
    // +4 public headers (205 -> 209) -- the per-feature configuration
    // owner headers:
    //   - engine/fec_config.hpp (FecConfigKeys + FecConfig)
    //   - engine/redundancy_config.hpp (RedundancyConfigKeys +
    //     RedundancyConfig)
    //   - engine/simulcast_config.hpp (SimulcastConfigKeys +
    //     SimulcastConfig)
    //   - engine/svc_config.hpp (SvcConfigKeys + SvcConfig)
    //
    // V5 moves the *declaration* of four features' configuration keys
    // out of engine.hpp into their owner headers.  The **public surface
    // is unchanged**: EngineConfig still exposes the same fields with
    // the same names, types, defaults and order -- it now *inherits*
    // them from the key structs, so `cfg.fec_scheme_name = ...` and
    // `cfg.simulcast_enabled = true` read and write exactly as before.
    // That is what keeps the change additive under ADR-015 (no bump of
    // the API version): the fields' *names* are unchanged, only the
    // header that *declares* them.
    //
    // What V5 buys is the **write set**: a later slice that changes one
    // feature's configuration now edits that feature's owner header
    // instead of engine.hpp, so its write set can be disjoint from a
    // sibling's -- which is what lets slices run in parallel.
    // v1.4x Track C (C7, Android) bump: +1 public header (209 -> 210) --
    //   - audio_device/aaudio_backend.hpp (the AAudio capture/playback
    //     factories + aaudio_available())
    // merge(origin/main) bump: +1 public header (210 -> 211) from main.
    // P1.3/P2.1 mobile audio HALs: +2 public headers (211 -> 213) --
    //   - audio_device/ohaudio_backend.hpp (the OHAudio capture/playback
    //     factories + ohaudio_available())
    //   - audio_device/avaudiosession_backend.hpp (the AVAudioSession /
    //     RemoteIO capture/playback factories + avaudiosession_available())
    //
    // v1.4.x bump: +1 public header (213 -> 214) for the browser
    //   WebTransport adapter (wasm32 Phase 1, datagrams):
    //     - web_transport/web_transport_wasm_session.hpp
    //
    // Embodied-AI P1 bump: +1 public header (214 -> 215) for the V4L2 M2M
    //   hardware codec backend:
    //     - video_codec_v4l2m2m/include/nimrtc/v4l2m2m/v4l2m2m_codec.hpp
    //       (the device enumeration + encoder / decoder factories + the
    //        register_default_plugins() entry point)
    //
    // Embodied-AI P1 bump: +1 public header (215 -> 216) for the
    //   low-latency encoder parameter surface:
    //     - video_bitrate_control/include/nimrtc/video_bitrate_control/
    //       low_latency.hpp (the teleop / throughput profiles and the
    //        resolve_low_latency() honesty rule)
    constexpr std::size_t kBaselineHeaderCount = 217;

    EXPECT_EQ(headers.size(), kBaselineHeaderCount)
        << "Public header count drifted from the v1.0.0-beta.1 baseline "
        << "of " << kBaselineHeaderCount << ".  Either new public headers "
        << "were added (update the baseline + run the classification sweep) "
        << "or a public header was removed (update the baseline + ADR-015).";
}

// -----------------------------------------------------------------------------
// Test 3 -- the header SET matches the checked-in manifest
// -----------------------------------------------------------------------------

/**
 * @brief Reads the checked-in public-header manifest.
 *
 * The manifest is `docs/api/public_headers.manifest`: one relative
 * path per line, '/'-separated, sorted, with '#' comment lines.
 *
 * @param root  The repository root (the manifest is relative to it).
 * @param out   Receives the manifest entries.
 *
 * @return True when the manifest was found and parsed.
 */
bool read_manifest(const fs::path& root, std::vector<std::string>& out) {
    const fs::path path =
        root / "docs" / "api" / "public_headers.manifest";
    std::ifstream in(path);
    if (!in) return false;

    std::string line;
    while (std::getline(in, line)) {
        // Strip a trailing CR (the manifest is checked out with CRLF on
        // Windows).
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line.front() == '#') continue;
        out.push_back(line);
    }
    return true;
}

TEST(public_header_classification, header_set_matches_manifest) {
    const fs::path root = fs::path(NIMRTC_SOURCE_ROOT);
    const auto headers = collect_public_headers(root);
    ASSERT_FALSE(headers.empty())
        << "No public headers found under " << root;

    std::vector<std::string> expected;
    ASSERT_TRUE(read_manifest(root, expected))
        << "The public-header manifest is missing or unreadable: "
        << root / "docs" / "api" / "public_headers.manifest"
        << ".  Regenerate it with: python scripts/check_api_manifest.py --write";

    // The tree's set, as manifest-form paths.
    const std::string root_prefix = root.generic_string() + "/";
    std::vector<std::string> actual;
    actual.reserve(headers.size());
    for (const auto& h : headers) {
        std::string rel = h.generic_string();
        if (rel.rfind(root_prefix, 0) == 0) {
            rel = rel.substr(root_prefix.size());
        }
        actual.push_back(rel);
    }
    std::sort(actual.begin(), actual.end());

    EXPECT_EQ(actual, expected)
        << "The public-header set drifted from the checked-in manifest.  "
        << "The count-based gate above cannot see a swap (one header "
        << "removed, one added); this one can.  If the change is "
        << "intentional, regenerate the manifest with: "
        << "python scripts/check_api_manifest.py --write";
}
