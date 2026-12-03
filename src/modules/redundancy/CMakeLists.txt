# modules/redundancy/CMakeLists.txt
# ----------------------------------------------------------------------------
# RFC 2198 RED redundancy payload format + the plugins::IRedundancyCodec seam.
#
# Per docs/plan/v1.4x-loss-layers-plan.md §2 R1: the redundancy is a
# *payload format*, and the format is what this module owns:
#
#   - the four-byte block header (F | block PT | timestamp offset |
#     block length) and the timestamp-offset arithmetic (RFC 2198 §3);
#   - the `plugins::IRedundancyCodec` implementation registered under the
#     id "red", reached by the engine through the registry (Q1-a).
#
# The module is a *format* module, not a transport: it does not build RTP
# headers, does not decide whether to send redundancy, and does not send
# anything.  Both ends of a redundant transmission use it, so the framing
# is defined in exactly one place.
#
# Dependencies:
#   - nimrtc::core   (ByteSpan / MutableByteSpan / Result)
#   - nimrtc::plugins (the IRedundancyCodec seam the module implements)
#
# No vendor libraries; pure C++20.
# ----------------------------------------------------------------------------
add_library(nimrtc_redundancy STATIC
    src/redundancy.cpp
    )

nimrtc_apply_options(nimrtc_redundancy)
target_link_libraries(nimrtc_redundancy
    PUBLIC
        nimrtc::core
        nimrtc::plugins
    )

target_include_directories(nimrtc_redundancy
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE
        ${CMAKE_BINARY_DIR}/include)

target_compile_definitions(nimrtc_redundancy PUBLIC NIMRTC_HAS_REDUNDANCY=1)

add_library(nimrtc::redundancy ALIAS nimrtc_redundancy)

# Tests
if(NIMRTC_BUILD_TESTS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
    enable_testing()
    add_subdirectory(tests)
endif()
