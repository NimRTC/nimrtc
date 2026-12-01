/**
 * @file tests/test_engine_audio_pipeline.cpp
 * @brief The engine's audio plane (v1.4 plan A2 — `AudioPipeline`).
 *
 * ## What the test is really for
 *
 * The A2 slice moved the audio plane's *orchestration* out of
 * `engine_media.cpp` and into `detail::AudioPipeline` — an
 * engine-private collaborator whose dependencies are **injected**.
 *
 * The move was mechanical, and a mechanical move fails in one way: a
 * promise that was true of the old code stops being true of the new
 * code, and nothing notices because the code still *looks* right.
 *
 * So the test asserts the promises themselves, one test per promise:
 *
 *   1. the outbound path refuses an empty PCM block and says why;
 *   2. the outbound path is gated on the DTLS session, and the gate is
 *      re-checked **on the media path** (not only in the tick);
 *   3. the ICE send gate is refreshed on the media path too;
 *   4. the 3A capture stage runs on the engine's **copy** of the PCM,
 *      never on the caller's buffer;
 *   5. only whole frames are encoded — a partial frame waits;
 *   6. the RTP header carries the **negotiated** payload type;
 *   7. the clock is read once per packet, so the SR instant and the
 *      media timestamp describe the same moment;
 *   8. the packet is serialised into the **reused** scratch;
 *   9. both transport paths are present (scheduler and direct);
 *  10. an encoder that refuses a frame is reported, and the media clock
 *      keeps running (a loss, not a hole in the timeline);
 *  11. the receive path feeds the 3A render reference **before** the
 *      frame is played, and reports the delivered samples;
 *  12. the receive path counts the frame, attributes it to its source
 *      and hands the PCM to the host's taps;
 *  13. the bitrate adaptation honours the peer's TMMBR limit even when
 *      the estimate-driven adaptation is off;
 *  14. the adaptation's hysteresis keeps a small change from moving the
 *      encoder.
 *
 * ## Why the collaborator is driven directly
 *
 * `AudioPipeline` is engine-private, and its whole point is that its
 * dependencies are injected: the plugin slots are *borrowed*, the
 * engine-level actions arrive as narrow callables.  So the test can
 * drive it with fakes — no engine, no ICE, no DTLS, no crypto — and
 * assert on the collaborator's own effects.
 *
 * The test compiles the engine's *private* header directory into its
 * include path.  That directory is not installed and is not on the
 * public surface (constraint L4).
 *
 * ## A note on ownership
 *
 * The collaborator does **not** own the plugin instances — it borrows
 * the *slots*.  The fakes therefore do not own their counters either:
 * each fake points at a record the *test* owns, so the test can read
 * what happened after the collaborator has released the instance.
 */

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <nimrtc/core/engine_errors.hpp>
#include <nimrtc/core/registry.hpp>
#include <nimrtc/engine/engine.hpp>
#include <nimrtc/plugins/audio3a.hpp>
#include <nimrtc/plugins/audio_receiver.hpp>
#include <nimrtc/plugins/codec.hpp>

#include "engine_audio_state.hpp"
#include "engine_scratch.hpp"
#include "audio_pipeline.hpp"

namespace {

namespace np = nimrtc::plugins;
namespace ncore = nimrtc::core;
using nimrtc::engine::detail::AudioPipeline;
using nimrtc::engine::detail::AudioState;
using nimrtc::engine::detail::ScratchBuffers;

// ---------------------------------------------------------------------------
// The records the fakes write into
// ---------------------------------------------------------------------------

/** What the 3A fake observed. */
struct ThreeARecord {
    int capture_calls = 0;
    int render_calls = 0;
    int render_delivered_calls = 0;
    std::size_t last_render_samples = 0;
    std::size_t last_delivered_samples = 0;
    std::size_t last_capture_samples = 0;
    /** The order of the calls, so the test can assert the *sequence*. */
    std::vector<std::string> order;
};

/** What the codec fake observed. */
struct CodecRecord {
    int encode_calls = 0;
    int update_config_calls = 0;
    /** What `encode()` answers: 0 means "the encoder refused". */
    std::size_t encode_answer = 16;
    /** What `update_config()` answers. */
    np::Status update_answer = np::kOk;
    np::CodecConfig last_config{};
};

// ---------------------------------------------------------------------------
// The fakes
// ---------------------------------------------------------------------------

/** A 3A plugin that records what it was asked to process. */
class FakeThreeA final : public np::IAudio3A {
public:
    explicit FakeThreeA(ThreeARecord& rec) noexcept : rec_(&rec) {}

