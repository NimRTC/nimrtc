/**
 * @file v4l2_codec_internal.hpp
 * @brief PRIVATE: construct the M2M codec halves over a caller-chosen device.
 *
 * The public factories (`make_v4l2m2m_encoder` / `make_v4l2m2m_decoder`)
 * always open a real `/dev/videoN` node.  The unit tests need the same
 * codec logic driven by a synthetic device, so the opener is a
 * parameter here instead of a constant.
 *
 * Nothing outside this module's own tests is expected to include it.
 */

#pragma once

#include <memory>

#include <nimrtc/plugins/video_codec.hpp>

#include "v4l2_device.hpp"

namespace nimrtc::v4l2m2m::detail {

/** Build an encoder whose device comes from @p opener. */
std::unique_ptr<plugins::IVideoEncoder> make_encoder_with_opener(
    plugins::VideoCodecConfig cfg, M2mOpener opener);

/** Build a decoder whose device comes from @p opener. */
std::unique_ptr<plugins::IVideoDecoder> make_decoder_with_opener(
    plugins::VideoCodecConfig cfg, M2mOpener opener);

}  // namespace nimrtc::v4l2m2m::detail
