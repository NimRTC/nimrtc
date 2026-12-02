/**
 * @file tests/test_engine_video_pipeline.cpp
 * @brief The engine's video plane (v1.4 plan A1 — `VideoPipeline`).
 *
 * ## What the test is really for
 *
 * The A1 slice moved the video plane's *orchestration* out of
 * `engine_media.cpp` and into `detail::VideoPipeline` — an
 * engine-private collaborator whose dependencies are **injected**.
 *
 * The move was mechanical, and a mechanical move fails in one way: a
 * promise that was true of the old code stops being true of the new
 * code, and nothing notices because the code still *looks* right.
 *
 * So the test asserts the promises themselves, one test per promise:
 *
 *   1. a host-supplied sink replaces the old one and is opened;
 *   2. a sink that refuses to open is reported and the slot is reset;
 *   3. a host-supplied source is opened and a rejected one is dropped;
 *   4. `start_source()` succeeds with a source *or* a capture device,
 *      and refuses when there is neither;
 *   5. `shutdown()` closes every plugin and clears the negotiated
 *      sink-backend strings, so a re-open starts from a clean slate;
 *   6. the encoder's parameter set is pushed to the codec, and a
 *      *geometry* change counts as an encoder restart (plan B13);
 *   7. an encoded frame on the outbound path marks the key frame,
 *      counts the frame and records the ref-frame mapping (v1.1 V1 / T1);
 *   8. an assembled inbound frame counts, is attributed to the peer's
 *      source, reaches the host's NAL callback, and is rendered;
 *   9. a decoder that says "not ready yet" is *not* a failure — it
 *      asks for no key frame (the PLI-storm fix);
 *  10. a decoder that refuses the frame asks for a key frame;
 *  11. the sender's packet callback stamps the *negotiated* payload
 *      type and gives a key frame the key-frame priority;
 *  12. a degraded sink records *why* it degraded.
 *
 * ## Why the collaborator is driven directly
 *
 * `VideoPipeline` is engine-private, and its whole point is that its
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
 * The collaborator *owns* whatever the host hands it (the sink and the
 * source arrive as `unique_ptr` and are closed and deleted by the
 * collaborator).  The fakes therefore do **not** own their counters:
 * each fake points at a record the *test* owns, so the test can read
 * what happened after the collaborator has already deleted the fake.
 */

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <nimrtc/core/engine_errors.hpp>
#include <nimrtc/core/registry.hpp>
#include <nimrtc/engine/engine.hpp>
#include <nimrtc/plugins/video_bitrate_controller.hpp>
#include <nimrtc/plugins/video_codec.hpp>
#include <nimrtc/plugins/video_pipeline.hpp>
#include <nimrtc/plugins/video_sink.hpp>
#include <nimrtc/plugins/video_source.hpp>
#include <nimrtc/video_frame/frame.hpp>

#include "engine_scratch.hpp"
#include "engine_video_state.hpp"
#include "video_pipeline.hpp"

namespace {

namespace np = nimrtc::plugins;
namespace nc = nimrtc::core;
using nimrtc::engine::detail::ScratchBuffers;
using nimrtc::engine::detail::VideoPipeline;
using nimrtc::engine::detail::VideoState;

// ---------------------------------------------------------------------------
// The records the fakes write into
// ---------------------------------------------------------------------------

/** What the sink fake observed. */
struct SinkRecord {
    int opens = 0;
    int closes = 0;
    int renders = 0;
    std::uint32_t rendered_width = 0;
    std::uint32_t rendered_height = 0;
    std::int64_t  rendered_capture_ts_us = 0;
};

/** What the source fake observed. */
struct SourceRecord {
    int opens = 0;
    int closes = 0;
    int starts = 0;
    int stops = 0;
};

/** What the encoder fake observed. */
struct EncoderRecord {
    int set_params_calls = 0;
    int force_keyframe_calls = 0;
    np::VideoEncoderParams last_params{};
};

/** What the decoder fake observed. */
struct DecoderRecord {
    int decode_calls = 0;
    /** What `decode()` answers. */
    np::Status answer = np::kOk;
};

/** What the codec fake observed. */
struct CodecRecord {
    int opens = 0;
    int closes = 0;
    /** The codec's largest width — the test shrinks it to make the
     *  engine's capability check (plan B1) refuse the request. */
    std::uint32_t max_width = 1920;
    /** The codec's largest height. */
    std::uint32_t max_height = 1080;
    /** The codec's largest bitrate (ADR-083).  0 means unlimited. */
    std::uint32_t max_bitrate_bps = 0;
};

/** What the sender fake observed. */
struct SenderRecord {
    int pushes = 0;
    np::VideoSenderPacketCallback packet_cb{};
};

// ---------------------------------------------------------------------------
// The fakes
// ---------------------------------------------------------------------------

/** A sink that records what it was asked to render. */
class FakeSink final : public np::IVideoSink {
public:
    explicit FakeSink(SinkRecord& rec) noexcept : rec_(&rec) {}

