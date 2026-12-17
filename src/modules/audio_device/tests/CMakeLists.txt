# modules/audio_device/tests/CMakeLists.txt

# CTest labels for gate.scope (ADR-097): <module> for this directory's tests.
include(NimRTCTestLabels)
add_executable(test_audio_device
    test_audio_device.cpp
    )

target_link_libraries(test_audio_device
    PRIVATE
        nimrtc::audio_device
        nimrtc::core
        nimrtc::plugins
        GTest::gtest_main
    )

nimrtc_apply_options(test_audio_device LENIENT)

add_test(NAME audio_device_tests
         COMMAND test_audio_device)

# The resampler's tests (remote-desktop plan F5).  They are a separate
# binary so a resampler failure does not hide the device-layer results,
# and so the F5 acceptance criteria can be run on their own:
#   ctest -R resampler
add_executable(test_resampler
    test_resampler.cpp
    )

target_link_libraries(test_resampler
    PRIVATE
        nimrtc::audio_device
        nimrtc::core
        nimrtc::plugins
        GTest::gtest_main
    )

nimrtc_apply_options(test_resampler LENIENT)

add_test(NAME resampler_tests
         COMMAND test_resampler)

# The two-source mixer's tests (remote-desktop plan F6).  They are a
# separate binary so a mixer failure does not hide the device-layer
# results, and so the F6 acceptance criteria can be run on their own:
#   ctest -R mixer
add_executable(test_mixer
    test_mixer.cpp
    )

target_link_libraries(test_mixer
    PRIVATE
        nimrtc::audio_device
        nimrtc::core
        nimrtc::plugins
        GTest::gtest_main
    )

nimrtc_apply_options(test_mixer LENIENT)

add_test(NAME mixer_tests
         COMMAND test_mixer)

# The system-audio (loopback) capture device's tests (remote-desktop
# plan F6).  They are a separate binary because the F6 acceptance
# criterion spans both the factory and the synthetic device:
#   ctest -R system_audio
add_executable(test_system_audio
    test_system_audio.cpp
    )

target_link_libraries(test_system_audio
    PRIVATE
        nimrtc::audio_device
        nimrtc::core
        nimrtc::plugins
        GTest::gtest_main
    )

nimrtc_apply_options(test_system_audio LENIENT)

add_test(NAME system_audio_tests
         COMMAND test_system_audio)

# The playback-progress tracker's tests (remote-desktop plan F3).  They
# are a separate binary so a tracker failure does not hide the
# device-layer results, and so the F3 acceptance criteria can be run on
# their own:
#   ctest -R playback_progress
add_executable(test_playback_progress
    test_playback_progress.cpp
    )

target_link_libraries(test_playback_progress
    PRIVATE
        nimrtc::audio_device
        nimrtc::core
        nimrtc::plugins
        GTest::gtest_main
    )

nimrtc_apply_options(test_playback_progress LENIENT)

add_test(NAME playback_progress_tests
         COMMAND test_playback_progress)

# The AEC-delay estimator's tests (remote-desktop plan F4).  They are a
# separate binary so an estimator failure does not hide the device-layer
# results, and so the F4 acceptance criteria can be run on their own:
#   ctest -R aec_delay
add_executable(test_aec_delay
    test_aec_delay.cpp
    )

target_link_libraries(test_aec_delay
    PRIVATE
        nimrtc::audio_device
        nimrtc::core
        nimrtc::plugins
        GTest::gtest_main
    )

nimrtc_apply_options(test_aec_delay LENIENT)

add_test(NAME aec_delay_tests
         COMMAND test_aec_delay)

# The Android AAudio backend's tests (v1.4.x Track C, C7).  They run on
# every platform: off Android they assert the honest nullptr / not-listed
# path, on Android the real stream.
add_executable(test_aaudio_backend
    test_aaudio_backend.cpp
    )

target_link_libraries(test_aaudio_backend
    PRIVATE
        nimrtc::audio_device
        nimrtc::core
        nimrtc::plugins
        GTest::gtest_main
    )

nimrtc_apply_options(test_aaudio_backend LENIENT)

add_test(NAME aaudio_backend_tests
         COMMAND test_aaudio_backend)

# The OpenHarmony OHAudio backend's tests (v1.4.x Track C, C8).  They run
# on every platform: off OpenHarmony they assert the honest nullptr /
# not-listed path, on OpenHarmony the real stream.
add_executable(test_ohaudio_backend
    test_ohaudio_backend.cpp
    )

target_link_libraries(test_ohaudio_backend
    PRIVATE
        nimrtc::audio_device
        nimrtc::core
        nimrtc::plugins
        GTest::gtest_main
    )

nimrtc_apply_options(test_ohaudio_backend LENIENT)

add_test(NAME ohaudio_backend_tests
         COMMAND test_ohaudio_backend)

# The iOS AVAudioSession backend's tests (v1.4.x Track C, P2.1).  They
# run on every platform: off iOS they assert the honest nullptr / not-
# listed path, on iOS the real stream.
add_executable(test_avaudiosession_backend
    test_avaudiosession_backend.cpp
    )

target_link_libraries(test_avaudiosession_backend
    PRIVATE
        nimrtc::audio_device
        nimrtc::core
        nimrtc::plugins
        GTest::gtest_main
    )

nimrtc_apply_options(test_avaudiosession_backend LENIENT)

add_test(NAME avaudiosession_backend_tests
         COMMAND test_avaudiosession_backend)

# The direct ALSA backend's tests (embodied-AI P1).  They run on every
# platform: the device logic is driven through the private AlsaPcmDevice
# seam with a synthetic PCM, so no sound card is needed -- and on a host
# without ALSA they also assert the honest "not available" path.
#   ctest -R alsa_direct
add_executable(test_alsa_direct
    test_alsa_direct.cpp
    )

target_include_directories(test_alsa_direct PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../src")

target_link_libraries(test_alsa_direct
    PRIVATE
        nimrtc::audio_device
        nimrtc::core
        nimrtc::plugins
        GTest::gtest_main
    )

nimrtc_apply_options(test_alsa_direct LENIENT)

add_test(NAME alsa_direct_tests
         COMMAND test_alsa_direct)
