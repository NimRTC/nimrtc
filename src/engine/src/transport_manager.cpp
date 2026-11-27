/**
 * @file src/engine/src/transport_manager.cpp
 * @brief The engine's ICE / DTLS / SRTP orchestration.
 *
 * A4a (v1-transport-manager-scaffold) ships the class skeleton and this
 * empty implementation so the engine target still compiles.  A4b1
 * (v1-transport-manager-facade) adds the injected constructor and the
 * five narrow accessors: the class becomes a facade over the engine's
 * transport state, holding references and owning nothing.  A4b2
 * (v1-transport-manager-session) moves the four transport-session init
 * methods out of `engine_transport.cpp` into this file — a mechanical
 * move, behaviour unchanged.  The engine members the moved bodies reach
 * (`EngineConfig`, the callbacks, `ice_t_`, the engine-method hooks) are
 * passed in as parameters by the forwarding stubs.
 */
#include "transport_manager.hpp"

#include <memory>
#include <string>
#include <utility>

#include <nimrtc/core/engine_errors.hpp>
#include <nimrtc/core/log.hpp>
#include <nimrtc/core/registry.hpp>
#include <nimrtc/dtls/dtls_session_iface.hpp>
#include <nimrtc/engine/pal/engine_plugin_resolver.hpp>
#include <nimrtc/srtp/srtp.hpp>
#include <nimrtc/transport/transport_selector.hpp>
#include <nimrtc/transport/transport_strategy.hpp>
#include <nimrtc/web_transport/web_transport_session_factory.hpp>

#include "engine_connectivity_profile.hpp"
#include "engine_ice_recovery.hpp"

