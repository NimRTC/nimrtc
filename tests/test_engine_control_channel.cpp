/**
 * @file tests/test_engine_control_channel.cpp
 * @brief The engine-level control channel (remote-desktop plan **G1** /
 *        **G2**).
 *
 * ## What this test proves
 *
 * The module-level test (`src/modules/rd_input/tests/test_control_channel.cpp`)
 * proves the *framing*: that a message split across transport records is
 * reassembled, that a malformed frame is refused cleanly, and that the
 * counters move.  That test is deliberately transport-free.
 *
 * This test proves the *wiring*: that the engine
 *
 *   1. resolves the control channel through the **registry seam** (so the
 *      engine never includes the `rd_input` module's header — Layout
 *      Invariant 4 / ADR-025);
 *   2. sends and receives **whole messages** over the DTLS
 *      application-data seam (plan G1) with **no DataChannel backend**
 *      configured at all — the DataChannel path is deliberately *not*
 *      wired here, so the G1 path cannot be passing by accident;
 *   3. carries an **input event** (encoded with the `rd_input` codec)
 *      from one engine to the other and decodes it correctly on the far
 *      side — the payload is opaque to the engine, and this is what
 *      proves that the *opaque bytes* really do survive the round trip;
 *   4. accounts the **heartbeat** (plan G6) on both sides.
 *
 * ## The shape of the fake
 *
 * The two engines share one **app-data bus**: a fake DTLS session's
 * `send_app_data()` hands the bytes to the *other* session's inbox, and
 * `take_app_data()` drains it.  That is exactly the seam the wolfSSL
 * backend implements (`wolfSSL_write` into the record layer, `wolfSSL_read`
 * out of it), with the record layer replaced by a vector — so the test
 * exercises the engine's real `take_app_data()` pump and its real
 * `send_app_data()` call site without a socket.
 *
 * The ICE transport is fake too, but only so the engine's ICE-connected
 * gate opens (the engine drains DTLS only once ICE has selected a pair).
 * No RTP, no SRTP and no handshake is involved: the control plane does
 * not need any of them, and that is the point of plan G1.
 *
 * ## What this test does NOT prove
 *
 * The **G2** half (the control plane on its own transport) is proved
 * *structurally* — the engine selects the control stack's raw-UDP path
 * when the host asks for it — and not behaviourally: that a saturated
 * video path cannot starve the control path is a **benchmark**
 * (`tests/bench/`), not a unit test.  See the comments in
 * `src/modules/rd_input/include/nimrtc/rd_input/control_channel.hpp`.
 */

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <nimrtc/core/registry.hpp>
#include <nimrtc/dtls/dtls_session_factory.hpp>
#include <nimrtc/dtls/dtls_session_iface.hpp>
#include <nimrtc/engine/engine.hpp>
#include <nimrtc/plugins/ice_transport.hpp>
#include <nimrtc/rd_input/event_codec.hpp>
#include <nimrtc/rd_input/input_event.hpp>
#include <nimrtc/rd_input/ref_frame_binder.hpp>

namespace {

namespace np = nimrtc::plugins;
namespace nd = nimrtc::dtls;
namespace ri = nimrtc::rd_input;
namespace core = nimrtc::core;

using nimrtc::core::PluginRegistry;
using nimrtc::engine::EngineConfig;
using nimrtc::engine::NimRTCEngine;

// ---------------------------------------------------------------------------
// The app-data bus — the two fake DTLS sessions talk through it
// ---------------------------------------------------------------------------

/**
 * @brief The bus that stands in for the DTLS record layer.
 *
 * `send_app_data()` on one session puts the bytes into the *other*
 * session's inbox; `take_app_data()` drains that inbox.  One record in,
 * one record out — the record boundary is preserved, exactly as the
 * wolfSSL backend's `take_app_data()` promises.
 */
class AppDataBus {
public:
    /** Attach a session to the bus; returns its endpoint index. */
    int attach() {
        std::lock_guard<std::mutex> lock(mutex_);
        inboxes_.emplace_back();
        return static_cast<int>(inboxes_.size()) - 1;
    }

    /**
     * @brief Forget every buffered record.
     *
     * The bus is shared by the whole fixture (the DTLS factory has to
     * outlive the individual tests, otherwise the engine would call
     * into a dangling pointer), so each test starts from a clean
     * world.  The *endpoints* stay: an endpoint index is bound to the
     * DTLS session that claimed it, and that session is still alive
     * (or closed) — dropping the index would only make the numbers
     * confusing.
     */
    void reset() {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& inbox : inboxes_) inbox.clear();
    }

    /**
     * @brief Hand a record to every *other* endpoint.
     *
     * Broadcasting (rather than pairing the endpoints explicitly)
     * keeps the fixture robust: the number of DTLS sessions a test
     * creates varies (some tests open one engine, some open two),
     * and a pairing scheme would have to guess which sessions belong
     * to the same test.  Broadcasting needs no such guess — a test
     * that opens two engines has exactly one sender and one receiver,
     * so the record reaches the receiver and nobody else reads it.
     */
    void deliver(int from, std::span<const std::uint8_t> bytes) {
        std::lock_guard<std::mutex> lock(mutex_);
        for (std::size_t i = 0; i < inboxes_.size(); ++i) {
            if (static_cast<int>(i) == from) continue;
            inboxes_[i].emplace_back(bytes.begin(), bytes.end());
        }
    }

    /** Drain this endpoint's inbox. */
    std::vector<std::vector<std::uint8_t>> take(int index) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (index < 0 || static_cast<std::size_t>(index) >= inboxes_.size()) {
            return {};
        }
        std::vector<std::vector<std::uint8_t>> out;
        out.swap(inboxes_[static_cast<std::size_t>(index)]);
        return out;
    }

private:
    std::mutex mutex_;
    std::vector<std::vector<std::vector<std::uint8_t>>> inboxes_;
};

// ---------------------------------------------------------------------------
// The fake DTLS session — connected, with a working app-data seam
// ---------------------------------------------------------------------------

