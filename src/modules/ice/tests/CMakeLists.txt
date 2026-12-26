# modules/ice/tests/CMakeLists.txt
# =============================================================================
# ICE transport module unit tests.
# Built via standard CMake + GoogleTest (FetchContent) directly so we have
# full control over include paths without depending on a correct DEPS
# invocation through nimrtc_add_test().
# =============================================================================

# Each module's tests subdirectory must call enable_testing() locally so its
# add_test() calls get written to a per-directory CTestTestfile.cmake.
# (The root-level enable_testing() doesn't recurse into subdirs by itself.)
enable_testing()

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
add_executable(test_ice_test test_ice.cpp)
add_executable(test_ice_log_volume_test test_ice_log_volume.cpp)
add_executable(test_consent_freshness_test test_consent_freshness.cpp)
add_executable(test_ice_restart_test test_ice_restart.cpp)
add_executable(test_turn_relay_test test_turn_relay.cpp)
add_executable(test_turn_tls_test test_turn_tls.cpp)
add_executable(test_ice_diagnostics_test test_ice_diagnostics.cpp)
add_executable(test_tcp_candidate_test test_tcp_candidate.cpp)
add_executable(test_tcp_framing_test test_tcp_framing.cpp)
add_executable(test_tcp_stun_test test_tcp_stun.cpp)
add_executable(test_ice_tcp_test test_ice_tcp.cpp)

# The VS multi-config generator sets LinkLibraryDependencies=false on
# Application targets, which strips transitive PUBLIC deps from the vcxproj.
# Enable the legacy behaviour so nimrtc_ice.lib's PUBLIC deps
# (nimrtc::core, nimrtc::plugins) appear in the link line.
set_target_properties(test_ice_test PROPERTIES
    VS_LINK_LIBRARY_DEPENDENCIES TRUE)
set_target_properties(test_ice_log_volume_test PROPERTIES
    VS_LINK_LIBRARY_DEPENDENCIES TRUE)
set_target_properties(test_consent_freshness_test PROPERTIES
    VS_LINK_LIBRARY_DEPENDENCIES TRUE)
set_target_properties(test_ice_restart_test PROPERTIES
    VS_LINK_LIBRARY_DEPENDENCIES TRUE)
set_target_properties(test_turn_relay_test PROPERTIES
    VS_LINK_LIBRARY_DEPENDENCIES TRUE)
set_target_properties(test_turn_tls_test PROPERTIES
    VS_LINK_LIBRARY_DEPENDENCIES TRUE)
set_target_properties(test_ice_diagnostics_test PROPERTIES
    VS_LINK_LIBRARY_DEPENDENCIES TRUE)
set_target_properties(test_tcp_candidate_test PROPERTIES
    VS_LINK_LIBRARY_DEPENDENCIES TRUE)
set_target_properties(test_tcp_framing_test PROPERTIES
    VS_LINK_LIBRARY_DEPENDENCIES TRUE)
set_target_properties(test_tcp_stun_test PROPERTIES
    VS_LINK_LIBRARY_DEPENDENCIES TRUE)
set_target_properties(test_ice_tcp_test PROPERTIES
    VS_LINK_LIBRARY_DEPENDENCIES TRUE)

nimrtc_apply_options(test_ice_test LENIENT)
nimrtc_link_libjuice(test_ice_test)

nimrtc_apply_options(test_ice_log_volume_test LENIENT)
nimrtc_link_libjuice(test_ice_log_volume_test)

nimrtc_apply_options(test_consent_freshness_test LENIENT)
nimrtc_link_libjuice(test_consent_freshness_test)

nimrtc_apply_options(test_ice_restart_test LENIENT)
nimrtc_link_libjuice(test_ice_restart_test)

nimrtc_apply_options(test_turn_relay_test LENIENT)
nimrtc_link_libjuice(test_turn_relay_test)

nimrtc_apply_options(test_turn_tls_test LENIENT)
nimrtc_link_libjuice(test_turn_tls_test)

nimrtc_apply_options(test_ice_diagnostics_test LENIENT)
nimrtc_link_libjuice(test_ice_diagnostics_test)
nimrtc_apply_options(test_tcp_candidate_test LENIENT)
nimrtc_link_libjuice(test_tcp_candidate_test)

nimrtc_apply_options(test_tcp_framing_test LENIENT)
nimrtc_link_libjuice(test_tcp_framing_test)

nimrtc_apply_options(test_tcp_stun_test LENIENT)
nimrtc_link_libjuice(test_tcp_stun_test)

nimrtc_apply_options(test_ice_tcp_test LENIENT)
nimrtc_link_libjuice(test_ice_tcp_test)


target_link_libraries(test_ice_test PRIVATE
    nimrtc::ice
    nimrtc::core
    nimrtc::plugins
    GTest::gtest_main
    GTest::gtest)

target_link_libraries(test_ice_log_volume_test PRIVATE
    nimrtc::ice
    nimrtc::core
    nimrtc::plugins
    GTest::gtest_main
    GTest::gtest)

