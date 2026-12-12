# modules/audio3a/tests/CMakeLists.txt
# =============================================================================
# Audio3A plugin adapter smoke tests.
#
# Verifies:
#   - NullPluginFactory registers under id "webrtc"
#   - factory->create() returns a PluginAdapter wrapping NullAudio3A
#   - adapter implements plugins::IAudio3A lifecycle (open / close)
#   - process_capture / process_render round-trip (null stub = pass-through)
#   - stats() returns sane values
#   - callbacks are invoked after process_capture
#
# Uses GoogleTest (FetchContent if not installed).
# =============================================================================

enable_testing()

find_package(GTest QUIET)

if(NOT GTEST_FOUND)
    if(NIMRTC_FETCH_GTEST)
        # GTest::gtest_main is normally provided by cmake/NimRTCTest.cmake via
        # add_subdirectory(src/third_party/googletest). Only fall back here if
        # we're being built standalone (e.g. module-only build).
        if(NOT TARGET GTest::gtest_main)
            set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
            set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
            set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
            add_subdirectory(${CMAKE_SOURCE_DIR}/src/third_party/googletest ${CMAKE_BINARY_DIR}/_googletest_module_subbuild)
        endif()
    else()
        message(FATAL_ERROR "GoogleTest not found")
    endif()
endif()


# CTest labels for gate.scope (ADR-097): <module> for this directory's tests.
include(NimRTCTestLabels)
add_executable(test_audio3a_plugin test_audio3a_plugin.cpp)

set_target_properties(test_audio3a_plugin PROPERTIES
    VS_LINK_LIBRARY_DEPENDENCIES TRUE)

nimrtc_apply_options(test_audio3a_plugin LENIENT)

target_link_libraries(test_audio3a_plugin PRIVATE
    nimrtc::audio3a
    nimrtc::core
    nimrtc::plugins
    GTest::gtest_main
    GTest::gtest)

# NOTE: No top-level add_test() for the wrapper executable.  CMake 4.0's
# multi-config generator wraps plain add_test() in a CTEST_CONFIGURATION_TYPE
# conditional that marks the wrapper as NOT_AVAILABLE when ctest is invoked
# without `-C <config>`.  The gtest_discover_tests() call below creates
# per-case add_test() entries at build time that bypass the conditional,
# so every test case in this binary is still discovered and runnable.
# -----------------------------------------------------------------------------
# gtest_discover_tests emits per-case add_test() entries at build time that
# bypass the CTEST_CONFIGURATION_TYPE conditional wrapping that CMake 4.0
# generates for plain add_test() calls in CTestTestfile.cmake (otherwise
# tests show as NOT_AVAILABLE under multi-config generators when ctest is
# invoked without `-C <config>`).
if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_audio3a_plugin
        PROPERTIES TIMEOUT 30
        DISCOVERY_TIMEOUT 60)
endif()

# -----------------------------------------------------------------------------
# Real-APM behaviour tests: frame alignment, config wiring, AEC reference
# path and degradation reporting.  Separate binary because they need the
# vendored WebRTC APM headers (public include dirs of nimrtc_vendor_webrtc_apm
# propagate through nimrtc::audio3a).
# -----------------------------------------------------------------------------
add_executable(test_webrtc_audio3a test_webrtc_audio3a.cpp)

set_target_properties(test_webrtc_audio3a PROPERTIES
    VS_LINK_LIBRARY_DEPENDENCIES TRUE)

nimrtc_apply_options(test_webrtc_audio3a LENIENT)

target_link_libraries(test_webrtc_audio3a PRIVATE
    nimrtc::audio3a
    nimrtc::core
    nimrtc::plugins
    GTest::gtest_main
    GTest::gtest)

if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_webrtc_audio3a
        PROPERTIES TIMEOUT 60
        DISCOVERY_TIMEOUT 60)
endif()

# -----------------------------------------------------------------------------
# ERLE measurement rig (E3).
#
# Separate binary: the rig drives the real APM through a *synthetic* echo
# path and measures the ERLE, which takes several seconds of audio per test
# case.  It needs the same vendored APM headers as test_webrtc_audio3a, and
# it skips itself when the APM is not compiled in.
# -----------------------------------------------------------------------------
add_executable(test_audio3a_erle test_audio3a_erle.cpp)

set_target_properties(test_audio3a_erle PROPERTIES
    VS_LINK_LIBRARY_DEPENDENCIES TRUE)

nimrtc_apply_options(test_audio3a_erle LENIENT)

target_link_libraries(test_audio3a_erle PRIVATE
    nimrtc::audio3a
    nimrtc::core
    nimrtc::plugins
    GTest::gtest_main
    GTest::gtest)

if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_audio3a_erle
        PROPERTIES TIMEOUT 120
        DISCOVERY_TIMEOUT 60)
endif()