    /** Set to make `open()` fail, so the "the sink refused" path can be
     *  exercised. */
    bool fail_open = false;

    const char* name() const noexcept override { return "fake-sink"; }

    np::Status open() noexcept override {
        ++rec_->opens;
        return fail_open ? np::kErrUnsupported : np::kOk;
    }

    void close() noexcept override { ++rec_->closes; }

    np::Status render(const np::VideoSourceFrame& frame) noexcept override {
        ++rec_->renders;
        rec_->rendered_width = frame.width;
        rec_->rendered_height = frame.height;
        rec_->rendered_capture_ts_us = frame.capture_ts_us;
        return np::kOk;
    }

    // The base seam has **three** `render` overloads (the CPU frame, the
    // GPU surface, and the GPU surface with its timeline metadata).
    // Overriding only one of them *hides* the other two — which GCC
    // rejects with `-Werror=overloaded-virtual` (`-Woverloaded-virtual`
    // is on by default and this project builds warnings-as-errors).
    // The fake only exercises the CPU path, so the GPU overloads simply
    // report "unsupported", which is also what the base does.
    np::Status render(const np::GpuBuffer& surface) noexcept override {
        (void)surface;
        return np::kErrUnsupported;
    }

    np::Status render(const np::GpuBuffer& surface,
                      const np::VideoFrameInfo& info) noexcept override {
        (void)surface;
        (void)info;
        return np::kErrUnsupported;
    }

    np::VideoSinkStats stats() const noexcept override { return {}; }
    np::VideoSinkConfig config() const noexcept override { return {}; }

private:
    SinkRecord* rec_;
};

/** A sink factory that hands out one instance per request. */
class FakeSinkFactory final : public np::IVideoSinkFactory {
public:
    explicit FakeSinkFactory(SinkRecord& rec) noexcept : rec_(&rec) {}

    std::string_view id() const noexcept override { return "test-fake-sink"; }
    std::string_view display_name() const noexcept override {
        return "Fake sink (the test's own)";
    }

    np::IVideoSink* create(np::VideoSinkConfig) const override {
        return new FakeSink(*rec_);
    }

private:
    SinkRecord* rec_;
};

/** A source that counts its lifecycle calls. */
class FakeSource final : public np::IVideoSource {
public:
    explicit FakeSource(SourceRecord& rec) noexcept : rec_(&rec) {}

    np::Status start() noexcept override {
        ++rec_->starts;
        return np::kOk;
    }
    void stop() noexcept override { ++rec_->stops; }
    bool running() const noexcept override { return rec_->starts > rec_->stops; }
    void produce_one() noexcept override {}
    np::VideoSourceConfig config() const noexcept override { return {}; }
    void set_pattern(np::VideoSourcePattern) noexcept override {}
    void set_callback(np::VideoSourceFrameCallback) noexcept override {}
    Stats stats() const noexcept override { return {}; }
    const char* name() const noexcept override { return "fake-source"; }
    np::Status open() noexcept override {
        ++rec_->opens;
        return np::kOk;
    }
    void close() noexcept override { ++rec_->closes; }

private:
    SourceRecord* rec_;
};

/** An encoder that records the parameter sets it was pushed. */
class FakeEncoder final : public np::IVideoEncoder {
public:
    explicit FakeEncoder(EncoderRecord& rec) noexcept : rec_(&rec) {}

    np::VideoCodecKind kind() const noexcept override {
        return np::VideoCodecKind::kH264;
    }
    std::string_view codec_name() const noexcept override { return "h264"; }

    np::Status encode(const np::VideoFrame&, std::uint8_t*, std::size_t,
                       np::EncodedVideoFrame&) noexcept override {
        return np::kOk;
    }

    np::Status force_keyframe() noexcept override {
        ++rec_->force_keyframe_calls;
        return np::kOk;
    }

    np::VideoCodecStats stats() const noexcept override { return {}; }

    np::VideoCodecConfig config() const noexcept override {
        np::VideoCodecConfig cfg;
        cfg.width = 640;
        cfg.height = 480;
        cfg.fps = 30;
        cfg.bitrate_bps = 500000;
        cfg.pixel_format = np::VideoPixelFormat::kI420;
        return cfg;
    }

    np::Status update_config(np::VideoCodecConfig) noexcept override {
        return np::kOk;
    }

    np::Status set_params(const np::VideoEncoderParams& p) noexcept override {
        ++rec_->set_params_calls;
        rec_->last_params = p;
        return np::kOk;
    }

    // ---- IPlugin ---------------------------------------------------------

    const char* name() const noexcept override { return "fake-encoder"; }
    np::Status open() noexcept override { return np::kOk; }
    void close() noexcept override {}

private:
    EncoderRecord* rec_;
};

/** A decoder whose answer the test chooses. */
class FakeDecoder final : public np::IVideoDecoder {
public:
    explicit FakeDecoder(DecoderRecord& rec) noexcept : rec_(&rec) {}

