/**
 * @file src/engine/src/engine_audio_bitrate_ceiling.cpp
 * @brief PRIVATE engine TU: the audio bitrate ceiling rule (one place).
 *
 * v1-transport-manager-pacing (A4b4): the rule moved here from
 * `NimRTCEngine::resolve_audio_bitrate_ceiling()` (`engine_media.cpp`).
 * The engine method forwards here, and the `TransportManager` pacing
 * split calls here directly — single implementation, no drift.
 */
#include "engine_audio_bitrate_ceiling.hpp"

namespace nimrtc::engine::detail {

/** Default audio encoder bitrate for a mono stream, in bits per second.
 *
 *  The engine is the policy layer for the audio path, so it owns the
 *  default bitrate the codec plugin is configured with.  32 kbps is the
 *  mono number every browser negotiates; 64 kbps is the stereo one. */
constexpr int kDefaultAudioBitrateMonoBps   = 32000;
constexpr int kDefaultAudioBitrateStereoBps = 64000;

int resolve_audio_bitrate_ceiling(const EngineConfig& config) noexcept {
    if (config.audio_bitrate_bps > 0) return config.audio_bitrate_bps;
    // The codec default: 32 kbps for mono, 64 kbps for stereo.
    return config.pcm_channels >= 2 ? kDefaultAudioBitrateStereoBps
                                    : kDefaultAudioBitrateMonoBps;
}

}  // namespace nimrtc::engine::detail
