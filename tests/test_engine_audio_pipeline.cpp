/**
 * @file tests/test_engine_audio_pipeline.cpp
 * @brief The engine's audio plane (v1.4 plan A2 — `detail::AudioPipeline`).
 *
 * ## What the test is really for
 *
 * The A2 slice moved the audio plane's *orchestration* out of
 * `engine_media.cpp` and into `detail::AudioPipeline` — an engine-private
 * collaborator whose dependencies are **injected**.
 *
 * The move was mechanical, and a mechanical move fails in one way: a
 * promise that was true of the old code stops being true of the new
 * code, and nothing notices because the code still *looks* right.
 *
 * So the test asserts the promises themselves, one test per promise:
 *
 *   1. `init_audio_modules()` resolves the 3A / codec / receive pipeline
 *      through the plugin seams, installs the concrete `NullAudio3A`
 *      fallback when no 3A plugin was registered, sets the bitrate
 *      scalars to the resolved ceiling, and honours the receive side's
 *      failure policy (B-16: silent on explicit disable, one hard error
 *      for a missing decoder / receiver);
 *   2. `send_audio()` keeps its five judgment criteria — the DTLS gate
 *      re-checked inside the send path, the negotiated payload type on
 *      the wire, the clock read once for abs-send-time and the Sender
 *      Report, serialisation into the engine's reusable scratch, and the
 *      same protected packet on both the scheduler and the no-scheduler
 *      path — plus the A-8 rule (an encode failure is counted and
 *      reported, and leaves a gap in the sequence number, never a hole
 *      in the media timeline);
 *   3. `on_audio_frame_decoded()` counts what the engine handed to the
 *      host, runs the 3A render stage (the device path reports the
 *      *device's* cumulative played-sample count), and records the
 *      render clock's capture instant;
 *   4. `maybe_update_audio_bitrate()` applies the reserved-share rule,
 *      the hysteresis / ramp limits and the peer-wins TMMBR clamp
 *      exactly as the old engine code did;
 *   5. `append_audio_stream_stats()` publishes the "default" stream
 *      entry with the same numbers the flat `Stats::audio_*` fields
 *      carry.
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
 * ## The fakes
 *
 * The collaborator *borrows* the slots; it never owns the plugin
 * instances.  The fakes therefore do not own their counters: each fake
 * points at a record the *test* owns, so the test can read what
 * happened after the collaborator has already reset the slot.
 *
 * The plugin seams used by `send_audio()` are exercised through the
 * direct slots (the fakes are pre-created into the fixture's
 * `unique_ptr` members); the seams resolved by `init_audio_modules()`
 * are registered in the plugin registry under test-owned ids.
 */

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <nimrtc/core/bytes.hpp>
#include <nimrtc/core/engine_errors.hpp>
#include <nimrtc/core/registry.hpp>
#include <nimrtc/core/time.hpp>
#include <nimrtc/engine/engine.hpp>
#include <nimrtc/plugins/audio3a.hpp>
#include <nimrtc/plugins/audio_decoder.hpp>
#include <nimrtc/plugins/audio_receiver.hpp>
#include <nimrtc/plugins/audio_sink.hpp>
#include <nimrtc/plugins/bwe.hpp>
#include <nimrtc/plugins/codec.hpp>
#include <nimrtc/plugins/ice_transport.hpp>
#include <nimrtc/plugins/scheduler.hpp>

#include "audio_pipeline.hpp"
#include "engine_audio_state.hpp"
#include "engine_scratch.hpp"
#include "engine_timeline_state.hpp"

namespace {

namespace np = nimrtc::plugins;
namespace nc = nimrtc::core;

using nimrtc::engine::detail::AudioPipeline;
using nimrtc::engine::detail::AudioState;
using nimrtc::engine::detail::ScratchBuffers;
using nimrtc::engine::detail::TimelineState;
using nimrtc::engine::EngineConfig;

/** The RTP header's fixed size (RFC 3550 §5.1, no CSRCs). */
constexpr std::size_t kRtpHeaderBytes = 12;

/** Size of the SRTP authentication tag (RFC 3711 §3.5) the fake protector
 *  appends, so the protected-payload tests have a concrete figure. */
constexpr std::size_t kSrtpAuthTagBytes = 10;

// ---------------------------------------------------------------------------
// The records the fakes write into
// ---------------------------------------------------------------------------

/** What the audio3a plugin fake observed. */
struct Audio3ARecord {
    int set_callbacks_calls = 0;
    int process_capture_calls = 0;
    int process_render_calls = 0;
    int set_render_delivered_calls = 0;
    std::size_t last_capture_samples = 0;
    std::size_t last_render_delivered = 0;
    bool fail_open = false;
};

/** What the codec plugin fake observed. */
struct CodecRecord {
    int encode_calls = 0;
    int update_config_calls = 0;
    int last_bitrate_bps = 0;
    /** Set to make `encode()` refuse the frame (the A-8 loss path). */
    bool fail_encode = false;
    /** The payload the fake encoder writes for every accepted frame. */
    std::vector<std::uint8_t> payload = {0xAA, 0xBB, 0xCC};
    /**
     * Every frame handed to `encode()`, copied verbatim.
     *
     * The burst-drain test needs this: the out-of-bounds defect was an
     * **offset** error, so the wrong samples reached the encoder — and
     * the wrong samples are the only observable symptom.  A fake that
     * only counted the calls could not see it.
     */
    std::vector<std::vector<float>> encoded_frames;
};

/** What the audio-receiver plugin fake observed. */
struct ReceiverRecord {
    int set_callbacks_calls = 0;
    np::IAudioReceiver::FrameCallback frame_cb;
    np::IAudioReceiver::ErrorCallback error_cb;
    np::IAudioReceiver::Stats stats;
    /** The config the factory created the receiver with. */
    np::AudioReceiverConfig cfg;
};

/** What the scheduler plugin fake observed. */
struct SchedulerRecord {
    int enqueue_owned_calls = 0;
    int acquire_packet_buffer_calls = 0;
    std::size_t last_acquire_hint = 0;
    np::Priority last_priority = np::Priority::kBestEffort;
    std::vector<std::uint8_t> last_payload;
};

/** What the playback-device fake observed. */
struct SinkRecord {
    std::uint64_t played = 0;
    std::uint64_t writes = 0;
};

// ---------------------------------------------------------------------------
// The fakes
// ---------------------------------------------------------------------------

/** A 3A plugin that counts what the engine asked it to do. */
class FakeAudio3A final : public np::IAudio3A {
public:
    explicit FakeAudio3A(Audio3ARecord& rec) noexcept : rec_(&rec) {}

    const char* name() const noexcept override { return "fake-3a"; }
    np::Status open() noexcept override {
        return rec_->fail_open ? np::kErrUnsupported : np::kOk;
    }
    void close() noexcept override {}

    void set_callbacks(np::VadCallback, np::LevelCallback,
                       np::AudioErrorCallback) noexcept override {
        ++rec_->set_callbacks_calls;
    }
    np::Status process_capture(float*, std::size_t num_samples,
                               std::size_t) noexcept override {
        ++rec_->process_capture_calls;
        rec_->last_capture_samples = num_samples;
        return np::kOk;
    }
    np::Status process_render(const float*, std::size_t num_samples,
                              std::size_t) noexcept override {
        ++rec_->process_render_calls;
        (void)num_samples;
        return np::kOk;
    }
    void set_render_delivered(std::size_t num_samples) noexcept override {
        ++rec_->set_render_delivered_calls;
        rec_->last_render_delivered = num_samples;
    }
    void request_vad_report() noexcept override {}
    void request_level_report() noexcept override {}
    void set_pre_process_tap(np::PcmTapCallback) noexcept override {}
    void set_post_process_tap(np::PcmTapCallback,
                              np::PcmTapCallbackI16) noexcept override {}
    Stats stats() const noexcept override { return {}; }

private:
    Audio3ARecord* rec_;
};

/** A codec that writes a fixed 3-byte payload and records every call. */
class FakeCodec final : public np::ICodec {
public:
    FakeCodec(np::CodecConfig cfg, CodecRecord& rec) noexcept
        : cfg_(cfg), rec_(&rec) {}

    const char* name() const noexcept override { return "fake-codec"; }
    np::Status open() noexcept override { return np::kOk; }
    void close() noexcept override {}