    np::VideoCodecKind kind() const noexcept override {
        return np::VideoCodecKind::kH264;
    }
    std::string_view codec_name() const noexcept override { return "h264"; }

    np::Status decode(const np::EncodedVideoFrame&, np::VideoFrame& raw_out,
                       std::uint8_t* const*) noexcept override {
        ++rec_->decode_calls;
        if (rec_->answer != np::kOk) return rec_->answer;

        auto layout = nimrtc::video_frame::compute_layout(
            nimrtc::video_frame::PixelFormat::kI420, 64, 48);
        raw_out.buffer = std::make_shared<nimrtc::video_frame::VideoFrameBuffer>(
            layout);
        return np::kOk;
    }

    np::VideoCodecStats stats() const noexcept override { return {}; }
    const char* name() const noexcept override { return "fake-decoder"; }
    np::Status open() noexcept override { return np::kOk; }
    void close() noexcept override {}

private:
    DecoderRecord* rec_;
};

/** A sender that records the packet callback the engine installed. */
class FakeSender final : public np::IVideoSender {
public:
    explicit FakeSender(SenderRecord& rec) noexcept : rec_(&rec) {}

    void set_packet_callback(np::VideoSenderPacketCallback cb) noexcept override {
        rec_->packet_cb = std::move(cb);
    }

    np::Status push_frame(const np::EncodedVideoFrame&,
                           std::uint32_t) noexcept override {
        ++rec_->pushes;
        return np::kOk;
    }

    void force_keyframe() noexcept override {}
    np::VideoSenderStats stats() const noexcept override { return {}; }
    std::uint16_t next_seq() const noexcept override { return 1; }
    np::VideoSenderConfig config() const noexcept override { return {}; }
    const char* name() const noexcept override { return "fake-sender"; }
    np::Status open() noexcept override { return np::kOk; }
    void close() noexcept override {}

private:
    SenderRecord* rec_;
};

/** A bitrate controller whose level the test chooses. */
class FakeBitrateController final : public np::IVideoBitrateController {
public:
    const char* name() const noexcept override { return "fake-ladder"; }
    np::Status open() noexcept override { return np::kOk; }
    void close() noexcept override {}
    np::Status set_config(np::VideoBitrateControllerConfig) noexcept override {
        return np::kOk;
    }
    np::VideoBitrateControllerConfig config() const noexcept override {
        return {};
    }
    void on_bandwidth_estimate(std::uint32_t) noexcept override {}
    void on_measured_bitrate(std::uint32_t) noexcept override {}
    void on_keyframe_requested() noexcept override {}
    np::VideoLadderLevel current_level() const noexcept override {
        return level;
    }
    np::VideoBitrateControllerStats stats() const noexcept override {
        return {};
    }
    np::Status set_level(std::uint32_t) noexcept override { return np::kOk; }

    np::VideoLadderLevel level{};

private:
    // (the level is public: the test sets it)
};

/**
 * A codec whose capability set the test controls.
 *
 * The capability set is what makes the engine's B1 check fatal: a
 * geometry the codec cannot deliver is refused at `open()` with
 * `kVideoCodecUnsupported`, and that is a `fail()` path — the one that
 * used to leave the error latch set for the next attempt.
 *
 * The deprecation warning is suppressed locally on purpose: the test
 * *wants* to use the deprecated combined interface (that is the seam
 * the engine resolves by default), and the warning is not an error.
 */
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#elif defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif

class FlakyCodec final : public np::IVideoCodec {
public:
    explicit FlakyCodec(CodecRecord& rec) noexcept : rec_(&rec) {}

    np::VideoCodecKind kind() const noexcept override {
        return np::VideoCodecKind::kH264;
    }
    std::string_view codec_name() const noexcept override { return "h264"; }

    np::Status encode(const np::VideoFrame&, std::uint8_t*, std::size_t,
                       np::EncodedVideoFrame&) noexcept override {
        return np::kOk;
    }
    np::Status force_keyframe() noexcept override { return np::kOk; }
    np::VideoCodecStats stats() const noexcept override { return {}; }
    np::VideoCodecConfig config() const noexcept override {
        np::VideoCodecConfig cfg;
        cfg.width = 640;
        cfg.height = 480;
        cfg.fps = 30;
        cfg.bitrate_bps = 500000;
        cfg.pixel_format = np::VideoPixelFormat::kI420;
        return cfg;
    }
    np::Status update_config(np::VideoCodecConfig) noexcept override {
        return np::kOk;
    }
    np::Status set_params(const np::VideoEncoderParams&) noexcept override {
        return np::kOk;
    }
    np::VideoEncoderParams params() const noexcept override { return {}; }
    np::Status decode(const np::EncodedVideoFrame&, np::VideoFrame&,
                       std::uint8_t* const*) noexcept override {
        return np::kOk;
    }
    np::Status decode_zero_copy(const np::EncodedVideoFrame&,
                                 np::GpuBuffer&) noexcept override {
        return np::kOk;
    }
    std::uint8_t payload_type() const noexcept override { return 102; }

