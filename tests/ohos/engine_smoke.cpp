// OpenHarmony engine smoke test.
//
// Links the NimRTC engine static library and exercises the platform
// seams that break first on a new libc/ABI: the plugin registry, the
// DTLS backend ids (wolfssl always; gmssl when enabled), engine
// construction, the lifecycle (open/is_open/close), and std::thread.
// It does not touch the network, so it runs on an emulator or device
// with no peer.
//
// Build with scripts/build_ohos.sh, then:
//   hdc file send ohos_smoke /data/local/tmp/ohos_smoke
//   hdc shell chmod +x /data/local/tmp/ohos_smoke
//   hdc shell /data/local/tmp/ohos_smoke
#include <atomic>
#include <cstdio>
#include <thread>
#include <vector>

#include "nimrtc/core/registry.hpp"
#include "nimrtc/dtls/dtls_session_factory.hpp"
#include "nimrtc/engine/engine.hpp"

namespace {

int g_failures = 0;

void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++g_failures;
}

} // namespace

// OHOS's shared libc does not export pthread_cancel (it is only in the
// static libc.a), but portaudio's pa_unix_util.c references it.  The smoke
// test never cancels a thread, so a no-op satisfies the linker without
// changing any vendored source.
extern "C" int pthread_cancel(unsigned long) { return 0; }

int main() {
    // 1. The default registrars must resolve on OHOS (musl + OHOS libc).
    nimrtc::core::register_all_default_plugins();
    check(true, "register_all_default_plugins");

    // 1b. The DTLS backends resolve by id.  "wolfssl" is always built;
    // "gmssl" only when the OHOS profile configures
    // NIMRTC_ENABLE_DTLS_GMSSL=ON (the GM/T backends are the point of the
    // OHOS target), so that one is reported rather than required.
    {
        const auto& reg = nimrtc::core::PluginRegistry::instance();
        check(reg.get_dtls_session("wolfssl") != nullptr,
              "dtls backend 'wolfssl' registered");
        if (reg.get_dtls_session("gmssl") != nullptr) {
            std::printf("INFO dtls backend 'gmssl' registered\n");
        } else {
            std::printf("INFO dtls backend 'gmssl' not built\n");
        }
    }

    // 2. Engine construction and the open/close lifecycle.
    nimrtc::engine::EngineConfig cfg{};
    {
        nimrtc::engine::NimRTCEngine engine(cfg);
        check(!engine.is_open(), "engine starts closed");
        const auto rc = engine.open();
        check(rc == 0, "engine.open() succeeds");
        check(engine.is_open(), "engine reports open");
        engine.close();
        check(!engine.is_open(), "engine closes cleanly");
    }

    // 3. Threads: the OHOS port must provide a working pthread.
    {
        std::atomic<int> counter{0};
        std::vector<std::thread> workers;
        for (int i = 0; i < 4; ++i) {
            workers.emplace_back([&counter] { counter.fetch_add(1); });
        }
        for (auto& t : workers) t.join();
        check(counter.load() == 4, "std::thread runs 4 workers");
    }

    std::printf("nimrtc-ohos-smoke: %s (%d failure%s)\n",
                g_failures == 0 ? "OK" : "FAILED",
                g_failures, g_failures == 1 ? "" : "s");
    return g_failures == 0 ? 0 : 1;
}