    std::size_t encode(const float* pcm, std::size_t n, std::uint8_t* out,
                       std::size_t capacity) noexcept override {
        ++rec_->encode_calls;
        if (rec_->fail_encode) return 0;
        if (capacity < rec_->payload.size()) return 0;
        // Copy the frame before writing the payload: the burst-drain
        // test compares the samples each frame was encoded from, and
        // the fake's own buffer would otherwise be the thing under
        // test.
        rec_->encoded_frames.emplace_back(pcm, pcm + n);
        std::memcpy(out, rec_->payload.data(), rec_->payload.size());
        return rec_->payload.size();
    }
    std::size_t decode(const std::uint8_t*, std::size_t, float*,
                       std::size_t) noexcept override {
        return 0;
    }
    std::size_t decode_plc(float*, std::size_t) noexcept override { return 0; }
    np::CodecConfig config() const noexcept override { return cfg_; }
    np::Status update_config(np::CodecConfig cfg) noexcept override {
        ++rec_->update_config_calls;
        rec_->last_bitrate_bps = cfg.bitrate_bps;
        cfg_ = cfg;
        return np::kOk;
    }
    np::CodecStats stats() const noexcept override { return {}; }
    std::string_view codec_name() const noexcept override { return "fake"; }
    std::uint8_t payload_type() const noexcept override {
        return cfg_.payload_type;
    }

private:
    np::CodecConfig cfg_;
    CodecRecord* rec_;
};

/** A receive pipeline that records its callbacks and the config it was
 *  created with, so the test can drive the wiring end to end. */
class FakeAudioReceiver final : public np::IAudioReceiver {
public:
    FakeAudioReceiver(const np::AudioReceiverConfig& cfg,
                      ReceiverRecord& rec) noexcept
        : rec_(&rec) {
        rec_->cfg = cfg;
    }

    const char* name() const noexcept override { return "fake-rx"; }
    np::Status open() noexcept override { return np::kOk; }
    void close() noexcept override {}

    void set_callbacks(FrameCallback on_frame,
                       ErrorCallback on_error) noexcept override {
        ++rec_->set_callbacks_calls;
        rec_->frame_cb = std::move(on_frame);
        rec_->error_cb = std::move(on_error);
    }
    void push(const std::uint8_t*, std::size_t, std::uint32_t, std::uint16_t,
              std::uint32_t, np::TimestampUs) noexcept override {}
    void tick(np::TimestampUs) noexcept override {}
    void reset_stream(std::uint32_t) noexcept override {}
    Stats stats() const noexcept override { return rec_->stats; }

private:
    ReceiverRecord* rec_;
};

/** A decoder — the registry only needs it to *exist* under its id. */
class FakeAudioDecoder final : public np::IAudioDecoder {
public:
    const char* name() const noexcept override { return "fake-decoder"; }
    np::Status open() noexcept override { return np::kOk; }
    void close() noexcept override {}
    np::AudioDecodeFormat format() const noexcept override { return {}; }
    np::Status update_format(np::AudioDecodeFormat) noexcept override {
        return np::kOk;
    }
    std::size_t decode_packet(const std::uint8_t*, std::size_t,
                              std::uint32_t, np::AudioDecodedFrame*,
                              std::size_t) noexcept override {
        return 0;
    }
    std::size_t decode_plc(std::uint32_t, std::uint16_t,
                           np::AudioDecodedFrame*, std::size_t) noexcept override {
        return 0;
    }
    void reset() noexcept override {}
    Stats stats() const noexcept override { return {}; }
};

/** A BWE that always reports one fixed target bitrate. */
class FakeBwe final : public np::IBwe {
public:
    explicit FakeBwe(std::uint32_t target_bps) noexcept
        : target_bps_(target_bps) {}

    const char* name() const noexcept override { return "fake-bwe"; }
    np::Status open() noexcept override { return np::kOk; }
    void close() noexcept override {}
    void on_feedback(np::BweFeedback) noexcept override {}
    np::BweEstimate estimate() const noexcept override {
        np::BweEstimate e;
        e.target_bitrate_bps = target_bps_;
        return e;
    }
    void update_config(np::BweConfig) noexcept override {}
    np::BweConfig config() const noexcept override { return {}; }
    void reset() noexcept override {}

private:
    std::uint32_t target_bps_;
};

/** A scheduler that captures the zero-copy enqueue. */
class FakeScheduler final : public np::IScheduler {
public:
    explicit FakeScheduler(SchedulerRecord& rec) noexcept : rec_(&rec) {}

    const char* name() const noexcept override { return "fake-sched"; }
    np::Status open() noexcept override { return np::kOk; }
    void close() noexcept override {}

    void enqueue(np::Priority, nc::ByteSpan, np::Addr) noexcept override {}
    void enqueue_owned(np::Priority priority,
                       std::vector<std::uint8_t>&& data,
                       np::Addr) noexcept override {
        ++rec_->enqueue_owned_calls;
        rec_->last_priority = priority;
        rec_->last_payload = std::move(data);
    }
    int drain(int) noexcept override { return 0; }
    int drain_with(int, np::DrainCallback) noexcept override { return 0; }
    void on_bwe_update(std::uint32_t) noexcept override {}
    void reset() noexcept override {}
    np::SchedulerStats stats() const noexcept override { return {}; }
    np::SchedulerConfig config() const noexcept override { return {}; }
    std::vector<std::uint8_t> acquire_packet_buffer(
        std::size_t capacity_hint) noexcept override {
        ++rec_->acquire_packet_buffer_calls;
        rec_->last_acquire_hint = capacity_hint;
        std::vector<std::uint8_t> buffer;
        if (capacity_hint != 0) buffer.reserve(capacity_hint);
        return buffer;
    }

private:
    SchedulerRecord* rec_;
};

/** The proven ICE fake (same shape as `test_engine_audio_send.cpp`):
 *  reports `Connected` and captures every outbound datagram. */
class FakeIceTransport final : public np::IICETransport {
public:
    const char* name() const noexcept override { return "fake-ice"; }
    np::Status open() noexcept override { return np::kOk; }
    void close() noexcept override {}

    void set_callbacks(np::RecvCallback on_recv,
                       np::ErrorCallback on_error) noexcept override {
        on_recv_ = std::move(on_recv);
        on_error_ = std::move(on_error);
    }
    np::Status send(np::BufferView view, np::Addr = {}) noexcept override {
        sent_.emplace_back(view.data(), view.data() + view.size());
        return np::kOk;
    }
    int recv() noexcept override {
        int n = 0;
        while (!inbound_.empty()) {
            std::vector<std::uint8_t> pkt = std::move(inbound_.front());
            inbound_.erase(inbound_.begin());
            if (on_recv_) on_recv_(np::BufferView(pkt.data(), pkt.size()));
            ++n;
        }
        return n;
    }
    np::Addr local_addr() const noexcept override { return {}; }
    np::Addr remote_addr() const noexcept override { return {}; }

    np::IceState state() const noexcept override { return np::IceState::Connected; }
    std::string local_ufrag() const noexcept override { return "fakeufrag"; }
    std::string local_password() const noexcept override { return "fakepassword"; }
    bool wait_for_gathering(int) noexcept override { return true; }
    std::vector<std::string> gathered_local_candidates() const noexcept override {
        return {};
    }
    np::Status set_remote_description(std::string_view) noexcept override {
        return np::kOk;
    }
    np::Status add_remote_candidate(std::string_view) noexcept override {
        return np::kOk;
    }
    void set_bind_address(std::string_view) noexcept override {}
    void set_stun_server(std::string_view, std::uint16_t) noexcept override {}
    void set_local_port_range(std::uint16_t, std::uint16_t) noexcept override {}
    void add_turn_server(std::string_view, std::uint16_t, std::string_view,
                         std::string_view) noexcept override {}
    void set_bwe(np::IBwe*) noexcept override {}
    void set_scheduler(np::IScheduler*) noexcept override {}