namespace nimrtc::engine::detail {

struct TransportManager::Impl {
    // References, not ownership.  The engine's `Impl` owns the state and
    // outlives this facade; these references die with this pimpl.
    std::weak_ptr<nimrtc::dtls::IDtlsSession>& dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext>& srtp;
    nimrtc::TransportSession& session;
    detail::SecurityState& security;
    detail::FeedbackState& feedback;
};

TransportManager::TransportManager(
    std::weak_ptr<nimrtc::dtls::IDtlsSession>& dtls,
    std::unique_ptr<nimrtc::srtp::SrtpContext>& srtp,
    nimrtc::TransportSession& session,
    detail::SecurityState& security,
    detail::FeedbackState& feedback)
    : impl_(std::make_unique<Impl>(Impl{dtls, srtp, session, security, feedback})) {}

TransportManager::~TransportManager() = default;

std::weak_ptr<nimrtc::dtls::IDtlsSession>& TransportManager::dtls_session() { return impl_->dtls; }
std::unique_ptr<nimrtc::srtp::SrtpContext>& TransportManager::srtp_context() { return impl_->srtp; }
nimrtc::TransportSession& TransportManager::transport_session() { return impl_->session; }
detail::SecurityState& TransportManager::security_state() { return impl_->security; }
detail::FeedbackState& TransportManager::feedback_state() { return impl_->feedback; }

// ---- BWE / pacing (A4b fills in) ----
void TransportManager::init_bwe_scheduler() {}
void TransportManager::feed_bwe_from_net_feedback() {}
void TransportManager::shutdown_bwe_scheduler() {}

// ---------------------------------------------------------------------------
// Transport strategy resolution — the Selector run (moved from
// `engine_transport.cpp`; behaviour unchanged).
// ---------------------------------------------------------------------------
std::uint32_t TransportManager::init_transport_strategy(
    SessionState& state, const EngineConfig& config,
    const EngineErrorCallback& on_error) noexcept {
    {
        // Sentinel: `cfg.transport_strategy_name == "shell"` opts out of
        // real ICE/DTLS entirely and picks the Slice 8 shell factory
        // (id="default", whose accessors return references to
        // null-instance singletons whose methods are no-ops /
        // kErrNotReady).
        const bool is_shell = (config.transport_strategy_name == "shell");

        // ---- The strategy name → TransportRequirements ------------------
        std::string resolved_name;
        TransportRequirements req;
        if (is_shell) {
            resolved_name = "shell";
            req = kStrategyBrowserCall;
        } else {
            try {
                ProfileTransportInput in;
                in.strategy = config.transport_strategy_name;
                in.media_max_p99_ms = config.transport_media_max_p99_ms;
                req = requirements_from_profile_input(in);
                resolved_name = config.transport_strategy_name.empty()
                    ? std::string_view{"browser-call"}
                    : config.transport_strategy_name;
            } catch (const std::invalid_argument& e) {
                state.last_open_rc = core::kEngineInvalidParam;
                const std::string msg = std::string{"transport_strategy_name: "} + e.what();
                core::log::Logger::instance().error(msg);
                if (on_error) on_error(core::kEngineInvalidParam, msg);
                return core::kEngineInvalidParam;
            }
        }
        state.resolved_strategy_name = resolved_name;
        state.resolved_media_max_p99_ms = req.max_p99_ms;

        // ---- The per-stack backend selection (from EngineConfig) --------
        StackConfig scfg;
        scfg.ice_id  = config.transport_name.empty() ? std::string{"ice"}
                                                      : config.transport_name;
        scfg.dtls_id = config.dtls_name.empty() ? std::string{"wolfssl"}
                                                  : config.dtls_name;
        scfg.sctp_id = config.sctp_socket_name.empty() ? std::string{"stub"}
                                                        : config.sctp_socket_name;
        // `scfg.rtp_id` keeps the struct default ("webrtc" — the id the
        // RTP module registers).  There is deliberately no
        // `EngineConfig::rtp_name` knob: the RTP layer is not a
        // user-pluggable seam yet.
        scfg.raw_id  = config.raw_udp_name;

        // The control stack opens its **own** UDP socket (plan G2), so
        // it needs its own bind address.  The port stays 0 (OS picks).
        scfg.raw_local_host = config.local_bind_address;

        // ---- Bind the Selector to the plugin registry --------------------
        CapabilitySelector selector(
            [](std::string_view id) -> const ITransportStackFactory* {
                return core::PluginRegistry::instance().get_transport_stack(id);
            },
            [](const ITransportStackFactory* factory,
               const StackConfig& cfg) -> std::unique_ptr<ITransportStack> {
                return factory ? factory->create(cfg) : nullptr;
            },
            scfg);

        // ---- The user's explicit media-stack choice ----------------------
        if (is_shell) {
            selector.set_media_factory_override("default");
        } else if (!config.transport_stack_name.empty()) {
            selector.set_media_factory_override(config.transport_stack_name);
        }

        // ---- Apply the Selector -----------------------------------------
        TransportSession session = selector.select(req);
        const auto trace = selector.last_trace();

        if (trace.media_factory_id.empty()) {
            state.last_open_rc = core::kEngineInvalidParam;
            const std::string msg =
                std::string{"engine: transport strategy '"} +
                state.resolved_strategy_name +
                "' did not resolve a media stack (the §5.3 rule set "
                "produced no factory id). The webrtc-quic stack "
                "(Slice 7.x 二期) is not implemented yet.";
            core::log::Logger::instance().error(msg);
            if (on_error) on_error(core::kEngineInvalidParam, msg);
            return core::kEngineInvalidParam;
        }
        state.resolved_media_factory_id = trace.media_factory_id;
        state.resolved_control_factory_id = trace.control_factory_id;

        // The Selector built the stacks; the engine owns them from here.
        transport_session() = std::move(session);

        if (is_shell) {
            core::log::Logger::instance().info(
                "engine: transport strategy 'shell' — using Slice 8 "
                "shell stack factory (id=\"default\"); ICE/DTLS/SRTP "
                "are inactive by design");
        }

        core::log::Logger::instance().info(
            std::string{"transport: strategy '"} +
            state.resolved_strategy_name +
            "' resolved — media_factory_id='" +
            state.resolved_media_factory_id +
            "', control_factory_id='" +
            state.resolved_control_factory_id + "'");
    }
    return 0;
}

// ---------------------------------------------------------------------------
// TransportSession wiring + ICE pre-open configuration (moved from
// `engine_transport.cpp`; behaviour unchanged).
// ---------------------------------------------------------------------------
std::uint32_t TransportManager::init_transport_session(
    SessionState& state, const EngineConfig& config,
    const EngineErrorCallback& on_error,
    plugins::IICETransport*& ice,
    const plugins::OnIceRestart& on_ice_restart,
    const NimRTCEngine::EnginePeerRestartCallback& on_peer_restart,
    std::function<std::optional<IceCandidatePairInfo>()> current_pair,
    std::function<void(std::span<const std::uint8_t>)> on_control_bytes) noexcept {
    {
        if (!transport_session().media_stack) {
            state.last_open_rc = core::kEngineInternal;
            const std::string msg =
                std::string{"engine: media stack factory '"} +
                state.resolved_media_factory_id +
                "' not registered or returned null (did "
                "nimrtc::transport::register_default_plugins() run "
                "before engine construction?).";
            core::log::Logger::instance().error(msg);
            if (on_error) on_error(core::kEngineInternal, msg);
            return core::kEngineInternal;
        }

        // Extract handles into the owned session.
        //   - ice: raw pointer (out of v0.13.0 scope; still safe because
        //     the engine never outlives the session's media_stack — see
        //     ~NimRTCEngine's delete impl_ ordering).
        //   - dtls_session(): weak_ptr (v0.13.0; auto-expires after close()).
        ice               = &transport_session().media_stack->ice();
        dtls_session()    = transport_session().media_stack->dtls_weak();

        // ---- Forward the peer's ICE restart to the host ------------------
        //
        // The transport detects a peer-initiated restart (new ICE
        // credentials in the remote description, RFC 8445 §9.1.1.1) and
        // regenerates its own credentials.  The host has to answer with
        // those, so we forward the event.
        //
        // The three references (`state` / `on_ice_restart` / `on_peer_restart`)
        // refer to engine-owned long-lived objects, so capturing them by
        // reference is safe in a lambda that outlives this method — and it
        // keeps the callbacks late-bound (the host may call set_on_ice_restart()
        // after open()).  `current_pair` is a std::function hook into the
        // engine, captured by value (its target holds the engine `this`).
        ice->set_on_ice_restart(
            [&state, &on_ice_restart, &on_peer_restart, current_pair] {
                if (on_ice_restart) on_ice_restart();

                // v1.4 N8: alongside the unchanged `set_on_ice_restart`, report
                // the path context.  A peer restart changes the *credentials*,
                // not the local path, so the old and new pairs are both the
                // current selection — empty `new_pair` means "not selected yet",
                // and the host reads that as "the local path has not changed,
                // the negotiation to answer is the peer's" (spec §五 三).
                if (on_peer_restart) {
                    const auto now_pair = current_pair();
                    NimRTCEngine::PeerRestartReport report;
                    report.old_pair = now_pair;
                    report.new_pair = now_pair;
                    report.reason = "peer-restart";
                    state.last_path_change_reason = report.reason;
                    state.last_path_change_new_pair = now_pair;
                    on_peer_restart(report);
                }
            });

        // Rule 2 warning: raw-udp-arq media has no DTLS.
        if (!dtls_session().lock()) {
            core::log::Logger::instance().warn(
                std::string{"engine: strategy '"} +
                state.resolved_strategy_name +
                "' uses media_factory_id='" +
                state.resolved_media_factory_id +
                "' with no DTLS (Rule 2 — raw-udp-arq media). "
                "Audio pipeline uses null-encoder; "
                "DTLS-dependent features (SRTP, DataChannel) inactive.");
        }

        core::log::Logger::instance().info(
            std::string{"engine: TransportSession built — "
                        "media='"} +
            state.resolved_media_factory_id +
            "', control='" +
            state.resolved_control_factory_id +
            "'");

        // ---- The control stack's raw-UDP receive path (plan G2) -----------
        if (transport_session().control_stack) {
            const bool wants_raw_control =
                config.control_channel_transport ==
                    plugins::ControlChannelTransport::kRawUdp ||
                config.control_channel_transport ==
                    plugins::ControlChannelTransport::kAuto;

            if (wants_raw_control) {
                transport_session().control_stack->start();
                core::log::Logger::instance().info(
                    "engine[control]: the control stack was started (plan "
                    "G2 — the control plane gets its own transport)");
            }

            if (transport_session().control_stack->has_control_path()) {
                // `on_control_bytes` is captured by value: the std::function
                // wraps the engine's `on_control_bytes` through the stub, so
                // its target is stable (the engine `this`).
                transport_session().control_stack->on_control(
                    [on_control_bytes](plugins::BufferView view) {
                        on_control_bytes(std::span<const std::uint8_t>(
                            view.data(), view.size()));
                    });
                core::log::Logger::instance().info(
                    "engine[control]: the control stack's raw-UDP path is "
                    "wired to the remote-desktop control channel (plan G2)");
            } else if (wants_raw_control) {
                core::log::Logger::instance().warn(
                    "engine[control]: the control stack was started but "
                    "exposes no control path — the control plane cannot "
                    "use the raw-UDP transport");
            }
        }
    }

    // ---- Apply pre-open ICE configuration ---------------------------------
    // set_bind_address / set_stun_server / set_local_port_range are safe
    // on null-instance ICE returns from RawUdpArqStack (they are no-ops).
    ice->set_bind_address(config.local_bind_address);

    // The connectivity profile (D6) fills the keys the host left unset.
    const auto stun = detail::resolve_stun_server(config.connectivity_profile,
                                                  config.stun_server_host,
                                                  config.stun_server_port);
    if (!stun.host.empty()) {
        ice->set_stun_server(stun.host, stun.port);
    }

    // The ICE-recovery policy (v1.4 N3, ADR-031 §2.2): resolved here so
    // poll_ice_recovery() can gate on it.
    state.ice_recovery_policy =
        detail::resolve_ice_recovery_policy(config.ice_recovery_policy);

    ice->set_local_port_range(config.local_port_range_begin,
                              config.local_port_range_end);
    // TURN servers are added via NimRTCEngine::add_turn_server() *before*
    // open() — they're applied to ice at that time, so no loop here.

    return 0;
}

// ---------------------------------------------------------------------------
// DataChannel factory verification (moved from `engine_transport.cpp`;
// behaviour unchanged).
// ---------------------------------------------------------------------------
std::uint32_t TransportManager::init_datachannel_registry(
    SessionState& state, const EngineConfig& config,
    const EngineErrorCallback& on_error, std::string& resolved_dc_factory_id) noexcept {
    // Step 1: backward-compat normalisation.
    std::string backend = config.datachannel_backend;
    bool legacy_direct_factory_id = false;
    if (backend.empty() && !config.datachannel_name.empty()) {
        if (config.datachannel_name == "sctp") {
            backend = "sctp";   // explicit: the retired family, rejected below
        } else {
            // Power-user factory override.
            backend              = config.datachannel_name;
            legacy_direct_factory_id = true;
        }
    }

    // Step 2: dispatch.
    if (backend.empty()) {
        // Disabled — resolved id stays empty, no factory resolution.
        core::log::Logger::instance().debug(
            "engine: DataChannel disabled (datachannel_backend == \"\" "
            "&& datachannel_name.empty())");
        return 0;
    }

    if (legacy_direct_factory_id) {
        // v0.x power-user path: `datachannel_name` held a custom factory id.
        resolved_dc_factory_id = backend;
        const plugins::IDataChannelFactory* dcf =
            pal::resolve_datachannel(resolved_dc_factory_id);
        if (dcf) {
            core::log::Logger::instance().info(
                std::string("engine: DataChannel plugin '")
                    .append(dcf->id())
                    .append("' ready (legacy datachannel_name resolved via "
                            "core::PluginRegistry::get_datachannel)"));
        } else {
            core::log::Logger::instance().warn(
                std::string("engine: DataChannel plugin '")
                    .append(resolved_dc_factory_id)
                    .append("' not registered (legacy datachannel_name; "
                            "create_data_channel() will return nullptr)"));
        }
        return 0;
    }

    if (backend == "sctp") {
        // ---- Retired backend (v1.2.0, DataChannel capability plan
        //      WP-A / DEC-4 decision A1) --------------------------
        std::string msg =
            std::string("engine: datachannel_backend='sctp' is a test-only "
                        "backend (an in-process loopback socket) and "
                        "was retired from the public backend selector; it "
                        "cannot reach a peer. Use \"web_transport\" (the "
                        "default) for the WebTransport/QUIC data plane, or "
                        "\"\" to disable the data plane.");
        core::log::Logger::instance().error(msg);
        state.last_open_rc = core::kEngineInternal;
        if (on_error) on_error(core::kEngineInternal, msg);
        resolved_dc_factory_id.clear();   // force nullptr path in create_data_channel
        return core::kEngineInternal;
    }

    if (backend == "web_transport") {
        // v1.0.0 production data plane.  Factory id is fixed to
        // "web_transport".
        resolved_dc_factory_id = "web_transport";

        const plugins::IDataChannelFactory* dcf =
            pal::resolve_datachannel(resolved_dc_factory_id);
        if (dcf) {
            core::log::Logger::instance().info(
                std::string("engine: DataChannel backend='web_transport' "
                            "ready (factory '")
                    .append(dcf->id())
                    .append("' resolved via core::PluginRegistry::get_datachannel)"));
        } else {
            core::log::Logger::instance().warn(
                "engine: DataChannel backend='web_transport' but factory "
                "'web_transport' is not registered (was "
                "NIMRTC_ENABLE_WEB_TRANSPORT_MSQUIC=OFF at build time? "
                "create_data_channel() will return nullptr)");
        }

        // Also verify the WebTransport session factory (readiness only).
        if (config.web_transport_name.empty()) {
            core::log::Logger::instance().warn(
                "engine: DataChannel backend='web_transport' but "
                "web_transport_name is empty (skipping session factory lookup)");
        } else {
            const web_transport::IWebTransportSessionFactory* wtf =
                pal::resolve_web_transport(config.web_transport_name);
            if (wtf) {
                core::log::Logger::instance().info(
                    std::string("engine: WebTransport session factory '")
                        .append(wtf->id())
                        .append("' ready (factory resolved via "
                                "core::PluginRegistry::get_web_transport)"));
            } else {
                core::log::Logger::instance().warn(
                    std::string("engine: WebTransport session factory '")
                        .append(config.web_transport_name)
                        .append("' not registered (the engine will not be "
                                "able to create the session; this becomes "
                                "fatal in the rc.1 PR that wires "
                                "DTLS↔WebTransport plumbing)"));
            }
        }
        return 0;
    }

    // Unknown backend — hard error.  No silent fallback to "sctp".
    std::string msg = std::string("engine: datachannel_backend='") + backend
        + "' is not recognised (valid: \"web_transport\", \"\"; "
          "see docs/plan/v0.14-plan.md §2.1 / docs/plan/v1.0-plan.md §2.1.1)";
    core::log::Logger::instance().error(msg);
    state.last_open_rc = core::kEngineInternal;
    if (on_error) on_error(core::kEngineInternal, msg);
    resolved_dc_factory_id.clear();   // force nullptr path in create_data_channel
    return core::kEngineInternal;
}

// ---------------------------------------------------------------------------
// SRTP context creation + DTLS open + ICE callbacks (moved from
// `engine_transport.cpp`; behaviour unchanged).
// ---------------------------------------------------------------------------
std::uint32_t TransportManager::init_dtls_handshake(
    SessionState& state, const EngineConfig& config,
    const EngineErrorCallback& on_error, plugins::IICETransport* ice,
    std::function<void(const plugins::BufferView&)> on_transport_recv) noexcept {
    // ---- SRTP ----------------------------------------------------------
    // The crypto backend is resolved through the registry.  An unknown id
    // is a HARD failure: the engine must not silently fall back to libsrtp.
    if (!config.srtp_backend_name.empty()) {
        const auto* factory = pal::resolve_srtp_backend(config.srtp_backend_name);
        if (!factory) {
            state.last_open_rc = core::kEngineInvalidParam;
            const std::string msg =
                std::string{"engine: SRTP crypto backend '"} +
                config.srtp_backend_name +
                "' is not registered (known backends: " +
                [&] {
                    std::string ids;
                    for (const auto& id :
                         core::PluginRegistry::instance().list_srtp_backends()) {
                        if (!ids.empty()) ids += ", ";
                        ids += id;
                    }
                    return ids.empty() ? std::string{"<none>"} : ids;
                }() +
                ")";
            core::log::Logger::instance().error(msg);
            if (on_error) on_error(core::kEngineInvalidParam, msg);
            return core::kEngineInvalidParam;
        }
    }
    srtp_context() = std::make_unique<srtp::SrtpContext>(config.srtp_backend_name);
    core::log::Logger::instance().debug(
        "engine: srtp_ created (backend=" + config.srtp_backend_name +
        "), about to open dtls_");

    // ---- DTLS ----------------------------------------------------------
    if (auto* d = dtls_session().lock().get()) {
        auto open_rc = d->open();
        if (!open_rc.ok()) {
            state.last_open_rc = core::kDtlsOpenFailed;
            core::log::Logger::instance().error(
                std::string("engine: dtls_->open() failed: ") +
                open_rc.error().message());
            if (on_error) on_error(core::kDtlsOpenFailed,
                "DTLS open failed: " + open_rc.error().message());
            return core::kDtlsOpenFailed;
        }
        core::log::Logger::instance().debug("engine: dtls_->open() returned ok");
    } else if (state.resolved_media_factory_id == "raw-udp-arq" ||
               state.resolved_media_factory_id == "default") {
        // No-DTLS-by-design media stack ("raw-udp-arq" — Rule 2;
        // "default" — Slice 8 shell stack).
        core::log::Logger::instance().debug(
            "engine: dtls_->open() skipped — media stack id='" +
            state.resolved_media_factory_id +
            "' has no DTLS in its media path by design");
    } else {
        // Media stack requires DTLS (webrtc-classic) but dtls is null.
        // A misconfigured DTLS backend is a hard error, not a silent
        // degradation.
        state.last_open_rc = core::kEngineInternal;
        const std::string msg =
            std::string{"engine: DTLS plugin '"} +
            config.dtls_name +
            "' not registered (required by media stack '" +
            state.resolved_media_factory_id +
            "' — no DTLS in the resolved stack). Check "
            "nimrtc::dtls::register_default_plugins() ran before "
            "engine construction.";
        core::log::Logger::instance().error(msg);
        if (on_error) on_error(core::kEngineInternal, msg);
        return core::kEngineInternal;
    }

    // ---- ICE recv / error callbacks ------------------------------------
    // `on_transport_recv` is captured by value (its target holds the engine
    // `this` through the stub); `on_error` is captured by reference to the
    // engine's long-lived `on_error_` member, so the callback stays
    // late-bound.
    ice->set_callbacks(
        [on_transport_recv](plugins::BufferView bv) { on_transport_recv(bv); },
        [&on_error](plugins::Status err, std::string_view msg) {
            if (on_error) on_error(static_cast<std::uint32_t>(err), msg);
        });

    return 0;
}

// ---- SRTP ----
void TransportManager::drain_dtls(SessionState& /*state*/) {}
void TransportManager::maybe_install_srtp_keys(SessionState& /*state*/) {}

// ---- ICE send gate / recovery ----
void TransportManager::update_ice_send_gate(SessionState& /*state*/) {}
void TransportManager::poll_ice_recovery(SessionState& /*state*/) {}

// ---- inbound demux (skeleton) ----
void TransportManager::on_transport_recv(SessionState& /*state*/) {}

}  // namespace nimrtc::engine::detail
