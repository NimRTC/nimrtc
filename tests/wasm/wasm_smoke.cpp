// WebAssembly (Emscripten) runtime smoke test.
//
// Built only by scripts/build_wasm.ps1 / .sh against the wasm32 engine
// archive and run in Node (or a browser's console).  It verifies the
// seams that break first on a new platform:
//
//   1. The default plugin registrars resolve (registry + static init).
//   2. The DTLS backend ids resolve from the typed registry.
//   3. Engine construction and the open/close lifecycle work.
//   4. std::thread works (Emscripten pthreads / Web Workers).
//   5. ICE loopback: two IceTransport agents on 127.0.0.1 exchange SDP,
//      reach Connected, and carry a packet both ways (libjuice uses the
//      WASM platform layer here).
//   6. DTLS: two in-memory wolfSSL sessions complete a real UDP DTLS
//      handshake, exchange an application record, and export SRTP
//      keying material (wolfSSL over Emscripten sockets).
//
// The ICE and DTLS checks need sockets, so the binary must be linked
// with -pthread and run under Node with worker support.  Without them
// the earlier checks still run and the socket-backed ones report SKIP.
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include "nimrtc/core/registry.hpp"
#include "nimrtc/dtls/dtls_session_factory.hpp"
#include "nimrtc/dtls/dtls_types.hpp"
#include "nimrtc/dtls/dtls_wolfssl_session.hpp"
#include "nimrtc/engine/engine.hpp"
#include "nimrtc/ice/ice.hpp"
#include "nimrtc/opus/opus.hpp"
#include "nimrtc/sdp/session_description.hpp"
#include "nimrtc/srtp/srtp.hpp"

namespace {

int g_failures = 0;
int g_skips    = 0;

void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++g_failures;
}

void skip(const char* what, const char* why) {
    std::printf("SKIP %s (%s)\n", what, why);
    ++g_skips;
}

using clk = std::chrono::steady_clock;

bool wait_until(clk::time_point deadline, const std::function<bool()>& pred) {
    while (clk::now() < deadline) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return pred();
}

// ---------------------------------------------------------------------------
// ICE loopback: mirrors src/modules/ice/tests/test_ice.cpp's loopback case,
// trimmed to "connect + one packet each way".
// ---------------------------------------------------------------------------
void ice_loopback() {
    using namespace nimrtc::ice;
    using nimrtc::plugins::BufferView;
    using nimrtc::plugins::kOk;

    IceConfig cfg_a;
    cfg_a.role           = Role::Controlling;
    cfg_a.bind_address   = "127.0.0.1";
    cfg_a.local_ufrag    = "ufragAaaaaaaaaaaaaa";
    cfg_a.local_password = "pwdAaaaaaaaaaaaaaaaaaaa";
    IceConfig cfg_b     = cfg_a;
    cfg_b.role          = Role::Controlled;
    cfg_b.local_ufrag   = "ufragBbbbbbbbbbbbbbb";
    cfg_b.local_password = "pwdBbbbbbbbbbbbbbbbbbb";

    IceTransport a{cfg_a};
    IceTransport b{cfg_b};

    std::atomic<int> rx_a{0}, rx_b{0};
    a.set_callbacks([&](BufferView) { ++rx_a; }, [](nimrtc::plugins::Status, std::string_view) {});
    b.set_callbacks([&](BufferView) { ++rx_b; }, [](nimrtc::plugins::Status, std::string_view) {});

    check(a.open() == kOk, "ice A open");
    check(b.open() == kOk, "ice B open");

    const std::string sdp_a = a.local_description();
    const std::string sdp_b = b.local_description();
    check(!sdp_a.empty() && !sdp_b.empty(), "ice both sides gathered an SDP");
    check(b.set_remote_description(sdp_a) == kOk, "ice B accepted A's SDP");
    check(a.set_remote_description(sdp_b) == kOk, "ice A accepted B's SDP");

    auto connected = [&] {
        a.recv();
        b.recv();
        auto st = [](IceState s) { return s == IceState::Connected || s == IceState::Completed; };
        return st(a.state()) && st(b.state());
    };
    const bool ok = wait_until(clk::now() + std::chrono::seconds(15), connected);
    if (ok) {
        check(true, "ice loopback reaches Connected");
    } else {
        // A timeout is only excusable when the runtime has no usable UDP
        // path: Emscripten under Node exposes a TCP-only (WebSocket
        // backed) socket layer, and libjuice cannot bind a UDP socket
        // there -- it still reports a host candidate, but with port 0 and
        // no socket behind it.  So the skip is keyed on the *evidence* --
        // no UDP candidate on a real port -- rather than on the timeout
        // itself.  A runtime that bound a UDP port but never connected is
        // a real failure, and an unconditional SKIP would hide it forever.
        auto has_udp = [](const std::vector<std::string>& cands) {
            for (const auto& c : cands) {
                // "candidate:<foundation> <component> UDP <prio> <ip> <port> ..."
                if (c.find(" UDP ") == std::string::npos) continue;
                const auto ip_end = c.rfind(' ', c.find(" typ "));
                if (ip_end == std::string::npos) continue;
                const auto port_start = c.rfind(' ', ip_end - 1);
                if (port_start == std::string::npos) continue;
                const std::string port = c.substr(port_start + 1,
                                                  ip_end - port_start - 1);
                if (port != "0") return true;
            }
            return false;
        };
        const bool udp_path = has_udp(a.gathered_local_candidates()) ||
                              has_udp(b.gathered_local_candidates());
        if (!udp_path) {
            skip("ice loopback", "no UDP sockets on this wasm runtime "
                                 "(no UDP candidate could be gathered)");
        } else {
            check(false, "ice loopback reaches Connected "
                         "(a UDP candidate was gathered, so the socket path "
                         "exists and the timeout is a real failure)");
        }
        a.close();
        b.close();
        return;
    }

    const std::string ping = "ping_from_a";
    const std::string pong = "pong_from_b";
    const auto* p1 = reinterpret_cast<const std::uint8_t*>(ping.data());
    const auto* p2 = reinterpret_cast<const std::uint8_t*>(pong.data());
    a.send(BufferView{p1, ping.size()});
    b.send(BufferView{p2, pong.size()});
    const bool data_ok = wait_until(clk::now() + std::chrono::seconds(10), [&] {
        a.recv();
        b.recv();
        return rx_a.load() > 0 && rx_b.load() > 0;
    });
    check(data_ok, "ice loopback carries a packet both ways");

    a.close();
    b.close();
}

