# modules/jb/tests/CMakeLists.txt
# =============================================================================
# Jitter-buffer module unit tests.
# Built via nimrtc_add_test() defined in cmake/NimRTCTest.cmake.
# =============================================================================

# CTest labels for gate.scope (ADR-097): <module> for this directory's tests.
include(NimRTCTestLabels)
nimrtc_add_test(${CMAKE_CURRENT_SOURCE_DIR}/test_jb.cpp
    DEPS nimrtc::jb)

# The plugin seam: the adapter the engine actually talks to.
nimrtc_add_test(${CMAKE_CURRENT_SOURCE_DIR}/test_jb_plugin.cpp
    DEPS nimrtc::jb)
