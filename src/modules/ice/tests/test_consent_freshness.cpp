// modules/ice/tests/test_consent_freshness.cpp
// =============================================================================
// ICE consent freshness tests (RFC 7675 / RFC 8445 §10).
//
// Validates the NimRTC-layer consent freshness tracker layered on top of the
// underlying libjuice agent:
//
//   T1 — Normal traffic: peer keeps sending STUN Binding requests
//        (simulated by notify_binding_received()) → on_consent_lost()
//        must NOT fire within `consent_timeout_ms` after the last notify.
//
//   T2 — Peer stops: no notify_binding_received() for `consent_timeout_ms` →
//        on_consent_lost() fires (and consent_lost_pending() == true).
//
//   T3 — Recovery: after a loss event, calling notify_binding_received()
//        rearms the timer so a fresh timeout window applies before the
//        callback fires again.
//
//   T4 — Null callback: set_on_consent_lost({}) doesn't crash even when the
//        timer is allowed to expire.
//
//   T5 — Race: a notify_binding_received() issued while the consent-lost
//        callback is still running must clear the pending-loss flag (and
//        must not be overwritten by the tracker afterwards).
//
// The tests use `force_consent_armed_for_testing()` to skip the libjuice
// connectivity check. Without that, each case would have to wait ~5–10 s
// for the loopback ICE handshake before the consent timer becomes
// meaningful. Production code must never call that helper.
//
// Threading note: the consent freshness tracker runs on its own background
// thread inside IceTransport. Tests spin a tiny "peer" thread that pumps
// notify_binding_received() at a fixed cadence so we can verify the timer
// truly is reactive.
// =============================================================================

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <nimrtc/ice/ice.hpp>
#include <nimrtc/plugins/base.hpp>
#include <nimrtc/plugins/transport.hpp>

namespace {

using namespace std::chrono_literals;
using nimrtc::ice::IceConfig;
using nimrtc::ice::IceTransport;
using nimrtc::ice::Role;

// Small timeouts so each test finishes in well under a second.  T3 is the
// exception: it needs a 1000 ms consent timeout so that its re-arm notify
// is not racing the tracker's own auto-rearm (see the comment in T3).
constexpr std::int64_t kConsentTimeoutMs  = 200;
constexpr std::int64_t kConsentIntervalMs = 100;

// -----------------------------------------------------------------------------
// Helpers
// -----------------------------------------------------------------------------

struct Config {
    std::int64_t timeout_ms  = kConsentTimeoutMs;
    std::int64_t interval_ms = kConsentIntervalMs;
};

IceConfig MakeConfig(const Config& c = {}) {
    IceConfig cfg;
    cfg.role = Role::Controlling;
    cfg.bind_address = "127.0.0.1";
    cfg.consent_interval_ms = c.interval_ms;
    cfg.consent_timeout_ms  = c.timeout_ms;
    cfg.enable_consent_freshness = true;
    return cfg;
}

inline bool is_wsl2() noexcept {
#if defined(__linux__)
    std::ifstream f("/proc/version");
    if (f) {
        char buf[128] = {0};
        f.read(buf, sizeof(buf) - 1);
        if (std::strstr(buf, "microsoft")) return true;
    }
#endif
    return false;
}

// Wait at most `budget` for `pred` to become true, polling every 20 ms.
// Returns true if predicate became true within the budget, false otherwise.
template <class Pred>
bool WaitFor(Pred pred, std::chrono::milliseconds budget,
             std::chrono::milliseconds step = 20ms) {
    const auto deadline = std::chrono::steady_clock::now() + budget;
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) return true;
        std::this_thread::sleep_for(step);
    }
    return pred();
}

// -----------------------------------------------------------------------------
// T1 — normal traffic must not trigger callback
// -----------------------------------------------------------------------------

