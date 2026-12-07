// ---------------------------------------------------------------------------
// The media send gates (v1.4 — the media send policy)
// ---------------------------------------------------------------------------
//
// Both media paths refuse to ship a packet in two situations:
//
//   1. the DTLS handshake has not completed — ICE completes *before* DTLS,
//      so in the window between the two the capture pump keeps producing
//      frames and the media path would hand them to the transport as
//      **plaintext RTP** (no SRTP key is installed yet).  The peer, also
//      pre-DTLS and therefore unkeyed, parses those packets as ordinary
//      RTP, pushes them into its jitter buffer and asks the decoder to
//      decode frames whose SPS/PPS/IDR has not arrived yet.  Two things
//      follow: the peer's sequence-number space is polluted with frames
//      it will never be able to render, and every one of those decode
//      attempts returns `kErrNotReady` — which this engine used to
//      mis-count as a *decoder error*, i.e. as a dropped frame.
//
//   2. the transport has stopped accepting packets — the DTLS session
//      stays `Connected` after the ICE consent expires, so without this
//      gate the media keeps being encoded and SRTP-protected for a
//      transport that refuses every packet.
//
// The **transport** gate is the same policy in both paths: it is only set
// for a transport that *was* connected and then stopped, so a stream that
// starts before the first connectivity check is unaffected.
//
// The **DTLS** gate is deliberately *not* the same, and the difference is
// load-bearing:
//
//   * the **audio** path requires a DTLS session that exists **and** has
//     reached `Connected`.  A stack with no DTLS at all has no audio
//     path to speak of — the audio codec and the 3A chain are driven
//     from a session that a DTLS peer negotiated.
//
//   * the **video** path is permissive about a *missing* DTLS session:
//     the raw-udp-arq profile and the shell send plaintext media on
//     purpose, and the gate must not silence them.  Only a DTLS session
//     that **exists** and has **not** reached `Connected` blocks the
//     send.
//
// The two policies live here rather than inline in the media paths so
// that the *difference* is written down instead of being rediscovered
// as an accidental divergence between two copies of the same check.
//
// The transport gate is refreshed on the call site as well as in
// `tick()`: the media callbacks run on the encoder's thread, and a gate
// only the engine thread could update would leave a window in which the
// media path sees a stale "connected".

#ifndef NIMRTC_ENGINE_SRC_ENGINE_MEDIA_GATES_HPP
#define NIMRTC_ENGINE_SRC_ENGINE_MEDIA_GATES_HPP

#include <atomic>
#include <memory>

namespace nimrtc::dtls {
class IDtlsSession;
} // namespace nimrtc::dtls

namespace nimrtc::engine::detail {

/**
 * The video path's DTLS gate: ready unless a DTLS session exists and is
 * not yet `Connected`.
 */
inline bool dtls_video_gate_open(
        const std::weak_ptr<nimrtc::dtls::IDtlsSession>& dtls) noexcept {
    auto session = dtls.lock();
    return !session || session->is_connected();
}

/**
 * The audio path's DTLS gate: ready only when a DTLS session exists and
 * has reached `Connected`.
 */
inline bool dtls_audio_gate_open(
        const std::weak_ptr<nimrtc::dtls::IDtlsSession>& dtls) noexcept {
    auto session = dtls.lock();
    return session && session->is_connected();
}

/**
 * Whether the transport has stopped accepting packets.
 *
 * `ice_send_blocked` is set only for a transport that *was* connected and
 * then stopped, so a stream that starts before the first connectivity
 * check is unaffected.
 */
inline bool transport_media_gate_blocked(
        const std::atomic<bool>& ice_send_blocked) noexcept {
    return ice_send_blocked.load(std::memory_order_acquire);
}

} // namespace nimrtc::engine::detail

#endif // NIMRTC_ENGINE_SRC_ENGINE_MEDIA_GATES_HPP
