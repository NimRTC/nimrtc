# modules/audio_device/CMakeLists.txt
# ----------------------------------------------------------------------------
# The audio-device module (remote-desktop plan Track F, F2).
#
# This module owns the *device* half of the audio path:
#
#   - the shared bounded ring buffer between the device thread and the
#     host (the same "bounded queue with an explicit drop policy" idea
#     the video-capture module's CaptureQueue implements),
#   - the PortAudio-backed capture and playback devices (the ONE
#     cross-platform backend RD-10 asks for, instead of three
#     hand-written platform backends),
#   - the synthetic device that makes the whole layer testable on a CI
#     machine with no sound card,
#   - and the device-loss (hot-unplug) path, which is a *clean error*,
#     never a crash.
#
# The *seam* half (F1) lives in src/plugins/:
#
#   - plugins/audio_device.hpp  (the shared device vocabulary)
#   - plugins/audio_source.hpp  (IAudioSource + IAudioSourceFactory)
#   - plugins/audio_sink.hpp    (IAudioSink + IAudioSinkFactory)
#
# Per Layout Invariant 3 (AGENTS.md): the module is self-contained --
# own CMakeLists.txt, include/, src/, tests/ -- and depends only on
# nimrtc::core, nimrtc::plugins (the seams it implements) and the
# vendored PortAudio.
#
# The engine wiring (plan F3 — reporting the played-out samples to the
# 3A's `set_render_delivered()`) is a SEPARATE item and lives in
# src/engine/.  This module only provides the substrate: the sink knows
# exactly how many samples it consumed.
# ----------------------------------------------------------------------------
set(NIMRTC_AUDIO_DEVICE_SOURCES
    src/audio_device.cpp
    # The playback-progress tracker (remote-desktop plan F3): the sink
    # reports how many samples it actually played out, so the 3A's AEC
    # reference stays aligned.
    src/playback_progress.cpp
    # The AEC-delay estimator (remote-desktop plan F4): the
    # loudspeaker -> microphone loop delay is measured (or configured).
    src/aec_delay.cpp
    # The two-source mixer (remote-desktop plan F6): the microphone and
    # the system audio, mixed or kept separate by configuration.
    src/mixer.cpp
    src/portaudio_backend.cpp
    src/resampler.cpp
    src/ring_buffer.cpp
    src/synthetic_backend.cpp
    # The system-audio (loopback) capture device (remote-desktop plan
    # F6): the factory, the device identity and the CI-testable
    # synthetic device, plus the platform half (WASAPI / Core Audio /
    # PulseAudio).
    src/system_audio.cpp
    src/system_audio_platform.cpp
    # v1.4.x Track C (C7): the Android AAudio backend.  Compiled on
    # every platform; off Android the factories return nullptr.
    src/aaudio_backend.cpp
    # v1.4.x Track C (C8): the OpenHarmony OHAudio backend.  Compiled on
    # every platform; off OHOS the factories return nullptr.
    src/ohaudio_backend.cpp
    # Embodied-AI P1: the direct ALSA backend (I2S microphone / speaker on
    # an embedded SoC).  The device logic is portable and driven through the
    # private AlsaPcmDevice seam; alsa_pcm_linux.cpp is the libasound half,
    # compiled only when the ALSA development headers are found.
    src/alsa_direct_backend.cpp
    src/alsa_pcm_linux.cpp
    )

add_library(nimrtc_audio_device STATIC
    ${NIMRTC_AUDIO_DEVICE_SOURCES}
    )

nimrtc_apply_options(nimrtc_audio_device)
target_link_libraries(nimrtc_audio_device
    PUBLIC
        nimrtc::core
        nimrtc::plugins
    )

target_include_directories(nimrtc_audio_device
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE
        ${CMAKE_BINARY_DIR}/include)

target_compile_definitions(nimrtc_audio_device
    PUBLIC NIMRTC_HAS_AUDIO_DEVICE=1)

# Embodied-AI P1: the direct ALSA backend.  The probe below decides the
# value and applies it once — `NIMRTC_HAS_ALSA=1` when the ALSA development
# headers are present, `0` otherwise (the libasound half stays out of the
# build and every other backend is untouched).
#
# The default used to be a `PRIVATE NIMRTC_HAS_ALSA=0` on the line above,
# with the Linux probe adding `=1` afterwards.  Both are on the same target,
# so a Linux host *with* libasound2-dev got `-DNIMRTC_HAS_ALSA=0
# -DNIMRTC_HAS_ALSA=1` and the build died on `"NIMRTC_HAS_ALSA" redefined
# [-Werror]` — the ALSA path could only ever build on a host without ALSA.
# One definition, decided after the probe, is the only shape that works for
# both cases.
set(NIMRTC_HAS_ALSA 0)

# PortAudio (MIT, vendored).  The helper sets NIMRTC_USE_PORTAUDIO=1 or
# =0 depending on whether the vendored tree is available, so the module
# compiles its "no PortAudio backend" path when the submodule is not
# populated.
nimrtc_link_vendor_portaudio(nimrtc_audio_device)

# libsamplerate (BSD-2-Clause, vendored) — the sample-rate converter
# behind the module's `Resampler` (remote-desktop plan F5).  The helper
# sets NIMRTC_HAS_LIBSAMPLERATE=1 or =0 depending on whether the
# vendored tree is available, so the module compiles its pure-C++
# linear-interpolation fallback when the submodule is not populated or
# the vendored switch is off.  No system samplerate is ever linked (L5).
nimrtc_link_vendor_libsamplerate(nimrtc_audio_device)

