# NimRTCTestLabels.cmake
# ----------------------------------------------------------------------------
# Attach CTest LABELS to every test of a directory, derived from where the
# directory sits in the tree.
#
# Why
# ---
# zelto's `gate.scope` (ADR-097) narrows a gate run to the CTest cases whose
# labels match the slice's write-set.  That only helps if the cases carry
# labels, and only if the labels say which part of the tree a case belongs to.
# Before this file existed nimrtc had almost no labels, so a scope rule could
# match nothing at all -- and a rule that matches nothing is a gate that
# verifies nothing.
#
# Two mechanisms, because a directory's tests come from two places
# -----------------------------------------------------------------
# 1. Plain `add_test()` entries (wrapper executables, standalone E2E / DTLS
#    binaries) are registered at *configure* time, so the directory default
#    applies to them:
#        set_directory_properties(PROPERTIES LABELS "<label>")
#
# 2. `gtest_discover_tests()` registers one CTest entry per GTest case at
#    *ctest* time, from the generated `<target>[N]_tests.cmake` include file.
#    Directory defaults do **not** reach those entries -- verified on CMake
#    4.0: a test added through an include file carries no LABELS even when
#    the directory sets them, because the directory default is applied to
#    `add_test()` calls made while the directory is being configured.
#    The only place to attach a label to a discovered case is
#    `gtest_discover_tests(... PROPERTIES LABELS ...)`, so this file provides
#        nimrtc_gtest_discover_tests(<target> [<gtest args>...])
#    which appends the label and forwards everything else.
#
#    This is an explicit wrapper rather than a shadowing redefinition of
#    `gtest_discover_tests` on purpose: every module test directory calls
#    `find_package(GTest)` again, which re-includes `GoogleTest.cmake` and
#    redefines the command -- a shadow would be silently undone (and, when
#    several directories each install one, the `_gtest_discover_tests`
#    self-reference recurses until CMake's depth limit).  A wrapper with its
#    own name has neither problem.
#
# Usage
# -----
#     include(NimRTCTestLabels)      # once, near the top of the file
#     ...
#     nimrtc_gtest_discover_tests(my_test
#         PROPERTIES TIMEOUT 30
#         DISCOVERY_TIMEOUT 60)
#
# Label scheme
# ------------
#     src/modules/<name>/tests/  ->  <name>        (ice, sdp, audio3a, ...)
#     src/engine/tests/          ->  engine
#     src/plugins/tests/         ->  plugins
#     src/core/tests/            ->  core
#     tests/ and anything else   ->  integration   (cross-module)
#
# The catch-all matters: an unlabelled test is invisible to every scope rule,
# i.e. silently skipped whenever the gate narrows -- exactly the false-green
# failure mode ADR-097 guards against.  "integration" is both the honest
# bucket for "spans modules" and the safe default for "unknown".
# ----------------------------------------------------------------------------

# Derive the label for the current directory into <out_var>.
function(nimrtc_test_label out_var)
    file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}" _dir)
    if(_dir MATCHES "/src/modules/([^/]+)/tests$")
        set(_label "${CMAKE_MATCH_1}")
    elseif(_dir MATCHES "/src/engine/tests")
        set(_label "engine")
    elseif(_dir MATCHES "/src/plugins/tests")
        set(_label "plugins")
    elseif(_dir MATCHES "/src/core/tests")
        set(_label "core")
    else()
        set(_label "integration")
    endif()
    set(${out_var} "${_label}" PARENT_SCOPE)
endfunction()

# Directory default -- covers the plain add_test() entries.
nimrtc_test_label(_nimrtc_test_label)
set_directory_properties(PROPERTIES LABELS "${_nimrtc_test_label}")

# gtest_discover_tests with this directory's label appended.
function(nimrtc_gtest_discover_tests target)
    if(NOT COMMAND gtest_discover_tests)
        return()
    endif()
    nimrtc_test_label(_labels)
    gtest_discover_tests(${target} ${ARGN} PROPERTIES LABELS "${_labels}")
endfunction()
