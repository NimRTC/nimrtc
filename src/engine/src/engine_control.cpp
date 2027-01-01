/**
 * @file src/engine/src/engine_control.cpp
 * @brief The remote-desktop control channel's engine-side plumbing.
 *
 * Plan **G1** (the control channel over the DTLS app-data seam), plan
 * **G2** (the control path on its own transport) and plan **G6** (the
 * dead-man / heartbeat).
 *
 * The *framing* lives in the `rd_input` module and is reached through
 * the `plugins::IControlChannel` seam — the engine never includes a
 * concrete module's header (Layout Invariant 4 / ADR-025).  This file
 * is the engine's half of the wiring:
 *
 *   - it resolves the channel through the registry's control-channel
 *     slot (`EngineConfig::control_channel_name`);
 *   - it installs the **outbound sink** that puts the framed bytes on
 *     the wire (the DTLS app-data seam, or the control stack's raw-UDP
 *     path — plan G2);
 *   - it feeds the inbound bytes (from either transport) into the
 *     channel and drains the whole messages to the host on the engine's
 *     thread.
 *
 * @see engine_control_seam.hpp — the seam-backed channel.
 * @see engine_control_inbox.hpp — the lock + the pending queue.
 * @see docs/plan/remote-desktop-plan.md §Track G for the plan rows.
 */

#include "nimrtc/engine/engine.hpp"

#include "engine_control_inbox.hpp"
#include "engine_control_seam.hpp"
#include "engine_datachannel_state.hpp"
#include "engine_impl.hpp"

#include <mutex>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include <nimrtc/core/log.hpp>
#include <nimrtc/dtls/dtls_session_iface.hpp>
#include <nimrtc/plugins/base.hpp>
#include <nimrtc/transport/transport_stack.hpp>

