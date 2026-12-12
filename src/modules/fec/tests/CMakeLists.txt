# =============================================================================
# fec module tests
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

foreach(test_pair "test_fec_ulpfec;test_ulpfec.cpp" "test_fec_flexfec;test_flexfec.cpp" "test_fec_recovery;test_fec_recovery.cpp")
    list(GET test_pair 0 test_name)
    list(GET test_pair 1 test_source)
    add_executable(${test_name} ${test_source})

    set_target_properties(${test_name} PROPERTIES
        VS_LINK_LIBRARY_DEPENDENCIES TRUE)

    nimrtc_apply_options(${test_name} LENIENT)

    target_link_libraries(${test_name} PRIVATE
        nimrtc::fec
        nimrtc::core
        GTest::gtest_main
        GTest::gtest)

    add_test(NAME modules_fec_tests_${test_name}
             COMMAND ${test_name})
    set_tests_properties(modules_fec_tests_${test_name}
                         PROPERTIES TIMEOUT 30)

    if(COMMAND gtest_discover_tests)
        nimrtc_gtest_discover_tests(${test_name}
            PROPERTIES TIMEOUT 30
            DISCOVERY_TIMEOUT 60)
    endif()
endforeach()
