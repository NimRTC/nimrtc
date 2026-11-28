/**
 * @file src/engine/src/engine_audio_bitrate_ceiling.hpp
 * @brief PRIVATE engine collaborator: the audio bitrate ceiling rule.
 *
 * This header is PRIVATE: it is not installed and no public header
 * includes it (Layout Invariant 4).
 *
 * v1-transport-manager-pacing (A4b4): the rule used to live in
 * `NimRTCEngine::resolve_audio_bitrate_ceiling()` (`engine_media.cpp`).
 * The pacing split in `TransportManager` needs the same number, so the
 * rule is extracted here — **one implementation**, both sides read it,
 * and the two cannot drift.
 */
#pragma once

#include <nimrtc/engine/engine.hpp>

namespace nimrtc::engine::detail {

/** The audio encoder ceiling, in bits per second.
 *
 *  `config.audio_bitrate_bps` when the host configured one, otherwise the
 *  codec default for the channel count (32 kbps mono / 64 kbps stereo). */
int resolve_audio_bitrate_ceiling(const EngineConfig& config) noexcept;

}  // namespace nimrtc::engine::detail