TEST(IceConsentFreshness, T1_NormalPeerTrafficNeverFires) {
    // The test simulates the peer with a *thread* that notifies every
    // 40 ms.  That thread is subject to the OS scheduler, and a busy
    // runner can deschedule it for longer than the consent timeout — in
    // which case the tracker fires *correctly* (no binding was seen for
    // longer than the timeout) and the assertion below fails for a reason
    // that has nothing to do with the tracker.
    //
    // The failure looks like this (observed on a loaded Windows CI
    // runner, 2026-11-13):
    //
    //   test_consent_freshness.cpp:126: error: Expected equality of these
    //     values:  lost_count.load()  Which is: 1  0
    //   consent_lost should not have fired while peer is active
    //
    // So the scenario measures its *own* validity: the peer thread
    // records the largest gap between two consecutive notifications.  A
    // gap that reaches the consent timeout means the runner stole the
    // CPU, the "peer was active" premise was violated, and the attempt
    // proves nothing — so the attempt is retried, and a run that never
    // gets a clean window is skipped rather than failed.
    //
    // The tracker is still fully exercised: T2 asserts that the timer
    // *does* fire when the peer stops, and T3 asserts the re-arm window.
    // T1's job is only to prove the negative, and a negative proof needs
    // a valid premise.
    constexpr int         kMaxAttempts = 3;
    constexpr std::int64_t kPeerGapMs   = 40;

    for (int attempt = 1; attempt <= kMaxAttempts; ++attempt) {
        IceConfig cfg = MakeConfig();
        IceTransport t{cfg};
        ASSERT_EQ(t.open(), nimrtc::plugins::kOk);

        std::atomic<int> lost_count{0};
        t.set_on_consent_lost([&] { ++lost_count; });

        // Arm the tracker so the timer math is independent of libjuice state.
        t.force_consent_armed_for_testing();

        // Pretend the peer keeps sending STUN Binding requests: wake up
        // every 40 ms (well under the 200 ms timeout) and notify.  The
        // thread also tracks its own worst gap between two notifications.
        std::atomic<bool> stop{false};
        std::atomic<std::int64_t> max_gap_us{0};
        std::thread peer([&] {
            auto prev = std::chrono::steady_clock::now();
            while (!stop.load(std::memory_order_acquire)) {
                t.notify_binding_received();
                const auto now = std::chrono::steady_clock::now();
                const auto gap = std::chrono::duration_cast<std::chrono::microseconds>(
                    now - prev);
                prev = now;
                std::int64_t seen = max_gap_us.load(std::memory_order_relaxed);
                while (gap.count() > seen &&
                       !max_gap_us.compare_exchange_weak(
                           seen, gap.count(), std::memory_order_relaxed)) {
                    // retry with the fresh `seen`
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(kPeerGapMs));
            }
        });

        // Run for 3× the timeout. The callback must not have fired.
        std::this_thread::sleep_for(3 * kConsentTimeoutMs * 1ms);
        stop.store(true, std::memory_order_release);
        peer.join();

        const std::int64_t worst_gap_ms =
            max_gap_us.load(std::memory_order_relaxed) / 1000;

        if (worst_gap_ms >= kConsentTimeoutMs) {
            // The runner descheduled the "peer" thread for longer than
            // the consent timeout: the scenario's premise is broken, so
            // this attempt says nothing about the tracker.
            t.close();
            if (attempt == kMaxAttempts) {
                GTEST_SKIP() << "the runner descheduled the simulated peer for "
                             << worst_gap_ms << "ms (consent timeout is "
                             << kConsentTimeoutMs
                             << "ms); the scenario cannot be evaluated here";
            }
            continue;
        }

        EXPECT_EQ(lost_count.load(), 0)
            << "consent_lost should not have fired while peer is active "
               "(worst peer gap was " << worst_gap_ms << "ms)";
        EXPECT_FALSE(t.consent_lost_pending());

        t.close();
        return;
    }
}

// -----------------------------------------------------------------------------
// T2 — peer goes silent → callback fires within timeout
// -----------------------------------------------------------------------------

TEST(IceConsentFreshness, T2_PeerStoppedFiresAfterTimeout) {
    IceConfig cfg = MakeConfig();
    IceTransport t{cfg};
    ASSERT_EQ(t.open(), nimrtc::plugins::kOk);

    std::atomic<int> lost_count{0};
    std::mutex mu;
    std::condition_variable cv;
    t.set_on_consent_lost([&] {
        {
            std::lock_guard<std::mutex> lk(mu);
            ++lost_count;
        }
        cv.notify_all();
    });

    t.force_consent_armed_for_testing();
    // Force one notification so the clock starts fresh from known t0; the
    // test then waits for the timer to expire.
    t.notify_binding_received();

    // The tracker checks every ~100 ms (kTick). Wait up to ~5× the timeout
    // so timing jitter on a slow CI runner doesn't flake the test.
    constexpr auto budget = 5 * kConsentTimeoutMs * 1ms + 500ms;
    const bool fired = WaitFor(
        [&] { return lost_count.load() > 0; }, budget);

    EXPECT_TRUE(fired) << "on_consent_lost never fired within " << budget.count()
                       << "ms with timeout=" << kConsentTimeoutMs << "ms";
    EXPECT_GE(lost_count.load(), 1);
    EXPECT_TRUE(t.consent_lost_pending());

    t.close();
}

