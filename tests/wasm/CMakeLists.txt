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

if(NIMRTC_BUILD_WASM_SMOKE)
add_executable(nimrtc_wasm_smoke wasm_smoke.cpp)

target_link_libraries(nimrtc_wasm_smoke PRIVATE
    nimrtc_engine
    # The smoke drives the DTLS session and the ICE transport directly
    # (it is a test of those seams, not a host), so it names the modules
    # whose headers it includes.  `nimrtc_engine` alone propagates only
    # the plugin-wrapper include directories.
    nimrtc::dtls
    nimrtc::ice
    # The codec / crypto / SDP round-trip checks of the smoke.
    nimrtc::opus
    nimrtc::srtp
    nimrtc::sdp
)

# The browser leg: a second executable from the same source, with an HTML
# shell and a separate output suffix so it does not clobber the Node build.
# It is registered only when a browser driver can actually run (Chrome found
# at test time by browser_smoke.mjs, Node found here).
add_executable(nimrtc_wasm_smoke_browser wasm_smoke.cpp)
set_target_properties(nimrtc_wasm_smoke_browser PROPERTIES SUFFIX ".html")
target_link_libraries(nimrtc_wasm_smoke_browser PRIVATE
    nimrtc_engine
    nimrtc::dtls
    nimrtc::ice
    nimrtc::opus
    nimrtc::srtp
    nimrtc::sdp
)
target_compile_options(nimrtc_wasm_smoke_browser PRIVATE -pthread)
target_link_options(nimrtc_wasm_smoke_browser PRIVATE
    -pthread
    -sALLOW_MEMORY_GROWTH=1
    -sEXIT_RUNTIME=1
    -sPROXY_TO_PTHREAD=1
    "--shell-file=${CMAKE_CURRENT_SOURCE_DIR}/shell.html"
    "--preload-file=${CMAKE_SOURCE_DIR}/src/third_party/wolfssl/src/certs/server-ecc.pem@/certs/server-ecc.pem"
    "--preload-file=${CMAKE_SOURCE_DIR}/src/third_party/wolfssl/src/certs/ecc-key.pem@/certs/ecc-key.pem"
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
if(NODE_EXECUTABLE)
    add_test(NAME wasm_smoke
             COMMAND ${NODE_EXECUTABLE}
                     $<TARGET_FILE:nimrtc_wasm_smoke>
                     /certs/server-ecc.pem /certs/ecc-key.pem)
    set_tests_properties(wasm_smoke PROPERTIES
        LABELS "wasm;smoke"
        TIMEOUT 180)

    # The same smoke in headless Chrome, driven by browser_smoke.mjs (which
    # serves the page with the COOP/COEP headers SharedArrayBuffer needs and
    # reads the exit code from the page).  Chrome is located at run time --
    # CHROME_EXECUTABLE or the usual install paths -- so a host without a
    # browser fails the test with a clear message rather than skipping it
    # silently.  It is a separate ctest entry so CI can run it as its own
    # step with its own name.
    add_test(NAME wasm_smoke_browser
             COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/browser_smoke.mjs
                     nimrtc_wasm_smoke_browser.html)
    set_tests_properties(wasm_smoke_browser PROPERTIES
        WORKING_DIRECTORY $<TARGET_FILE_DIR:nimrtc_wasm_smoke_browser>
        LABELS "wasm;smoke;browser"
        TIMEOUT 300)
endif()
endif()  # NIMRTC_BUILD_WASM_SMOKE

# ----------------------------------------------------------------------------
# wasm32 unit tests: the pure-logic module suites (sdp / rtp / jb / bwe),
# built against the wasm targets and run under Node by ctest.
#
# These suites do not touch sockets or the clock-backed engine, so they are
# also the ones whose behaviour must not depend on the wasm platform layer:
# a 64-bit size_t/pointer-width bug or a float-rounding difference shows up
# here as a plain test failure.  gtest_discovery cannot run a wasm binary at
# build time, so each suite is registered with add_test() and the Node
# command line; `node run.js --gtest_filter=...` selects a single case.
# ----------------------------------------------------------------------------
if(NIMRTC_BUILD_WASM_TESTS)
    if(NOT TARGET GTest::gtest_main)
        if(NIMRTC_FETCH_GTEST)
            set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
            set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
            set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
            add_subdirectory(${CMAKE_SOURCE_DIR}/src/third_party/googletest
                             ${CMAKE_BINARY_DIR}/_googletest_wasm_subbuild)
        else()
            message(FATAL_ERROR "wasm tests need GoogleTest (NIMRTC_FETCH_GTEST=ON)")
        endif()
    endif()

    set(WASM_TEST_LINK_OPTIONS
        -pthread
        -sALLOW_MEMORY_GROWTH=1
        -sEXIT_RUNTIME=1
        -sPROXY_TO_PTHREAD=1)

    # Coverage instrumentation for the wasm unit tests.  The compiler and
    # linker flags are applied globally in the top-level CMakeLists.txt (so
    # the module libraries are instrumented too); this directory only adds
    # what the profile needs at run time: the pre-js that mounts the host
    # directory (NIMRTC_COV_DIR, set by tools/wasm_coverage.*) so the
    # .profraw survives the process.  NODEFS is not in the default library
    # set, hence -lnodefs.js.
    if(NIMRTC_WASM_COVERAGE)
        list(APPEND WASM_TEST_LINK_OPTIONS
            "-lnodefs.js"
            "--pre-js=${CMAKE_CURRENT_SOURCE_DIR}/coverage_pre.js")
    endif()

    # The pure-logic suites: source, the module target it tests, and a short
    # ctest label.
    function(nimrtc_add_wasm_test name source module)
        add_executable(${name} ${source})
        target_link_libraries(${name} PRIVATE ${module} GTest::gtest_main)
        target_compile_options(${name} PRIVATE -pthread)
        target_link_options(${name} PRIVATE ${WASM_TEST_LINK_OPTIONS})
        if(NODE_EXECUTABLE)
            add_test(NAME ${name}
                     COMMAND ${NODE_EXECUTABLE} $<TARGET_FILE:${name}>)
            set_tests_properties(${name} PROPERTIES
                LABELS "wasm;${module}"
                TIMEOUT 300)
        endif()
    endfunction()

    nimrtc_add_wasm_test(wasm_test_sdp
        ${CMAKE_SOURCE_DIR}/src/modules/sdp/tests/test_sdp.cpp nimrtc::sdp)
    nimrtc_add_wasm_test(wasm_test_rtp
        ${CMAKE_SOURCE_DIR}/src/modules/rtp/tests/test_rtp.cpp nimrtc::rtp)
    nimrtc_add_wasm_test(wasm_test_jb
        ${CMAKE_SOURCE_DIR}/src/modules/jb/tests/test_jb.cpp nimrtc::jb)
    nimrtc_add_wasm_test(wasm_test_bwe
        ${CMAKE_SOURCE_DIR}/src/modules/bwe/tests/test_bwe.cpp nimrtc::bwe)
    # `test_bwe.cpp` includes the BWE's module-internal headers
    # (`overuse_detector.hpp`, `trendline_estimator.hpp`) to test the
    # delay-gradient estimator directly.  The module's own test target adds
    # `../src` for exactly that reason; this one reuses the same source file,
    # so it needs the same include directory or the wasm leg fails to find
    # them (the native leg never noticed because it has its own target).
    target_include_directories(wasm_test_bwe PRIVATE
        ${CMAKE_SOURCE_DIR}/src/modules/bwe/src)
endif()  # NIMRTC_BUILD_WASM_TESTS

# ----------------------------------------------------------------------------
# Browser WebTransport client -- the wasm side of Case E.
#
# An executable that runs the nimrtc::web_transport_browser backend inside a
# real browser against a real WebTransport server (demo-wtserver, native).
# The target is always built (so the code stays compiling); the ctest entry
# is registered only when NIMRTC_WT_E2E_SERVER names the server binary, so a
# plain `ctest` does not need one.
# ----------------------------------------------------------------------------
add_executable(nimrtc_wt_client wt_browser_client.cpp)
set_target_properties(nimrtc_wt_client PROPERTIES SUFFIX ".html")
target_link_libraries(nimrtc_wt_client PRIVATE
    nimrtc::web_transport_browser
    nimrtc::plugins
)
target_compile_options(nimrtc_wt_client PRIVATE -pthread)
target_link_options(nimrtc_wt_client PRIVATE
    -pthread
    -sALLOW_MEMORY_GROWTH=1
    -sEXIT_RUNTIME=1
    -sPROXY_TO_PTHREAD=1
    # The browser WebTransport bridge resolves promises on the browser
    # event loop, so the C++ polling loop must yield to it (see tick()).
    -sASYNCIFY
    -sASYNCIFY_IMPORTS=emscripten_sleep
    "--shell-file=${CMAKE_CURRENT_SOURCE_DIR}/wt_client_shell.html"
)

set(NIMRTC_WT_E2E_SERVER "" CACHE FILEPATH
    "demo-wtserver binary; when set, ctest registers the browser WebTransport E2E")
if(NIMRTC_WT_E2E_SERVER AND NODE_EXECUTABLE)
    add_test(NAME wasm_wt_client_e2e
             COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/wt_client_smoke.mjs
                     $<TARGET_FILE:nimrtc_wt_client> ${NIMRTC_WT_E2E_SERVER})
    set_tests_properties(wasm_wt_client_e2e PROPERTIES
        LABELS "wasm;web_transport;browser;e2e"
        TIMEOUT 180)
elseif(NIMRTC_WT_E2E_SERVER)
    # A requested E2E that cannot be registered must not disappear: the
    # server is named but Node is missing, so the case would silently be
    # outside the gate again (next-development-plan P1-6).  Register it as
    # a test that fails and says why.
    message(WARNING "NIMRTC_WT_E2E_SERVER is set but node was not found; "
                    "wasm_wt_client_e2e cannot be registered")
    add_test(NAME wasm_wt_client_e2e
             COMMAND ${CMAKE_COMMAND} -E echo
                     "wasm_wt_client_e2e: node was not found on PATH")
    set_tests_properties(wasm_wt_client_e2e PROPERTIES
        LABELS "wasm;web_transport;browser;e2e"
        TIMEOUT 180
        # `echo` exits 0, so the failure has to come from the text.
        FAIL_REGULAR_EXPRESSION "node was not found")
endif()
