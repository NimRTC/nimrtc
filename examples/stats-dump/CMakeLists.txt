# examples/stats-dump/CMakeLists.txt
# ----------------------------------------------------------------------------
# stats-dump — the stats-snapshot JSONL producer (slice c1-stats-inspector).
#
# It runs two engines over loopback and writes one named stats snapshot per
# 200 ms as a JSON line.  Like every example that opens a real engine it
# links the registrar table's modules and needs the staged runtime.
# ----------------------------------------------------------------------------

if(NOT NIMRTC_BUILD_EXAMPLES)
    return()
endif()

add_executable(stats-dump stats-dump.cpp)
nimrtc_apply_options(stats-dump)

# The engine's kDefaultRegistrars[] table references every module's
# register_default_plugins(); datachannel and web_transport are the two
# examples must link explicitly (see examples/CMakeLists.txt).
target_link_libraries(stats-dump PRIVATE
    nimrtc::engine
    nimrtc::datachannel
    nimrtc::web_transport)

# The msquic runtime DLL and the Chrome-friendly DTLS cert: without them
# the program dies with STATUS_DLL_NOT_FOUND before `main()`.
nimrtc_stage_runtime(stats-dump)
