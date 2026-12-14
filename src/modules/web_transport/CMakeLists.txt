# src/web_transport/CMakeLists.txt
# ----------------------------------------------------------------------------
# WebTransport / QUIC seam module (v0.14.0-beta.1, ADR-014).
#
# Scope (v0.14.0-beta.1):
#   - WebTransportMsQuicSession (IWebTransportSession impl backed by msquic)
#   - WebTransportMsQuicSessionFactory (IWebTransportSessionFactory, id="msquic")
#   - register_default_plugins() entry point (Meyers-singleton latch)
#
# Dependencies:
#   - core  (always; log + registry)
#   - plugins (header-only; plugins::Status used in seam return types)
#   - nimrtc::vendor::msquic  (QUIC C library — git submodule)
#
# Architectural role (per docs/plan/v0.14-plan.md §2.1.1 WT-SEAM):
#   This module stands up the v0.14.0-alpha.2 seam (`IWebTransportSession`
#   + companion headers) with a production-quality msquic-backed
#   implementation.  The seam is the v1.0.0 data-plane re-design
#   (docs/plan/v0.11-plan.md §2.2 + §10): SCTP-over-DTLS is deprecated
#   by the Chrome team in favour of WebTransport / QUIC; v0.14.0 cuts
#   the seam here and the msquic-backed implementation in beta.1.
# ----------------------------------------------------------------------------

set(_wt_srcs
    src/web_transport_msquic_session.cpp
    src/web_transport_msquic_listener.cpp
    src/web_transport_qpack.cpp
    src/web_transport_data_channel.cpp
    src/web_transport_frame.cpp
    src/web_transport_plugin.cpp
    src/web_transport_msquic_alpn.hpp
    )

# The msquic-backed seam (v0.14.0-beta.1) needs msquic, which has no wasm32 /
# Android platform layer in this tree -- cross builds set
# NIMRTC_MODULE_WEB_TRANSPORT=OFF.  The browser adapter below is a separate
# target and is built regardless.
if(NIMRTC_MODULE_WEB_TRANSPORT)
add_library(nimrtc_web_transport STATIC
    ${_wt_srcs}
    )

nimrtc_apply_options(nimrtc_web_transport LENIENT)

target_link_libraries(nimrtc_web_transport
    PUBLIC
        nimrtc::core
        nimrtc::plugins       # plugins::Status
    PRIVATE
        # Link against the msquic vendor library.  The
        # vendored CMake target is exposed as nimrtc::vendor::msquic
        # by src/third_party/msquic/CMakeLists.txt.  FindMsQuic.cmake
        # (cmake/FindMsQuic.cmake) handles the system-install path
        # for out-of-tree consumers.
        nimrtc::vendor::msquic
    )

target_include_directories(nimrtc_web_transport
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE
        ${CMAKE_BINARY_DIR}/include)

# The WebTransport server seam loads its TLS material from the build
# directory (wtserver_hash.txt on Windows, wtserver_key.pem +
# wtserver_cert.pem on Linux/macOS).  Compiling the binary directory in
# lets the listener find that material no matter which working directory
# the process was started from (ctest runs from <build>/tests, the Chrome
# interop harness from the repository root).  NIMRTC_BUILD_ROOT still
# takes precedence when it is set in the environment.
target_compile_definitions(nimrtc_web_transport PRIVATE
    NIMRTC_DEFAULT_BUILD_ROOT="${CMAKE_BINARY_DIR}")

# msquic API is C, so we need to ensure extern "C" is in scope.
# The msquic header handles this internally, but we also need
# to set the C++ standard to at least C++17 for std::span etc.
target_compile_features(nimrtc_web_transport PRIVATE cxx_std_17)

add_library(nimrtc::web_transport ALIAS nimrtc_web_transport)
endif()  # NIMRTC_MODULE_WEB_TRANSPORT

# ----------------------------------------------------------------------------
# Browser WebTransport adapter (wasm32 / Emscripten) -- separate target.
#
# In a browser there is no raw UDP socket, so ICE cannot connect; the
# browser's own JS `WebTransport` object is the supported QUIC path there.
# This target adapts it to the same IWebTransportSession seam.  It needs
# core + plugins only -- NOT msquic -- so a wasm build (which switches the
# msquic module off) still gets a WebTransport client.
#
# The class is compiled on every platform (the header is API); only the
# JS bridge inside is wasm-only, and off the web the session reports
# kFailed honestly.
# ----------------------------------------------------------------------------
add_library(nimrtc_web_transport_browser STATIC
    src/web_transport_wasm_session.cpp
    )

nimrtc_apply_options(nimrtc_web_transport_browser LENIENT)

target_link_libraries(nimrtc_web_transport_browser
    PUBLIC
        nimrtc::core
        nimrtc::plugins
    )

target_include_directories(nimrtc_web_transport_browser
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    )

if(EMSCRIPTEN)
    # EM_JS functions live in the JS runtime; the pthread flags come from
    # the wasm preset, matching the rest of the wasm targets.
    target_compile_options(nimrtc_web_transport_browser PRIVATE -pthread)
    target_link_options(nimrtc_web_transport_browser PRIVATE -pthread)
endif()

add_library(nimrtc::web_transport_browser ALIAS nimrtc_web_transport_browser)

# Tests
if(NIMRTC_BUILD_TESTS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
    enable_testing()
    add_subdirectory(tests)
endif()