/**
 * @brief A DTLS session that reports "connected" and carries app data.
 *
 * The engine asks three things of the DTLS session in this test:
 *
 *   - "is the handshake done?" — yes, so the engine installs (well, tries
 *     to install) the SRTP keys.  The fake exports no keying material, so
 *     SRTP stays down — which is fine: the control plane does not use
 *     SRTP (it rides the DTLS record layer itself).
 *   - "send these bytes" — `send_app_data()` hands them to the peer
 *     session through the bus.
 *   - "give me the bytes that arrived" — `take_app_data()` drains the
 *     inbox.
 */
class FakeAppDataDtlsSession final : public nd::IDtlsSession {
public:
    FakeAppDataDtlsSession(AppDataBus* bus, int index)
        : bus_(bus), index_(index) {}

    // ---- The seam-only methods -------------------------------------------
    void set_role(nd::Role) noexcept override {}
    void set_peer_fingerprint(std::span<const std::uint8_t>) noexcept override {}
    void start() noexcept override {}
    void pump() noexcept override {}
    void on_handshake_complete(OnCompleteCb) noexcept override {}
    np::Status export_srtp_key_material(std::span<std::uint8_t, 60>) noexcept override {
        return np::kErrNotReady;
    }

    // ---- The engine-facing methods ---------------------------------------
    nimrtc::core::Result<void> open() noexcept override {
        return nimrtc::core::Result<void>::make_ok();
    }
    void set_role(nd::DtlsRole) noexcept override {}
    void set_peer_fingerprint(std::string, std::vector<std::uint8_t>) noexcept override {}
    std::size_t feed_inbound(std::span<const std::uint8_t>,
                             const nd::DtlsAddr&) noexcept override {
        return 0;
    }
    std::vector<nd::DtlsRecord> take_outbound() noexcept override { return {}; }
    void tick() noexcept override {}
    nd::DtlsState state() const noexcept override { return nd::DtlsState::Connected; }
    bool is_connected() const noexcept override { return true; }
    const nd::Fingerprint& local_fingerprint() const noexcept override {
        return fingerprint_;
    }
    std::optional<nd::SrtpKeyingMaterial>
    srtp_keying_material() const noexcept override {
        return std::nullopt;
    }

    // ---- The app-data seam (plan G1) -------------------------------------
    np::Status send_app_data(std::span<const std::uint8_t> bytes) noexcept override {
        if (bus_ == nullptr) return np::kErrNotReady;
        bus_->deliver(index_, bytes);
        return np::kOk;
    }

    std::vector<std::vector<std::uint8_t>> take_app_data() noexcept override {
        if (bus_ == nullptr) return {};
        return bus_->take(index_);
    }

    bool supports_app_data() const noexcept override { return true; }

private:
    AppDataBus* bus_ = nullptr;
    int index_ = 0;
    nd::Fingerprint fingerprint_{"sha-256", {}, {}, ""};
};

/**
 * @brief The factory that hands out the fake sessions.
 *
 * Every `create()` call attaches a new endpoint to the bus, so the two
 * engines of this test end up on opposite ends of the same bus.
 */
class FakeAppDataDtlsFactory final : public nd::IDtlsSessionFactory {
public:
    explicit FakeAppDataDtlsFactory(AppDataBus* bus) : bus_(bus) {}

    std::string_view id() const noexcept override { return "ctrl-fake-dtls"; }
    std::string_view display_name() const noexcept override {
        return "Fake DTLS session with an app-data seam (control channel test)";
    }

    std::unique_ptr<nd::IDtlsSession> create(const nd::DtlsConfig&) const override {
        return std::make_unique<FakeAppDataDtlsSession>(
            bus_, bus_ != nullptr ? bus_->attach() : 0);
    }

private:
    AppDataBus* bus_ = nullptr;
};

// ---------------------------------------------------------------------------
// The fake ICE transport — "connected", and nothing else
// ---------------------------------------------------------------------------

/**
 * @brief A fake ICE transport that reports "connected".
 *
 * The engine only drains its DTLS session once ICE has selected a pair,
 * so the fake has to say "connected" for the app-data pump to run.  It
 * carries no packets: the control plane does not travel over ICE in this
 * test — it travels over the DTLS record layer the fake session owns.
 */
class FakeConnectedIce final : public np::IICETransport {
public:
    const char* name() const noexcept override { return "ctrl-fake-ice"; }
    np::Status open() noexcept override { return np::kOk; }
    void close() noexcept override {}

    void set_callbacks(np::RecvCallback on_recv,
                       np::ErrorCallback on_error) noexcept override {
        on_recv_ = std::move(on_recv);
        on_error_ = std::move(on_error);
    }
    np::Status send(np::BufferView, np::Addr = {}) noexcept override {
        return np::kOk;
    }
    int recv() noexcept override { return 0; }
    np::Addr local_addr() const noexcept override { return {}; }
    np::Addr remote_addr() const noexcept override { return {}; }

    np::IceState state() const noexcept override { return np::IceState::Connected; }
    std::string local_ufrag() const noexcept override { return "ctrlufrag"; }
    std::string local_password() const noexcept override { return "ctrlpassword"; }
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

private:
    np::RecvCallback  on_recv_;
    np::ErrorCallback on_error_;
};

class FakeConnectedIceFactory final : public np::IICETransportFactory {
public:
    std::string_view id() const noexcept override { return "ctrl-fake-ice"; }
    std::string_view display_name() const noexcept override {
        return "Fake ICE (always connected, control channel test)";
    }
    np::IICETransport* create_ice() const override { return new FakeConnectedIce(); }
};

// ---------------------------------------------------------------------------
// A DTLS backend that is connected but **cannot** carry app data
// ---------------------------------------------------------------------------

/**
 * @brief A DTLS session that is connected but has no app-data seam.
 *
 * This is the shape of a backend that inherits the seam's default
 * `send_app_data()`: the default returns `kErrNotReady` and does
 * nothing else, so the backend is perfectly usable for the handshake
 * and the keying material, but it cannot carry an application-data
 * record.
 */
