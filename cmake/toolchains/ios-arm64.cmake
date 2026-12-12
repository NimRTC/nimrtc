# cmake/toolchains/ios-arm64.cmake
# ----------------------------------------------------------------------------
# Cross-compilation toolchain for iOS (arm64, device and simulator).
#
# The toolchain is deliberately *thin*: it teaches CMake that the build
# targets iOS (so `find_*`, `GNUInstallDirs` and `try_compile` agree),
# and points the compiler driver at the iOS SDK that ships with Xcode.
# Everything else — the vendored dependency builds, the module graph —
# is the same one the macOS leg uses.
#
# ## Why hand-written rather than `ios.toolchain.cmake`
#
# leetal/ios-cmake's toolchain is a 700-line script that also builds
# framework bundles, bitcode and multi-arch slices.  NimRTC's iOS
# milestone (C7's iOS leg) only needs a *static* library that an
# application's Xcode project links into, so the extra machinery is
# weight without a consumer.  A thin toolchain that sets the five
# variables CMake actually reads is easier to audit and cannot drift
# from what the build needs.
#
# ## Usage
#
#   cmake -B build-ios \
#         -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/ios-arm64.cmake \
#         -DNIMRTC_IOS_SDK=device     # or `simulator`
#
# The preset in CMakePresets.json (`ios-arm64`) wires this up.
#
# ## The two knobs
#
#   NIMRTC_IOS_SDK        "device" (iphoneos, arm64)   — default
#                         "simulator" (iphonesimulator, arm64)
#   NIMRTC_IOS_DEPLOYMENT_TARGET   minimum iOS version (default 16.0)
#
# The simulator slice on an Apple-silicon Mac is arm64, so the same
# `arm64` object code is produced; only the SDK and the deployment
# target differ.
# ----------------------------------------------------------------------------

# ---------------------------------------------------------------------------
# The iOS platform identity.
# ---------------------------------------------------------------------------
set(CMAKE_SYSTEM_NAME iOS)
set(CMAKE_SYSTEM_PROCESSOR arm64)

# ---------------------------------------------------------------------------
# SDK selection.
#
# `xcrun --sdk <name> --show-sdk-path` is the supported way to find the
# SDK; hard-coding `/Applications/Xcode.app/...` breaks the moment Xcode
# is installed elsewhere or more than once.  The *name* is what
# distinguishes device from simulator:
#
#   iphoneos        → the device SDK
#   iphonesimulator → the simulator SDK
# ---------------------------------------------------------------------------
set(NIMRTC_IOS_SDK "device" CACHE STRING
    "iOS SDK to build against: device | simulator")
set(NIMRTC_IOS_DEPLOYMENT_TARGET "16.0" CACHE STRING
    "Minimum iOS deployment target")

# ---------------------------------------------------------------------------
# The SDK choice has to survive CMake's nested `try_compile()` projects.
#
# `try_compile` re-runs this toolchain file in a scratch project, and it
# forwards only `CMAKE_*` cache entries — a custom `NIMRTC_IOS_SDK` is
# NOT among them, so the nested run would silently fall back to the
# default below and append a *device* `-isysroot` on top of the
# simulator one.  The loser of that fight is whatever came first, and
# the compile check then fails with "building for iOS Simulator, but
# linking in .tbd built for iOS".
#
# Two fallbacks close that hole, in order:
#   1. the environment variable of the same name (inherited by the
#      nested CMake process, since the environment is),
#   2. sniffing `CMAKE_OSX_SYSROOT`, which *is* forwarded.
# ---------------------------------------------------------------------------
if(DEFINED ENV{NIMRTC_IOS_SDK} AND NOT "$ENV{NIMRTC_IOS_SDK}" STREQUAL "")
    set(NIMRTC_IOS_SDK "$ENV{NIMRTC_IOS_SDK}" CACHE STRING
        "iOS SDK to build against: device | simulator" FORCE)