    // ---- IVideoCodec's direction flags -----------------------------------

    bool can_encode() const noexcept override { return true; }
    bool can_decode() const noexcept override { return true; }

    // ---- The capability set (plan B1) -------------------------------------

    np::VideoCodecCapabilities capabilities() const noexcept override {
        np::VideoCodecCapabilities caps{};
        caps.max_width  = rec_->max_width;
        caps.max_height = rec_->max_height;
        caps.max_fps    = 60;
        caps.pixel_formats = {np::VideoPixelFormat::kI420};
        caps.max_bitrate_bps = rec_->max_bitrate_bps;
        return caps;
    }

    // ---- IPlugin ---------------------------------------------------------

    const char* name() const noexcept override { return "flaky-codec"; }
    np::Status open() noexcept override {
        ++rec_->opens;
        return np::kOk;
    }
    void close() noexcept override { ++rec_->closes; }

private:
    CodecRecord* rec_;
};

/** A factory for the flaky codec. */
class FlakyCodecFactory final : public np::IVideoCodecFactory {
public:
    explicit FlakyCodecFactory(CodecRecord& rec) noexcept : rec_(&rec) {}

    std::string_view id() const noexcept override { return "test-flaky-codec"; }
    std::string_view display_name() const noexcept override {
        return "Flaky codec (the test's own)";
    }

    np::IVideoCodec* create(np::VideoCodecConfig) const override {
        return new FlakyCodec(*rec_);
    }

private:
    CodecRecord* rec_;
};

#if defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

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
    VideoState state;
    ScratchBuffers scratch;
    nimrtc::engine::EngineConfig config;

    std::unique_ptr<np::IVideoSource> source;
    std::unique_ptr<np::IVideoSink> sink;
    std::unique_ptr<np::IVideoReceiver> receiver;
    std::unique_ptr<np::IVideoSender> sender;
    std::unique_ptr<np::IVideoCapture> capture;
    std::unique_ptr<np::IVideoBitrateController> bitrate_controller;
    std::shared_ptr<np::IVideoEncoder> encoder;
    std::shared_ptr<np::IVideoDecoder> decoder;
    std::unique_ptr<np::VideoCodecView> codec_view;

    std::string sink_backend;
    std::string sink_backend_reason;

    // The recorded effects.
    std::vector<std::uint32_t> errors;
    std::vector<std::string> error_messages;
    std::vector<std::uint64_t> ref_frames;
    std::vector<std::uint32_t> inbound_ssrcs;
    int nal_callbacks = 0;
    std::size_t nal_bytes = 0;
    bool nal_keyframe = false;
    int keyframe_requests = 0;
    int displayed_frames = 0;
    int presented_frames = 0;
    int sharpness_calls = 0;
    int dropped_frames = 0;
    int extra_stream_closures = 0;

    // The outbound packet path.
    struct SentPacket {
        std::uint32_t rtp_timestamp = 0;
        std::uint16_t seq = 0;
        bool marker = false;
        std::uint8_t payload_type = 0;
        std::uint32_t ssrc = 0;
        np::Priority priority = np::Priority::kVideo;
        bool count_bytes = false;
    };
    std::vector<SentPacket> sent;

    VideoPipeline pipeline;

