# modules/srtp/CMakeLists.txt
# ----------------------------------------------------------------------------
# SRTP (Secure Real-time Transport Protocol) module.
#
# Scope (P1):
#   - libsrtp2 integration when NIMRTC_USE_LIBSRTP=1
#   - Stub implementation for testing without vendor
#   - RFC 3711 crypto suites (AES-CM, AES-GCM)
#   - ROC management and key rollover
#   - SM4-GCM national-crypto backend (v1.4, ADR-081) when
#     NIMRTC_ENABLE_SRTP_SM4_GCM=ON
#
# Dependencies:
#   - core (always)
#   - nimrtc::vendor::libsrtp (when available)
#   - nimrtc::vendor::gmssl (when NIMRTC_ENABLE_SRTP_SM4_GCM=ON)
# ----------------------------------------------------------------------------
set(_srtp_sources
    src/srtp.cpp
    src/libsrtp_backend.cpp
    src/srtp_plugin.cpp
    )

# v1.4 (ADR-081): the SM4-GCM backend.  It is compiled only when the
# option is ON, so the default build contains no SM4 code at all and
# the default ctest run does not execute the SM4 vectors — the same
# discipline ADR-013 applied to the GmSSL DTLS backend.
if(NIMRTC_ENABLE_SRTP_SM4_GCM)
    list(APPEND _srtp_sources src/sm4gcm_backend.cpp)
endif()

add_library(nimrtc_srtp STATIC ${_srtp_sources})

nimrtc_apply_options(nimrtc_srtp)

# Link vendor libsrtp if available, otherwise use stub
if(TARGET nimrtc::vendor::libsrtp)
    target_link_libraries(nimrtc_srtp
        PUBLIC
            nimrtc::core
            nimrtc::plugins
        PRIVATE
            nimrtc::vendor::libsrtp
    )
    target_compile_definitions(nimrtc_srtp PRIVATE NIMRTC_USE_LIBSRTP=1)
else()
    target_link_libraries(nimrtc_srtp
        PUBLIC
            nimrtc::core
            nimrtc::plugins
        )
    message(STATUS "SRTP: libsrtp not available, using stub mode")
endif()

target_include_directories(nimrtc_srtp
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE
        ${CMAKE_BINARY_DIR}/include)

target_compile_definitions(nimrtc_srtp PUBLIC NIMRTC_HAS_SRTP=1)

# v1.4 (ADR-081): the SM4-GCM backend links the vendored GmSSL
# (sm4_gcm_encrypt / sm4_gcm_decrypt / sm4_encrypt).  `nimrtc_link_gmssl()`
# prefers the vendored submodule and falls back to a system install only
# when NIMRTC_GMSSL_USE_SYSTEM=ON — same policy as the DTLS side.
if(NIMRTC_ENABLE_SRTP_SM4_GCM)
    nimrtc_link_gmssl(nimrtc_srtp)
    target_compile_definitions(nimrtc_srtp PUBLIC NIMRTC_HAS_SRTP_SM4_GCM=1)
    message(STATUS "SRTP SM4-GCM backend: enabled (NIMRTC_ENABLE_SRTP_SM4_GCM=ON)")
else()
    message(STATUS "SRTP SM4-GCM backend: disabled (default; set NIMRTC_ENABLE_SRTP_SM4_GCM=ON to enable)")
endif()

if(NIMRTC_BUILD_TESTS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
    # ensure a CTestTestfile.cmake gets generated at this level so ctest
    # can recurse into the tests/ subdir from src/modules/ (CMake 4.0
    # VS generator quirk -- without enable_testing() here the file is
    # silently skipped and the module's tests never register).
    enable_testing()
    add_subdirectory(tests)
endif()

add_library(nimrtc::srtp ALIAS nimrtc_srtp)
