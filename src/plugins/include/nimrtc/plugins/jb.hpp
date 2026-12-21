/**
 * @file nimrtc/plugins/jb.hpp
 * @brief IJB — pluggable jitter buffer interface.
 *
 * Replace this to implement adaptive jitter buffers, fixed-size buffers,
 * or proprietary schemes that exploit ref_frame alignment (NimRTC §8.4).
 *
 * ## Implementing a custom JB plugin
 *
 * 1. Implement `IJB` for your buffer strategy.
 * 2. Register: `PluginRegistry::instance().register_jb("my_jb", factory);`
 * 3. Set `NimRTCEngine::Config::jb_name = "my_jb"`.
 *
 * @note P0 scaffold — interface stable, binary layout TBD P1.
 */

// base.hpp must be before include guard — see transport.hpp for rationale.
#include <nimrtc/core/api_version.hpp>
#include "nimrtc/plugins/base.hpp"
#include "nimrtc/plugins/rtp.hpp"   // RtpPacket, MediaSample

#ifndef NIMRTC_PLUGINS_JB_HPP
#define NIMRTC_PLUGINS_JB_HPP

// Stability classification: NIMRTC_API_STABLE (visual marker;
// see ADR-015 / docs/plan/v0.13-plan.md). Per-symbol sweep is
// a v0.13.x follow-up.

#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>
#include <vector>

namespace nimrtc::plugins {

// ---------------------------------------------------------------------------
// Config
// ---------------------------------------------------------------------------

struct NIMRTC_API_STABLE JBConfig {
    std::string_view name;
    uint32_t ssrc = 0;
    /** RTP clock rate of the stream this buffer carries.
    *
    *  0 = "unspecified": the caller that knows the stream clock must set
    *  it (spec B-3 / F-6).  A jitter buffer that silently assumed 90 kHz
    *  would compute the interarrival jitter of a 48 kHz audio stream in the
    *  wrong unit and derive a playout delay that is off by the ratio between
    *  the two rates.
    */
    uint32_t clock_rate_hz = 0;
    int initial_depth_ms = 40;
    int max_depth_ms = 200;
    int min_depth_ms = 10;
    int target_delay_ms = 0;

    /** Whether the buffer's target delay may follow the network's jitter.

     *  true (default) keeps the RFC 3550 §6.4.1 estimator driving the
     *  playout delay; false pins the target to `initial_depth_ms`, which is
     *  what a host wants when it schedules playout itself.  A negative
     *  `max_depth_ms` is *not* implied by false: the window still applies
     *  to whatever delay is in force. */
    bool adaptive = true;

    /**
     * @brief The hard cap on the packets the buffer holds.
     *
     *  The bound is what makes the buffer's memory **bounded** (video
     *  plan R4 / v1.3 plan Q2): a peer that sends faster than the
     *  receiver drains must not be able to grow the buffer without
     *  limit.  The buffer drops the *oldest* frame when the cap is
     *  exceeded and counts the dropped packets.
     *
     *  0 means "use the implementation's default".  A negative value
     *  means "unbounded" — which is the historical behaviour, and is
     *  **not** recommended: it is the state that video plan R4 was
     *  written about. */
    int max_packets = 0;
};

// ---------------------------------------------------------------------------
// Events
// ---------------------------------------------------------------------------

using NIMRTC_API_STABLE FrameReadyCallback = std::function<void(MediaSample)>;
using NIMRTC_API_STABLE FrameDropCallback = std::function<void(uint16_t seq, TimestampUs delay_ms)>;

// ---------------------------------------------------------------------------
// IJB
// ---------------------------------------------------------------------------

class NIMRTC_API_STABLE IJB : public IPlugin {
public:
    virtual void set_callbacks(FrameReadyCallback on_frame_ready,
                               FrameDropCallback  on_frame_drop) noexcept = 0;

    /** Configure the buffer for the stream it is going to carry.
    *
    *  Must be callable after create() and before the first push().  The
    *  audio receive pipeline uses it to set the *stream* clock rate (48000
    *  for Opus) -- a jitter buffer that assumes 90 kHz would mis-measure
    *  the jitter of an audio stream (spec B-3 / F-6).
    */
    virtual Status configure(const JBConfig& cfg) noexcept = 0;

    virtual Status
    push(const RtpPacket& pkt, TimestampUs recv_time_us) noexcept = 0;

    virtual std::optional<MediaSample>
    pop(TimestampUs now_us, TimestampUs* play_time_us = nullptr) noexcept = 0;

    virtual void flush() noexcept = 0;

    virtual void
    apply_feedback(const std::vector<RtcpPacket>& rtcp) noexcept = 0;

    struct Stats {
        int     buffer_level_ms = 0;
        int     target_level_ms = 0;
        uint64_t frames_out = 0;
        uint64_t frames_dropped = 0;
        uint64_t packets_received = 0;
        double   jitter_ms = 0.0;

        /**
         * @brief The packets the buffer dropped to stay inside its memory
         *        bound (video plan R4 / v1.3 plan Q2).
         *
         *  The jitter buffer's bound is what keeps the receiver's memory
         *  bounded when a peer sends faster than the receiver drains, or
         *  sends frames that never become playable.  A non-zero value is
         *  the *report* of that bound firing — it says "the receiver
         *  could not keep up", not "something failed".
         *
         *  It is the concrete buffer's own counter, republished
         *  unchanged: the adapter does not re-count it, so there is no
         *  second copy of the bookkeeping that could drift from what the
         *  buffer really did. */
        uint64_t packets_dropped = 0;
    };
    virtual Stats stats() const noexcept = 0;

    virtual int estimated_delay_ms(TimestampUs now_us) const noexcept = 0;
};

// ---------------------------------------------------------------------------
// Factory
// ---------------------------------------------------------------------------

class NIMRTC_API_STABLE IJBFactory {
public:
    virtual ~IJBFactory() = default;
    virtual std::string_view id()          const noexcept = 0;
    virtual std::string_view display_name()const noexcept = 0;
    virtual IJB* create()                  const = 0;
};

template<class T>
class NIMRTC_API_STABLE SimpleJBFactory : public IJBFactory {
    std::string_view id_;
    std::string_view name_;
public:
    explicit SimpleJBFactory(std::string_view id, std::string_view name) noexcept
        : id_(id), name_(name) {}
    virtual std::string_view id()          const noexcept override { return id_; }
    virtual std::string_view display_name()const noexcept override { return name_; }
    virtual IJB* create()                  const override { return new T(); }
};

} // namespace nimrtc::plugins
#endif // NIMRTC_PLUGINS_JB_HPP