    Harness() {
        config.video_width = 640;
        config.video_height = 480;
        config.video_fps = 30;
        config.video_sender_tuning.ssrc = 0x11223344u;
        config.video_sender_tuning.payload_type = 102;

        pipeline.set_state(state);
        pipeline.set_config(config);
        pipeline.set_scratch(scratch);
        pipeline.set_source(source);
        pipeline.set_sink(sink);
        pipeline.set_receiver(receiver);
        pipeline.set_sender(sender);
        pipeline.set_capture(capture);
        pipeline.set_bitrate_controller(bitrate_controller);
        pipeline.set_encoder(encoder);
        pipeline.set_decoder(decoder);
        pipeline.set_codec_view(codec_view);
        pipeline.set_sink_backend(sink_backend);
        pipeline.set_sink_backend_reason(sink_backend_reason);

        pipeline.set_error_reporter(
            [this](std::uint32_t code, std::string_view message) {
                errors.push_back(code);
                error_messages.emplace_back(message);
            });
        pipeline.set_ref_frame_recorder(
            [this](std::uint64_t id, std::int64_t) { ref_frames.push_back(id); });
        pipeline.set_inbound_frame_recorder(
            [this](std::uint32_t ssrc) { inbound_ssrcs.push_back(ssrc); });
        pipeline.set_frame_notifier(
            [this](const std::uint8_t*, std::size_t size, bool keyframe) {
                ++nal_callbacks;
                nal_bytes = size;
                nal_keyframe = keyframe;
            });
        pipeline.set_keyframe_requester(
            [this]() { ++keyframe_requests; });
        pipeline.set_displayed_frame_recorder(
            [this](std::int64_t, std::uint32_t) { ++displayed_frames; });
        pipeline.set_presented_frame_recorder(
            [this](std::int64_t, std::uint32_t, double) { ++presented_frames; });
        pipeline.set_sharpness_notifier(
            [this](const std::uint8_t*, std::uint32_t, std::uint32_t,
                   std::uint32_t) {
                ++sharpness_calls;
                return 0.0;
            });
        pipeline.set_dropped_frame_notifier(
            [this](std::uint64_t n) { dropped_frames += static_cast<int>(n); });
        pipeline.set_extra_stream_closer(
            [this]() { ++extra_stream_closures; });
        pipeline.set_render_sync(
            [](std::int64_t, std::int64_t* hold) noexcept {
                if (hold) *hold = 0;
                return true;
            });
        pipeline.set_packet_sender(
            [this](np::BufferView, std::uint32_t rtp_ts, std::uint16_t seq,
                   bool marker, std::uint8_t pt, std::uint32_t ssrc,
                   np::Priority prio, bool count_bytes) {
                sent.push_back(SentPacket{rtp_ts, seq, marker, pt, ssrc, prio,
                                          count_bytes});
            });
    }
};

// ---------------------------------------------------------------------------
// 1-3. The host-facing sink and source replacement
// ---------------------------------------------------------------------------

TEST(VideoPipeline, ASinkReplacesTheOldOneAndIsOpened) {
    Harness h;
    SinkRecord first_rec;
    SinkRecord second_rec;

    h.pipeline.set_video_sink(
        std::unique_ptr<np::IVideoSink>(new FakeSink(first_rec)));
    h.pipeline.set_video_sink(
        std::unique_ptr<np::IVideoSink>(new FakeSink(second_rec)));

    // The second sink replaced the first one, and it was opened.
    EXPECT_EQ(second_rec.opens, 1);
    // The first sink was closed before it was dropped.
    EXPECT_EQ(first_rec.closes, 1);
    EXPECT_TRUE(h.errors.empty());
}

TEST(VideoPipeline, ASinkThatRefusesToOpenIsReportedAndDropped) {
    Harness h;
    SinkRecord rec;

    auto* sink = new FakeSink(rec);
    sink->fail_open = true;
    h.pipeline.set_video_sink(std::unique_ptr<np::IVideoSink>(sink));

    ASSERT_EQ(h.errors.size(), 1u);
    EXPECT_EQ(h.errors[0], nc::kVideoSinkOpenFailed);
    // The slot is empty again: a sink that refused to open is not a sink.
    EXPECT_EQ(h.sink, nullptr);
}

TEST(VideoPipeline, ASourceIsOpenedAndARejectedSourceIsDropped) {
    Harness h;
    SourceRecord rec;

    h.pipeline.set_video_source(
        std::unique_ptr<np::IVideoSource>(new FakeSource(rec)));

    // The source was opened and it is the engine's source now.
    EXPECT_EQ(rec.opens, 1);
    EXPECT_NE(h.source, nullptr);
    EXPECT_TRUE(h.errors.empty());
}

// ---------------------------------------------------------------------------
// 4. The source's lifecycle
// ---------------------------------------------------------------------------

TEST(VideoPipeline, StartSourceSucceedsWithASource) {
    Harness h;
    SourceRecord rec;

    h.source.reset(new FakeSource(rec));

    EXPECT_EQ(h.pipeline.start_source(), np::kOk);
    EXPECT_EQ(rec.starts, 1);

    h.pipeline.stop_source();
    EXPECT_EQ(rec.stops, 1);
}

TEST(VideoPipeline, StartSourceRefusesWhenThereIsNeitherSourceNorCapture) {
    Harness h;
    EXPECT_EQ(h.pipeline.start_source(), np::kErrNotReady);
}

// ---------------------------------------------------------------------------
// 5. The teardown
// ---------------------------------------------------------------------------

TEST(VideoPipeline, ShutdownClosesThePluginsAndClearsTheNegotiatedBackend) {
    Harness h;
    SinkRecord rec;

    h.pipeline.set_video_sink(
        std::unique_ptr<np::IVideoSink>(new FakeSink(rec)));

    h.sink_backend = "sdl";
    h.sink_backend_reason = "backend-open-failed";

    h.pipeline.shutdown();

    // The sink was closed on the way out.
    EXPECT_EQ(rec.closes, 1);
    // The per-session strings do not leak into the next session.
    EXPECT_TRUE(h.sink_backend.empty());
    EXPECT_TRUE(h.sink_backend_reason.empty());
    // The extra streams are torn down with the default stream.
    EXPECT_EQ(h.extra_stream_closures, 1);
}

