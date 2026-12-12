# NimRTCTest.cmake
# ----------------------------------------------------------------------------
# Standardised unit-test target.
#
# Usage:
#     include(NimRTCTest)
#     nimrtc_add_test(test_jb modules/jb/tests/test_jb.cpp)
#
# NOTE: NIMRTC_FETCH_GTEST is initialised by the top-level CMakeLists.txt
# BEFORE this file is included. If you call include(NimRTCTest) from another
# entry point, declare that cache var first.
# ----------------------------------------------------------------------------

# Early exit when tests are disabled — makes nimrtc_add_test a no-op so
# module-level tests/CMakeLists.txt files are still parsed without errors.
if(NOT NIMRTC_BUILD_TESTS)
    include_guard(GLOBAL)
    function(nimrtc_add_test source)
        # no-op
    endfunction()
    return()
endif()

find_package(GTest QUIET)

if(NOT GTEST_FOUND)
    if(NIMRTC_FETCH_GTEST)
        message(STATUS "GoogleTest not found locally — using vendored copy at src/third_party/googletest")
        # Upstream googletest CMakeLists exposes these options; we disable
        # BUILD_GMOCK because tests/ do not use MOCK_METHOD (verified 2026-09-05).
        # Users who want googlemock can re-enable it via -DBUILD_GMOCK=ON.
        set(BUILD_GMOCK OFF CACHE BOOL "Build GoogleMock as part of vendored googletest" FORCE)
        set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
        set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
        add_subdirectory(src/third_party/googletest)
    else()
        message(FATAL_ERROR
            "GoogleTest not found. Either:\n"
            "  1. install it (apt install libgtest-dev, etc.), OR\n"
            "  2. set NIMRTC_FETCH_GTEST=ON (default), OR\n"
            "  3. set NIMRTC_BUILD_TESTS=OFF for now")
    endif()
endif()

# -----------------------------------------------------------------------------
# WolfSSL test certificates
#
# DTLS tests need server-ecc.pem and ecc-key.pem at runtime. The search paths
# in dtls_wolfssl_session.cpp are relative to the CWD when the test runs, which
# is the test output directory.  This helper appends a POST_BUILD custom command
# to the given test target that copies the two cert files from the generated
# cert directory into the test's output directory at build time.
# Call it from any test function that links nimrtc::dtls.
#
# The source is `tests/wolfssl_dtls/certs/`, NOT wolfSSL's own cert tree.
# The pair is produced by `scripts/build_dtls_cert.py` and that directory is
# gitignored (`.gitignore:227`) — it is a build artefact.  It used to be
# mirrored into `src/third_party/wolfssl/src/certs/`, but `server-ecc.pem` is
# **tracked** inside that submodule, so overwriting it left the submodule
# permanently `-dirty`.  Removed 2026-11-22.
#
# Consequence: the pair must exist before the build.  `zelto` generates it via
# `worktree.prepare` (ADR-095); a hand-driven build should run
# `python scripts/build_dtls_cert.py` first.  A missing source file makes the
# POST_BUILD step fail loudly — which is what we want: better a red build than
# a silently shipped SAN-less cert that Chrome rejects with alert 46.
#
# Two destinations are seeded, because the CWD a test actually runs with is not
# the same as the directory the executable lives in:
#
#   * `$<TARGET_FILE_DIR:target>/certs/` — next to the executable.  This is
#     what a developer sees when running the .exe by hand, and what the
#     relative lookup "certs/server-ecc.pem" finds when the CWD happens to
#     be the executable's directory.
#
#   * `${CMAKE_CURRENT_BINARY_DIR}/certs/` — the *test-file* directory,
#     i.e. the directory that owns the test's `CTestTestfile.cmake`.  CTest
#     sets a test's working directory to that directory, so this is the copy
#     the relative lookup actually finds when the suite runs under `ctest`.
#     On a multi-config generator the executable sits one level deeper
#     (`tests/<config>/`), which is exactly why seeding only the executable
#     directory left every DTLS-dependent engine test failing with
#     "wolfSSL_CTX setup failed".
#
# `CMAKE_CURRENT_BINARY_DIR` is evaluated in the *caller's* scope (CMake
# functions inherit the caller's variable scope), so it resolves to the
# binary dir of whichever test directory invoked this helper.
# -----------------------------------------------------------------------------
# All paths are resolved with `CMAKE_CURRENT_FUNCTION_LIST_DIR`, which
# CMake sets to the directory of the file that defines the function.
# Unlike `CMAKE_CURRENT_LIST_DIR`, it keeps the right value inside a
# function body without a capture-at-include-time workaround.
set(_nimrtc_wolfssl_cert_dir
    "${CMAKE_SOURCE_DIR}/tests/wolfssl_dtls/certs")

