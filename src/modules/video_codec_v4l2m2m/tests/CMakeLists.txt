# modules/video_codec_v4l2m2m/tests/CMakeLists.txt
# =============================================================================
# v4l2m2m module tests
#
# The codec classes are driven through the private M2mDevice interface
# (src/v4l2_device.hpp): the test supplies a synthetic device, so the
# whole encode / decode path is exercised on every host -- including
# Windows, which has no M2M hardware at all.
# =============================================================================

find_package(GTest QUIET)

if(NOT GTEST_FOUND)
    if(NIMRTC_FETCH_GTEST)
        if(NOT TARGET GTest::gtest_main)
            set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
            set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
            set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
            add_subdirectory(${CMAKE_SOURCE_DIR}/src/third_party/googletest
                            ${CMAKE_BINARY_DIR}/_googletest_v4l2m2m_subbuild)
        endif()
    else()
        message(FATAL_ERROR "GoogleTest not found")
    endif()
endif()

include(NimRTCTestLabels)

add_executable(test_v4l2m2m test_v4l2m2m.cpp)

set_target_properties(test_v4l2m2m PROPERTIES
    VS_LINK_LIBRARY_DEPENDENCIES TRUE)

nimrtc_apply_options(test_v4l2m2m LENIENT)

# The test drives the codec through the private device interface, so it
# needs the module's src/ include path.
target_include_directories(test_v4l2m2m PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../src")

target_link_libraries(test_v4l2m2m PRIVATE
    nimrtc::video_codec_v4l2m2m
    nimrtc::video_frame
    nimrtc::core
    nimrtc::plugins
    GTest::gtest_main
    GTest::gtest)

add_test(NAME modules_video_codec_v4l2m2m_tests_test_v4l2m2m
         COMMAND test_v4l2m2m)
set_tests_properties(modules_video_codec_v4l2m2m_tests_test_v4l2m2m PROPERTIES TIMEOUT 30)

if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_v4l2m2m
        PROPERTIES TIMEOUT 30
        DISCOVERY_TIMEOUT 60)
endif()
