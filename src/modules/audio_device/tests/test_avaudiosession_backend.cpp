// modules/audio_device/tests/test_avaudiosession_backend.cpp
//
// The iOS AVAudioSession + RemoteIO backend (v1.4.x Track C, P2.1).
//
// What they cover:
//
//   1. the backend id is the stable "avaudiosession" on every platform;
//   2. off iOS the factory honestly returns nullptr instead of a fake
//      device, and `avaudiosession_available()` says so;
//   3. the registry only lists "avaudiosession" where it can actually
//      open a stream.

#include <gtest/gtest.h>

#include <memory>
#include <string>

#include <nimrtc/audio_device/audio_device.hpp>
#include <nimrtc/audio_device/avaudiosession_backend.hpp>
#include <nimrtc/core/registry.hpp>

namespace {

using nimrtc::audio_device::AvaudioSessionSinkFactory;
using nimrtc::audio_device::AvaudioSessionSourceFactory;
using nimrtc::audio_device::avaudiosession_available;

TEST(AvaudioSessionBackendTest, IdIsStableOnEveryPlatform) {
    const AvaudioSessionSourceFactory source;
    const AvaudioSessionSinkFactory sink;
    EXPECT_EQ(source.id(), "avaudiosession");
    EXPECT_EQ(sink.id(), "avaudiosession");
}

TEST(AvaudioSessionBackendTest, CreateIsHonestOffIos) {
    const AvaudioSessionSourceFactory source;
    const AvaudioSessionSinkFactory sink;
    if (avaudiosession_available()) {
        GTEST_SKIP() << "on iOS the stream is real; this test covers the stub path";
    }
    nimrtc::plugins::AudioSourceConfig sc;
    nimrtc::plugins::AudioSinkConfig kc;
    EXPECT_EQ(source.create(sc), nullptr);
    EXPECT_EQ(sink.create(kc), nullptr);
}

TEST(AvaudioSessionBackendTest, RegistryListsItOnlyWhereItWorks) {
    nimrtc::audio_device::register_default_plugins();
    auto& reg = nimrtc::core::PluginRegistry::instance();
    const bool listed = reg.get_audio_source("avaudiosession") != nullptr;
    EXPECT_EQ(listed, avaudiosession_available());
}

} // namespace