# The system-audio (loopback) backend on Windows uses WASAPI directly
# (IMMDeviceEnumerator / IAudioClient with AUDCLNT_STREAMFLAGS_LOOPBACK).
# The import libraries are the Windows SDK's, not a third-party
# dependency, so L5 is unaffected.
if(WIN32)
    target_link_libraries(nimrtc_audio_device PRIVATE ole32)
endif()

# v1.4.x Track C (C7): the Android AAudio backend.  AAudio is part of the
# NDK's platform library, so it is a system import library (like ole32
# above), not a third-party dependency (L5 unaffected).
if(ANDROID)
    target_link_libraries(nimrtc_audio_device PRIVATE aaudio)
endif()

# v1.4.x Track C (C8): the OpenHarmony OHAudio backend.  libohaudio is the
# OHOS NDK's platform library (sysroot/usr/lib/<triple>/libohaudio.so), so
# it is a system import library too (L5 unaffected).
if(CMAKE_SYSTEM_NAME STREQUAL "OHOS")
    target_link_libraries(nimrtc_audio_device PRIVATE ohaudio)
    target_compile_definitions(nimrtc_audio_device PRIVATE __OHOS__=1)
endif()

# Embodied-AI P1: the direct ALSA backend (I2S microphone / speaker).
#
# libasound is the platform's own audio library on Linux (the kernel's ALSA
# userspace half), not a third-party dependency NimRTC would have to
# vendor -- the same way aaudio and ohaudio above are NDK platform
# libraries (L5 unaffected).  When the ALSA development headers are absent
# (a Windows / macOS / Android host, or a cross toolchain without the
# target sysroot's alsa-lib) the probe leaves NIMRTC_HAS_ALSA=0: the
# libasound half is not compiled, `alsa_direct_available()` is false and
# nothing is registered.  Every other backend is unaffected.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT ANDROID)
    find_path(NIMRTC_ALSA_INCLUDE_DIR
        NAMES alsa/asoundlib.h
        DOC "ALSA development headers (libasound2-dev)")
    find_library(NIMRTC_ALSA_LIBRARY
        NAMES asound
        DOC "The ALSA userspace library (libasound)")

    if(NIMRTC_ALSA_INCLUDE_DIR AND NIMRTC_ALSA_LIBRARY)
        target_include_directories(nimrtc_audio_device PRIVATE
            ${NIMRTC_ALSA_INCLUDE_DIR})
        target_link_libraries(nimrtc_audio_device PRIVATE
            ${NIMRTC_ALSA_LIBRARY})
        set(NIMRTC_HAS_ALSA 1)
        message(STATUS "  ALSA (direct backend): ${NIMRTC_ALSA_LIBRARY}")
    else()
        message(STATUS "  ALSA (direct backend): not found — "
                       "the alsa-direct backend is not compiled in")
    endif()
endif()

# The single definition the module compiles against (see the note next to
# `set(NIMRTC_HAS_ALSA 0)` above).
target_compile_definitions(nimrtc_audio_device PRIVATE
    NIMRTC_HAS_ALSA=${NIMRTC_HAS_ALSA})

# v1.4.x Track C (P2.1): the iOS AVAudioSession + RemoteIO backend.
# AVFAudio / AudioToolbox / CoreAudio / Foundation are iOS SDK frameworks
# (platform libraries, like ole32 above), so L5 is unaffected.
#
# The source is Objective-C++ (`.mm`) because AVAudioSession is an
# Objective-C class: on iOS it is compiled with the OBJCXX language, on
# every other platform as plain C++ (the stub half, which includes no
# Apple headers).
target_sources(nimrtc_audio_device PRIVATE src/avaudiosession_backend.mm)
if(APPLE)
    enable_language(OBJCXX)
    set_source_files_properties(src/avaudiosession_backend.mm
        PROPERTIES LANGUAGE OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 20)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
else()
    # Off Apple the file is the plain-C++ stub half (it includes no
    # Apple headers); `.mm` is not a C++ extension to every generator, so
    # say so explicitly.
    set_source_files_properties(src/avaudiosession_backend.mm
        PROPERTIES LANGUAGE CXX)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    find_library(NIMRTC_IOS_AVFAUDIO AVFAudio)
    find_library(NIMRTC_IOS_AUDIOTOOLBOX AudioToolbox)
    find_library(NIMRTC_IOS_COREAUDIO CoreAudio)
    find_library(NIMRTC_IOS_FOUNDATION Foundation)
    target_link_libraries(nimrtc_audio_device PRIVATE
        ${NIMRTC_IOS_AVFAUDIO}
        ${NIMRTC_IOS_AUDIOTOOLBOX}
        ${NIMRTC_IOS_COREAUDIO}
        ${NIMRTC_IOS_FOUNDATION})
endif()

add_library(nimrtc::audio_device ALIAS nimrtc_audio_device)

# Tests
if(NIMRTC_BUILD_TESTS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
    # ensure a CTestTestfile.cmake gets generated at this level so ctest
    # can recurse into the tests/ subdir from src/modules/ (CMake 4.0 VS
    # generator quirk — same pattern as modules/rtp).
    enable_testing()
    add_subdirectory(tests)
endif()
