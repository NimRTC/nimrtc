# modules/h265/tests/CMakeLists.txt
# =============================================================================
# h265 module tests
# =============================================================================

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
            add_subdirectory(${CMAKE_SOURCE_DIR}/src/third_party/googletest
                            ${CMAKE_BINARY_DIR}/_googletest_module_subbuild)
        endif()
    else()
        message(FATAL_ERROR "GoogleTest not found")
    endif()
endif()

# -----------------------------------------------------------------------------
# test_hw_backends — the H.265 hardware backend table (remote-desktop plan
# item B5).  The test verifies the *seam*: every row exists on every
# platform, carries a defined priority, and reports `available() == false`
# **with a reason** on a host that cannot use it.
# -----------------------------------------------------------------------------

# CTest labels for gate.scope (ADR-097): <module> for this directory's tests.
include(NimRTCTestLabels)
add_executable(test_h265_hw_backends test_hw_backends.cpp)

set_target_properties(test_h265_hw_backends PROPERTIES
    VS_LINK_LIBRARY_DEPENDENCIES TRUE)

nimrtc_apply_options(test_h265_hw_backends LENIENT)

target_link_libraries(test_h265_hw_backends PRIVATE
    nimrtc::h265
    nimrtc::video_frame
    nimrtc::video_payload
    nimrtc::core
    nimrtc::plugins
    GTest::gtest_main
    GTest::gtest)

add_test(NAME modules_h265_tests_test_hw_backends
         COMMAND test_h265_hw_backends)
set_tests_properties(modules_h265_tests_test_hw_backends PROPERTIES TIMEOUT 30)

if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_h265_hw_backends
        PROPERTIES TIMEOUT 30
        DISCOVERY_TIMEOUT 10)
endif()

# -----------------------------------------------------------------------------
# test_h265_mediacodec_roundtrip -- the B10a hardware round trip for the
# Android MediaCodec HEVC backend.  Unlike the table test above, this one
# actually encodes a frame and checks the decoded picture, so it proves the
# silicon path rather than the selection logic.  On a host without a working
# MediaCodec HEVC pair it SKIPS with a reason (it is not in the standard CI
# matrix), which is exactly what B10a asks for.
# -----------------------------------------------------------------------------
add_executable(test_h265_mediacodec_roundtrip test_mediacodec_roundtrip.cpp)

set_target_properties(test_h265_mediacodec_roundtrip PROPERTIES
    VS_LINK_LIBRARY_DEPENDENCIES TRUE)

nimrtc_apply_options(test_h265_mediacodec_roundtrip LENIENT)

target_link_libraries(test_h265_mediacodec_roundtrip PRIVATE
    nimrtc::h265
    nimrtc::video_frame
    nimrtc::video_payload
    nimrtc::core
    nimrtc::plugins
    GTest::gtest_main
    GTest::gtest)

add_test(NAME modules_h265_tests_test_mediacodec_roundtrip
         COMMAND test_h265_mediacodec_roundtrip)
set_tests_properties(modules_h265_tests_test_mediacodec_roundtrip PROPERTIES TIMEOUT 180)

if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_h265_mediacodec_roundtrip
        PROPERTIES TIMEOUT 180
        DISCOVERY_TIMEOUT 10)
endif()
