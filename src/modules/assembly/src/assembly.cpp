// =============================================================================
// assembly.cpp — ProfileRegistry, Builder, and JSON helpers implementation
// =============================================================================

#include <fstream>
#include <sstream>
#include <stdexcept>

#include <nlohmann/json.hpp>

#include <nimrtc/assembly/assembly.hpp>
#include <nimrtc/assembly/profiles.hpp>

// Convenience alias so we don't qualify every nlohmann:: call.
using json = nlohmann::json;

namespace nimrtc::assembly {

// ============================================================================
// ProfileRegistry
// ============================================================================

ProfileRegistry::ProfileRegistry() {
    // Static-init: register all built-in profiles at singleton construction.
    // These objects are defined in profiles.hpp and are guaranteed to be
    // initialised before this constructor runs (order is undefined between
    // translation units, but all are guaranteed to be constructed before
    // first use of instance() due to the "static local" idiom).
    profiles_.emplace(std::string{kProfileCall.name},     kProfileCall);
    profiles_.emplace(std::string{kProfileLive.name},      kProfileLive);
    profiles_.emplace(std::string{kProfileTransport.name}, kProfileTransport);
    profiles_.emplace(std::string{kProfileAgent.name},     kProfileAgent);
    profiles_.emplace(std::string{kProfileTeleop.name},   kProfileTeleop);
    profiles_.emplace(std::string{kProfileRelay.name},      kProfileRelay);
    // PROFILE-1 (v0.11.0) v1.1 additions — see docs/profiles.md and
    // ADR-010 §"Schema v1.1 incremental fields".
    profiles_.emplace(std::string{kProfileAgentGateway.name},     kProfileAgentGateway);
    profiles_.emplace(std::string{kProfileRelayAgent.name},       kProfileRelayAgent);
    profiles_.emplace(std::string{kProfileAgentLowLatency.name},  kProfileAgentLowLatency);
    // v1.2 (v1.4.0) — the remote-desktop scene profile.  See
    // docs/plan/remote-desktop-plan.md K3.
    profiles_.emplace(std::string{kProfileRemoteDesktop.name},    kProfileRemoteDesktop);
}

ProfileRegistry& ProfileRegistry::instance() {
    // Meyers' singleton — thread-safe in C++11+.
    static ProfileRegistry inst;
    return inst;
}

void ProfileRegistry::register_profile(Profile p) {
    // insert_or_assign is the C++17 standard map equivalent of unordered_map's
    // C++20 emplace_or_assign. MSVC's STL does not provide emplace_or_assign
    // for std::map (it only ships the unordered_map variant), so we use
    // insert_or_assign which has identical semantics.
    profiles_.insert_or_assign(std::string{p.name}, std::move(p));
}

const Profile* ProfileRegistry::find(std::string_view name) const {
    auto it = profiles_.find(std::string{name});
    if (it != profiles_.end()) {
        return &(it->second);
    }
    return nullptr;
}

std::vector<std::string> ProfileRegistry::all_names() const {
    std::vector<std::string> names;
    names.reserve(profiles_.size());
    for (const auto& [key, _] : profiles_) {
        names.push_back(key);
    }
    return names;
}

// ============================================================================
// Builder
// ============================================================================

Builder& Builder::load_profile(std::string_view name) {
    const ProfileRegistry& reg = ProfileRegistry::instance();
    const Profile* p = reg.find(name);
    if (p != nullptr) {
        profile_ = *p;  // copy the found profile
    }
    // If not found, profile_ is left unchanged (allows building from scratch).
    return *this;
}

Builder& Builder::override_transport(std::string_view name) {
    profile_.transport_name = name;
    return *this;
}

Builder& Builder::override_bwe(BweConfig cfg) {
    profile_.bwe = std::move(cfg);
    return *this;
}

Builder& Builder::override_scheduler(SchedulerConfig cfg) {
    profile_.scheduler = std::move(cfg);
    return *this;
}

Builder& Builder::override_jitter_buffer(JitterBufferConfig cfg) {
    profile_.jitter_buffer = std::move(cfg);
    return *this;
}

Builder& Builder::override_timeline(bool enabled) {
    profile_.timeline_enabled = enabled;
    return *this;
}

Builder& Builder::override_datachannel(bool enabled) {
    profile_.datachannel_enabled = enabled;
    return *this;
}

Profile Builder::build() const {
    return profile_;
}

// ============================================================================
// JSON helpers
// ============================================================================

// Helper: convert a JSON string to a std::string (handles null).
static std::string json_to_string(const json& j) {
    if (j.is_null()) return {};
    return j.get<std::string>();
}

// Helper: convert a JitterBufferConfig::Mode enum to/from string.
static const char* jitter_buffer_mode_to_string(JitterBufferConfig::Mode mode) {
    switch (mode) {
        case JitterBufferConfig::Mode::kLowLatency:   return "low_latency";
        case JitterBufferConfig::Mode::kLive:         return "live";
        case JitterBufferConfig::Mode::kInteractive:  return "interactive";
    }
    return "low_latency";
}

static JitterBufferConfig::Mode string_to_jitter_buffer_mode(std::string_view s) {
    if (s == "live")        return JitterBufferConfig::Mode::kLive;
    if (s == "interactive") return JitterBufferConfig::Mode::kInteractive;
    return JitterBufferConfig::Mode::kLowLatency;  // default
}

// Helper: convert a SchedulerConfig::Strategy enum to/from string.
static const char* scheduler_strategy_to_string(SchedulerConfig::Strategy s) {
    switch (s) {
        case SchedulerConfig::Strategy::kStrictPriority: return "strict_priority";
        case SchedulerConfig::Strategy::kWeightedFair:   return "weighted_fair";
        case SchedulerConfig::Strategy::kFixedRate:      return "fixed_rate";
    }
    return "strict_priority";
}

static SchedulerConfig::Strategy string_to_scheduler_strategy(std::string_view s) {
    if (s == "weighted_fair") return SchedulerConfig::Strategy::kWeightedFair;
    if (s == "fixed_rate")     return SchedulerConfig::Strategy::kFixedRate;
    return SchedulerConfig::Strategy::kStrictPriority;
}

// ---------------------------------------------------------------------------
// transport_from_json — v1.1 `transport` block parser
// ---------------------------------------------------------------------------
//
// Reads the additive `transport` block from a Profile JSON. Missing or
// null `transport` returns a default-constructed `TransportSection`
// (strategy == "" → engine compile-time default). All sub-fields are
// optional; missing keys are left at their default values.
//
// The assembly layer does NOT validate strategy names here — the
// transport layer's `strategy_by_name()` (added in PR3) is the
// authoritative validator. This keeps `assembly/` independent of
// `transport/` (no circular dependency) and lets new strategy names
// be added without touching the loader.
// ---------------------------------------------------------------------------
static TransportSection transport_from_json(const json& root) {
    TransportSection out;
    if (!root.contains("transport") || !root["transport"].is_object()) {
        return out;
    }
    const auto& t = root["transport"];

    out.strategy = json_to_string(t.value("strategy", ""));

    if (t.contains("media") && t["media"].is_object()) {
        const auto& m = t["media"];
        out.media.stack = json_to_string(m.value("stack", ""));
        if (m.contains("max_p99_ms")) {
            out.media.max_p99_ms = m["max_p99_ms"].get<int>();
        }
    }

    if (t.contains("control") && t["control"].is_object()) {
        const auto& c = t["control"];
        out.control.enabled = c.value("enabled", false);
        out.control.stack   = json_to_string(c.value("stack", ""));
        if (c.contains("max_p99_ms")) {
            out.control.max_p99_ms = c["max_p99_ms"].get<int>();
        }
        if (c.contains("freq_hz")) {
            out.control.freq_hz = c["freq_hz"].get<int>();
        }
        out.control.reliability =
            json_to_string(c.value("reliability", ""));
        if (c.contains("ttl_ms")) {
            out.control.ttl_ms = c["ttl_ms"].get<int>();
        }
    }

    return out;
}

// ---------------------------------------------------------------------------
// video_from_json — v1.2 `video` block parser
// ---------------------------------------------------------------------------
//
// Reads the additive `video` block from a Profile JSON.  A missing or
// null `video` returns a default-constructed `VideoSection` (which
// describes a camera-like picture with no resolution floor — the
// behaviour every v1.1 profile has today).
//
// The *spelling* of the enum values is validated here: an unknown
// content type or ladder mode is a configuration error, and the loader
// reports it rather than guessing.  The backend policy string is left
// unvalidated on purpose — the codec seam's `codec_backend_from_string`
// is the authoritative parser, and the assembly layer does not depend
// on the codec seam.
//
// This block is **additive** on top of the flat v1.2 keys
// (`video_codec_preference` and friends) that the same profile may also
// carry: the flat keys are the v1.2 spelling, the block is the
// v1.3 spelling, and a profile that declares both is legal.
// ---------------------------------------------------------------------------
static VideoSection video_from_json(const json& root) {
    VideoSection out;
    if (!root.contains("video") || !root["video"].is_object()) {
        return out;
    }
    const auto& v = root["video"];

    out.codec_name    = json_to_string(v.value("codec_name", ""));
    out.codec_backend = json_to_string(v.value("codec_backend", "auto"));
    out.pixel_format  = json_to_string(v.value("pixel_format", "i420"));
    out.color_range   = json_to_string(v.value("color_range", ""));
    out.color_matrix  = json_to_string(v.value("color_matrix", ""));

    if (v.contains("codec_preference") && v["codec_preference"].is_array()) {
        for (const auto& item : v["codec_preference"]) {
            if (item.is_string()) {
                out.codec_preference.push_back(item.get<std::string>());
            }
        }
    }

    if (v.contains("content_type")) {
        const std::string s = json_to_string(v["content_type"]);
        if (s == "motion")            out.content_type = VideoContentType::kMotion;
        else if (s == "screen")       out.content_type = VideoContentType::kScreen;
        else if (s == "text")         out.content_type = VideoContentType::kText;
        else if (s == "unspecified")  out.content_type = VideoContentType::kUnspecified;
        else {
            throw std::runtime_error(
                "assembly: unknown video.content_type '" + s +
                "' (expected one of: unspecified, motion, screen, text)");
        }
    }

    if (v.contains("ladder_mode")) {
        const std::string s = json_to_string(v["ladder_mode"]);
        if (s == "fixed")              out.ladder_mode = VideoLadderMode::kFixed;
        else if (s == "smoothness")    out.ladder_mode = VideoLadderMode::kSmoothness;
        else if (s == "quality")       out.ladder_mode = VideoLadderMode::kQuality;
        else {
            throw std::runtime_error(
                "assembly: unknown video.ladder_mode '" + s +
                "' (expected one of: fixed, smoothness, quality)");
        }
    }

    if (v.contains("resolution_floor") && v["resolution_floor"].is_object()) {
        const auto& f = v["resolution_floor"];
        out.resolution_floor_width  = f.value("width", 0u);
        out.resolution_floor_height = f.value("height", 0u);
    } else if (v.contains("resolution_floor") &&
               v["resolution_floor"].is_array() &&
               v["resolution_floor"].size() == 2) {
        out.resolution_floor_width  = v["resolution_floor"][0].get<std::uint32_t>();
        out.resolution_floor_height = v["resolution_floor"][1].get<std::uint32_t>();
    }

    return out;
}

// ---------------------------------------------------------------------------
// profile_from_json_file
// ---------------------------------------------------------------------------
Profile profile_from_json_file(const std::string& file_path) {
    std::ifstream file{file_path};
    if (!file) {
        throw std::runtime_error("assembly: cannot open profile JSON file: " + file_path);
    }

    json root;
    try {
        // nlohmann_json's stream-operator `file >> root` does not honour
        // ignore_comments, so we go straight through json::parse() with
        // ignore_comments=true. This allows profile JSON files to contain
        // `//` and `/* */` comments — convenient for documenting fields
        // directly in production config files.
        json::parse(file, /*cb=*/nullptr, /*allow_exceptions=*/true,
                    /*ignore_comments=*/true).swap(root);
    } catch (const json::parse_error& e) {
        throw std::runtime_error("assembly: JSON parse error in " + file_path + ": " + e.what());
    }

    Profile p;

    // -- name (required) -------------------------------------------------------
    p.name = json_to_string(root.value("name", ""));

    // -- plugin name bindings --------------------------------------------------
    p.transport_name  = json_to_string(root.value("transport_name",  "ice"));
    p.sdp_name        = json_to_string(root.value("sdp_name",         "webrtc"));
    p.rtp_name        = json_to_string(root.value("rtp_name",         "webrtc"));
    p.jb_name         = json_to_string(root.value("jb_name",          "adaptive"));
    p.audio3a_name    = json_to_string(root.value("audio3a_name",      "webrtc_apm"));
    p.codec_name      = json_to_string(root.value("codec_name",        "opus"));
    p.bwe_name        = json_to_string(root.value("bwe_name",          "aimd"));
    p.scheduler_name  = json_to_string(root.value("scheduler_name",    "default"));

    // -- feature flags ---------------------------------------------------------
    p.timeline_enabled    = root.value("timeline_enabled",    false);
    p.datachannel_enabled = root.value("datachannel_enabled", false);

    // -- audio format ----------------------------------------------------------
    p.audio_sample_rate_hz = root.value("audio_sample_rate_hz", 48'000u);
    p.audio_channels       = static_cast<std::uint8_t>(root.value("audio_channels", 1));
    p.audio_payload_type  = static_cast<std::uint8_t>(root.value("audio_payload_type", 111));

    // -- BWE config ------------------------------------------------------------
    //
    // JSON schema (kept stable for backward compatibility):
    //   "bwe": {
    //       "impl":                "<plugin id, e.g. aimd>",
    //       "initial_bitrate_bps": <uint32>,   // -> params.initial_bitrate_bps
    //       "max_bitrate_bps":     <uint32>    // -> params.max_bitrate_bps
    //   }
    //
    // All other `plugins::BweConfig` fields fall back to their default
    // values; future schema extension may add `params: { ... }` as a
    // nested object to surface the full canonical config.
    if (root.contains("bwe") && root["bwe"].is_object()) {
        const auto& bwe = root["bwe"];
        p.bwe.impl = json_to_string(bwe.value("impl", "aimd"));
        p.bwe.params.initial_bitrate_bps =
            bwe.value("initial_bitrate_bps", 1'000'000u);
        p.bwe.params.max_bitrate_bps =
            bwe.value("max_bitrate_bps", 10'000'000u);
    }

    // -- jitter buffer config --------------------------------------------------
    if (root.contains("jitter_buffer") && root["jitter_buffer"].is_object()) {
        const auto& jb = root["jitter_buffer"];
        p.jitter_buffer.impl            = json_to_string(jb.value("impl", "adaptive"));
        p.jitter_buffer.mode            = string_to_jitter_buffer_mode(
            json_to_string(jb.value("mode", "low_latency")));
        p.jitter_buffer.initial_delay_ms = jb.value("initial_delay_ms", 40);
        p.jitter_buffer.min_delay_ms     = jb.value("min_delay_ms",     10);
        p.jitter_buffer.max_delay_ms     = jb.value("max_delay_ms",    200);
    }

    // -- scheduler config -------------------------------------------------------
    if (root.contains("scheduler") && root["scheduler"].is_object()) {
        const auto& sc = root["scheduler"];
        p.scheduler.enabled = sc.value("enabled", true);
        p.scheduler.strategy = string_to_scheduler_strategy(
            json_to_string(sc.value("strategy", "strict_priority")));
        p.scheduler.control_weight     = static_cast<std::uint8_t>(sc.value("control_weight", 10));
        p.scheduler.audio_weight       = static_cast<std::uint8_t>(sc.value("audio_weight", 8));
        p.scheduler.video_weight       = static_cast<std::uint8_t>(sc.value("video_weight", 4));
        p.scheduler.best_effort_weight = static_cast<std::uint8_t>(sc.value("best_effort_weight", 1));

        // `impl` is the plugin id resolved through PluginRegistry. Older
        // profile JSON files predate this field — auto-fill from the
        // Strategy so they continue to round-trip.
        const std::string impl_explicit = json_to_string(sc.value("impl", ""));
        p.scheduler.impl = impl_explicit.empty()
            ? std::string{default_impl_for(p.scheduler.strategy)}
            : impl_explicit;

        // `params` is the plugins::SchedulerConfig (avg packet size,
        // queue depth, keyframe protection). Optional — the default
        // constructed struct is fine for typical usage.
        if (sc.contains("params") && sc["params"].is_object()) {
            const auto& ps = sc["params"];
            p.scheduler.params.avg_packet_size_bytes =
                ps.value("avg_packet_size_bytes", 1200u);
            p.scheduler.params.max_queue_depth =
                ps.value("max_queue_depth",     8192u);
            p.scheduler.params.protect_keyframes =
                ps.value("protect_keyframes",   true);
        }
    }

    // -- v1.1 transport section (additive) ------------------------------------
    p.transport = transport_from_json(root);

    // -- v1.2 video scene configuration (additive) ---------------------------
    //
    // All four keys are OPTIONAL in the schema: a v1.1 profile that does
    // not declare them loads with the engine defaults below, which is the
    // same "optional block, absent → defaults" contract the v1.1
    // `transport` block follows.  `root.value()` returns the supplied
    // default when the key is missing or null.
    p.video_codec_preference =
        json_to_string(root.value("video_codec_preference", "h264"));
    p.video_resolution_floor =
        json_to_string(root.value("video_resolution_floor", "720p"));
    p.video_ladder_mode =
        json_to_string(root.value("video_ladder_mode", "quality"));
    p.video_content_type =
        json_to_string(root.value("video_content_type", "camera"));

    // -- v1.3 additive: the nested `video` block ---------------------------
    //
    // The block is OPTIONAL: a profile that does not declare it loads
    // with the `VideoSection` defaults (a camera-like picture with no
    // resolution floor).  The block is the richer spelling of the same
    // scene: it can name the codec *order* (a list), the backend policy
    // and the exact floor in pixels — things the flat keys cannot say.
    p.video = video_from_json(root);

    // -- v1.2 additive: the declared per-stream bandwidth shares ------------
    //
    // The block is OPTIONAL: a profile that does not declare it loads with
    // an empty map, which means "every stream splits the pool evenly"
    // (the engine's default weight is 1).
    //
    // The shape is `{ "<stream_id>": <weight>, ... }` — an object whose
    // values are non-negative integers.  A malformed entry (a non-integer
    // value, a negative one) is **skipped** rather than failing the whole
    // load: a weight is a hint about the split, and a bad hint must not
    // make an otherwise-valid profile unusable.  The schema is the
    // validator (it rejects the profile outright); the loader is the
    // tolerant reader.
    p.video_stream_weights.clear();
    if (root.contains("video_stream_weights") &&
        root["video_stream_weights"].is_object()) {
        for (const auto& entry : root["video_stream_weights"].items()) {
            if (!entry.key().empty() && entry.value().is_number_integer()) {
                const auto weight = entry.value().get<std::int64_t>();
                if (weight >= 0) {
                    p.video_stream_weights[entry.key()] =
                        static_cast<std::uint32_t>(weight);
                }
            }
        }
    }

    // -- v1.2 additive: the dead-man watchdog (plan G6) --------------------
    //
    // The block is OPTIONAL: a profile that does not declare it loads
    // disabled, so every v1.0/v1.1/v1.2 profile keeps its behaviour.
    // Shape: `"deadman": { "enabled": bool, "timeout_ms": int }`.
    if (root.contains("deadman") && root["deadman"].is_object()) {
        const auto& dm = root["deadman"];
        p.deadman_enabled    = dm.value("enabled", false);
        p.deadman_timeout_ms = dm.value("timeout_ms", 0u);
    }

    return p;
}

// ---------------------------------------------------------------------------
// profile_to_json_string
// ---------------------------------------------------------------------------
std::string profile_to_json_string(const Profile& p) {
    json root;

    root["name"]                 = std::string{p.name};
    root["transport_name"]       = std::string{p.transport_name};
    root["sdp_name"]             = std::string{p.sdp_name};
    root["rtp_name"]             = std::string{p.rtp_name};
    root["jb_name"]              = std::string{p.jb_name};
    root["audio3a_name"]         = std::string{p.audio3a_name};
    root["codec_name"]           = std::string{p.codec_name};
    root["bwe_name"]             = std::string{p.bwe_name};
    root["scheduler_name"]       = std::string{p.scheduler_name};

    root["timeline_enabled"]     = p.timeline_enabled;
    root["datachannel_enabled"]  = p.datachannel_enabled;

    root["audio_sample_rate_hz"] = p.audio_sample_rate_hz;
    root["audio_channels"]       = p.audio_channels;
    root["audio_payload_type"]  = p.audio_payload_type;

    // BWE sub-object — keep the legacy top-level schema so existing profile
    // JSONs continue to round-trip. We serialise `params.initial_bitrate_bps`
    // / `params.max_bitrate_bps` at the top level (the canonical
    // `plugins::BweConfig` lives at `params`, but the on-disk layout is
    // intentionally flat for backward compatibility).
    root["bwe"] = json::object();
    root["bwe"]["impl"]                 = std::string{p.bwe.impl};
    root["bwe"]["initial_bitrate_bps"] = p.bwe.params.initial_bitrate_bps;
    root["bwe"]["max_bitrate_bps"]     = p.bwe.params.max_bitrate_bps;

    // JitterBuffer sub-object
    root["jitter_buffer"] = json::object();
    root["jitter_buffer"]["impl"]           = std::string{p.jitter_buffer.impl};
    root["jitter_buffer"]["mode"]           = jitter_buffer_mode_to_string(p.jitter_buffer.mode);
    root["jitter_buffer"]["initial_delay_ms"] = p.jitter_buffer.initial_delay_ms;
    root["jitter_buffer"]["min_delay_ms"]   = p.jitter_buffer.min_delay_ms;
    root["jitter_buffer"]["max_delay_ms"]   = p.jitter_buffer.max_delay_ms;

    // Scheduler sub-object
    root["scheduler"] = json::object();
    root["scheduler"]["enabled"]             = p.scheduler.enabled;
    root["scheduler"]["strategy"]            = scheduler_strategy_to_string(p.scheduler.strategy);
    root["scheduler"]["control_weight"]     = p.scheduler.control_weight;
    root["scheduler"]["audio_weight"]       = p.scheduler.audio_weight;
    root["scheduler"]["video_weight"]        = p.scheduler.video_weight;
    root["scheduler"]["best_effort_weight"]  = p.scheduler.best_effort_weight;

    // Plugin binding (new in P1 — absent on legacy profiles).
    // We emit `impl` as the resolved value (after default-filling), so
    // the round-trip is byte-identical even when the source JSON omits
    // `impl`. The legacy fields above remain first-class for backwards
    // compatibility.
    root["scheduler"]["impl"] = std::string{resolve_scheduler_impl(p.scheduler)};

    // Runtime parameters (plugins::SchedulerConfig). Always emitted so
    // a downstream consumer that only reads `impl + params` doesn't have
    // to special-case missing fields.
    root["scheduler"]["params"] = json::object();
    root["scheduler"]["params"]["avg_packet_size_bytes"] =
        p.scheduler.params.avg_packet_size_bytes;
    root["scheduler"]["params"]["max_queue_depth"] =
        p.scheduler.params.max_queue_depth;
    root["scheduler"]["params"]["protect_keyframes"] =
        p.scheduler.params.protect_keyframes;

    // v1.1 additive `transport` block. Always emitted when non-default
    // (i.e. when strategy is non-empty OR the media/control blocks carry
    // non-default values). This keeps v1.0 round-trips byte-identical
    // (no `transport` field) while v1.1 profiles carry the full block.
    if (!p.transport.strategy.empty() ||
        !p.transport.media.stack.empty() ||
        p.transport.control.enabled) {
        json t = json::object();
        if (!p.transport.strategy.empty()) {
            t["strategy"] = p.transport.strategy;
        }
        // Always emit `media` / `control` sub-objects when the strategy
        // is set; this makes the JSON self-documenting and the round-trip
        // symmetric with the parser.
        t["media"] = json::object();
        t["media"]["stack"] = p.transport.media.stack;
        if (p.transport.media.max_p99_ms.has_value()) {
            t["media"]["max_p99_ms"] = *p.transport.media.max_p99_ms;
        }
        t["control"] = json::object();
        t["control"]["enabled"] = p.transport.control.enabled;
        t["control"]["stack"]   = p.transport.control.stack;
        if (p.transport.control.max_p99_ms.has_value()) {
            t["control"]["max_p99_ms"] = *p.transport.control.max_p99_ms;
        }
        if (p.transport.control.freq_hz.has_value()) {
            t["control"]["freq_hz"] = *p.transport.control.freq_hz;
        }
        if (!p.transport.control.reliability.empty()) {
            t["control"]["reliability"] = p.transport.control.reliability;
        }
        if (p.transport.control.ttl_ms.has_value()) {
            t["control"]["ttl_ms"] = *p.transport.control.ttl_ms;
        }
        root["transport"] = std::move(t);
    }

    // v1.2 additive video-scene keys.  Always emitted so the key set is
    // self-documenting and the round-trip is symmetric with the parser
    // (which fills the same defaults for a v1.1 profile that omits
    // them).  A v1.1 profile therefore parses to the same values the
    // serialiser writes — the schema change stays strictly additive.
    root["video_codec_preference"] = std::string{p.video_codec_preference};
    root["video_resolution_floor"] = std::string{p.video_resolution_floor};
    root["video_ladder_mode"]      = std::string{p.video_ladder_mode};
    root["video_content_type"]     = std::string{p.video_content_type};

    // v1.2 additive: the declared per-stream bandwidth shares.  Emitted
    // only when the profile actually declares one, so a v1.1 profile
    // still round-trips byte-identically (the block is absent, not
    // empty).  The key order is the map's own order (std::map is
    // ordered), so the output is deterministic.
    if (!p.video_stream_weights.empty()) {
        json w = json::object();
        for (const auto& [id, weight] : p.video_stream_weights) {
            w[id] = weight;
        }
        root["video_stream_weights"] = std::move(w);
    }

    // v1.3 additive: the nested `video` block.  Emitted when it carries
    // something (no `video` field) while a remote-desktop profile
    // carries the full picture.  A profile that leaves the block at its
    // defaults round-trips byte-identically.
    if (!p.video.codec_name.empty() ||
        !p.video.codec_preference.empty() ||
        p.video.content_type != VideoContentType::kUnspecified ||
        p.video.ladder_mode != VideoLadderMode::kFixed ||
        p.video.resolution_floor_width != 0 ||
        p.video.resolution_floor_height != 0) {
        json v = json::object();
        if (!p.video.codec_name.empty()) {
            v["codec_name"] = p.video.codec_name;
        }
        if (!p.video.codec_preference.empty()) {
            v["codec_preference"] = p.video.codec_preference;
        }
        v["codec_backend"] = p.video.codec_backend;
        switch (p.video.content_type) {
        case VideoContentType::kMotion:  v["content_type"] = "motion";  break;
        case VideoContentType::kScreen:  v["content_type"] = "screen";  break;
        case VideoContentType::kText:    v["content_type"] = "text";    break;
        case VideoContentType::kUnspecified:
        default:                        v["content_type"] = "unspecified"; break;
        }
        switch (p.video.ladder_mode) {
        case VideoLadderMode::kSmoothness: v["ladder_mode"] = "smoothness"; break;
        case VideoLadderMode::kQuality:    v["ladder_mode"] = "quality";    break;
        case VideoLadderMode::kFixed:
        default:                           v["ladder_mode"] = "fixed";      break;
        }
        if (p.video.resolution_floor_width != 0 ||
            p.video.resolution_floor_height != 0) {
            v["resolution_floor"] = json::array({p.video.resolution_floor_width,
                                                 p.video.resolution_floor_height});
        }
        if (!p.video.pixel_format.empty()) {
            v["pixel_format"] = p.video.pixel_format;
        }
        if (!p.video.color_range.empty()) {
            v["color_range"] = p.video.color_range;
        }
        if (!p.video.color_matrix.empty()) {
            v["color_matrix"] = p.video.color_matrix;
        }
        root["video"] = std::move(v);
    }

    // v1.2 additive: the dead-man watchdog (plan G6).  Emitted only when
    // the profile enables it, so every existing profile round-trips
    // byte-identically (the block is absent, not disabled).
    if (p.deadman_enabled) {
        json dm = json::object();
        dm["enabled"] = true;
        if (p.deadman_timeout_ms != 0) {
            dm["timeout_ms"] = p.deadman_timeout_ms;
        }
        root["deadman"] = std::move(dm);
    }

    return root.dump(/*indent=*/2);
}

}  // namespace nimrtc::assembly
