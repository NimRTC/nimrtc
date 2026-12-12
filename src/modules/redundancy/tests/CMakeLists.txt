# modules/redundancy/tests/CMakeLists.txt
# =============================================================================
# redundancy module tests
# =============================================================================

find_package(GTest QUIET)

if(NOT GTEST_FOUND)
    if(NIMRTC_FETCH_GTEST)
        # GTest::gtest_main is normally provided by cmake/NimRTCTest.cmake via
        # add_subdirectory(src/third_party/googletest). Only fall back here if
        # we're being built standalone (e.g. module-only build).
        if(NOT TARGET GTest::gtest_main)
            set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
            set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
            set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
            add_subdirectory(${CMAKE_SOURCE_DIR}/src/third_party/googletest ${CMAKE_BINARY_DIR}/_googletest_module_subbuild)
        endif()
    else()
        message(FATAL_ERROR "GoogleTest not found")
    endif()
endif()


# CTest labels for gate.scope (ADR-097): <module> for this directory's tests.
include(NimRTCTestLabels)
add_executable(test_redundancy
    test_redundancy.cpp
    )

set_target_properties(test_redundancy PROPERTIES
    VS_LINK_LIBRARY_DEPENDENCIES TRUE)

nimrtc_apply_options(test_redundancy LENIENT)

target_link_libraries(test_redundancy PRIVATE
    nimrtc::redundancy
    nimrtc::core
    GTest::gtest_main
    GTest::gtest)

add_test(NAME modules_redundancy_tests_test_redundancy
         COMMAND test_redundancy)
set_tests_properties(modules_redundancy_tests_test_redundancy
                     PROPERTIES TIMEOUT 30)

if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_redundancy
        PROPERTIES TIMEOUT 30
        DISCOVERY_TIMEOUT 60)
endif()