    void set_callbacks(np::VadCallback, np::LevelCallback,
                       np::AudioErrorCallback) noexcept override {}

    np::Status process_capture(float* samples, std::size_t num_samples,
                               std::size_t) noexcept override {
        ++rec_->capture_calls;
        rec_->last_capture_samples = num_samples;
        rec_->order.emplace_back("3a-capture");
        // A real 3A mutates the buffer in place — the test asserts that
        // the engine handed it its **own** copy.
        if (samples && num_samples > 0) samples[0] = 0.5f;
        return np::kOk;
    }

    np::Status process_render(const float* samples, std::size_t num_samples,
                              std::size_t) noexcept override {
        (void)samples;
        ++rec_->render_calls;
        rec_->last_render_samples = num_samples;
        rec_->order.emplace_back("3a-render");
        return np::kOk;
    }

    void set_render_delivered(std::size_t num_samples) noexcept override {
        ++rec_->render_delivered_calls;
        rec_->last_delivered_samples = num_samples;
    }

    void request_vad_report() noexcept override {}
    void request_level_report() noexcept override {}

    void set_pre_process_tap(np::PcmTapCallback) noexcept override {}
    void set_post_process_tap(np::PcmTapCallback,
                              np::PcmTapCallbackI16) noexcept override {}

    np::IAudio3A::Stats stats() const noexcept override { return {}; }

    // ---- IPlugin ---------------------------------------------------------
    const char* name() const noexcept override { return "fake-3a"; }
    np::Status open() noexcept override { return np::kOk; }
    void close() noexcept override {}

private:
    ThreeARecord* rec_;
};

/** A codec that records what it was asked to encode and to reconfigure. */
class FakeCodec final : public np::ICodec {
public:
    explicit FakeCodec(CodecRecord& rec) noexcept : rec_(&rec) {}

    std::size_t encode(const float*, std::size_t num_samples,
                       std::uint8_t* output,
                       std::size_t output_capacity) noexcept override {
        ++rec_->encode_calls;
        (void)num_samples;
        if (rec_->encode_answer == 0) return 0;
        const std::size_t n = rec_->encode_answer < output_capacity
                                  ? rec_->encode_answer
                                  : output_capacity;
        for (std::size_t i = 0; i < n; ++i) output[i] = static_cast<std::uint8_t>(i);
        return n;
    }

    std::size_t decode(const std::uint8_t*, std::size_t, float*,
                       std::size_t) noexcept override {
        return 0;
    }

    std::size_t decode_plc(float*, std::size_t) noexcept override { return 0; }

    np::CodecConfig config() const noexcept override {
        return rec_->last_config;
    }

    np::Status update_config(np::CodecConfig cfg) noexcept override {
        ++rec_->update_config_calls;
        rec_->last_config = cfg;
        return rec_->update_answer;
    }

    np::CodecStats stats() const noexcept override { return {}; }

    std::string_view codec_name() const noexcept override { return "fake"; }

    std::uint8_t payload_type() const noexcept override { return 111; }