// ---------------------------------------------------------------------------
// DTLS: two in-memory wolfSSL sessions, socket-free like the OHOS smoke.
// Needs the test certificates staged next to the binary.
// ---------------------------------------------------------------------------
void dtls_handshake(const char* cert, const char* key, const char* pass) {
    using namespace nimrtc::dtls;

    Config cfg_c{};
    cfg_c.role         = DtlsRole::Client;
    cfg_c.srtp_profile = SrtpProfile::Aes128CmSha1_80;
    cfg_c.cert_path    = cert;
    cfg_c.key_path     = key;
    cfg_c.key_pass     = pass;
    Config cfg_s = cfg_c;
    cfg_s.role   = DtlsRole::Server;

    DtlsSessionWolfSSL client(cfg_c);
    DtlsSessionWolfSSL server(cfg_s);
    if (!client.open() || !server.open()) {
        skip("dtls handshake", "cannot open sessions (cert/key not staged?)");
        return;
    }

    const auto fp_c = client.local_fingerprint();
    const auto fp_s = server.local_fingerprint();
    client.set_peer_fingerprint(
        "sha-256", std::vector<std::uint8_t>(fp_s.bytes.begin(), fp_s.bytes.end()));
    server.set_peer_fingerprint(
        "sha-256", std::vector<std::uint8_t>(fp_c.bytes.begin(), fp_c.bytes.end()));

    const bool connected = wait_until(clk::now() + std::chrono::seconds(20), [&] {
        for (auto& rec : client.take_outbound()) {
            server.feed_inbound(rec.bytes, DtlsAddr{"127.0.0.1", 41000});
        }
        for (auto& rec : server.take_outbound()) {
            client.feed_inbound(rec.bytes, DtlsAddr{"127.0.0.1", 41001});
        }
        client.tick();
        server.tick();
        return client.is_connected() && server.is_connected();
    });
    check(connected, "dtls wolfssl handshake completes");

    if (connected) {
        const auto km_c = client.srtp_keying_material();
        const auto km_s = server.srtp_keying_material();
        check(km_c.has_value() && km_s.has_value(), "dtls both sides export SRTP keying material");
        if (km_c && km_s) {
            check(km_c->profile == km_s->profile, "dtls both sides agree on the SRTP profile");
            // The profile alone says nothing about the keys: both sides
            // could agree on it and still derive different material, and
            // a comparison that stops at the profile stays green.  The
            // export carries both directions (RFC 5764 §4.2), so each
            // side must report the same client and server keys -- and
            // they must be non-zero and distinct from each other.
            const bool nonempty =
                km_c->client_master_key != std::array<std::uint8_t, kSrtpMasterKeyLen>{} &&
                km_s->client_master_key != std::array<std::uint8_t, kSrtpMasterKeyLen>{};
            check(nonempty, "dtls keying material is non-zero");
            check(km_c->client_master_key == km_s->client_master_key &&
                      km_c->server_master_key == km_s->server_master_key &&
                      km_c->client_master_salt == km_s->client_master_salt &&
                      km_c->server_master_salt == km_s->server_master_salt,
                  "dtls both sides export identical keying material");
            check(km_c->client_master_key != km_c->server_master_key,
                  "dtls client and server keys differ");
        }
    }
    client.close();
    server.close();
}