target_link_libraries(test_consent_freshness_test PRIVATE
    nimrtc::ice
    nimrtc::core
    nimrtc::plugins
    GTest::gtest_main
    GTest::gtest)

target_link_libraries(test_ice_restart_test PRIVATE
    nimrtc::ice
    nimrtc::core
    nimrtc::plugins
    GTest::gtest_main
    GTest::gtest)
# The TURN relay test needs libjuice's *server* half (juice_server_create)
# to stand up an in-tree TURN server.  That is why the vendored libjuice
# build keeps NO_SERVER=OFF.
target_link_libraries(test_turn_relay_test PRIVATE
    nimrtc::ice
    nimrtc::core
    nimrtc::plugins
    GTest::gtest_main
    GTest::gtest)

# The TURN/TLS test needs libjuice's *server* half to stand up the
# plain-TCP negative control, and the ICE module's TLS client.  It also
# needs wolfSSL itself: the positive test stands a wolfSSL server up in
# process, and nimrtc::ice links wolfSSL PRIVATE, so the test names the
# vendored target directly.
target_link_libraries(test_turn_tls_test PRIVATE
    nimrtc::ice
    nimrtc::core
    nimrtc::plugins
    nimrtc_vendor_wolfssl
    GTest::gtest_main
    GTest::gtest)

# The positive TURN/TLS test needs the generated certificate pair.  It is
# a gitignored build artefact, so the test resolves it at runtime: the
# staged copy next to the binary (below), then this source-tree path.
target_compile_definitions(test_turn_tls_test PRIVATE
    NIMRTC_WOLFSSL_CERT_DIR="${CMAKE_SOURCE_DIR}/tests/wolfssl_dtls/certs")
nimrtc_copy_wolfssl_certs(test_turn_tls_test)

target_link_libraries(test_ice_diagnostics_test PRIVATE
    nimrtc::ice
    nimrtc::core
    nimrtc::plugins
    GTest::gtest_main
    GTest::gtest)

target_link_libraries(test_tcp_candidate_test PRIVATE
    nimrtc::ice
    nimrtc::core
    nimrtc::plugins
    GTest::gtest_main
    GTest::gtest)

target_link_libraries(test_tcp_framing_test PRIVATE
    nimrtc::ice
    nimrtc::core
    nimrtc::plugins
    GTest::gtest_main
    GTest::gtest)

target_link_libraries(test_tcp_stun_test PRIVATE
    nimrtc::ice
    nimrtc::core
    nimrtc::plugins
    GTest::gtest_main
    GTest::gtest)

target_link_libraries(test_ice_tcp_test PRIVATE
    nimrtc::ice
    nimrtc::core
    nimrtc::plugins
    GTest::gtest_main
    GTest::gtest)

# The framing and STUN tests reach into the module's src/ headers
# (tcp_framing.hpp, tcp_ice.hpp) that are not part of the public include dir.
target_include_directories(test_tcp_framing_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../src)
target_include_directories(test_tcp_stun_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../src)
# The default-bind TCP regression test drives TcpIceDriver directly.
target_include_directories(test_ice_tcp_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../src)

# NOTE: No top-level add_test() —see modules/audio3a/tests/CMakeLists.txt
# for the rationale (CMake 4.0 multi-config conditional bug).
if(COMMAND gtest_discover_tests)
    nimrtc_gtest_discover_tests(test_ice_test
        PROPERTIES TIMEOUT 30
        DISCOVERY_TIMEOUT 60)
    nimrtc_gtest_discover_tests(test_ice_log_volume_test
        PROPERTIES TIMEOUT 60
        DISCOVERY_TIMEOUT 60)
    nimrtc_gtest_discover_tests(test_consent_freshness_test
        PROPERTIES TIMEOUT 30
        DISCOVERY_TIMEOUT 60)
    nimrtc_gtest_discover_tests(test_ice_restart_test
        PROPERTIES TIMEOUT 60
        DISCOVERY_TIMEOUT 60)
    nimrtc_gtest_discover_tests(test_turn_relay_test
        PROPERTIES TIMEOUT 90
        DISCOVERY_TIMEOUT 60)
    nimrtc_gtest_discover_tests(test_turn_tls_test
        PROPERTIES TIMEOUT 120
        DISCOVERY_TIMEOUT 60)
    nimrtc_gtest_discover_tests(test_ice_diagnostics_test
        PROPERTIES TIMEOUT 120
        DISCOVERY_TIMEOUT 60)
    nimrtc_gtest_discover_tests(test_tcp_candidate_test
        PROPERTIES TIMEOUT 30
        DISCOVERY_TIMEOUT 60)
    nimrtc_gtest_discover_tests(test_tcp_framing_test
        PROPERTIES TIMEOUT 30
        DISCOVERY_TIMEOUT 60)
    nimrtc_gtest_discover_tests(test_tcp_stun_test
        PROPERTIES TIMEOUT 30
        DISCOVERY_TIMEOUT 60)
    nimrtc_gtest_discover_tests(test_ice_tcp_test
        PROPERTIES TIMEOUT 120
        DISCOVERY_TIMEOUT 60)
endif()