    const std::vector<std::vector<std::uint8_t>>& sent() const noexcept {
        return sent_;
    }

private:
    np::RecvCallback on_recv_;
    np::ErrorCallback on_error_;
    std::vector<std::vector<std::uint8_t>> inbound_;
    std::vector<std::vector<std::uint8_t>> sent_;
};

// ---------------------------------------------------------------------------
// The factories
// ---------------------------------------------------------------------------
//
// Each registered factory resolves its record through a settable static
// target, so one factory instance serves the whole suite while every
// test still reads its own record.

class FakeAudio3AFactory final : public np::IAudio3AFactory {
public:
    static Audio3ARecord*& target() {
        static Audio3ARecord* r = nullptr;
        return r;
    }
    std::string_view id() const noexcept override { return "fake_3a"; }
    std::string_view display_name() const noexcept override {
        return "Fake 3A (test)";
    }
    np::IAudio3A* create() const override { return new FakeAudio3A(*target()); }
};

class FakeCodecFactory final : public np::ICodecFactory {
public:
    static CodecRecord*& target() {
        static CodecRecord* r = nullptr;
        return r;
    }
    std::string_view id() const noexcept override { return "fake_codec"; }
    std::string_view display_name() const noexcept override {
        return "Fake codec (test)";
    }
    np::ICodec* create(np::CodecConfig cfg) const override {
        return new FakeCodec(cfg, *target());
    }
};

class FakeAudioDecoderFactory final : public np::IAudioDecoderFactory {
public:
    std::string_view id() const noexcept override { return "fake_decoder"; }
    std::string_view display_name() const noexcept override {
        return "Fake audio decoder (test)";
    }
    np::IAudioDecoder* create() const override { return new FakeAudioDecoder(); }
};

class FakeAudioReceiverFactory final : public np::IAudioReceiverFactory {
public:
    static ReceiverRecord*& target() {
        static ReceiverRecord* r = nullptr;
        return r;
    }
    std::string_view id() const noexcept override { return "fake_rx"; }
    std::string_view display_name() const noexcept override {
        return "Fake audio receiver (test)";
    }
    np::IAudioReceiver* create(const np::AudioReceiverConfig& cfg) const override {
        return new FakeAudioReceiver(cfg, *target());
    }
};

/** A receiver factory whose `create()` returns null — the B-16 "the
 *  factory answered with a null product" failure. */
class NullReceiverFactory final : public np::IAudioReceiverFactory {
public:
    std::string_view id() const noexcept override { return "fake_rx_null"; }
    std::string_view display_name() const noexcept override {
        return "Null audio receiver (test)";
    }
    np::IAudioReceiver* create(const np::AudioReceiverConfig&) const override {
        return nullptr;
    }
};

/** A playback device whose cumulative played-sample count the test sets. */
class FakeAudioSink final : public np::IAudioSink {
public:
    explicit FakeAudioSink(SinkRecord& rec) noexcept : rec_(&rec) {}

    const char* name() const noexcept override { return "fake-sink"; }
    std::vector<np::AudioDevice> enumerate_devices() const noexcept override {
        return {};
    }
    std::vector<np::AudioDeviceFormat> supported_formats(
        const std::string&) const noexcept override {
        return {};
    }
    np::AudioDeviceCapabilities capabilities() const noexcept override {
        return {};
    }
    np::Status open() noexcept override { return np::kOk; }
    void close() noexcept override {}
    bool is_open() const noexcept override { return true; }
    np::AudioSinkConfig config() const noexcept override { return {}; }
    np::Status write(const float*, std::size_t, std::uint16_t) noexcept override {
        ++rec_->writes;
        return np::kOk;
    }
    std::uint64_t played_samples() const noexcept override { return rec_->played; }
    void set_on_playback_progress(np::AudioPlaybackCallback) noexcept override {}
    np::AudioDeviceStats stats() const noexcept override { return {}; }

private:
    SinkRecord* rec_;
};

// ---------------------------------------------------------------------------
// Fixture
// ---------------------------------------------------------------------------

class AudioPipelineTest : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        static FakeAudio3AFactory a3a_factory;
        static FakeCodecFactory codec_factory;
        static FakeAudioDecoderFactory decoder_factory;
        static FakeAudioReceiverFactory rx_factory;
        static NullReceiverFactory null_rx_factory;

        auto& reg = nc::PluginRegistry::instance();
        reg.register_audio3a("fake_3a", &a3a_factory);
        reg.register_codec("fake_codec", &codec_factory);
        reg.register_audio_decoder("fake_decoder", &decoder_factory);
        reg.register_audio_receiver("fake_rx", &rx_factory);
        reg.register_audio_receiver("fake_rx_null", &null_rx_factory);
    }

    void SetUp() override {
        FakeAudio3AFactory::target() = &a3a_rec_;
        FakeCodecFactory::target() = &codec_rec_;
        FakeAudioReceiverFactory::target() = &rx_rec_;

        config_ = EngineConfig{};
        // The fixture's default: no 3A plugin (the concrete NullAudio3A
        // fallback path), the registered fake codec, and the receive
        // pipeline disabled until an init test asks for it.
        config_.audio3a_name = "";
        config_.codec_name = "fake_codec";

        ice_t_ = &fake_ice_;
        Bind();
    }

    /** Wire every injected dependency.  Called from `SetUp`; the test
     *  may re-run it after mutating the members it closes over. */
    void Bind() {
        pipe_.set_config(config_);
        pipe_.set_scratch(scratch_);
        pipe_.set_timeline(timeline_);
        pipe_.set_audio3a(audio3a_);
        pipe_.set_codec(codec_);
        pipe_.set_audio_receiver(audio_receiver_);
        pipe_.set_bwe(bwe_);
        pipe_.set_scheduler(scheduler_);
        pipe_.set_ice(ice_t_);
        pipe_.set_bitrate_state(bitrate_current_, bitrate_ceiling_,
                                bitrate_last_step_);
        pipe_.set_error_reporter([this](std::uint32_t code, std::string_view msg) {
            errors_.emplace_back(code, std::string(msg));
        });
        pipe_.set_dtls_connected_checker([this] { return dtls_connected_; });
        pipe_.set_send_gate_blocked_checker([this] { return send_gate_blocked_; });
        pipe_.set_srtp_enabled_checker([this] { return srtp_enabled_; });
        pipe_.set_srtp_protector(
            [this](nc::ByteSpan payload, std::uint32_t, std::uint32_t)
                -> std::optional<nc::ByteSpan> {
                if (srtp_protect_null_) return std::nullopt;
                srtp_protect_.assign(payload.data(),
                                     payload.data() + payload.size());
                srtp_protect_.insert(srtp_protect_.end(), kSrtpAuthTagBytes,
                                     0x7E);
                return nc::ByteSpan(srtp_protect_.data(), srtp_protect_.size());
            });
        pipe_.set_frame_notifier([this](const float* pcm, std::size_t n) {
            notified_pcm_ = pcm;
            notified_floats_ = n;
        });
        pipe_.set_frame_info_deliverer(
            [this](const np::AudioOutputFrame& frame) {
                delivered_frame_ = frame;
            });
        pipe_.set_sink_writer([this](const float*, std::size_t n, std::uint8_t c) {
            ++sink_writes_;
            sink_write_samples_ = n;
            sink_write_channels_ = c;
        });
        pipe_.set_capture_time_lookup([this](std::uint32_t, std::uint32_t) {
            return capture_time_us_;
        });
        pipe_.set_inbound_audio_ssrc_lookup([this] { return inbound_ssrc_; });
        pipe_.set_inbound_frame_recorder([this](std::uint32_t ssrc) {
            inbound_frame_ssrcs_.push_back(ssrc);
        });
        pipe_.set_peer_tmmbr_limit_lookup([this] { return peer_limit_; });
        pipe_.set_audio_playout_capture_recorder([this](std::int64_t v) {
            noted_playout_capture_ = v;
        });
    }

    /** The send-path tests pre-create the codec fake directly in the slot
     *  (they must NOT call `init_audio_modules()`, which would overwrite
     *  the slot with a registry-created instance). */
    void BindSendPath() {
        if (!codec_) {
            codec_.reset(new FakeCodec(np::CodecConfig{}, codec_rec_));
        }
    }

    /** One whole 20 ms frame at the default 48 kHz / mono PCM format. */
    std::vector<float> one_frame() const {
        return std::vector<float>(960, 0.25f);
    }

    // ---- The collaborator under test -----------------------------------
    AudioState state_;
    AudioPipeline pipe_{state_};
    ScratchBuffers scratch_;
    TimelineState timeline_;

    // ---- The borrowed plugin slots --------------------------------------
    std::unique_ptr<np::IAudio3A> audio3a_;
    std::unique_ptr<np::ICodec> codec_;
    std::unique_ptr<np::IAudioReceiver> audio_receiver_;
    std::unique_ptr<np::IBwe> bwe_;
    std::unique_ptr<np::IScheduler> scheduler_;
    np::IICETransport* ice_t_ = nullptr;

    // ---- The borrowed bitrate scalars -----------------------------------
    int bitrate_current_ = 32000;
    int bitrate_ceiling_ = 32000;
    std::chrono::steady_clock::time_point bitrate_last_step_{};

    // ---- The configuration ----------------------------------------------
    EngineConfig config_;

    // ---- The engine-level hooks' observable state -----------------------
    bool dtls_connected_ = true;
    bool send_gate_blocked_ = false;
    bool srtp_enabled_ = false;
    bool srtp_protect_null_ = false;
    std::vector<std::uint8_t> srtp_protect_;
    std::vector<std::pair<std::uint32_t, std::string>> errors_;
    const float* notified_pcm_ = nullptr;
    std::size_t notified_floats_ = 0;
    np::AudioOutputFrame delivered_frame_{};
    int sink_writes_ = 0;
    std::size_t sink_write_samples_ = 0;
    std::uint8_t sink_write_channels_ = 0;
    std::int64_t capture_time_us_ = 0;
    std::uint32_t inbound_ssrc_ = 0;
    std::vector<std::uint32_t> inbound_frame_ssrcs_;
    std::uint32_t peer_limit_ = 0;
    std::int64_t noted_playout_capture_ = 0;

    // ---- The records the fakes write into -------------------------------
    Audio3ARecord a3a_rec_;
    CodecRecord codec_rec_;
    ReceiverRecord rx_rec_;
    SchedulerRecord sched_rec_;
    SinkRecord sink_rec_;
    FakeIceTransport fake_ice_;
};

