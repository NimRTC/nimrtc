# modules/video_codec_v4l2m2m/CMakeLists.txt
# ----------------------------------------------------------------------------
# V4L2 Memory-to-Memory hardware codec backend (embedded SoC).
#
# The encoder / decoder pair every SoC actually exposes: Rockchip (MPP),
# NVIDIA Jetson, Allwinner, NXP i.MX all put their video codec behind one
# /dev/videoN node with an OUTPUT and a CAPTURE queue (V4L2 M2M).
#
# Self-contained (Layout Invariant 3): it depends on nimrtc::core,
# nimrtc::plugins and nimrtc::video_frame -- the seams it implements --
# and on the Linux kernel headers on Linux.
#
# Portability: the kernel calls live behind the private M2mDevice
# interface (src/v4l2_device.hpp).  On a non-Linux host the opener
# returns nullptr, so the factory registers and open() reports
# kErrUnsupported -- the module compiles everywhere.
#
# Default OFF, like every other hardware backend: a host opts into it.
# ----------------------------------------------------------------------------
add_library(nimrtc_video_codec_v4l2m2m STATIC
    src/v4l2_codec.cpp
    src/v4l2m2m_linux.cpp
    )

nimrtc_apply_options(nimrtc_video_codec_v4l2m2m)

target_link_libraries(nimrtc_video_codec_v4l2m2m
    PUBLIC
        nimrtc::core
        nimrtc::plugins        # for plugins::IVideoEncoder / IVideoDecoder
        nimrtc::video_frame    # for VideoFrame / EncodedVideoFrame
    )

target_include_directories(nimrtc_video_codec_v4l2m2m
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_BINARY_DIR}/include)

target_compile_definitions(nimrtc_video_codec_v4l2m2m PUBLIC NIMRTC_HAS_V4L2M2M=1)

# The kernel headers come from the toolchain on Linux; no extra dependency.
if(NOT WIN32 AND NOT ANDROID AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # Nothing to link: V4L2 lives in libc.
endif()

add_library(nimrtc::video_codec_v4l2m2m ALIAS nimrtc_video_codec_v4l2m2m)

# Tests
if(NIMRTC_BUILD_TESTS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
    enable_testing()
    add_subdirectory(tests)
endif()