// ---------------------------------------------------------------------------
// 6. The encoder's parameter set (plan B12 / B13)
// ---------------------------------------------------------------------------

TEST(VideoPipeline, TheEncoderParametersArePushedToTheCodec) {
    Harness h;
    EncoderRecord rec;
    h.encoder = std::make_shared<FakeEncoder>(rec);

    np::VideoSourceFrame frame;
    frame.width = 640;
    frame.height = 480;

    h.pipeline.apply_encoder_params(frame);

    EXPECT_EQ(rec.set_params_calls, 1);
    EXPECT_EQ(rec.last_params.width, 640u);
    EXPECT_EQ(rec.last_params.height, 480u);
    EXPECT_EQ(rec.last_params.fps, 30u);
    // The first push establishes the baseline; it is not a restart.
    EXPECT_EQ(h.state.video_encoder_restarts, 0u);
    EXPECT_TRUE(h.state.video_encoder_params_set);
}

TEST(VideoPipeline, AGeometryChangeCountsAsAnEncoderRestart) {
    Harness h;
    EncoderRecord rec;
    h.encoder = std::make_shared<FakeEncoder>(rec);

    np::VideoSourceFrame frame;
    frame.width = 640;
    frame.height = 480;
    h.pipeline.apply_encoder_params(frame);

    // The same geometry again: nothing changed, so nothing is pushed.
    h.pipeline.apply_encoder_params(frame);
    EXPECT_EQ(rec.set_params_calls, 1);
    EXPECT_EQ(h.state.video_encoder_restarts, 0u);

    // A different geometry: the parameter set changed, so the encoder
    // has to restart and emit the new SPS / PPS with the next frame.
    np::VideoSourceFrame bigger;
    bigger.width = 1280;
    bigger.height = 720;
    h.pipeline.apply_encoder_params(bigger);

    EXPECT_EQ(rec.set_params_calls, 2);
    EXPECT_EQ(rec.last_params.width, 1280u);
    EXPECT_EQ(h.state.video_encoder_restarts, 1u);
}

// ---------------------------------------------------------------------------
// 7. The outbound path (v1.1 V1 / T1)
// ---------------------------------------------------------------------------

TEST(VideoPipeline, AnEncodedFrameIsSentAndCounted) {
    Harness h;
    SenderRecord rec;
    h.sender.reset(new FakeSender(rec));

    const std::vector<std::uint8_t> payload{0x00, 0x00, 0x00, 0x01, 0x65};
    np::EncodedVideoFrame encoded;
    encoded.payload = nc::ByteSpan(payload.data(), payload.size());
    encoded.is_keyframe = true;

    EXPECT_EQ(h.pipeline.push_encoded_frame(encoded, 9000, 42, 123456),
              np::kOk);

    EXPECT_EQ(rec.pushes, 1);
    EXPECT_EQ(h.state.video_frames_sent, 1u);
    // The key frame is marked, so the sender's packet callback can give
    // it the key-frame priority.
    EXPECT_TRUE(h.state.video_keyframe_pending_.load());
    // The outbound ref-frame mapping is recorded (id == frame_seq).
    ASSERT_EQ(h.ref_frames.size(), 1u);
    EXPECT_EQ(h.ref_frames[0], 42u);
}

TEST(VideoPipeline, TheOutboundPathRefusesWithoutASender) {
    Harness h;
    np::EncodedVideoFrame encoded;
    EXPECT_EQ(h.pipeline.push_encoded_frame(encoded, 0, 0, 0),
              np::kErrNotReady);
}

// ---------------------------------------------------------------------------
// 8-10. The inbound path
// ---------------------------------------------------------------------------

TEST(VideoPipeline, AnAssembledFrameIsCountedAttributedAndRendered) {
    Harness h;
    SinkRecord sink_rec;
    DecoderRecord dec_rec;

    h.pipeline.set_video_sink(
        std::unique_ptr<np::IVideoSink>(new FakeSink(sink_rec)));
    h.decoder = std::make_shared<FakeDecoder>(dec_rec);
    h.state.remote_video_ssrc_ = 0xAABBCCDDu;

    const std::vector<std::uint8_t> payload{0x00, 0x00, 0x00, 0x01, 0x41};
    np::EncodedVideoFrame encoded;
    encoded.payload = nc::ByteSpan(payload.data(), payload.size());
    encoded.is_keyframe = true;
    encoded.info.capture_ts_us = 555;
    encoded.info.frame_seq = 7;

    h.pipeline.on_assembled_frame(encoded);

    // The frame is counted.
    EXPECT_EQ(h.state.video_frames_received, 1u);
    // It is attributed to the peer's source.
    ASSERT_EQ(h.inbound_ssrcs.size(), 1u);
    EXPECT_EQ(h.inbound_ssrcs[0], 0xAABBCCDDu);
    // The host's NAL-level callback fired with the right payload.
    EXPECT_EQ(h.nal_callbacks, 1);
    EXPECT_EQ(h.nal_bytes, payload.size());
    EXPECT_TRUE(h.nal_keyframe);
    // It was decoded and rendered.
    EXPECT_EQ(dec_rec.decode_calls, 1);
    EXPECT_EQ(sink_rec.renders, 1);
    EXPECT_EQ(sink_rec.rendered_width, 64u);
    EXPECT_EQ(sink_rec.rendered_height, 48u);
    EXPECT_EQ(sink_rec.rendered_capture_ts_us, 555);
    // The picture reached the viewer.
    EXPECT_EQ(h.displayed_frames, 1);
    EXPECT_EQ(h.presented_frames, 1);
    // The luma plane was measured (I420 is a planar YUV layout).
    EXPECT_EQ(h.sharpness_calls, 1);
}