class FakeNoAppDataDtlsSession final : public nd::IDtlsSession {
public:
    // ---- The seam-only methods -------------------------------------------
    void set_role(nd::Role) noexcept override {}
    void set_peer_fingerprint(std::span<const std::uint8_t>) noexcept override {}
    void start() noexcept override {}
    void pump() noexcept override {}
    void on_handshake_complete(OnCompleteCb) noexcept override {}
    np::Status export_srtp_key_material(std::span<std::uint8_t, 60>) noexcept override {
        return np::kErrNotReady;
    }

    // ---- The engine-facing methods ---------------------------------------
    nimrtc::core::Result<void> open() noexcept override {
        return nimrtc::core::Result<void>::make_ok();
    }
    void set_role(nd::DtlsRole) noexcept override {}
    void set_peer_fingerprint(std::string, std::vector<std::uint8_t>) noexcept override {}
    std::size_t feed_inbound(std::span<const std::uint8_t>,
                             const nd::DtlsAddr&) noexcept override {
        return 0;
    }
    std::vector<nd::DtlsRecord> take_outbound() noexcept override { return {}; }
    void tick() noexcept override {}
    nd::DtlsState state() const noexcept override { return nd::DtlsState::Connected; }
    bool is_connected() const noexcept override { return true; }
    const nd::Fingerprint& local_fingerprint() const noexcept override {
        return fingerprint_;
    }
    std::optional<nd::SrtpKeyingMaterial>
    srtp_keying_material() const noexcept override {
        return std::nullopt;
    }

    // Note: `send_app_data` / `take_app_data` / `supports_app_data` are
    // **not** overridden — the point of this fake is to be the default.

private:
    nd::Fingerprint fingerprint_{"sha-256", {}, {}, ""};
};

class FakeNoAppDataDtlsFactory final : public nd::IDtlsSessionFactory {
public:
    std::string_view id() const noexcept override { return "ctrl-fake-no-appdata-dtls"; }
    std::string_view display_name() const noexcept override {
        return "Fake DTLS session without an app-data seam";
    }
    std::unique_ptr<nd::IDtlsSession> create(const nd::DtlsConfig&) const override {
        return std::make_unique<FakeNoAppDataDtlsSession>();
    }
};

// ---------------------------------------------------------------------------
// The fixture
// ---------------------------------------------------------------------------

class EngineControlChannel : public ::testing::Test {
protected:
    /**
     * @brief The shared app-data bus.
     *
     * It is a **static** member on purpose: the DTLS factory is
     * registered once for the whole suite (the registry keeps the
     * pointer for the lifetime of the process), so the bus it points
     * at has to outlive every individual test.
     */
    static AppDataBus bus;

    static void SetUpTestSuite() {
        nimrtc::core::register_all_default_plugins();

        static FakeConnectedIceFactory ice;
        PluginRegistry::instance().register_ice_transport(ice.id(), &ice);

        static FakeAppDataDtlsFactory dtls(&bus);
        PluginRegistry::instance().register_dtls_session(dtls.id(), &dtls);

        // The second DTLS backend: connected, but without an app-data
        // seam.  It is what a backend that inherits the seam's default
        // `send_app_data()` looks like to the engine.
        static FakeNoAppDataDtlsFactory no_appdata;
        PluginRegistry::instance().register_dtls_session(no_appdata.id(),
                                                         &no_appdata);
    }

    void SetUp() override { bus.reset(); }

    /**
     * @brief The engine configuration both engines use.
     *
     * Note what is **not** here: `datachannel_backend` stays empty and
     * `control_channel_transport` stays at its default
     * (`kDtlsAppData`).  The whole point of the test is that the G1 path
     * works with **no DataChannel backend configured at all**.
     */
    static EngineConfig make_config() {
        EngineConfig cfg;
        cfg.transport_name  = "ctrl-fake-ice";
        cfg.dtls_name       = "ctrl-fake-dtls";
        cfg.stun_server_host.clear();
        // The control plane is what this test is about; everything else
        // stays off so the test exercises the control path and nothing
        // else.
        cfg.control_channel_name = "control-channel";
        cfg.control_channel_transport =
            np::ControlChannelTransport::kDtlsAppData;
        cfg.video_capture_name.clear();
        cfg.video_capture_pump = false;
        return cfg;
    }
};

AppDataBus EngineControlChannel::bus;

// ---------------------------------------------------------------------------
// The registry seam
// ---------------------------------------------------------------------------

TEST_F(EngineControlChannel, TheChannelIsResolvedThroughTheRegistry) {
    // The built-in channel registers under "control-channel" through the
    // `rd_input` module's registrar — the engine never names the module.
    ASSERT_NE(PluginRegistry::instance().get_control_channel("control-channel"),
              nullptr);

    EngineConfig cfg = make_config();
    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);

    // The channel is live: its counters are readable and start at zero.
    const auto stats = engine.control_channel_stats();
    EXPECT_EQ(stats.messages_sent, 0u);
    EXPECT_EQ(stats.messages_received, 0u);

    engine.close();
}

TEST_F(EngineControlChannel, AnUnknownChannelIdIsAHardError) {
    EngineConfig cfg = make_config();
    cfg.control_channel_name = "no-such-control-channel";

    NimRTCEngine engine(cfg);
    std::uint32_t err = 0;
    engine.set_on_error([&err](std::uint32_t code, std::string_view) {
        err = code;
    });

    EXPECT_NE(engine.open(), 0u)
        << "an unknown control-channel id must not silently fall back to "
           "another backend";
    EXPECT_NE(err, 0u);
}

// ---------------------------------------------------------------------------
// The capability the app-data seam needs
// ---------------------------------------------------------------------------

