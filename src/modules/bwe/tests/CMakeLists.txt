# modules/bwe/tests/CMakeLists.txt
# =============================================================================
# BWE module unit tests.
# =============================================================================

# CTest labels for gate.scope (ADR-097): <module> for this directory's tests.
include(NimRTCTestLabels)
nimrtc_add_test(${CMAKE_CURRENT_SOURCE_DIR}/test_bwe.cpp
    DEPS nimrtc::bwe)
