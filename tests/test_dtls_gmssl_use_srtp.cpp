/**
 * @file tests/test_dtls_gmssl_use_srtp.cpp
 * @brief GMSSL `use_srtp` negotiation test (ADR-081 route A).
 *
 * The NimRTC-local GmSSL patch (src/third_party/gmssl/patches/) adds the
 * RFC 5764 Sec. 4.1.1 `use_srtp` extension to the TLS 1.2 handshake:
 * the client OFFERS a list of SRTP protection profile ids, the server
 * SELECTS one, and the ServerHello echoes it.  This test drives two
 * `DtlsSessionGmSSL` instances through that negotiation and asserts the
 * three outcomes that matter:
 *
 *   1. Matching profiles  -> the handshake succeeds and BOTH sides
 *      report the SAME negotiated profile in their SRTP keying material.
 *   2. Mismatched profiles -> the handshake FAILS (fail-closed).  It
 *      does not fall back to AES-CM: the two sides must not end up
 *      protecting the media with different profiles.
 *   3. The default path    -> AES-128-CM-SHA1-80 on both sides still
 *      works, byte-identical to the pre-patch behaviour (no `use_srtp`
 *      extension on the wire).
 *
 * The profile is negotiated over the wire as a 16-bit id, so the test
 * asserts on the profile the two sides agreed on, not on the bytes.
 *
 * Compile condition: `NIMRTC_ENABLE_DTLS_GMSSL=ON` (default OFF).
 */

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif
#include <span>
#include <string>
#include <thread>
#include <vector>

#include <nimrtc/dtls/dtls_gmssl_session.hpp>
#include <nimrtc/dtls/dtls_types.hpp>

using clk = std::chrono::steady_clock;

