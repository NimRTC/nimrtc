# tests/wasm/CMakeLists.txt -- the wasm32 (Emscripten) runtime smoke.
# ----------------------------------------------------------------------------
# The smoke used to be linked by hand: scripts/build_wasm.sh/.ps1 walked the
# build tree with `find` and wrote every archive into a response file.  That
# made the link order depend on the filesystem traversal order, wrapped
# nothing in --start-group, and left the smoke outside every CMakeLists.txt
# -- so no CI leg could build it and a change to a module the smoke uses
# would only break it on the developer's machine.
#
# Here it is an ordinary CMake target.  Linking `nimrtc_engine` pulls in the
# registry and every module archive through the dependency graph, so the
# order is the one CMake computes -- and CMake repeats archives on the link
# line when a static-library cycle needs it, which is what --start-group
# does by hand.
#
# Only configured for Emscripten builds with NIMRTC_BUILD_WASM_SMOKE=ON (the
# `wasm` preset sets it).  The JS output runs under Node:
#
#   node build-wasm/tests/wasm/nimrtc_wasm_smoke.js
# ----------------------------------------------------------------------------

add_executable(nimrtc_wasm_smoke wasm_smoke.cpp)

target_link_libraries(nimrtc_wasm_smoke PRIVATE
    nimrtc_engine
    # The smoke drives the DTLS session and the ICE transport directly
    # (it is a test of those seams, not a host), so it names the modules
    # whose headers it includes.  `nimrtc_engine` alone propagates only
    # the plugin-wrapper include directories.
    nimrtc::dtls
    nimrtc::ice
)

# -pthread: Emscripten workers; the engine and libjuice spawn threads.
# --preload-file: the wolfSSL test certs land at /certs in the virtual FS.
# `--preload-file PATH` is one argument, so the flag and its value are
# joined here rather than split across two list entries.
target_compile_options(nimrtc_wasm_smoke PRIVATE -pthread)
target_link_options(nimrtc_wasm_smoke PRIVATE
    -pthread
    -sALLOW_MEMORY_GROWTH=1
    -sEXIT_RUNTIME=1
    -sPROXY_TO_PTHREAD=1
    "--preload-file=${CMAKE_SOURCE_DIR}/src/third_party/wolfssl/src/certs/server-ecc.pem@/certs/server-ecc.pem"
    "--preload-file=${CMAKE_SOURCE_DIR}/src/third_party/wolfssl/src/certs/ecc-key.pem@/certs/ecc-key.pem"
)

# Run it under Node when a Node executable is there.  The smoke needs `ws`
# for Emscripten's WebSocket-backed socket layer; it is installed by the CI
# leg and is not a CMake dependency, so a missing `ws` shows up as a runtime
# error inside the smoke, not as a configure failure.
find_program(NODE_EXECUTABLE node)
if(NODE_EXECUTABLE AND BUILD_TESTING)
    add_test(NAME wasm_smoke
             COMMAND ${NODE_EXECUTABLE}
                     $<TARGET_FILE:nimrtc_wasm_smoke>
                     /certs/server-ecc.pem /certs/ecc-key.pem)
    set_tests_properties(wasm_smoke PROPERTIES
        LABELS "wasm;smoke"
        TIMEOUT 180)
endif()