// ============================================================================
// 1. init_audio_modules()
// ============================================================================

TEST_F(AudioPipelineTest, InitWithEmptyAudio3aInstallsTheConcreteFallback) {
    pipe_.init_audio_modules();

    EXPECT_NE(pipe_.concrete_3a_handle().get(), nullptr)
        << "with no 3A plugin the concrete NullAudio3A fallback is installed";
    EXPECT_EQ(audio3a_.get(), nullptr);

    // The codec was resolved through the seam and opened.
    ASSERT_NE(codec_.get(), nullptr);
    auto* fake = static_cast<FakeCodec*>(codec_.get());
    EXPECT_EQ(fake->config().bitrate_bps, 32000)
        << "the encoder starts at the mono ceiling";
    EXPECT_EQ(fake->config().fec_enabled, true);
    EXPECT_EQ(fake->config().packet_loss_perc, 5);

    // The adaptation controller starts at the ceiling.
    EXPECT_EQ(bitrate_current_, 32000);
    EXPECT_EQ(bitrate_ceiling_, 32000);
}

TEST_F(AudioPipelineTest, InitPrefersARegisteredAudio3aPlugin) {
    config_.audio3a_name = "fake_3a";
    pipe_.init_audio_modules();

    ASSERT_NE(audio3a_.get(), nullptr);
    EXPECT_GE(a3a_rec_.set_callbacks_calls, 1)
        << "the 3A callbacks must be installed before open() (make_plugin "
           "post_create)";
    EXPECT_EQ(pipe_.concrete_3a_handle().get(), nullptr)
        << "a plugin that answered means no concrete fallback";
}

TEST_F(AudioPipelineTest, InitWithMissingAudio3aIsSilentAndFallsBack) {
    config_.audio3a_name = "no_such_3a";
    // Keep the test focused on the 3A slot: disable the receive pipeline
    // so the unregistered default decoder/receiver names do not fire
    // `kAudioDecoderMissing`.
    config_.audio_decoder_name = "";
    config_.audio_receiver_name = "";
    pipe_.init_audio_modules();

    EXPECT_TRUE(errors_.empty()) << "a missing 3A plugin is silent (the "
                                    "fallback covers the gap)";
    EXPECT_NE(pipe_.concrete_3a_handle().get(), nullptr);
}

TEST_F(AudioPipelineTest, InitWithFailingAudio3aOpenReportsAndFallsBack) {
    config_.audio3a_name = "fake_3a";
    a3a_rec_.fail_open = true;
    config_.audio_decoder_name = "";
    config_.audio_receiver_name = "";
    pipe_.init_audio_modules();

    ASSERT_EQ(errors_.size(), 1u);
    EXPECT_EQ(errors_[0].first, nc::kAudio3APluginOpenFailed)
        << "a configured 3A plugin that refuses to open is a hard error";
    EXPECT_EQ(audio3a_.get(), nullptr)
        << "the failed plugin's slot is reset, so the fallback runs";
    EXPECT_NE(pipe_.concrete_3a_handle().get(), nullptr);
}

TEST_F(AudioPipelineTest, InitWithoutDecoderNameDisablesRxSilently) {
    config_.audio_decoder_name = "";
    pipe_.init_audio_modules();

    EXPECT_TRUE(state_.audio_rx_disabled);
    EXPECT_TRUE(errors_.empty())
        << "an explicitly disabled receive pipeline is not an error";
}

TEST_F(AudioPipelineTest, InitWithoutReceiverNameDisablesRxSilently) {
    config_.audio_receiver_name = "";
    pipe_.init_audio_modules();

    EXPECT_TRUE(state_.audio_rx_disabled);
    EXPECT_TRUE(errors_.empty());
}

TEST_F(AudioPipelineTest, InitWithMissingDecoderReportsOnceAndDisables) {
    config_.audio_decoder_name = "no_such_decoder";
    pipe_.init_audio_modules();

    ASSERT_EQ(errors_.size(), 1u);
    EXPECT_EQ(errors_[0].first, nc::kAudioDecoderMissing);
    EXPECT_TRUE(state_.audio_rx_disabled);
    EXPECT_EQ(audio_receiver_.get(), nullptr);
}

TEST_F(AudioPipelineTest, InitCreatesTheReceiverAndWiresItsCallbacks) {
    config_.audio_decoder_name = "fake_decoder";
    config_.audio_receiver_name = "fake_rx";
    pipe_.init_audio_modules();

    ASSERT_NE(audio_receiver_.get(), nullptr);
    EXPECT_GE(rx_rec_.set_callbacks_calls, 1);

    // The receiver was configured from the engine's audio policy.
    EXPECT_EQ(rx_rec_.cfg.jb_plugin_id, std::string(config_.jb_name));
    EXPECT_EQ(rx_rec_.cfg.decoder_plugin_id, "fake_decoder");
    EXPECT_EQ(rx_rec_.cfg.clock_rate_hz, 48000u);
    EXPECT_EQ(rx_rec_.cfg.decoder_channels, 2u)
        << "the negotiated decoder channel count (Opus stereo)";
    EXPECT_EQ(rx_rec_.cfg.output_channels, 1u)
        << "downmix to the engine's PCM channel count";
    EXPECT_EQ(rx_rec_.cfg.frame_duration_ms, 20u);
    EXPECT_EQ(rx_rec_.cfg.target_delay_ms, 40u);
    EXPECT_EQ(rx_rec_.cfg.min_delay_ms, 10u);
    EXPECT_EQ(rx_rec_.cfg.max_delay_ms, 200u);
    EXPECT_EQ(rx_rec_.cfg.enable_fec_recovery, true);
    EXPECT_EQ(rx_rec_.cfg.packet_loss_perc, 5);

    // The wiring is real: fire the recorded frame callback and the
    // pipeline counts the frame as a decoded handover.
    const float pcm[480] = {};
    np::AudioOutputFrame frame{};
    frame.pcm = pcm;
    frame.samples_per_channel = 480;
    frame.channels = 1;
    rx_rec_.frame_cb(frame);
    EXPECT_EQ(state_.audio_frames_received, 1u);

    // ... and the error callback bridges into the engine's on_error with
    // the decode-failure code.
    rx_rec_.error_cb(np::kErrCorrupt, "bad payload");
    ASSERT_EQ(errors_.size(), 1u);
    EXPECT_EQ(errors_[0].first, nc::kAudioDecodeFailed);
    EXPECT_EQ(errors_[0].second, "bad payload");
}

