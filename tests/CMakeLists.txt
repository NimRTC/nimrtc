# tests/CMakeLists.txt — top-level cross-module integration tests
# ----------------------------------------------------------------------------
# Tests that span multiple modules (e.g. RTP+JB+SDP end-to-end) live here.
# Single-module tests live inside each module's `tests/` directory.
# ----------------------------------------------------------------------------

# ----------------------------------------------------------------------------
# v1.0.0-alpha.1 DoD §12.3.1 gate #6 — core API stability framework tests.
#
# Two GoogleTest executables:
#   - test_api_version:        macro framework smoke test (7/7 cases).
#   - test_api_classification: per-header 鈮? STABLE/UNSTABLE marker check
#                              + baseline header-count check (89 files).
#
# Both tests link only `nimrtc::core` + GTest.  The classification test
# also receives NIMRTC_SOURCE_ROOT via target_compile_definitions so it
# can walk the source tree at runtime (see test_api_classification.cpp).
# ----------------------------------------------------------------------------

# CTest labels for gate.scope (ADR-097): <module> for this directory's tests.
include(NimRTCTestLabels)
function(nimrtc_add_core_api_test name source)
    # Extra sources (headers) may be listed after the translation unit.
    # Listing the generated expectation header here keeps it visible in
    # IDEs and makes the build depend on it, so that regenerating it
    # actually rebuilds the test.
    add_executable(${name} ${source} ${ARGN})
    if(WIN32)
        target_link_libraries(${name} PRIVATE ws2_32)
    endif()
    target_link_libraries(${name} PRIVATE
        nimrtc::core
        GTest::gtest_main)
    target_include_directories(${name} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include")
    target_compile_definitions(${name} PRIVATE
        NIMRTC_SOURCE_ROOT="${CMAKE_SOURCE_DIR}")
    if(WIN32)
        target_compile_definitions(${name} PRIVATE _WIN32_WINNT=0x0601)
    endif()
    nimrtc_apply_options(${name} LENIENT)
    add_test(NAME ${name} COMMAND $<TARGET_FILE:${name}>)
    set_tests_properties(${name} PROPERTIES TIMEOUT 30)
    if(COMMAND gtest_discover_tests)
        nimrtc_gtest_discover_tests(${name}
            PROPERTIES TIMEOUT 30
            DISCOVERY_TIMEOUT 60)
    endif()
endfunction()

nimrtc_add_core_api_test(test_api_version        test_api_version.cpp
                                                  api_version_expectations.hpp)
nimrtc_add_core_api_test(test_api_classification test_api_classification.cpp)

# ----------------------------------------------------------------------------
# v1.2.0 (plan Track S / S1, design plan DS-1) — the core statistics
# registry.
#
# The registry is a `src/core/` type (Layout Invariant 1: core is the
# only INTERFACE library and only exposes stable types), so it is
# tested here, against `nimrtc::core` alone.  The engine-side
# behaviour (the delta being the increment, the timestamp ordering the
# readings) is pinned by `test_engine_stats_snapshot.cpp`, which needs
# the engine.
# ----------------------------------------------------------------------------
nimrtc_add_core_api_test(test_core_stats_registry test_core_stats_registry.cpp)

# `core::bytes` -- the one-line helpers the RTP/RTCP path depends on.
# `as_string_view()` on an empty span used to construct
# `string_view(nullptr, 0)`, which is undefined behaviour on the *frequent*
# zero-payload path; this file pins that an empty span yields an empty,
# usable view.
nimrtc_add_core_api_test(test_core_bytes test_core_bytes.cpp)

# ----------------------------------------------------------------------------
# Architecture-remediation Phase 0.2 — registry consistency guard.
#
# Pins the contract that the `StackConfig` defaults match the ids the
# modules actually register, that every resolvable registry slot is
# populated, that a registration id survives the lifetime of the string
# that carried it, and that a failed factory lookup yields a nullptr
# rather than a half-built stack.
#
# See `docs/plan/architecture-remediation-plan.md` §0.2 (defects A1, A2,
# A3, A11) and the file header of `test_registry_contract.cpp`.
#
# This test is deliberately RED on the unfixed tree — that is what makes
# it a guard rather than a passing decoration.
#
# NOTE: the target is created further down, right after
# `nimrtc_add_engine_test()` is defined, because it must link every
# module that appears in the unified `kDefaultRegistrars[]` table
# (see the LNK2001 rationale in `nimrtc_add_engine_test`).
# ----------------------------------------------------------------------------

# ----------------------------------------------------------------------------
# v0.14.0 alpha.2 — WebTransport seam compile-only test
# (`docs/plan/v0.14-plan.md` §3.1 Gate #2 + `docs/adr/ADR-014`).
#
# The seam is pure-virtual + vendor-agnostic; this test only needs
# `nimrtc::core` + the new seam headers (no msquic link).  The test
# verifies that:
#   - Every interface (`IWebTransportSession` / `IBidirectionalStream` /
#     `IUnidirectionalStream` / `DatagramFacade`) is well-formed and
#     its `static_assert`s fire at compile time.
#   - The `WebTransportConfig` defaults match the v1.0-plan.md §10.4
#     contract (RFC 9000 / RFC 9221).
#   - The `WebTransportState` enum values round-trip.
#
# The actual implementation (`WebTransportMsQuicSession`, etc.) lands
# in v0.14.0-beta.1 alongside the msquic integration; the alpha.2
# cycle ships only the seam + this compile-only test.
# ----------------------------------------------------------------------------
function(nimrtc_add_web_transport_seam_test name source)
    add_executable(${name} ${source})
    if(WIN32)
        target_link_libraries(${name} PRIVATE ws2_32)
    endif()
    target_link_libraries(${name} PRIVATE
        nimrtc::core
        GTest::gtest_main)
    target_include_directories(${name} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include"
        "${CMAKE_SOURCE_DIR}/src/modules/web_transport/include")
    if(WIN32)
        target_compile_definitions(${name} PRIVATE _WIN32_WINNT=0x0601)
    endif()
    nimrtc_apply_options(${name} LENIENT)
    add_test(NAME ${name} COMMAND $<TARGET_FILE:${name}>)
    set_tests_properties(${name} PROPERTIES TIMEOUT 30)
    if(COMMAND gtest_discover_tests)
        nimrtc_gtest_discover_tests(${name}
            PROPERTIES TIMEOUT 30
            DISCOVERY_TIMEOUT 60)
    endif()
endfunction()

nimrtc_add_web_transport_seam_test(test_web_transport_seam
                                    test_web_transport_seam.cpp)

# ----------------------------------------------------------------------------
# v0.14.0-beta.1 (DC-1 land) — WebTransportDataChannel unit test.
#
# The test drives the `WebTransportDataChannel` against a
# `MockWebTransportSession` (no msquic dependency at the test TU;
# the `nimrtc_web_transport` library is linked PRIVATE so the test
# does not need to know about msquic headers).
#
# What this test verifies (per v1.0-plan.md §12.3.3 Gate #2):
#   - `WebTransportDataChannelFactory` is registered with
#     `core::PluginRegistry` under id `"web_transport"`.
#   - The factory produces a channel that implements
#     `plugins::IDataChannel` with the documented `name()`.
#   - The channel routes `send()` to `send_datagram` (kUnreliable)
#     or a bidi stream (kReliableOrdered) per the cached config.
#   - The bidi stream is opened lazily on first `send()` and reused
#     across multiple sends.
#   - `open()` / `close()` are idempotent; `close()` releases the
#     stream.
# ----------------------------------------------------------------------------
function(nimrtc_add_web_transport_dc_test name source)
    add_executable(${name} ${source})
    if(WIN32)
        target_link_libraries(${name} PRIVATE ws2_32)
    endif()
    target_link_libraries(${name} PRIVATE
        nimrtc::web_transport
        nimrtc::core
        GTest::gtest_main)
    target_include_directories(${name} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include"
        "${CMAKE_SOURCE_DIR}/src/plugins/include"
        "${CMAKE_SOURCE_DIR}/src/modules/web_transport/include")
    if(WIN32)
        target_compile_definitions(${name} PRIVATE _WIN32_WINNT=0x0601)
    endif()
    nimrtc_apply_options(${name} LENIENT)
    add_test(NAME ${name} COMMAND $<TARGET_FILE:${name}>)
    set_tests_properties(${name} PROPERTIES TIMEOUT 30)
    # PRE_TEST discovery defers the .exe invocation (needed to enumerate
    # GTest cases) to ctest-time, after the POST_BUILD msquic.dll copy
    # in `nimrtc_copy_msquic_dll()` has run.  Without PRE_TEST, the
    # POST_BUILD gtest_discover_tests probe fails with STATUS_DLL_NOT_FOUND
    # (0xc0000135) on Windows.
    nimrtc_copy_msquic_dll(${name})
    if(COMMAND gtest_discover_tests)
        nimrtc_gtest_discover_tests(${name}
            PROPERTIES TIMEOUT 30
            DISCOVERY_TIMEOUT 60
            DISCOVERY_MODE PRE_TEST)
    endif()
endfunction()

nimrtc_add_web_transport_dc_test(test_web_transport_data_channel
                                  test_web_transport_data_channel.cpp)

# ----------------------------------------------------------------------------
# v1.2.0 (audio pipeline, WP-1) -- the two new plugin seams.
#
# `tests/test_audio_seams.cpp` pins down the contract that WP-2 (the
# Opus-side decoder) and WP-3 (the audio_rx module) build on:
#
#   - the seam headers compile standalone and expose the documented
#     negotiation defaults,
#   - the registry has a *distinct* category per seam, and plugin ids
#     are per-category -- the Opus decoder may use the id "opus" even
#     though the Opus codec plugin already uses "opus" in the codec
#     category,
#   - the static registration macros work,
#   - the engine-side resolvers find what the registry holds and
#     return nullptr for an unknown id (no silent fallback).
#
# The test is dependency-free by design: it uses fake implementations,
# so it needs neither the Opus module nor the audio_rx module.
# ----------------------------------------------------------------------------
function(nimrtc_add_audio_seam_test name source)
    add_executable(${name} ${source})
    if(WIN32)
        target_link_libraries(${name} PRIVATE ws2_32)
    endif()
    target_link_libraries(${name} PRIVATE
        nimrtc::core
        GTest::gtest_main)
    target_include_directories(${name} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include"
        "${CMAKE_SOURCE_DIR}/src/plugins/include"
        # The engine-side resolvers live in the engine's include tree;
        # the resolver header is header-only, so no engine link is needed.
        "${CMAKE_SOURCE_DIR}/src/engine/include")
    if(WIN32)
        target_compile_definitions(${name} PRIVATE _WIN32_WINNT=0x0601)
    endif()
    nimrtc_apply_options(${name} LENIENT)
    add_test(NAME ${name} COMMAND $<TARGET_FILE:${name}>)
    set_tests_properties(${name} PROPERTIES TIMEOUT 30)
    if(COMMAND gtest_discover_tests)
        nimrtc_gtest_discover_tests(${name}
            PROPERTIES TIMEOUT 30
            DISCOVERY_TIMEOUT 60)
    endif()
endfunction()

nimrtc_add_audio_seam_test(test_audio_seams test_audio_seams.cpp)

# NOTE: A real-msquic loopback integration test (test_web_transport_msquic.cpp)
# was drafted for v0.14.0-beta.1 (DC-1 land, Gate #2), but the bundled
# msquic v2.x header surface (QUIC_API_TABLE) lacks the symbols the full
# loopback test depends on (e.g. ConnectionAccept, QUIC_LISTENER_EVENT_LISTENING,
# QUIC_PARAM_LEVEL_LISTENER) — those landed in a later msquic API rev.
# The current test uses a MockWebTransportSession to verify the factory
# registration + public interface. A real-loopback msquic test (8 subtests)
# is deferred to the msquic upgrade in v1.x.

# ----------------------------------------------------------------------------
# v0.14.0-beta.1 (DC-1 land) — WebTransportMsQuicSessionFactory smoke test.
#
# Verifies the v0.14.0-beta.1 WebTransport/QUIC public factory seam:
#   1. Factory `id()` returns "msquic" and is registered with the
#      core::PluginRegistry under that id.
#   2. `factory->create(cfg)` returns a non-null IWebTransportSession.
#   3. A fresh session is in kConnecting; close() transitions to
#      kClosed and is idempotent.
#   4. open_bidi_stream() does not crash in any state.
#   5. list_web_transports() contains "msquic".
#
# The test uses ONLY the public factory seam (IWebTransportSessionFactory +
# IWebTransportSession) with a MockWebTransportSession — no direct .cpp include,
# no LoopbackMsQuicPeer, no Schannel cert provisioning.  Full QUIC loopback
# handshake validation is exercised end-to-end by the Chrome e2e Case E
# harness (interop/chrome/test_chrome_datachannel.html).
# ----------------------------------------------------------------------------
function(nimrtc_add_web_transport_msquic_test name source)
    add_executable(${name} ${source})
    if(WIN32)
        target_link_libraries(${name} PRIVATE ws2_32)
    endif()
    # Link the web_transport library so we get the factory + session
    # types via the public headers.  The test uses ONLY the
    # IWebTransportSessionFactory / IWebTransportSession public seam
    # (no direct .cpp include, which would cause multiple-definition
    # errors with the linked-in implementation).
    target_link_libraries(${name} PRIVATE
        nimrtc::web_transport
        nimrtc::core
        GTest::gtest_main)
    target_include_directories(${name} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include"
        "${CMAKE_SOURCE_DIR}/src/plugins/include"
        "${CMAKE_SOURCE_DIR}/src/modules/web_transport/include")
    # The server seam needs the WebTransport TLS material (build directory).
    # Compiling the binary directory in lets the test probe for it no matter
    # which working directory ctest starts the case from.
    target_compile_definitions(${name} PRIVATE
        NIMRTC_DEFAULT_BUILD_ROOT="${CMAKE_BINARY_DIR}")
    if(WIN32)
        target_compile_definitions(${name} PRIVATE _WIN32_WINNT=0x0601)
    endif()
    nimrtc_apply_options(${name} LENIENT)
    add_test(NAME ${name} COMMAND $<TARGET_FILE:${name}>)
    set_tests_properties(${name} PROPERTIES TIMEOUT 60)
    # PRE_TEST discovery defers the .exe invocation (needed to enumerate
    # GTest cases) to ctest-time, after the POST_BUILD msquic.dll copy
    # in `nimrtc_copy_msquic_dll()` has run.  Without PRE_TEST, the
    # POST_BUILD gtest_discover_tests probe fails with STATUS_DLL_NOT_FOUND
    # (0xc0000135) on Windows.
    nimrtc_copy_msquic_dll(${name})
    if(COMMAND gtest_discover_tests)
        nimrtc_gtest_discover_tests(${name}
            PROPERTIES TIMEOUT 60
            DISCOVERY_TIMEOUT 60
            DISCOVERY_MODE PRE_TEST)
    endif()
endfunction()

nimrtc_add_web_transport_msquic_test(test_web_transport_msquic
                                    test_web_transport_msquic.cpp)

# ----------------------------------------------------------------------------
# v0.14.0-beta.2 (Case E / WT-SEVER) — WebTransport server seam test.
#
# Drives the msquic-backed IWebTransportServer through its public surface:
#   - factory produces a non-null server
#   - running() is false before start()
#   - start() on unprivileged port succeeds (listener binds)
#   - running() is true after start()
#   - stop() is idempotent; running() goes false
#   - restart after stop is safe
#   - start() when already running returns false (no double-start)
#   - set_on_session accepts lambdas; empty std::function unregisters
#
# Compile-time assertions verify IWebTransportServer is abstract and
# create_msquic_webtransport_server has the correct return type.
#
# Note: this test does NOT connect a real Chrome client — that is
# covered by tests/chrome_interop_harness/run_webtransport_harness.py.
# ----------------------------------------------------------------------------
nimrtc_add_web_transport_msquic_test(test_web_transport_server_seam
                                    test_web_transport_server_seam.cpp)

# E2E tests are standalone (custom main(), no GoogleTest). They each use
# raw sockets to verify round-trip behaviour. add_e2e_test is a small wrapper
# that wires the include dirs, links Winsock on Windows, and registers the
# test with CTest.
#
# NOTE: We bypass CMake 4.0's broken CTEST_CONFIGURATION_TYPE conditional in
# CTestTestfile.cmake (which marks non-GTest tests as NOT_AVAILABLE under
# multi-config generators) by hardcoding the Debug/<exe> path here. A
# Release-config build would need a second add_test line — multi-config
# support for non-GTest tests is a known limitation.
function(add_e2e_test name source)
    add_executable(${name} ${source})
    if(WIN32)
        target_link_libraries(${name} PRIVATE ws2_32)
    endif()
    target_link_libraries(${name} PRIVATE nimrtc::rtp)
    target_include_directories(${name} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include"
        "${CMAKE_SOURCE_DIR}/src/plugins/include")
    if(WIN32)
        target_compile_definitions(${name} PRIVATE _WIN32_WINNT=0x0601)
    endif()
    nimrtc_apply_options(${name} LENIENT)
    # Test exe paths differ between single-config (Linux Makefile) and multi-
    # config (MSVC) generators.  On Linux the exe lives at tests/<name>; on
    # MSVC the multi-config generator places it under tests/<CONFIG>/<name>.exe.
    #
    # We used to hardcode "$<$<BOOL:${WIN32}>:Debug/>$<TARGET_FILE:...>" here,
    # but that double-prefixed the path: $<TARGET_FILE> under MSVC already
    # resolves to "tests/Debug/test.exe" (the absolute path), and the gen-expr
    # appended "Debug/" in front of it, producing "Debug/D:/MyOpen/.../tests/
    # Debug/test.exe" which ctest reports as NOT_AVAILABLE.  Just use
    # $<TARGET_FILE> directly and require `-C <config>` to be passed to ctest
    # (or rely on the default Debug selection when invoked from VS Test
    # Explorer).  This is the standard CMake convention for add_test().
    add_test(NAME ${name}
        COMMAND $<TARGET_FILE:${name}>)
    set_tests_properties(${name} PROPERTIES TIMEOUT 30)
endfunction()

# RTP round-trip over UDP loopback.
add_e2e_test(test_udp_loopback  test_udp_loopback.cpp)

# RTCP SR/RR/NACK round-trip over UDP loopback.
add_e2e_test(test_rtcp_loopback test_rtcp_loopback.cpp)

# Parser error-path matrix (no network).
add_e2e_test(test_error_matrix  test_error_matrix.cpp)

# ----------------------------------------------------------------------------
# SRTP unit tests (libsrtp2 AES-CM encrypt/decrypt/replay/auth).
# Requires libsrtp2 vendored — guarded by NIMRTC_USE_LIBSRTP definition.
# ----------------------------------------------------------------------------
function(add_srtp_test name source)
    add_executable(${name} ${source})
    if(WIN32)
        target_link_libraries(${name} PRIVATE ws2_32)
    endif()
    target_link_libraries(${name} PRIVATE
        nimrtc::srtp)
    target_include_directories(${name} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include"
        "${CMAKE_SOURCE_DIR}/src/plugins/include")
    if(WIN32)
        target_compile_definitions(${name} PRIVATE _WIN32_WINNT=0x0601)
    endif()
    # Mirror the private definition on the srtp target so the test sees it.
    target_compile_definitions(${name} PRIVATE NIMRTC_USE_LIBSRTP=1)
    nimrtc_apply_options(${name} LENIENT)
    # See add_e2e_test() above for the rationale on the COMMAND expression.
    add_test(NAME ${name}
        COMMAND $<TARGET_FILE:${name}>)
    set_tests_properties(${name} PROPERTIES TIMEOUT 30)
endfunction()

# Only build if libsrtp was vendored (NIMRTC_USE_LIBSRTP defined on nimrtc_srtp target).
if(TARGET nimrtc::vendor::libsrtp)
    add_srtp_test(test_srtp test_srtp.cpp)
endif()

# ----------------------------------------------------------------------------
# P2.4 DTLS handshake end-to-end test.
# Two in-process DtlsSession objects (one Client, one Server) drive a real
# wolfSSL handshake over the byte-buffer I/O pipe.  Validates the fix for
# the KEEP_PEER_CERT + WOLFSSL_VERIFY_PEER path that lets
# wolfSSL_get_peer_certificate() return a non-NULL X509 so the SPKI pin
# check at the end of the handshake can compare against the SDP-declared
# fingerprint.
# ----------------------------------------------------------------------------
function(add_dtls_handshake_test name source)
    add_executable(${name} ${source})
    if(WIN32)
        target_link_libraries(${name} PRIVATE ws2_32)
    endif()
    target_link_libraries(${name} PRIVATE nimrtc::dtls)
    target_include_directories(${name} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include")
    if(WIN32)
        target_compile_definitions(${name} PRIVATE _WIN32_WINNT=0x0601)
    endif()
    nimrtc_apply_options(${name} LENIENT)
    add_test(NAME ${name}
        COMMAND $<TARGET_FILE:${name}>)
    set_tests_properties(${name} PROPERTIES TIMEOUT 30)
    nimrtc_copy_wolfssl_certs(${name})
endfunction()
add_dtls_handshake_test(test_dtls_handshake_e2e test_dtls_handshake_e2e.cpp)

# ----------------------------------------------------------------------------
# DTLS ApplicationData (ct=23) loopback test (v0.14.x DataChannel wiring).
#
# Two in-process DtlsSession objects complete a real wolfSSL DTLS 1.2
# handshake, then exchange encrypted AppData in both directions via
# send_app_data() / take_outbound() -> feed_inbound() / take_app_data().
# Also verifies the pre-Connected kErrNotReady guard.
# ----------------------------------------------------------------------------
add_dtls_handshake_test(test_dtls_app_data_loopback test_dtls_app_data_loopback.cpp)

# ----------------------------------------------------------------------------
# ADR-013 (v0.12.0) — GMSSL TLCP DTLS 1.2 handshake round-trip test.
#
# OH-DOD-4 gate: verifies DtlsSessionGmSSL completes a full TLCP
# (GM/T 0044) handshake in-process, exports symmetric SRTP keying material,
# fires on_handshake_complete callbacks, and has zero error counts.
# Compiles ONLY when NIMRTC_ENABLE_DTLS_GMSSL=ON (default OFF).
#
# OH-DOD-5 (OHOS-aarch64 cross-compile) uses the same test binary.
# ----------------------------------------------------------------------------
if(NIMRTC_ENABLE_DTLS_GMSSL)
    function(add_dtls_gmssl_test name source)
        add_executable(${name} ${source})
        if(WIN32)
            target_link_libraries(${name} PRIVATE ws2_32)
        endif()
        target_link_libraries(${name} PRIVATE nimrtc::dtls_seam)
        nimrtc_link_gmssl(${name})
        target_include_directories(${name} PRIVATE
            "${CMAKE_SOURCE_DIR}/src/core/include"
            "${CMAKE_SOURCE_DIR}/src/modules/dtls/include")
        if(WIN32)
            target_compile_definitions(${name} PRIVATE _WIN32_WINNT=0x0601)
        endif()
        nimrtc_apply_options(${name} LENIENT)
        add_test(NAME ${name} COMMAND $<TARGET_FILE:${name}>)
        set_tests_properties(${name} PROPERTIES TIMEOUT 30)
        nimrtc_copy_wolfssl_certs(${name})
    endfunction()
    add_dtls_gmssl_test(test_dtls_gmssl_tlcp test_dtls_gmssl_tlcp.cpp)
    # ADR-081 route A: the `use_srtp` negotiation added by the
    # NimRTC-local GmSSL patch (src/third_party/gmssl/patches/).
    # Verifies that two GmSSL sessions negotiate a matching non-default
    # SRTP profile, that a mismatch FAILS the handshake (no silent
    # fallback to AES-CM), and that the default path is unchanged.
    add_dtls_gmssl_test(test_dtls_gmssl_use_srtp test_dtls_gmssl_use_srtp.cpp)
endif()

# ----------------------------------------------------------------------------
# P2.4-DTLS-regression: handshake-flight double-emission guard.
#
# Exercises a single retransmit cycle in isolation and asserts that
# take_outbound() yields at most ONE record per timer fire (the fix for
# the Case D "intermittent Chrome failure" caused by tick() + take_outbound()
# both calling pump_handshake()).  Runs for ~3.6 s (drives two retransmit
# cycles: 1 s initial timer, then 2 s after the first retransmit).
#
# Timeout bumped to 30 s — the test itself is ~4 s, leaving headroom for
# cold-start cert path resolution on Windows where NimRTC's wolfSSL
# cert fallback chain walks `certs/`, `tests/wolfssl_dtls/certs/`, etc.
# ----------------------------------------------------------------------------
add_dtls_handshake_test(test_dtls_retransmit_no_duplicate
                        test_dtls_retransmit_no_duplicate.cpp)
set_tests_properties(test_dtls_retransmit_no_duplicate
    PROPERTIES TIMEOUT 30)

# ----------------------------------------------------------------------------
# v1.1 Dtls3/D4: pump reentrancy + export/retransmit observability.
# D3: consecutive pump/tick/drain + reentrant pump inside
#     on_handshake_complete must not deadlock/crash (pumping_ guard).
# D4: export pre-handshake kErrNotReady, post-handshake kOk + non-zero
#     60B + client/server agree; retransmits monotonic observable.
# ----------------------------------------------------------------------------
add_dtls_handshake_test(test_dtls_pump_reentrancy
                        test_dtls_pump_reentrancy.cpp)
set_tests_properties(test_dtls_pump_reentrancy
    PROPERTIES TIMEOUT 30)

# ----------------------------------------------------------------------------
# Slice 6 follow-up: ARQ-UDP transport e2e tests (A/B/C/D).
#
# These four tests form a progressive stack-validation sequence:
#   A. test_dtls_over_udp_loopback
#        DTLS handshake over raw Winsock/POSIX UDP sockets (no ARQ).
#   B. test_dtls_over_arq_udp
#        DTLS handshake over ArqRawUdp (selective-repeat ARQ over UDP).
#        Proves ARQ framing does not corrupt DTLS records.
#   C. test_srtp_over_dtls_over_arq_udp
#        Same as B, plus SRTP protect/unprotect round-trip with one RTP packet.
#        Proves DTLS-SRTP key derivation + SRTP encrypt/decrypt work through ARQ.
#   D. test_rtp_srtp_arq_e2e
#        Full pipeline: 10-packet burst A→B + 5-packet burst B→A.
#        Proves bidirectional media delivery + ARQ stats + SRTP stats.
#
# All four tests are standalone (custom main(), no GoogleTest).  They use
# raw Winsock/POSIX sockets only — no ICE, no STUN, no libjuice.
# ----------------------------------------------------------------------------
function(add_arq_e2e_test name source)
    add_executable(${name} ${source})
    if(WIN32)
        target_link_libraries(${name} PRIVATE ws2_32)
    endif()
    # Link the modules the test needs.
    target_link_libraries(${name} PRIVATE
        nimrtc::dtls
        nimrtc::raw_udp
        nimrtc::core)
    # SRTP tests also need the SRTP target + NIMRTC_USE_LIBSRTP=1.
    # Add SRTP and NIMRTC_USE_LIBSRTP only when the stub impl is not forced.
    if(TARGET nimrtc::srtp)
        target_link_libraries(${name} PRIVATE nimrtc::srtp)
        target_compile_definitions(${name} PRIVATE NIMRTC_USE_LIBSRTP=1)
    endif()
    target_include_directories(${name} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include"
        "${CMAKE_SOURCE_DIR}/src/plugins/include"
        "${CMAKE_SOURCE_DIR}/src/modules/dtls/include"
        "${CMAKE_SOURCE_DIR}/src/modules/raw_udp/include"
        "${CMAKE_SOURCE_DIR}/src/modules/srtp/include")
    if(WIN32)
        target_compile_definitions(${name} PRIVATE _WIN32_WINNT=0x0601)
    endif()
    nimrtc_apply_options(${name} LENIENT)
    add_test(NAME ${name}
        COMMAND $<TARGET_FILE:${name}>)
    set_tests_properties(${name} PROPERTIES TIMEOUT 30)
    # DtlsSession uses wolfSSL certs; copy them into the test binary dir.
    nimrtc_copy_wolfssl_certs(${name})
endfunction()

add_arq_e2e_test(test_dtls_over_udp_loopback   test_dtls_over_udp_loopback.cpp)
add_arq_e2e_test(test_dtls_over_arq_udp        test_dtls_over_arq_udp.cpp)
add_arq_e2e_test(test_srtp_over_dtls_over_arq_udp
                                               test_srtp_over_dtls_over_arq_udp.cpp)
add_arq_e2e_test(test_rtp_srtp_arq_e2e        test_rtp_srtp_arq_e2e.cpp)

# Diagnostic-only: replay a captured (or synthesised) Chrome DTLS
# ClientHello against a server-side DtlsSessionWolfSSL and print the
# outbound records the server produces.  Used to triage Case D
# interop; not part of the normal ctest acceptance gate.
add_executable(test_dtls_replay_chrome_hello
    test_dtls_replay_chrome_hello.cpp)
target_include_directories(test_dtls_replay_chrome_hello PRIVATE
    "${CMAKE_SOURCE_DIR}/src/core/include"
    "${CMAKE_SOURCE_DIR}/src/plugins/include"
    "${CMAKE_SOURCE_DIR}/src/modules/dtls/include"
    "${CMAKE_SOURCE_DIR}/src/modules/raw_udp/include"
    "${CMAKE_SOURCE_DIR}/src/modules/srtp/include")
target_link_libraries(test_dtls_replay_chrome_hello PRIVATE
    nimrtc::dtls_seam)
if(WIN32)
    target_compile_definitions(test_dtls_replay_chrome_hello PRIVATE
        _WIN32_WINNT=0x0601)
endif()
nimrtc_apply_options(test_dtls_replay_chrome_hello LENIENT)
nimrtc_copy_wolfssl_certs(test_dtls_replay_chrome_hello)

# Timeout for the burst test (D): it sends 10+5=15 packets at 5ms intervals,
# plus 3s receive timeout, plus the initial DTLS handshake.
set_tests_properties(test_rtp_srtp_arq_e2e PROPERTIES TIMEOUT 60)

# ----------------------------------------------------------------------------
# Cross-module DTLS↔SRTP timing integration test.
# Two engines run on loopback, ICE+DTLS handshake; verifies that after
# DTLS Connected, the engine's maybe_install_srtp_keys() flips
# srtp_installed_ to true.
# ----------------------------------------------------------------------------
function(add_dtls_srtp_test name source)
    add_executable(${name} ${source})
    if(WIN32)
        target_link_libraries(${name} PRIVATE ws2_32)
    endif()
    target_link_libraries(${name} PRIVATE
        nimrtc::engine
        nimrtc::srtp
        nimrtc::dtls
        # PAL Slice 2 (v0.10.2) — see nimrtc_add_engine_video_test above
        # for the rationale. Linking nimrtc::engine pulls in the
        # unified kDefaultRegistrars[] table which references
        # `nimrtc::datachannel::register_default_plugins`.
        nimrtc::datachannel)
    target_include_directories(${name} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include"
        "${CMAKE_SOURCE_DIR}/src/plugins/include"
        "${CMAKE_SOURCE_DIR}/src/engine/include")
    if(WIN32)
        target_compile_definitions(${name} PRIVATE _WIN32_WINNT=0x0601)
    endif()
    target_compile_definitions(${name} PRIVATE NIMRTC_USE_LIBSRTP=1)
    nimrtc_apply_options(${name} LENIENT)
    # See add_e2e_test() for the rationale on the COMMAND expression.
    add_test(NAME ${name}
        COMMAND $<TARGET_FILE:${name}>)
    set_tests_properties(${name} PROPERTIES TIMEOUT 60)
    nimrtc_copy_wolfssl_certs(${name})
endfunction()

if(TARGET nimrtc::engine AND TARGET nimrtc::vendor::libsrtp)
    add_dtls_srtp_test(test_dtls_srtp_timing test_dtls_srtp_timing.cpp)
endif()

# ----------------------------------------------------------------------------
# BCrypt AES-128-GCM round-trip test — verifies what tag length and shape
# BCrypt actually produces/consumes so we can match the NimRTC seal/open
# paths exactly.
# ----------------------------------------------------------------------------
function(add_dtls_gcm_aead_test name source)
    add_executable(${name} ${source})
    if(WIN32)
        target_link_libraries(${name} PRIVATE ws2_32 bcrypt)
    endif()
    target_include_directories(${name} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include")
    if(WIN32)
        target_compile_definitions(${name} PRIVATE _WIN32_WINNT=0x0601)
        # Force console subsystem so ctest captures our diagnostic output.
        set_target_properties(${name} PROPERTIES WIN32_EXECUTABLE OFF)
    endif()
    nimrtc_apply_options(${name} LENIENT)
    # See add_e2e_test() above for the rationale on the COMMAND expression.
    add_test(NAME ${name}
        COMMAND $<TARGET_FILE:${name}>)
    set_tests_properties(${name} PROPERTIES TIMEOUT 30)
endfunction()
if(WIN32)
    add_dtls_gcm_aead_test(test_dtls_gcm_aead test_dtls_gcm_aead.cpp)
endif()

# In-process NimRTC seal/open round-trip test (uses identical key/salt/nonce
# to isolate AEAD correctness from key derivation).
add_dtls_gcm_aead_test(test_dtls_inproc test_dtls_inproc.cpp)
nimrtc_copy_wolfssl_certs(test_dtls_inproc)

# ----------------------------------------------------------------------------
# TLS 1.2 PRF / HMAC-SHA-256 known-answer test.
#
# Verifies nimrtc::dtls::tls12_prf against an independent Python reference
# (see build/gen_kat.py).  Now backed by wolfSSL HMAC-SHA-256
# (see src/modules/dtls/src/dtls_prf.cpp) instead of BCrypt, so the test
# runs identically on Windows / Linux / macOS — no `#ifdef _WIN32` gate.
# ----------------------------------------------------------------------------
function(add_dtls_prf_kat_test name source)
    add_executable(${name} ${source})
    if(WIN32)
        target_link_libraries(${name} PRIVATE ws2_32)
    endif()
    target_link_libraries(${name} PRIVATE
        nimrtc::dtls)
    target_include_directories(${name} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include"
        "${CMAKE_SOURCE_DIR}/src/plugins/include"
        "${CMAKE_SOURCE_DIR}/src/modules/dtls/include")
    if(WIN32)
        target_compile_definitions(${name} PRIVATE _WIN32_WINNT=0x0601)
    endif()
    nimrtc_apply_options(${name} LENIENT)
    # See add_e2e_test() above for the rationale on the COMMAND expression.
    add_test(NAME ${name}
        COMMAND $<TARGET_FILE:${name}>)
    set_tests_properties(${name} PROPERTIES TIMEOUT 30)
endfunction()
add_dtls_prf_kat_test(test_dtls_prf_kat test_dtls_prf_kat.cpp)

# ----------------------------------------------------------------------------
# X25519 (RFC 7748) ECDH agreement test — drives BCrypt X25519 directly to
# verify NimRTC's ECDH branch in derive_pre_master_secret.  This is the
# regression test for Step A of the Chrome x25519 negotiation roadmap.
# Only depends on the system BCrypt (no DTLS lib needed).
# ----------------------------------------------------------------------------
function(add_dtls_x25519_test name source)
    add_executable(${name} ${source})
    if(WIN32)
        target_link_libraries(${name} PRIVATE ws2_32 bcrypt)
    endif()
    target_include_directories(${name} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include")
    target_include_directories(${name} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include")
    if(WIN32)
        target_compile_definitions(${name} PRIVATE _WIN32_WINNT=0x0601)
    endif()
    nimrtc_apply_options(${name} LENIENT)
    # See add_e2e_test() above for the rationale on the COMMAND expression.
    add_test(NAME ${name}
        COMMAND $<TARGET_FILE:${name}>)
    set_tests_properties(${name} PROPERTIES TIMEOUT 30)
endfunction()
if(WIN32)
    add_dtls_x25519_test(test_dtls_x25519 test_dtls_x25519.cpp)
endif()

# ----------------------------------------------------------------------------
# GoogleTest-based tests for cross-module integration.
# These use GTest for richer assertions; link all modules they exercise.
# ----------------------------------------------------------------------------
function(nimrtc_add_engine_test name source)
    add_executable(${name} ${source})
    if(WIN32)
        target_link_libraries(${name} PRIVATE ws2_32)
    elseif(APPLE)
        # macOS clang has built-in atomics in libc++.
        # Do not link -latomic - it does not exist on macOS.
        target_link_libraries(${name} PRIVATE c++ pthread)
    else()
        # GCC on Linux/libstdc++ requires explicit -latomic for 64-bit
        # std::atomic operations on 32-bit platforms or for non-trivial
        # atomics (e.g. PcmFrameMetadata).  Safe to add unconditionally.
        target_link_libraries(${name} PRIVATE atomic)
    endif()
    target_link_libraries(${name} PRIVATE
        nimrtc::engine
        # R2.5: link every concrete module that has a register_default_plugins()
        # so the engine's open() → register_all_default_plugins() chain resolves.
        nimrtc::ice
        nimrtc::rtp
        nimrtc::sdp
        nimrtc::jb
        nimrtc::audio3a
        # Slice 8 (v0.10.2): the four new typed registry hooks
        # (DTLS / SCTP / raw_udp / transport-stack) require these
        # modules' register_default_plugins() symbols to be linked.
        # Without them, the PAL Slice 2 kDefaultRegistrars[] table
        # would have unresolved symbols and the unified entry point
        # would fail at link time.
        nimrtc::dtls_seam
        nimrtc::sctp
        nimrtc::raw_udp
        nimrtc::transport
        # TPAL-5 (v0.11.0): DataChannel plugin seam — links the
        # datachannel module's `register_default_plugins()` symbol
        # referenced by the PAL Slice 2 kDefaultRegistrars[] table.
        # P1: the symbol is a no-op stub; P2: Subagent A wires it to
        # register `SctpDataChannelFactory`.  Linking here keeps the
        # Slice 2 table additive — no future PR is required for tests.
        nimrtc::datachannel
        # v1.2.0 M1 (F2): the network-feedback collector module — its
        # register_default_plugins() symbol is referenced by the PAL
        # Slice 2 kDefaultRegistrars[] table, so the engine's
        # open() → register_all_default_plugins() chain resolves.
        nimrtc::net_feedback
        # v0.14.0 alpha.2 (ADR-014): the WebTransport / QUIC seam. The
        # engine test exercises the typed `register_web_transport()` /
        # `get_web_transport()` registry slots and the auto-registered
        # "msquic" factory, so it needs the seam's headers.  Linking it
        # here propagates the module's PUBLIC include path -- the core
        # layer no longer exports the optional-module include paths
        # (P1 hardening, 2026-11-09).
        nimrtc::web_transport
        # v1.2.0 (session capability plan N1 / T1): the session-model
        # module — its register_default_plugins() symbol populates the
        # registry's session slot, so the engine's
        # open() → register_all_default_plugins() chain resolves.
        nimrtc::session
        GTest::gtest_main)
    target_include_directories(${name} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include"
        "${CMAKE_SOURCE_DIR}/src/plugins/include"
        "${CMAKE_SOURCE_DIR}/src/engine/include")
    if(WIN32)
        target_compile_definitions(${name} PRIVATE _WIN32_WINNT=0x0601)
    endif()
    set_target_properties(${name} PROPERTIES
        VS_LINK_LIBRARY_DEPENDENCIES TRUE)
    nimrtc_apply_options(${name} LENIENT)
    # See add_e2e_test() for the rationale on the COMMAND expression.
    add_test(NAME ${name}
        COMMAND $<TARGET_FILE:${name}>)
    # Engine tests that wait on a real handshake can take up to
    # ~60 s on slow CI runners (two 30 s wait_for_established calls +
    # handshake jitter).  The default gtest TIMEOUT of 30 s is too tight
    # and causes spurious "Test #... (Timeout)" failures on GitHub-hosted
    # Windows runners; bump to 90 s to leave headroom without making
    # real failures take too long to surface.
    set_tests_properties(${name} PROPERTIES TIMEOUT 90)
    if(COMMAND gtest_discover_tests)
        # The macro links nimrtc::web_transport (via the unified
        # kDefaultRegistrars[] table), and web_transport links the msquic
        # SHARED library — so every engine-test executable imports
        # msquic.dll and must have it co-located before it can run.  A
        # build-time discovery probe would run *before* the POST_BUILD
        # msquic copy below lands, so discovery defers to ctest-time
        # (PRE_TEST): in a fresh build tree the exe is DLL-less until the
        # copy completes, and the probe would fail with STATUS_DLL_NOT_FOUND
        # (0xc0000135).  See cmake/NimRTCTest.cmake for the rationale.
        nimrtc_gtest_discover_tests(${name}
            PROPERTIES TIMEOUT 90
            DISCOVERY_TIMEOUT 60
            DISCOVERY_MODE PRE_TEST)
    endif()
    # Linking nimrtc::engine pulls in nimrtc::dtls (via the unified
    # kDefaultRegistrars[] table), and the wolfSSL backend resolves its
    # certificate from disk at DTLS-session setup time.  Seed the certs
    # into the test output directories so any test that opens a real DTLS
    # session finds them.  See cmake/NimRTCTest.cmake for the rationale.
    nimrtc_copy_wolfssl_certs(${name})
    # Stage msquic.dll next to the binary (see the discovery comment
    # above): the POST_BUILD copy must precede the ctest-time discovery.
    nimrtc_copy_msquic_dll(${name})
endfunction()

# ----------------------------------------------------------------------------
# Plugin-layer test (header-only; only needs nimrtc::plugins + GTest).
# Verifies the new video plugin interfaces (IVideoSource / IVideoSink /
# IVideoReceiver / IVideoSender) compile and round-trip through the
# extended PluginRegistry.
# ----------------------------------------------------------------------------
function(nimrtc_add_plugin_test name source)
    add_executable(${name} ${source})
    if(WIN32)
        target_link_libraries(${name} PRIVATE ws2_32)
    endif()
    target_link_libraries(${name} PRIVATE
        nimrtc::plugins
        GTest::gtest_main)
    target_include_directories(${name} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include"
        "${CMAKE_SOURCE_DIR}/src/plugins/include")
    if(WIN32)
        target_compile_definitions(${name} PRIVATE _WIN32_WINNT=0x0601)
    endif()
    nimrtc_apply_options(${name} LENIENT)
    # See add_e2e_test() for the rationale on the COMMAND expression.
    add_test(NAME ${name}
        COMMAND $<TARGET_FILE:${name}>)
    set_tests_properties(${name} PROPERTIES TIMEOUT 30)
    if(COMMAND gtest_discover_tests)
        nimrtc_gtest_discover_tests(${name}
            PROPERTIES TIMEOUT 30
            DISCOVERY_TIMEOUT 60)
    endif()
endfunction()

# R2-Batch2 validation: video plugin interfaces compile + register.
nimrtc_add_plugin_test(test_video_plugin_interfaces test_video_plugin_interfaces.cpp)

# ----------------------------------------------------------------------------
# v1.1 Q3 — closed video feedback loop.
#
# Spans three modules:
#   - nimrtc::video_pipeline       : receiver loss detection + sender cache
#   - nimrtc::video_rtcp_feedback : NACK / PLI wire format
#
# The test drives: packet loss -> receiver feedback -> RTCP NACK ->
# sender retransmission -> re-delivery, and the PLI -> key-frame path.
# ----------------------------------------------------------------------------
function(nimrtc_add_video_feedback_test name source)
    add_executable(${name} ${source})
    if(WIN32)
        target_link_libraries(${name} PRIVATE ws2_32)
    endif()
    target_link_libraries(${name} PRIVATE
        nimrtc::video_pipeline
        nimrtc::video_rtcp_feedback
        nimrtc::video_frame
        nimrtc::video_jb
        nimrtc::rtp
        nimrtc::core
        GTest::gtest_main)
    target_include_directories(${name} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include"
        "${CMAKE_SOURCE_DIR}/src/plugins/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_pipeline/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_rtcp_feedback/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_frame/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_jb/include"
        "${CMAKE_SOURCE_DIR}/src/modules/rtp/include")
    if(WIN32)
        target_compile_definitions(${name} PRIVATE _WIN32_WINNT=0x0601)
    endif()
    nimrtc_apply_options(${name} LENIENT)
    add_test(NAME ${name}
        COMMAND $<TARGET_FILE:${name}>)
    set_tests_properties(${name} PROPERTIES TIMEOUT 30)
    if(COMMAND gtest_discover_tests)
        nimrtc_gtest_discover_tests(${name}
            PROPERTIES TIMEOUT 30
            DISCOVERY_TIMEOUT 60)
    endif()
endfunction()

if(NIMRTC_MODULE_VIDEO_PIPELINE AND NIMRTC_MODULE_VIDEO_RTCP_FEEDBACK)
nimrtc_add_video_feedback_test(test_video_feedback_loop
                                test_video_feedback_loop.cpp)
endif()

# R2-Batch2 validation: video module plugin adapters wire concrete impls
# through core::PluginRegistry (memory source / headless+pinned sinks /
# reference receiver+sender).
function(nimrtc_add_video_plugin_adapter_test name source)
    add_executable(${name} ${source})
    if(WIN32)
        target_link_libraries(${name} PRIVATE ws2_32)
    endif()
    target_link_libraries(${name} PRIVATE
        nimrtc::video_source
        nimrtc::video_sink
        nimrtc::video_pipeline
        nimrtc::plugins
        nimrtc::core
        GTest::gtest_main)
    target_include_directories(${name} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include"
        "${CMAKE_SOURCE_DIR}/src/plugins/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_source/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_sink/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_pipeline/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_frame/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_jb/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_payload/include"
        "${CMAKE_SOURCE_DIR}/src/modules/rtp/include")
    if(WIN32)
        target_compile_definitions(${name} PRIVATE _WIN32_WINNT=0x0601)
    endif()
    nimrtc_apply_options(${name} LENIENT)
    # See add_e2e_test() for the rationale on the COMMAND expression.
    add_test(NAME ${name}
        COMMAND $<TARGET_FILE:${name}>)
    set_tests_properties(${name} PROPERTIES TIMEOUT 30)
    if(COMMAND gtest_discover_tests)
        nimrtc_gtest_discover_tests(${name}
            PROPERTIES TIMEOUT 30
            DISCOVERY_TIMEOUT 60)
    endif()
endfunction()

if(NIMRTC_MODULE_VIDEO_SOURCE AND NIMRTC_MODULE_VIDEO_SINK AND NIMRTC_MODULE_VIDEO_PIPELINE)
nimrtc_add_video_plugin_adapter_test(test_video_plugin_adapters
                                      test_video_plugin_adapters.cpp)
endif()

# R3-Batch validation: engine resolves + exposes video plugins.
function(nimrtc_add_engine_video_test name source)
    add_executable(${name} ${source})
    if(WIN32)
        target_link_libraries(${name} PRIVATE ws2_32)
    endif()
    target_link_libraries(${name} PRIVATE
        nimrtc::engine
        nimrtc::core
        nimrtc::plugins
        nimrtc::video_source
        nimrtc::video_sink
        nimrtc::video_pipeline
        # PAL Slice 2 / TPAL-5 (v0.11.0): `pal_default_registrars.cpp` holds
        # a reference to `&nimrtc::datachannel::register_default_plugins`,
        # so the test must link nimrtc::datachannel.lib for the symbol to
        # resolve. The same fix applies to every `nimrtc_add_*_test()`
        # function below that links nimrtc::engine (Slice 2 unified table).
        nimrtc::datachannel
        GTest::gtest_main)
    target_include_directories(${name} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include"
        "${CMAKE_SOURCE_DIR}/src/plugins/include"
        "${CMAKE_SOURCE_DIR}/src/engine/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_source/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_sink/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_pipeline/include")
    if(WIN32)
        target_compile_definitions(${name} PRIVATE _WIN32_WINNT=0x0601)
    endif()
    nimrtc_apply_options(${name} LENIENT)
    # See add_e2e_test() for the rationale on the COMMAND expression.
    add_test(NAME ${name}
        COMMAND $<TARGET_FILE:${name}>)
    set_tests_properties(${name} PROPERTIES TIMEOUT 30)
    if(COMMAND gtest_discover_tests)
        # The optional third argument selects the gtest discovery mode.
        # "PRE_TEST" defers the .exe invocation (needed to enumerate the
        # GTest cases) to ctest-time, so it runs *after* a POST_BUILD
        # DLL copy.  Without it the discovery probe fails with
        # STATUS_DLL_NOT_FOUND (0xc0000135) on Windows when the test
        # links a module with a runtime DLL (msquic).
        if(ARGC GREATER 2 AND NOT "${ARGV2}" STREQUAL "")
            nimrtc_gtest_discover_tests(${name}
                PROPERTIES TIMEOUT 30
                DISCOVERY_TIMEOUT 60
                DISCOVERY_MODE ${ARGV2})
        else()
            nimrtc_gtest_discover_tests(${name}
                PROPERTIES TIMEOUT 30
                DISCOVERY_TIMEOUT 60)
        endif()
    endif()
    # Links nimrtc::engine → nimrtc::dtls; the wolfSSL backend resolves
    # its certificate from disk at DTLS-session setup time.
    nimrtc_copy_wolfssl_certs(${name})
endfunction()

# (Function above is referenced only inside the video-source-gated block below;
# defined unconditionally because CMake does not allow function/endfunction
# inside an if()/endif() block per CMP0017.)

if(NIMRTC_MODULE_VIDEO_SOURCE AND NIMRTC_MODULE_VIDEO_SINK AND NIMRTC_MODULE_VIDEO_PIPELINE)
nimrtc_add_engine_video_test(test_engine_video_plugins
                              test_engine_video_plugins.cpp)
endif()

# ----------------------------------------------------------------------------
# Remote-desktop plan A10 / A11 — the capture -> engine pump.
#
# The test drives `tick()` and never `send_video()`, and asserts that the
# encoder was only ever touched from the engine's tick thread.  It needs
# the capture module linked, because the engine's pump reaches the
# capture device through the module's shared adapter (Layout Invariant 4
# keeps the *public* engine header free of concrete module headers, but
# the pump itself is a real dependency).
# ----------------------------------------------------------------------------
if(NIMRTC_MODULE_VIDEO_CAPTURE AND NIMRTC_MODULE_VIDEO_SOURCE
   AND NIMRTC_MODULE_VIDEO_SINK AND NIMRTC_MODULE_VIDEO_PIPELINE)
nimrtc_add_engine_video_test(test_engine_capture_pump
                              test_engine_capture_pump.cpp
                              PRE_TEST)
target_link_libraries(test_engine_capture_pump PRIVATE nimrtc::video_capture)
# The engine links the WebTransport / QUIC seam, so the test binary needs
# msquic.dll next to it on Windows.  The POST_BUILD copy below runs after
# the link, and PRE_TEST discovery (passed above) defers the gtest case
# enumeration to ctest-time — after that copy.
nimrtc_copy_msquic_dll(test_engine_capture_pump)
endif()

# ----------------------------------------------------------------------------
# v1.1 Q3 — engine-level RTCP feedback loop.
#
# The module-level loop lives in `test_video_feedback_loop.cpp` and the
# plugin adapters in `test_video_plugin_adapters.cpp`.  This target covers
# the *engine* half: the receiver's loss report -> engine -> RTCP bytes ->
# ICE, and the peer's NACK / PLI -> engine -> sender / encoder.
#
# The engine is driven through a fake ICE transport registered under the id
# "fake-ice" (see the test source), so no real networking is involved.
# ----------------------------------------------------------------------------
function(nimrtc_add_engine_video_feedback_test name source)
    add_executable(${name} ${source})
    if(WIN32)
        target_link_libraries(${name} PRIVATE ws2_32)
    endif()
    target_link_libraries(${name} PRIVATE
        nimrtc::engine
        nimrtc::core
        nimrtc::plugins
        # The DTLS seam: the video send path refuses to emit a packet
        # until the DTLS session reaches `Connected`, so a test that
        # drives the *outbound* half has to inject a DTLS session that
        # reports the handshake as complete.
        nimrtc::dtls_seam
        nimrtc::video_source
        nimrtc::video_sink
        nimrtc::video_pipeline
        # PAL Slice 2 (v0.10.2): the unified registrar table references
        # `nimrtc::datachannel::register_default_plugins`, so the symbol
        # must resolve here too (same rationale as the function above).
        nimrtc::datachannel
        GTest::gtest_main)
    target_include_directories(${name} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include"
        "${CMAKE_SOURCE_DIR}/src/plugins/include"
        "${CMAKE_SOURCE_DIR}/src/engine/include"
        "${CMAKE_SOURCE_DIR}/src/modules/dtls/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_source/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_sink/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_pipeline/include")
    if(WIN32)
        target_compile_definitions(${name} PRIVATE _WIN32_WINNT=0x0601)
    endif()
    nimrtc_apply_options(${name} LENIENT)
    add_test(NAME ${name}
        COMMAND $<TARGET_FILE:${name}>)
    set_tests_properties(${name} PROPERTIES TIMEOUT 30)
    if(COMMAND gtest_discover_tests)
        nimrtc_gtest_discover_tests(${name}
            PROPERTIES TIMEOUT 30
            DISCOVERY_TIMEOUT 60)
    endif()
    # Links nimrtc::engine → nimrtc::dtls; the wolfSSL backend resolves
    # its certificate from disk at DTLS-session setup time.
    nimrtc_copy_wolfssl_certs(${name})
endfunction()

if(NIMRTC_MODULE_VIDEO_SOURCE AND NIMRTC_MODULE_VIDEO_SINK AND NIMRTC_MODULE_VIDEO_PIPELINE)
nimrtc_add_engine_video_feedback_test(test_engine_video_feedback
                                       test_engine_video_feedback.cpp)
endif()

# ----------------------------------------------------------------------------
# The video path's DTLS gate.
#
# The audio path has always refused to send media before the DTLS handshake
# completed; the video path did not, so the first frames of every session
# went out in plaintext and corrupted the peer's sequence space.  This
# target covers the gate itself — and, just as importantly, the case where
# the gate must *not* apply (a stack with no DTLS at all, whose media is
# plaintext by design).
#
# The test needs the DTLS seam (it drives a fake `IDtlsSession`), so it
# links `nimrtc::dtls_seam` on top of the video feedback test's set.
# ----------------------------------------------------------------------------
if(NIMRTC_MODULE_VIDEO_SOURCE AND NIMRTC_MODULE_VIDEO_SINK AND NIMRTC_MODULE_VIDEO_PIPELINE)
add_executable(test_engine_video_dtls_gate test_engine_video_dtls_gate.cpp)
if(WIN32)
    target_link_libraries(test_engine_video_dtls_gate PRIVATE ws2_32)
endif()
target_link_libraries(test_engine_video_dtls_gate PRIVATE
    nimrtc::engine
    nimrtc::core
    nimrtc::plugins
    nimrtc::dtls_seam
    nimrtc::transport
    nimrtc::video_source
    nimrtc::video_sink
    nimrtc::video_pipeline
    # PAL Slice 2 (v0.10.2): the unified registrar table references
    # `nimrtc::datachannel::register_default_plugins`, so the symbol
    # must resolve here too.
    nimrtc::datachannel
    GTest::gtest_main)
target_include_directories(test_engine_video_dtls_gate PRIVATE
    "${CMAKE_SOURCE_DIR}/src/core/include"
    "${CMAKE_SOURCE_DIR}/src/plugins/include"
    "${CMAKE_SOURCE_DIR}/src/engine/include"
    "${CMAKE_SOURCE_DIR}/src/modules/transport/include"
    "${CMAKE_SOURCE_DIR}/src/modules/sctp/include"
    "${CMAKE_SOURCE_DIR}/src/modules/video_source/include"
    "${CMAKE_SOURCE_DIR}/src/modules/video_sink/include"
    "${CMAKE_SOURCE_DIR}/src/modules/video_pipeline/include")
if(WIN32)
    target_compile_definitions(test_engine_video_dtls_gate PRIVATE _WIN32_WINNT=0x0601)
endif()
nimrtc_apply_options(test_engine_video_dtls_gate LENIENT)
add_test(NAME test_engine_video_dtls_gate
    COMMAND $<TARGET_FILE:test_engine_video_dtls_gate>)
set_tests_properties(test_engine_video_dtls_gate PROPERTIES TIMEOUT 30)
if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_engine_video_dtls_gate
        PROPERTIES TIMEOUT 30
        DISCOVERY_TIMEOUT 60)
endif()
nimrtc_copy_wolfssl_certs(test_engine_video_dtls_gate)
endif()

# ----------------------------------------------------------------------------
# v1.3 Q3 — engine-level RFC 4588 (RTX) retransmission stream.
#
# The `rtx` module's tests cover the *format* (the two-octet OSN header,
# the `apt=` parameter); the video pipeline's tests cover the *mechanism*
# (the sender frames a retransmission, the receiver unwraps it).  This
# target covers the two halves only the engine can do: the **negotiation**
# (the `a=rtpmap:` / `a=fmtp:` / `a=ssrc-group:FID` lines) and the
# **wire** (a NACK answered on the RTX payload type, an inbound
# retransmission unwrapped rather than decoded).
# ----------------------------------------------------------------------------
if(NIMRTC_MODULE_VIDEO_SOURCE AND NIMRTC_MODULE_VIDEO_SINK AND NIMRTC_MODULE_VIDEO_PIPELINE)
nimrtc_add_engine_video_feedback_test(test_engine_video_rtx
                                       test_engine_video_rtx.cpp)
endif()

# ----------------------------------------------------------------------------
# Phase 4.2 / D2 — the engine → `video_stats` module wiring.
#
# The module owns the per-stream video quality counters (freeze detection,
# QP accumulation, bitrate EMA, drop attribution).  This target covers the
# *engine* half: the inbound path (received → decoded → rendered), the
# outbound path (the encoder's output, where the QP lands) and the drop
# attribution (a PLI from the peer is a dependency loss on OUR transmit
# stream, not on the inbound one).
#
# The module itself is optional (`NIMRTC_MODULE_VIDEO_STATS`); the engine
# compiles without it and simply reports zero quality counters, so the
# test is gated on the same option.
# ----------------------------------------------------------------------------
function(nimrtc_add_engine_video_stats_test name source)
    add_executable(${name} ${source})
    if(WIN32)
        target_link_libraries(${name} PRIVATE ws2_32)
    endif()
    target_link_libraries(${name} PRIVATE
        nimrtc::engine
        nimrtc::core
        nimrtc::plugins
        nimrtc::video_source
        nimrtc::video_sink
        nimrtc::video_pipeline
        nimrtc::h264
        # PAL Slice 2 (v0.10.2): the unified registrar table references
        # `nimrtc::datachannel::register_default_plugins`, so the symbol
        # must resolve here too (same rationale as the function above).
        nimrtc::datachannel
        GTest::gtest_main)
    target_include_directories(${name} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include"
        "${CMAKE_SOURCE_DIR}/src/plugins/include"
        "${CMAKE_SOURCE_DIR}/src/engine/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_source/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_sink/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_pipeline/include"
        "${CMAKE_SOURCE_DIR}/src/modules/h264/include")
    if(WIN32)
        target_compile_definitions(${name} PRIVATE _WIN32_WINNT=0x0601)
    endif()
    nimrtc_apply_options(${name} LENIENT)
    add_test(NAME ${name}
        COMMAND $<TARGET_FILE:${name}>)
    set_tests_properties(${name} PROPERTIES TIMEOUT 30)
    if(COMMAND gtest_discover_tests)
        nimrtc_gtest_discover_tests(${name}
            PROPERTIES TIMEOUT 30
            DISCOVERY_TIMEOUT 10)
    endif()
    nimrtc_copy_wolfssl_certs(${name})
endfunction()

if(NIMRTC_MODULE_VIDEO_SOURCE AND NIMRTC_MODULE_VIDEO_SINK AND
   NIMRTC_MODULE_VIDEO_PIPELINE AND NIMRTC_MODULE_VIDEO_STATS)
nimrtc_add_engine_video_stats_test(test_engine_video_stats
                                    test_engine_video_stats.cpp)
endif()

# ----------------------------------------------------------------------------
# v1.2 Track S / S7 — the remote-desktop (capture / encode / decode)
# statistics breakdown.
#
# The test drives the *pump* (a fake capture device on its own thread)
# for the outbound half and `feed_media_inbound()` for the receive half,
# so it needs the capture module and a codec, like the pump test.  The
# pump test's registration block above documents why the msquic copy is
# needed (the engine links the WebTransport seam).
# ----------------------------------------------------------------------------
if(NIMRTC_MODULE_VIDEO_CAPTURE AND NIMRTC_MODULE_VIDEO_SOURCE
   AND NIMRTC_MODULE_VIDEO_SINK AND NIMRTC_MODULE_VIDEO_PIPELINE
   AND NIMRTC_MODULE_VIDEO_STATS)
nimrtc_add_engine_video_stats_test(test_engine_remote_desktop_stats
                                    test_engine_remote_desktop_stats.cpp)
target_link_libraries(test_engine_remote_desktop_stats PRIVATE
    nimrtc::video_capture
    nimrtc::h264)
# The cadence rule (S7) lives in the engine's internal state header.
# The test includes it directly so the counting rule can be pinned
# deterministically; the engine's implementation directory is the
# include root for it (`src/engine/src`).
target_include_directories(test_engine_remote_desktop_stats PRIVATE
    "${CMAKE_SOURCE_DIR}/src/engine/src")
nimrtc_copy_msquic_dll(test_engine_remote_desktop_stats)
endif()

# R3-Batch validation: video codec pipeline — encode/decode round-trip.
function(nimrtc_add_engine_codec_test name source)
    add_executable(${name} ${source})
    if(WIN32)
        target_link_libraries(${name} PRIVATE ws2_32)
    endif()
    target_link_libraries(${name} PRIVATE
        nimrtc::engine
        nimrtc::core
        nimrtc::plugins
        nimrtc::video_source
        nimrtc::video_sink
        nimrtc::video_pipeline
        nimrtc::h264
        # PAL Slice 2 (v0.10.2) — see nimrtc_add_engine_video_test above for
        # the rationale. The unified kDefaultRegistrars[] table references
        # every module's `register_default_plugins()` symbol, so any test
        # linking `nimrtc::engine` must also link every module whose
        # registrar is in the table — datachannel is one of those.
        nimrtc::datachannel
        GTest::gtest_main)
    target_include_directories(${name} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include"
        "${CMAKE_SOURCE_DIR}/src/plugins/include"
        "${CMAKE_SOURCE_DIR}/src/engine/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_source/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_sink/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_pipeline/include"
        "${CMAKE_SOURCE_DIR}/src/modules/h264/include")
    if(WIN32)
        target_compile_definitions(${name} PRIVATE _WIN32_WINNT=0x0601)
    endif()
    nimrtc_apply_options(${name} LENIENT)
    # See add_e2e_test() for the rationale on the COMMAND expression.
    add_test(NAME ${name}
        COMMAND $<TARGET_FILE:${name}>)
    set_tests_properties(${name} PROPERTIES TIMEOUT 30)
    if(COMMAND gtest_discover_tests)
        nimrtc_gtest_discover_tests(${name}
            PROPERTIES TIMEOUT 30
            DISCOVERY_TIMEOUT 60)
    endif()
    # test_engine_video_codec links nimrtc::engine → nimrtc::dtls and needs certs.
    nimrtc_copy_wolfssl_certs(${name})
endfunction()

# R3-Batch validation: HW plugin seam + capability flags.
# NOTE: function/endfunction MUST live at file scope (CMP0017). Define it
# unconditionally here; the call site below gates with the same if() guard.
function(nimrtc_add_hw_seam_test name source)
    add_executable(${name} ${source})
    target_link_libraries(${name} PRIVATE
        nimrtc::core
        nimrtc::plugins
        nimrtc::ice
        nimrtc::sdp
        nimrtc::jb
        nimrtc::audio3a
        nimrtc::video_source
        nimrtc::video_sink
        nimrtc::video_pipeline
        GTest::gtest_main)
    target_include_directories(${name} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include"
        "${CMAKE_SOURCE_DIR}/src/plugins/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_source/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_sink/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_pipeline/include")
    if(WIN32)
        target_compile_definitions(${name} PRIVATE _WIN32_WINNT=0x0601)
    endif()
    nimrtc_apply_options(${name} LENIENT)
    # See add_e2e_test() for the rationale on the COMMAND expression.
    add_test(NAME ${name}
        COMMAND $<TARGET_FILE:${name}>)
    set_tests_properties(${name} PROPERTIES TIMEOUT 30)
    if(COMMAND gtest_discover_tests)
        nimrtc_gtest_discover_tests(${name}
            PROPERTIES TIMEOUT 30
            DISCOVERY_TIMEOUT 60)
    endif()
endfunction()

if(NIMRTC_MODULE_VIDEO_SOURCE AND NIMRTC_MODULE_VIDEO_SINK AND NIMRTC_MODULE_VIDEO_PIPELINE)
nimrtc_add_hw_seam_test(test_hw_plugin_seam test_hw_plugin_seam.cpp)
endif()

if(NIMRTC_MODULE_VIDEO_SOURCE AND NIMRTC_MODULE_VIDEO_SINK AND NIMRTC_MODULE_VIDEO_PIPELINE
   AND NIMRTC_MODULE_H264)
nimrtc_add_engine_codec_test(test_engine_video_codec
                              test_engine_video_codec.cpp)
endif()

# B6 (remediation plan §2.4) — the video codec family contract.
# `IVideoCodec::kind()` is authoritative; the plugin id is only a
# lookup hint.  The test needs the video pipeline (receiver / sender
# "reference") and the H.264 module (the default codec), so it reuses
# `nimrtc_add_engine_codec_test`'s link set.
if(NIMRTC_MODULE_VIDEO_SOURCE AND NIMRTC_MODULE_VIDEO_SINK AND NIMRTC_MODULE_VIDEO_PIPELINE
   AND NIMRTC_MODULE_H264)
  nimrtc_add_engine_codec_test(test_engine_video_codec_family
                              test_engine_video_codec_family.cpp)
endif()

# ----------------------------------------------------------------------------
# Remote-desktop plan B1 — the encoder / decoder split seam.
#
# `IVideoEncoder` / `IVideoDecoder` are the split halves; the deprecated
# combined `IVideoCodec` stays as a compatibility shim for one MINOR cycle
# (ADR-015 Decision 3).  The test proves three things:
#
#   1. an encoder-only implementation is an `IVideoEncoder` and needs no
#      decoder at all,
#   2. the deprecated combined interface still *compiles* and still
#      satisfies both halves,
#   3. the engine rejects a geometry the codec's capability set does not
#      cover **at open()**, with a distinct error code — not at the first
#      frame.
#
# The link set is `nimrtc_add_engine_codec_test`'s: the fake codecs register
# under ids no module claims, so they cannot collide with a real backend.
# ----------------------------------------------------------------------------
if(NIMRTC_MODULE_VIDEO_SOURCE AND NIMRTC_MODULE_VIDEO_SINK AND NIMRTC_MODULE_VIDEO_PIPELINE
   AND NIMRTC_MODULE_H264)
  nimrtc_add_engine_codec_test(test_engine_video_codec_split
                              test_engine_video_codec_split.cpp)
endif()

# ----------------------------------------------------------------------------
# Remote-desktop plan H1 / H2 / H4 — the multi-stream video plane.
#
# The engine's single-video-slot model becomes a *stream set* keyed by a
# stable stream id: every extra stream owns its own encoder / sender /
# receiver / sink, and the statistics snapshot carries one entry per active
# stream.  The default stream keeps the legacy single-stream path, so the
# existing call sites keep working unchanged.
#
# The link set is `nimrtc_add_engine_codec_test`'s plus the H.265 module
# (optional — when it is present the test exercises two *different* codec
# families in one session, the plan's H2 example).
# ----------------------------------------------------------------------------
if(NIMRTC_MODULE_VIDEO_SOURCE AND NIMRTC_MODULE_VIDEO_SINK AND NIMRTC_MODULE_VIDEO_PIPELINE
   AND NIMRTC_MODULE_H264)
  nimrtc_add_engine_codec_test(test_engine_multi_stream
                              test_engine_multi_stream.cpp)
  if(TARGET nimrtc::h265)
    target_link_libraries(test_engine_multi_stream PRIVATE nimrtc::h265)
  endif()
endif()

# ----------------------------------------------------------------------------
# Remote-desktop plan D1 / D4 — the engine half of the video rate control.
#
# D1 — the engine resolves the rate controller through the registry's
#      video-bitrate-controller slot (never by naming a concrete module),
#      and the controller's name is *configuration*.
# D4 — "video bitrate reaches the encoder": under a synthetic bandwidth
#      collapse the *encoder's* configured bitrate moves, not only the
#      pacer rate.
#
# The link set adds the rate-controller module (its registrar is referenced
# by the PAL Slice 2 default-registrar table).
# ----------------------------------------------------------------------------
function(nimrtc_add_engine_video_bitrate_control_test name source)
    add_executable(${name} ${source})
    if(WIN32)
        target_link_libraries(${name} PRIVATE ws2_32)
    endif()
    target_link_libraries(${name} PRIVATE
        nimrtc::engine
        nimrtc::core
        nimrtc::plugins
        nimrtc::video_source
        nimrtc::video_sink
        nimrtc::video_pipeline
        nimrtc::h264
        nimrtc::video_bitrate_control
        nimrtc::datachannel
        GTest::gtest_main)
    target_include_directories(${name} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include"
        "${CMAKE_SOURCE_DIR}/src/plugins/include"
        "${CMAKE_SOURCE_DIR}/src/engine/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_source/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_sink/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_pipeline/include"
        "${CMAKE_SOURCE_DIR}/src/modules/h264/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_bitrate_control/include")
    if(WIN32)
        target_compile_definitions(${name} PRIVATE _WIN32_WINNT=0x0601)
    endif()
    nimrtc_apply_options(${name} LENIENT)
    add_test(NAME ${name}
        COMMAND $<TARGET_FILE:${name}>)
    set_tests_properties(${name} PROPERTIES TIMEOUT 60)
    if(COMMAND gtest_discover_tests)
        nimrtc_gtest_discover_tests(${name}
            PROPERTIES TIMEOUT 60
            DISCOVERY_TIMEOUT 10)
    endif()
    nimrtc_copy_wolfssl_certs(${name})
endfunction()

if(NIMRTC_MODULE_VIDEO_SOURCE AND NIMRTC_MODULE_VIDEO_SINK AND NIMRTC_MODULE_VIDEO_PIPELINE
   AND NIMRTC_MODULE_H264 AND NIMRTC_MODULE_VIDEO_BITRATE_CONTROL)
  nimrtc_add_engine_video_bitrate_control_test(test_engine_video_bitrate_control
                                             test_engine_video_bitrate_control.cpp)
endif()

# ----------------------------------------------------------------------------
# v1.2 plan Track E / E6 — the rate-control seams are *called*.
#
# The built-in controller's policy is covered by the module's own tests, and
# the *rule* the engine measures the outbound rate with is covered by
# `tests/test_engine_rate_window.cpp` (which includes the engine's private
# `engine_rate_window.hpp`).
#
# What is left is the wiring itself: does the engine actually hand the
# controller what the encoder is putting on the wire
# (`on_measured_bitrate()`), and does an inbound PLI / FIR reach
# `on_keyframe_requested()`?  Until this work the answer was "no" for both,
# so the controller's multiplicative decrease and its key-frame remedy were
# unreachable in production.
# ----------------------------------------------------------------------------
if(NIMRTC_MODULE_VIDEO_SOURCE AND NIMRTC_MODULE_VIDEO_SINK AND NIMRTC_MODULE_VIDEO_PIPELINE
   AND NIMRTC_MODULE_H264 AND NIMRTC_MODULE_VIDEO_BITRATE_CONTROL)
  nimrtc_add_engine_video_bitrate_control_test(test_engine_video_rate_control_wiring
                                             test_engine_video_rate_control_wiring.cpp)
endif()

# ----------------------------------------------------------------------------
# v1.3 plan Q4 / video plan T2 — the receive-side feedback bound.
#
# The bound itself (the NACK cap, the global key-frame rate limit, the
# pending report's age) lives in the engine's private
# `engine_feedback_guard.hpp` / `.cpp`, so the test includes that header
# directly and compiles the implementation into its own target — the same
# pattern as `test_engine_rate_window.cpp` (the rate window's rule).
#
# The clock is injected, so the 30 s synthetic-loss acceptance run is
# deterministic and takes microseconds of real time.
# ----------------------------------------------------------------------------
add_executable(test_engine_feedback_guard
    test_engine_feedback_guard.cpp
    "${CMAKE_SOURCE_DIR}/src/engine/src/engine_feedback_guard.cpp")
target_link_libraries(test_engine_feedback_guard PRIVATE
    nimrtc::core
    nimrtc::plugins
    GTest::gtest_main)
target_include_directories(test_engine_feedback_guard PRIVATE
    "${CMAKE_SOURCE_DIR}/src/core/include"
    "${CMAKE_SOURCE_DIR}/src/plugins/include"
    "${CMAKE_SOURCE_DIR}/src/engine/src")
if(WIN32)
    target_compile_definitions(test_engine_feedback_guard PRIVATE _WIN32_WINNT=0x0601)
endif()
nimrtc_apply_options(test_engine_feedback_guard LENIENT)
add_test(NAME test_engine_feedback_guard
    COMMAND $<TARGET_FILE:test_engine_feedback_guard>)
set_tests_properties(test_engine_feedback_guard PROPERTIES TIMEOUT 30)
if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_engine_feedback_guard
        PROPERTIES TIMEOUT 30
        DISCOVERY_TIMEOUT 60)
endif()

# ----------------------------------------------------------------------------
# The control channel's inbound queue: its ceilings and its per-tick drain
# budget (2026-12-31 review, S1).
#
# The queue is the engine's private `engine_control_inbox.hpp`, so the test
# includes it directly (same pattern as the feedback guard above): the
# receive path has no back pressure, so the queue has to refuse work itself
# and the tick has to be able to stop draining.
# ----------------------------------------------------------------------------
add_executable(test_engine_control_inbox test_engine_control_inbox.cpp)
target_link_libraries(test_engine_control_inbox PRIVATE
    nimrtc::core
    nimrtc::plugins
    GTest::gtest_main)
target_include_directories(test_engine_control_inbox PRIVATE
    "${CMAKE_SOURCE_DIR}/src/core/include"
    "${CMAKE_SOURCE_DIR}/src/plugins/include"
    "${CMAKE_SOURCE_DIR}/src/engine/src")
if(WIN32)
    target_compile_definitions(test_engine_control_inbox PRIVATE _WIN32_WINNT=0x0601)
endif()
nimrtc_apply_options(test_engine_control_inbox LENIENT)
add_test(NAME test_engine_control_inbox
    COMMAND $<TARGET_FILE:test_engine_control_inbox>)
set_tests_properties(test_engine_control_inbox PROPERTIES TIMEOUT 30)
if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_engine_control_inbox
        PROPERTIES TIMEOUT 30
        DISCOVERY_TIMEOUT 60)
endif()

# ----------------------------------------------------------------------------
# The windowed outbound rate measurement — the *rule*, on its own.
#
# The rule lives in the engine's private `engine_rate_window.hpp` (the same
# header the engine's video state includes), so the test includes it
# directly and pins the arithmetic deterministically: an injected timestamp,
# no sleeping.
# ----------------------------------------------------------------------------
add_executable(test_engine_rate_window test_engine_rate_window.cpp)
target_link_libraries(test_engine_rate_window PRIVATE
    nimrtc::core
    nimrtc::plugins
    GTest::gtest_main)
target_include_directories(test_engine_rate_window PRIVATE
    "${CMAKE_SOURCE_DIR}/src/core/include"
    "${CMAKE_SOURCE_DIR}/src/plugins/include"
    "${CMAKE_SOURCE_DIR}/src/engine/src")
if(WIN32)
    target_compile_definitions(test_engine_rate_window PRIVATE _WIN32_WINNT=0x0601)
endif()
nimrtc_apply_options(test_engine_rate_window LENIENT)
add_test(NAME test_engine_rate_window
    COMMAND $<TARGET_FILE:test_engine_rate_window>)
set_tests_properties(test_engine_rate_window PROPERTIES TIMEOUT 30)
if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_engine_rate_window
        PROPERTIES TIMEOUT 30
        DISCOVERY_TIMEOUT 60)
endif()

# ----------------------------------------------------------------------------
# v1.5 p3-cmd-frame-api -- the command -> display latency rule.
#
# The rule lives in the engine's private collaborator
# (`src/engine/src/engine_command_latency.hpp`): the caller passes both
# instants, so the arithmetic is pinned deterministically with no clock and
# no sleeping.  The test includes the engine's private header directory and
# needs nothing else.
# ----------------------------------------------------------------------------
add_executable(test_engine_command_latency test_engine_command_latency.cpp)
target_link_libraries(test_engine_command_latency PRIVATE
    nimrtc::core
    nimrtc::plugins
    GTest::gtest_main)
target_include_directories(test_engine_command_latency PRIVATE
    "${CMAKE_SOURCE_DIR}/src/core/include"
    "${CMAKE_SOURCE_DIR}/src/plugins/include"
    "${CMAKE_SOURCE_DIR}/src/engine/src")
if(WIN32)
    target_compile_definitions(test_engine_command_latency PRIVATE _WIN32_WINNT=0x0601)
endif()
nimrtc_apply_options(test_engine_command_latency LENIENT)
add_test(NAME test_engine_command_latency
    COMMAND $<TARGET_FILE:test_engine_command_latency>)
set_tests_properties(test_engine_command_latency PROPERTIES TIMEOUT 30)
if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_engine_command_latency
        PROPERTIES TIMEOUT 30
        DISCOVERY_TIMEOUT 60)