namespace {

// ===========================================================================
// SM2 certificate generation (same shape as test_dtls_gmssl_tlcp.cpp)
// ===========================================================================

bool generate_sm2_cert(const char* basename, const char* common_name,
                       std::string& out_cert_path,
                       std::string& out_key_path,
                       std::string& out_pass) {
    char exe_path[512] = {0};
#ifdef _WIN32
    ::GetModuleFileNameA(nullptr, exe_path, sizeof(exe_path) - 1);
    char* last_sep = strrchr(exe_path, '\\');
    if (last_sep) *last_sep = '\0';
#else
    if (::readlink("/proc/self/exe", exe_path, sizeof(exe_path) - 1) < 0)
        strncpy(exe_path, ".", sizeof(exe_path) - 1);
    char* last_sep = strrchr(exe_path, '/');
    if (last_sep) *last_sep = '\0';
#endif

    char cert_file[1024] = {0};
    char key_file[1024]  = {0};
    snprintf(cert_file, sizeof(cert_file), "%s/%s.crt", exe_path, basename);
    snprintf(key_file,  sizeof(key_file),  "%s/%s.key",  exe_path, basename);

    const char* pass = "P@ssw0rd";

    char cmd_keygen[1536] = {0};
    snprintf(cmd_keygen, sizeof(cmd_keygen),
             "gmssl sm2keygen -pass %s -out \"%s\" 2>&1", pass, key_file);
    if (std::system(cmd_keygen) != 0) {
        std::fprintf(stderr, "[setup] FAIL: sm2keygen failed\n");
        return false;
    }

    char cmd_certgen[4096] = {0};
    snprintf(cmd_certgen, sizeof(cmd_certgen),
             "gmssl certgen -key \"%s\" -pass %s "
             "-sm2_id test "
             "-CN \"%s\" -days 365 -serial_len 8 -out \"%s\" 2>&1",
             key_file, pass, common_name, cert_file);
    if (std::system(cmd_certgen) != 0) {
        std::fprintf(stderr, "[setup] FAIL: certgen failed\n");
        return false;
    }

    out_cert_path = cert_file;
    out_key_path  = key_file;
    out_pass      = pass;
    return true;
}

// ===========================================================================
// DTLS pipe
// ===========================================================================

struct DtlsPipe {
    nimrtc::dtls::DtlsSessionGmSSL* a = nullptr;  // Client
    nimrtc::dtls::DtlsSessionGmSSL* b = nullptr;  // Server
    std::string a_host{"127.0.0.1"};
    std::uint16_t a_port{41000};
    std::string b_host{"127.0.0.1"};
    std::uint16_t b_port{41001};
};

bool drive_until_connected(DtlsPipe& p, clk::time_point deadline) {
    using namespace nimrtc::dtls;
    while (clk::now() < deadline) {
        for (auto& rec : p.a->take_outbound()) {
            DtlsAddr from{p.a_host, p.a_port};
            p.b->feed_inbound(rec.bytes, from);
        }
        for (auto& rec : p.b->take_outbound()) {
            DtlsAddr from{p.b_host, p.b_port};
            p.a->feed_inbound(rec.bytes, from);
        }
        p.a->tick();
        p.b->tick();
        if (p.a->is_connected() && p.b->is_connected()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

// Drive until either side fails, or the deadline passes.  Used for the
// mismatch case, where the handshake is expected to FAIL.
bool drive_until_failed(DtlsPipe& p, clk::time_point deadline) {
    using namespace nimrtc::dtls;
    while (clk::now() < deadline) {
        for (auto& rec : p.a->take_outbound()) {
            DtlsAddr from{p.a_host, p.a_port};
            p.b->feed_inbound(rec.bytes, from);
        }
        for (auto& rec : p.b->take_outbound()) {
            DtlsAddr from{p.b_host, p.b_port};
            p.a->feed_inbound(rec.bytes, from);
        }
        p.a->tick();
        p.b->tick();
        if (p.a->state() == DtlsState::Failed || p.b->state() == DtlsState::Failed) {
            return true;
        }
        if (p.a->is_connected() && p.b->is_connected()) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

// ===========================================================================
// One handshake attempt with a given profile on each side.
//
// Returns:
//   true  -> both sides connected
//   false -> the handshake did not complete (expected for a mismatch)
// ===========================================================================
bool run_handshake(nimrtc::dtls::SrtpProfile client_profile,
                   nimrtc::dtls::SrtpProfile server_profile,
                   const std::string& client_cert,
                   const std::string& client_key,
                   const std::string& client_pass,
                   const std::string& server_cert,
                   const std::string& server_key,
                   const std::string& server_pass,
                   nimrtc::dtls::SrtpProfile* negotiated_client,
                   nimrtc::dtls::SrtpProfile* negotiated_server) {
    using namespace nimrtc::dtls;

    Config cfgC{};
    cfgC.role = DtlsRole::Client;
    cfgC.srtp_profile = client_profile;
    cfgC.bind_host = "127.0.0.1";
    cfgC.bind_port = 41000;
    cfgC.peer_host = "127.0.0.1";
    cfgC.peer_port = 41001;
    cfgC.cert_path = client_cert;
    cfgC.key_path  = client_key;
    cfgC.key_pass  = client_pass;

    Config cfgS{};
    cfgS.role = DtlsRole::Server;
    cfgS.srtp_profile = server_profile;
    cfgS.bind_host = "127.0.0.1";
    cfgS.bind_port = 41001;
    cfgS.peer_host = "127.0.0.1";
    cfgS.peer_port = 41000;
    cfgS.cert_path = server_cert;
    cfgS.key_path  = server_key;
    cfgS.key_pass  = server_pass;

    DtlsSessionGmSSL client(cfgC);
    DtlsSessionGmSSL server(cfgS);

    auto rc = client.open();
    if (!rc) return false;
    rc = server.open();
    if (!rc) return false;

    auto fp_client = client.local_fingerprint();
    auto fp_server = server.local_fingerprint();
    {
        std::vector<std::uint8_t> raw(fp_server.bytes.begin(), fp_server.bytes.end());
        client.set_peer_fingerprint("sha-256", std::move(raw));
    }
    {
        std::vector<std::uint8_t> raw(fp_client.bytes.begin(), fp_client.bytes.end());
        server.set_peer_fingerprint("sha-256", std::move(raw));
    }

    DtlsPipe pipe{&client, &server};
    clk::time_point deadline = clk::now() + std::chrono::seconds(10);
    if (!drive_until_connected(pipe, deadline)) return false;

    auto km_c = client.srtp_keying_material();
    auto km_s = server.srtp_keying_material();
    if (km_c && negotiated_client) *negotiated_client = km_c->profile;
    if (km_s && negotiated_server) *negotiated_server = km_s->profile;
    return true;
}

}  // namespace

int main() {
    std::printf("=== GMSSL use_srtp negotiation test (ADR-081 route A) ===\n");
    std::fflush(stdout);

    // =========================================================================
    // Setup
    // =========================================================================
    std::string client_cert, client_key, client_pass;
    std::string server_cert, server_key, server_pass;

    if (!generate_sm2_cert("srtp-client", "GMSSL-Srtp-Client",
                           client_cert, client_key, client_pass)) {
        std::fprintf(stderr, "FAIL: could not generate client SM2 certificate\n");
        return 1;
    }
    if (!generate_sm2_cert("srtp-server", "GMSSL-Srtp-Server",
                           server_cert, server_key, server_pass)) {
        std::fprintf(stderr, "FAIL: could not generate server SM2 certificate\n");
        return 1;
    }

    using nimrtc::dtls::SrtpProfile;

    // =========================================================================
    // Case 1: matching non-default profiles -> handshake succeeds and both
    //         sides report the SAME negotiated profile.
    // =========================================================================
    {
        std::printf("\n[case 1] matching profile (AES-128-GCM) on both sides\n");
        std::fflush(stdout);

        SrtpProfile negotiated_client = SrtpProfile::Aes128CmSha1_80;
        SrtpProfile negotiated_server = SrtpProfile::Aes128CmSha1_80;

        const bool ok = run_handshake(
            SrtpProfile::Aes128Gcm, SrtpProfile::Aes128Gcm,
            client_cert, client_key, client_pass,
            server_cert, server_key, server_pass,
            &negotiated_client, &negotiated_server);

        if (!ok) {
            std::fprintf(stderr, "FAIL: handshake with a matching non-default "
                                 "profile did not complete\n");
            return 1;
        }
        std::printf("PASS: handshake completed with a matching profile\n");
        std::fflush(stdout);

        if (negotiated_client != SrtpProfile::Aes128Gcm) {
            std::fprintf(stderr, "FAIL: the client negotiated the wrong profile\n");
            return 1;
        }
        if (negotiated_server != SrtpProfile::Aes128Gcm) {
            std::fprintf(stderr, "FAIL: the server negotiated the wrong profile\n");
            return 1;
        }
        if (negotiated_client != negotiated_server) {
            std::fprintf(stderr, "FAIL: the two sides negotiated different "
                                 "profiles (%u vs %u)\n",
                static_cast<unsigned>(negotiated_client),
                static_cast<unsigned>(negotiated_server));
            return 1;
        }
        std::printf("PASS: both sides negotiated the same profile\n");
        std::fflush(stdout);
    }

    // =========================================================================
    // Case 2: mismatched profiles -> the handshake FAILS.
    //
    // The client offers AES-128-GCM; the server is configured for
    // AES-256-CM-SHA1-80.  There is no profile both sides accept, so
    // the handshake must fail rather than fall back to AES-CM.
    // =========================================================================
    {
        std::printf("\n[case 2] mismatched profiles -> the handshake must fail\n");
        std::fflush(stdout);

        using namespace nimrtc::dtls;

        Config cfgC{};
        cfgC.role = DtlsRole::Client;
        cfgC.srtp_profile = SrtpProfile::Aes128Gcm;
        cfgC.bind_host = "127.0.0.1";
        cfgC.bind_port = 41000;
        cfgC.peer_host = "127.0.0.1";
        cfgC.peer_port = 41001;
        cfgC.cert_path = client_cert;
        cfgC.key_path  = client_key;
        cfgC.key_pass  = client_pass;

        Config cfgS{};
        cfgS.role = DtlsRole::Server;
        cfgS.srtp_profile = SrtpProfile::Aes256CmSha1_80;
        cfgS.bind_host = "127.0.0.1";
        cfgS.bind_port = 41001;
        cfgS.peer_host = "127.0.0.1";
        cfgS.peer_port = 41000;
        cfgS.cert_path = server_cert;
        cfgS.key_path  = server_key;
        cfgS.key_pass  = server_pass;

        DtlsSessionGmSSL client(cfgC);
        DtlsSessionGmSSL server(cfgS);

        if (!client.open()) {
            std::fprintf(stderr, "FAIL: client.open failed\n");
            return 1;
        }
        if (!server.open()) {
            std::fprintf(stderr, "FAIL: server.open failed\n");
            return 1;
        }

        auto fp_client = client.local_fingerprint();
        auto fp_server = server.local_fingerprint();
        {
            std::vector<std::uint8_t> raw(fp_server.bytes.begin(), fp_server.bytes.end());
            client.set_peer_fingerprint("sha-256", std::move(raw));
        }
        {
            std::vector<std::uint8_t> raw(fp_client.bytes.begin(), fp_client.bytes.end());
            server.set_peer_fingerprint("sha-256", std::move(raw));
        }

        DtlsPipe pipe{&client, &server};
        clk::time_point deadline = clk::now() + std::chrono::seconds(10);
        const bool failed = drive_until_failed(pipe, deadline);

        if (!failed) {
            std::fprintf(stderr, "FAIL: the handshake completed even though the "
                                 "two sides offered incompatible profiles\n");
            return 1;
        }
        std::printf("PASS: the handshake failed on a profile mismatch\n");
        std::fflush(stdout);

        // A failed handshake must not leave usable keying material
        // behind: the two sides must not be able to proceed with
        // different profiles.
        if (client.srtp_keying_material().has_value()) {
            std::fprintf(stderr, "FAIL: the client still exposes SRTP keying "
                                 "material after a failed handshake\n");
            return 1;
        }
        std::printf("PASS: no SRTP keying material after a failed handshake\n");
        std::fflush(stdout);
    }

    // =========================================================================
    // Case 3: the default path is unchanged.
    //
    // AES-128-CM-SHA1-80 on both sides must still work.  This profile
    // is NOT offered on the wire (every DTLS-SRTP peer assumes it when
    // the extension is absent), so it exercises the "no `use_srtp` at
    // all" path -- the pre-patch behaviour.
    // =========================================================================
    {
        std::printf("\n[case 3] the default profile path is unchanged\n");
        std::fflush(stdout);

        SrtpProfile negotiated_client = SrtpProfile::Aes128Gcm;
        SrtpProfile negotiated_server = SrtpProfile::Aes128Gcm;

        const bool ok = run_handshake(
            SrtpProfile::Aes128CmSha1_80, SrtpProfile::Aes128CmSha1_80,
            client_cert, client_key, client_pass,
            server_cert, server_key, server_pass,
            &negotiated_client, &negotiated_server);

        if (!ok) {
            std::fprintf(stderr, "FAIL: the default profile handshake did not "
                                 "complete\n");
            return 1;
        }
        if (negotiated_client != SrtpProfile::Aes128CmSha1_80) {
            std::fprintf(stderr, "FAIL: the client negotiated the wrong default "
                                 "profile\n");
            return 1;
        }
        if (negotiated_server != SrtpProfile::Aes128CmSha1_80) {
            std::fprintf(stderr, "FAIL: the server negotiated the wrong default "
                                 "profile\n");
            return 1;
        }
        std::printf("PASS: the default profile path still works\n");
        std::fflush(stdout);
    }

    std::printf("\n=== ALL CHECKS PASSED ===\n");
    return 0;
}
