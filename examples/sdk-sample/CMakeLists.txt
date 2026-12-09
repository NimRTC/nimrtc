cmake_minimum_required(VERSION 3.20)
project(nimrtc_sdk_sample LANGUAGES CXX)

# The sample is a host project: it consumes the *installed* engine through
# the public package (spec §五).  It builds against an install root
#   cmake -S examples/sdk-sample -B build/sdk-sample \
#     -DCMAKE_PREFIX_PATH=<install-root>
# (cxx_std_20 comes from nimrtc::engine's INTERFACE_COMPILE_FEATURES).
find_package(NimRTC 1.0 REQUIRED CONFIG)

add_executable(sdk-sample sdk-sample.cpp)
target_link_libraries(sdk-sample PRIVATE nimrtc::engine)

# The Windows bundle links the dynamic CRT (MultiThreadedDLL); a host that
# compiles with the default (static) runtime cannot load the engine DLL.
# The engine header carries UTF-8 (Chinese) doc comments, so MSVC must read
# it as UTF-8; under a legacy code page the comments mis-parse and members
# drop out (a host-side mirror of NimRTCOptions.cmake's /utf-8).
if(MSVC)
  set_property(TARGET sdk-sample PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
  target_compile_options(sdk-sample PRIVATE /utf-8)
endif()

# Stage runtime files from the installed SDK, so the host runs without PATH
# pointing into the source/build tree. Certificates may be supplied separately
# by a consumer of the standalone sample.
get_filename_component(_sdk_prefix "${NimRTC_DIR}/../../.." ABSOLUTE)
set(NIMRTC_SAMPLE_CERT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/wolfssl_dtls/certs"
    CACHE PATH "Directory containing the sample DTLS certificate and key")
if(WIN32)
  file(GLOB _sdk_runtime_dlls CONFIGURE_DEPENDS "${_sdk_prefix}/bin/*.dll")
  foreach(_dll IN LISTS _sdk_runtime_dlls)
    add_custom_command(TARGET sdk-sample POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_dll}" "$<TARGET_FILE_DIR:sdk-sample>"
      VERBATIM)
  endforeach()
endif()
foreach(_cert server-ecc.pem ecc-key.pem)
  if(NOT EXISTS "${NIMRTC_SAMPLE_CERT_DIR}/${_cert}")
    message(FATAL_ERROR "Missing ${_cert}; set NIMRTC_SAMPLE_CERT_DIR to a generated DTLS certificate directory")
  endif()
  add_custom_command(TARGET sdk-sample POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:sdk-sample>/certs"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${NIMRTC_SAMPLE_CERT_DIR}/${_cert}"
            "$<TARGET_FILE_DIR:sdk-sample>/certs/${_cert}"
    VERBATIM)
endforeach()