endif()

# ----------------------------------------------------------------------------
# v1-transport-manager-scaffold (A4a) — the detail::TransportManager skeleton.
#
# The class is an engine-private collaborator (like rtcp_processor / the
# feedback guard): its header lives in `src/engine/src` and its empty
# implementation ships inside `nimrtc_engine`, so the test includes the
# engine's private header directory directly and links the engine for the
# symbols `transport_manager.cpp` defines.  A4a verifies only the surface — # construct + call every method (the empty bodies must not crash) and the
# header discipline (spec acceptance §一) — there is no behaviour to pin.
# ----------------------------------------------------------------------------
add_executable(test_engine_transport_manager
    test_engine_transport_manager.cpp
    )
if(WIN32)
    target_link_libraries(test_engine_transport_manager PRIVATE ws2_32)
endif()
target_link_libraries(test_engine_transport_manager PRIVATE
    nimrtc::engine
    nimrtc::core
    nimrtc::plugins
    GTest::gtest_main)
target_include_directories(test_engine_transport_manager PRIVATE
    "${CMAKE_SOURCE_DIR}/src/core/include"
    "${CMAKE_SOURCE_DIR}/src/plugins/include"
    "${CMAKE_SOURCE_DIR}/src/engine/include"
    "${CMAKE_SOURCE_DIR}/src/engine/src"
    "${CMAKE_SOURCE_DIR}/src/modules/dtls/include"
    "${CMAKE_SOURCE_DIR}/src/modules/sdp/include"
    "${CMAKE_SOURCE_DIR}/src/modules/srtp/include"
    "${CMAKE_SOURCE_DIR}/src/modules/transport/include"
    "${CMAKE_SOURCE_DIR}/src/modules/web_transport/include"
    "${CMAKE_SOURCE_DIR}/src/modules/video_sdp_attributes/include"
    "${CMAKE_SOURCE_DIR}/src/modules/video_stats/include")