namespace nimrtc::engine {

// ---------------------------------------------------------------------------
// The public surface
// ---------------------------------------------------------------------------

plugins::Status NimRTCEngine::send_control_message(
        std::span<const std::uint8_t> payload) noexcept {
    if (!is_open()) return plugins::kErrNotReady;
    if (payload.empty()) return plugins::kErrInvalidParam;

    {
        std::lock_guard<std::mutex> lock(impl_->control_inbox.channel_mutex);
        const plugins::Status rc = impl_->control_seam.send(payload);
        if (rc != plugins::kOk) {
            // The seam refuses a message for one of three reasons: the
            // control plane is disabled, the message is too long, or
            // the queue is full.  They mean different things to the
            // caller, so they get different status codes.
            if (rc == plugins::kErrNotReady) return plugins::kErrNotReady;
            if (rc == plugins::kErrInvalidParam) return plugins::kErrInvalidParam;
            return plugins::kErrBufferTooSmall;
        }
    }

    // Put it on the wire now rather than waiting for the next tick: a
    // control message is latency-critical and the host asked for it
    // *now*.
    flush_control_channel();
    return plugins::kOk;
}

void NimRTCEngine::set_on_control_message(
        std::function<void(std::span<const std::uint8_t>)> cb) noexcept {
    on_control_message_ = std::move(cb);
}

NimRTCEngine::ControlChannelStats
NimRTCEngine::control_channel_stats() const noexcept {
    const auto& s = impl_->control_seam.stats();
    ControlChannelStats out;
    out.messages_sent       = s.messages_sent;
    out.messages_received   = s.messages_received;
    out.bytes_sent          = s.bytes_sent;
    out.bytes_received      = s.bytes_received;
    out.messages_dropped    = s.messages_dropped;
    // The queue's own refusals live in the inbox, not in the seam: the
    // seam only owns the *outbound* queue.
    out.inbound_dropped     =
        impl_->control_inbox.inbound_dropped.load(std::memory_order_relaxed);
    out.oversized_received  = s.oversized_received;
    out.malformed_received  = s.malformed_received;
    out.heartbeats_received = s.heartbeats_received;
    out.heartbeats_sent     = s.heartbeats_sent;
    return out;
}

std::optional<std::int64_t>
NimRTCEngine::last_control_heartbeat_us() const noexcept {
    return impl_->control_seam.last_heartbeat_us();
}

plugins::Status NimRTCEngine::send_control_heartbeat() noexcept {
    if (!is_open()) return plugins::kErrNotReady;

    {
        std::lock_guard<std::mutex> lock(impl_->control_inbox.channel_mutex);
        const plugins::Status rc = impl_->control_seam.send_heartbeat();
        if (rc != plugins::kOk) {
            return rc == plugins::kErrBufferTooSmall
                       ? plugins::kErrBufferTooSmall
                       : rc;
        }
    }

    flush_control_channel();
    return plugins::kOk;
}

// ---------------------------------------------------------------------------
// G5 — the input <-> frame binding, engine half
// ---------------------------------------------------------------------------

std::optional<std::uint64_t>
NimRTCEngine::last_displayed_ref_frame_id() const noexcept {
    if (!is_open()) return std::nullopt;

    // The last *displayed* frame is what the operator was looking at
    // (plan E9), so its `ref_frame` id is the id an outgoing input
    // event has to carry (plan G5).  The record is only written when
    // the frame reached the sink, which is exactly the semantics the
    // binding needs: "the frame the operator saw", not "the frame the
    // operator sent".
    const auto& rec = impl_->render.last_displayed;
    if (!rec.has_value()) return std::nullopt;
    if (!rec->has_ref_frame) return std::nullopt;
    return rec->ref_frame_id;
}

// ---------------------------------------------------------------------------
// p3-cmd-frame-api -- the engine-side command binding
// ---------------------------------------------------------------------------
//
// The host used to hold a `rd_input::RefFrameBinder` to answer "which frame
// does this command name".  The resolution moves here; the *encoding* of the
// id into the event stays with the host, because the event format belongs to
// the `rd_input` module and the engine may not include it (Layout
// Invariant 4 / ADR-025).

CommandFrameBinding NimRTCEngine::current_command_frame() const noexcept {
    CommandFrameBinding out;

    // The same "what the operator saw" id `last_displayed_ref_frame_id()`
    // reports -- one definition, so the manual binder path and this one
    // cannot disagree.
    const auto id = last_displayed_ref_frame_id();
    if (!id.has_value()) return out;

    out.ref_frame_id  = *id;
    out.has_ref_frame = true;
    if (const auto ts = ref_frame_to_capture_ts(*id); ts.has_value()) {
        out.capture_ts_us = *ts;
    }
    if (const auto age = data_message_frame_age_us(*id); age.has_value()) {
        out.age_us = *age;
    }
    return out;
}

plugins::Status NimRTCEngine::send_control_command(
        std::span<const std::uint8_t> payload) noexcept {
    // The binding is resolved *before* the send: it describes the frame the
    // operator was looking at when they acted, and the display may well
    // have moved on by the time the bytes are out.
    const CommandFrameBinding binding = current_command_frame();
    const std::int64_t sent_ts_us = detail::steady_now_us();

    const plugins::Status rc = send_control_message(payload);
    if (rc != plugins::kOk) return rc;

    // Only an accepted command is measured: a refused one never reached the
    // peer, so it cannot be reflected by a frame.
    if (impl_ != nullptr) {
        const std::optional<std::uint64_t> id =
            binding.has_ref_frame
                ? std::optional<std::uint64_t>{binding.ref_frame_id}
                : std::nullopt;
        impl_->render.command_latency.note_command(sent_ts_us, id);
    }
    return rc;
}

// ---------------------------------------------------------------------------
// The transport selection
// ---------------------------------------------------------------------------

plugins::ControlChannelTransport
NimRTCEngine::control_channel_transport() const noexcept {
    // The *resolved* transport, not the requested one: `kAuto` was
    // resolved once, when the channel was created, and the answer is
    // fixed from then on.
    if (!impl_->control_seam.active()) return config_.control_channel_transport;
    return impl_->control_seam.transport();
}

NimRTCEngine::ControlTransport
NimRTCEngine::control_transport() const noexcept {
    // The host's choice wins.  A session that asked for the DTLS
    // app-data seam (plan G1) must not silently end up on the
    // raw-UDP path (plan G2) just because the transport strategy also
    // built a control stack — the two paths differ in their latency
    // and their security properties (the raw-UDP path is not DTLS
    // encrypted), so the choice must be the host's.
    switch (config_.control_channel_transport) {
        case plugins::ControlChannelTransport::kRawUdp:
            if (impl_->session.control_stack &&
                impl_->session.control_stack->has_control_path()) {
                return ControlTransport::kRawControl;
            }
            return ControlTransport::kNone;

        case plugins::ControlChannelTransport::kDtlsAppData:
            if (dtls_can_carry_app_data()) return ControlTransport::kDtlsAppData;
            return ControlTransport::kNone;

        case plugins::ControlChannelTransport::kDataChannel:
            // The DataChannel transport (the plan's G3): the control
            // plane rides a NimRTC data channel, so it inherits the data
            // plane's reliability policy (per-message TTL included).
            // It needs a resolved data-channel backend; without one the
            // channel cannot be built and the host is told so at
            // resolve time rather than losing messages later.
            if (!resolved_dc_factory_id_.empty()) {
                return ControlTransport::kDataChannel;
            }
            return ControlTransport::kNone;

        case plugins::ControlChannelTransport::kAuto:
            // `kAuto` prefers the raw-UDP control path when the
            // session has one (that is the path with its own
            // congestion-control domain), and falls back to the DTLS
            // app-data seam otherwise.
            if (impl_->session.control_stack &&
                impl_->session.control_stack->has_control_path()) {
                return ControlTransport::kRawControl;
            }
            if (dtls_can_carry_app_data()) return ControlTransport::kDtlsAppData;
            return ControlTransport::kNone;
    }

    return ControlTransport::kNone;
}

bool NimRTCEngine::dtls_can_carry_app_data() const noexcept {
    // The DTLS app-data seam (plan G1) needs a backend that can
    // actually carry ApplicationData (ct=23) records.
    //
    // The check used to be "is there a DTLS session at all" — which is
    // true for *every* backend, including the ones that inherit the
    // seam's default `send_app_data()` (it returns kErrNotReady and
    // does nothing else).  So a session on such a backend was told
    // it had the app-data transport, the control channel resolved, the
    // host's messages were framed and handed to the sink — and the
    // sink dropped every one of them.
    //
    // The failure was silent because the capability was never asked
    // for.  `supports_app_data()` is that question, and the default is
    // "no": a backend that has not overridden it has not overridden
    // `send_app_data()` either, so the two agree by construction.
    auto d = impl_->dtls.lock();
    return d && d->supports_app_data();
}

// ---------------------------------------------------------------------------
// The resolve step — the registry seam
// ---------------------------------------------------------------------------

uint32_t NimRTCEngine::resolve_control_channel() noexcept {
    // An empty id means "no control plane": the engine does not resolve
    // anything and the control API reports kErrNotReady.  This is the
    // default, so a session that does not want a control plane does not
    // pay for one.
    if (config_.control_channel_name.empty()) return 0;

    // The transport the host asked for.  `kAuto` resolves to the raw
    // control path when the session has one, and to the DTLS app-data
    // seam otherwise — the choice is made **once**, here, and never
    // changes afterwards.
    plugins::ControlChannelTransport transport = config_.control_channel_transport;
    if (transport == plugins::ControlChannelTransport::kAuto) {
        transport = (control_transport() == ControlTransport::kRawControl)
                       ? plugins::ControlChannelTransport::kRawUdp
                       : plugins::ControlChannelTransport::kDtlsAppData;
    }

    // A transport the session cannot provide is a **hard error**: a host
    // that asked for G2's separate congestion-control domain must be
    // told when it did not get one — a silent downgrade would make the
    // product promise false.
    if (transport == plugins::ControlChannelTransport::kRawUdp &&
        control_transport() != ControlTransport::kRawControl) {
        const std::string msg =
            "engine: the control channel was asked to ride the control "
            "stack's raw-UDP path (plan G2), but this session has no "
            "control stack with a control path";
        core::log::Logger::instance().error(msg);
        if (on_error_) on_error_(core::kEngineConfig, msg);
        return core::kEngineConfig;
    }
    if (transport == plugins::ControlChannelTransport::kDtlsAppData &&
        control_transport() == ControlTransport::kNone) {
        // Two different reasons, two different messages: the session has
        // no DTLS at all, or it has one whose backend cannot carry
        // application-data records.  The second used to be reported as
        // the first, which sent the host looking for a DTLS session that
        // was there all along.
        auto d = impl_->dtls.lock();
        const std::string msg =
            d ? std::string("engine: the control channel was asked to "
                            "ride the DTLS application-data seam (plan G1), "
                            "but this session's DTLS backend cannot carry "
                            "application-data records")
              : std::string("engine: the control channel was asked to "
                            "ride the DTLS application-data seam (plan G1), "
                            "but this session has no DTLS session");
        core::log::Logger::instance().error(msg);
        if (on_error_) on_error_(core::kEngineConfig, msg);
        return core::kEngineConfig;
    }

    if (transport == plugins::ControlChannelTransport::kDataChannel &&
        control_transport() != ControlTransport::kDataChannel) {
        const std::string msg =
            "engine: the control channel was asked to ride a DataChannel "
            "(plan G3), but no data-channel backend is resolved "
            "(check datachannel_backend / datachannel_name)";
        core::log::Logger::instance().error(msg);
        if (on_error_) on_error_(core::kEngineConfig, msg);
        return core::kEngineConfig;
    }

    // The sink: the framed bytes go to the transport the host selected.
    plugins::ControlChannelBinding binding;
    binding.transport = transport;
    binding.max_message_bytes = config_.control_channel_max_message_bytes;
    binding.sink = [this](core::ByteSpan bytes) noexcept -> plugins::Status {
        return send_control_bytes(bytes);
    };

    const plugins::Status rc =
        impl_->control_seam.resolve(config_.control_channel_name, binding);
    if (rc != plugins::kOk) {
        const std::string msg =
            std::string{"engine: the control channel '"} +
            config_.control_channel_name +
            "' could not be resolved through the registry";
        core::log::Logger::instance().error(msg);
        if (on_error_) on_error_(core::kEngineConfig, msg);
        return core::kEngineConfig;
    }

    // The inbound callback: the channel hands the whole messages over,
    // and the engine *queues* them (the raw-UDP path delivers on the
    // ARQ thread, so a direct call would run the host's callback on an
    // arbitrary thread — and under the channel lock).
    //
    // The queue is bounded (see `ControlChannelInbox`): the peer decides
    // how fast it writes, so the queue has to refuse work itself rather
    // than rely on the tick to keep up.
    impl_->control_seam.set_on_message(
        [this](core::ByteSpan message) noexcept {
            // `push_message()` takes the queue's own lock: this callback
            // runs *inside* `on_transport_bytes()`, which the receive path
            // calls while holding the channel lock.  Taking the channel
            // lock again here would deadlock on the non-recursive mutex.
            impl_->control_inbox.push_message(message);
        });

    // Arm the dead-man watchdog (plan G6): the timeout is counted from
    // here until the first heartbeat arrives, so a fresh session is not
    // tripped before the peer had a chance to say anything.
    impl_->deadman.armed_at_us = detail::steady_now_us();

    return 0;
}

// ---------------------------------------------------------------------------
// The send path
// ---------------------------------------------------------------------------

plugins::Status NimRTCEngine::send_control_bytes(
    core::ByteSpan bytes) noexcept {
    const ControlTransport transport = control_transport();
    if (transport == ControlTransport::kNone) return plugins::kErrNotReady;

    if (transport == ControlTransport::kDtlsAppData) {
        auto d = impl_->dtls.lock();
        if (!d) return plugins::kErrNotReady;
        return d->send_app_data(bytes);
    }

    if (transport == ControlTransport::kDataChannel) {
        // The control DataChannel is created lazily: `control_transport()`
        // is consulted during `open()`'s module init, when the engine is
        // not open yet and `create_data_channel()` would refuse.  The
        // first message is what creates it.
        if (!impl_->control_inbox.datachannel) {
            if (!ensure_control_datachannel()) return plugins::kErrNotReady;
        }
        if (!impl_->control_inbox.datachannel) return plugins::kErrNotReady;
        impl_->control_inbox.datachannel->send(bytes);
        return plugins::kOk;
    }

    // Plan G2: the control stack's own raw-UDP path.
    return impl_->session.control_stack->send_control(bytes);
}

void NimRTCEngine::flush_control_channel() noexcept {
    if (!impl_->control_seam.active()) return;

    // The channel keeps a refused message queued, so the flush is
    // idempotent: a transport that cannot take the bytes *now* leaves
    // them for the next tick.  A control message must not be lost.
    {
        std::lock_guard<std::mutex> lock(impl_->control_inbox.channel_mutex);
        impl_->control_seam.flush();
    }
}

bool NimRTCEngine::ensure_control_datachannel() noexcept {
    if (impl_->control_inbox.datachannel) return true;
    if (state_ != State::kOpen) return false;

    // The channel is the control plane's own: the reliability mode and
    // the per-message lifetime come from the control configuration, not
    // from the media data plane's defaults.
    auto ch = create_data_channel("control",
                                  config_.control_channel_reliability,
                                  config_.control_channel_max_packet_lifetime_ms);
    if (!ch) return false;

    // The inbound half: the channel's messages are framed control-plane
    // bytes, so they go back into the same framing the other transports
    // feed.  The callback parks them (see `drain_control_inbound_bytes`)
    // instead of feeding them directly: it may run inside the sender's
    // `send()`, under `channel_mutex`.
    ch->set_on_message(
        [this](plugins::BufferView msg) noexcept {
            impl_->control_inbox.push_inbound_bytes(msg);
        });

    impl_->control_inbox.datachannel = std::move(ch);
    core::log::Logger::instance().info(
        "engine[control]: the control plane rides a DataChannel "
        "(reliability=" +
        std::string{detail::datachannel_reliability_name(
            config_.control_channel_reliability)} +
        ", ttl_ms=" +
        std::to_string(config_.control_channel_max_packet_lifetime_ms) + ")");
    return true;
}

std::size_t NimRTCEngine::drain_control_inbound_bytes() noexcept {
    // Same budget logic as `drain_control_messages()`: feeding the framing
    // runs on the engine's tick thread, so a burst of parked transport
    // chunks must not be able to monopolise the tick.  Whatever is left
    // stays parked (bounded) and is fed on the next tick.
    constexpr std::size_t kBudget =
        detail::ControlChannelInbox::kMaxDeliveredPerTick;
    std::size_t fed = 0;
    for (; fed < kBudget; ++fed) {
        std::vector<std::uint8_t> bytes =
            impl_->control_inbox.pop_inbound_bytes();
        if (bytes.empty()) break;
        on_control_bytes(bytes);
    }
    return fed;
}

// ---------------------------------------------------------------------------
// The receive path
// ---------------------------------------------------------------------------

void NimRTCEngine::on_control_bytes(std::span<const std::uint8_t> bytes) noexcept {
    if (bytes.empty()) return;

    // The channel reassembles the messages and hands each one to its
    // callback — which the engine installed in `resolve_control_channel()`
    // and which *queues* the message.  The tick loop delivers it to the
    // host, so the host's callback always runs on the engine's thread.
    {
        std::lock_guard<std::mutex> lock(impl_->control_inbox.channel_mutex);
        impl_->control_seam.on_transport_bytes(bytes);
    }
}

void NimRTCEngine::drain_control_messages() noexcept {
    if (!on_control_message_) {
        // No host callback: drop the queued messages rather than let them
        // pile up.  The queue has its own ceiling, but a session with no
        // consumer has no reason to hold even that much.
        impl_->control_inbox.clear_pending();
    } else {
        // The budget is the whole point: the engine tick is shared with the
        // audio pump and the dead-man judge, and an unbounded drain lets a
        // peer's flood hold the tick hostage.  Whatever is left stays
        // queued — the queue's own limits age the excess out.
        constexpr std::size_t kBudget =
            detail::ControlChannelInbox::kMaxDeliveredPerTick;
        for (std::size_t delivered = 0; delivered < kBudget; ++delivered) {
            std::vector<std::uint8_t> message =
                impl_->control_inbox.pop_message();
            if (message.empty()) break;
            // The host's callback runs *outside* the lock, on the engine's
            // thread.
            on_control_message_(std::span<const std::uint8_t>(message.data(),
                                                             message.size()));
        }
    }

    // The dead-man judge runs at the tail of the drain: once per tick,
    // after the inbound messages have been delivered, so a heartbeat
    // that arrived in this tick counts as "arrived" for this tick.  It is
    // deliberately the *single* exit of this function (no early return
    // above): the drain paths have to stay in step with the judge, and
    // "every early return remembers to poll" is the kind of rule that
    // breaks the next time a path is added.
    poll_deadman();
}

// ---------------------------------------------------------------------------
// The dead-man watchdog (plan G6, embodied-AI P0)
// ---------------------------------------------------------------------------

void NimRTCEngine::poll_deadman() noexcept {
    // The rule is a pure function in `engine_deadman_state.hpp`; this
    // method owns the clock, the channel lookup and the callback.
    const std::uint32_t timeout_ms =
        config_.deadman_timeout_ms > 0 ? config_.deadman_timeout_ms : 1000u;

    const detail::DeadmanTransition transition = detail::judge_deadman(
        impl_->deadman, config_.deadman_enabled, impl_->control_seam.active(),
        timeout_ms, impl_->control_seam.last_heartbeat_us(),
        detail::steady_now_us());

    if (transition == detail::DeadmanTransition::kNone || !on_deadman_) return;
    on_deadman_(DeadmanReport{
        transition == detail::DeadmanTransition::kTripped,
        impl_->deadman.last_transition_us, timeout_ms});
}

NimRTCEngine::DeadmanStats NimRTCEngine::deadman_stats() const noexcept {
    DeadmanStats out;
    out.trips              = impl_->deadman.trips;
    out.recoveries         = impl_->deadman.recoveries;
    out.last_transition_us = impl_->deadman.last_transition_us;
    return out;
}

bool NimRTCEngine::deadman_tripped() const noexcept {
    return impl_->deadman.tripped;
}

}  // namespace nimrtc::engine