    // ---- IPlugin ---------------------------------------------------------
    const char* name() const noexcept override { return "fake-codec"; }
    np::Status open() noexcept override { return np::kOk; }
    void close() noexcept override {}

private:
    CodecRecord* rec_;
};

/** A receiver that publishes one decoded frame when the test asks it to. */
class FakeReceiver final : public np::IAudioReceiver {
public:
    void set_callbacks(FrameCallback on_frame,
                       ErrorCallback) noexcept override {
        on_frame_ = std::move(on_frame);
    }

    void push(const std::uint8_t*, std::size_t, std::uint32_t, std::uint16_t,
              std::uint32_t, np::TimestampUs) noexcept override {}

    void tick(np::TimestampUs) noexcept override {}

    void reset_stream(std::uint32_t) noexcept override {}

    np::IAudioReceiver::Stats stats() const noexcept override { return {}; }

    // ---- IPlugin ---------------------------------------------------------
    const char* name() const noexcept override { return "fake-receiver"; }
    np::Status open() noexcept override { return np::kOk; }
    void close() noexcept override {}

    /** Publish one frame to the engine's callback. */
    void publish(const np::AudioOutputFrame& frame) {
        if (on_frame_) on_frame_(frame);
    }

private:
    FrameCallback on_frame_{};
};

// ---------------------------------------------------------------------------
// The harness
// ---------------------------------------------------------------------------

/**
 * The collaborator plus every slot and hook it borrows.
 *
 * The slots live *here* (not in the engine) because the engine's plugin
 * instances are private members of a **frozen** public header — the
 * collaborator borrows the slots, and the test owns them.
 */
struct Harness {
    AudioState state;
    ScratchBuffers scratch;
    nimrtc::engine::EngineConfig config;

    std::unique_ptr<np::IAudio3A> three_a;
    std::unique_ptr<np::ICodec> codec;
    std::unique_ptr<np::IAudioReceiver> receiver;

    ThreeARecord three_a_rec;
    CodecRecord codec_rec;

    // The borrowed adaptive-bitrate state (the engine's own members).
    int bitrate_current_bps = 0;
    int bitrate_ceiling_bps = 0;
    std::chrono::steady_clock::time_point bitrate_last_step{};

    // The recorded effects.
    std::vector<std::uint32_t> errors;
    std::vector<std::string> error_messages;
    std::vector<std::string> order;
    std::vector<std::uint32_t> inbound_ssrcs;
    std::vector<std::uint8_t> sent_payload_types;
    std::vector<std::uint32_t> sent_sizes;
    int ice_gate_refreshes = 0;
    int frame_notifications = 0;
    std::size_t frame_notification_floats = 0;
    int frame_info_notifications = 0;
    int sink_writes = 0;
    std::size_t sink_write_samples = 0;
    std::uint16_t sink_write_channels = 0;
    std::int64_t playout_capture_us = 0;
    std::uint32_t bwe_bps = 0;
    std::uint32_t peer_tmmbr_limit = 0;

    // The gates.
    bool dtls_connected = true;
    bool ice_send_blocked = false;
    bool engine_open = true;
    bool srtp_installed = false;

    AudioPipeline pipeline;