target_compile_definitions(test_engine_transport_manager PRIVATE
    NIMRTC_SOURCE_ROOT="${CMAKE_SOURCE_DIR}")
if(WIN32)
    target_compile_definitions(test_engine_transport_manager PRIVATE _WIN32_WINNT=0x0601)
endif()
nimrtc_apply_options(test_engine_transport_manager LENIENT)
add_test(NAME test_engine_transport_manager
    COMMAND $<TARGET_FILE:test_engine_transport_manager>)
set_tests_properties(test_engine_transport_manager PROPERTIES TIMEOUT 30)
if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_engine_transport_manager
        PROPERTIES TIMEOUT 30
        DISCOVERY_TIMEOUT 60)
endif()

# ----------------------------------------------------------------------------
# Remote-desktop plan D5 — the per-stream bandwidth shares.
#
# The *rule* (how a session estimate is divided between the reserved audio
# and the elastic video streams) is unit-tested in
# `tests/test_bandwidth_allocation.cpp` — the same file that covers the audio
# split, because it is one rule.
#
# This file covers what that file cannot: that the engine feeds the rule the
# right demands and writes the result back to the right stream.  It is the
# regression test for an off-by-one in that write-back (the extra streams
# started at the *default* stream's target), which was invisible with an
# even split and obvious with unequal weights.
#
# The link set is the multi-stream test's set.
# ----------------------------------------------------------------------------
if(NIMRTC_MODULE_VIDEO_SOURCE AND NIMRTC_MODULE_VIDEO_SINK AND NIMRTC_MODULE_VIDEO_PIPELINE
   AND NIMRTC_MODULE_H264)
  nimrtc_add_engine_codec_test(test_engine_video_stream_shares
                              test_engine_video_stream_shares.cpp)
