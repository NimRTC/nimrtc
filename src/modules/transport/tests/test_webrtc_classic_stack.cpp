/**
 * @file src/modules/transport/tests/test_webrtc_classic_stack.cpp
 * @brief The WebRtcClassicStack's DTLS configuration (v1-gm-srtp-profile).
 *
 * The stack factory is where the engine's resolved SRTP protection
 * profile becomes the DTLS session's configuration.  This test pins that
 * hand-off, because it is the step where "the engine chose X" could
 * silently become "the handshake negotiated Y" -- the failure mode the
 * v1-gm-srtp-profile slice exists to prevent.
 *
 * The DTLS backend is a fake that records the `dtls::Config` it was
 * created with, so the test observes the *actual* configuration the
 * stack hands to the factory (not a re-derivation of it).
 */
#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <nimrtc/core/registry.hpp>
#include <nimrtc/dtls/dtls_session_factory.hpp>
#include <nimrtc/dtls/dtls_session_iface.hpp>
#include <nimrtc/dtls/dtls_types.hpp>
#include <nimrtc/plugins/base.hpp>
#include <nimrtc/plugins/ice_transport.hpp>
#include <nimrtc/plugins/rtp.hpp>
#include <nimrtc/sctp/sctp_socket_factory.hpp>
#include <nimrtc/sctp/sctp_socket_iface.hpp>
#include <nimrtc/transport/transport_plugin.hpp>
#include <nimrtc/transport/transport_stack.hpp>

namespace {

using nimrtc::dtls::DtlsState;
using nimrtc::dtls::SrtpProfile;

// ---------------------------------------------------------------------------
// Minimal fake ICE / RTP / SCTP backends.
//
// The webrtc-classic stack factory requires all three besides DTLS; the
// test only cares about the DTLS configuration, so the other three are
// inert stand-ins.
// ---------------------------------------------------------------------------

class FakeIceTransport final : public nimrtc::plugins::IICETransport {
public:
    const char* name() const noexcept override { return "fake-ice"; }
    nimrtc::plugins::Status open() noexcept override {
        return nimrtc::plugins::kOk;
    }
    void close() noexcept override {}

    void set_callbacks(nimrtc::plugins::RecvCallback,
                       nimrtc::plugins::ErrorCallback) noexcept override {}
    nimrtc::plugins::Status send(nimrtc::plugins::BufferView,
                                 nimrtc::plugins::Addr) noexcept override {
        return nimrtc::plugins::kOk;
    }
    int recv() noexcept override { return 0; }
    nimrtc::plugins::Addr local_addr() const noexcept override { return {}; }
    nimrtc::plugins::Addr remote_addr() const noexcept override { return {}; }
    void set_on_consent_lost(nimrtc::plugins::OnConsentLost) noexcept override {}