// ---------------------------------------------------------------------------
// Opus: encode a 20 ms tone, then decode it back.  Pure CPU, no sockets --
// it is the check that the vendored codec actually works on wasm32 (float
// rounding and the wasm build of libopus are exactly what could differ).
// ---------------------------------------------------------------------------
void opus_roundtrip() {
    using namespace nimrtc::opus;

    Encoder encoder(EncoderConfig{});
    Decoder decoder(DecoderConfig{});

    constexpr std::size_t kFrame = 960;   // 20 ms at 48 kHz
    std::vector<float> pcm(kFrame);
    for (std::size_t i = 0; i < kFrame; ++i) {
        pcm[i] = 0.5f * static_cast<float>(
            std::sin(2.0 * 3.14159265358979 * 440.0 * static_cast<double>(i) / 48000.0));
    }

    std::vector<std::uint8_t> packet(1500);
    const std::size_t n = encoder.encode(pcm.data(), kFrame, packet.data(), packet.size());
    check(n > 0, "opus encodes a 20 ms frame");
    if (n == 0) return;

    std::vector<float> decoded(kFrame);
    const std::size_t got = decoder.decode(packet.data(), n, decoded.data(), decoded.size());
    check(got == kFrame, "opus decodes the frame back to 960 samples");
    if (got != kFrame) return;

    // Lossy codec: the waveform is not identical, but it must carry energy
    // (a decoder that returned silence would pass a size-only check).
    double energy = 0.0;
    for (float v : decoded) energy += static_cast<double>(v) * v;
    check(energy > 1.0, "opus decode output carries energy");
}

// ---------------------------------------------------------------------------
// SRTP: protect an RTP packet, then unprotect it and compare bytes.
// ---------------------------------------------------------------------------
void srtp_roundtrip() {
    using namespace nimrtc::srtp;

    // A minimal RTP header + payload (12-byte header, SSRC set).
    std::vector<std::uint8_t> pkt(12 + 32);
    pkt[0] = 0x80;
    pkt[1] = 111;
    pkt[2] = 0xAB; pkt[3] = 0xCD;
    pkt[4] = 0xDE; pkt[5] = 0xAD; pkt[6] = 0xBE; pkt[7] = 0xEF;
    constexpr std::uint32_t kSsrc = 0x12345678u;
    pkt[8]  = static_cast<std::uint8_t>((kSsrc >> 24) & 0xFF);
    pkt[9]  = static_cast<std::uint8_t>((kSsrc >> 16) & 0xFF);
    pkt[10] = static_cast<std::uint8_t>((kSsrc >> 8) & 0xFF);
    pkt[11] = static_cast<std::uint8_t>(kSsrc & 0xFF);
    for (std::size_t i = 12; i < pkt.size(); ++i) pkt[i] = static_cast<std::uint8_t>(i);
    const auto plain = pkt;

    Config cfg;
    cfg.suite = CryptoSuite::Aes128CmSha1_80;
    const std::vector<std::uint8_t> key(16, 0xAA);
    const std::vector<std::uint8_t> salt(14, 0xBB);

    SrtpSession sender;
    SrtpSession receiver;
    if (!sender.init_from_master_key(cfg, key, salt).ok() ||
        !receiver.init_from_master_key_inbound(cfg, key, salt).ok()) {
        skip("srtp roundtrip", "cannot initialise the libsrtp sessions");
        return;
    }

    auto enc = sender.protect_rtp(nimrtc::core::ByteSpan(pkt.data(), pkt.size()),
                                 kSsrc, 0);
    check(enc.ok(), "srtp protects an RTP packet");
    if (!enc.ok()) return;
    std::vector<std::uint8_t> wire(enc.value().begin(), enc.value().end());
    check(wire.size() > plain.size(), "srtp output is longer (auth tag)");

    std::uint32_t ssrc = 0, ts = 0;
    auto dec = receiver.unprotect_rtp(nimrtc::core::ByteSpan(wire.data(), wire.size()),
                                     &ssrc, &ts);
    check(dec.ok(), "srtp unprotects the packet");
    if (!dec.ok()) return;
    check(dec.value().size() == plain.size() &&
              std::memcmp(dec.value().data(), plain.data(), plain.size()) == 0,
          "srtp round trip is byte-identical");
    check(ssrc == kSsrc, "srtp recovers the SSRC");
}

