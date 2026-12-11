# NimRTC Architecture (English)

> **This is a derivative of the canonical document.**
> The truth source is [`docs/zh/architecture.md`](../zh/architecture.md)
> (ADR-012: Chinese is canonical).  This English page covers the parts a
> new contributor needs first: the layer model, the plugin seam and the
> data path.  When the two disagree, the Chinese document wins.

## One core, two shapes

NimRTC is a native C++20 WebRTC implementation.  The same layered core
builds both a **client app** (calls, playback) and a **server app**
(in-process relay, gateway): the application shape consumes the core and
never the other way around.

```
┌────────────────────────────────────────────────────────────┐
│ application shape (assembles the core; never depended on)  │
│   client app          server app                           │
│   capture / render    relay / gateway / recording hooks     │
└────────────────────────────────────────────────────────────┘
┌────────────────────────────────────────────────────────────┐
│ L3  session    SDP · tracks / streams · BUNDLE · RTCP · DC  │
├────────────────────────────────────────────────────────────┤
│ L2  quality    jitter buffer · BWE · 3A · codec wrapping    │
├────────────────────────────────────────────────────────────┤
│ L1  transport  ICE · DTLS · SRTP · RTP/RTCP · SCTP · sched  │
├────────────────────────────────────────────────────────────┤
│ L0  base       buffers · clock / timeline · executor · stats│
└────────────────────────────────────────────────────────────┘
        dependencies point down only; lower layers never
        depend on upper ones
```

Trimming a deployment is a CMake dependency-list change, not an
architecture change: a pure relay skips L2, and a transport-only gateway
takes the negotiation subset of L0 + L1 + L3.

## The rules

1. **Strict layering.**  A lower layer never depends on an upper one;
   modules talk through abstract interfaces only.
2. **Each module compiles and tests alone** as its own CMake target.
3. **No global mutable state.**  Every module is instance-based, which
   is the hard prerequisite for many concurrent sessions in one process.
4. **Trimming is an architecture property**, expressed in the CMake
   dependency list.

These rules are enforced by `tools/check_engine_layering.py`, not only
by review.

## The plugin seam

Abstractions exist only where there is a real need for more than one
implementation.  The engine talks to concrete modules through
`plugins::I*` interfaces; the assembly layer (`nimrtc_assembly` +
`Engine::Builder`) binds implementations per scene profile.

| Seam | Abstract point | Known directions | Default |
|---|---|---|---|
| Crypto backend | DTLS library, SRTP cipher | wolfSSL + libsrtp / GM (SM2/SM4) | international suite |
| BWE | send-bitrate controller | AIMD / simplified Goog-CC style | AIMD |
| Jitter buffer | audio/video strategy | call / streaming / intercom | call |
| 3A | AEC / ANS / AGC | built-in / third-party / off | off-able |
| Codec | decoder injection + payload wrapping | H.264 / H.265 / VP9 / AV1 / Opus | wrapping only, no bundled codec by default |
| DataChannel semantics | per-stream reliability / ordering / priority | browser subset / engine extensions | engine extensions |

Two concrete modules are **not** replaceable, by design (ADR-025):
`sdp` (the contract every component reads) and `rtp` (the zero-allocation
hot path).  Everything else in the engine's internals goes through the
seam.

## The data path

**Outbound.**  A frame or audio block enters the engine, the pipeline
encodes it, the payload module packetizes it (STAP-A / FU-A for H.264,
etc.), `rtp::PacketBuilder` writes the RTP header, SRTP protects it and
the scheduler paces it onto the socket.  Every stage is timed and the
timings surface in `Engine::Stats` (`video_stage_*`).

**Inbound.**  The socket feeds ICE/DTLS, SRTP unprotects, the RTP parser
demuxes by SSRC, the jitter buffer orders, the receiver assembles the
frame, the codec decodes and the sink renders.  NACK / PLI / REMB /
transport-cc feedback travel back on the same session (RTCP), and the
receiver's counters (`video_feedback_rx_*`) name every report type.

**Observability.**  Modules emit statistics into a registry; the engine
reads them as a named snapshot (`stats_snapshot()`) with a sequence
number and timestamp, and `stats_delta_since()` turns two readings into
an interval increment.  The field list is generated from the header
(`docs/api/stats_field_reference.md`) and `examples/stats-dump/` writes a
snapshot stream as JSONL for the viewer in `examples/stats-dump/viewer/`.

## Where to go deeper

- The canonical document: [`docs/zh/architecture.md`](../zh/architecture.md)
  (scene profiles §2.6, protocol compatibility §4, media pipeline §6,
  data plane §8, GM compliance §10).
- Decision records: [`docs/adr/`](../adr/).
- The engine API: [`docs/api/engine_api.md`](../api/engine_api.md).
- Build options: [`README.md`](../../README.md) and `CMakePresets.json`.
