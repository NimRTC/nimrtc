# modules/srtp/tests/CMakeLists.txt
# =============================================================================
# SRTP module unit tests.
# =============================================================================

# CTest labels for gate.scope (ADR-097): <module> for this directory's tests.
include(NimRTCTestLabels)
nimrtc_add_test(${CMAKE_CURRENT_SOURCE_DIR}/test_srtp.cpp
    DEPS nimrtc::srtp)

# The SM4-GCM backend (ADR-081 A6/A7) only exists when the vendored
# GmSSL is compiled in, so its test vectors are conditional too.
# `nimrtc_add_test` already adds src/modules/srtp/include to the test's
# include path (it detects the src/modules/<name>/tests/ layout), so
# the backend's own header resolves without extra wiring.
if(NIMRTC_ENABLE_SRTP_SM4_GCM)
    nimrtc_add_test(${CMAKE_CURRENT_SOURCE_DIR}/test_srtp_sm4gcm.cpp
        DEPS nimrtc::srtp)
endif()