elseif(CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
    set(NIMRTC_IOS_SDK "simulator" CACHE STRING
        "iOS SDK to build against: device | simulator" FORCE)
endif()

if(NIMRTC_IOS_SDK STREQUAL "simulator")
    set(_nimrtc_ios_sdk_name "iphonesimulator")
else()
    set(_nimrtc_ios_sdk_name "iphoneos")
endif()

execute_process(
    COMMAND xcrun --sdk ${_nimrtc_ios_sdk_name} --show-sdk-path
    OUTPUT_VARIABLE _nimrtc_ios_sdk_path
    OUTPUT_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE _nimrtc_ios_sdk_rc)

if(NOT _nimrtc_ios_sdk_rc EQUAL 0 OR NOT EXISTS "${_nimrtc_ios_sdk_path}")
    message(FATAL_ERROR
        "ios-arm64: `xcrun --sdk ${_nimrtc_ios_sdk_name} --show-sdk-path` "
        "failed or returned a path that does not exist.  Install Xcode "
        "and run `xcode-select --install` (or accept the licence).")
endif()

message(STATUS
    "ios-arm64 toolchain: SDK=${_nimrtc_ios_sdk_name} "
    "(${_nimrtc_ios_sdk_path}), deployment target ${NIMRTC_IOS_DEPLOYMENT_TARGET}")

# The sysroot is the SDK; a cross build must find platform frameworks
# (Foundation, CoreFoundation, ...) there rather than in the host's
# /System/Library.
set(CMAKE_OSX_SYSROOT "${_nimrtc_ios_sdk_path}")

# ---------------------------------------------------------------------------
# The target triple.
#
# `-isysroot` alone is NOT enough to select the simulator: with only
# `-arch arm64 -isysroot <iPhoneSimulator SDK>` clang still emits a
# *device* Mach-O (LC_BUILD_VERSION platform 2 / iOS), and the archive
# then fails to link into a simulator application with a platform
# mismatch.  The triple is what carries the platform, and the suffix is
# the difference:
#
#   device     arm64-apple-ios16.0
#   simulator  arm64-apple-ios16.0-simulator
#
# `-target` also sets the deployment target, so `-mios-version-min` is
# deliberately not used alongside it — the two spellings of the same
# setting can disagree.
# ---------------------------------------------------------------------------
if(NIMRTC_IOS_SDK STREQUAL "simulator")
    set(_nimrtc_ios_triple
        "arm64-apple-ios${NIMRTC_IOS_DEPLOYMENT_TARGET}-simulator")
else()
    set(_nimrtc_ios_triple
        "arm64-apple-ios${NIMRTC_IOS_DEPLOYMENT_TARGET}")
endif()

set(_nimrtc_ios_arch_flag "-target ${_nimrtc_ios_triple}")

# The compiler driver: Xcode's clang, found through the SDK selection
# above (xcrun resolves it).  Hard-coding /usr/bin/clang would pick the
# *host* clang on a machine whose active developer dir is different.
execute_process(
    COMMAND xcrun --sdk ${_nimrtc_ios_sdk_name} --find clang
    OUTPUT_VARIABLE _nimrtc_ios_cc
    OUTPUT_STRIP_TRAILING_WHITESPACE)
execute_process(
    COMMAND xcrun --sdk ${_nimrtc_ios_sdk_name} --find clang++
    OUTPUT_VARIABLE _nimrtc_ios_cxx
    OUTPUT_STRIP_TRAILING_WHITESPACE)

if(NOT EXISTS "${_nimrtc_ios_cc}")
    message(FATAL_ERROR
        "ios-arm64: `xcrun --sdk ${_nimrtc_ios_sdk_name} --find clang` "
        "did not resolve a compiler.")
endif()

set(CMAKE_C_COMPILER   "${_nimrtc_ios_cc}"   CACHE FILEPATH "")
set(CMAKE_CXX_COMPILER "${_nimrtc_ios_cxx}"  CACHE FILEPATH "")
set(CMAKE_OBJC_COMPILER   "${_nimrtc_ios_cc}"  CACHE FILEPATH "")
set(CMAKE_OBJCXX_COMPILER "${_nimrtc_ios_cxx}" CACHE FILEPATH "")

# ar / ranlib come from the Xcode toolchain, but they are
# host-executables (they run on the build machine), so `xcrun --find`
# is the right way to get them -- not a sysroot lookup.
execute_process(COMMAND xcrun --find ar
                OUTPUT_VARIABLE _nimrtc_ios_ar
                OUTPUT_STRIP_TRAILING_WHITESPACE)
execute_process(COMMAND xcrun --find ranlib
                OUTPUT_VARIABLE _nimrtc_ios_ranlib
                OUTPUT_STRIP_TRAILING_WHITESPACE)
execute_process(COMMAND xcrun --find lipo
                OUTPUT_VARIABLE _nimrtc_ios_lipo
                OUTPUT_STRIP_TRAILING_WHITESPACE)
set(CMAKE_AR     "${_nimrtc_ios_ar}"     CACHE FILEPATH "")
set(CMAKE_RANLIB "${_nimrtc_ios_ranlib}" CACHE FILEPATH "")
set(CMAKE_LIPO   "${_nimrtc_ios_lipo}"   CACHE FILEPATH "")

# ---------------------------------------------------------------------------
# Flags.
#
# `-isysroot` is added explicitly as well as through CMAKE_OSX_SYSROOT:
# the vendored third-party builds (wolfSSL, libjuice, …) invoke their
# own compiler detection and do not always inherit the sysroot from the
# parent project.
# ---------------------------------------------------------------------------
set(CMAKE_C_FLAGS_INIT
    "${_nimrtc_ios_arch_flag} -isysroot ${_nimrtc_ios_sdk_path}")
set(CMAKE_CXX_FLAGS_INIT
    "${_nimrtc_ios_arch_flag} -isysroot ${_nimrtc_ios_sdk_path}")
set(CMAKE_OBJCXX_FLAGS_INIT
    "${_nimrtc_ios_arch_flag} -isysroot ${_nimrtc_ios_sdk_path}")

set(CMAKE_EXE_LINKER_FLAGS_INIT
    "${_nimrtc_ios_arch_flag}")
set(CMAKE_SHARED_LINKER_FLAGS_INIT
    "${_nimrtc_ios_arch_flag}")

# `CMAKE_FIND_ROOT_PATH_MODE_*` keeps `find_library`/`find_package`
# inside the sysroot for *targets*, while the host tools used while
# building (python, perl, …) are looked up normally.
set(CMAKE_FIND_ROOT_PATH "${_nimrtc_ios_sdk_path}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# A cross build cannot *run* the binaries it produces, so CMake must
# not try.  The tests are host-side anyway (see the preset's
# NIMRTC_BUILD_TESTS=OFF).
set(CMAKE_CROSSCOMPILING_EMULATOR "")
