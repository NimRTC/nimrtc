# cmake/toolchains/ohos-x86_64.cmake
# ----------------------------------------------------------------------------
# Cross-compilation toolchain for OpenHarmony (OHOS) on x86_64.
#
# The aarch64 toolchain (ohos-aarch64.cmake) targets real devices; this one
# targets the HarmonyOS Emulator, which runs an x86_64 system image.  Both
# share the same OHOS SDK: native/sysroot ships aarch64/arm/x86_64 triples
# side by side, so only CMAKE_SYSTEM_PROCESSOR and the compiler target triple
# differ.
#
# Requires OHOS_SDK_NATIVE to point at the SDK's native/ directory (the one
# holding llvm/, sysroot/, build-tools/), or the env var of the same name.
#
# Usage:
#   cmake ... -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/ohos-x86_64.cmake
# ----------------------------------------------------------------------------

set(CMAKE_SYSTEM_NAME OHOS)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

set(OHOS_STL "c++_shared" CACHE STRING "OHOS C++ STL: c++_shared or c++_static")

if(NOT OHOS_SDK_NATIVE AND DEFINED ENV{OHOS_SDK_NATIVE})
    set(OHOS_SDK_NATIVE "$ENV{OHOS_SDK_NATIVE}" CACHE PATH "OHOS SDK native/ directory")
endif()
if(NOT OHOS_SDK_NATIVE)
    message(FATAL_ERROR
        "ohos-x86_64 toolchain: set OHOS_SDK_NATIVE to the OHOS SDK native/ directory")
endif()

# Host-agnostic layout: clang.exe on Windows, clang elsewhere.
find_program(_ohos_cc
    NAMES clang
    PATHS "${OHOS_SDK_NATIVE}/llvm/bin"
    NO_DEFAULT_PATH)
find_program(_ohos_cxx
    NAMES clang++
    PATHS "${OHOS_SDK_NATIVE}/llvm/bin"
    NO_DEFAULT_PATH)
if(NOT _ohos_cc OR NOT _ohos_cxx)
    message(FATAL_ERROR
        "ohos-x86_64 toolchain: clang/clang++ not found under ${OHOS_SDK_NATIVE}/llvm/bin")
endif()

set(CMAKE_C_COMPILER   "${_ohos_cc}")
set(CMAKE_CXX_COMPILER "${_ohos_cxx}")
set(CMAKE_C_COMPILER_TARGET   x86_64-linux-ohos)
set(CMAKE_CXX_COMPILER_TARGET x86_64-linux-ohos)

if(EXISTS "${OHOS_SDK_NATIVE}/sysroot")
    set(CMAKE_SYSROOT "${OHOS_SDK_NATIVE}/sysroot" CACHE PATH "")
else()
    message(FATAL_ERROR
        "ohos-x86_64 toolchain: ${OHOS_SDK_NATIVE}/sysroot not found")
endif()

set(CMAKE_SKIP_RPATH FALSE)
set(CMAKE_BUILD_WITH_INSTALL_RPATH FALSE)

message(STATUS
    "ohos-x86_64 toolchain: using ${_ohos_cc} / ${_ohos_cxx} "
    "(target x86_64-linux-ohos)")
