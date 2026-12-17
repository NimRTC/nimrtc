/**
 * @file nimrtc/v4l2m2m/v4l2m2m_codec.hpp
 * @brief V4L2 Memory-to-Memory (M2M) hardware codec entry points.
 *
 * ## Why this module exists
 *
 * The other hardware codec backends in this tree serve desktops and
 * servers: NVENC / NVDEC (NVIDIA), VA-API (Intel / AMD), AMF (AMD),
 * QSV (Intel), DXVA (Windows), MediaCodec (Android).  The embedded SoCs
 * that a robot actually carries -- Rockchip (MPP), NVIDIA Jetson, Allwinner,
 * NXP i.MX -- expose their video encoder and decoder through the kernel's
 * **V4L2 Memory-to-Memory** interface: one `/dev/videoN` node that takes a
 * raw frame on its OUTPUT queue and returns a compressed frame on its
 * CAPTURE queue (or the reverse).  Without this backend, an embodied
 * device can only encode on the CPU -- which is exactly the battery and
 * thermal budget it does not have.
 *
 * ## Availability semantics
 *
 * `available()` is an honest probe, in the same spirit as
 * `nvcodec::nvenc_codec_available()`: it enumerates the `/dev/video*`
 * nodes, asks each one whether it is an M2M node (`V4L2_CAP_VIDEO_M2M`
 * or `V4L2_CAP_VIDEO_M2M_MPLANE`) and whether it accepts the pixel
 * format in question.  A host without such a node -- or with a node that
 * only does capture, like a camera -- reports false, and the factory's
 * `open()` then returns `kErrUnsupported` rather than crashing or
 * claiming success.
 *
 * On a non-Linux host every entry point still exists (the module
 * compiles everywhere) but reports "not available" and returns
 * nullptr.
 *
 * ## Layout
 *
 * Per Layout Invariant 3 this module is self-contained: its own
 * CMakeLists.txt, include/, src/ and tests/.  It depends only on
 * nimrtc::core, nimrtc::plugins and nimrtc::video_frame -- the seams it
 * implements -- and on the Linux kernel headers on Linux.
 */

#pragma once

// Stability classification: NIMRTC_API_UNSTABLE (new backend, the
// interface may still move; see ADR-015).
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <nimrtc/core/api_version.hpp>
#include <nimrtc/plugins/video_codec.hpp>

namespace nimrtc::v4l2m2m {

/** One M2M-capable device node, as the probe found it. */
struct NIMRTC_API_UNSTABLE DeviceInfo {
    /** The device path, e.g. "/dev/video10". */
    std::string path;
    /** The driver's card name ("rkisp", "hantro-vpu", ...). */
    std::string card;
    /** The driver name from VIDIOC_QUERYCAP. */
    std::string driver;
    /** True when the node is M2M multi-planar. */
    bool multiplanar = false;
};

/**
 * @brief Enumerate the M2M-capable V4L2 nodes on this host.
 *
 * Empty on a non-Linux host, and on a Linux host with no M2M device.
 */
NIMRTC_API_UNSTABLE std::vector<DeviceInfo> enumerate_m2m_devices() noexcept;

/**
 * @brief True iff some M2M node can do @p kind in @p direction.
 *
 * @param kind  The codec family (H.264 / H.265 / AV1).
 * @param encode true = encoder direction, false = decoder.
 */
NIMRTC_API_UNSTABLE bool codec_available(plugins::VideoCodecKind kind, bool encode) noexcept;

/** Create an M2M hardware encoder for @p cfg.  nullptr when unavailable
 *  (the caller owns the open() step and will see kErrUnsupported). */
NIMRTC_API_UNSTABLE std::unique_ptr<plugins::IVideoEncoder>
make_v4l2m2m_encoder(plugins::VideoCodecConfig cfg);

/** Create an M2M hardware decoder.  nullptr when unavailable. */
NIMRTC_API_UNSTABLE std::unique_ptr<plugins::IVideoDecoder>
make_v4l2m2m_decoder(plugins::VideoCodecConfig cfg);

/**
 * @brief Register the "v4l2m2m" factories with the plugin registry.
 *
 * Idempotent.  The module's build can call it from its own registration
 * entry point; tests call it directly.
 */
NIMRTC_API_UNSTABLE void register_default_plugins() noexcept;

}  // namespace nimrtc::v4l2m2m
