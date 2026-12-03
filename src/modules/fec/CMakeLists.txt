# modules/fec/CMakeLists.txt
# ----------------------------------------------------------------------------
# FEC payload formats: ULPFEC (RFC 5109) + FlexFEC (RFC 8627) + the
# plugins::IRedundancyCodec seam implementations.
#
# Per docs/plan/v1.4x-loss-layers-plan.md §2 R2: FEC is a *payload format*
# sibling of RED, and the format is what this module owns:
#
#   - the protected bit strings, the FEC headers, the masks and the
#     recovery arithmetic of both schemes (RFC 5109 §7-9 / RFC 8627 §6);
#   - the `plugins::IRedundancyCodec` implementations registered under the
#     ids "ulpfec" and "flexfec", reached by the engine through the
#     registry (the v1.4 R1 seam).
#
# The module is a *format* module, not a transport: it does not build RTP
# headers, does not decide whether to protect or how much (that is the
# engine's budget policy), and does not send anything.  Both ends of a
# FEC-protected transmission use it, so the framing is defined in exactly
# one place.
#
# Dependencies:
#   - nimrtc::core   (ByteSpan / Result)
#   - nimrtc::plugins (the IRedundancyCodec seam + the value types it
#                      defines, which this module's format functions speak)
#
# No vendor libraries; pure C++20.
# ----------------------------------------------------------------------------
add_library(nimrtc_fec STATIC
    src/ulpfec.cpp
    src/flexfec.cpp
    src/fec_codec.cpp
    )

nimrtc_apply_options(nimrtc_fec)
target_link_libraries(nimrtc_fec
    PUBLIC
        nimrtc::core
        nimrtc::plugins
    )

target_include_directories(nimrtc_fec
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE
        ${CMAKE_BINARY_DIR}/include)

target_compile_definitions(nimrtc_fec PUBLIC NIMRTC_HAS_FEC=1)

add_library(nimrtc::fec ALIAS nimrtc_fec)

# Tests
if(NIMRTC_BUILD_TESTS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
    enable_testing()
    add_subdirectory(tests)
endif()