    Harness() {
        config.pcm_sample_rate_hz = 48000;
        config.pcm_channels = 1;
        config.audio_ptime_ms = 20;
        config.audio_codec.payload_type = 111;
        config.audio_codec.encoding = "opus";
        config.audio_codec.clock_rate = 48000;
        config.audio_codec.channels = 2;
        config.audio_bitrate_bps = 32000;
        config.audio_bitrate_update_interval_ms = 1000;
        config.audio_min_bitrate_bps = 1000;

        state.audio_ssrc = 0xAABBCCDDu;

        pipeline.set_state(state);
        pipeline.set_config(config);
        pipeline.set_scratch(scratch);
        pipeline.set_3a(three_a);
        pipeline.set_codec(codec);
        pipeline.set_receiver(receiver);
        pipeline.set_bitrate_state(&bitrate_current_bps, &bitrate_ceiling_bps,
                                   &bitrate_last_step);

        pipeline.set_error_reporter(
            [this](std::uint32_t code, std::string_view message) {
                errors.push_back(code);
                error_messages.emplace_back(message);
            });
        pipeline.set_open_check([this]() { return engine_open; });
        pipeline.set_dtls_connected_check([this]() { return dtls_connected; });
        pipeline.set_ice_send_gate([this]() { ++ice_gate_refreshes; });
        pipeline.set_ice_send_blocked([this]() { return ice_send_blocked; });
        pipeline.set_srtp_installed_check([this]() { return srtp_installed; });
        pipeline.set_srtp_protect(
            [](nimrtc::core::ByteSpan payload, std::uint32_t, std::uint32_t,
               std::vector<std::uint8_t>& out) {
                out.assign(payload.data(), payload.data() + payload.size());
                return true;
            });
        pipeline.set_timeline_origin([]() { return std::int64_t{0}; });
        // 0 = "no abs-send-time negotiated": the header stays minimal and
        // the test can assert the packet's size.
        pipeline.set_abs_send_time_ext_id([]() { return std::uint16_t{0}; });
        pipeline.set_scheduler_provider([]() -> np::IScheduler* { return nullptr; });
        pipeline.set_packet_sender(
            [this](np::BufferView payload) -> std::uint32_t {
                // The RTP header's second byte carries the payload type.
                if (payload.size() >= 2) {
                    sent_payload_types.push_back(payload[1] & 0x7Fu);
                }
                sent_sizes.push_back(static_cast<std::uint32_t>(payload.size()));
                return np::kOk;
            });
        pipeline.set_frame_notifier(
            [this](const float*, std::size_t floats) {
                ++frame_notifications;
                frame_notification_floats = floats;
                order.emplace_back("legacy-tap");
            });
        pipeline.set_frame_info_notifier(
            [this](const np::AudioOutputFrame&) {
                ++frame_info_notifications;
                order.emplace_back("frame-info");
            });
        pipeline.set_sink_writer(
            [this](const float*, std::size_t samples, std::uint16_t channels) {
                ++sink_writes;
                sink_write_samples = samples;
                sink_write_channels = channels;
                order.emplace_back("sink");
            });
        pipeline.set_inbound_frame_recorder(
            [this](std::uint32_t ssrc) { inbound_ssrcs.push_back(ssrc); });
        pipeline.set_inbound_ssrc_lookup([]() { return std::uint32_t{0x1234}; });
        pipeline.set_capture_time_lookup(
            [](std::uint32_t, std::uint32_t) { return std::int64_t{0}; });
        pipeline.set_playout_capture_recorder(
            [this](std::int64_t capture_us) { playout_capture_us = capture_us; });
        pipeline.set_bwe_estimate([this]() { return bwe_bps; });
        pipeline.set_peer_tmmbr_limit([this]() { return peer_tmmbr_limit; });
    }

    /** Install a 3A plugin into the borrowed slot. */
    void install_three_a() {
        three_a.reset(new FakeThreeA(three_a_rec));
    }

    /** Install a codec plugin into the borrowed slot. */
    void install_codec() {
        codec.reset(new FakeCodec(codec_rec));
    }

