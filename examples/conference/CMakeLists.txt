cmake_minimum_required(VERSION 3.20)
project(nimrtc_conference LANGUAGES CXX)

# The sample is a host project: it consumes the *installed* engine through
# the public package (spec §需求 1).  It builds against an install root
#   cmake -S examples/conference -B build/conference \
#     -DCMAKE_PREFIX_PATH=<install-root>
# (cxx_std_20 comes from nimrtc::engine's INTERFACE_COMPILE_FEATURES).
find_package(NimRTC 1.0 REQUIRED CONFIG)

add_executable(conference conference.cpp)
target_link_libraries(conference PRIVATE nimrtc::engine)

# The Windows bundle links the dynamic CRT (MultiThreadedDLL); a host that
# compiles with the default (static) runtime cannot load the engine DLL.
# The engine header carries UTF-8 (Chinese) doc comments, so MSVC must read
# it as UTF-8; under a legacy code page the comments mis-parse and members
# drop out (mirrors examples/sdk-sample/CMakeLists.txt).
if(MSVC)
  set_property(TARGET conference PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
  target_compile_options(conference PRIVATE /utf-8)
endif()