endif()

# ----------------------------------------------------------------------------
# Remote-desktop plan Track E — the engine half of the render state.
#
#   | feature | the decision                      | the wiring            |
#   |---------|----------------------------------|-----------------------|
#   | E5      | `detail::VideoSyncController`    | the engine's render path |
#   | E6      | `detail::InputEchoController`    | the engine's echo seam   |
#   | E7      | `detail::compute_scale_to_fit`   | the engine's sink config |
#   | E9      | (none — it is a record)          | the engine's render path |
#
# The decisions are tested **directly** — they are engine-private header-only
# collaborators with no clock, no allocation and no thread — so the test
# compiles the engine's *private* header directory into its include path.
# That directory is not installed and is not on the public surface
# (constraint L4).
# ----------------------------------------------------------------------------
function(nimrtc_add_engine_video_sync_test name source)
    add_executable(${name} ${source})
    if(WIN32)
        target_link_libraries(${name} PRIVATE ws2_32)
    endif()
    target_link_libraries(${name} PRIVATE
        nimrtc::engine
        nimrtc::core
        nimrtc::plugins
        nimrtc::video_source
        nimrtc::video_sink
        nimrtc::video_pipeline
        nimrtc::h264
        nimrtc::datachannel
        GTest::gtest_main)
    # v1.3 Q6: the render-clock module.  The engine reaches it through the
    # `plugins::IVideoSyncController` seam, so the engine's test links the
    # module the same way it would link any other plugin.
    if(TARGET nimrtc::video_sync)
        target_link_libraries(${name} PRIVATE nimrtc::video_sync)
    endif()
    target_include_directories(${name} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include"
        "${CMAKE_SOURCE_DIR}/src/plugins/include"
        "${CMAKE_SOURCE_DIR}/src/engine/include"
        # The engine's PRIVATE collaborator headers (Layout Invariant 4:
        # these are not installed and no public header includes them).
        "${CMAKE_SOURCE_DIR}/src/engine/src"
        "${CMAKE_SOURCE_DIR}/src/modules/video_source/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_sink/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_pipeline/include"
        "${CMAKE_SOURCE_DIR}/src/modules/h264/include")
    if(WIN32)
        target_compile_definitions(${name} PRIVATE _WIN32_WINNT=0x0601)
    endif()
    nimrtc_apply_options(${name} LENIENT)
    add_test(NAME ${name}
        COMMAND $<TARGET_FILE:${name}>)
    set_tests_properties(${name} PROPERTIES TIMEOUT 30)
    if(COMMAND gtest_discover_tests)
        nimrtc_gtest_discover_tests(${name}
            PROPERTIES TIMEOUT 30
            DISCOVERY_TIMEOUT 10)
    endif()
    nimrtc_copy_wolfssl_certs(${name})
endfunction()

if(NIMRTC_MODULE_VIDEO_SOURCE AND NIMRTC_MODULE_VIDEO_SINK AND NIMRTC_MODULE_VIDEO_PIPELINE
   AND NIMRTC_MODULE_H264)
nimrtc_add_engine_video_sync_test(test_engine_video_sync
                                  test_engine_video_sync.cpp)
endif()

# ----------------------------------------------------------------------------
# The M1 exit criterion (remote-desktop plan §B.2 / §B.6) — the engine-level
# video loopback.
#
# "Two native clients see each other's real desktop, in real pixels, over the
# network, with the picture actually encoded by a real codec ... pixel-diff
# test on a synthetic pattern."
#
# The test drives a *transmitting* and a *receiving* engine through the whole
# media path:
#
#   capture device (BGRA) → engine pump → BGRA→I420 staging → OpenH264
#   encode → STAP-A / FU-A packetization → RTP → fake ICE wire → #   feed_media_inbound() → depacketize → Annex-B reassembly → OpenH264
#   decode → recording sink
#
# and then *compares the pixels*: the decoded luma is diffed against the
# reference luma of the source pattern (MAE < 12 grey levels, Pearson r >
# 0.95).  The codec is pinned to the vendored OpenH264 backend, so the
# synthetic stub (which would report "software-stub") can never satisfy the
# assertion — a *real* codec is required.
#
# Link-wise it needs everything the other engine tests need, plus:
#   - nimrtc::h264          (the OpenH264 backend + the backend registry)
#   - nimrtc::video_frame   (the pixel-format vocabulary the codec seam uses)
#   - nimrtc::video_capture (the capture-device seam the pump drives)
#   - nimrtc::video_pipeline(the reference sender / receiver)
#   - nimrtc::video_sink    (the sink seam the decoded frame is rendered to)
#   - nimrtc::video_source  (the source seam the engine instantiates)
# ----------------------------------------------------------------------------
if(NIMRTC_MODULE_VIDEO_SOURCE AND NIMRTC_MODULE_VIDEO_SINK AND NIMRTC_MODULE_VIDEO_PIPELINE
   AND NIMRTC_MODULE_VIDEO_CAPTURE AND NIMRTC_MODULE_VIDEO_FRAME AND NIMRTC_MODULE_H264)
  add_executable(test_engine_video_e2e_loopback test_engine_video_e2e_loopback.cpp)
  if(WIN32)
    target_link_libraries(test_engine_video_e2e_loopback PRIVATE ws2_32)
  elseif(APPLE)
    target_link_libraries(test_engine_video_e2e_loopback PRIVATE c++ pthread)
  else()
    target_link_libraries(test_engine_video_e2e_loopback PRIVATE atomic)
  endif()
  target_link_libraries(test_engine_video_e2e_loopback PRIVATE
      nimrtc::engine
      nimrtc::core
      nimrtc::plugins
      nimrtc::ice
      nimrtc::rtp
      nimrtc::sdp
      nimrtc::jb
      nimrtc::audio3a
      nimrtc::dtls_seam
      nimrtc::sctp
      nimrtc::raw_udp
      nimrtc::transport
      nimrtc::datachannel
      nimrtc::net_feedback
      nimrtc::web_transport
      nimrtc::session
      nimrtc::video_source
      nimrtc::video_sink
      nimrtc::video_pipeline
      nimrtc::video_capture
      nimrtc::video_frame
      nimrtc::h264
      GTest::gtest_main)
  target_include_directories(test_engine_video_e2e_loopback PRIVATE
      "${CMAKE_SOURCE_DIR}/src/core/include"
      "${CMAKE_SOURCE_DIR}/src/plugins/include"
      "${CMAKE_SOURCE_DIR}/src/engine/include"
      "${CMAKE_SOURCE_DIR}/src/modules/video_source/include"
      "${CMAKE_SOURCE_DIR}/src/modules/video_sink/include"
      "${CMAKE_SOURCE_DIR}/src/modules/video_pipeline/include"
      "${CMAKE_SOURCE_DIR}/src/modules/video_capture/include"
      "${CMAKE_SOURCE_DIR}/src/modules/video_frame/include"
      "${CMAKE_SOURCE_DIR}/src/modules/h264/include")
  if(WIN32)
    target_compile_definitions(test_engine_video_e2e_loopback PRIVATE _WIN32_WINNT=0x0601)
  endif()
  set_target_properties(test_engine_video_e2e_loopback PROPERTIES
      VS_LINK_LIBRARY_DEPENDENCIES TRUE)
  nimrtc_apply_options(test_engine_video_e2e_loopback LENIENT)
  add_test(NAME test_engine_video_e2e_loopback
      COMMAND $<TARGET_FILE:test_engine_video_e2e_loopback>)
  set_tests_properties(test_engine_video_e2e_loopback PROPERTIES TIMEOUT 90)
  if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_engine_video_e2e_loopback
        PROPERTIES TIMEOUT 90
        DISCOVERY_TIMEOUT 10)
  endif()
  nimrtc_copy_wolfssl_certs(test_engine_video_e2e_loopback)
endif()

# ----------------------------------------------------------------------------
# The engine-level *hardware* encode test (v1.3 plan Q7 / O-6).
#
# The software e2e test above proves the media path with OpenH264.  This
# one proves the same chain with the engine pinned to `video_codec_backend
# = "hardware"` — a pin the engine honours by *failing* rather than
# falling back (plan B2) — and asserts from the stats that a hardware
# backend answered (`video_codec_hardware_accelerated`, `video_codec_
# backend` neither "software-stub" nor "openh264") and that the picture
# still arrives pixel-correct.  It skips on a host with no hardware
# encoder; the dedicated evidence run is `examples/hw-e2e` +
# `tools/run_hardware_e2e.py` + `.github/workflows/hardware.yml`.
# ----------------------------------------------------------------------------
if(NIMRTC_MODULE_VIDEO_SOURCE AND NIMRTC_MODULE_VIDEO_SINK AND NIMRTC_MODULE_VIDEO_PIPELINE
   AND NIMRTC_MODULE_VIDEO_CAPTURE AND NIMRTC_MODULE_VIDEO_FRAME AND NIMRTC_MODULE_H264)
  add_executable(test_engine_video_hw_loopback test_engine_video_hw_loopback.cpp)
  if(WIN32)
    target_link_libraries(test_engine_video_hw_loopback PRIVATE ws2_32)
  elseif(APPLE)
    target_link_libraries(test_engine_video_hw_loopback PRIVATE c++ pthread)
  else()
    target_link_libraries(test_engine_video_hw_loopback PRIVATE atomic)
  endif()
  target_link_libraries(test_engine_video_hw_loopback PRIVATE
      nimrtc::engine
      nimrtc::core
      nimrtc::plugins
      nimrtc::ice
      nimrtc::rtp
      nimrtc::sdp
      nimrtc::jb
      nimrtc::audio3a
      nimrtc::dtls_seam
      nimrtc::sctp
      nimrtc::raw_udp
      nimrtc::transport
      nimrtc::datachannel
      nimrtc::net_feedback
      nimrtc::web_transport
      nimrtc::session
      nimrtc::video_source
      nimrtc::video_sink
      nimrtc::video_pipeline
      nimrtc::video_capture
      nimrtc::video_frame
      nimrtc::h264
      GTest::gtest_main)
  target_include_directories(test_engine_video_hw_loopback PRIVATE
      "${CMAKE_SOURCE_DIR}/src/core/include"
      "${CMAKE_SOURCE_DIR}/src/plugins/include"
      "${CMAKE_SOURCE_DIR}/src/engine/include"
      "${CMAKE_SOURCE_DIR}/src/modules/video_source/include"
      "${CMAKE_SOURCE_DIR}/src/modules/video_sink/include"
      "${CMAKE_SOURCE_DIR}/src/modules/video_pipeline/include"
      "${CMAKE_SOURCE_DIR}/src/modules/video_capture/include"
      "${CMAKE_SOURCE_DIR}/src/modules/video_frame/include"
      "${CMAKE_SOURCE_DIR}/src/modules/h264/include")
  if(WIN32)
    target_compile_definitions(test_engine_video_hw_loopback PRIVATE _WIN32_WINNT=0x0601)
  endif()
  set_target_properties(test_engine_video_hw_loopback PROPERTIES
      VS_LINK_LIBRARY_DEPENDENCIES TRUE)
  nimrtc_apply_options(test_engine_video_hw_loopback LENIENT)
  add_test(NAME test_engine_video_hw_loopback
      COMMAND $<TARGET_FILE:test_engine_video_hw_loopback>)
  set_tests_properties(test_engine_video_hw_loopback PROPERTIES TIMEOUT 90)
  # The target links `nimrtc::web_transport` (the engine's registrar table
  # references its factory), so it needs msquic.dll beside it on Windows.
  # PRE_TEST discovery keeps the gtest probe from running before the
  # POST_BUILD copy — otherwise it dies with STATUS_DLL_NOT_FOUND.
  nimrtc_copy_msquic_dll(test_engine_video_hw_loopback)
  if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_engine_video_hw_loopback
        PROPERTIES TIMEOUT 90
        DISCOVERY_TIMEOUT 60
        DISCOVERY_MODE PRE_TEST)
  endif()
  nimrtc_copy_wolfssl_certs(test_engine_video_hw_loopback)
endif()

# ----------------------------------------------------------------------------
# The engine-level *H.265 parameter-set switch* test (v1.3 plan Q1b).
#
# The codec-level half of Q1b lives in
# `src/modules/nvcodec/tests/test_hevc_pts.cpp` — one NVDEC instance
# decodes the picture that follows an NVENC re-init at a new geometry.
# This is the *engine-level* half: two `NimRTCEngine`s drive a full
# H.265 hardware loopback (NVENC → RTP → jitter buffer → NVDEC → sink)
# across a mid-stream resolution change, and the test asserts that the
# switch decoded on its own — no PLI round-trip.
#
# The test is gated on the hardware leg (the Q7 `gpu-nvenc` runner): it
# skips with an honest reason on a host with no NVENC / NVDEC pair for
# HEVC, because there is no software H.265 decoder in the tree to fall
# back to.  The dedicated evidence run is `.github/workflows/hardware.yml`.
# ----------------------------------------------------------------------------
if(NIMRTC_MODULE_VIDEO_SOURCE AND NIMRTC_MODULE_VIDEO_SINK AND NIMRTC_MODULE_VIDEO_PIPELINE
   AND NIMRTC_MODULE_VIDEO_FRAME AND NIMRTC_MODULE_H265 AND NIMRTC_MODULE_NVCODEC)
  add_executable(test_engine_video_hw_h265 test_engine_video_hw_h265.cpp)
  if(WIN32)
    target_link_libraries(test_engine_video_hw_h265 PRIVATE ws2_32)
  elseif(APPLE)
    target_link_libraries(test_engine_video_hw_h265 PRIVATE c++ pthread)
  else()
    target_link_libraries(test_engine_video_hw_h265 PRIVATE atomic)
  endif()
  target_link_libraries(test_engine_video_hw_h265 PRIVATE
      nimrtc::engine
      nimrtc::core
      nimrtc::plugins
      nimrtc::ice
      nimrtc::rtp
      nimrtc::sdp
      nimrtc::jb
      nimrtc::audio3a
      nimrtc::dtls_seam
      nimrtc::sctp
      nimrtc::raw_udp
      nimrtc::transport
      nimrtc::datachannel
      nimrtc::net_feedback
      nimrtc::web_transport
      nimrtc::session
      nimrtc::video_source
      nimrtc::video_sink
      nimrtc::video_pipeline
      nimrtc::video_frame
      nimrtc::h265
      GTest::gtest_main)
  target_include_directories(test_engine_video_hw_h265 PRIVATE
      "${CMAKE_SOURCE_DIR}/src/core/include"
      "${CMAKE_SOURCE_DIR}/src/plugins/include"
      "${CMAKE_SOURCE_DIR}/src/engine/include"
      "${CMAKE_SOURCE_DIR}/src/modules/video_source/include"
      "${CMAKE_SOURCE_DIR}/src/modules/video_sink/include"
      "${CMAKE_SOURCE_DIR}/src/modules/video_pipeline/include"
      "${CMAKE_SOURCE_DIR}/src/modules/video_frame/include"
      "${CMAKE_SOURCE_DIR}/src/modules/h265/include")
  if(WIN32)
    target_compile_definitions(test_engine_video_hw_h265 PRIVATE _WIN32_WINNT=0x0601)
  endif()
  set_target_properties(test_engine_video_hw_h265 PROPERTIES
      VS_LINK_LIBRARY_DEPENDENCIES TRUE)
  nimrtc_apply_options(test_engine_video_hw_h265 LENIENT)
  add_test(NAME test_engine_video_hw_h265
      COMMAND $<TARGET_FILE:test_engine_video_hw_h265>)
  set_tests_properties(test_engine_video_hw_h265 PROPERTIES TIMEOUT 90)
  # The target links `nimrtc::web_transport` (the engine's registrar table
  # references its factory), so it needs msquic.dll beside it on Windows.
  # PRE_TEST discovery keeps the gtest probe from running before the
  # POST_BUILD copy — otherwise it dies with STATUS_DLL_NOT_FOUND.
  nimrtc_copy_msquic_dll(test_engine_video_hw_h265)
  if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_engine_video_hw_h265
        PROPERTIES TIMEOUT 90
        DISCOVERY_TIMEOUT 60
        DISCOVERY_MODE PRE_TEST)
  endif()
  nimrtc_copy_wolfssl_certs(test_engine_video_hw_h265)
endif()

# Phase 3 / C3 — the GPU zero-copy video send path.  The test needs the
# video pipeline (receiver / sender "reference") so it reuses
# `nimrtc_add_engine_codec_test`'s link set.
if(NIMRTC_MODULE_VIDEO_SOURCE AND NIMRTC_MODULE_VIDEO_SINK AND NIMRTC_MODULE_VIDEO_PIPELINE
   AND NIMRTC_MODULE_H264)
nimrtc_add_engine_codec_test(test_engine_video_zero_copy
                              test_engine_video_zero_copy.cpp)
endif()

# The encoder's parameter set on the engine side (remote-desktop plan
# B12 / B13 / C5 / B7).  The test needs the video pipeline (receiver /
# sender "reference") so it reuses `nimrtc_add_engine_codec_test`'s
# link set.
if(NIMRTC_MODULE_VIDEO_SOURCE AND NIMRTC_MODULE_VIDEO_SINK AND NIMRTC_MODULE_VIDEO_PIPELINE
   AND NIMRTC_MODULE_H264)
  nimrtc_add_engine_codec_test(test_engine_video_params
                              test_engine_video_params.cpp)
endif()

# ----------------------------------------------------------------------------
# The `codec_backend` selector (remote-desktop plan B2).
#
# B2's acceptance criterion: "On a machine with no hardware encoder the
# pipeline still runs (software path) and *says so* in the stats; on a
# machine with one, the hardware path is selected and reported; an
# explicit `software` override really does use software."
#
# The selection policy is driven directly against the registry (that is
# where it lives), and the reporting is driven through the engine (that
# is where the host reads the answer).
if(NIMRTC_MODULE_VIDEO_SOURCE AND NIMRTC_MODULE_VIDEO_SINK AND NIMRTC_MODULE_VIDEO_PIPELINE
   AND NIMRTC_MODULE_H264)
  nimrtc_add_engine_codec_test(test_engine_video_codec_backend
                              test_engine_video_codec_backend.cpp)
endif()

# ----------------------------------------------------------------------------
# The per-stage CPU-time instrumentation (remote-desktop plan J1) and the
# format normalisation counters (plan C3).
#
# §B.6's budget is written in terms of *time* ("CPU time per frame
# (capture → encode → packetize)"), and C3 asks for the conversion count
# to be in the stats.  Neither existed, so neither was checked by
# anything.  This test asserts that the stage counters move when the
# pipeline runs, that the means are individually plausible, and that the
# format counters tell "a colour conversion happened" from "the frame
# was already canonical" apart.
#
# It needs the capture module (the device the pump drives), so it reuses
# the e2e loopback target's link set.
if(NIMRTC_MODULE_VIDEO_SOURCE AND NIMRTC_MODULE_VIDEO_SINK AND NIMRTC_MODULE_VIDEO_PIPELINE
   AND NIMRTC_MODULE_VIDEO_CAPTURE AND NIMRTC_MODULE_H264)
  add_executable(test_engine_video_stage_timing test_engine_video_stage_timing.cpp)
  if(WIN32)
    target_link_libraries(test_engine_video_stage_timing PRIVATE ws2_32)
  elseif(APPLE)
    target_link_libraries(test_engine_video_stage_timing PRIVATE c++ pthread)
  else()
    target_link_libraries(test_engine_video_stage_timing PRIVATE atomic)
  endif()
  target_link_libraries(test_engine_video_stage_timing PRIVATE
      nimrtc::engine
      nimrtc::core
      nimrtc::plugins
      nimrtc::ice
      nimrtc::rtp
      nimrtc::sdp
      nimrtc::jb
      nimrtc::audio3a
      nimrtc::dtls_seam
      nimrtc::sctp
      nimrtc::raw_udp
      nimrtc::transport
      nimrtc::datachannel
      nimrtc::net_feedback
      nimrtc::web_transport
      nimrtc::session
      nimrtc::video_source
      nimrtc::video_sink
      nimrtc::video_pipeline
      nimrtc::video_capture
      nimrtc::video_frame
      nimrtc::h264
      GTest::gtest_main)
  target_include_directories(test_engine_video_stage_timing PRIVATE
      "${CMAKE_SOURCE_DIR}/src/core/include"
      "${CMAKE_SOURCE_DIR}/src/plugins/include"
      "${CMAKE_SOURCE_DIR}/src/engine/include"
      "${CMAKE_SOURCE_DIR}/src/modules/video_source/include"
      "${CMAKE_SOURCE_DIR}/src/modules/video_sink/include"
      "${CMAKE_SOURCE_DIR}/src/modules/video_pipeline/include"
      "${CMAKE_SOURCE_DIR}/src/modules/video_capture/include"
      "${CMAKE_SOURCE_DIR}/src/modules/video_frame/include"
      "${CMAKE_SOURCE_DIR}/src/modules/h264/include")
  if(WIN32)
    target_compile_definitions(test_engine_video_stage_timing PRIVATE _WIN32_WINNT=0x0601)
  endif()
  set_target_properties(test_engine_video_stage_timing PROPERTIES
      VS_LINK_LIBRARY_DEPENDENCIES TRUE)
  nimrtc_apply_options(test_engine_video_stage_timing LENIENT)
  add_test(NAME test_engine_video_stage_timing
      COMMAND $<TARGET_FILE:test_engine_video_stage_timing>)
  set_tests_properties(test_engine_video_stage_timing PROPERTIES TIMEOUT 90)
  if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_engine_video_stage_timing
        PROPERTIES TIMEOUT 90
        DISCOVERY_TIMEOUT 10)
  endif()
  nimrtc_copy_wolfssl_certs(test_engine_video_stage_timing)
endif()

# ----------------------------------------------------------------------------
# The engine's QoE wiring (remote-desktop plan J3 / J6).
#
# The `rd_qoe` module owns the metrics; the engine owns the events.  This
# test drives the *engine* and asserts that the engine really pushes the
# presented frames, the drops and the input events into the collector and
# really publishes the result through `Stats::qoe`.
#
# It needs the capture module (the device the pump drives), so it reuses
# the e2e loopback target's link set — the same shape as the
# stage-timing test above.
if(NIMRTC_MODULE_VIDEO_SOURCE AND NIMRTC_MODULE_VIDEO_SINK AND NIMRTC_MODULE_VIDEO_PIPELINE
   AND NIMRTC_MODULE_VIDEO_CAPTURE AND NIMRTC_MODULE_H264)
  add_executable(test_engine_qoe test_engine_qoe.cpp)
  if(WIN32)
    target_link_libraries(test_engine_qoe PRIVATE ws2_32)
  elseif(APPLE)
    target_link_libraries(test_engine_qoe PRIVATE c++ pthread)
  else()
    target_link_libraries(test_engine_qoe PRIVATE atomic)
  endif()
  target_link_libraries(test_engine_qoe PRIVATE
      nimrtc::engine
      nimrtc::core
      nimrtc::plugins
      nimrtc::ice
      nimrtc::rtp
      nimrtc::sdp
      nimrtc::jb
      nimrtc::audio3a
      nimrtc::dtls_seam
      nimrtc::sctp
      nimrtc::raw_udp
      nimrtc::transport
      nimrtc::datachannel
      nimrtc::net_feedback
      nimrtc::web_transport
      nimrtc::session
      nimrtc::video_source
      nimrtc::video_sink
      nimrtc::video_pipeline
      nimrtc::video_capture
      nimrtc::video_frame
      nimrtc::h264
      GTest::gtest_main)
  target_include_directories(test_engine_qoe PRIVATE
      "${CMAKE_SOURCE_DIR}/src/core/include"
      "${CMAKE_SOURCE_DIR}/src/plugins/include"
      "${CMAKE_SOURCE_DIR}/src/engine/include"
      "${CMAKE_SOURCE_DIR}/src/modules/video_source/include"
      "${CMAKE_SOURCE_DIR}/src/modules/video_sink/include"
      "${CMAKE_SOURCE_DIR}/src/modules/video_pipeline/include"
      "${CMAKE_SOURCE_DIR}/src/modules/video_capture/include"
      "${CMAKE_SOURCE_DIR}/src/modules/video_frame/include"
      "${CMAKE_SOURCE_DIR}/src/modules/h264/include")
  if(WIN32)
    target_compile_definitions(test_engine_qoe PRIVATE _WIN32_WINNT=0x0601)
  endif()
  set_target_properties(test_engine_qoe PROPERTIES
      VS_LINK_LIBRARY_DEPENDENCIES TRUE)
  nimrtc_apply_options(test_engine_qoe LENIENT)
  add_test(NAME test_engine_qoe
      COMMAND $<TARGET_FILE:test_engine_qoe>)
  set_tests_properties(test_engine_qoe PROPERTIES TIMEOUT 90)
  if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_engine_qoe
        PROPERTIES TIMEOUT 90
        DISCOVERY_TIMEOUT 10)
  endif()
  nimrtc_copy_wolfssl_certs(test_engine_qoe)
endif()