TEST_F(AudioPipelineTest, InitWithNullReceiverProductReportsAndDisables) {
    config_.audio_decoder_name = "fake_decoder";
    config_.audio_receiver_name = "fake_rx_null";
    pipe_.init_audio_modules();

    ASSERT_EQ(errors_.size(), 1u);
    EXPECT_EQ(errors_[0].first, nc::kAudioReceiverMissing);
    EXPECT_TRUE(state_.audio_rx_disabled);
    EXPECT_EQ(audio_receiver_.get(), nullptr)
        << "the failed receiver's slot is reset";
}

TEST_F(AudioPipelineTest, InitSetsTheBitrateScalarsToTheResolvedCeiling) {
    bitrate_current_ = 0;
    bitrate_ceiling_ = 0;
    pipe_.init_audio_modules();

    EXPECT_EQ(bitrate_current_, 32000)
        << "the adaptation controller starts at the resolved ceiling";
    EXPECT_EQ(bitrate_ceiling_, 32000);
}

// ============================================================================
// 2. send_audio()
// ============================================================================

TEST_F(AudioPipelineTest, SendRejectsANullBufferAndReportsIt) {
    const auto rc = pipe_.send_audio(nullptr, 128);

    EXPECT_EQ(rc, nc::kEngineInvalidParam);
    EXPECT_EQ(state_.audio_encode_errors, 1u);
    EXPECT_EQ(state_.audio_streams.def.encode_errors, 1u);
    ASSERT_EQ(errors_.size(), 1u);
    EXPECT_EQ(errors_[0].first, nc::kAudioEncodeFailed);
}

TEST_F(AudioPipelineTest, SendRejectsAnEmptyBufferAndReportsIt) {
    std::vector<float> pcm(64, 0.0f);
    const auto rc = pipe_.send_audio(pcm.data(), 0);

    EXPECT_EQ(rc, nc::kEngineInvalidParam);
    EXPECT_EQ(state_.audio_encode_errors, 1u);
    ASSERT_EQ(errors_.size(), 1u);
}

TEST_F(AudioPipelineTest, SendBeforeDtlsConnectedIsNotReady) {
    dtls_connected_ = false;
    auto pcm = one_frame();

    EXPECT_EQ(pipe_.send_audio(pcm.data(), pcm.size()), nc::kEngineNotReady);
    EXPECT_EQ(state_.audio_encode_errors, 0u)
        << "a gate rejection is not an encode failure";
    EXPECT_TRUE(fake_ice_.sent().empty());
}

TEST_F(AudioPipelineTest, SendWhenTheIceSendGateIsBlockedIsNotReady) {
    send_gate_blocked_ = true;
    auto pcm = one_frame();

    EXPECT_EQ(pipe_.send_audio(pcm.data(), pcm.size()), nc::kEngineNotReady);
    EXPECT_TRUE(fake_ice_.sent().empty());
}

TEST_F(AudioPipelineTest, SendPutsOneRtpPacketPerFrameOnTheWire) {
    BindSendPath();
    auto pcm = one_frame();

    EXPECT_EQ(pipe_.send_audio(pcm.data(), pcm.size()), 0u);

    const auto& sent = fake_ice_.sent();
    ASSERT_EQ(sent.size(), 1u);
    const auto& pkt = sent[0];
    // RTP header (RFC 3550 §5.1): V=2, PT=111, no marker, then the
    // 3-byte payload the fake codec wrote.
    EXPECT_EQ(pkt.size(), kRtpHeaderBytes + 3u);
    EXPECT_EQ(pkt[0], 0x80);
    EXPECT_EQ(pkt[1], 0x6F) << "marker=0, payload type=111";
    EXPECT_EQ(pkt[2], 0x00) << "sequence number starts at 0";
    EXPECT_EQ(pkt[4], 0x00) << "media timestamp starts at 0";
    EXPECT_TRUE(std::equal(pkt.begin() + kRtpHeaderBytes, pkt.end(),
                           codec_rec_.payload.begin()));

    EXPECT_EQ(state_.audio_frames_sent, 1u);
    EXPECT_EQ(state_.audio_bytes_sent, kRtpHeaderBytes + 3u);
    EXPECT_EQ(state_.audio_samples_in, 960u);
    EXPECT_EQ(state_.audio_seq, 1u);
    EXPECT_EQ(state_.audio_ts, 960u);
    EXPECT_EQ(state_.audio_accum_frames, 0u)
        << "the whole frame drained; no residual stays behind";
}

TEST_F(AudioPipelineTest, SendAccumulatesAPartialFrame) {
    BindSendPath();
    std::vector<float> pcm(1000, 0.25f);

    EXPECT_EQ(pipe_.send_audio(pcm.data(), pcm.size()), 0u);

    EXPECT_EQ(fake_ice_.sent().size(), 1u)
        << "1000 samples carry exactly one whole 20 ms frame";
    EXPECT_EQ(state_.audio_accum_frames, 40u)
        << "the 40-sample residual stays in the accumulator";
}

TEST_F(AudioPipelineTest, SendDrainsABurstOfFramesFromTheRightOffsets) {
    // The regression test for the out-of-bounds read in the drain loop.
    //
    // ── What the defect was ──────────────────────────────────────────
    //
    // The drain loop steps through the accumulator one frame at a time.
    // The old code advanced the cursor by `frame_samples * channels`
    // floats while the accumulator holds `channels` floats per frame —
    // so the second frame of a burst was read from an offset **past**
    // the end of the buffer, and the third from further still.
    //
    // ── Why no existing test could see it ────────────────────────────
    //
    // Every existing case fed the pipeline **one** frame at a time (or
    // a partial frame that never completed).  With a single frame the
    // cursor is 0 and the offset is 0, so the arithmetic is right *by
    // accident*; the first multiplication only starts to overshoot on
    // the second frame of the same drain.  A one-frame test therefore
    // passes with either formula, and the bug survives it.
    //
    // The shape that locks the bug is exactly the shape the old code
    // got wrong: **one call, several whole frames** — which is what a
    // real capture pump delivers.
    //
    // ── What is asserted ─────────────────────────────────────────────
    //
    // Not the packet count (the old code produced the right count too)
    // but the **samples each frame was encoded from**.  Each frame is
    // filled with a distinct value, so a mis-offset read lands on the
    // wrong value and cannot be mistaken for the right one.
    BindSendPath();

    constexpr std::size_t kFrames = 4;
    constexpr std::size_t kFrameSamples = 960;  // 20 ms at 48 kHz, mono
    std::vector<float> pcm(kFrames * kFrameSamples, 0.0f);
    for (std::size_t f = 0; f < kFrames; ++f) {
        const float marker = static_cast<float>(f + 1);
        for (std::size_t i = 0; i < kFrameSamples; ++i) {
            pcm[f * kFrameSamples + i] = marker;
        }
    }

    EXPECT_EQ(pipe_.send_audio(pcm.data(), pcm.size()), 0u);

    // Every whole frame became exactly one packet.
    EXPECT_EQ(fake_ice_.sent().size(), kFrames);
    EXPECT_EQ(state_.audio_frames_sent, kFrames);
    EXPECT_EQ(state_.audio_accum_frames, 0u)
        << "the whole burst drained; no residual stays behind";

    // And each frame was encoded from **its own** samples.
    ASSERT_EQ(codec_rec_.encoded_frames.size(), kFrames)
        << "the codec must have seen exactly one call per frame";
    for (std::size_t f = 0; f < kFrames; ++f) {
        const auto& encoded = codec_rec_.encoded_frames[f];
        ASSERT_EQ(encoded.size(), kFrameSamples)
            << "frame " << f << " was encoded with the wrong length";
        const float expected = static_cast<float>(f + 1);
        for (std::size_t i = 0; i < kFrameSamples; ++i) {
            ASSERT_EQ(encoded[i], expected)
                << "frame " << f << " was encoded from the wrong offset "
                << "(sample " << i << "): the drain cursor stepped by the "
                << "wrong unit";
        }
    }
}

