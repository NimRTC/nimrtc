# modules/rtp/tests/CMakeLists.txt
# =============================================================================
# RTP module unit tests.
# Built via nimrtc_add_test() defined in cmake/NimRTCTest.cmake.
# =============================================================================

# CTest labels for gate.scope (ADR-097): <module> for this directory's tests.
include(NimRTCTestLabels)
nimrtc_add_test(${CMAKE_CURRENT_SOURCE_DIR}/test_rtp.cpp
    DEPS nimrtc::rtp)

nimrtc_add_test(${CMAKE_CURRENT_SOURCE_DIR}/test_transport_cc.cpp
    DEPS nimrtc::rtp)

nimrtc_add_test(${CMAKE_CURRENT_SOURCE_DIR}/test_rtcp.cpp
    DEPS nimrtc::rtp)

nimrtc_add_test(${CMAKE_CURRENT_SOURCE_DIR}/test_rtcp_xr.cpp
    DEPS nimrtc::rtp)

# v1.2.0 (session plan X1): the RTCP XR seam adapter.
nimrtc_add_test(${CMAKE_CURRENT_SOURCE_DIR}/test_xr_report_plugin.cpp
    DEPS nimrtc::rtp)

nimrtc_add_test(${CMAKE_CURRENT_SOURCE_DIR}/test_timeline.cpp
    DEPS nimrtc::rtp)