# ----------------------------------------------------------------------------
# The capture-*device* seam wiring (remote-desktop plan A1; architecture
# remediation plan Phase 2 §2.2).
#
# `EngineConfig::video_capture_name` was the one `*_name` field the engine
# never read — naming a capture device did nothing.  The test proves the
# id is resolved, the device is created and opened, an unknown id is
# reported loudly, and the device is closed on teardown.
#
# It needs the capture module's registrar (the PAL Slice 2 default-
# registrar table references `video_capture::register_default_plugins`),
# so the link set is the plain `nimrtc_add_engine_test` one plus the
# capture module.
if(NIMRTC_MODULE_VIDEO_CAPTURE)
  add_executable(test_engine_video_capture test_engine_video_capture.cpp)
  if(WIN32)
    target_link_libraries(test_engine_video_capture PRIVATE ws2_32)
  elseif(APPLE)
    target_link_libraries(test_engine_video_capture PRIVATE c++ pthread)
  else()
    target_link_libraries(test_engine_video_capture PRIVATE atomic)
  endif()
  target_link_libraries(test_engine_video_capture PRIVATE
      nimrtc::engine
      nimrtc::ice
      nimrtc::rtp
      nimrtc::sdp
      nimrtc::jb
      nimrtc::audio3a
      nimrtc::dtls_seam
      nimrtc::sctp
      nimrtc::raw_udp
      nimrtc::transport
      nimrtc::datachannel
      nimrtc::net_feedback
      nimrtc::web_transport
      nimrtc::session
      nimrtc::video_capture
      GTest::gtest_main)
  target_include_directories(test_engine_video_capture PRIVATE
      "${CMAKE_SOURCE_DIR}/src/core/include"
      "${CMAKE_SOURCE_DIR}/src/plugins/include"
      "${CMAKE_SOURCE_DIR}/src/engine/include")
  if(WIN32)
    target_compile_definitions(test_engine_video_capture PRIVATE _WIN32_WINNT=0x0601)
  endif()
  set_target_properties(test_engine_video_capture PROPERTIES
      VS_LINK_LIBRARY_DEPENDENCIES TRUE)
  nimrtc_apply_options(test_engine_video_capture LENIENT)
  add_test(NAME test_engine_video_capture
      COMMAND $<TARGET_FILE:test_engine_video_capture>)
  set_tests_properties(test_engine_video_capture PROPERTIES TIMEOUT 90)
  if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_engine_video_capture
        PROPERTIES TIMEOUT 90
        DISCOVERY_TIMEOUT 10)
  endif()
endif()

# ----------------------------------------------------------------------------
# The capture → encoder zero-copy seam (remote-desktop plan B10 / M1).
#
# The seam between the capture device and the hardware encoder is not
# "hand the texture across": NVENC registers the DirectX input surface
# per encode session, and the driver accepts the registration ONLY if
# the texture was created on the same `ID3D11Device` the session was
# opened with (a texture from another device is refused with
# `NV_ENC_ERR_RESOURCE_REGISTER_FAILED`, status 9).
#
# So the seam is "share the device and hand the texture across", and
# that is what the test drives — through the **engine**, because the
# engine is what wires the capture's GPU callback into the mailbox and
# hands the capture's device to the codec.  A module-level test would
# prove the pieces but not the wiring.
#
# It needs the capture module (the real Windows backend is exercised on
# a host with a display, and skipped elsewhere), the video pipeline
# (the reference sender the frames go out on) and the frame vocabulary.
# ----------------------------------------------------------------------------
if(NIMRTC_MODULE_VIDEO_CAPTURE AND NIMRTC_MODULE_VIDEO_PIPELINE
   AND NIMRTC_MODULE_VIDEO_FRAME)
  add_executable(test_engine_capture_zero_copy test_engine_capture_zero_copy.cpp)
  if(WIN32)
    target_link_libraries(test_engine_capture_zero_copy PRIVATE ws2_32)
  elseif(APPLE)
    target_link_libraries(test_engine_capture_zero_copy PRIVATE c++ pthread)
  else()
    target_link_libraries(test_engine_capture_zero_copy PRIVATE atomic)
  endif()
  target_link_libraries(test_engine_capture_zero_copy PRIVATE
      nimrtc::engine
      nimrtc::ice
      nimrtc::rtp
      nimrtc::sdp
      nimrtc::jb
      nimrtc::audio3a
      nimrtc::dtls_seam
      nimrtc::sctp
      nimrtc::raw_udp
      nimrtc::transport
      nimrtc::datachannel
      nimrtc::net_feedback
      nimrtc::web_transport
      nimrtc::session
      nimrtc::video_capture
      nimrtc::video_frame
      nimrtc::video_pipeline
      GTest::gtest_main)
  target_include_directories(test_engine_capture_zero_copy PRIVATE
      "${CMAKE_SOURCE_DIR}/src/core/include"
      "${CMAKE_SOURCE_DIR}/src/plugins/include"
      "${CMAKE_SOURCE_DIR}/src/engine/include"
      "${CMAKE_SOURCE_DIR}/src/modules/video_frame/include"
      "${CMAKE_SOURCE_DIR}/src/modules/video_capture/include"
      "${CMAKE_SOURCE_DIR}/src/modules/video_pipeline/include")
  if(WIN32)
    target_compile_definitions(test_engine_capture_zero_copy PRIVATE _WIN32_WINNT=0x0601)
  endif()
  set_target_properties(test_engine_capture_zero_copy PROPERTIES
      VS_LINK_LIBRARY_DEPENDENCIES TRUE)
  nimrtc_apply_options(test_engine_capture_zero_copy LENIENT)
  add_test(NAME test_engine_capture_zero_copy
      COMMAND $<TARGET_FILE:test_engine_capture_zero_copy>)
  set_tests_properties(test_engine_capture_zero_copy PROPERTIES TIMEOUT 90)
  if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_engine_capture_zero_copy
        PROPERTIES TIMEOUT 90
        DISCOVERY_TIMEOUT 10)
  endif()
endif()

# R2.5 validation: engine consumes PluginRegistry for plugin slots.
nimrtc_add_engine_test(test_engine_plugin_loading test_engine_plugin_loading.cpp)

# ----------------------------------------------------------------------------
# The remote-desktop control channel (remote-desktop plan G1 / G2 / G6).
#
# The engine resolves the control channel through the registry's
# control-channel slot (`EngineConfig::control_channel_name`) and drives it
# over the DTLS application-data seam (plan G1).  The test proves the
# *wiring* — two engines exchanging whole messages with NO DataChannel
# backend configured — which the module-level test
# (`src/modules/rd_input/tests/test_control_channel.cpp`) cannot prove,
# because that one is deliberately transport-free.
#
# It links the `rd_input` module for two reasons: the module's registrar
# entry point is referenced by the PAL Slice 2 default-registrar table (the
# engine's open() → register_all_default_plugins() chain resolves), and the
# test decodes the received payload with the module's own event codec.
# ----------------------------------------------------------------------------
nimrtc_add_engine_test(test_engine_control_channel test_engine_control_channel.cpp)
if(TARGET nimrtc::rd_input)
  target_link_libraries(test_engine_control_channel PRIVATE nimrtc::rd_input)
endif()

# ----------------------------------------------------------------------------
# The capture → engine pump (remote-desktop plan A10).
#
# The pump is the engine's *automatic* video path: it pops frames from the
# capture device's bounded queue and drives them through the encoder ON THE
# TICK THREAD, so a capture plug-in plus an encoder produce an outbound RTP
# stream without the host ever calling send_video().
#
# The test's capture device pushes from *its own* thread (the way a real
# DXGI / PipeWire backend does), and the codec records the thread it was
# called on — so the RD-6 invariant ("the codec is only ever touched from
# the tick thread") is asserted, not assumed.
#
# It links the same set as the other engine tests, plus the capture module
# (its registrar is referenced by the PAL Slice 2 default-registrar table).
# ----------------------------------------------------------------------------
# The target itself is declared further up (the `nimrtc_add_engine_video_test`
# block with the msquic copy), because the device half needs the same
# linkage plus the QUIC runtime.
if(TARGET nimrtc::video_capture)
  target_link_libraries(test_engine_capture_pump PRIVATE nimrtc::video_capture)
endif()

# The *device* half of the capture-pump suite: the engine resolves the
# plug-in, the negotiated geometry is the device's own, an unknown plug-in
# is reported rather than ignored, the counters move during a live session,
# and a lost device is counted and reopened.
if(TARGET nimrtc::video_capture)
  nimrtc_add_engine_video_test(test_engine_capture_device
                               test_engine_capture_device.cpp
                               PRE_TEST)
  target_link_libraries(test_engine_capture_device PRIVATE nimrtc::video_capture)
  nimrtc_copy_msquic_dll(test_engine_capture_device)
endif()

# ----------------------------------------------------------------------------
# The dirty-rect incremental encode (remote-desktop plan B9) and the
# key-frame storm limiter (plan B14).
#
# B9's acceptance criterion is that the capture device's dirty rectangles
# reach the encoder instead of being discarded at the pump — and that the
# fallback to a full key frame (a codec that cannot express a region) is
# *reported* rather than hidden.  B14's is that a peer which requests a
# key frame every 100 ms produces at most the rate-limited number of
# IDRs, and that the count is in the stats.
#
# It links the capture module (its registrar is referenced by the PAL
# Slice 2 default-registrar table) and the video pipeline (the engine
# resolves the "reference" sender through it).
# ----------------------------------------------------------------------------
nimrtc_add_engine_test(test_engine_video_incremental test_engine_video_incremental.cpp)
if(TARGET nimrtc::video_capture)
  target_link_libraries(test_engine_video_incremental PRIVATE nimrtc::video_capture)
endif()
if(TARGET nimrtc::video_pipeline)
  target_link_libraries(test_engine_video_incremental PRIVATE nimrtc::video_pipeline)
endif()

# ----------------------------------------------------------------------------
# Architecture-remediation Phase 4.2 / D2 — the `assembly` disposition.
#
# The `assembly` module's Profile carries a `transport` section (strategy
# id + per-instance media p99 budget).  This test walks the whole chain
# that the D2 change establishes:
#
#   Profile.transport 鈹€鈹€(assembly::to_transport_input)鈹€鈹€鈻?ProfileTransportInput
#            鈹斺攢鈹€鈹€鈹€鈹€鈹€鈹€鈹€鈻?EngineConfig::transport_strategy_name
#            鈹斺攢鈹€鈹€鈹€鈹€鈹€鈹€鈹€鈻?EngineConfig::transport_media_max_p99_ms
#                              鈹?#                              鈻?#              transport::requirements_from_profile_input()
#                              鈹?#                              鈻?#              TransportRequirements::max_p99_ms
#
# It is the only place where the assembly module, the transport module
# and the engine meet — the unit-level halves live next to their owners
# (`src/modules/assembly/tests/test_assembly.cpp` and
# `src/modules/transport/tests/test_transport_strategy.cpp`).
#
# `nimrtc::assembly` is linked here (and only here) because it is the
# host-application-facing module: it is not part of the engine's own
# composition, which is why the engine never includes its headers
# (Layout Invariant 4).
# ----------------------------------------------------------------------------
add_executable(test_engine_transport_profile test_engine_transport_profile.cpp)
if(WIN32)
    target_link_libraries(test_engine_transport_profile PRIVATE ws2_32)
elseif(APPLE)
    target_link_libraries(test_engine_transport_profile PRIVATE c++ pthread)
else()
    target_link_libraries(test_engine_transport_profile PRIVATE atomic)
endif()
target_link_libraries(test_engine_transport_profile PRIVATE
    nimrtc::engine
    # `nimrtc::assembly_engine` carries the Profile → EngineConfig bridge
    # (`engine_bridge.hpp`) and the transport-side adapter
    # (`transport_bridge.hpp`) — the two headers this test includes.
    nimrtc::assembly_engine
    nimrtc::core
    nimrtc::plugins
    # The engine's open() → register_all_default_plugins() chain walks
    # the unified kDefaultRegistrars[] table, so every module that owns
    # a registrar entry must be linked (same rationale as
    # `nimrtc_add_engine_test`).
    nimrtc::ice
    nimrtc::rtp
    nimrtc::sdp
    nimrtc::jb
    nimrtc::audio3a
    nimrtc::dtls_seam
    nimrtc::sctp
    nimrtc::raw_udp
    nimrtc::transport
    nimrtc::datachannel
    nimrtc::net_feedback
    nimrtc::web_transport
    nimrtc::session
    GTest::gtest_main)
target_include_directories(test_engine_transport_profile PRIVATE
    "${CMAKE_SOURCE_DIR}/src/core/include"
    "${CMAKE_SOURCE_DIR}/src/plugins/include"
    "${CMAKE_SOURCE_DIR}/src/engine/include")
if(WIN32)
    target_compile_definitions(test_engine_transport_profile PRIVATE _WIN32_WINNT=0x0601)
endif()
set_target_properties(test_engine_transport_profile PROPERTIES
    VS_LINK_LIBRARY_DEPENDENCIES TRUE)
nimrtc_apply_options(test_engine_transport_profile LENIENT)
add_test(NAME test_engine_transport_profile
    COMMAND $<TARGET_FILE:test_engine_transport_profile>)
set_tests_properties(test_engine_transport_profile PROPERTIES TIMEOUT 90)
if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_engine_transport_profile
        PROPERTIES TIMEOUT 90
        DISCOVERY_TIMEOUT 10)
endif()
nimrtc_copy_wolfssl_certs(test_engine_transport_profile)

# ----------------------------------------------------------------------------
# Architecture-remediation Phase 0.2 — registry consistency guard.
#
# The same module set as `nimrtc_add_engine_test` is required, because
# `core::register_all_default_plugins()` walks the unified
# `kDefaultRegistrars[]` table and every entry in that table is an
# unresolved external until its module is linked (the LNK2001 rationale
# documented in `nimrtc_add_engine_test`).
#
# `nimrtc::transport` is additionally linked for the `StackConfig`
# defaults and the `ITransportStackFactory` the guard drives.
# ----------------------------------------------------------------------------
add_executable(test_registry_contract test_registry_contract.cpp)
if(WIN32)
    target_link_libraries(test_registry_contract PRIVATE ws2_32)
elseif(APPLE)
    target_link_libraries(test_registry_contract PRIVATE c++ pthread)
else()
    target_link_libraries(test_registry_contract PRIVATE atomic)
endif()
target_link_libraries(test_registry_contract PRIVATE
    # LINK-ORDER CRITICAL (GNU ld single-pass archive scan).
    #
    # `nimrtc_core_objects` holds `pal_default_registrars.cpp.o`, i.e. the
    # unified `kDefaultRegistrars[]` table.  Every entry of that table is an
    # unresolved external until the owning module's archive is scanned, so
    # the table's object file MUST be pulled into the link BEFORE the
    # module archives -- otherwise GNU ld has already walked past
    # `libnimrtc_audio3a.a` & friends when the table introduces
    # `nimrtc::audio3a::register_default_plugins()` and the link fails with
    # "undefined reference" (the LNK2001 rationale documented in
    # `nimrtc_add_engine_test`).
    #
    # `nimrtc::core` cannot provide that ordering on its own: every module
    # depends on `nimrtc::core`, so CMake always emits core's artefacts
    # (including `libnimrtc_registry.a`) at the END of the link line.  The
    # engine tests dodge this because `nimrtc::engine` PUBLICly links
    # `nimrtc_core_objects` and therefore absorbs the table's object file
    # into `libnimrtc_engine.a`, which lands FIRST on the link line.
    #
    # Linking the OBJECT library directly gives this test the same shape
    # without dragging the whole engine into it.
    nimrtc_core_objects
    nimrtc::core
    nimrtc::transport
    nimrtc::ice
    nimrtc::rtp
    nimrtc::sdp
    nimrtc::jb
    nimrtc::audio3a
    nimrtc::bwe
    nimrtc::sched
    nimrtc::dtls_seam
    nimrtc::sctp
    nimrtc::raw_udp
    nimrtc::datachannel
    nimrtc::net_feedback
    nimrtc::web_transport
    nimrtc::session
    GTest::gtest_main)
# The remaining modules from the unified `kDefaultRegistrars[]` table.
# They are linked here (rather than through a helper) because the set is
# build-configuration dependent: several of them are gated behind
# `NIMRTC_MODULE_*` options and their `register_default_plugins()`
# symbol only exists when the module is compiled in.
foreach(_mod opus h264 h265 av1 video_source video_sink video_pipeline
              video_capture audio_rx dtmf srtp vp9 video_bitrate_control
              rd_input rd_qoe video_sync audio_device video_codec_v4l2m2m)
    if(TARGET nimrtc::${_mod})
        target_link_libraries(test_registry_contract PRIVATE nimrtc::${_mod})
    endif()
endforeach()
target_include_directories(test_registry_contract PRIVATE
    "${CMAKE_SOURCE_DIR}/src/core/include"
    "${CMAKE_SOURCE_DIR}/src/plugins/include"
    "${CMAKE_SOURCE_DIR}/src/modules/transport/include"
    "${CMAKE_SOURCE_DIR}/src/modules/dtls/include"
    "${CMAKE_SOURCE_DIR}/src/modules/sctp/include"
    "${CMAKE_SOURCE_DIR}/src/modules/raw_udp/include")
if(WIN32)
    target_compile_definitions(test_registry_contract PRIVATE _WIN32_WINNT=0x0601)
endif()
set_target_properties(test_registry_contract PROPERTIES
    VS_LINK_LIBRARY_DEPENDENCIES TRUE)
nimrtc_apply_options(test_registry_contract LENIENT)
add_test(NAME test_registry_contract
    COMMAND $<TARGET_FILE:test_registry_contract>)
set_tests_properties(test_registry_contract PROPERTIES TIMEOUT 30)
# The target links `nimrtc::web_transport`, whose msquic dependency is a
# runtime DLL on Windows.  Without it the exe fails to load (0xc0000135),
# which `gtest_discover_tests` reports as a build failure.
nimrtc_copy_msquic_dll(test_registry_contract)
# The target links the DTLS seam (and thus the wolfSSL backend), which
# resolves its certificate from disk at DTLS-session setup time.
nimrtc_copy_wolfssl_certs(test_registry_contract)
if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_registry_contract
        PROPERTIES TIMEOUT 30
        DISCOVERY_TIMEOUT 10
        DISCOVERY_MODE PRE_TEST)
endif()

# ---------------------------------------------------------------------------
# ADR-023 — the plugin id contract, enforced by a test rather than by prose.
#
# `docs/adr/ADR-023-plugin-id-naming-contract.md` Decision 7 requires the
# grammar, the rejection behaviour and the macro spelling to be verified by
# `tests/test_plugin_id_contract.cpp` instead of described in a Markdown
# file.  A contract that only exists in prose is not a contract.
#
# The test needs the same link shape as `test_registry_contract` above:
# it drives `register_all_default_plugins()` and then reads every
# registry slot, so it must link every module that appears in the
# unified `kDefaultRegistrars[]` table (the GNU ld archive-order
# rationale is documented on that target).
# ---------------------------------------------------------------------------
add_executable(test_plugin_id_contract test_plugin_id_contract.cpp)
if(WIN32)
    target_link_libraries(test_plugin_id_contract PRIVATE ws2_32)
elseif(APPLE)
    target_link_libraries(test_plugin_id_contract PRIVATE c++ pthread)
else()
    target_link_libraries(test_plugin_id_contract PRIVATE atomic)
endif()
target_link_libraries(test_plugin_id_contract PRIVATE
    # LINK-ORDER CRITICAL — see the note on `test_registry_contract`:
    # `nimrtc_core_objects` holds `pal_default_registrars.cpp.o`, the
    # unified `kDefaultRegistrars[]` table, and its object file must be
    # pulled into the link BEFORE the module archives.
    nimrtc_core_objects
    nimrtc::core
    nimrtc::transport
    nimrtc::ice
    nimrtc::rtp
    nimrtc::sdp
    nimrtc::jb
    nimrtc::audio3a
    nimrtc::bwe
    nimrtc::sched
    nimrtc::dtls_seam
    nimrtc::sctp
    nimrtc::raw_udp
    nimrtc::datachannel
    nimrtc::net_feedback
    nimrtc::web_transport
    nimrtc::session
    GTest::gtest_main)
# The remaining modules from the unified `kDefaultRegistrars[]` table.
# They are gated behind `NIMRTC_MODULE_*` options, so each one is linked
# only when it was actually built.
foreach(_mod opus h264 h265 av1 video_source video_sink video_pipeline
              video_capture audio_rx dtmf srtp vp9 video_bitrate_control
              rd_input rd_qoe video_sync audio_device video_codec_v4l2m2m)
    if(TARGET nimrtc::${_mod})
        target_link_libraries(test_plugin_id_contract PRIVATE nimrtc::${_mod})
    endif()
endforeach()
target_include_directories(test_plugin_id_contract PRIVATE
    "${CMAKE_SOURCE_DIR}/src/core/include"
    "${CMAKE_SOURCE_DIR}/src/plugins/include"
    "${CMAKE_SOURCE_DIR}/src/modules/transport/include"
    "${CMAKE_SOURCE_DIR}/src/modules/dtls/include"
    "${CMAKE_SOURCE_DIR}/src/modules/sctp/include"
    "${CMAKE_SOURCE_DIR}/src/modules/raw_udp/include")
if(WIN32)
    target_compile_definitions(test_plugin_id_contract PRIVATE _WIN32_WINNT=0x0601)
endif()
set_target_properties(test_plugin_id_contract PROPERTIES
    VS_LINK_LIBRARY_DEPENDENCIES TRUE)
nimrtc_apply_options(test_plugin_id_contract LENIENT)
add_test(NAME test_plugin_id_contract
    COMMAND $<TARGET_FILE:test_plugin_id_contract>)
set_tests_properties(test_plugin_id_contract PROPERTIES TIMEOUT 30)
# The target links `nimrtc::web_transport`, whose msquic dependency is a
# runtime DLL on Windows (see the note on `test_registry_contract`).
nimrtc_copy_msquic_dll(test_plugin_id_contract)
# The target links the DTLS seam (and thus the wolfSSL backend), which
# resolves its certificate from disk at DTLS-session setup time.
nimrtc_copy_wolfssl_certs(test_plugin_id_contract)
if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_plugin_id_contract
        PROPERTIES TIMEOUT 30
        DISCOVERY_TIMEOUT 10
        DISCOVERY_MODE PRE_TEST)
endif()

# ---------------------------------------------------------------------------
# TPAL-4 cleanup (v0.11.0) — DTLS seam engine-routing regression test.
#
# Verifies that engine.cpp routes DTLS through the PAL Slice 4 seam
# (IDtlsSessionFactory) via `core::PluginRegistry::get_dtls_session(id)`:
#   1. `cfg.dtls_name == ""` resolves to the built-in wolfSSL factory
#      at id="wolfssl" — source-compat for every v0.10.x caller.
#   2. `cfg.dtls_name = "mock"` resolves to a user-registered
#      MockDtlsSessionFactory and the mock's create()/open() are
#      invoked by the engine (asserted via atomic counters).
#   3. An un-registered `cfg.dtls_name` produces an open() failure
#      with kEngineInternal — no silent fallback to "wolfssl".
#   4. Re-registering under an existing id is last-writer-wins; new
#      ids add monotonically.  Verified through the typed registry
#      slot, the same one the engine uses.
#
# The seam is exercised end-to-end through `MockDtlsSession` (a fresh
# `IDtlsSession` implementation defined in this file).  No real
# wolfSSL handshake is required, so the test stays in the
# sub-second range.
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_dtls_seam test_dtls_seam.cpp)

# ---------------------------------------------------------------------------
# P2 PCM tap test (audio3a pre/post 3A tap, §8.7).
# Verifies round-trip: IAudio3A instance, install counting tap, feed 100 frames,
# assert tap invocation count.
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_audio3a_tap plugins/test_audio3a_tap.cpp)

# ---------------------------------------------------------------------------
# TPAL-5 (v0.11.0) — DataChannel plugin engine-routing regression test.
#
# Verifies that the engine:
#   - Resolves the datachannel plugin via the typed
#     `core::PluginRegistry::get_datachannel(id)` slot (Slice 8 contract).
#   - Returns nullptr from create_data_channel() for unknown factory ids
#     (no silent fallback, matches the DTLS seam from test_dtls_seam).
#   - Forwards the user-supplied set_on_data_message() /
#     set_on_data_state() callbacks to the IDataChannel before its open().
#   - Honours `cfg.datachannel_name = ""` as an explicit disable.
#
# Uses the same `nimrtc_add_engine_test` wiring as test_dtls_seam — # links the engine + every module that has a
# `register_default_plugins()` so the Slice 8 typed slots are populated
# end-to-end.  No network/ICE/DTLS interaction (the test stops at
# create_offer() / create_data_channel() / close()).
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_datachannel_engine test_datachannel_engine.cpp)
# DataChannel engine test waits on ICE/DTLS handshake (~60s) for the
# `DisabledDatachannelNameReturnsNull` case; the per-test default
# TIMEOUT 30 in `nimrtc_add_engine_test()` is too tight.  Bump it
# specifically for this target.
set_tests_properties(test_datachannel_engine PROPERTIES TIMEOUT 120)

# ---------------------------------------------------------------------------
# ADR-017 — engine-side cross-end timeline wiring.
#
# Covers the layer *above* `nimrtc::rtp::SenderReportTracker` (whose own
# arithmetic is covered by `src/modules/rtp/tests/test_timeline.cpp`):
# the feature gate, the SDP `a=extmap` negotiation, and the
# "no Sender Report 鈬?no capture timestamp" invariant.  Uses the "shell"
# transport strategy so no ICE/DTLS handshake is involved; the same
# wiring as `test_datachannel_engine` above.
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_engine_timeline test_engine_timeline.cpp)

# ---------------------------------------------------------------------------
# v1.2.0 M1 (F1 / F6) — the engine's side of the bandwidth loop.
#
# Covers the wiring between the RTCP demux, the net-feedback collector
# and the bandwidth estimator: an inbound Receiver Report reaches the
# collector, the aggregated snapshot reaches `IBwe::on_feedback()`, and
# the bandwidth estimate *moves* under loss.  Before v1.2.0 nothing ever
# fed the estimator, so the target stayed pinned at its initial value.
# Uses the "shell" transport strategy, like `test_engine_timeline` above.
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_engine_net_feedback test_engine_net_feedback.cpp)

# ---------------------------------------------------------------------------
# v1.2.0 (session capability plan X1) — the engine's side of the RTCP
# Extended Report path.
#
# Covers the wiring between the RTCP demux and the XR consumer seam: an
# inbound XR packet (PT 207) reaches the consumer, the decoded RFC 3611
# report blocks are readable by the host, and a non-XR RTCP packet never
# reaches it.  Before v1.2.0 the XR sub-packet was recognised by the
# demultiplexer and dropped.
#
# Shell transport strategy, no ICE/DTLS handshake involved.
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_engine_xr_report test_engine_xr_report.cpp)

# ---------------------------------------------------------------------------
# v1.2.0 (session capability plan X2 / X4 / X5) — the engine's side of the
# RTCP XR / TMMBR plane.
#
# Covers the wiring the wire-format tests cannot:
#   - the offer advertises `a=rtcp-fb:<pt> ccm tmmbr` and
#     `a=rtcp-xr:rcvr-rtt=all stat-summary=loss,jitt` (and does not, when the
#     features are off);
#   - the answer echoes the negotiated subset of both (RFC 3264 §6.1,
#     RFC 3611 §5.2, RFC 5104 §7.2);
#   - an inbound TMMBR clamps the peer's limit, the tightest limit wins,
#     and a tuple about a foreign media source is ignored;
#   - a malformed TMMBR is dropped, not fatal.
#
# Shell transport strategy, no ICE/DTLS handshake involved.
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_engine_tmmbr test_engine_tmmbr.cpp)