TEST_F(AudioPipelineTest, SendDrainsABurstWithAResidualFrameAndKeepsTheOrder) {
    // The same defect, with a partial frame at the end: the residual
    // must stay behind **and** the frames before it must be encoded
    // from their own offsets.
    //
    // This is the shape a capture pump really produces — a chunk that
    // straddles the frame boundary.
    BindSendPath();

    constexpr std::size_t kFrameSamples = 960;
    constexpr std::size_t kFrames = 3;
    constexpr std::size_t kResidual = 137;
    std::vector<float> pcm(kFrames * kFrameSamples + kResidual, 0.0f);
    for (std::size_t f = 0; f < kFrames; ++f) {
        const float marker = static_cast<float>(f + 1);
        for (std::size_t i = 0; i < kFrameSamples; ++i) {
            pcm[f * kFrameSamples + i] = marker;
        }
    }

    EXPECT_EQ(pipe_.send_audio(pcm.data(), pcm.size()), 0u);

    EXPECT_EQ(fake_ice_.sent().size(), kFrames);
    EXPECT_EQ(state_.audio_accum_frames, kResidual)
        << "the partial frame stays behind for the next call";
    ASSERT_EQ(codec_rec_.encoded_frames.size(), kFrames);
    for (std::size_t f = 0; f < kFrames; ++f) {
        const float expected = static_cast<float>(f + 1);
        for (std::size_t i = 0; i < kFrameSamples; ++i) {
            ASSERT_EQ(codec_rec_.encoded_frames[f][i], expected)
                << "frame " << f << " was encoded from the wrong offset";
        }
    }
}

TEST_F(AudioPipelineTest, SendChunkedCaptureYieldsOnePacketPerFrame) {
    BindSendPath();
    std::vector<float> piece(320, 0.25f);

    for (int i = 0; i < 3; ++i) {
        EXPECT_EQ(pipe_.send_audio(piece.data(), piece.size()), 0u);
    }

    EXPECT_EQ(fake_ice_.sent().size(), 1u)
        << "the host's chunking must not change how many frames go on the "
           "wire — 3 x 320 = one whole frame";
    EXPECT_EQ(state_.audio_accum_frames, 0u);
}

TEST_F(AudioPipelineTest, SendMediaTimestampAdvancesByOneFramePerPacket) {
    BindSendPath();
    auto pcm = one_frame();

    EXPECT_EQ(pipe_.send_audio(pcm.data(), pcm.size()), 0u);
    EXPECT_EQ(pipe_.send_audio(pcm.data(), pcm.size()), 0u);

    const auto& sent = fake_ice_.sent();
    ASSERT_EQ(sent.size(), 2u);
    const auto& first = sent[0];
    const auto& second = sent[1];
    auto ts_of = [](const std::vector<std::uint8_t>& p) {
        return (static_cast<std::uint32_t>(p[4]) << 24) |
               (static_cast<std::uint32_t>(p[5]) << 16) |
               (static_cast<std::uint32_t>(p[6]) << 8) | p[7];
    };
    auto seq_of = [](const std::vector<std::uint8_t>& p) {
        return static_cast<std::uint16_t>((p[2] << 8) | p[3]);
    };
    EXPECT_EQ(ts_of(second), ts_of(first) + 960u);
    EXPECT_EQ(seq_of(second), static_cast<std::uint16_t>(seq_of(first) + 1));
    EXPECT_EQ(state_.audio_ts, 1920u);
    EXPECT_EQ(state_.audio_seq, 2u);
}

TEST_F(AudioPipelineTest, SendStampsTheNegotiatedPayloadTypeOnTheWire) {
    BindSendPath();
    state_.negotiated_audio_pt = 100;  // the answer re-mapped Opus
    auto pcm = one_frame();

    EXPECT_EQ(pipe_.send_audio(pcm.data(), pcm.size()), 0u);

    const auto& sent = fake_ice_.sent();
    ASSERT_EQ(sent.size(), 1u);
    EXPECT_EQ(sent[0][1], 100)
        << "the wire carries the *negotiated* payload type, not the "
           "configured 111";
}

TEST_F(AudioPipelineTest, SendEncoderFailureCountsReportsAndLeavesASeqGap) {
    BindSendPath();
    codec_rec_.fail_encode = true;
    auto pcm = one_frame();

    EXPECT_EQ(pipe_.send_audio(pcm.data(), pcm.size()), 0u);

    EXPECT_TRUE(fake_ice_.sent().empty());
    EXPECT_EQ(state_.audio_frames_sent, 0u);
    EXPECT_EQ(state_.audio_encode_errors, 1u);
    ASSERT_EQ(errors_.size(), 1u);
    EXPECT_EQ(errors_[0].first, nc::kAudioEncodeFailed);
    EXPECT_EQ(state_.audio_seq, 1u)
        << "the lost frame leaves a gap in the sequence number (A-8)";
    EXPECT_EQ(state_.audio_ts, 960u)
        << "and the media clock keeps running — a loss, never a hole";
}

TEST_F(AudioPipelineTest, SendWithoutACodecPluginReportsTheLoss) {
    // No `BindSendPath()` — the codec slot stays null.
    auto pcm = one_frame();

    EXPECT_EQ(pipe_.send_audio(pcm.data(), pcm.size()), 0u);

    EXPECT_TRUE(fake_ice_.sent().empty());
    EXPECT_EQ(state_.audio_encode_errors, 1u);
    ASSERT_EQ(errors_.size(), 1u);
    EXPECT_EQ(errors_[0].first, nc::kAudioEncodeFailed);
}

TEST_F(AudioPipelineTest, SendSrtpDropCountsThePacketButSendsNothing) {
    BindSendPath();
    srtp_enabled_ = true;
    srtp_protect_null_ = true;  // SRTP installed but no session for this SSRC
    auto pcm = one_frame();

    EXPECT_EQ(pipe_.send_audio(pcm.data(), pcm.size()), 0u);

    EXPECT_TRUE(fake_ice_.sent().empty()) << "the drop is silent on the wire";
    EXPECT_EQ(state_.audio_frames_sent, 1u)
        << "the counters advance before SRTP — the frame *was* encoded";
    EXPECT_EQ(state_.audio_bytes_sent, kRtpHeaderBytes + 3u);
    EXPECT_EQ(state_.audio_seq, 1u);
    EXPECT_EQ(state_.audio_ts, 960u);
}

TEST_F(AudioPipelineTest, SendSrtpProtectionAppliesTheProtectedPayload) {
    BindSendPath();
    srtp_enabled_ = true;
    auto pcm = one_frame();

    EXPECT_EQ(pipe_.send_audio(pcm.data(), pcm.size()), 0u);

    const auto& sent = fake_ice_.sent();
    ASSERT_EQ(sent.size(), 1u);
    EXPECT_EQ(sent[0].size(), kRtpHeaderBytes + 3u + kSrtpAuthTagBytes)
        << "the protected packet carries the RTP header + payload + tag";
    EXPECT_TRUE(std::equal(sent[0].end() - kSrtpAuthTagBytes, sent[0].end(),
                           std::vector<std::uint8_t>(kSrtpAuthTagBytes, 0x7E).begin()))
        << "the fake protector's tag is on the wire";
}

TEST_F(AudioPipelineTest, SendThroughTheSchedulerEnqueuesTheOwnedPacket) {
    scheduler_.reset(new FakeScheduler(sched_rec_));
    BindSendPath();
    auto pcm = one_frame();

    EXPECT_EQ(pipe_.send_audio(pcm.data(), pcm.size()), 0u);

    EXPECT_TRUE(fake_ice_.sent().empty()) << "the scheduler owns the wire";
    EXPECT_EQ(sched_rec_.enqueue_owned_calls, 1);
    EXPECT_EQ(sched_rec_.last_priority, np::Priority::kAudio);
    ASSERT_EQ(sched_rec_.last_payload.size(), kRtpHeaderBytes + 3u);
    EXPECT_EQ(sched_rec_.last_payload[1], 0x6F);
    EXPECT_EQ(sched_rec_.acquire_packet_buffer_calls, 1);
    EXPECT_EQ(sched_rec_.last_acquire_hint, kRtpHeaderBytes + 3u + kSrtpAuthTagBytes)
        << "the pooled buffer is acquired with room for the auth tag";
    EXPECT_EQ(state_.audio_frames_sent, 1u);
}