// -----------------------------------------------------------------------------
// T3 — receiving a Binding request after loss rearms the timer
// -----------------------------------------------------------------------------

TEST(IceConsentFreshness, T3_BindingReceivedRearmsTimer) {
    // The consent timeout is 1000 ms so the test can distinguish "one fire
    // after the re-arm" from "an immediate re-fire": only an actual
    // notify_binding_received() may rearm an expired clock, never the
    // tracker's own expiry tick.
    constexpr std::int64_t kTimeoutMs  = 600;
    constexpr std::int64_t kIntervalMs = 100;

    IceConfig cfg = MakeConfig({kTimeoutMs, kIntervalMs});
    IceTransport t{cfg};
    ASSERT_EQ(t.open(), nimrtc::plugins::kOk);

    std::atomic<int> lost_count{0};
    t.set_on_consent_lost([&] { ++lost_count; });

    t.force_consent_armed_for_testing();
    t.notify_binding_received();

    // 1. Wait for the first loss.
    ASSERT_TRUE(WaitFor([&] { return lost_count.load() >= 1; },
                        5 * kTimeoutMs * 1ms + 500ms));
    const int after_first = lost_count.load();

    // 2. An expired clock must NOT rearm itself: without a fresh Binding
    //    request there is no new proof of consent, so there is exactly one
    //    loss event even after another full timeout window.
    std::this_thread::sleep_for(std::chrono::milliseconds(kTimeoutMs + 250));
    EXPECT_EQ(lost_count.load(), after_first)
        << "an expired consent clock must not fire repeatedly without "
           "real inbound Binding traffic";

    // 3. Rearm by simulating a fresh STUN Binding request.
    t.notify_binding_received();
    EXPECT_FALSE(t.consent_lost_pending())
        << "notify_binding_received must clear the pending-loss flag";

    // 4. The next fire must happen a full timeout after the re-arm.
    const bool second = WaitFor(
        [&] { return lost_count.load() > after_first; },
        5 * kTimeoutMs * 1ms + 500ms);
    ASSERT_TRUE(second)
        << "callback should fire again after a full rearmed timeout";
    EXPECT_EQ(lost_count.load(), after_first + 1)
        << "exactly one fire is expected after the re-arm";

    t.close();
}

// -----------------------------------------------------------------------------
// T4 — null callback → no crash even when the timer expires
// -----------------------------------------------------------------------------

TEST(IceConsentFreshness, T4_NullCallbackDoesNotCrash) {
    IceConfig cfg = MakeConfig();
    IceTransport t{cfg};
    ASSERT_EQ(t.open(), nimrtc::plugins::kOk);

    // Set a null std::function — must not crash when the timer fires.
    t.set_on_consent_lost(nullptr);
    t.force_consent_armed_for_testing();
    t.notify_binding_received();

    // Wait until the tracker has actually observed the loss.  "The timer
    // fired" and "the tracker noticed" are two different moments: the
    // tracker publishes `consent_lost_fired_` under the lock and then runs
    // the (null) callback outside it, so the flag can lag the tick by a
    // whole tick interval.
    //
    // A fixed sleep is not enough.  The tracker's tick is 100 ms, the
    // timeout is 200 ms, and the runner may deschedule the tracker for
    // longer than that; a sleep of 3× the timeout therefore says nothing
    // about whether the tick happened yet.
    constexpr auto budget = 5 * kConsentTimeoutMs * 1ms + 500ms;
    const bool fired = WaitFor([&] { return t.consent_lost_pending(); }, budget);
    ASSERT_TRUE(fired)
        << "the tracker never observed the consent loss within " << budget.count()
        << "ms with timeout=" << kConsentTimeoutMs << "ms";

    // The flag is set whether or not a callback exists — it documents that
    // "consent lost" was observed, not that the callback ran.
    EXPECT_TRUE(t.consent_lost_pending());

    // Re-arm *before* installing the counting callback.
    //
    // The tracker copies the callback under `consent_mu_` and invokes the
    // copy *outside* it (so a user callback may call back into the
    // transport without deadlocking).  `set_on_consent_lost()` takes the
    // same mutex, so the copy and the registration are serialized -- but
    // only with respect to each other.  If the registration wins the race,
    // an expiry branch that is already in flight picks up the *new*
    // callback and calls it, so `later_count` becomes 1 even though no
    // fresh loss event happened.
    //
    // Re-arming first closes that window.  The re-arm resets the clock, so
    // the tracker needs another full timeout before it can expire; the
    // tick that is already in flight sees the fresh clock and does not
    // fire; and the copy it takes (if it is still in the expiry branch)
    // is the *old* one -- the null callback.
    t.notify_binding_received();              // clear pending + rearm
    EXPECT_FALSE(t.consent_lost_pending());

    // Now installing the callback is safe: the re-arm just opened a fresh
    // timeout window, so no tick can fire in the microseconds between here
    // and the assertion below.
    int later_count = 0;
    t.set_on_consent_lost([&] { ++later_count; });
    EXPECT_EQ(later_count, 0)
        << "installing a callback must not call it — the re-arm opened the window";

    t.close();
}