# ---------------------------------------------------------------------------
# v1.2.0 (session capability plan X2 / X4 / X5) — the *outbound* RTCP XR /
# TMMBR plane.
#
# Covers the part the wire-format tests cannot: that the engine actually
# puts the packets on the wire and that they carry the right numbers — #   - the XR report (PT 207) carries the Receiver Reference Time block
#     (BT = 4) and the DLRR block (BT = 5) that answers the peer's own
#     report, and only when the peer named the format (RFC 3611 §5.1);
#   - the Statistics Summary block (BT = 6) reports the inbound audio
#     stream and only the field indicators the peer asked for;
#   - the TMMBR (RTPFB, FMT = 3) carries the live bandwidth estimate and
#     is silent unless "ccm tmmbr" was negotiated (RFC 5104 §7.2);
#   - `disable_tmmbr` vetoes the outbound TMMBR;
#   - an inbound TMMBR is answered with exactly one TMMBN (RTPFB, FMT = 4)
#     whose FCI entry names the owner of the bounding tuple.
#
# Driven through a fake ICE transport (the "fake-ice" pattern), so the
# engine's periodic work runs and the outbound datagrams are observable.
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_engine_xr_tmmbr test_engine_xr_tmmbr.cpp)

# ---------------------------------------------------------------------------
# v1.2.0 (audio pipeline, WP-6) — negotiation, payload-type routing and
# SDP completion.
#
# Covers the three things WP-6 changed in the engine:
#   - the offer carries the completed audio m-line (a=ptime / a=maxptime,
#     the Opus a=fmtp, the ssrc-audio-level a=extmap and the per-engine
#     SSRC) — B-14;
#   - a payload type the peer never declared is counted and dropped with
# Video pipeline v2 — C9 / C11: the video payload type is the *negotiated* one.
#
# Covers the two defects the negotiation work closes:
#   - C9: the answer copied the offer's `a=rtpmap:` / `a=fmtp:` lines
#     verbatim, which told the peer we would decode every codec it offered
#     — including the ones NimRTC has no decoder for.  The answer now names
#     exactly the negotiated payload type, and an undecodable codec rejects
#     the media section (port 0) and reports kVideoCodecUnsupported once;
#   - C11: the packet path demultiplexed inbound RTP by a *locally
#     configured* payload type, so a payload type the peer offered but that
#     was never negotiated still reached the video pipeline.  Only the
#     negotiated payload type reaches the receiver now.
#
# The offer side is covered too: the offer names the SENDER's payload type,
# because that is the number the outbound packet path stamps.
#
# Uses the "shell" transport strategy, like `test_engine_audio_state` above.
# ---------------------------------------------------------------------------
if(NIMRTC_MODULE_VIDEO_PIPELINE AND NIMRTC_MODULE_VIDEO_SOURCE
   AND NIMRTC_MODULE_VIDEO_SINK AND NIMRTC_MODULE_H264)
    nimrtc_add_engine_test(test_video_negotiation test_video_negotiation.cpp)
endif()

# ---------------------------------------------------------------------------
#     kAudioPayloadTypeUnknown instead of being decoded — B-4 (defect F-8);
#   - a peer that offers a codec we cannot decode produces
#     kAudioCodecUnsupported exactly once and the audio m-line is rejected
#     — A-9 / spec Part D.
#
# Shell transport strategy, no ICE/DTLS handshake involved.
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_engine_audio_state test_engine_audio_state.cpp)

# ---------------------------------------------------------------------------
# v1.2.0 audio pipeline WP-8 — the RTCP receiver report for the inbound
# audio stream and the audio statistics counters (spec B-12 / B-13).
#
# Shell transport strategy, no ICE/DTLS handshake involved.
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_engine_audio_stats test_engine_audio_stats.cpp)

# ---------------------------------------------------------------------------
# v1.2.0 (plan Track S / S1, design plan DS-1) — the statistics snapshot
# lifecycle: the reading's identity (`snapshot_time_us` / `snapshot_seq`)
# and the interval semantics (`stats_delta_since`).
#
# Shell transport strategy, no ICE/DTLS handshake involved.
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_engine_stats_snapshot test_engine_stats_snapshot.cpp)

# ---------------------------------------------------------------------------
# v1.2.0 (plan Track S / S2) — the per-source inbound RTP statistics
# entries: one entry per inbound SSRC, the receive-side counterpart of
# `VideoStreamStats`.
#
# The flat inbound counters mix every source together, which is wrong
# for simulcast (RFC 5956) and for any multi-source session.  This
# test pins the per-SSRC accounting: the packet / byte / frame counts,
# the ordering of the published list, and the rule that a dropped
# packet is still counted.
#
# Shell transport strategy, no ICE/DTLS handshake involved.
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_engine_inbound_rtp_stats test_engine_inbound_rtp_stats.cpp)

# ---------------------------------------------------------------------------
# v1.2.0 (plan Track S / S4) — the per-stream audio statistics entries:
# the audio counterpart of `VideoStreamStats`.
#
# Shell transport strategy, no ICE/DTLS handshake involved.
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_engine_audio_stream_stats test_engine_audio_stream_stats.cpp)

# ---------------------------------------------------------------------------
# v1.2.0 (plan Track S / S6) — the data-channel statistics surface:
# `Stats::data_channels`, one entry per channel the host opened, with
# the engine's inbound counters and the backend's outbound counters.
#
# Shell transport strategy, no ICE/DTLS handshake involved.
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_engine_datachannel_stats test_engine_datachannel_stats.cpp)

# ---------------------------------------------------------------------------
# v1.2.0 (plan Track S / S5) -- the transport-plane statistics: the ICE
# agent's state and nominated candidate pair, the DTLS session's state
# and role, the SRTP counters and the round-trip time the feedback path
# measured.
#
# The engine is driven through a fake ICE transport and a fake
# network-feedback collector, so every number on the surface is one the
# test placed there -- no handshake, no probe.
#
# The test also reaches the projection's *vocabulary* directly
# (`src/engine/src/engine_transport_stats.hpp`), because the property
# worth pinning down is that the DTLS state names are derived from the
# DTLS module's own names rather than copied from a second table.  That
# header is engine-private; including it here does not make it public.
# ---------------------------------------------------------------------------
add_executable(test_engine_transport_stats test_engine_transport_stats.cpp)
if(WIN32)
    target_link_libraries(test_engine_transport_stats PRIVATE ws2_32)
elseif(APPLE)
    target_link_libraries(test_engine_transport_stats PRIVATE c++ pthread)
else()
    target_link_libraries(test_engine_transport_stats PRIVATE atomic)
endif()
target_link_libraries(test_engine_transport_stats PRIVATE
    nimrtc::engine
    nimrtc::ice
    nimrtc::rtp
    nimrtc::sdp
    nimrtc::jb
    nimrtc::audio3a
    nimrtc::dtls_seam
    nimrtc::sctp
    nimrtc::raw_udp
    nimrtc::transport
    nimrtc::datachannel
    nimrtc::net_feedback
    nimrtc::web_transport
    nimrtc::session
    # The DTLS module's *concrete* library -- the test calls
    # `DtlsSession::state_name()` to prove the projection derives its
    # names from the module's own spelling.  `nimrtc::dtls_seam` carries
    # the seam headers; the concrete library carries the symbol.
    nimrtc::dtls
    GTest::gtest_main)
target_include_directories(test_engine_transport_stats PRIVATE
    "${CMAKE_SOURCE_DIR}/src/core/include"
    "${CMAKE_SOURCE_DIR}/src/plugins/include"
    "${CMAKE_SOURCE_DIR}/src/engine/include"
    "${CMAKE_SOURCE_DIR}/src/engine/src")
if(WIN32)
    target_compile_definitions(test_engine_transport_stats PRIVATE _WIN32_WINNT=0x0601)
endif()
set_target_properties(test_engine_transport_stats PROPERTIES
    VS_LINK_LIBRARY_DEPENDENCIES TRUE)
nimrtc_apply_options(test_engine_transport_stats LENIENT)
add_test(NAME test_engine_transport_stats
    COMMAND $<TARGET_FILE:test_engine_transport_stats>)
set_tests_properties(test_engine_transport_stats PROPERTIES TIMEOUT 90)
if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_engine_transport_stats
        PROPERTIES TIMEOUT 90
        DISCOVERY_TIMEOUT 60)
endif()
nimrtc_copy_wolfssl_certs(test_engine_transport_stats)

# ---------------------------------------------------------------------------
# v1.4 plan N4 / D6 -- the connectivity diagnostics: the gathering
# action's state, the candidate counts by type, the closed failure
# vocabulary, and the TURN transport in use.
#
# The engine is driven through a fake ICE transport whose gathering
# state, candidate list, nominated pair and TURN failure the test
# controls, so every answer on the surface is one the test placed
# there -- no handshake, no STUN server, no network.
# ---------------------------------------------------------------------------
add_executable(test_engine_connectivity_diagnostics
    test_engine_connectivity_diagnostics.cpp)
if(WIN32)
    target_link_libraries(test_engine_connectivity_diagnostics PRIVATE ws2_32)
elseif(APPLE)
    target_link_libraries(test_engine_connectivity_diagnostics PRIVATE c++ pthread)
else()
    target_link_libraries(test_engine_connectivity_diagnostics PRIVATE atomic)
endif()
target_link_libraries(test_engine_connectivity_diagnostics PRIVATE
    nimrtc::engine
    nimrtc::ice
    nimrtc::rtp
    nimrtc::sdp
    nimrtc::jb
    nimrtc::audio3a
    nimrtc::dtls_seam
    nimrtc::sctp
    nimrtc::raw_udp
    nimrtc::transport
    nimrtc::datachannel
    nimrtc::net_feedback
    nimrtc::web_transport
    nimrtc::session
    nimrtc::dtls
    GTest::gtest_main)
target_include_directories(test_engine_connectivity_diagnostics PRIVATE
    "${CMAKE_SOURCE_DIR}/src/core/include"
    "${CMAKE_SOURCE_DIR}/src/plugins/include"
    "${CMAKE_SOURCE_DIR}/src/engine/include"
    "${CMAKE_SOURCE_DIR}/src/engine/src")
if(WIN32)
  target_compile_definitions(test_engine_connectivity_diagnostics PRIVATE
      _WIN32_WINNT=0x0601)
endif()
set_target_properties(test_engine_connectivity_diagnostics PROPERTIES
    VS_LINK_LIBRARY_DEPENDENCIES TRUE)
nimrtc_apply_options(test_engine_connectivity_diagnostics LENIENT)
add_test(NAME test_engine_connectivity_diagnostics
    COMMAND $<TARGET_FILE:test_engine_connectivity_diagnostics>)
set_tests_properties(test_engine_connectivity_diagnostics PROPERTIES TIMEOUT 90)
if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_engine_connectivity_diagnostics
        PROPERTIES TIMEOUT 90
        DISCOVERY_TIMEOUT 60)
endif()
nimrtc_copy_wolfssl_certs(test_engine_connectivity_diagnostics)

# ---------------------------------------------------------------------------
# v1.2.0 audio pipeline WP-9 — the cross-end capture timestamp of an
# inbound audio frame (spec B-17).
#
# Shell transport strategy, no ICE/DTLS handshake involved.
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_engine_capture_timestamp test_engine_capture_timestamp.cpp)

# ---------------------------------------------------------------------------
# v1.2.0 audio pipeline WP-11 -- the engine integration tests (spec V-2):
# the media loopback.
#
#   - loss injection: every N-th packet is dropped; the output cadence
#     stays constant and the concealed-frame counter matches the drop
#     count (spec A-3 / A-4);
#   - in-band FEC: the same drops are reconstructed instead of concealed
#     (spec B-8);
#   - tick-rate independence: 30 Hz and 200 Hz produce the same audio
#     (spec A-1 / O-4);
#   - the real loopback: two engines over 127.0.0.1, engine A sends PCM
#     and engine B decodes it (the direction that used to hand the host
#     the Opus bit-stream instead of PCM -- defect F-1).
#
# The loopback case needs a real UDP bind; when the host forbids it the
# case skips instead of failing (a port restriction is not a media-path
# defect).
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_engine_audio_loopback test_engine_audio_loopback.cpp)

# ---------------------------------------------------------------------------
# Slice g1-gm-srtp-e2e (plan G1) -- the SM4-GCM end-to-end proof at the
# engine level: two NimRTCEngine instances over loopback UDP, ICE + DTLS
# (GmSSL backend) handshake, DTLS-SRTP profile negotiation to the private
# Sm4Gcm id, key install into the "gmssl-sm4" backend, and a byte-identical
# media round-trip observed at the engine's protect/unprotect seam.
#
# The target is registered unconditionally so the default (options-OFF)
# build compiles it; each TEST() case GTEST_SKIPs on its first line naming
# the missing option (the spec's ONLY skip condition).  NIMRTC_HAS_DTLS_GMSSL
# propagates PUBLICly from nimrtc::dtls_seam (linked by
# nimrtc_add_engine_test); NIMRTC_HAS_SRTP_SM4_GCM is PUBLIC on nimrtc::srtp,
# which the engine-test link set does not include -- so link it here.
nimrtc_add_engine_test(test_engine_srtp_sm4gcm_e2e test_engine_srtp_sm4gcm_e2e.cpp)
target_link_libraries(test_engine_srtp_sm4gcm_e2e PRIVATE nimrtc::srtp)

# ---------------------------------------------------------------------------
# v1.2.0 audio pipeline WP-11 -- the send path's two promises (spec V-1):
#
#   - the framing is the engine's business: `send_audio()` accepts any
#     block size and emits exactly one RTP packet per 20 ms frame with
#     a continuous media timestamp (spec B-6, A-7);
#   - no silent loss: an empty buffer, an invalid frame size or an
#     encoder error increments the statistics counter and fires
#     `on_error` (spec A-8).
#
# The engine is driven through a fake ICE transport and a fake DTLS
# session (both registered as plugins), so the send path is reachable
# without a peer.
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_engine_audio_send test_engine_audio_send.cpp)

# ---------------------------------------------------------------------------
# v1.4 D1 (ADR-040) -- the engine's audio-device plane.
#
# The engine resolves the capture / playback device through
# `core::PluginRegistry` (never by naming the module -- Layout
# Invariant 4), opens it, pumps the capture device into `send_audio()`
# on the tick thread, writes the decoded PCM to the playback device,
# and reports the device's *played-out* sample count to the 3A (the AEC
# reference follows the device, not the hand-over).
#
# The device under test is the audio_device module's "synthetic"
# backend: it needs no sound card, so the suite runs on CI.
# ---------------------------------------------------------------------------
if(NIMRTC_MODULE_AUDIO_DEVICE)
nimrtc_add_engine_test(test_engine_audio_device_integration test_engine_audio_device_integration.cpp)
# The engine links the WebTransport seam, which pulls in msquic.dll.
# The DLL must sit next to the .exe before the gtest discovery probe
# runs, or the probe fails with STATUS_DLL_NOT_FOUND (0xC0000135).
nimrtc_copy_msquic_dll(test_engine_audio_device_integration)
endif()

# ---------------------------------------------------------------------------
# The Q5 finding's second defect: the engine kept sending into a dead
# transport.
#
# The 24 h impaired soak found that the ICE consent freshness expired,
# libjuice moved the agent to `failed`, and the engine went on offering
# media at full rate anyway -- 26 627 refused sends ("Send while ICE is
# not connected") in the remaining 21 minutes of the run.  The engine
# noticed the state change and had no path from "the call is dead" to
# "stop the media source".
#
# The test drives the ICE state through a fake transport and asserts
# that the media stops when the transport dies, resumes when it comes
# back, and that the startup phase (before the first successful
# connectivity check) is not mistaken for an outage.
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_engine_ice_send_gate test_engine_ice_send_gate.cpp)

# ---------------------------------------------------------------------------
# The engine's DTLS handshake trace must be a *trace*, not a per-tick line.
#
# The 2026-11-20 Q5 impaired soak printed "DTLS reached Connected" 169 983
# times in 22陆 minutes — 15 % of every log line, projecting to ~2.6 GB for
# one 24 h window.  The guard was on the DTLS *state* rather than on the
# *transition*, and `state() == Connected` holds on every tick for the whole
# life of the connection.
#
# The test pins both halves of the fix: the line is emitted once per
# handshake, while the SRTP install is still retried on every tick (the
# RFC 5764 §4.2 material is only readable once Finished has been
# processed, so the install must be eventual, not lucky).
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_engine_dtls_log_rate test_engine_dtls_log_rate.cpp)

# ---------------------------------------------------------------------------
# The audio send path's allocation budget (remediation Phase 3 §3.5).
#
# The plan asks for "闊抽璺緞 per-packet 鍫嗗垎閰嶆鏁?= 0".  The metric is
# per *packet*, not per call: the host may hand the engine an arbitrary
# block size and the engine accumulates samples until it has a whole
# 20 ms frame.
#
# The measurement needs the global operator new replaced, which is only
# safe in a binary that does not link a sanitizer runtime.  The video
# side of the same criterion lives in the `hotpath_zero_allocs` ctest
# case (the benchmark binary owns that probe), so the two probes never
# meet in one process.
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_engine_audio_alloc test_engine_audio_alloc.cpp)

# ---------------------------------------------------------------------------
# The BWE-linked audio bitrate adaptation.
#
# The engine lowers the audio encoder's bitrate when the bandwidth
# estimate collapses (never below the configured floor) and raises it
# back towards the configured ceiling once the link recovers.  The test
# drives the engine through a fake BWE whose estimate it controls, plus
# a fake codec that records every bitrate the engine pushes into it.
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_engine_audio_bitrate test_engine_audio_bitrate.cpp)

# ---------------------------------------------------------------------------
# v1.1 T1/T2 — engine-side ref_frame <-> capture-ts map.
#
# Covers OUR OWN frames (send_video auto-record + explicit
# record_video_ref_frame), both lookup directions, the T2 age query, and
# the 1024-entry ring eviction. Shell strategy, no ICE/DTLS handshake.
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_engine_ref_frame test_engine_ref_frame.cpp)

# ---------------------------------------------------------------------------
# Embodied-AI P0 / plan G5+E9 — command-to-frame skew on a loopback.
#
# 100 commands each resolve the ref_frame they name; the skew between
# the command instant and the frame's capture instant is sampled through
# the engine's own T2 query and its p99 is asserted against a loopback
# regression bound.  An unknown id must resolve to "absent", not crash.
# Shell strategy, no ICE/DTLS handshake.
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_engine_cmd_frame_skew test_engine_cmd_frame_skew.cpp)

# ---------------------------------------------------------------------------
# v1.2.0 (session capability plan) — the engine's renegotiation surface.
#
# N1 — the engine resolves a pluggable session model through the
#      registry's session slot and drives it only through
#      `plugins::ISession` (no concrete module include in `src/engine/`).
# N2 — `needs_negotiation()` flips on a mutation and clears on the offer.
# N3 — a host-added track grows the media list; an existing mid never moves.
# N4 — a track's direction lands on the m-line.
# N5 / OD-A — a removed track keeps its m-line, marked `inactive`.
# T2 / T3 — a multi-m-line offer is answered one-to-one, per mid.
#
# Shell transport strategy, no ICE/DTLS handshake involved.
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_engine_session test_engine_session.cpp)

# ---------------------------------------------------------------------------
# 2027-01-01 review (2027-01-01-review.md, S1 / A1 / A2) — the answer's
# m-sections line up with the offer's, one to one.
#
# S1 — the mid fallback for a legacy offer (no `a=mid:` at all) is the
#      section *index*; it used to be the section *count*, which gave every
#      mid-less section the same mid.
# A1 — a section the peer rejected (`m=video 0 …`) is answered with port 0,
#      not revived as a live stream on port 9.
# A2 — a section whose type this engine cannot handle is answered rejected
#      instead of being dropped, so the answer keeps the offer's m-line
#      count (RFC 3264 §6.1).
#
# Shell transport strategy, no ICE/DTLS handshake involved.
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_engine_sdp_alignment test_engine_sdp_alignment.cpp)

# ---------------------------------------------------------------------------
# v1.2.0 (session capability plan) — D3 / D4: the RFC 4733 SDP declaration
# and the unknown-payload-type counting semantics.
#
# D3 — a default engine offers no telephone-event line (OD-B), an engine
#      that was asked for DTMF declares `a=rtpmap:<pt> telephone-event/8000`
#      and `a=fmtp:<pt> 0-16` exactly once, and the answer carries the
#      *negotiated* event codes rather than a blind echo of the offer.
# D4 — a negotiated telephone-event payload is decoded and reported, and is
#      NOT counted as an unknown audio payload type; an unnegotiated one
#      still counts as unknown.
#
# The DTMF codec's own wire format is covered by
# `src/modules/dtmf/tests/test_dtmf_codec.cpp`.
#
# Shell transport strategy, no ICE/DTLS handshake involved.
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_engine_dtmf test_engine_dtmf.cpp)

# ---------------------------------------------------------------------------
# v1.4 R1 (redundancy slice) — the RFC 2198 RED payload format, the
# `plugins::IRedundancyCodec` seam, and the SDP write/parse helpers.
#
# test_r1_redundancy      — the RED framing (block headers, timestamp-offset
#                           arithmetic, the corrupt-block negative control),
#                           the seam resolution through the registry, and the
#                           SDP rtpmap/fmtp golden lines (acceptance #1).
# test_r1_redundancy_engine — the engine round-trip: an inbound packet on the
#                           RED payload type is unwrapped and its primary
#                           block reaches the media path; a corrupt redundant
#                           block drops exactly one packet
#                           (redundancy_drops() == 1) — the slice's negative
#                           control.
#
# Both link nimrtc::redundancy directly (Q1-a): referencing
# `redundancy::build_payload` pulls the module's object in, which carries the
# static initialiser that registers the codec under id "red" — so the engine
# tests resolve the seam through the registry.
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_r1_redundancy test_r1_redundancy.cpp)
target_link_libraries(test_r1_redundancy PRIVATE nimrtc::redundancy)

nimrtc_add_engine_test(test_r1_redundancy_engine test_r1_redundancy_engine.cpp)
target_link_libraries(test_r1_redundancy_engine PRIVATE nimrtc::redundancy)

# ---------------------------------------------------------------------------
# v1.4 R2 (FEC slice) — the sender's budget (acceptance #5) plus the
# engine's FEC counters (acceptance #4 / #6).
#
# test_r2_fec_budget pins the budget deterministically at
# `detail::FecState` — the cumulative cap (a group whose repair would push
# the total repair bytes over `fec_overhead_percent` of the protected media
# is dropped whole, 瀹佸彲涓嶅彂) and the pacer clamp (repairs suspend while
# the media alone saturates the scheduler's video pacing window, and the
# actual overhead gauge decays to 0).  It also drives the shell-strategy
# engine: recovery of a dropped media packet counts in `fec_recovered()`
# (acceptance #4 — FEC, not RTX), and FEC is off by default (acceptance #6).
#
# The test drives the engine's implementation header directly, so the
# engine's src/ directory is on its include path (the R4 negotiation test
# sets the same precedent), and links nimrtc::fec (Q1-a): calling
# `nimrtc::fec::register_default_plugins()` in SetUpTestSuite forces
# fec_codec.o into the binary, so the static registrars run and the seam
# resolves the schemes.
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_r2_fec_budget test_r2_fec_budget.cpp)
target_include_directories(test_r2_fec_budget PRIVATE
    "${CMAKE_SOURCE_DIR}/src/engine/src")
target_link_libraries(test_r2_fec_budget PRIVATE nimrtc::fec)

# The R2 *regressions*: four defects that made the FEC slice's advertised
# behaviour unreachable in a real session, none of which the slice's own
# acceptance tests could see -- because they all exercised the FEC state
# in isolation, never through a session with SRTP keys installed, never
# across the 16-bit sequence-number wraparound, and never with a second
# payload type competing for the same number:
#
#   1. FEC under SRTP -- the feature was gated off whenever SRTP was
#      installed, so it never ran in a real session (the SRTP keys land
#      the moment the DTLS handshake completes), and the repair packet
#      left the engine unprotected, so a repair that *was* produced
#      could not be decrypted by the peer;
#   2. the sequence-number wraparound -- the receiver's ring was ordered
#      by the raw 16-bit sequence number, so after the wraparound every
#      new packet sorted to the front and was evicted immediately;
#   3. the FEC / RED payload-type collision -- the derived FEC payload
#      type did not account for the RED payload type, and the receiver's
#      FEC demux runs first, so a RED packet was swallowed as a repair;
#   4. the repair's sequence-number space -- the repair travels on its
#      **own** SSRC, because the SRTP packet-index space is per-SSRC
#      (RFC 3711 3.1): a repair sharing the media SSRC would reuse a
#      number the media stream had already used and be dropped by the
#      peer as a replay.
#
# Same shape as `test_r2_fec_budget`: it drives the engine's
# implementation header directly, so the engine's src/ directory is on
# its include path, and it links nimrtc::fec (Q1-a) so the seam resolves
# the schemes.
# ---------------------------------------------------------------------------
nimrtc_add_engine_test(test_r2_fec_regressions test_r2_fec_regressions.cpp)
target_include_directories(test_r2_fec_regressions PRIVATE
    "${CMAKE_SOURCE_DIR}/src/engine/src")
target_link_libraries(test_r2_fec_regressions PRIVATE nimrtc::fec)

# R3 (the layering model): the encoding-list model and its identity.
# `test_r3_layering_model` drives a three-encoding stream and asserts
# three distinct SSRCs on the wire plus per-encoding statistics;
# `test_r3_layering_identity` asserts the single-encoding path is
# byte-for-byte what it was before (specs/slices/r3-layering-model.md).
nimrtc_add_engine_test(test_r3_layering_model test_r3_layering_model.cpp)
nimrtc_add_engine_test(test_r3_layering_identity test_r3_layering_identity.cpp)

# R4 (the simulcast negotiation): the offer/answer shapes and the
# receive-side layer selection (specs/slices/r4-simulcast-negotiation.md).
# `test_r4_simulcast_negotiation` pins the RFC 8853 offer/answer shapes
# plus the pure negotiation builders; it includes the slice's private
# negotiation header, so the engine's implementation directory is on its
# include path.  `test_r4_layer_selection` drives a two-layer stream
# with the fake BWE and asserts the hysteresis rule, the no-renegotiation
# / no-freeze switch, and the reduced send rate of unrequested layers.
nimrtc_add_engine_test(test_r4_simulcast_negotiation
                       test_r4_simulcast_negotiation.cpp)
target_include_directories(test_r4_simulcast_negotiation PRIVATE
    "${CMAKE_SOURCE_DIR}/src/engine/src")
nimrtc_add_engine_test(test_r4_layer_selection test_r4_layer_selection.cpp)

# R4 (the simulcast **wire signaling**): the `a=rid` / `a=simulcast`
# lines the engine writes into its offer and answer, and the peer's
# `a=simulcast:recv` request it honours.  `test_r4_simulcast_negotiation`
# pins the *shapes* through the SDP module and the pure builders; this
# one runs the engine and reads the SDP it produces, so it can only
# assert what a peer would actually see (specs/slices/r4-simulcast-negotiation.md).
nimrtc_add_engine_test(test_r4_simulcast_signaling
                       test_r4_simulcast_signaling.cpp)