// The control channel must not be handed a transport that cannot carry
// it.
//
// The engine used to answer "does this session have the DTLS app-data
// seam?" with "is there a DTLS session at all?" — and every backend
// passes that, including the ones that inherit the default
// `send_app_data()` and drop what they are given.  The result was a
// control channel that resolved, framed the host's messages, handed
// them to the sink, and lost every one of them: the failure was
// silent, and it was silent *only* because the capability was never
// asked for.
//
// The fix makes it an explicit error at open() time, which is the same
// shape as the two errors the resolve step already raises (an unknown
// channel id, a raw-UDP path the session does not have).
TEST_F(EngineControlChannel, ADtlsBackendThatCannotCarryAppDataIsAHardError) {
    EngineConfig cfg = make_config();
    cfg.dtls_name = "ctrl-fake-no-appdata-dtls";

    NimRTCEngine engine(cfg);
    std::uint32_t err = 0;
    std::string message;
    engine.set_on_error([&](std::uint32_t code, std::string_view text) {
        err = code;
        message = std::string(text);
    });

    EXPECT_NE(engine.open(), 0u)
        << "a control channel on a DTLS backend that cannot carry "
           "application-data records must fail at open() time, not open "
           "and silently drop every message";
    EXPECT_NE(err, 0u);
    EXPECT_NE(message.find("application-data"), std::string::npos)
        << "the error must name the missing capability, got: " << message;

    engine.close();
}

// ---------------------------------------------------------------------------
// The capability and the implementation must agree
// ---------------------------------------------------------------------------

// The seam's capability query defaults to "no", and the engine now asks
// it before handing a host the DTLS app-data transport.  A backend that
// **implements** the seam but does not declare the capability therefore
// gets reported as unable to carry app data — and the engine refuses to
// open, with a message that points at the wrong thing entirely
// ("this backend cannot carry application-data records") when in fact
// the backend carries app data perfectly well.
//
// That is exactly what happened to the QoE suite's fake session: it had
// delivered app data to the bus all along, and the 15 QoE cases that
// ride the app-data control transport all went red on the capability
// check.  The declaration and the implementation have to move together,
// so the capability must be **derived from the implementation**, not
// remembered alongside it.
//
// The check below is what keeps the two in step for the *fake* backends
// in this file: a backend that overrides `send_app_data` must override
// `supports_app_data` too.  The same audit over the production backends
// lives in the DTLS module's own test; what matters here is that the
// fake that the rest of this file rides on **can** carry app data —
// because the whole point of the fixture is a working G1 round trip.
TEST_F(EngineControlChannel, TheAppDataCapableFakeDeclaresTheCapability) {
    FakeAppDataDtlsSession session(nullptr, 0);

    EXPECT_TRUE(session.supports_app_data())
        << "this fake implements the app-data seam (send_app_data delivers "
           "to the bus), so it must declare the capability — otherwise the "
           "engine refuses to open the control channel and every test that "
           "rides the G1 transport fails";
}

// ---------------------------------------------------------------------------
// The G1 round trip
// ---------------------------------------------------------------------------

TEST_F(EngineControlChannel, TwoEnginesExchangeControlMessages) {
    NimRTCEngine a(make_config());
    NimRTCEngine b(make_config());
    ASSERT_EQ(a.open(), 0u) << "the first engine must open";
    ASSERT_EQ(b.open(), 0u) << "the second engine must open";

    // ---- The receiver's callback ----------------------------------------
    //
    // The callback fires on the engine's thread with one **whole**
    // message; the test copies the bytes out (the span is only valid for
    // the duration of the call).
    std::vector<std::vector<std::uint8_t>> received;
    b.set_on_control_message(
        [&received](std::span<const std::uint8_t> message) {
            received.emplace_back(message.begin(), message.end());
        });

    // ---- Send one input event -------------------------------------------
    //
    // The payload is the `rd_input` codec's output — the engine treats
    // it as opaque bytes, and the far side decodes it with the same
    // codec.
    ri::InputEvent event = ri::make_mouse_button(ri::MouseButton::kLeft,
                                                  ri::ButtonAction::kDown,
                                                  120, 240);
    event.timestamp_us = 987654u;
    event.ref_frame = 4242u;

    ri::EncodeOptions encode_options;
    encode_options.include_timestamp = true;
    encode_options.include_ref_frame = true;

    const auto encoded = ri::encode_event(event, encode_options);
    ASSERT_TRUE(encoded.ok()) << encoded.error().message();

    ASSERT_EQ(a.send_control_message(
                  std::span<const std::uint8_t>(encoded.value().data(),
                                                encoded.value().size())),
              np::kOk);

    // ---- Deliver it ------------------------------------------------------
    //
    // The inbound path is the engine's own tick: it drains the DTLS
    // session's app data, feeds the control channel (which reassembles
    // the message) and delivers it to the host's callback.
    for (int i = 0; i < 5; ++i) b.tick();

    ASSERT_EQ(received.size(), 1u)
        << "the control message must arrive at the far engine as ONE whole "
           "message";

    // ---- Decode it -------------------------------------------------------
    const auto decoded = ri::decode_event(
        core::ByteSpan{received[0].data(), received[0].size()});
    ASSERT_TRUE(decoded.ok()) << decoded.error().message();

    EXPECT_EQ(decoded.value().type, ri::InputEventType::kMouseButton);
    EXPECT_EQ(decoded.value().button, ri::MouseButton::kLeft);
    EXPECT_EQ(decoded.value().button_action, ri::ButtonAction::kDown);
    EXPECT_EQ(decoded.value().x, 120);
    EXPECT_EQ(decoded.value().y, 240);
    EXPECT_EQ(decoded.value().timestamp_us, 987654u);
    // The G5 binding survived the round trip.
    ASSERT_TRUE(decoded.value().ref_frame.has_value());
    EXPECT_EQ(*decoded.value().ref_frame, 4242u);

    // ---- The counters ----------------------------------------------------
    const auto a_stats = a.control_channel_stats();
    EXPECT_EQ(a_stats.messages_sent, 1u);
    EXPECT_EQ(a_stats.bytes_sent, encoded.value().size());

    const auto b_stats = b.control_channel_stats();
    EXPECT_EQ(b_stats.messages_received, 1u);
    EXPECT_EQ(b_stats.bytes_received, encoded.value().size());
    EXPECT_EQ(b_stats.malformed_received, 0u);
    EXPECT_EQ(b_stats.oversized_received, 0u);
    // The receive queue is bounded (2026-12-31 review, S1): a healthy
    // single-message path never reaches the ceiling.
    EXPECT_EQ(b_stats.inbound_dropped, 0u);

    a.close();
    b.close();
}