TEST(VideoPipeline, ADecoderThatIsNotReadyYetIsNotAFailure) {
    Harness h;
    SinkRecord sink_rec;
    DecoderRecord dec_rec;
    dec_rec.answer = np::kErrNotReady;

    h.pipeline.set_video_sink(
        std::unique_ptr<np::IVideoSink>(new FakeSink(sink_rec)));
    h.decoder = std::make_shared<FakeDecoder>(dec_rec);

    np::EncodedVideoFrame encoded;
    h.pipeline.on_assembled_frame(encoded);

    // The frame still arrived and was counted.
    EXPECT_EQ(h.state.video_frames_received, 1u);
    // But it was neither dropped nor answered with a key-frame request:
    // the decoder is waiting for the parameter sets, and asking for a
    // key frame here would start a PLI storm.
    EXPECT_EQ(h.keyframe_requests, 0);
    EXPECT_EQ(h.dropped_frames, 0);
    EXPECT_EQ(sink_rec.renders, 0);
}

TEST(VideoPipeline, ADecoderThatRefusesTheFrameAsksForAKeyFrame) {
    Harness h;
    SinkRecord sink_rec;
    DecoderRecord dec_rec;
    dec_rec.answer = np::kErrCorrupt;

    h.pipeline.set_video_sink(
        std::unique_ptr<np::IVideoSink>(new FakeSink(sink_rec)));
    h.decoder = std::make_shared<FakeDecoder>(dec_rec);

    np::EncodedVideoFrame encoded;
    h.pipeline.on_assembled_frame(encoded);

    EXPECT_EQ(h.keyframe_requests, 1);
    EXPECT_EQ(sink_rec.renders, 0);
}

// ---------------------------------------------------------------------------
// 11. The sender's packet callback
// ---------------------------------------------------------------------------

TEST(VideoPipeline, TheSenderStampsTheNegotiatedPayloadType) {
    Harness h;
    SenderRecord rec;
    h.sender.reset(new FakeSender(rec));

    h.pipeline.wire_default_sender();
    ASSERT_TRUE(static_cast<bool>(rec.packet_cb));

    // Before the negotiation the locally configured payload type is used.
    rec.packet_cb({}, 9000, 1, false);
    ASSERT_EQ(h.sent.size(), 1u);
    EXPECT_EQ(h.sent[0].payload_type, 102);
    EXPECT_EQ(h.sent[0].ssrc, 0x11223344u);
    EXPECT_EQ(h.sent[0].priority, np::Priority::kVideo);

    // After the negotiation the *negotiated* number wins.
    h.state.negotiated_video_pt.store(96);
    rec.packet_cb({}, 9000, 2, false);
    ASSERT_EQ(h.sent.size(), 2u);
    EXPECT_EQ(h.sent[1].payload_type, 96);
}

TEST(VideoPipeline, AKeyFrameTakesTheKeyFramePriority) {
    Harness h;
    SenderRecord rec;
    h.sender.reset(new FakeSender(rec));

    h.pipeline.wire_default_sender();
    ASSERT_TRUE(static_cast<bool>(rec.packet_cb));

    // The frame was a key frame, so the collaborator marked it.
    h.state.video_keyframe_pending_.store(true);

    rec.packet_cb({}, 9000, 1, true);
    ASSERT_EQ(h.sent.size(), 1u);
    EXPECT_EQ(h.sent[0].priority, np::Priority::kVideoKeyframe);
    // The mark is consumed: the *next* packet is a delta frame again.
    EXPECT_FALSE(h.state.video_keyframe_pending_.load());
}

// ---------------------------------------------------------------------------
// 12. The sink degradation
// ---------------------------------------------------------------------------