# R5 (the ladder split): a multi-encoding stream's share, divided among
# its encodings by the *same* rule the session split uses
# (specs/slices/r5-ladder-split.md).  The pure split is tested against
# the shared `allocate_bandwidth` function — one rule, not two — plus the
# sum / zero-weight / high→low order / resolution-floor criteria; the
# engine-level case drives the stats wiring with the fake BWE.  The
# split lives in the engine's private headers, so the engine's
# implementation directory is on the include path, exactly as
# `test_r4_simulcast_negotiation` does.
nimrtc_add_engine_test(test_r5_ladder_split test_r5_ladder_split.cpp)
target_include_directories(test_r5_ladder_split PRIVATE
    "${CMAKE_SOURCE_DIR}/src/engine/src"
    # The engine's private headers pulled in through `engine_video_state.hpp`
    # include two modules' public headers that the engine resolves via its
    # own private links (`nimrtc::video_sdp_attributes` /
    # `nimrtc::video_stats`) and `nimrtc_add_engine_test` does not link:
    # `video_codec_config.hpp` → `nimrtc/video_sdp_attributes/*` and
    # `video_stats_bridge.hpp` → `nimrtc/video_stats/*`.  Add their include
    # dirs directly (the modules themselves are already linked).
    "${CMAKE_SOURCE_DIR}/src/modules/video_sdp_attributes/include"
    "${CMAKE_SOURCE_DIR}/src/modules/video_stats/include")

# R6 (the SVC receive): a VP9 SS stream is decoded only up to the
# requested spatial layer — ancestors must decode, higher layers are
# pure waste — and up/down switching does not freeze
# (specs/slices/r6-svc-receive-vp9.md).  `test_r6_svc_receive` pins the
# per-layer decode accounting and the dependency closure (楠屾敹鏍囧噯 1— );
# `test_r6_layer_switch` drives the runtime request knob up and down and
# asserts the decode never resets, no keyframe request fires, and
# `decoded_layer` follows the request (楠屾敹鏍囧噯 3— ).  Both push VP9 RTP
# into the engine's own receiver and read the engine's stats back — the
# gating wrapper the engine installs is the one under test.
nimrtc_add_engine_test(test_r6_svc_receive test_r6_svc_receive.cpp)
nimrtc_add_engine_test(test_r6_layer_switch test_r6_layer_switch.cpp)

# ---------------------------------------------------------------------------
# Fuzz targets + corpus replay driver (P2 hardening, 2026-11-09).
#
# The three `run_*()` entry points (SDP / RTP / video payload) live in
# `tests/fuzz/`.  They are driven two ways:
#
#   - `test_fuzz_replay` replays the committed seed corpus plus a
#     deterministic mutation set.  It runs on every platform and on
#     every commit, so it is the regression floor under the fuzzing
#     effort: a bug libFuzzer finds becomes a seed, and the seed keeps
#     being replayed.
#   - `fuzz_sdp` / `fuzz_rtp` / `fuzz_video_payload` are libFuzzer
#     harnesses, built only with `-DNIMRTC_FUZZING=ON` and a Clang
#     toolchain (see tests/fuzz/CMakeLists.txt).
#
# The DTLS and STUN parsers are deliberately absent: they belong to
# the vendored wolfSSL / libjuice, which carry their own upstream
# fuzzing.  Re-fuzzing them from here would test the vendored code,
# not ours.
# ---------------------------------------------------------------------------
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/fuzz/CMakeLists.txt")
    add_subdirectory(fuzz)
endif()

# ---------------------------------------------------------------------------
# Chrome↔NimRTC DTLS-SRTP interop bridge (tests/wolfssl_dtls/bridge/).
#
# This sub-project is gated by `NIMRTC_BUILD_BRIDGE_TESTS` (off by default)
# because:
#   1. It needs to be run interactively with a real browser (Chrome, Firefox,
#      Safari) — it's not a unit test and CI would always skip it.
#   2. It builds a SECOND standalone wolfSSL (DTLS + SRTP + ECC + AES-GCM)
#      which slows clean-configure times by 1-2 minutes.
#   3. The bridge binary is launched by `run_bridge.py` and lives outside
#      ctest's purview.
#
# Enable with:
#   cmake -B build_msvc -S . -DNIMRTC_BUILD_BRIDGE_TESTS=ON
#   cmake --build build_msvc --target bridge
# ---------------------------------------------------------------------------
if(NIMRTC_BUILD_BRIDGE_TESTS)
    message(STATUS "NIMRTC_BUILD_BRIDGE_TESTS=ON — adding "
                   "tests/wolfssl_dtls/bridge/ (interoperability responder)")
    add_subdirectory(wolfssl_dtls/bridge EXCLUDE_FROM_ALL)
endif()

# ---------------------------------------------------------------------------
# P3 NVENC hardware encoder smoke test.
#
# Talks directly to the NVIDIA Video Codec SDK 13.1 — opens a D3D11 device,
# configures an H.264 session, encodes 30 frames of a synthetic gradient,
# and verifies the output bitstream is valid Annex B (00 00 00 01 prefix
# + IDR NAL unit).  Skipped (ctest code 77) when no NVIDIA GPU / SDK is
# detected; fails with code 1 if NVENC was detected but produced 0 bytes.
#
# Run on any machine with an RTX/Ampere/Hopper card and the driver installed.
# Headers must be downloaded once into the build tree:
#   https://developer.nvidia.com/nvidia-video-codec-sdk
# (Header-only download: video_codec_interface_13.1.15.zip).  The
# FindNVENC.cmake module falls back to nvEncodeAPI64.dll as the import lib
# so the CUDA Toolkit isn't required.
# ---------------------------------------------------------------------------
if(NIMRTC_HW_HAVE_NVENC)
    add_executable(test_nvenc_probe nvenc_probe.cpp)
    target_compile_definitions(test_nvenc_probe PRIVATE NIMRTC_PLUGINS_NVENC_ON=1)
    if(WIN32)
        target_link_libraries(test_nvenc_probe PRIVATE d3d11)
        target_compile_definitions(test_nvenc_probe PRIVATE _WIN32_WINNT=0x0601)
    endif()
    target_include_directories(test_nvenc_probe PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include"
        "${NVENC_INCLUDE_DIR}")
    nimrtc_apply_options(test_nvenc_probe LENIENT)
    # See add_e2e_test() for the rationale on the COMMAND expression.
    add_test(NAME test_nvenc_probe
        COMMAND $<TARGET_FILE:test_nvenc_probe>)
    set_tests_properties(test_nvenc_probe PROPERTIES TIMEOUT 60)

    # ABI probe: auto-detects the correct API / struct version combination.
    add_executable(test_nvenc_abi_probe nvenc_abi_probe.cpp)
    target_compile_definitions(test_nvenc_abi_probe PRIVATE NIMRTC_PLUGINS_NVENC_ON=1)
    if(WIN32)
        target_link_libraries(test_nvenc_abi_probe PRIVATE d3d11)
        target_compile_definitions(test_nvenc_abi_probe PRIVATE _WIN32_WINNT=0x0601)
    endif()
    target_include_directories(test_nvenc_abi_probe PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include"
        "${NVENC_INCLUDE_DIR}")
    nimrtc_apply_options(test_nvenc_abi_probe LENIENT)
    # Not registered with ctest — run manually as: cmake --build --target test_nvenc_abi_probe && build/tests/Debug/test_nvenc_abi_probe.exe
endif()
# ---------------------------------------------------------------------------
# v1.2.0 (video plan F8) - the per-stream bandwidth share rule.
#
# The rule is an engine-private, header-only pure function
# (`src/engine/src/bandwidth_allocation.hpp`).  It is unit tested
# directly - no engine, no transport, no clock - because that is the
# shape the rule has: a pure function of (estimate, demand list).
#
# The test therefore compiles the engine's *private* header directory
# into its include path.  That directory is not installed and is not on
# the public surface (constraint L4); adding it here does not make it
# public, it only lets the unit test see the function.
# ---------------------------------------------------------------------------
add_executable(test_bandwidth_allocation test_bandwidth_allocation.cpp)
target_link_libraries(test_bandwidth_allocation PRIVATE
    nimrtc::core
    GTest::gtest_main)
target_include_directories(test_bandwidth_allocation PRIVATE
    "${CMAKE_SOURCE_DIR}/src/core/include"
    "${CMAKE_SOURCE_DIR}/src/engine/src")
if(WIN32)
    target_compile_definitions(test_bandwidth_allocation PRIVATE _WIN32_WINNT=0x0601)
endif()
nimrtc_apply_options(test_bandwidth_allocation LENIENT)
add_test(NAME test_bandwidth_allocation
    COMMAND $<TARGET_FILE:test_bandwidth_allocation>)
set_tests_properties(test_bandwidth_allocation PROPERTIES TIMEOUT 30)
if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_bandwidth_allocation
        PROPERTIES TIMEOUT 30
        DISCOVERY_TIMEOUT 60)
endif()

# ---------------------------------------------------------------------------
# ADR-025 Decision 4 — the engine's RTP packet builder.
#
# The engine's outbound RTP packets are built in exactly one place
# (`src/engine/src/rtp_packetizer.cpp`), so that the engine's exemption
# from Layout Invariant 4 has a visible boundary.  The test exercises the
# `detail::RtpPacketizer` collaborator directly — no engine, no
# transport, no clock — because that is the shape it has: a pure
# function of a packet description.
#
# The reference is the *RTP module's own* builder: the test asserts that
# the collaborator produces byte-for-byte what `rtp::PacketBuilder`
# produces, and that the collaborator's abs-send-time encoder produces
# what `rtp::encode_abs_send_time_24` produces.  A refactor of this
# shape fails silently otherwise.
#
# The test compiles the engine's *private* header directory into its
# include path, exactly as `test_bandwidth_allocation` does.  That
# directory is not installed and is not on the public surface
# (constraint L4).
# ---------------------------------------------------------------------------
add_executable(test_rtp_packetizer
    test_rtp_packetizer.cpp
    # The TU under test, compiled straight into the test.  The
    # collaborator is engine-private and the test is its unit test, so
    # pulling the object in directly is both simpler and more precise
    # than linking the whole engine library (which would drag in the
    # transport stack, the DTLS backend and the default-registrar
    # table, none of which the test touches).
    "${CMAKE_SOURCE_DIR}/src/engine/src/rtp_packetizer.cpp")
target_link_libraries(test_rtp_packetizer PRIVATE
    nimrtc::core
    nimrtc::rtp
    GTest::gtest_main)
target_include_directories(test_rtp_packetizer PRIVATE
    "${CMAKE_SOURCE_DIR}/src/core/include"
    "${CMAKE_SOURCE_DIR}/src/engine/src")
if(WIN32)
    target_compile_definitions(test_rtp_packetizer PRIVATE _WIN32_WINNT=0x0601)
endif()
nimrtc_apply_options(test_rtp_packetizer LENIENT)
add_test(NAME test_rtp_packetizer
    COMMAND $<TARGET_FILE:test_rtp_packetizer>)
set_tests_properties(test_rtp_packetizer PROPERTIES TIMEOUT 30)
if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_rtp_packetizer
        PROPERTIES TIMEOUT 30
        DISCOVERY_TIMEOUT 10)
endif()

# ---------------------------------------------------------------------------
# v1.4 plan A3 — the engine's RTCP plane (`detail::RtcpProcessor`).
#
# The RTCP behaviour used to be spread over four engine translation
# units with no named owner, and it could not be tested without a whole
# `NimRTCEngine` (ICE + DTLS + SRTP).  It is now a collaborator whose
# dependencies are injected, so the plane is driven directly here: no
# engine, no transport, no crypto, and a *virtual* clock so the report
# cadences are exercised without sleeping.
#
# The test asserts the promises the slice specification enumerates — # one test per promise — because a mechanical move fails in exactly one
# way: a promise that was true of the old code quietly stops being true
# of the new code, and nothing notices because the code still looks
# right.
#
# Where the test checks the *bytes*, it checks them against the `rtp`
# module's own builders and parsers: the module is the reference, the
# collaborator is the thing under test.  The same shape
# `test_rtp_packetizer` uses for the outbound half.
#
# The test compiles the engine's *private* header directory into its
# include path (constraint L4).
# ---------------------------------------------------------------------------
add_executable(test_rtcp_processor
    test_rtcp_processor.cpp
    # The TU under test, compiled straight into the test — the
    # collaborator is engine-private and the test is its unit test.
    "${CMAKE_SOURCE_DIR}/src/engine/src/rtcp_processor.cpp")
target_link_libraries(test_rtcp_processor PRIVATE
    nimrtc::core
    nimrtc::rtp
    GTest::gtest_main)
target_include_directories(test_rtcp_processor PRIVATE
    "${CMAKE_SOURCE_DIR}/src/core/include"
    "${CMAKE_SOURCE_DIR}/src/engine/src")
if(WIN32)
    target_compile_definitions(test_rtcp_processor PRIVATE _WIN32_WINNT=0x0601)
endif()
nimrtc_apply_options(test_rtcp_processor LENIENT)
add_test(NAME test_rtcp_processor
    COMMAND $<TARGET_FILE:test_rtcp_processor>)
set_tests_properties(test_rtcp_processor PROPERTIES TIMEOUT 30)
if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_rtcp_processor
        PROPERTIES TIMEOUT 30
        DISCOVERY_TIMEOUT 10)
endif()

# ---------------------------------------------------------------------------
# v1.4 plan A1 (ADR-025 Decision 4) — the engine's video plane.
#
# The video plane's *orchestration* used to live in `engine_media.cpp`,
# in a 1329-line function that created and wired ten unrelated
# subsystems in one body.  It now lives in `detail::VideoPipeline`
# (`src/engine/src/video_pipeline.hpp`), whose dependencies are
# *injected*: the plugin slots are borrowed and the engine-level actions
# arrive as narrow callables.
#
# The test drives that collaborator directly — with fakes for the video
# plugin seams — because that is the shape it has: a unit-testable
# object with no engine, no ICE, no DTLS and no crypto behind it.  It
# asserts one promise per test, so a promise that silently stopped
# being true fails loudly instead of failing somewhere else.
#
# The collaborator's TU is compiled straight into the test (the same
# shape `test_rtcp_processor` uses), and the test compiles the engine's
# *private* header directory into its include path (constraint L4).
# ---------------------------------------------------------------------------
add_executable(test_engine_video_pipeline
    test_engine_video_pipeline.cpp
    # The TU under test, compiled straight into the test — the
    # collaborator is engine-private and the test is its unit test.
    "${CMAKE_SOURCE_DIR}/src/engine/src/video_pipeline.cpp"
    # The collaborator's collaborators: the three policy/resolution
    # helpers it calls into, and the feedback guard its `VideoState`
    # holds by value.  They are engine-private TUs as well, so they
    # are compiled here rather than pulled in from the engine library
    # (which would drag the whole engine in).
    "${CMAKE_SOURCE_DIR}/src/engine/src/engine_device_policy.cpp"
    "${CMAKE_SOURCE_DIR}/src/engine/src/engine_render_policy.cpp"
    "${CMAKE_SOURCE_DIR}/src/engine/src/engine_feedback_guard.cpp")
target_link_libraries(test_engine_video_pipeline PRIVATE
    nimrtc::core
    nimrtc::plugins
    # The `nimrtc::video_frame` module: the collaborator's TU includes
    # `<nimrtc/video_frame/frame.hpp>` (the concrete pixel-storage
    # types), and the test builds a decoded frame with them.
    nimrtc::video_frame
    # The video SDP-attribute module: the collaborator's TU pulls in
    # the engine's codec-config header, which names the fmtp parsers.
    nimrtc::video_sdp_attributes
    # The RTP module: the collaborator's TU pulls in the engine's
    # scratch buffers (`engine_scratch.hpp`), and that header names
    # `rtp::RtcpBlock` for the RTCP-demux scratch.  The module's
    # headers are needed; its implementation is not.
    nimrtc::rtp
    GTest::gtest_main)
target_include_directories(test_engine_video_pipeline PRIVATE
    "${CMAKE_SOURCE_DIR}/src/core/include"
    "${CMAKE_SOURCE_DIR}/src/plugins/include"
    "${CMAKE_SOURCE_DIR}/src/engine/include"
    "${CMAKE_SOURCE_DIR}/src/engine/src")
if(WIN32)
    target_compile_definitions(test_engine_video_pipeline PRIVATE _WIN32_WINNT=0x0601)
endif()
# The video-quality counters are an *optional* module, and the bridge
# that reaches them (`video_stats_bridge.hpp`) compiles to no-ops when
# it is absent.  The engine's `VideoState` embeds that bridge **by
# value**, so the layout of `VideoState` differs between the two
# configurations — the test and the collaborator must agree on it, or
# the object layout is undefined.
#
# So the test follows the engine: when the module is active, the test
# links it and carries the same definition the engine carries.
if(NIMRTC_MODULE_VIDEO_STATS AND TARGET nimrtc::video_stats)
    target_link_libraries(test_engine_video_pipeline PRIVATE nimrtc::video_stats)
    target_compile_definitions(test_engine_video_pipeline PRIVATE
        NIMRTC_HAS_VIDEO_STATS=1)
endif()
nimrtc_apply_options(test_engine_video_pipeline LENIENT)
add_test(NAME test_engine_video_pipeline
    COMMAND $<TARGET_FILE:test_engine_video_pipeline>)
set_tests_properties(test_engine_video_pipeline PROPERTIES TIMEOUT 30)
if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_engine_video_pipeline
        PROPERTIES TIMEOUT 30
        DISCOVERY_TIMEOUT 10)
endif()

# ---------------------------------------------------------------------------
# A2 (v1-audio-pipeline-collaborator) — the audio plane's orchestrator,
# `detail::AudioPipeline`.
#
# The slice moved the audio plane's *behaviour* out of the engine and into
# an engine-private collaborator (`src/engine/src/audio_pipeline.cpp`), and
# the move was mechanical.  The test drives that collaborator directly — # with fakes for the audio plugin seams and narrow callables for the
# engine-level actions it borrows — because that is the shape it has: a
# unit-testable object with no engine, no ICE, no DTLS and no crypto
# behind it.  It asserts one promise per test (B-16 init resolution, the
# A-8 loss counters, the five send_audio judgment criteria, the render
# clock's capture instant, the BWE share rule and the peer-wins clamp,
# the statistics projection), so a promise that silently stopped being
# true fails loudly instead of failing somewhere else.
#
# The collaborator's TU is compiled straight into the test, along with its
# two engine-private collaborators: the outbound RTP packetizer (whose
# single naming site ADR-025 Decision 4 pins to `rtp_packetizer.cpp`) and
# the audio bitrate-ceiling resolver.  As with the A1 test, the engine's
# *private* header directory is on the include path (constraint L4).
# ---------------------------------------------------------------------------
add_executable(test_engine_audio_pipeline
    test_engine_audio_pipeline.cpp
    # The TU under test, compiled straight into the test — the
    # collaborator is engine-private and the test is its unit test.
    "${CMAKE_SOURCE_DIR}/src/engine/src/audio_pipeline.cpp"
    # The collaborator's collaborators: the outbound RTP packetizer
    # (ADR-025 Decision 4: `rtp::PacketBuilder` is named only there) and
    # the audio bitrate-ceiling resolver.  They are engine-private TUs
    # as well, so they are compiled here rather than pulled in from the
    # engine library (which would drag the whole engine in).
    "${CMAKE_SOURCE_DIR}/src/engine/src/rtp_packetizer.cpp"
    "${CMAKE_SOURCE_DIR}/src/engine/src/engine_audio_bitrate_ceiling.cpp")
target_link_libraries(test_engine_audio_pipeline PRIVATE
    nimrtc::core
    nimrtc::plugins
    # The `nimrtc::audio3a` module: the collaborator's TU includes
    # `<nimrtc/audio3a/audio3a.hpp>` (the concrete `NullAudio3A` fallback
    # it installs when no 3A plugin answers, and the `audio3a::Config` it
    # derives from the engine's PCM format).  The test asserts on the
    # fallback's presence through the type-erased handle.
    nimrtc::audio3a
    # The RTP module: the collaborator's TU pulls in the engine's scratch
    # buffers and timeline state (`engine_scratch.hpp`,
    # `engine_timeline_state.hpp`), both of which name `rtp::` types for
    # the RTCP-demux scratch and the Sender-Report tracker.
    nimrtc::rtp
    # The `nimrtc::video_frame` module: `engine_scratch.hpp` embeds the
    # concrete `VideoFrameBufferPool` the frame pool aliases, so the
    # fixture's `ScratchBuffers` member needs the module's types.
    nimrtc::video_frame
    GTest::gtest_main)
target_include_directories(test_engine_audio_pipeline PRIVATE
    "${CMAKE_SOURCE_DIR}/src/core/include"
    "${CMAKE_SOURCE_DIR}/src/plugins/include"
    "${CMAKE_SOURCE_DIR}/src/engine/include"
    "${CMAKE_SOURCE_DIR}/src/engine/src")
if(WIN32)
    target_compile_definitions(test_engine_audio_pipeline PRIVATE _WIN32_WINNT=0x0601)
endif()
nimrtc_apply_options(test_engine_audio_pipeline LENIENT)
add_test(NAME test_engine_audio_pipeline
    COMMAND $<TARGET_FILE:test_engine_audio_pipeline>)
set_tests_properties(test_engine_audio_pipeline PROPERTIES TIMEOUT 30)
if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_engine_audio_pipeline
        PROPERTIES TIMEOUT 30
        DISCOVERY_TIMEOUT 10)
endif()

# ---------------------------------------------------------------------------
# WP-A (remote-desktop plan A1 / E1) — the decoded-frame delivery-path
# rule and the frozen capture-capability semantics.
#
# Both rules are engine-private, header-only pure functions in
# `src/engine/src/video_render_path.hpp`:
#
#   - `decide_video_render_path()` — GPU surface vs. CPU staging vs.
#     incompatible, from (decoder zero-copy, sink GPU, sink CPU);
#   - `check_capture_capabilities()` — whether a requested capture
#     configuration is supported by the device's advertised
#     capabilities.
#
# They are unit tested directly - no engine, no transport, no clock -
# because that is the shape the rules have.  The test also pins the
# graceful-sink contract: a third-party sink that implements only one of
# the two delivery paths keeps working, and the rule routes it to the
# side that exists.
#
# The test compiles the engine's *private* header directory into its
# include path, exactly as `test_bandwidth_allocation` does.  That
# directory is not installed and is not on the public surface
# (constraint L4).
# ---------------------------------------------------------------------------
add_executable(test_video_render_path test_video_render_path.cpp)
target_link_libraries(test_video_render_path PRIVATE
    nimrtc::core
    nimrtc::plugins
    GTest::gtest_main)
target_include_directories(test_video_render_path PRIVATE
    "${CMAKE_SOURCE_DIR}/src/core/include"
    "${CMAKE_SOURCE_DIR}/src/plugins/include"
    "${CMAKE_SOURCE_DIR}/src/engine/src")
if(WIN32)
    target_compile_definitions(test_video_render_path PRIVATE _WIN32_WINNT=0x0601)
endif()
nimrtc_apply_options(test_video_render_path LENIENT)
add_test(NAME test_video_render_path
    COMMAND $<TARGET_FILE:test_video_render_path>)
set_tests_properties(test_video_render_path PROPERTIES TIMEOUT 30)
if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_video_render_path
        PROPERTIES TIMEOUT 30
        DISCOVERY_TIMEOUT 10)
endif()

# ---------------------------------------------------------------------------
# Architecture-remediation Phase 0.3 — the hot-path performance baseline.
#
# Phase 3 ("娑堥櫎鐑矾寰勪笂鐨勫垎閰嶄笌鎷疯礉") needs a number to compare against,
# and §0.3 asks for three of them: `send_video()` at 1080p30 (per-call
# heap allocations + CPU), `tick()` (p99), and the scheduler under load
# (`drain_with()` vs. a concurrent `enqueue()`).
#
# `bench_engine_hotpath` produces those three as a JSON document on
# stdout.  It is deliberately NOT a ctest case: the numbers are
# machine-dependent, so a threshold assertion would be a flaky test
# rather than a measurement.  `tools/benchmark_hotpath.py` is the
# wrapper that captures a run into `build/` and compares two of them.
#
# The link set is the engine one (the same modules
# `nimrtc_add_engine_test` links) plus the scheduler module, because the
# benchmark drives the "strict_priority" scheduler directly through the
# registry.
# ---------------------------------------------------------------------------
add_executable(bench_engine_hotpath bench_engine_hotpath.cpp)
if(WIN32)
    target_link_libraries(bench_engine_hotpath PRIVATE ws2_32)
elseif(APPLE)
    target_link_libraries(bench_engine_hotpath PRIVATE c++ pthread)
else()
    target_link_libraries(bench_engine_hotpath PRIVATE atomic)
endif()
target_link_libraries(bench_engine_hotpath PRIVATE
    nimrtc::engine
    nimrtc::core
    nimrtc::plugins
    nimrtc::ice
    nimrtc::rtp
    nimrtc::sdp
    nimrtc::jb
    nimrtc::audio3a
    nimrtc::dtls_seam
    nimrtc::sctp
    nimrtc::raw_udp
    nimrtc::transport
    nimrtc::datachannel
    nimrtc::net_feedback
    nimrtc::web_transport
    nimrtc::session
    nimrtc::sched
    nimrtc::h264
    nimrtc::video_source
    nimrtc::video_sink
    nimrtc::video_pipeline)
target_include_directories(bench_engine_hotpath PRIVATE
    "${CMAKE_SOURCE_DIR}/src/core/include"
    "${CMAKE_SOURCE_DIR}/src/plugins/include"
    "${CMAKE_SOURCE_DIR}/src/engine/include")
if(WIN32)
    target_compile_definitions(bench_engine_hotpath PRIVATE _WIN32_WINNT=0x0601)
endif()
set_target_properties(bench_engine_hotpath PROPERTIES
    VS_LINK_LIBRARY_DEPENDENCIES TRUE)
nimrtc_apply_options(bench_engine_hotpath LENIENT)
# The wolfSSL certs are copied because the engine links the DTLS seam.
nimrtc_copy_wolfssl_certs(bench_engine_hotpath)