// -----------------------------------------------------------------------------
// T5 — a notify that races with the consent-lost callback must win
// -----------------------------------------------------------------------------

TEST(IceConsentFreshness, T5_NotifyDuringCallbackClearsPendingFlag) {
    // Regression test for the CI flake in
    // IceConsentFreshness.T3_BindingReceivedRearmsTimer.
    //
    // The tracker publishes the "consent lost" state and *then* runs the
    // user callback.  If the state were published after the callback, a
    // notify_binding_received() issued while the callback is still running
    // would be overwritten by the tracker's late store and the pending flag
    // would come back up — the callback would then fire again inside a
    // freshly armed timeout window.
    //
    // The callback blocks until the test has issued its notify, which pins
    // the ordering deterministically (no reliance on scheduler luck).
    //
    // The consent timeout is 1000 ms, not the suite default of 200 ms, for
    // the same reason T3 uses 1000 ms: the tracker rearms itself when it
    // fires, so with a short timeout the tracker can expire a *second*
    // time and publish the pending flag again while the test is still
    // arranging its notify. The long window gives the test a full second
    // to issue the notify before the tracker's own auto-rearm can fire.
    constexpr std::int64_t kTimeoutMs  = 1000;
    constexpr std::int64_t kIntervalMs = 100;
    IceConfig cfg = MakeConfig({kTimeoutMs, kIntervalMs});
    IceTransport t{cfg};
    ASSERT_EQ(t.open(), nimrtc::plugins::kOk);

    std::atomic<int> lost_count{0};
    std::mutex mu;
    std::condition_variable cv;
    bool callback_entered = false;
    bool test_notified = false;

    t.set_on_consent_lost([&] {
        {
            std::lock_guard<std::mutex> lk(mu);
            ++lost_count;
            callback_entered = true;
        }
        cv.notify_all();
        // Block until the test has re-armed the timer.  This also proves
        // the tracker does not hold its internal lock while running the
        // user callback — otherwise this notify would deadlock.
        std::unique_lock<std::mutex> lk(mu);
        cv.wait(lk, [&] { return test_notified; });
    });

    t.force_consent_armed_for_testing();
    t.notify_binding_received();

    bool entered = false;
    {
        std::unique_lock<std::mutex> lk(mu);
        entered = cv.wait_for(lk, 5 * kConsentTimeoutMs * 1ms + 500ms,
                               [&] { return callback_entered; });
    }

    // Re-arm while the callback is still running, then let the callback
    // finish.  The notify must win.
    t.notify_binding_received();
    {
        std::lock_guard<std::mutex> lk(mu);
        test_notified = true;
    }
    cv.notify_all();

    EXPECT_TRUE(entered) << "on_consent_lost never fired";

    // Give the tracker thread a moment to finish its critical section.
    std::this_thread::sleep_for(50ms);

    EXPECT_GE(lost_count.load(), 1);
    EXPECT_FALSE(t.consent_lost_pending())
        << "notify_binding_received() must clear the pending-loss flag even "
           "when it races with the consent-lost callback";

    t.close();
}