TEST_F(AudioPipelineTest, SendTimelineStampsAbsSendTimeAndRecordsTheSendInstant) {
    BindSendPath();
    config_.timeline_enabled = true;
    timeline_.local_abs_send_time_id = 4;
    timeline_.boot_epoch_offset_us = 0;
    auto pcm = one_frame();

    const std::int64_t before_us =
        std::chrono::duration_cast<std::chrono::microseconds>(
            nc::SteadyClock::now().time_since_epoch()).count();
    EXPECT_EQ(pipe_.send_audio(pcm.data(), pcm.size()), 0u);
    const std::int64_t after_us =
        std::chrono::duration_cast<std::chrono::microseconds>(
            nc::SteadyClock::now().time_since_epoch()).count();

    const auto& sent = fake_ice_.sent();
    ASSERT_EQ(sent.size(), 1u);
    const auto& pkt = sent[0];
    // RTP header (12) + the 0xBEDE extension header (4) + the one-byte
    // form abs-send-time element (4: id 4, len 3, 24-bit value) + payload.
    EXPECT_EQ(pkt.size(), kRtpHeaderBytes + 4u + 4u + 3u);
    EXPECT_EQ(pkt[12], 0xBE);
    EXPECT_EQ(pkt[13], 0xDE);
    EXPECT_EQ(pkt[14], 0x00);
    EXPECT_EQ(pkt[15], 0x01) << "one extension word";
    EXPECT_EQ(pkt[16], 0x42) << "id=4, len=3 (one-byte form)";

    EXPECT_GE(state_.audio_last_send_unix_us, before_us);
    EXPECT_LE(state_.audio_last_send_unix_us, after_us)
        << "the send instant the Sender Report will reuse is the instant "
           "this packet was stamped";
}

// ============================================================================
// 3. on_audio_frame_decoded()
// ============================================================================

TEST_F(AudioPipelineTest, DecodedFrameCountsAndFiresEveryCallback) {
    const float pcm[480] = {};
    np::AudioOutputFrame frame{};
    frame.pcm = pcm;
    frame.samples_per_channel = 480;
    frame.channels = 1;
    frame.rtp_timestamp = 777;
    frame.sample_rate_hz = 48000;
    frame.playout_time_us = 1234;

    pipe_.on_audio_frame_decoded(frame);

    EXPECT_EQ(state_.audio_frames_received, 1u);
    EXPECT_EQ(state_.audio_samples_received, 480u);
    EXPECT_EQ(state_.audio_streams.def.frames_received, 1u);
    EXPECT_EQ(state_.audio_streams.def.samples_received, 480u);
    EXPECT_EQ(notified_floats_, 480u)
        << "the legacy tap's size_t is the interleaved float count";
    EXPECT_EQ(notified_pcm_, pcm);
    EXPECT_EQ(delivered_frame_.rtp_timestamp, 777u)
        << "the detailed callback fires after the legacy one, same frame";
    EXPECT_EQ(sink_writes_, 1);
    EXPECT_EQ(sink_write_samples_, 480u);
    EXPECT_EQ(sink_write_channels_, 1u);
}

TEST_F(AudioPipelineTest, DecodedConcealedAndFecFlagsCount) {
    const float pcm[480] = {};
    np::AudioOutputFrame frame{};
    frame.pcm = pcm;
    frame.samples_per_channel = 480;
    frame.concealed = true;
    frame.fec_recovered = true;

    pipe_.on_audio_frame_decoded(frame);

    EXPECT_EQ(state_.audio_frames_concealed, 1u);
    EXPECT_EQ(state_.audio_frames_fec_recovered, 1u);
    EXPECT_EQ(state_.audio_streams.def.frames_concealed, 1u);
    EXPECT_EQ(state_.audio_streams.def.frames_fec_recovered, 1u);
}

TEST_F(AudioPipelineTest, DecodedNullOrEmptyFrameIsIgnored) {
    np::AudioOutputFrame null_frame{};
    pipe_.on_audio_frame_decoded(null_frame);
    EXPECT_EQ(state_.audio_frames_received, 0u);

    const float pcm[1] = {0.0f};
    np::AudioOutputFrame empty{};
    empty.pcm = pcm;
    empty.samples_per_channel = 0;
    pipe_.on_audio_frame_decoded(empty);
    EXPECT_EQ(state_.audio_frames_received, 0u);
}

TEST_F(AudioPipelineTest, DecodedRunsThe3aRenderStage) {
    audio3a_.reset(new FakeAudio3A(a3a_rec_));
    const float pcm[480] = {};
    np::AudioOutputFrame frame{};
    frame.pcm = pcm;
    frame.samples_per_channel = 480;
    frame.channels = 1;

    pipe_.on_audio_frame_decoded(frame);

    EXPECT_EQ(a3a_rec_.process_render_calls, 1);
    EXPECT_EQ(a3a_rec_.set_render_delivered_calls, 1);
    EXPECT_EQ(a3a_rec_.last_render_delivered, 480u)
        << "without a playback device the frame is assumed to have reached "
           "the speaker";
}

TEST_F(AudioPipelineTest, DecodedWithASinkReportsTheDevicesCumulativeCount) {
    audio3a_.reset(new FakeAudio3A(a3a_rec_));
    state_.audio_sink.reset(new FakeAudioSink(sink_rec_));
    sink_rec_.played = 1000;
    const float pcm[480] = {};
    np::AudioOutputFrame frame{};
    frame.pcm = pcm;
    frame.samples_per_channel = 480;

    pipe_.on_audio_frame_decoded(frame);

    EXPECT_EQ(a3a_rec_.last_render_delivered, 1000u)
        << "the reference follows the device's cumulative played-sample "
           "count, not the frame size";
    EXPECT_EQ(state_.audio_render_delivered_reported, 1000u);
    EXPECT_EQ(state_.audio_playback_samples_played, 1000u);
}

TEST_F(AudioPipelineTest, DecodedRecordsTheCaptureInstantForTheRenderClock) {
    capture_time_us_ = 12345;
    const float pcm[480] = {};
    np::AudioOutputFrame frame{};
    frame.pcm = pcm;
    frame.samples_per_channel = 480;
    frame.rtp_timestamp = 999;

    pipe_.on_audio_frame_decoded(frame);

    EXPECT_EQ(noted_playout_capture_, 12345)
        << "the reconstructed capture instant reaches the render clock even "
           "when no detailed callback is installed";
}

TEST_F(AudioPipelineTest, DecodedAttributesTheFrameToTheInboundSsrc) {
    inbound_ssrc_ = 0x1234;
    const float pcm[480] = {};
    np::AudioOutputFrame frame{};
    frame.pcm = pcm;
    frame.samples_per_channel = 480;

    pipe_.on_audio_frame_decoded(frame);

    ASSERT_EQ(inbound_frame_ssrcs_.size(), 1u);
    EXPECT_EQ(inbound_frame_ssrcs_[0], 0x1234u);
}

// ============================================================================
// 4. The BWE-linked bitrate adaptation
// ============================================================================

TEST_F(AudioPipelineTest, ResolveCeilingDefaultsToTheMonoRate) {
    EXPECT_EQ(pipe_.resolve_audio_bitrate_ceiling(), 32000);
}

TEST_F(AudioPipelineTest, ResolveCeilingHonorsAnExplicitConfig) {
    config_.audio_bitrate_bps = 50000;
    EXPECT_EQ(pipe_.resolve_audio_bitrate_ceiling(), 50000);
}

TEST_F(AudioPipelineTest, ResolveCeilingStereoIs64k) {
    config_.pcm_channels = 2;
    EXPECT_EQ(pipe_.resolve_audio_bitrate_ceiling(), 64000);
}

TEST_F(AudioPipelineTest, AdaptiveStepLowersTheEncoderToTheReservedShare) {
    BindSendPath();
    bwe_.reset(new FakeBwe(200000));
    // Mono fixture: current = ceiling = 32000, share = 0.1, floor = 8000.
    // reserved = round(200000 * 0.1) = 20000 -> the fall path applies it
    // in one step (20000 is more than 50 % below current, so no ramp cap
    // binds).
    pipe_.maybe_update_audio_bitrate();

    EXPECT_EQ(bitrate_current_, 20000);
    EXPECT_EQ(codec_rec_.last_bitrate_bps, 20000)
        << "the new rate was pushed into the running encoder";
    EXPECT_EQ(codec_rec_.update_config_calls, 1);
}

TEST_F(AudioPipelineTest, AdaptiveStepIsRateLimited) {
    BindSendPath();
    bwe_.reset(new FakeBwe(200000));
    bitrate_last_step_ = std::chrono::steady_clock::now();

    pipe_.maybe_update_audio_bitrate();

    EXPECT_EQ(bitrate_current_, 32000)
        << "a step within the update interval does nothing";
    EXPECT_EQ(codec_rec_.update_config_calls, 0);
}