# ---------------------------------------------------------------------------
# The capture / encode micro-benchmark (remote-desktop plan J5).
#
# The plan's M1 exit criterion is written in terms of *numbers*, and three
# of them have never been measured: the capture rate (frames/s per
# megapixel), the encode cost (ms per frame, per backend class, per
# resolution) and the per-frame CPU budget of the §B.6 table (capture ->
# convert -> scale -> encode -> packetize).
#
# `bench_capture_encode` produces those three as a JSON document on stdout.
# It is deliberately NOT a ctest case: every number in it is
# machine-dependent, so a threshold assertion would be a flaky test rather
# than a measurement.  `tools/benchmark_capture_encode.py` is the wrapper
# that captures a run into `build/` and writes the committed artifact.
#
# The link set is the engine one plus the capture module (the benchmark
# drives the portable synthetic capture device through the engine's pump).
# ---------------------------------------------------------------------------
if(TARGET nimrtc::video_capture)
    add_executable(bench_capture_encode bench/bench_capture_encode.cpp)
    if(WIN32)
        target_link_libraries(bench_capture_encode PRIVATE ws2_32)
    elseif(APPLE)
        target_link_libraries(bench_capture_encode PRIVATE c++ pthread)
    else()
        target_link_libraries(bench_capture_encode PRIVATE atomic)
    endif()
    target_link_libraries(bench_capture_encode PRIVATE
        nimrtc::engine
        nimrtc::core
        nimrtc::plugins
        nimrtc::ice
        nimrtc::rtp
        nimrtc::sdp
        nimrtc::jb
        nimrtc::audio3a
        nimrtc::dtls_seam
        nimrtc::sctp
        nimrtc::raw_udp
        nimrtc::transport
        nimrtc::datachannel
        nimrtc::net_feedback
        nimrtc::web_transport
        nimrtc::session
        nimrtc::h264
        nimrtc::video_source
        nimrtc::video_sink
        nimrtc::video_pipeline
        nimrtc::video_capture)
    target_include_directories(bench_capture_encode PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include"
        "${CMAKE_SOURCE_DIR}/src/plugins/include"
        "${CMAKE_SOURCE_DIR}/src/engine/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_capture/include")
    if(WIN32)
        target_compile_definitions(bench_capture_encode PRIVATE _WIN32_WINNT=0x0601)
    endif()
    set_target_properties(bench_capture_encode PROPERTIES
        VS_LINK_LIBRARY_DEPENDENCIES TRUE)
    nimrtc_apply_options(bench_capture_encode LENIENT)
    nimrtc_copy_wolfssl_certs(bench_capture_encode)
endif()

# ---------------------------------------------------------------------------
# The saturated-link benchmark (v1.2 plan item E6).
#
# The plan's evidence table says "adaptive bitrate survives congestion"
# is unproven because there is "no measurement on a **saturated** link".
# `bench_saturation` closes that gap: it drives the *shipped* bandwidth
# estimator (`nimrtc::bwe`), the *shipped* token-bucket pacer
# (`nimrtc::pacing`) and the *shipped* resolution ladder
# (`nimrtc::video_bitrate_control`) against a real UDP socket pair whose
# capacity is enforced by a token bucket — so the congestion is a real
# loss of real packets, and the estimator's real loss path is what
# reacts.
#
# It is deliberately NOT a ctest case: every number in it is
# machine-dependent (the loopback's real RTT and the host's real
# scheduling jitter), so a threshold assertion would be a flaky test
# rather than a measurement.  `tools/benchmark_saturation.py` is the
# wrapper that captures a run into `build/` and asserts the run's
# *invariants* (the ladder steps down, it settles, it recovers).
#
# The link set is deliberately small: the benchmark drives the three
# modules under test directly, so it does not need the engine.
# ---------------------------------------------------------------------------
if(TARGET nimrtc::bwe AND TARGET nimrtc::pacing AND TARGET nimrtc::video_bitrate_control)
    add_executable(bench_saturation bench/bench_saturation.cpp)
    if(WIN32)
        target_link_libraries(bench_saturation PRIVATE ws2_32)
    elseif(APPLE)
        target_link_libraries(bench_saturation PRIVATE c++ pthread)
    else()
        target_link_libraries(bench_saturation PRIVATE atomic)
    endif()
    target_link_libraries(bench_saturation PRIVATE
        nimrtc::core
        nimrtc::plugins
        nimrtc::bwe
        nimrtc::pacing
        nimrtc::video_bitrate_control)
    target_include_directories(bench_saturation PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include"
        "${CMAKE_SOURCE_DIR}/src/plugins/include")
    if(WIN32)
        target_compile_definitions(bench_saturation PRIVATE _WIN32_WINNT=0x0601)
    endif()
    set_target_properties(bench_saturation PROPERTIES
        VS_LINK_LIBRARY_DEPENDENCIES TRUE)
    nimrtc_apply_options(bench_saturation LENIENT)
endif()

# ---------------------------------------------------------------------------
# The G2 control-plane benchmark (v1.2 plan item **E6**, remote-desktop
# plan **G2**).
#
# `bench_saturation` above proves that the *media* path degrades
# gracefully under a saturated link.  This one proves the other half of
# the G2 criterion: that the **control** path is NOT starved by that
# same saturation.
#
# Unlike `bench_saturation` (which drives three modules directly), this
# benchmark drives **two real engines** over **real UDP sockets**:
#
#   - the control plane is the *shipped* `raw-udp-arq` stack with its
#     *shipped* selective-repeat ARQ, reached through the engine's
#     `kRawUdp` control transport, and its peer address travels in the
#     SDP exchange as `a=x-nimrtc-control:<host:port>`;
#   - the media plane is the *shipped* video pipeline sending real RTP
#     over its *own* socket, whose receiving side enforces a
#     token-bucket capacity (a datagram arriving with an empty bucket is
#     dropped — a real loss of real packets);
#   - the two planes therefore ride **different 5-tuples**, which is
#     exactly what G2 buys.
#
# It is deliberately NOT a ctest case: the numbers are machine-dependent
# (the loopback's real RTT and the host's real scheduling jitter), so a
# threshold assertion would be a flaky test rather than a measurement.
# `tools/benchmark_control_saturation.py` is the wrapper that captures
# the run into `build/` and asserts the run's *invariants* (the media
# path really was saturated, the control p99 really was inside the
# profile's budget, and the two stacks really did ride different
# 5-tuples).
# ---------------------------------------------------------------------------
if(TARGET nimrtc::engine AND TARGET nimrtc::raw_udp AND TARGET nimrtc::transport)
    add_executable(bench_control_saturation bench/bench_control_saturation.cpp)
    if(WIN32)
        target_link_libraries(bench_control_saturation PRIVATE ws2_32 winmm)
    elseif(APPLE)
        target_link_libraries(bench_control_saturation PRIVATE c++ pthread)
    else()
        target_link_libraries(bench_control_saturation PRIVATE atomic)
    endif()
    target_link_libraries(bench_control_saturation PRIVATE
        nimrtc::engine
        # The PAL Slice 2 kDefaultRegistrars[] table references every
        # concrete module's register_default_plugins() symbol, so the
        # engine's open() → register_all_default_plugins() chain needs
        # all of them linked.  Same set as nimrtc_add_engine_test().
        nimrtc::ice
        nimrtc::rtp
        nimrtc::sdp
        nimrtc::jb
        nimrtc::audio3a
        nimrtc::dtls_seam
        nimrtc::sctp
        nimrtc::raw_udp
        nimrtc::transport
        nimrtc::datachannel
        nimrtc::net_feedback
        nimrtc::web_transport
        nimrtc::session)
    target_include_directories(bench_control_saturation PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include"
        "${CMAKE_SOURCE_DIR}/src/plugins/include"
        "${CMAKE_SOURCE_DIR}/src/engine/include")
    if(WIN32)
        target_compile_definitions(bench_control_saturation PRIVATE _WIN32_WINNT=0x0601)
    endif()
    set_target_properties(bench_control_saturation PROPERTIES
        VS_LINK_LIBRARY_DEPENDENCIES TRUE)
    nimrtc_apply_options(bench_control_saturation LENIENT)
    nimrtc_copy_msquic_dll(bench_control_saturation)
endif()

# ---------------------------------------------------------------------------
# The zero-copy *seam* probe (remote-desktop M1).
#
# `bench_capture_encode` proves the *capture* side of the zero-copy claim
# (`bytes_copied == 0` on the DXGI / WGC GPU path).  This probe answers
# the other half — what the hardware encoder actually accepts on its
# DirectX input path — because the answer decides the *shape* of the
# capture → encoder seam:
#
#   - an NV12 texture on the encoder's own D3D11 device,
#   - a BGRA texture on the encoder's own device (the shape the capture
#     device produces), and
#   - an NV12 texture on a *different* device (the shape a plain
#     "hand the texture across" seam would produce).
#
# It is NOT a ctest case: it is a measurement whose numbers are
# machine- and driver-dependent, and every case answers "accepted" or
# "refused" rather than asserting a threshold.
# ---------------------------------------------------------------------------
if(TARGET nimrtc::nvcodec AND WIN32)
    add_executable(bench_zc_seam bench/bench_zc_seam.cpp)
    set_target_properties(bench_zc_seam PROPERTIES
        VS_LINK_LIBRARY_DEPENDENCIES TRUE)
    target_link_libraries(bench_zc_seam PRIVATE
        nimrtc::nvcodec
        nimrtc::video_frame
        nimrtc::core
        nimrtc::plugins
        d3d11)
    target_include_directories(bench_zc_seam PRIVATE
        "${CMAKE_SOURCE_DIR}/src/core/include"
        "${CMAKE_SOURCE_DIR}/src/plugins/include"
        "${CMAKE_SOURCE_DIR}/src/modules/video_frame/include"
        "${CMAKE_SOURCE_DIR}/src/modules/nvcodec/include")
    target_compile_definitions(bench_zc_seam PRIVATE
        NIMRTC_PLUGINS_NVENC_ON=1
        _WIN32_WINNT=0x0A00)
    nimrtc_apply_options(bench_zc_seam LENIENT)
endif()

# ---------------------------------------------------------------------------
# The zero-allocation regression gate.
#
# The benchmark itself is NOT a ctest case (see the comment above): the
# timing numbers are machine-dependent.  The *allocation* count is not — # it is exact, and the engine runs no background threads in the "shell"
# profile, so every allocation counted during the measured region belongs
# to the `send_video()` call itself.
#
# Architecture-remediation Phase 3 §3.5 requires `send_video()` at
# 1080p30 to perform **zero** heap allocations per call.  This case turns
# that requirement into a gate: `--assert-zero-allocs` makes the process
# exit non-zero when the count is not zero.
#
# The frame count is small on purpose: 300 frames at 1080p is a couple of
# seconds, and the allocation count does not depend on how many frames are
# measured.
# ---------------------------------------------------------------------------
if(NIMRTC_BUILD_TESTS)
    add_test(NAME hotpath_zero_allocs
             COMMAND bench_engine_hotpath
                     --width 1920 --height 1080
                     --frames 300 --warmup 60
                     --assert-zero-allocs)
    set_tests_properties(hotpath_zero_allocs PROPERTIES
        TIMEOUT 300
        LABELS "performance;hotpath"
        # Exit code 77 means "skipped" (ctest's convention).  A
        # sanitizer build cannot install the benchmark's allocation
        # probe -- the sanitizer runtime owns the global `operator new`
        # -- so the gate reports itself as not run instead of failed.
        SKIP_RETURN_CODE 77)
endif()

# ---------------------------------------------------------------------------
# Architecture-remediation Phase 4.2e — dead-module guard.
#
# D2's principle: "either wire it in, or delete it."  A module with a
# complete implementation, passing unit tests, and no path from the
# composition root is the worst state — it manufactures the illusion
# that a feature exists.
#
# `tools/check_dead_modules.py` reads the CMake dependency graph and the
# plugin registrar table and fails when a module under `src/modules/`
# has no non-test consumer reachable from the engine / the shipped
# examples.
#
# The check is registered as a ctest case (rather than only as a CI step)
# so that a developer sees it next to the other gates, and so that
# `ctest` alone is enough to catch the regression.  It is skipped (not
# failed) when no Python interpreter is available, because the check is
# a build-graph audit, not a runtime behaviour — a missing interpreter
# must not turn into a red build on a machine that has no Python.
# ---------------------------------------------------------------------------
if(NIMRTC_BUILD_TESTS)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME test_dead_modules
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tools/check_dead_modules.py"
                         --repo-root "${CMAKE_SOURCE_DIR}")
        set_tests_properties(test_dead_modules PROPERTIES
            TIMEOUT 120
            LABELS "architecture;guard")
    else()
        message(STATUS
            "Python3 interpreter not found — skipping the dead-module guard "
            "(tools/check_dead_modules.py).  CI runs it as a dedicated step.")
    endif()
endif()

# ---------------------------------------------------------------------------
# The merge-gate guard.
#
# The repository's merge gate is a GitHub Ruleset, and it demands a list
# of required status checks.  That list and the set of checks the CI
# workflows actually produce drift apart, and the drift is invisible
# until it blocks a merge:
#
#   * a required check that no workflow produces blocks every merge,
#     forever, with nothing to fix from the PR page;
#   * a check the matrix produces but the gate does not require costs
#     runner time and catches nothing.
#
# `tools/check_ci_ruleset.py` compares `.github/rulesets/protect-main.json`
# against the workflows and fails when the two sets differ.  It needs no
# build and no network, so it runs on every push.
#
# Registered as a ctest case for the same reason as the dead-module
# guard: a developer sees it next to the other gates, and `ctest` alone
# is enough to catch the regression.  It is skipped (not failed) when no
# Python interpreter is available -- a missing interpreter must not turn
# into a red build on a machine that has no Python.
# ---------------------------------------------------------------------------
if(NIMRTC_BUILD_TESTS)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME test_ci_ruleset
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tools/check_ci_ruleset.py"
                         --repo-root "${CMAKE_SOURCE_DIR}")
        set_tests_properties(test_ci_ruleset PROPERTIES
            TIMEOUT 60
            LABELS "ci;guard")

        # The *live*-ruleset half of the same guard
        # (`tools/apply_ci_ruleset.py`) needs the network and a token, so
        # it cannot be a ctest case -- but its `--self-test` is pure
        # arithmetic over synthetic rulesets, and it pins the rule that
        # matters most in CI: a field the API withheld is not a
        # difference.  That self-test runs in the `docs / markdown
        # links` leg; registering it here as well means a developer
        # running `ctest` alone sees the same verdict CI does.
        add_test(NAME test_apply_ci_ruleset_selftest
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tools/apply_ci_ruleset.py"
                         --self-test)
        set_tests_properties(test_apply_ci_ruleset_selftest PROPERTIES
            TIMEOUT 60
            LABELS "ci;guard")
    else()
        message(STATUS
            "Python3 interpreter not found — skipping the merge-gate guard "
            "(tools/check_ci_ruleset.py).  CI runs it as a dedicated step.")
    endif()
endif()

# ---------------------------------------------------------------------------
# The CI auto-retry classifier.
#
# `.github/workflows/ci-retry.yml` re-runs the CI jobs that were starved
# of a runner.  The safety of that workflow rests entirely on one
# distinction: a job that never received a runner (no steps ran, no
# runner assigned) is re-run, and a job that *ran* and failed is left
# alone — because that failure belongs to the tree, and re-running it
# would hide exactly the defect the CI run was for.
#
# `tools/ci_retry_runner.py --self-test` pins that classification: the
# starved shape, the genuine-failure shape, the cancelled-but-scheduled
# shape (a runner was assigned, so it was a superseded run rather than a
# starved queue), the concurrency-cancel shape that dominates the
# repository (cancelled *after* steps ran -- 124 of 149 jobs over the
# last 60 cancelled runs on 2026-11-19), and the unknown shape (an API
# response that omits the `steps` field is not evidence of starvation).
#
# It also pins the two bugs the 2026-11-19 review exposed.  The loop
# guard is now per job name rather than the run's `run_attempt`: run
# 44306330102 re-starved its macOS leg in attempt 2, the run-level guard
# refused the retry, and the merge gate stayed red.  And the script
# polls until the run reports `completed` before re-running anything:
# nine `ci-retry` runs went red with `403 Forbidden` because
# `workflow_run` fired while the run was still `in_progress` after a
# concurrency cancel.  Both are asserted in the self-test.
#
# Registered as a ctest case for the same reason as the merge-gate
# guard: a developer sees it next to the other gates, and `ctest` alone
# is enough to catch the regression.  It is skipped (not failed) when no
# Python interpreter is available -- a missing interpreter must not turn
# into a red build on a machine that has no Python.
# ---------------------------------------------------------------------------
if(NIMRTC_BUILD_TESTS)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME test_ci_retry_runner
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tools/ci_retry_runner.py"
                         --self-test)
        set_tests_properties(test_ci_retry_runner PROPERTIES
            TIMEOUT 60
            LABELS "ci;guard")

        # The licence collector is the release's BSD-3 / Apache-2 gate: it
        # is what stops a bundle shipping a static codec library without
        # its licence text.  Before it existed, the v1.2.0 Windows bundle
        # carried six static codecs (+55 % over v1.1) and no licence text
        # at all -- the SBOM named each SPDX id, but the notices did not
        # travel.  Its self-test pins that a distributed vendor with no
        # licence file fails the cut while an uninitialised submodule does
        # not.
        add_test(NAME test_collect_licenses
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tools/collect_licenses.py"
                         --self-test)
        set_tests_properties(test_collect_licenses PROPERTIES
            TIMEOUT 60
            LABELS "ci;guard;release")
    else()
        message(STATUS
            "Python3 interpreter not found — skipping the CI auto-retry "
            "classifier self-test (tools/ci_retry_runner.py).  CI runs it "
            "as a dedicated step.")
    endif()
endif()

# ---------------------------------------------------------------------------
# The engine-layering guard.
#
# `tools/check_engine_layering.py` enforces three things about
# `src/engine/`:
#
#   * Layout Invariant 4 (ADR-025) — the engine reaches a concrete
#     module only through its `plugins::I*` seam, with a named,
#     enumerated set of exemptions;
#   * ADR-025 Decision 4 — the outbound RTP packet building is
#     concentrated in one file;
#   * the remediation plan §4.3 line budget for the engine's internal
#     state header (`engine_impl.hpp`), which two unrelated features
#     have already pushed back over once each.
#
# Registered as a ctest case for the same reason as the dead-module
# guard: a developer sees it next to the other gates, and `ctest` alone
# is enough to catch the regression.  It is skipped (not failed) when
# no Python interpreter is available -- a missing interpreter must not
# turn into a red build on a machine that has no Python.
# ---------------------------------------------------------------------------
if(NIMRTC_BUILD_TESTS)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME test_engine_layering
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tools/check_engine_layering.py"
                         --repo-root "${CMAKE_SOURCE_DIR}")
        set_tests_properties(test_engine_layering PROPERTIES
            TIMEOUT 60
            LABELS "architecture;guard")
    else()
        message(STATUS
            "Python3 interpreter not found — skipping the engine-layering "
            "guard (tools/check_engine_layering.py).  CI runs it as a "
            "dedicated step.")
    endif()
endif()

# ---------------------------------------------------------------------------
# The release-body guard.
#
# `tools/release_body.py` builds the GitHub release body and enforces
# GitHub's 125 000-character limit on it.  The limit was hit for real:
# the `v1.2.0` body was 364 350 characters, GitHub *silently* truncated
# it to 124 999, and the publish step then died with `422 Validation
# Failed`.  A silent truncation leaves an artefact that looks fine and
# is not, so the tool's own rules are pinned by a self-test.
# ---------------------------------------------------------------------------
if(NIMRTC_BUILD_TESTS)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME test_release_body
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tools/release_body.py"
                         --self-test)
        set_tests_properties(test_release_body PROPERTIES
            TIMEOUT 60
            LABELS "release;guard")
    else()
        message(STATUS
            "Python3 interpreter not found — skipping the release-body "
            "guard (tools/release_body.py).  CI runs it as a dedicated "
            "step.")
    endif()
endif()

# ---------------------------------------------------------------------------
# The README-release guard.
#
# The README's version badge, its "Latest release" paragraph and its
# "Current `main`" paragraph all make claims about which release is
# published, and those claims went stale for eleven days after
# `v1.2.0`: the badge still read `v1.0.2` while the body of the same
# file said `v1.2.0` was shipped.  Documentation drift is invisible to
# the compiler and to the test suite, so only an explicit check can
# catch it.
#
# The self-test is what makes the guard worth having: it builds a
# synthetic tree with each drift shape and asserts the checker still
# distinguishes them, so the guard cannot silently degrade into a
# no-op.
# ---------------------------------------------------------------------------
if(NIMRTC_BUILD_TESTS)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME test_readme_release
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tools/check_readme_release.py"
                         --self-test)
        set_tests_properties(test_readme_release PROPERTIES
            TIMEOUT 60
            LABELS "release;guard")
    else()
        message(STATUS
            "Python3 interpreter not found — skipping the README-release "
            "guard (tools/check_readme_release.py).  CI runs it as a "
            "dedicated step.")
    endif()
endif()

# ---------------------------------------------------------------------------
# The release tag-filter guard.
#
# `release.yml` fires on `push.tags`, and GitHub evaluates those patterns as
# ECMAScript regexes anchored at the *start* of the ref, where `*` and `+`
# quantify the preceding *character*.  The pattern the repository shipped,
# `v[0-9]+.[0-9]+.[0-9]+*`, read as the regex its author meant and behaved
# as "v, any run of digits, any character, ...": on 2026-11-19 a push of
# `chore/release-1.2-followup` started the whole release workflow, whose
# preflight has no tag and failed in 0 s (run 44478642313).
#
# The mistake cannot be seen in review -- the pattern looks right -- and it
# does not fail until a branch is pushed.  The guard evaluates the workflow's
# patterns with ECMAScript semantics against the release tag forms and the
# repository's real branch names, so it fails at the point of the edit.
# Node is the engine (Python's `re` rejects the pattern shape outright).
# ---------------------------------------------------------------------------
if(NIMRTC_BUILD_TESTS)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME test_release_tag_filter
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tools/check_release_tag_filter.py"
                         --self-test)
        set_tests_properties(test_release_tag_filter PROPERTIES
            TIMEOUT 180
            LABELS "release;guard")
    else()
        message(STATUS
            "Python3 interpreter not found — skipping the release tag-filter "
            "guard (tools/check_release_tag_filter.py).  CI runs it as a "
            "dedicated step.")
    endif()
endif()

# ---------------------------------------------------------------------------
# The workflow-expression guard.
#
# `${{ ... }}` is GitHub's expression language, not bash and not YAML.  A
# shell expansion inside one -- `${{ tag%.* }}`, added by `d6c3e38c` to the
# ancestry step -- parses as YAML, reads as legal bash to every editor, and
# makes the *whole workflow* refuse to run: it started and produced zero
# jobs on every push after it landed (runs 44478642313, 44481029254).
# Nothing local said a word.  The guard scans every workflow's expression
# blocks for characters and expansions the language does not have.
# ---------------------------------------------------------------------------
if(NIMRTC_BUILD_TESTS)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME test_workflow_expressions
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tools/check_workflow_expressions.py"
                         --self-test)
        set_tests_properties(test_workflow_expressions PROPERTIES
            TIMEOUT 60
            LABELS "ci;guard")
    else()
        message(STATUS
            "Python3 interpreter not found — skipping the workflow-expression "
            "guard (tools/check_workflow_expressions.py).  CI runs it as a "
            "dedicated step.")
    endif()
endif()

# ---------------------------------------------------------------------------
# The PowerShell-step guard.
#
# A `run:` block under `shell: pwsh` is PowerShell, and PowerShell reads
# `$var:` as a *drive reference* -- the `:` is a drive qualifier, not
# punctuation.  So `Write-Host "mirror $m: not a clone"` is a parser
# error, not a string with a colon in it, and the step dies before it
# does anything with `InvalidVariableReferenceWithDrive` in the log and
# no mention of the mistake.  It landed in the hardware job's
# mirror-fetching step on 2026-11-24: the step written to make the job
# survive a broken link was the step that failed.
#
# The guard parses every PowerShell step with the PowerShell parser.  It
# needs that parser, so it only does anything on Windows; elsewhere it
# reports that it was skipped.  The `${{ ... }}` expressions are masked
# first -- GitHub substitutes them before the shell sees the script, and
# `${{` reads as a hashtable literal to PowerShell.
# ---------------------------------------------------------------------------
if(NIMRTC_BUILD_TESTS)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME test_workflow_powershell
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tools/check_workflow_powershell.py"
                         --self-test)
        set_tests_properties(test_workflow_powershell PROPERTIES
            TIMEOUT 120
            LABELS "ci;guard")
    else()
        message(STATUS
            "Python3 interpreter not found — skipping the workflow-PowerShell "
            "guard (tools/check_workflow_powershell.py).  CI runs it as a "
            "dedicated step.")
    endif()
endif()

# ---------------------------------------------------------------------------
# The v1.4 plan's verification table, executed.
#
# The plan's §10 is a table of claims about the tree, each a `rg` a
# person is meant to run by hand.  Hand-run tables drift: the tree moves,
# the plan does not, and the next reader follows a table that describes
# a tree that no longer exists -- which is exactly what happened to
# §10 between 2026-11-19 and 2026-11-24 (three items landed and the
# table still said they had not).
#
# So the table is run, and a claim that no longer holds is *reported*.
# The test asserts the report's own machinery (that a search for a
# symbol that does not exist comes back empty, that a search for one
# that does comes back non-empty, and that the report can say 'stale').
#
# It does not fail the build when a claim goes stale: a plan that has
# moved on is a documentation task, not a code defect, and a build that
# goes red for it teaches people to ignore the build.  The report is
# the signal; §0a is where the correction goes.
# ---------------------------------------------------------------------------
if(NIMRTC_BUILD_TESTS)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME test_v14_plan_status
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tools/check_v14_plan_status.py"
                         --self-test)
        set_tests_properties(test_v14_plan_status PROPERTIES
            TIMEOUT 120
            LABELS "ci;guard")
    else()
        message(STATUS
            "Python3 interpreter not found — skipping the v1.4-plan status "
            "checker (tools/check_v14_plan_status.py).  CI runs it as a "
            "dedicated step.")
    endif()
endif()

# ---------------------------------------------------------------------------
# The v1-n5-turn-server acceptance file's own mutation test.
#
# The acceptance file is the only thing that verifies the STUN/TURN
# client implementation in that slice.  An acceptance file whose
# assertions cannot fail is worse than no acceptance file: it reads as
# coverage.
#
# This re-introduces each defect the acceptance file claims to catch --
# the three STUN/TURN protocol bugs from the 2026-11-20 handover list
# (the RFC 3489 message-type layout, the REQUESTED-TRANSPORT protocol
# byte, the XOR-RELAYED-ADDRESS family offset), the deployment defects
# (the TLS listener on the plain port, the compose file used as a CI
# prerequisite), and the attribute-padding defect -- and requires the
# acceptance run to go RED.
#
# It needs `node` (preinstalled on every GitHub-hosted runner) and the
# tree it copies.
# ---------------------------------------------------------------------------
if(NIMRTC_BUILD_TESTS)
    find_program(NIMRTC_NODE_EXECUTABLE node)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(NIMRTC_NODE_EXECUTABLE AND Python3_Interpreter_FOUND)
        add_test(NAME test_turn_server_acceptance_selftest
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tools/check_turn_server_acceptance_selftest.py")
        set_tests_properties(test_turn_server_acceptance_selftest PROPERTIES
            TIMEOUT 300
            LABELS "ci;guard")
    else()
        message(STATUS
            "node or python3 not found — skipping the TURN-server acceptance "
            "mutation test (tools/check_turn_server_acceptance_selftest.py).  "
            "CI runs it as a dedicated step.")
    endif()
endif()