function(nimrtc_copy_wolfssl_certs target)
    # Guard against double-call (the same target may be staged from two
    # places in tests/CMakeLists.txt).  Use a global property, not a
    # dummy target: adding a target here would change the build graph
    # and could collide with a real target name.
    get_property(_already GLOBAL PROPERTY NIMRTC_CERTS_COPIED_${target})
    if(_already)
        return()
    endif()
    set_property(GLOBAL PROPERTY NIMRTC_CERTS_COPIED_${target} TRUE)
    # The pair is produced by the build, not by the caller: every CI job
    # used to run `scripts/generate_dtls_certs_ci.py` by hand before
    # configuring (fifteen copies of the step).  Now the build owns it
    # -- one `nimrtc_dtls_certs` target per tree (cmake/NimRTCRuntime.cmake)
    # -- and this test target only depends on it.  A test tree built
    # without it still fails loudly below, which is the intent: better a
    # red build than a silently SAN-less cert.
    if(TARGET nimrtc_dtls_certs)
        add_dependencies(${target} nimrtc_dtls_certs)
    endif()
    # POST_BUILD stages the two wolfssl certs into <target-dir>/certs/.
    #
    # The staging goes through `cmake/NimRTCStageCerts.cmake` rather than
    # a bare `cmake -E copy_if_different`, because **many** test targets
    # stage the pair into the **same** destination directory: under
    # `make -j`, two of those POST_BUILD rules overlap, and
    # `copy_if_different` unlinks the destination before re-creating it --
    # so one copy deletes the file the other one just wrote, and the
    # other's confirming stat comes back ENOENT:
    #
    #   Error copying file (if different) from
    #   ".../tests/wolfssl_dtls/certs/ecc-key.pem" to
    #   ".../build/tests/certs/": No such file or directory
    #
    # The error names the source, so it reads as "the certificate is
    # missing" when the source was present all along.  The helper copies
    # to a unique scratch name and renames it into place, which is
    # atomic and therefore race-free.
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND}
            "-DNIMRTC_CERT_SRC=${_nimrtc_wolfssl_cert_dir}"
            "-DNIMRTC_CERT_DST=$<TARGET_FILE_DIR:${target}>/certs"
            -P "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/NimRTCStageCerts.cmake"
        # Also seed the CTest working directory (the test-file directory),
        # so `ctest` finds the certs via the relative "certs/server-ecc.pem"
        # lookup.  Only meaningful when the target lives under `<dir>/<cfg>/`
        # (multi-config generators); on a single-config generator the two
        # paths coincide and the second copy is a no-op.
        COMMAND ${CMAKE_COMMAND}
            "-DNIMRTC_CERT_SRC=${_nimrtc_wolfssl_cert_dir}"
            "-DNIMRTC_CERT_DST=${CMAKE_CURRENT_BINARY_DIR}/certs"
            -P "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/NimRTCStageCerts.cmake"
        COMMENT "Copy wolfssl certs to test output directory"
        VERBATIM)
endfunction()

# -----------------------------------------------------------------------------
# MsQuic runtime DLL
#
# `nimrtc::web_transport` links the msquic SHARED library, so any test
# executable that links the web_transport target (or its consumers) needs
# `msquic.dll` co-located at runtime — otherwise the gtest_discover_tests
# POST_BUILD probe (which runs the .exe to enumerate test cases) fails
# with STATUS_DLL_NOT_FOUND (0xc0000135) on Windows, or dyld errors on
# macOS / Linux.
#
# The copy itself lives in `cmake/NimRTCRuntime.cmake`, because the
# **examples** need it just as much — a shipped binary that cannot
# start is not a shipped binary.  This wrapper keeps the historical
# name working for the test tree.
#
# The DLL is per-config, so the path uses `$<CONFIG>`-style generator
# expressions.
#
# Pair this with `DISCOVERY_MODE PRE_TEST` on gtest_discover_tests so
# the discovery probe (which runs the .exe to enumerate cases) defers
# to test-time, by which point the POST_BUILD DLL copy has completed.
# Without PRE_TEST, the discovery still happens at build time, and the
# POST_BUILD copy hasn't fired yet, so the .exe is still DLL-less.
# -----------------------------------------------------------------------------
function(nimrtc_copy_msquic_dll target)
    nimrtc_stage_msquic_dll(${target})
endfunction()

# -----------------------------------------------------------------------------
# Standardised test target
# -----------------------------------------------------------------------------