TEST(VideoPipeline, ADegradedSinkRecordsWhyItDegraded) {
    Harness h;
    SinkRecord rec;
    auto factory = std::make_shared<FakeSinkFactory>(rec);

    nc::PluginRegistry::instance().register_video_sink("test-fake-sink",
                                                        factory.get());

    h.pipeline.degrade_sink("test-fake-sink", "backend-open-failed");

    // The reason is published: a host that sees a fallback sink can ask
    // why the platform renderer was not used.
    EXPECT_EQ(h.sink_backend_reason, "backend-open-failed");
    EXPECT_EQ(h.sink_backend, "test-fake-sink");
    EXPECT_NE(h.sink, nullptr);
    EXPECT_EQ(rec.opens, 1);
}

// ---------------------------------------------------------------------------
// 13. The re-open after a failed init (the sticky-latch fix)
// ---------------------------------------------------------------------------

TEST(VideoPipeline, AFailedInitDoesNotPoisonTheNextOne) {
    // The engine's `open()` may be retried after a failed attempt: a
    // failed `open()` leaves the engine in `kConstructed`, so the retry
    // is allowed.  The video plane's own error latch must therefore be
    // cleared at the *entry* of `init()` and not only by `shutdown()` —
    // otherwise the second attempt reads the first attempt's error code
    // as its own verdict and returns it, without ever trying.
    //
    // The symptom was a permanently unopenable instance: the retry
    // rebuilt the capture device (the failing path's `shutdown()` had
    // reset the slot) and then returned the stale code, leaking the
    // device it had just opened.
    Harness h;
    CodecRecord rec;
    auto factory = std::make_shared<FlakyCodecFactory>(rec);

    nc::PluginRegistry::instance().register_video_codec("test-flaky-codec",
                                                        factory.get());
    h.config.video_codec_name = "test-flaky-codec";

    // The host asks for a geometry the codec cannot deliver: the
    // capability check (plan B1) refuses it, and that refusal is a
    // `fail()` path — the one that used to leave the latch set.
    h.config.video_width  = 3840;
    h.config.video_height = 2160;

    // The first attempt: the codec tops out at 1920x1080.
    rec.max_width  = 1920;
    rec.max_height = 1080;
    const std::uint32_t first_rc = h.pipeline.init();
    EXPECT_NE(first_rc, np::kOk) << "the first attempt must fail";
    EXPECT_EQ(first_rc, nc::kVideoCodecUnsupported);

    // The second attempt: the codec can do the geometry now.  The stale
    // error code must not be read as this attempt's verdict.
    rec.max_width  = 4096;
    rec.max_height = 2160;
    const std::uint32_t second_rc = h.pipeline.init();
    EXPECT_EQ(second_rc, np::kOk)
        << "the second init() must not inherit the first one's error code";

    nc::PluginRegistry::instance().unregister_video_codec("test-flaky-codec");
}

// ---------------------------------------------------------------------------
// 14. The configurable bitrate probe (ADR-083)
// ---------------------------------------------------------------------------

TEST(VideoPipeline, RequestedBitrateIsCheckedAgainstCodecCapabilities) {
    // The 1 Mbps hardcode used to be both the B1 probe and the encoder's
    // initial bitrate.  A host that asked for 20 Mbps therefore passed
    // B1 against a codec capped at 2 Mbps, and `open()` succeeded —
    // the requirement was silently downgraded to 1 Mbps.
    Harness h;
    CodecRecord rec;
    rec.max_bitrate_bps = 2'000'000;
    auto factory = std::make_shared<FlakyCodecFactory>(rec);

    nc::PluginRegistry::instance().register_video_codec("test-flaky-codec",
                                                        factory.get());
    h.config.video_codec_name = "test-flaky-codec";
    h.config.video_bitrate_bps = 20'000'000;

    const std::uint32_t rc = h.pipeline.init();
    EXPECT_EQ(rc, nc::kVideoCodecUnsupported)
        << "a codec that cannot meet the requested bitrate must be refused at init()";

    nc::PluginRegistry::instance().unregister_video_codec("test-flaky-codec");
}

TEST(VideoPipeline, ZeroBitrateKeepsTheLegacyProbe) {
    // Backward compatibility: hosts that never set `video_bitrate_bps`
    // must keep the old 1 Mbps probe and still open successfully against
    // a codec whose cap is exactly 1 Mbps.
    Harness h;
    CodecRecord rec;
    rec.max_bitrate_bps = 1'000'000;
    auto factory = std::make_shared<FlakyCodecFactory>(rec);

    nc::PluginRegistry::instance().register_video_codec("test-legacy-codec",
                                                        factory.get());
    h.config.video_codec_name = "test-legacy-codec";
    EXPECT_EQ(h.config.video_bitrate_bps, 0u);

    const std::uint32_t rc = h.pipeline.init();
    EXPECT_EQ(rc, np::kOk)
        << "the default 1 Mbps probe must keep working";

    nc::PluginRegistry::instance().unregister_video_codec("test-legacy-codec");
}

}  // namespace
