// modules/audio_device/tests/test_aaudio_backend.cpp
//
// The Android AAudio backend (v1.4.x Track C, C7).
//
// What they cover:
//
//   1. the backend id is the stable "aaudio" on every platform;
//   2. off Android the factory honestly returns nullptr instead of a
//      fake device, and `aaudio_available()` says so;
//   3. the registry only lists "aaudio" where it can actually open a
//      stream.

#include <gtest/gtest.h>

#include <memory>
#include <string>

#include <nimrtc/audio_device/aaudio_backend.hpp>
#include <nimrtc/audio_device/audio_device.hpp>
#include <nimrtc/core/registry.hpp>

namespace {

using nimrtc::audio_device::AaudioSinkFactory;
using nimrtc::audio_device::AaudioSourceFactory;
using nimrtc::audio_device::aaudio_available;

TEST(AaudioBackendTest, IdIsStableOnEveryPlatform) {
    const AaudioSourceFactory source;
    const AaudioSinkFactory sink;
    EXPECT_EQ(source.id(), "aaudio");
    EXPECT_EQ(sink.id(), "aaudio");
}

TEST(AaudioBackendTest, CreateIsHonestOffAndroid) {
    const AaudioSourceFactory source;
    const AaudioSinkFactory sink;
    if (aaudio_available()) {
        GTEST_SKIP() << "on Android the stream is real; this test covers the stub path";
    }
    nimrtc::plugins::AudioSourceConfig sc;
    nimrtc::plugins::AudioSinkConfig kc;
    EXPECT_EQ(source.create(sc), nullptr);
    EXPECT_EQ(sink.create(kc), nullptr);
}

TEST(AaudioBackendTest, RegistryListsItOnlyWhereItWorks) {
    nimrtc::audio_device::register_default_plugins();
    auto& reg = nimrtc::core::PluginRegistry::instance();
    const bool listed = reg.get_audio_source("aaudio") != nullptr;
    EXPECT_EQ(listed, aaudio_available());
}

} // namespace