TEST_F(EngineControlChannel, SeveralMessagesInOneRecordAreAllDelivered) {
    NimRTCEngine a(make_config());
    NimRTCEngine b(make_config());
    ASSERT_EQ(a.open(), 0u);
    ASSERT_EQ(b.open(), 0u);

    std::vector<std::vector<std::uint8_t>> received;
    b.set_on_control_message(
        [&received](std::span<const std::uint8_t> message) {
            received.emplace_back(message.begin(), message.end());
        });

    // Three messages back to back.  The DTLS record layer may pack them
    // into one record; the channel's framing is what keeps them
    // separate.
    for (int i = 0; i < 3; ++i) {
        ri::InputEvent event = ri::make_mouse_move(i + 1, -(i + 1));
        const auto encoded = ri::encode_event(event);
        ASSERT_TRUE(encoded.ok());
        ASSERT_EQ(a.send_control_message(
                      std::span<const std::uint8_t>(encoded.value().data(),
                                                    encoded.value().size())),
                  np::kOk);
    }

    for (int i = 0; i < 5; ++i) b.tick();

    ASSERT_EQ(received.size(), 3u);
    for (int i = 0; i < 3; ++i) {
        const auto decoded = ri::decode_event(
            core::ByteSpan{received[static_cast<std::size_t>(i)].data(),
                           received[static_cast<std::size_t>(i)].size()});
        ASSERT_TRUE(decoded.ok()) << decoded.error().message();
        EXPECT_EQ(decoded.value().dx, i + 1);
        EXPECT_EQ(decoded.value().dy, -(i + 1));
    }

    a.close();
    b.close();
}

// ---------------------------------------------------------------------------
// G6 — the heartbeat
// ---------------------------------------------------------------------------

TEST_F(EngineControlChannel, TheHeartbeatIsCountedOnBothSides) {
    NimRTCEngine a(make_config());
    NimRTCEngine b(make_config());
    ASSERT_EQ(a.open(), 0u);
    ASSERT_EQ(b.open(), 0u);

    ASSERT_EQ(a.send_control_heartbeat(), np::kOk);
    for (int i = 0; i < 5; ++i) b.tick();

    // The engine counts the heartbeats it sent and the ones it received,
    // and publishes the instant of the last inbound heartbeat — the
    // dead-man watchdog (plan G6) consumes exactly that.
    const auto a_stats = a.control_channel_stats();
    EXPECT_EQ(a_stats.heartbeats_sent, 1u);

    const auto b_stats = b.control_channel_stats();
    EXPECT_EQ(b_stats.heartbeats_received, 1u);
    EXPECT_TRUE(b.last_control_heartbeat_us().has_value())
        << "the receiver must publish the instant of the last heartbeat";

    a.close();
    b.close();
}

// ---------------------------------------------------------------------------
// The disabled plane
// ---------------------------------------------------------------------------

TEST_F(EngineControlChannel, AnEmptyChannelNameDisablesTheControlPlane) {
    EngineConfig cfg = make_config();
    cfg.control_channel_name.clear();

    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);

    // The plane is off, so the API reports "not ready" rather than
    // silently dropping the message.
    const std::uint8_t payload[] = {0x01, 0x02};
    EXPECT_EQ(engine.send_control_message(
                  std::span<const std::uint8_t>(payload, sizeof(payload))),
              np::kErrNotReady);

    engine.close();
}

// ---------------------------------------------------------------------------
// G3 (v1.5, p3-webtransport-pr) — the control plane on a DataChannel
// ---------------------------------------------------------------------------

/**
 * @brief A data channel that loops its sends straight back to itself.
 *
 * The loopback is **synchronous**, which is the hardest case for the
 * control plane: `send()` is called from inside `flush_control_channel()`
 * while the engine holds the control channel's lock, so an inbound
 * callback that fed the framing directly would take the same
 * non-recursive lock twice and deadlock.  The engine parks the inbound
 * bytes instead and feeds them on the tick.
 */
class LoopbackDataChannel final : public np::IDataChannel {
public:
    const char* name() const noexcept override { return "loopback-ctl-dc"; }
    np::Status open() noexcept override { return np::kOk; }
    void close() noexcept override {}

    void open(const np::DataChannelConfig& cfg) override { last_cfg_ = cfg; }

    void send(np::BufferView data) override {
        sent_.fetch_add(1, std::memory_order_relaxed);
        if (!on_msg_) return;
        // The peer's bytes arrive while the sender is still on the stack.
        on_msg_(np::BufferView{data.data(), data.size()});
    }

    void set_on_message(np::DataMessageCallback cb) noexcept override {
        on_msg_ = std::move(cb);
    }
    void set_on_state(np::DataChannelStateCallback cb) noexcept override {
        on_state_ = std::move(cb);
    }

    np::DataChannelStats stats() const noexcept override {
        np::DataChannelStats out;
        out.messages_sent = sent_.load(std::memory_order_relaxed);
        return out;
    }

    np::DataChannelConfig last_cfg_{};

private:
    std::atomic<std::uint64_t> sent_{0};
    np::DataMessageCallback on_msg_;
    np::DataChannelStateCallback on_state_;
};

class LoopbackDataChannelFactory final : public np::IDataChannelFactory {
public:
    std::string_view id() const noexcept override { return "loopback-ctl-dc"; }
    std::string_view display_name() const noexcept override {
        return "Loopback data channel (control-plane test)";
    }
    np::IDataChannel* create() const override {
        auto* instance = new LoopbackDataChannel();
        created_.push_back(instance);
        return instance;
    }
    static std::vector<LoopbackDataChannel*> created_;
};