function(nimrtc_add_test source)
    # Args after source are additional sources / dep targets
    set(multi_value_args DEPS)
    # cmake_parse_arguments signature:
    #   cmake_parse_arguments(<prefix> <options> <one_value_args>
    #                          <multi_value_args> <args>...)
    # DEPS is the *name* of a multi-value option; the actual values come
    # from the trailing ${ARGN}.
    cmake_parse_arguments(NIMRTC_TEST "" "" "DEPS" ${source} ${ARGN})

    # Test name = basename of source without .cpp
    get_filename_component(src_path ${source} ABSOLUTE)
    get_filename_component(src_dir  ${src_path} DIRECTORY)
    get_filename_component(src_name ${source} NAME_WLE)
    string(REPLACE "/tests/" "_test_" test_name ${src_dir})
    string(REPLACE "/" "_" test_name ${test_name})
    # Append the source filename (without .cpp) to ensure unique test names
    # when multiple test files live in the same directory.
    set(test_name "${test_name}_${src_name}")
    set(test_target "${src_name}_test")

    # -------------------------------------------------------------------------
    # The VS multi-config generator sets LinkLibraryDependencies=false on
    # Application targets, which strips transitive PUBLIC deps from the vcxproj.
    # We must set VS_LINK_LIBRARY_DEPENDENCIES=TRUE BEFORE target_link_libraries
    # — order matters: target_link_libraries() snapshots the link-deps table at
    # call time, and the property flip does not retroactively re-emit them
    # into the generated vcxproj's <AdditionalDependencies> list.
    # -------------------------------------------------------------------------
    add_executable(${test_target} ${src_path})
    nimrtc_apply_options(${test_target} LENIENT)
    set_target_properties(${test_target} PROPERTIES
        VS_LINK_LIBRARY_DEPENDENCIES TRUE)

    if(NIMRTC_TEST_DEPS)
        target_link_libraries(${test_target} PRIVATE
            ${NIMRTC_TEST_DEPS}
            GTest::gtest_main)
    else()
        target_link_libraries(${test_target} PRIVATE GTest::gtest_main)
    endif()

    # -------------------------------------------------------------------------
    # Include directories — all tests need core, plugins, and the generated
    # build/include/ directory.  Module-level tests (src/modules/<x>/tests/)
    # also need their own module include/ directory.
    # -------------------------------------------------------------------------
    set(test_includes
        "${CMAKE_SOURCE_DIR}/src/core/include"
        "${CMAKE_BINARY_DIR}/include"
        "${CMAKE_SOURCE_DIR}/src/plugins/include")

    # Detect module-level tests: src/modules/<name>/tests/*.cpp
    # In that case add src/modules/<name>/include as well.
    string(FIND "${src_dir}" "/modules/" modules_pos)
    if(modules_pos GREATER -1)
        # src_dir = .../src/modules/<name>/tests
        # parent = .../src/modules/<name>
        get_filename_component(module_root "${src_dir}" DIRECTORY)
        list(APPEND test_includes "${module_root}/include")
        get_filename_component(module_name "${module_root}" NAME)
    endif()

    target_include_directories(${test_target} PRIVATE ${test_includes})

    if(DEFINED module_name)
        # Module-level test.  Use $<TARGET_FILE> directly — it resolves to
        # `tests/<target>` on single-config (Linux Makefile) and
        # `tests/<CONFIG>/<target>.exe` on multi-config (Windows MSVC).
        # Earlier revisions prefixed "Debug/" via gen-expr, which doubled
        # the path under MSVC ($<TARGET_FILE> already includes the config
        # subdir) and made every wrapper test resolve to NOT_AVAILABLE.
        # Rely on `-C <config>` being passed to ctest (the standard CMake
        # convention) for multi-config builds.
        add_test(NAME ${test_name}
            COMMAND $<TARGET_FILE:${test_target}>)
    else()
        # Top-level test — same convention.
        add_test(NAME ${test_name}
            COMMAND $<TARGET_FILE:${test_target}>)
    endif()

    # gtest_discover_tests where supported.
    # Routed through nimrtc_gtest_discover_tests (cmake/NimRTCTestLabels.cmake)
    # so the discovered cases carry this directory's CTest label -- the label
    # a plain gtest_discover_tests() call would not get, because those entries
    # are registered at ctest time and never see the directory default.
    if(COMMAND gtest_discover_tests)
        if(COMMAND nimrtc_gtest_discover_tests)
            nimrtc_gtest_discover_tests(${test_target}
                PROPERTIES TIMEOUT 30
                DISCOVERY_TIMEOUT 60)
        else()
            gtest_discover_tests(${test_target}
                PROPERTIES TIMEOUT 30
                DISCOVERY_TIMEOUT 60)
        endif()
    endif()
endfunction()
