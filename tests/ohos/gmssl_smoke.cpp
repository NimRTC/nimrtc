// OHOS x86_64 DTLS smear test.
//
// What this verifies on the emulator:
//   1. The GMSSL DTLS backend is registered and its factory resolves
//      from the typed registry (the same hook the engine uses).
//   2. Two DtlsSessionGmSSL instances complete a real TLCP (GM/T 0044)
//      handshake in memory -- socket-free, both sides in one process.
//   3. Both sides export SRTP keying material and agree on the profile.
//   4. Both sides tear down cleanly.
//
// A second, wolfSSL-backed pair would be point 5, but it needs the
// server-ecc.pem files staged beside the executable; this binary stays
// self-contained on purpose.
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

#include "nimrtc/core/registry.hpp"
#include "nimrtc/dtls/dtls_gmssl_session.hpp"
#include "nimrtc/dtls/dtls_session_factory.hpp"
#include "nimrtc/dtls/dtls_types.hpp"

namespace {

int g_failures = 0;

void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++g_failures;
}

using clk = std::chrono::steady_clock;

// Socket-free transport: each side's outbound records are fed to the
// other side's inbound queue, addressed as 127.0.0.1.
bool drive_until_connected(nimrtc::dtls::DtlsSessionGmSSL& a,
                           nimrtc::dtls::DtlsSessionGmSSL& b,
                           clk::time_point deadline) {
    using namespace nimrtc::dtls;
    while (clk::now() < deadline) {
        for (auto& rec : a.take_outbound()) {
            b.feed_inbound(rec.bytes, DtlsAddr{"127.0.0.1", 41000});
        }
        for (auto& rec : b.take_outbound()) {
            a.feed_inbound(rec.bytes, DtlsAddr{"127.0.0.1", 41001});
        }
        a.tick();
        b.tick();
        if (a.is_connected() && b.is_connected()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

} // namespace

// OHOS shared libc does not export pthread_cancel (static libc.a only),
// and portaudio's pa_unix_util.c references it.  The smoke test never
// cancels a thread, so a no-op satisfies the linker.
extern "C" int pthread_cancel(unsigned long) { return 0; }

int main(int argc, char** argv) {
    // Cert/key: argv[1] / argv[2], defaulting to the staged copies next
    // to the executable (pushed to /data/local/tmp/certs/).
    const char* cert = argc > 1 ? argv[1] : "/data/local/tmp/certs/ohos.crt";
    const char* key = argc > 2 ? argv[2] : "/data/local/tmp/certs/ohos.key";

    nimrtc::core::register_all_default_plugins();

    const auto& reg = nimrtc::core::PluginRegistry::instance();
    check(reg.get_dtls_session("gmssl") != nullptr,
          "dtls backend 'gmssl' registered");

    // A real TLCP handshake between two in-memory GMSSL sessions.
    using namespace nimrtc::dtls;
    Config cfg_c{};
    cfg_c.role = DtlsRole::Client;
    cfg_c.srtp_profile = SrtpProfile::Aes128CmSha1_80;
    cfg_c.bind_host = "127.0.0.1";
    cfg_c.bind_port = 41000;
    cfg_c.peer_host = "127.0.0.1";
    cfg_c.peer_port = 41001;
    cfg_c.cert_path = cert;
    cfg_c.key_path = key;
    cfg_c.key_pass = "P@ssw0rd";

    Config cfg_s{};
    cfg_s.role = DtlsRole::Server;
    cfg_s.srtp_profile = SrtpProfile::Aes128CmSha1_80;
    cfg_s.bind_host = "127.0.0.1";
    cfg_s.bind_port = 41001;
    cfg_s.peer_host = "127.0.0.1";
    cfg_s.peer_port = 41000;
    cfg_s.cert_path = cert;
    cfg_s.key_path = key;
    cfg_s.key_pass = "P@ssw0rd";

    DtlsSessionGmSSL client(cfg_c);
    DtlsSessionGmSSL server(cfg_s);

    check(static_cast<bool>(client.open()), "gmssl client open");
    check(static_cast<bool>(server.open()), "gmssl server open");

    auto fp_c = client.local_fingerprint();
    auto fp_s = server.local_fingerprint();
    client.set_peer_fingerprint(
        "sha-256", std::vector<std::uint8_t>(fp_s.bytes.begin(), fp_s.bytes.end()));
    server.set_peer_fingerprint(
        "sha-256", std::vector<std::uint8_t>(fp_c.bytes.begin(), fp_c.bytes.end()));

    const bool connected =
        drive_until_connected(client, server, clk::now() + std::chrono::seconds(20));
    check(connected, "gmssl TLCP handshake completes");

    if (connected) {
        const auto km_c = client.srtp_keying_material();
        const auto km_s = server.srtp_keying_material();
        check(km_c.has_value() && km_s.has_value(),
              "both sides export SRTP keying material");
        if (km_c && km_s) {
            check(km_c->profile == km_s->profile,
                  "both sides agree on the SRTP profile");
        }
    }

    client.close();
    server.close();
    check(!client.is_connected() && !server.is_connected(),
          "gmssl sessions close cleanly");

    std::printf("nimrtc-ohos-gmssl-smoke: %s (%d failure%s)\n",
                g_failures == 0 ? "OK" : "FAILED", g_failures,
                g_failures == 1 ? "" : "s");
    return g_failures == 0 ? 0 : 1;
}