std::vector<LoopbackDataChannel*> LoopbackDataChannelFactory::created_{};

TEST_F(EngineControlChannel, TheDataChannelControlTransportIsSelectable) {
    static LoopbackDataChannelFactory factory;
    PluginRegistry::instance().register_datachannel(factory.id(), &factory);
    LoopbackDataChannelFactory::created_.clear();

    EngineConfig cfg = make_config();
    cfg.datachannel_backend = "";
    cfg.datachannel_name = "loopback-ctl-dc";
    cfg.control_channel_transport = np::ControlChannelTransport::kDataChannel;

    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);
    EXPECT_EQ(engine.control_channel_transport(),
              np::ControlChannelTransport::kDataChannel)
        << "a host that asked for the DataChannel transport must get it "
           "reported back, not a silent downgrade";

    engine.close();
}

TEST_F(EngineControlChannel, ADataChannelControlRequestWithoutABackendIsAHardError) {
    EngineConfig cfg = make_config();
    cfg.datachannel_backend.clear();
    cfg.datachannel_name.clear();  // no data-channel backend at all
    cfg.control_channel_transport = np::ControlChannelTransport::kDataChannel;

    NimRTCEngine engine(cfg);
    std::uint32_t err = 0;
    engine.set_on_error([&err](std::uint32_t code, std::string_view) {
        err = code;
    });

    EXPECT_NE(engine.open(), 0u)
        << "the DataChannel transport cannot exist without a backend";
    EXPECT_NE(err, 0u);
}

TEST_F(EngineControlChannel, TheControlPlaneCarriesMessagesOverADataChannel) {
    static LoopbackDataChannelFactory factory;
    PluginRegistry::instance().register_datachannel(factory.id(), &factory);
    LoopbackDataChannelFactory::created_.clear();

    EngineConfig cfg = make_config();
    cfg.datachannel_backend = "";
    cfg.datachannel_name = "loopback-ctl-dc";
    cfg.control_channel_transport = np::ControlChannelTransport::kDataChannel;

    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);

    std::vector<std::vector<std::uint8_t>> received;
    engine.set_on_control_message(
        [&received](std::span<const std::uint8_t> message) {
            received.emplace_back(message.begin(), message.end());
        });

    const std::uint8_t payload[] = {0x11, 0x22, 0x33};
    ASSERT_EQ(engine.send_control_message(
                  std::span<const std::uint8_t>(payload, sizeof(payload))),
              np::kOk);

    // The inbound bytes were parked during the send (the loopback is
    // synchronous); the tick feeds them into the framing and delivers
    // the whole message.  A deadlock here would hang the test, which is
    // the point of the synchronous loopback.
    for (int i = 0; i < 5; ++i) engine.tick();

    ASSERT_EQ(received.size(), 1u)
        << "the control message must survive the DataChannel round trip";
    EXPECT_EQ(received[0], std::vector<std::uint8_t>(payload, payload + 3));

    engine.close();
}

TEST_F(EngineControlChannel, TheControlDataChannelHonoursItsTtlAndReliability) {
    static LoopbackDataChannelFactory factory;
    PluginRegistry::instance().register_datachannel(factory.id(), &factory);
    LoopbackDataChannelFactory::created_.clear();

    EngineConfig cfg = make_config();
    cfg.datachannel_backend = "";
    cfg.datachannel_name = "loopback-ctl-dc";
    cfg.control_channel_transport = np::ControlChannelTransport::kDataChannel;
    cfg.control_channel_reliability = np::DataChannelReliability::kPartialReliableTTL;
    cfg.control_channel_max_packet_lifetime_ms = 25;

    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);

    const std::uint8_t payload[] = {0x44};
    ASSERT_EQ(engine.send_control_message(
                  std::span<const std::uint8_t>(payload, sizeof(payload))),
              np::kOk);

    ASSERT_FALSE(LoopbackDataChannelFactory::created_.empty());
    const auto& ch_cfg = LoopbackDataChannelFactory::created_[0]->last_cfg_;
    EXPECT_EQ(ch_cfg.max_packet_lifetime_ms, 25u)
        << "the control plane's TTL must reach its channel";
    EXPECT_EQ(ch_cfg.reliability, np::DataChannelReliability::kPartialReliableTTL);

    engine.close();
}

// ---------------------------------------------------------------------------
// G2 — the control plane on its own transport
// ---------------------------------------------------------------------------

TEST_F(EngineControlChannel, TheRawUdpControlTransportIsSelectedWhenTheSessionHasOne) {
    // The "agent-gateway" strategy is the shape the remote-desktop
    // profile uses: browser interop for the media plane **plus** a
    // high-frequency control plane, which the CapabilitySelector turns
    // into a *separate* `raw-udp-arq` control stack (Selector §5.3
    // rule 1b).  That stack is what gives the control plane its own
    // 5-tuple and therefore its own congestion-control domain.
    EngineConfig cfg = make_config();
    cfg.transport_strategy_name = "agent-gateway";
    cfg.control_channel_transport = np::ControlChannelTransport::kRawUdp;

    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u) << "the session must open with a control stack";

    // The session really did build the separate control stack.
    const auto view = engine.transport_strategy_session();
    EXPECT_EQ(view.control_factory_id, "raw-udp-arq")
        << "the control plane must be on its own stack";

    // And the control channel resolved onto the raw-UDP path — not onto
    // the media stack's DTLS session.
    EXPECT_EQ(engine.control_channel_transport(),
              np::ControlChannelTransport::kRawUdp);

    engine.close();
}

TEST_F(EngineControlChannel, ARawUdpRequestWithoutAControlStackIsAHardError) {
    // The "browser-call" strategy has **no** control stack (Selector
    // rule 1), so asking for the raw-UDP control transport cannot be
    // honoured.  That is a hard error, not a silent downgrade to the
    // DTLS app-data seam: a host that asked for G2's separate
    // congestion-control domain must be told when it did not get one.
    EngineConfig cfg = make_config();
    cfg.transport_strategy_name = "browser-call";
    cfg.control_channel_transport = np::ControlChannelTransport::kRawUdp;

    NimRTCEngine engine(cfg);
    std::uint32_t err = 0;
    engine.set_on_error([&err](std::uint32_t code, std::string_view) {
        err = code;
    });

    EXPECT_NE(engine.open(), 0u);
    EXPECT_NE(err, 0u);
}

