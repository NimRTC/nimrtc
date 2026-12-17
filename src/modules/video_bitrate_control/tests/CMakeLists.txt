# modules/video_bitrate_control/tests/CMakeLists.txt

# CTest labels for gate.scope (ADR-097): <module> for this directory's tests.
include(NimRTCTestLabels)
add_executable(test_video_bitrate_control
    test_video_bitrate_control.cpp
    )

target_link_libraries(test_video_bitrate_control
    PRIVATE
        nimrtc::video_bitrate_control
        nimrtc::core
        nimrtc::plugins
        GTest::gtest_main
    )

add_test(NAME video_bitrate_control_tests
         COMMAND test_video_bitrate_control)

# ---- The low-latency profile (embodied-AI P1, e-p1-lowlatency-encoder) ------
add_executable(test_low_latency
    test_low_latency.cpp
    )

target_link_libraries(test_low_latency
    PRIVATE
        nimrtc::video_bitrate_control
        nimrtc::core
        nimrtc::plugins
        GTest::gtest_main
    )

add_test(NAME low_latency_tests
         COMMAND test_low_latency)