// -----------------------------------------------------------------------------
// Bonus — the ITransport base-level callback forwards correctly via dispatch
// -----------------------------------------------------------------------------

TEST(IceConsentFreshness, ITransportInterfaceForwardsConsentLost) {
    // Set the callback through the base interface to make sure the
    // virtual override dispatch lands on the IceTransport implementation.
    IceConfig cfg = MakeConfig();
    IceTransport t{cfg};
    ASSERT_EQ(t.open(), nimrtc::plugins::kOk);

    std::atomic<int> lost_count{0};
    nimrtc::plugins::ITransport* base = static_cast<nimrtc::plugins::ITransport*>(&t);
    base->set_on_consent_lost([&] { ++lost_count; });
    t.force_consent_armed_for_testing();
    t.notify_binding_received();

    const bool fired = WaitFor([&] { return lost_count.load() >= 1; },
                               5 * kConsentTimeoutMs * 1ms + 500ms);
    EXPECT_TRUE(fired);

    t.close();
}


// -----------------------------------------------------------------------------
// R1 — real libjuice traffic must feed the consent tracker
// -----------------------------------------------------------------------------
//
// Regression: the tracker used to be primed only at open()/restart and by
// explicit notify_binding_received() calls. libjuice consumes inbound STUN
// Binding requests on its own thread, so in production the clock never saw
// peer consent: a slow handshake produced an immediate false alarm, and a
// connected pair re-fired every consent_timeout_ms. This test uses NO
// force_consent_armed_for_testing() and NO notify_binding_received():
// only real libjuice connectivity checks may arm and refresh the clock.

TEST(IceConsentFreshness, R1_RealBindingTrafficKeepsConsentFresh) {
    if (is_wsl2()) GTEST_SKIP() << "WSL2 UDP loopback is unreliable";

    // libjuice sends RFC 7675 consent checks every 4-6 s (MIN/MAX_CONSENT_CHECK_PERIOD
    // in agent.h).  The app-level consent timeout must exceed one full keepalive
    // period plus scheduling jitter, so a connected pair's real Binding traffic
    // refreshes the clock before expiry.
    constexpr std::int64_t kTimeoutMs = 8000;

    IceConfig cfg;
    cfg.role = Role::Controlling;
    cfg.bind_address = "127.0.0.1";
    cfg.consent_interval_ms = 100;
    cfg.consent_timeout_ms  = kTimeoutMs;
    cfg.enable_consent_freshness = true;

    IceTransport a{cfg};
    IceTransport b{cfg};
    ASSERT_EQ(a.open(), nimrtc::plugins::kOk);
    ASSERT_EQ(b.open(), nimrtc::plugins::kOk);

    std::atomic<int> lost_a{0};
    std::atomic<int> lost_b{0};
    a.set_on_consent_lost([&] { ++lost_a; });
    b.set_on_consent_lost([&] { ++lost_b; });

    ASSERT_EQ(b.set_remote_description(a.local_description()), nimrtc::plugins::kOk);
    ASSERT_EQ(a.set_remote_description(b.local_description()), nimrtc::plugins::kOk);

    // Both agents reach Connected via real STUN Binding checks, then keep
    // exchanging consent checks on libjuice's 4-6 s keepalive schedule.
    ASSERT_TRUE(WaitFor(
        [&] {
            a.recv();
            b.recv();
            return (a.state() == nimrtc::plugins::IceState::Connected ||
                    a.state() == nimrtc::plugins::IceState::Completed) &&
                   (b.state() == nimrtc::plugins::IceState::Connected ||
                    b.state() == nimrtc::plugins::IceState::Completed);
        },
        15s, 20ms))
        << "loopback ICE did not connect";

    // 1.25x the app-level consent timeout (~10 s): at least one real keepalive
    // from the peer must have refreshed the clock; without the libjuice seam
    // this fires.
    std::this_thread::sleep_for(std::chrono::milliseconds(kTimeoutMs * 5 / 4));
    a.recv();
    b.recv();
    EXPECT_EQ(lost_a.load(), 0)
        << "real peer STUN Binding traffic did not keep A's consent fresh";
    EXPECT_EQ(lost_b.load(), 0)
        << "real peer STUN Binding traffic did not keep B's consent fresh";

    a.close();
    b.close();
}

}  // namespace
