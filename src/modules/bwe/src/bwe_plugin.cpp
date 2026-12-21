/**
 * @file src/modules/bwe/src/bwe_plugin.cpp
 * @brief Plugin adapter + PluginFactory for nimrtc::bwe.
 *
 * Wires the concrete `bwe::Bwe` (AIMD) implementation into the
 * `plugins::IBwe` seam and registers it under the id `"aimd"`,
 * plus the opt-in `bwe::GoogCcBwe` (delay+loss hybrid) under the id
 * `"goog-cc"` (v1.1 Q1). The registry's `get_bwe()` picks whichever id
 * the engine / scheduler asks for; the engine default stays `"aimd"`.
 *
 * Two variants of the Goog-CC estimator share that implementation and are
 * registered under their own ids, so neither changes `"goog-cc"`:
 * `"goog-cc-startup"` (the Hystart-lite startup probe) and
 * `"goog-cc-legacy-trend"` (the pre-v1.5 inter-arrival-spacing delay
 * criterion, kept for A/B and regression bisects).
 *
 * Per ADR-001 + the MSVC static-link workaround (see audio3a / ice):
 * explicit-registration entry point `register_default_plugins()` forces
 * the .obj (with its registrar) into the consumer's link.
 */

#include <nimrtc/bwe/bwe.hpp>
#include <nimrtc/core/log.hpp>
#include <nimrtc/core/registry.hpp>

namespace nimrtc::bwe {

// ---------------------------------------------------------------------------
// AIMD factory
// ---------------------------------------------------------------------------

/** Concrete factory producing AIMD `Bwe` instances. */
class AimdPluginFactory final : public plugins::IBweFactory {
public:
    std::string_view id()          const noexcept override { return "aimd"; }
    std::string_view display_name()const noexcept override {
        return "AIMD bandwidth estimator (P1 default; windowed loss ratio)";
    }
    plugins::IBwe* create(plugins::BweConfig config) const override {
        return new Bwe(config);
    }
};

/** Concrete factory producing opt-in `GoogCcBwe` instances. */
class GoogCcPluginFactory final : public plugins::IBweFactory {
public:
    std::string_view id()          const noexcept override { return "goog-cc"; }
    std::string_view display_name()const noexcept override {
        return "Goog-CC hybrid bandwidth estimator (delay+loss, opt-in)";
    }
    plugins::IBwe* create(plugins::BweConfig config) const override {
        return new GoogCcBwe(config);
    }
};

// The startup-probed Goog-CC (v1.4.x Track C, C4): the same estimator
// with the Hystart-lite startup probe switched on.  Opt-in under its own
// id so the default stays "aimd" and "goog-cc" keeps its exact behaviour.
class GoogCcStartupPluginFactory final : public plugins::IBweFactory {
public:
    std::string_view id()          const noexcept override { return "goog-cc-startup"; }
    std::string_view display_name()const noexcept override {
        return "Goog-CC with the Hystart-lite startup probe (opt-in)";
    }
    plugins::IBwe* create(plugins::BweConfig config) const override {
        config.startup_probe_factor = 1.25;
        return new GoogCcBwe(config);
    }
};

// The pre-v1.5 spacing trend (p3-googcc-trendline Design 5): the same
// estimator reading the arrival series the old way.  Kept registered so an
// A/B or a regression bisect can select it by id, without touching code.
class GoogCcLegacyTrendPluginFactory final : public plugins::IBweFactory {
public:
    std::string_view id()          const noexcept override { return "goog-cc-legacy-trend"; }
    std::string_view display_name()const noexcept override {
        return "Goog-CC with the pre-v1.5 inter-arrival-spacing trend (opt-in)";
    }
    plugins::IBwe* create(plugins::BweConfig config) const override {
        config.legacy_arrival_trend = true;
        return new GoogCcBwe(config);
    }
};

// ---------------------------------------------------------------------------
// Public registration entry point
// ---------------------------------------------------------------------------

namespace detail {

void do_register_default_plugins() noexcept {
    // static ⇒ address stable for process lifetime; runs once at first call.
    static const struct Registrar {
        Registrar() {
            static AimdPluginFactory s_factory{};
            nimrtc::core::PluginRegistry::instance().register_bwe(
                std::string_view{s_factory.id()}, &s_factory);
            static GoogCcPluginFactory s_goog_cc_factory{};
            nimrtc::core::PluginRegistry::instance().register_bwe(
                std::string_view{s_goog_cc_factory.id()},
                &s_goog_cc_factory);
            static GoogCcStartupPluginFactory s_goog_cc_startup_factory{};
            nimrtc::core::PluginRegistry::instance().register_bwe(
                std::string_view{s_goog_cc_startup_factory.id()},
                &s_goog_cc_startup_factory);
            static GoogCcLegacyTrendPluginFactory s_goog_cc_legacy_factory{};
            nimrtc::core::PluginRegistry::instance().register_bwe(
                std::string_view{s_goog_cc_legacy_factory.id()},
                &s_goog_cc_legacy_factory);
        }
    } s_registrar;
    (void)s_registrar;
}

} // namespace detail

// Non-inline (declared in bwe.hpp via registry.hpp forward declaration) so
// the symbol is guaranteed in nimrtc_bwe.lib for consumers that link via
// static lib + PluginRegistry.
void register_default_plugins() noexcept {
    static const int once = []() {
        detail::do_register_default_plugins();
        return 1;
    }();
    (void)once;
}

} // namespace nimrtc::bwe
