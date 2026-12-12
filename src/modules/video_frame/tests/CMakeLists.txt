# modules/video_frame/tests/CMakeLists.txt
# =============================================================================
# video_frame module tests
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
            add_subdirectory(${CMAKE_SOURCE_DIR}/src/third_party/googletest ${CMAKE_BINARY_DIR}/_googletest_module_subbuild)
        endif()
    else()
        message(FATAL_ERROR "GoogleTest not found")
    endif()
endif()


# CTest labels for gate.scope (ADR-097): <module> for this directory's tests.
include(NimRTCTestLabels)
add_executable(test_video_frame
    test_video_frame.cpp
    test_video_frame_color.cpp
    )

set_target_properties(test_video_frame PROPERTIES
    VS_LINK_LIBRARY_DEPENDENCIES TRUE)

nimrtc_apply_options(test_video_frame LENIENT)

target_link_libraries(test_video_frame PRIVATE
    nimrtc::video_frame
    nimrtc::core
    GTest::gtest_main
    GTest::gtest)

add_test(NAME modules_video_frame_tests_test_video_frame
         COMMAND test_video_frame)
set_tests_properties(modules_video_frame_tests_test_video_frame PROPERTIES TIMEOUT 30)

if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_video_frame
        PROPERTIES TIMEOUT 30
        DISCOVERY_TIMEOUT 60)
endif()

# -----------------------------------------------------------------------------
# test_video_frame_scaler 鈥?remote-desktop plan C2 (the libyuv-backed
# VideoFrameScaler).
#
# The scaler itself lives in nimrtc_video_frame, so this target needs no
# extra link dependency.  The OpenH264 encode/decode round-trip case is
# compiled in ONLY when the real software H.264 backend is part of the
# build (NIMRTC_PLUGINS_OPENH264=ON and the vendored source tree is
# present); otherwise the case is skipped at runtime with GTEST_SKIP().
# -----------------------------------------------------------------------------
add_executable(test_video_frame_scaler test_video_frame_scaler.cpp)

set_target_properties(test_video_frame_scaler PROPERTIES
    VS_LINK_LIBRARY_DEPENDENCIES TRUE)

nimrtc_apply_options(test_video_frame_scaler LENIENT)

target_link_libraries(test_video_frame_scaler PRIVATE
    nimrtc::video_frame
    nimrtc::core
    GTest::gtest_main
    GTest::gtest)

if(NIMRTC_PLUGINS_OPENH264 AND NIMRTC_VENDORED_OPENH264 AND
   EXISTS "${CMAKE_SOURCE_DIR}/src/third_party/openh264/src/codec/api/wels/codec_api.h")
    target_link_libraries(test_video_frame_scaler PRIVATE
        nimrtc::h264
        nimrtc::video_payload
        nimrtc::plugins)
    target_compile_definitions(test_video_frame_scaler PRIVATE
        NIMRTC_TEST_WITH_OPENH264=1)
endif()

add_test(NAME modules_video_frame_tests_test_video_frame_scaler
         COMMAND test_video_frame_scaler)
set_tests_properties(modules_video_frame_tests_test_video_frame_scaler PROPERTIES TIMEOUT 120)

if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_video_frame_scaler
        PROPERTIES TIMEOUT 120
        DISCOVERY_TIMEOUT 10)
endif()

# -----------------------------------------------------------------------------
# test_video_frame_roi -- remote-desktop plan C4 (the shared rectangle
# scaling rule that the ROI uses).
# -----------------------------------------------------------------------------
add_executable(test_video_frame_roi test_video_frame_roi.cpp)

set_target_properties(test_video_frame_roi PROPERTIES
    VS_LINK_LIBRARY_DEPENDENCIES TRUE)

nimrtc_apply_options(test_video_frame_roi LENIENT)

target_link_libraries(test_video_frame_roi PRIVATE
    nimrtc::video_frame
    nimrtc::core
    GTest::gtest_main
    GTest::gtest)

add_test(NAME modules_video_frame_tests_test_video_frame_roi
         COMMAND test_video_frame_roi)
set_tests_properties(modules_video_frame_tests_test_video_frame_roi
                     PROPERTIES TIMEOUT 30)

if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_video_frame_roi
        PROPERTIES TIMEOUT 30
        DISCOVERY_TIMEOUT 10)
endif()