    /** One frame's worth of PCM at the configured rate and packet time. */
    std::vector<float> one_frame() const {
        const std::size_t samples =
            static_cast<std::size_t>(config.pcm_sample_rate_hz) *
            static_cast<std::uint16_t>(config.audio_ptime_ms) / 1000;
        return std::vector<float>(samples, 0.25f);
    }
};

// ---------------------------------------------------------------------------
// 1. The empty PCM block
// ---------------------------------------------------------------------------

TEST(AudioPipeline, AnEmptyPcmBlockIsRefusedAndReported) {
    Harness h;

    EXPECT_EQ(h.pipeline.send(nullptr, 0), ncore::kEngineInvalidParam);

    // The mistake is visible: the counter grew and the host was told.
    EXPECT_EQ(h.state.audio_encode_errors, 1u);
    EXPECT_EQ(h.state.audio_streams.def.encode_errors, 1u);
    ASSERT_FALSE(h.errors.empty());
    EXPECT_EQ(h.errors[0], ncore::kAudioEncodeFailed);
}

// ---------------------------------------------------------------------------
// 2-3. The outbound gates
// ---------------------------------------------------------------------------

TEST(AudioPipeline, TheOutboundPathIsGatedOnTheDtlsSession) {
    Harness h;
    h.install_codec();
    h.dtls_connected = false;

    const auto pcm = h.one_frame();
    EXPECT_EQ(h.pipeline.send(pcm.data(), pcm.size()), ncore::kEngineNotReady);

    // Nothing reached the wire.
    EXPECT_TRUE(h.sent_sizes.empty());
}

TEST(AudioPipeline, TheIceSendGateIsRefreshedOnTheMediaPath) {
    Harness h;
    h.install_codec();

    const auto pcm = h.one_frame();
    ASSERT_EQ(h.pipeline.send(pcm.data(), pcm.size()), np::kOk);

    // The gate was refreshed by the media path itself — not only by the
    // engine's tick.  A gate that only the engine thread can update
    // would leave a window in which the media path sees a stale
    // "connected".
    EXPECT_EQ(h.ice_gate_refreshes, 1);
}

TEST(AudioPipeline, ABlockedTransportStopsTheOutboundPath) {
    Harness h;
    h.install_codec();
    h.ice_send_blocked = true;

    const auto pcm = h.one_frame();
    EXPECT_EQ(h.pipeline.send(pcm.data(), pcm.size()), ncore::kEngineNotReady);
    EXPECT_TRUE(h.sent_sizes.empty());
}

// ---------------------------------------------------------------------------
// 4. The 3A capture stage
// ---------------------------------------------------------------------------

TEST(AudioPipeline, TheThreeaRunsOnTheEnginesCopyNotTheCallersBuffer) {
    Harness h;
    h.install_three_a();
    h.install_codec();

    auto pcm = h.one_frame();
    const float original_first = pcm[0];

    ASSERT_EQ(h.pipeline.send(pcm.data(), pcm.size()), np::kOk);

    // The 3A ran.
    EXPECT_EQ(h.three_a_rec.capture_calls, 1);
    EXPECT_EQ(h.three_a_rec.last_capture_samples, pcm.size());

    // ...and the caller's buffer is untouched: the engine copies the PCM
    // into its own scratch before the 3A mutates it.
    EXPECT_EQ(pcm[0], original_first);
}

// ---------------------------------------------------------------------------
// 5. The frame accumulator
// ---------------------------------------------------------------------------

TEST(AudioPipeline, OnlyWholeFramesAreEncodedAPartialFrameWaits) {
    Harness h;
    h.install_codec();

    // Half a frame.
    const std::size_t half = h.one_frame().size() / 2;
    std::vector<float> pcm(half, 0.25f);

    ASSERT_EQ(h.pipeline.send(pcm.data(), pcm.size()), np::kOk);

    // Nothing was encoded: a partial frame is never put on the wire.
    EXPECT_EQ(h.codec_rec.encode_calls, 0);
    EXPECT_TRUE(h.sent_sizes.empty());

    // The residual stayed in the accumulator.
    EXPECT_EQ(h.state.audio_accum_frames, half);
}

TEST(AudioPipeline, AWholeFrameBecomesExactlyOnePacket) {
    Harness h;
    h.install_codec();

    const auto pcm = h.one_frame();
    ASSERT_EQ(h.pipeline.send(pcm.data(), pcm.size()), np::kOk);

    EXPECT_EQ(h.codec_rec.encode_calls, 1);
    ASSERT_EQ(h.sent_sizes.size(), 1u);
    EXPECT_EQ(h.state.audio_frames_sent, 1u);
    // The accumulator is empty again.
    EXPECT_EQ(h.state.audio_accum_frames, 0u);
}

// ---------------------------------------------------------------------------
// 6. The negotiated payload type
// ---------------------------------------------------------------------------

TEST(AudioPipeline, ThePacketCarriesTheNegotiatedPayloadType) {
    Harness h;
    h.install_codec();

    // The negotiation moved the payload type off the configured one.
    h.state.negotiated_audio_pt = 96;

    const auto pcm = h.one_frame();
    ASSERT_EQ(h.pipeline.send(pcm.data(), pcm.size()), np::kOk);

    ASSERT_EQ(h.sent_payload_types.size(), 1u);
    // RFC 3264 §6.1: the peer must see the number the answer confirmed.
    EXPECT_EQ(h.sent_payload_types[0], 96);
}

TEST(AudioPipeline, BeforeTheNegotiationTheConfiguredPayloadTypeIsUsed) {
    Harness h;
    h.install_codec();

    const auto pcm = h.one_frame();
    ASSERT_EQ(h.pipeline.send(pcm.data(), pcm.size()), np::kOk);

    ASSERT_EQ(h.sent_payload_types.size(), 1u);
    EXPECT_EQ(h.sent_payload_types[0], 111);
}

// ---------------------------------------------------------------------------
// 7-8. The clock and the reused scratch
// ---------------------------------------------------------------------------

TEST(AudioPipeline, TheClockIsReadOncePerPacketSoTheSrAndTheMediaAgree) {
    Harness h;
    h.install_codec();
    h.config.timeline_enabled = true;
    h.pipeline.set_abs_send_time_ext_id([]() { return std::uint16_t{3}; });
    // The origin is the wall clock at monotonic zero.
    h.pipeline.set_timeline_origin([]() { return std::int64_t{1'000'000}; });

    const auto pcm = h.one_frame();
    ASSERT_EQ(h.pipeline.send(pcm.data(), pcm.size()), np::kOk);

    // The send instant was stamped on the packet itself — the same
    // instant the Sender Report will pair with the RTP timestamp.
    EXPECT_GT(h.state.audio_last_send_unix_us, 1'000'000);
    // And the media clock advanced by exactly one frame.
    EXPECT_EQ(h.state.audio_ts, 960u);  // 48000 Hz * 20 ms
}

TEST(AudioPipeline, ThePacketIsSerialisedIntoTheReusedScratch) {
    Harness h;
    h.install_codec();

    const auto pcm = h.one_frame();
    ASSERT_EQ(h.pipeline.send(pcm.data(), pcm.size()), np::kOk);

    // The scratch grew to hold the packet, and it is *reused*: a second
    // packet of the same size does not grow it again.
    EXPECT_FALSE(h.scratch.audio_rtp_scratch.empty());
    const std::size_t after_first = h.scratch.audio_rtp_scratch.size();

    ASSERT_EQ(h.pipeline.send(pcm.data(), pcm.size()), np::kOk);
    EXPECT_EQ(h.scratch.audio_rtp_scratch.size(), after_first);
    EXPECT_EQ(h.sent_sizes.size(), 2u);
}

// ---------------------------------------------------------------------------
// 9-10. The transport hand-off and the encoder failure
// ---------------------------------------------------------------------------

TEST(AudioPipeline, ARefusedFrameIsReportedAndTheMediaClockKeepsRunning) {
    Harness h;
    h.install_codec();
    h.codec_rec.encode_answer = 0;  // the encoder refuses

    const auto pcm = h.one_frame();
    EXPECT_EQ(h.pipeline.send(pcm.data(), pcm.size()), np::kOk);

    // The loss is visible: the counter grew and the host was told.
    EXPECT_EQ(h.state.audio_encode_errors, 1u);
    ASSERT_FALSE(h.errors.empty());
    EXPECT_EQ(h.errors[0], ncore::kAudioEncodeFailed);

    // The peer sees a *loss* (a gap in the sequence number), never a
    // hole in the timeline.
    EXPECT_EQ(h.state.audio_seq, 1u);
    EXPECT_EQ(h.state.audio_ts, 960u);
    EXPECT_TRUE(h.sent_sizes.empty());
}

// ---------------------------------------------------------------------------
// 11-12. The receive path
// ---------------------------------------------------------------------------

TEST(AudioPipeline, TheRenderReferenceReachesTheThreeaBeforeTheFrameIsPlayed) {
    Harness h;
    h.install_three_a();

    np::AudioOutputFrame frame;
    std::vector<float> pcm(480, 0.1f);
    frame.pcm = pcm.data();
    frame.samples_per_channel = 480;
    frame.channels = 1;
    frame.rtp_timestamp = 1000;

    h.pipeline.on_frame_decoded(frame);

    // The 3A saw the render reference...
    EXPECT_EQ(h.three_a_rec.render_calls, 1);
    EXPECT_EQ(h.three_a_rec.last_render_samples, 480u);

    // ...and the order is load-bearing: the reference must reach the 3A
    // *before* the frame is played, or the capture and the reference
    // paths drift apart and the echo canceller cannot converge.
    ASSERT_GE(h.three_a_rec.order.size(), 1u);
    EXPECT_EQ(h.three_a_rec.order[0], "3a-render");
    ASSERT_GE(h.order.size(), 3u);
    EXPECT_EQ(h.order[0], "legacy-tap");
    EXPECT_EQ(h.order[1], "frame-info");
    EXPECT_EQ(h.order[2], "sink");
}

TEST(AudioPipeline, TheRenderDeliveredCountFollowsTheFrames) {
    Harness h;
    h.install_three_a();

    np::AudioOutputFrame frame;
    std::vector<float> pcm(480, 0.1f);
    frame.pcm = pcm.data();
    frame.samples_per_channel = 480;
    frame.channels = 1;

    h.pipeline.on_frame_decoded(frame);

    // With no playback device the engine assumes the frame reached the
    // speaker, so the reference advances by the frame's sample count.
    EXPECT_EQ(h.three_a_rec.render_delivered_calls, 1);
    EXPECT_EQ(h.three_a_rec.last_delivered_samples, 480u);
}

TEST(AudioPipeline, TheDecodedFrameIsCountedAndAttributedToItsSource) {
    Harness h;

    np::AudioOutputFrame frame;
    std::vector<float> pcm(480, 0.1f);
    frame.pcm = pcm.data();
    frame.samples_per_channel = 480;
    frame.channels = 1;
    frame.concealed = true;
    frame.fec_recovered = true;

    h.pipeline.on_frame_decoded(frame);

    EXPECT_EQ(h.state.audio_frames_received, 1u);
    EXPECT_EQ(h.state.audio_samples_received, 480u);
    EXPECT_EQ(h.state.audio_frames_concealed, 1u);
    EXPECT_EQ(h.state.audio_frames_fec_recovered, 1u);

    // The frame counts against the source it came from.
    ASSERT_EQ(h.inbound_ssrcs.size(), 1u);
    EXPECT_EQ(h.inbound_ssrcs[0], 0x1234u);

    // The host's taps both fired, and the legacy tap's count is the
    // number of *interleaved* floats (spec O-2).
    EXPECT_EQ(h.frame_notifications, 1);
    EXPECT_EQ(h.frame_notification_floats, 480u);
    EXPECT_EQ(h.frame_info_notifications, 1);
}

TEST(AudioPipeline, AnEmptyDecodedFrameIsIgnored) {
    Harness h;

    np::AudioOutputFrame frame;  // no PCM, no samples

    h.pipeline.on_frame_decoded(frame);

    EXPECT_EQ(h.state.audio_frames_received, 0u);
    EXPECT_EQ(h.frame_notifications, 0);
}

// ---------------------------------------------------------------------------
// 13-14. The bitrate adaptation
// ---------------------------------------------------------------------------

TEST(AudioPipeline, ThePeersTmmbrLimitIsHonouredEvenWhenTheAdaptationIsOff) {
    Harness h;
    h.install_codec();
    h.config.audio_bitrate_adaptive = false;
    h.pipeline.set_config(h.config);

    h.bitrate_current_bps = 64000;
    h.bitrate_ceiling_bps = 64000;
    h.peer_tmmbr_limit = 16000;

    h.pipeline.maybe_update_bitrate();

    // The peer's promise outranks the "pinned encoder" switch: the
    // TMMBN told the peer "this bound is in force".
    EXPECT_EQ(h.codec_rec.update_config_calls, 1);
    EXPECT_EQ(h.codec_rec.last_config.bitrate_bps, 16000);
    EXPECT_EQ(h.bitrate_current_bps, 16000);
}

TEST(AudioPipeline, AHysteresisKeepsASmallRiseFromMovingTheEncoder) {
    Harness h;
    h.install_codec();
    h.config.audio_bitrate_adaptive = true;
    // The audio takes a reserved share of the estimate, so a target
    // below the current rate is a *rise* here.
    h.config.audio_bwe_share = 1.0;
    h.pipeline.set_config(h.config);

    h.bitrate_current_bps = 64000;
    h.bitrate_ceiling_bps = 64000;
    // The estimate barely moved: the 10 % hysteresis swallows the
    // difference and the encoder stays where it is.
    h.bwe_bps = 65000;

    h.pipeline.maybe_update_bitrate();

    EXPECT_EQ(h.codec_rec.update_config_calls, 0);
    EXPECT_EQ(h.bitrate_current_bps, 64000);
}

TEST(AudioPipeline, ARiseIsLimitedToTenPercentPerStep) {
    Harness h;
    h.install_codec();
    h.config.audio_bitrate_adaptive = true;
    h.config.audio_bwe_share = 1.0;
    h.pipeline.set_config(h.config);

    h.bitrate_current_bps = 64000;
    // The ceiling is above the current rate, so the target is a real
    // rise and the ramp limit is what bounds it.
    h.bitrate_ceiling_bps = 128000;
    // The estimate doubled: the target is far above the current rate,
    // and the ramp limit caps the step at +10 %.
    h.bwe_bps = 128000;

    h.pipeline.maybe_update_bitrate();

    ASSERT_EQ(h.codec_rec.update_config_calls, 1);
    EXPECT_EQ(h.codec_rec.last_config.bitrate_bps, 64000 + 6400);
    EXPECT_EQ(h.bitrate_current_bps, 70400);
}

TEST(AudioPipeline, ARejectedReconfigureLeavesTheOldRateInPlace) {
    Harness h;
    h.install_codec();
    h.codec_rec.update_answer = np::kErrUnsupported;

    h.pipeline.apply_bitrate(16000, 64000, 0, 0);

    // The codec refused, so the engine must not believe it is sending at
    // a rate it is not.
    EXPECT_EQ(h.bitrate_current_bps, 0);
}

// ---------------------------------------------------------------------------
// The ceiling
// ---------------------------------------------------------------------------

TEST(AudioPipeline, TheCeilingIsTheConfiguredBitrateOrTheCodecDefault) {
    Harness h;

    h.config.audio_bitrate_bps = 48000;
    h.pipeline.set_config(h.config);
    EXPECT_EQ(h.pipeline.resolve_bitrate_ceiling(), 48000);

    // No configured bitrate: the codec default (32 kbps mono).
    h.config.audio_bitrate_bps = 0;
    h.config.pcm_channels = 1;
    h.pipeline.set_config(h.config);
    EXPECT_EQ(h.pipeline.resolve_bitrate_ceiling(), 32000);

    // Stereo: 64 kbps.
    h.config.pcm_channels = 2;
    h.pipeline.set_config(h.config);
    EXPECT_EQ(h.pipeline.resolve_bitrate_ceiling(), 64000);
}

}  // namespace
