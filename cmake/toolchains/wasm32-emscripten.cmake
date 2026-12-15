# cmake/toolchains/wasm32-emscripten.cmake
# ----------------------------------------------------------------------------
# Cross-compilation toolchain for WebAssembly (wasm32) via Emscripten.
#
# Requires an activated emsdk environment: `emcmake`/`emcc` on PATH, or
# EMSDK set so the SDK's emscripten/ directory is found.  The compiler
# wrappers are `emcc` / `em++`.
#
# Restrictions that come from the platform layer, not from this file:
#   * no msquic / quictls (WebTransport) -- there is no wasm32 platform
#     layer, so a wasm build must set NIMRTC_MODULE_WEB_TRANSPORT=OFF.
#   * threads need -pthread and a browser Worker (or node with
#     -sPROXY_TO_PTHREAD); the engine uses std::thread internally.  The
#     wasm preset puts -pthread in CMAKE_C/CXX_FLAGS (a cached variable
#     here would override this file, so it lives in the preset).
#
# Usage in CMakePresets.json:
#   "toolchainFile": "${sourceDir}/cmake/toolchains/wasm32-emscripten.cmake"
# ----------------------------------------------------------------------------

set(CMAKE_SYSTEM_NAME Emscripten)
set(CMAKE_SYSTEM_VERSION 1)
set(CMAKE_SYSTEM_PROCESSOR wasm32)

set(CMAKE_C_COMPILER   emcc)
set(CMAKE_CXX_COMPILER em++)
set(CMAKE_AR         emar CACHE FILEPATH "")
set(CMAKE_RANLIB     emranlib CACHE FILEPATH "")
set(CMAKE_C_COMPILER_WORKS 1)
set(CMAKE_CXX_COMPILER_WORKS 1)
# Tests are native executables; on wasm they would run under node, which the
# tree does not wire up.  Keep executables usable but do not try to run them.
set(CMAKE_CROSSCOMPILING_EMULATOR "")