    nimrtc::plugins::IceState state() const noexcept override {
        return nimrtc::plugins::IceState::Connected;
    }
    std::string local_ufrag() const noexcept override { return "ufrag"; }
    std::string local_password() const noexcept override { return "pwd"; }
    bool wait_for_gathering(int) noexcept override { return true; }
    std::vector<std::string> gathered_local_candidates() const noexcept override {
        return {};
    }
    nimrtc::plugins::Status set_remote_description(
        std::string_view) noexcept override {
        return nimrtc::plugins::kOk;
    }
    nimrtc::plugins::Status add_remote_candidate(
        std::string_view) noexcept override {
        return nimrtc::plugins::kOk;
    }
    void set_bind_address(std::string_view) noexcept override {}
    void set_stun_server(std::string_view, std::uint16_t) noexcept override {}
    void set_local_port_range(std::uint16_t, std::uint16_t) noexcept override {}
    void add_turn_server(std::string_view, std::uint16_t, std::string_view,
                         std::string_view) noexcept override {}
    void set_bwe(nimrtc::plugins::IBwe*) noexcept override {}
    void set_scheduler(nimrtc::plugins::IScheduler*) noexcept override {}
};

class FakeIceFactory final : public nimrtc::plugins::IICETransportFactory {
public:
    std::string_view id() const noexcept override { return "fake-ice"; }
    std::string_view display_name() const noexcept override { return "fake ICE"; }
    nimrtc::plugins::IICETransport* create_ice() const override {
        return new FakeIceTransport();
    }
};

class FakeRtp final : public nimrtc::plugins::IRTP {
public:
    const char* name() const noexcept override { return "fake-rtp"; }
    nimrtc::plugins::Status open() noexcept override {
        return nimrtc::plugins::kOk;
    }
    void close() noexcept override {}
    void set_callbacks(nimrtc::plugins::RtpRecvCallback,
                       nimrtc::plugins::RtcpRecvCallback,
                       nimrtc::plugins::RtpParseErrorCallback) noexcept override {}
    std::optional<nimrtc::plugins::RtpPacket>
    parse_packet(nimrtc::plugins::BufferView) const noexcept override {
        return std::nullopt;
    }
    std::size_t build_packet(const nimrtc::plugins::RtpHeader&,
                             nimrtc::plugins::BufferView,
                             nimrtc::plugins::OutPacket&) const noexcept override {
        return 0;
    }
    std::vector<nimrtc::plugins::RtcpPacket>
    parse_rtcp(nimrtc::plugins::BufferView) const noexcept override {
        return {};
    }
    std::size_t build_rtcp(const std::vector<nimrtc::plugins::RtcpPacket>&,
                           nimrtc::plugins::OutPacket&) const noexcept override {
        return 0;
    }
    void record_inbound(const nimrtc::plugins::RtpPacket&,
                        nimrtc::plugins::TimestampUs) noexcept override {}
    nimrtc::plugins::IRTP::Stats stats() const noexcept override { return {}; }
};

class FakeRtpFactory final : public nimrtc::plugins::IRTPFactory {
public:
    std::string_view id() const noexcept override { return "fake-rtp"; }
    std::string_view display_name() const noexcept override { return "fake RTP"; }
    nimrtc::plugins::IRTP* create() const override { return new FakeRtp(); }
};

class FakeSctpSocket final : public nimrtc::sctp::ISctpSocket {
public:
    nimrtc::plugins::Status send_datagram(std::uint16_t,
                                          nimrtc::plugins::BufferView) noexcept override {
        return nimrtc::plugins::kOk;
    }
    nimrtc::plugins::Status send_stream(std::uint16_t,
                                        nimrtc::plugins::BufferView) noexcept override {
        return nimrtc::plugins::kOk;
    }
    nimrtc::plugins::Status send_partial_reliable(
        std::uint16_t, nimrtc::plugins::BufferView,
        std::chrono::milliseconds) noexcept override {
        return nimrtc::plugins::kOk;
    }
    void set_on_recv(nimrtc::plugins::OnSctpRecvCb) noexcept override {}
};

class FakeSctpFactory final : public nimrtc::sctp::ISctpSocketFactory {
public:
    std::string_view id() const noexcept override { return "fake-sctp"; }
    std::string_view display_name() const noexcept override { return "fake SCTP"; }
    std::unique_ptr<nimrtc::sctp::ISctpSocket>
    create(const nimrtc::sctp::SctpConfig&) const override {
        return std::make_unique<FakeSctpSocket>();
    }
};

/// A DTLS session that records the config it was built with.
class RecordingDtlsSession final : public nimrtc::dtls::IDtlsSession {
public:
    explicit RecordingDtlsSession(nimrtc::dtls::Config cfg)
        : config_(std::move(cfg)) {}

    // ---- The seam surface ------------------------------------------------
    void set_role(nimrtc::dtls::Role) noexcept override {}
    void set_peer_fingerprint(std::span<const std::uint8_t>) noexcept override {}
    void start() noexcept override {}
    void pump() noexcept override {}
    void on_handshake_complete(OnCompleteCb) noexcept override {}
    nimrtc::plugins::Status export_srtp_key_material(
        std::span<std::uint8_t, 60>) noexcept override {
        return nimrtc::plugins::kErrNotReady;
    }