TEST_F(EngineControlChannel,
       TwoEnginesExchangeControlMessagesOverTheRawUdpControlPath) {
    // ---- What this test proves -------------------------------------------
    //
    // The G2 control plane is **structurally** present in the engine (the
    // test above proves the selection), but the structural presence says
    // nothing about the *behaviour*.  This test is the behavioural half:
    //
    //   1. two engines negotiate over the **real** SDP exchange, and the
    //      control endpoint travels in it (`a=x-nimrtc-control:<host:port>`)
    //      — so neither side has to guess where to send;
    //   2. the control plane's bytes travel over **real UDP sockets** (the
    //      control stack's own ARQ session), not over the in-process bus
    //      the G1 test above uses;
    //   3. a message sent by one engine arrives at the other one, **whole**,
    //      and decodes back to the event that was encoded.
    //
    // The transport is the "agent-gateway" shape (the remote-desktop
    // profile's shape): browser interop for the media plane plus a
    // separate `raw-udp-arq` control stack.
    EngineConfig cfg = make_config();
    cfg.transport_strategy_name = "agent-gateway";
    cfg.control_channel_transport = np::ControlChannelTransport::kRawUdp;

    NimRTCEngine a(cfg);
    NimRTCEngine b(cfg);
    ASSERT_EQ(a.open(), 0u) << "the first engine must open";
    ASSERT_EQ(b.open(), 0u) << "the second engine must open";

    // ---- The receiver's callback ----------------------------------------
    std::vector<std::vector<std::uint8_t>> received;
    b.set_on_control_message(
        [&received](std::span<const std::uint8_t> message) {
            received.emplace_back(message.begin(), message.end());
        });

    // ---- The SDP exchange -----------------------------------------------
    //
    // The offer carries the offerer's control endpoint; the answer carries
    // the answerer's.  Each side reads the peer's endpoint out of the
    // description and points its own control path at it — that is what
    // makes the session *bidirectional*.
    const std::string offer = a.create_offer();
    ASSERT_FALSE(offer.empty()) << "the offer must be produced";
    EXPECT_NE(offer.find("a=x-nimrtc-control:"), std::string::npos)
        << "the offer must advertise the control endpoint; otherwise the "
           "peer has no way to learn where the control plane lives";

    const auto answer = b.process_remote_sdp(offer);
    ASSERT_TRUE(answer.has_value()) << "the answer must be produced";
    EXPECT_NE(answer->find("a=x-nimrtc-control:"), std::string::npos)
        << "the answer must advertise the control endpoint too, so the "
           "offerer's control path is not one-way";

    const auto applied = a.process_remote_sdp(*answer);
    ASSERT_TRUE(applied.has_value())
        << "the offerer must accept the answer (an answer to our own offer "
           "must not be answered again)";

    // ---- Send one input event -------------------------------------------
    ri::InputEvent event = ri::make_mouse_button(ri::MouseButton::kRight,
                                                  ri::ButtonAction::kDown,
                                                  640, 360);
    event.timestamp_us = 424242u;
    event.ref_frame = 77u;

    ri::EncodeOptions encode_options;
    encode_options.include_timestamp = true;
    encode_options.include_ref_frame = true;

    const auto encoded = ri::encode_event(event, encode_options);
    ASSERT_TRUE(encoded.ok()) << encoded.error().message();

    ASSERT_EQ(a.send_control_message(
                  std::span<const std::uint8_t>(encoded.value().data(),
                                                encoded.value().size())),
              np::kOk);

    // ---- Deliver it ------------------------------------------------------
    //
    // The inbound path is the engine's own tick: it pumps the control
    // stack's ARQ receive queue (plan G2), which fires the receive
    // callback, which feeds the control channel, which reassembles the
    // message and queues it for the host's callback.
    //
    // A real socket needs real time: the ARQ session's own recv thread
    // has to wake up and the tick has to drain the queue afterwards, so
    // the wait is a bounded poll rather than a fixed number of ticks.
    for (int i = 0; i < 200 && received.empty(); ++i) {
        b.tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    ASSERT_EQ(received.size(), 1u)
        << "the control message must arrive at the far engine as ONE whole "
           "message, over the real UDP control path";

    // ---- Decode it -------------------------------------------------------
    const auto decoded = ri::decode_event(
        core::ByteSpan{received[0].data(), received[0].size()});
    ASSERT_TRUE(decoded.ok()) << decoded.error().message();

    EXPECT_EQ(decoded.value().type, ri::InputEventType::kMouseButton);
    EXPECT_EQ(decoded.value().button, ri::MouseButton::kRight);
    EXPECT_EQ(decoded.value().button_action, ri::ButtonAction::kDown);
    EXPECT_EQ(decoded.value().x, 640);
    EXPECT_EQ(decoded.value().y, 360);
    EXPECT_EQ(decoded.value().timestamp_us, 424242u);
    ASSERT_TRUE(decoded.value().ref_frame.has_value());
    EXPECT_EQ(*decoded.value().ref_frame, 77u);

    // ---- The counters ----------------------------------------------------
    const auto a_stats = a.control_channel_stats();
    EXPECT_EQ(a_stats.messages_sent, 1u);
    EXPECT_EQ(a_stats.bytes_sent, encoded.value().size());

    const auto b_stats = b.control_channel_stats();
    EXPECT_EQ(b_stats.messages_received, 1u);
    EXPECT_EQ(b_stats.bytes_received, encoded.value().size());
    EXPECT_EQ(b_stats.malformed_received, 0u);
    EXPECT_EQ(b_stats.oversized_received, 0u);
    // The receive queue is bounded (2026-12-31 review, S1): a healthy
    // single-message path never reaches the ceiling.
    EXPECT_EQ(b_stats.inbound_dropped, 0u);

    a.close();
    b.close();
}

// ---------------------------------------------------------------------------
// G5 — the engine's half of the input <-> frame binding
// ---------------------------------------------------------------------------

TEST_F(EngineControlChannel, TheRefFrameAccessorIsEmptyUntilAFrameIsShown) {
    NimRTCEngine engine(make_config());
    ASSERT_EQ(engine.open(), 0u);

    // Nothing has been displayed yet, so there is no frame for an input
    // event to name.  The binder treats this as "leave the event
    // un-stamped", not as an error.
    EXPECT_FALSE(engine.last_displayed_ref_frame_id().has_value());

    engine.close();
}

// ---------------------------------------------------------------------------
// p3-cmd-frame-api (v1.5) -- the engine-side command binding
// ---------------------------------------------------------------------------

TEST_F(EngineControlChannel, TheEngineEntryAgreesWithTheManualBinder) {
    NimRTCEngine engine(make_config());
    ASSERT_EQ(engine.open(), 0u);

    // The manual path (module binder over the engine accessor) and the
    // engine's own entry resolve the same frame: both go through
    // `last_displayed_ref_frame_id()`, which is the point of moving the
    // resolution into the engine rather than re-deriving it per host.
    ri::RefFrameBinder binder{[&engine] {
        return engine.last_displayed_ref_frame_id();
    }};

    // Before any frame is shown there is nothing to bind, and the binding
    // says so instead of inventing an id.
    const auto manual = binder.current();
    EXPECT_FALSE(manual.has_value());

    const auto bound = engine.current_command_frame();
    EXPECT_FALSE(bound.has_ref_frame);
    EXPECT_EQ(bound.ref_frame_id, 0u);
    EXPECT_EQ(bound.capture_ts_us, 0);
    EXPECT_EQ(bound.age_us, 0);

    // A recorded mapping alone is not a displayed frame: the binding names
    // what the operator *saw*, so it stays empty until the render path
    // writes a displayed-frame record.
    engine.record_video_ref_frame(77u, 1'000'000);
    EXPECT_FALSE(engine.current_command_frame().has_ref_frame);
    EXPECT_FALSE(binder.current().has_value())
        << "the manual path and the engine entry must agree, empty or not";

    engine.close();
}

TEST_F(EngineControlChannel, TheCommandEntryStartsAndBoundsTheLatencyMeasurement) {
    NimRTCEngine a(make_config());
    NimRTCEngine b(make_config());
    ASSERT_EQ(a.open(), 0u);
    ASSERT_EQ(b.open(), 0u);

    const std::uint8_t payload[] = {0x11};
    ASSERT_EQ(a.send_control_command(
                  std::span<const std::uint8_t>(payload, sizeof(payload))),
              np::kOk);

    // Nothing was displayed, so the command waits for the next frame --
    // it is counted as pending, not as paired.
    auto skew = a.stats().command_frame_skew;
    EXPECT_EQ(skew.pending_count, 1u);
    EXPECT_EQ(skew.paired_count, 0u);
    EXPECT_EQ(skew.dropped_count, 0u);

    // The pending set is bounded: driving more commands than the bound
    // forgets -- and counts -- the oldest instead of growing forever.
    for (std::size_t i = 0; i < 300; ++i) {
        ASSERT_EQ(a.send_control_command(
                      std::span<const std::uint8_t>(payload, sizeof(payload))),
                  np::kOk);
    }
    skew = a.stats().command_frame_skew;
    EXPECT_LE(skew.pending_count, 256u) << "the pending set must stay bounded";
    EXPECT_GT(skew.dropped_count, 0u) << "the forgotten commands must be counted";

    // The session reset forgets the measurement: a command from this
    // session must not be paired with a frame from the next one.
    a.close();
    EXPECT_EQ(a.stats().command_frame_skew.pending_count, 0u);

    b.close();
}

TEST_F(EngineControlChannel, TheCommandEntrySendsAndStartsTheLatencyMeasurement) {
    NimRTCEngine a(make_config());
    NimRTCEngine b(make_config());
    ASSERT_EQ(a.open(), 0u);
    ASSERT_EQ(b.open(), 0u);

    std::vector<std::vector<std::uint8_t>> received;
    b.set_on_control_message(
        [&received](std::span<const std::uint8_t> message) {
            received.emplace_back(message.begin(), message.end());
        });

    const std::uint8_t payload[] = {0x0a, 0x0b, 0x0c};
    ASSERT_EQ(a.send_control_command(
                  std::span<const std::uint8_t>(payload, sizeof(payload))),
              np::kOk);

    for (int i = 0; i < 5; ++i) b.tick();
    ASSERT_EQ(received.size(), 1u) << "the command must reach the far engine";
    EXPECT_EQ(received[0], std::vector<std::uint8_t>(payload, payload + 3));

    // The command went out with no frame to name (nothing was displayed),
    // so it waits for the next displayed frame -- and it is counted as
    // waiting, not as paired.
    const auto stats = a.stats();
    EXPECT_EQ(stats.command_frame_skew.pending_count, 1u);
    EXPECT_EQ(stats.command_frame_skew.paired_count, 0u);

    a.close();
    b.close();
}

TEST_F(EngineControlChannel, ARefusedCommandIsNotMeasured) {
    EngineConfig cfg = make_config();
    cfg.control_channel_name.clear();   // the plane is off

    NimRTCEngine engine(cfg);
    ASSERT_EQ(engine.open(), 0u);

    const std::uint8_t payload[] = {0x01};
    EXPECT_EQ(engine.send_control_command(
                  std::span<const std::uint8_t>(payload, sizeof(payload))),
              np::kErrNotReady);

    // A command that never reached the peer cannot be reflected by a
    // frame, so it must not sit in the pending set.
    const auto stats = engine.stats();
    EXPECT_EQ(stats.command_frame_skew.pending_count, 0u);

    engine.close();
}

}  // namespace
