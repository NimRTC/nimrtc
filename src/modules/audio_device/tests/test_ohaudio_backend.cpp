// modules/audio_device/tests/test_ohaudio_backend.cpp
//
// The OpenHarmony OHAudio backend (v1.4.x Track C, C8).
//
// What they cover:
//
//   1. the backend id is the stable "ohaudio" on every platform;
//   2. off OpenHarmony the factory honestly returns nullptr instead of
//      a fake device, and `ohaudio_available()` says so;
//   3. the registry only lists "ohaudio" where it can actually open a
//      stream.

#include <gtest/gtest.h>

#include <memory>
#include <string>

#include <nimrtc/audio_device/audio_device.hpp>
#include <nimrtc/audio_device/ohaudio_backend.hpp>
#include <nimrtc/core/registry.hpp>

namespace {

using nimrtc::audio_device::OhAudioSinkFactory;
using nimrtc::audio_device::OhAudioSourceFactory;
using nimrtc::audio_device::ohaudio_available;

TEST(OhAudioBackendTest, IdIsStableOnEveryPlatform) {
    const OhAudioSourceFactory source;
    const OhAudioSinkFactory sink;
    EXPECT_EQ(source.id(), "ohaudio");
    EXPECT_EQ(sink.id(), "ohaudio");
}

TEST(OhAudioBackendTest, CreateIsHonestOffOhos) {
    const OhAudioSourceFactory source;
    const OhAudioSinkFactory sink;
    if (ohaudio_available()) {
        GTEST_SKIP() << "on OpenHarmony the stream is real; this test covers the stub path";
    }
    nimrtc::plugins::AudioSourceConfig sc;
    nimrtc::plugins::AudioSinkConfig kc;
    EXPECT_EQ(source.create(sc), nullptr);
    EXPECT_EQ(sink.create(kc), nullptr);
}

TEST(OhAudioBackendTest, RegistryListsItOnlyWhereItWorks) {
    nimrtc::audio_device::register_default_plugins();
    auto& reg = nimrtc::core::PluginRegistry::instance();
    const bool listed = reg.get_audio_source("ohaudio") != nullptr;
    EXPECT_EQ(listed, ohaudio_available());
}

} // namespace
