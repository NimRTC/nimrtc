# modules/bwe/tests/CMakeLists.txt
# =============================================================================
# BWE module unit tests.
# =============================================================================

# CTest labels for gate.scope (ADR-097): <module> for this directory's tests.
include(NimRTCTestLabels)
nimrtc_add_test(${CMAKE_CURRENT_SOURCE_DIR}/test_bwe.cpp
    DEPS nimrtc::bwe)

# The delay-gradient estimator and the overuse detector are module-internal
# headers (src/, not include/) -- they are not installed and carry no API
# marker, but they are the algorithm itself, so they are tested directly
# rather than only through the front-end's bitrate output.  `../src` is what
# makes `#include "trendline_estimator.hpp"` resolve.
target_include_directories(test_bwe_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../src)