TEST_F(AudioPipelineTest, NonAdaptiveEncoderIsStillBroughtUnderThePeerLimit) {
    BindSendPath();
    bwe_.reset(new FakeBwe(200000));
    config_.audio_bitrate_adaptive = false;
    peer_limit_ = 15000;

    pipe_.maybe_update_audio_bitrate();

    EXPECT_EQ(bitrate_current_, 15000)
        << "the TMMBN that acknowledged the TMMBR is a promise, and a "
           "promise outranks the pinned-encoder switch";
}

TEST_F(AudioPipelineTest, ThePeerLimitWinsOverTheLocalFloor) {
    BindSendPath();
    bwe_.reset(new FakeBwe(200000));
    peer_limit_ = 5000;  // below the 8000 floor

    pipe_.maybe_update_audio_bitrate();

    EXPECT_EQ(bitrate_current_, 5000)
        << "a promise to send *less* is not something the local floor may "
           "override (peer-wins)";
}

TEST_F(AudioPipelineTest, ApplyBitratePushesTheNewRateIntoTheCodec) {
    codec_.reset(new FakeCodec(np::CodecConfig{}, codec_rec_));

    pipe_.apply_audio_bitrate(24000, 32000, 200000, 0);

    EXPECT_EQ(codec_rec_.last_bitrate_bps, 24000);
    EXPECT_EQ(codec_rec_.update_config_calls, 1);
    EXPECT_EQ(bitrate_current_, 24000);
}

// ============================================================================
// 5. append_audio_stream_stats()
// ============================================================================

TEST_F(AudioPipelineTest, AppendStatsPublishesTheDefaultStreamEntry) {
    BindSendPath();
    auto pcm = one_frame();
    pipe_.send_audio(pcm.data(), pcm.size());

    std::vector<nimrtc::engine::AudioStreamStats> out;
    pipe_.append_audio_stream_stats(out);

    ASSERT_EQ(out.size(), 1u);
    const auto& s = out[0];
    EXPECT_EQ(s.stream_id, "default");
    EXPECT_EQ(s.ssrc, 0u);
    EXPECT_EQ(s.payload_type, 111);
    EXPECT_EQ(s.codec_name, "opus");
    EXPECT_EQ(s.clock_rate_hz, 48000u);
    EXPECT_EQ(s.channels, 2u);
    EXPECT_EQ(s.frame_duration_ms, 20u);
    EXPECT_EQ(s.packets_sent, 1u);
    EXPECT_EQ(s.bytes_sent, kRtpHeaderBytes + 3u);
    EXPECT_EQ(s.encode_errors, 0u);
    EXPECT_EQ(s.samples_in, 960u);
    EXPECT_EQ(s.encoder_bitrate_bps, 32000u);
    EXPECT_EQ(s.bitrate_bps, 0u)
        << "no elapsed time has passed since the stream started";
}

TEST_F(AudioPipelineTest, AppendStatsPublishesTheReceiverFigures) {
    audio_receiver_.reset(new FakeAudioReceiver(np::AudioReceiverConfig{},
                                                rx_rec_));
    rx_rec_.stats.jitter_ms = 12;
    rx_rec_.stats.current_delay_ms = 34;
    rx_rec_.stats.packets_lost = 3;
    rx_rec_.stats.decode_errors = 2;
    rx_rec_.stats.packets_dropped = 1;

    std::vector<nimrtc::engine::AudioStreamStats> out;
    pipe_.append_audio_stream_stats(out);

    ASSERT_EQ(out.size(), 1u);
    const auto& s = out[0];
    EXPECT_EQ(s.jitter_ms, 12u);
    EXPECT_EQ(s.playout_delay_ms, 34u);
    EXPECT_EQ(s.packets_lost, 3u);
    EXPECT_EQ(s.decode_errors, 2u);
    EXPECT_EQ(s.packets_dropped, 1u);
}

TEST_F(AudioPipelineTest, AppendStatsPublishesTheInboundSourceCounters) {
    inbound_ssrc_ = 0x1234;
    state_.audio_streams.note_inbound_packet(0x1234, 111, 100, "opus");

    std::vector<nimrtc::engine::AudioStreamStats> out;
    pipe_.append_audio_stream_stats(out);

    ASSERT_EQ(out.size(), 1u);
    const auto& s = out[0];
    EXPECT_EQ(s.inbound_ssrc, 0x1234u);
    EXPECT_EQ(s.packets_received, 1u);
    EXPECT_EQ(s.bytes_received, 100u);
}

TEST_F(AudioPipelineTest, AppendStatsBeforeOpenReadsZerosInsteadOfCrashing) {
    // stats() is a public engine call from construction on, but config_ /
    // bitrate_current_ are bound at open() time.  A callee that polls
    // stats() before its offer arrives used to fault (0xC0000005) on the
    // unbound config_ -- offset 0x1C0 into EngineConfig.
    AudioPipeline unbound{state_};

    std::vector<nimrtc::engine::AudioStreamStats> out;
    unbound.append_audio_stream_stats(out);

    ASSERT_EQ(out.size(), 1u);
    const auto& s = out[0];
    EXPECT_EQ(s.stream_id, "default");
    EXPECT_EQ(s.payload_type, 0u);
    EXPECT_TRUE(s.codec_name.empty());
    EXPECT_EQ(s.clock_rate_hz, 0u);
    EXPECT_EQ(s.channels, 0u);
    EXPECT_EQ(s.frame_duration_ms, 0u);
    EXPECT_EQ(s.encoder_bitrate_bps, 0u);
}

// ============================================================================
// 6. The teardown
// ============================================================================

TEST_F(AudioPipelineTest, ShutdownReleasesTheConcrete3aFallback) {
    pipe_.init_audio_modules();

    ASSERT_NE(pipe_.concrete_3a_handle().get(), nullptr)
        << "with no 3A plugin the concrete fallback is installed";

    pipe_.shutdown();

    EXPECT_EQ(pipe_.concrete_3a_handle().get(), nullptr)
        << "the concrete 3A fallback must be released with the session";
}

TEST_F(AudioPipelineTest, ShutdownClosesTheAudioPlugins) {
    config_.audio_decoder_name = "fake_decoder";
    config_.audio_receiver_name = "fake_rx";
    pipe_.init_audio_modules();

    ASSERT_NE(codec_.get(), nullptr);
    ASSERT_NE(audio_receiver_.get(), nullptr);

    pipe_.shutdown();

    EXPECT_EQ(codec_.get(), nullptr)
        << "the codec the plane opened must be closed and released";
    EXPECT_EQ(audio_receiver_.get(), nullptr)
        << "the receive pipeline the plane opened must be closed and released";
}

TEST_F(AudioPipelineTest, ShutdownIsIdempotent) {
    // The receive pipeline stays off: this test is about the teardown,
    // and an unregistered decoder would report at init() time.
    config_.audio_decoder_name = "";
    config_.audio_receiver_name = "";
    pipe_.init_audio_modules();
    ASSERT_TRUE(errors_.empty());

    pipe_.shutdown();
    // A second teardown must be harmless: the engine's `close()` and the
    // destructor may both run it.
    pipe_.shutdown();

    EXPECT_EQ(pipe_.concrete_3a_handle().get(), nullptr);
    EXPECT_TRUE(errors_.empty())
        << "a repeated teardown must not report anything";
}

TEST_F(AudioPipelineTest, AReinitAfterShutdownInstallsAFreshFallback) {
    // The point of releasing the fallback: the object must not outlive
    // the session that created it.
    //
    // The old code reset only the *engine's* second handle
    // (`Impl::audio3a_concrete`), so the collaborator kept its reference
    // and the object stayed alive across the teardown.
    pipe_.init_audio_modules();
    ASSERT_NE(pipe_.concrete_3a_handle().get(), nullptr);

    pipe_.shutdown();
    // The session is over: nothing of it may still be alive.
    EXPECT_EQ(pipe_.concrete_3a_handle().get(), nullptr)
        << "the fallback must not outlive the session that created it";

    // The next session has a fallback of its own.
    //
    // The identity of the two objects is deliberately **not** asserted
    // by address: the first one is released before the second one is
    // created, so the allocator is free to hand the very same address
    // to the second allocation.  Comparing addresses would then fail
    // (or pass) by accident of the allocator's mood.  What matters is
    // that the second session has a live fallback of its own.
    pipe_.init_audio_modules();
    EXPECT_NE(pipe_.concrete_3a_handle().get(), nullptr)
        << "the second session must have a fallback of its own";
}

}  // namespace