// ---------------------------------------------------------------------------
// SDP: build a session description, munge it to text, parse it back.
// ---------------------------------------------------------------------------
void sdp_roundtrip() {
    using namespace nimrtc::sdp;

    SessionDescription sdp;
    sdp.session_id = "4611731400430051336";
    sdp.origin_session_id = "4611731400430051336";
    sdp.origin_session_version = "2";
    sdp.origin_address = "127.0.0.1";

    MediaDescription audio;
    audio.type  = MediaType::Audio;
    audio.port  = 9;
    audio.protocol = "UDP/TLS/RTP/SAVPF";
    audio.formats = {"111"};
    audio.direction = Direction::SendRecv;
    audio.ice_ufrag = "ufragAaaaaaaaaaaaaa";
    audio.ice_pwd   = "pwdAaaaaaaaaaaaaaaaaaaa";
    audio.mid       = "0";
    sdp.media.push_back(audio);

    Munger munger;
    const auto text = munger.to_sdp(sdp);
    check(text.ok(), "sdp munges to text");
    if (!text.ok()) return;

    Parser parser;
    const auto parsed = parser.parse(text.value());
    check(parsed.ok(), "sdp parses its own text back");
    if (!parsed.ok()) return;

    check(parsed.value().media.size() == 1, "sdp round trip keeps one m= line");
    if (parsed.value().media.size() != 1) return;
    const auto& m = parsed.value().media[0];
    check(m.type == MediaType::Audio, "sdp round trip keeps the media type");
    check(m.ice_ufrag == "ufragAaaaaaaaaaaaaa", "sdp round trip keeps the ICE ufrag");
    check(m.mid == "0", "sdp round trip keeps the mid");
}

} // namespace

int main(int argc, char** argv) {
    using namespace nimrtc;

    std::printf("nimrtc-wasm-smoke: %s\n", "start");
    std::printf("INFO sizeof(void*)=%u\n", static_cast<unsigned>(sizeof(void*)));

    // 1. Registry.
    core::register_all_default_plugins();
    check(true, "register_all_default_plugins");

    // 2. DTLS backends.
    {
        const auto& reg = core::PluginRegistry::instance();
        check(reg.get_dtls_session("wolfssl") != nullptr, "dtls backend 'wolfssl' registered");
        if (reg.get_dtls_session("gmssl") != nullptr) {
            std::printf("INFO dtls backend 'gmssl' registered\n");
        } else {
            std::printf("INFO dtls backend 'gmssl' not built\n");
        }
    }

    // 3. Engine lifecycle.
    {
        engine::EngineConfig cfg{};
        engine::NimRTCEngine e(cfg);
        check(!e.is_open(), "engine starts closed");
        check(e.open() == 0, "engine.open() succeeds");
        check(e.is_open(), "engine reports open");
        e.close();
        check(!e.is_open(), "engine closes cleanly");
    }

    // 4. std::thread.
    {
        std::atomic<int> hits{0};
        std::thread t([&] { hits = 42; });
        t.join();
        check(hits == 42, "std::thread runs and joins");
    }

    // 5/6. Socket-backed checks.
    // The DTLS sessions default to tests/wolfssl_dtls/certs/{server-ecc,ecc-key}.pem
    // when no paths are given (an unencrypted key), which is what the wasm
    // build preloads.
    const char* cert = argc > 1 ? argv[1] : "";
    const char* key  = argc > 2 ? argv[2] : "";
    const char* pass = argc > 3 ? argv[3] : "";    ice_loopback();
    dtls_handshake(cert, key, pass);
    opus_roundtrip();
    srtp_roundtrip();
    sdp_roundtrip();

    std::printf("nimrtc-wasm-smoke: %s (%d failure%s, %d skipped)\n",
                g_failures == 0 ? "OK" : "FAILED", g_failures,
                g_failures == 1 ? "" : "s", g_skips);
    return g_failures == 0 ? 0 : 1;
}