    // ---- The legacy engine-facing surface --------------------------------
    nimrtc::core::Result<void> open() noexcept override {
        return nimrtc::core::Result<void>::make_ok();
    }
    void set_role(nimrtc::dtls::DtlsRole) noexcept override {}
    void set_peer_fingerprint(std::string, std::vector<std::uint8_t>) noexcept override {}
    std::size_t feed_inbound(std::span<const std::uint8_t>,
                             const nimrtc::dtls::DtlsAddr&) noexcept override {
        return 0;
    }
    std::vector<nimrtc::dtls::DtlsRecord> take_outbound() noexcept override { return {}; }
    void tick() noexcept override {}
    DtlsState state() const noexcept override { return DtlsState::Closed; }
    bool is_connected() const noexcept override { return false; }
    const nimrtc::dtls::Fingerprint& local_fingerprint() const noexcept override {
        return fingerprint_;
    }
    std::optional<nimrtc::dtls::SrtpKeyingMaterial>
    srtp_keying_material() const noexcept override {
        return std::nullopt;
    }

    const nimrtc::dtls::Config& config() const noexcept { return config_; }

private:
    nimrtc::dtls::Config config_;
    nimrtc::dtls::Fingerprint fingerprint_{"sha-256", {}, {}, ""};
};

/// A factory that hands out RecordingDtlsSession and remembers the last
/// config it was asked for.
class RecordingDtlsFactory final : public nimrtc::dtls::IDtlsSessionFactory {
public:
    std::string_view id() const noexcept override { return "recording-dtls"; }
    std::string_view display_name() const noexcept override { return "recording DTLS"; }

    std::unique_ptr<nimrtc::dtls::IDtlsSession>
    create(const nimrtc::dtls::Config& cfg) const override {
        last_config = cfg;
        return std::make_unique<RecordingDtlsSession>(cfg);
    }

    mutable nimrtc::dtls::Config last_config{};
};

/// Build the webrtc-classic stack with the recording DTLS factory
/// installed, and return the config it was created with.
nimrtc::dtls::Config build_stack_config(nimrtc::StackConfig cfg) {
    static RecordingDtlsFactory factory;
    static FakeIceFactory     ice_factory;
    static FakeRtpFactory     rtp_factory;
    static FakeSctpFactory    sctp_factory;

    auto& reg = nimrtc::core::PluginRegistry::instance();
    reg.register_dtls_session("recording-dtls", &factory);
    reg.register_ice_transport("fake-ice", &ice_factory);
    reg.register_rtp("fake-rtp", &rtp_factory);
    reg.register_sctp_socket("fake-sctp", &sctp_factory);

    // The webrtc-classic stack factory lives in the transport module and
    // is published by its own registrar.
    nimrtc::transport::register_default_plugins();

    const auto* stack_factory = reg.get_transport_stack("webrtc-classic");
    EXPECT_NE(stack_factory, nullptr);

    cfg.ice_id  = "fake-ice";
    cfg.dtls_id = "recording-dtls";
    cfg.rtp_id  = "fake-rtp";
    cfg.sctp_id = "fake-sctp";
    auto stack = stack_factory ? stack_factory->create(cfg) : nullptr;
    EXPECT_NE(stack, nullptr);

    return factory.last_config;
}

}  // namespace

TEST(WebRtcClassicStack, PassesTheDefaultSrtpProfileToTheDtlsFactory) {
    // The default profile is AES-128-CM-SHA1-80 -- the one every
    // DTLS-SRTP peer assumes when the `use_srtp` extension is absent.
    nimrtc::StackConfig cfg;
    const auto dcfg = build_stack_config(cfg);

    EXPECT_EQ(dcfg.srtp_profile, SrtpProfile::Aes128CmSha1_80);
}

TEST(WebRtcClassicStack, PassesTheConfiguredSrtpProfileToTheDtlsFactory) {
    // The profile the engine resolved must arrive at the DTLS session
    // unchanged: the handshake has to negotiate exactly the profile the
    // SRTP layer installs the keys under.
    for (const SrtpProfile p : {SrtpProfile::Aes128CmSha1_80,
                                 SrtpProfile::Aes128CmSha1_32,
                                 SrtpProfile::Aes128Gcm,
                                 SrtpProfile::Aes256CmSha1_80,
                                 SrtpProfile::Sm4Gcm}) {
        nimrtc::StackConfig cfg;
        cfg.srtp_profile = p;

        const auto dcfg = build_stack_config(cfg);
        EXPECT_EQ(dcfg.srtp_profile, p);
    }
}
