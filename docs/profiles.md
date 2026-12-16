# NimRTC Profile Library

Single-page index of every Profile shipped with NimRTC. Profiles are the
**canonical, JSON-serialisable** assembly unit (see ADR-010 +
[`assembly.hpp`](../src/modules/assembly/include/nimrtc/assembly/assembly.hpp)),
designed to be safely round-tripped across processes, persisted to disk,
and diff-reviewed in pull requests.

## Profile matrix (10 profiles)

| name | use case | jb | audio3a | codec | bwe | datachannel | distinguishing feature |
|------|----------|----|---------|-------|-----|-------------|------------------------|
| `call` | 1:1 bidirectional voice call | adaptive / low_latency / 40 ms | webrtc_apm | opus | aimd | no | P1 default; balanced latency ↔ quality |
| `live` | live broadcast (one-way server push) | adaptive / live / 80 ms | webrtc_apm | opus | aimd (2/20 Mbps) | no | weighted_fair scheduler; 2 Mbps initial BWE |
| `transport` | embedded ICE transport gateway | none | none | none | none | no | pure SRTP passthrough; no L2 processing |
| `agent` | AI Agent SDK (1:1 voice/text) | adaptive / low_latency / 30 ms | webrtc_apm | opus | aimd (.5/5 Mbps) | yes | timeline + DC for Agent observability |
| `teleop` | robot teleoperation | adaptive / low_latency / 20 ms | none | opus | aimd (2/20 Mbps) | yes | control_weight=20 (twice call's 10); strict-priority |
| `relay` | server-side relay gateway (forwarding) | none | none | none | none | no | `relay_enabled` marker; `max_sessions_per_engine`=32 |
| `relay-agent` | relay + AI Agent hybrid (N:1) | none (relay) | webrtc_apm (Agent side) | none (relay) | none (relay) | yes | `relay_enabled`+`agent_gateway_enabled` markers; timeline re-calibration on egress |
| `agent-gateway` | server-side Agent media gateway | adaptive / low_latency / 30 ms | webrtc_apm (tap surface) | opus | aimd (.5/5 Mbps) | yes | exposes pre/post-3A PCM tap for ASR / wake-word / VAD |
| `agent-low-latency` | Agent SDK's lowest-latency variant | adaptive / low_latency / 20 ms | webrtc_apm (AGC off) | opus (FEC off) | aimd (.5/5 Mbps) | yes | `agent_low_latency` marker; AGC level estimator off; Opus FEC off |
| `remote-desktop` | remote-desktop scene (screen + control) | adaptive / low_latency / 30 ms | webrtc_apm | opus | aimd (2/20 Mbps) | yes | `video_content_type="screen"`; 720p resolution floor; smoothness-first ladder; control on a separate `raw-udp-arq` stack |

> **Not shipped: `cloudgame`** (cloud rendering / streaming). It is a long-term
> candidate, not part of the official Profile set — `profiles/cloudgame.json`
> does not exist and `assembly` has no `kProfileCloudGame`. Rationale and
> follow-up: [`docs/plan/v1.1-plan.md`](plan/v1.1-plan.md) §2 Track V.

### When to pick each profile

**`call`** — Default for any 1:1 voice call (VoIP, customer support, voice
chat). Balanced latency / quality trade-offs.

**`live`** — Server-to-many broadcast (CDN push, webinar, livestream).
Higher buffer depth to absorb burst re-ordering. Use weighted_fair because
audio and video share the link.

**`transport`** — Embedded gateway / protocol translator / test harness
where the engine is only there to terminate DTLS-SRTP and forward packets.
Skips all media processing.

**`agent`** — AI Agent SDK's standard profile for 1:1 voice/text
interaction. Enables DataChannel (for control / state / partials) and
timeline (for mouth-to-ASR latency tracking).

**`teleop`** — Remote-controlled robot / drone / vehicle. Strict-priority
scheduler with control_weight=20 ensures control commands preempt
everything else. 20 ms JB initial delay is the tightest v1.0 option.

The dead-man watchdog is **on** for teleop (`deadman.enabled = true`,
`timeout_ms = 500`): when the operator's control heartbeats stop arriving
for the timeout, the engine trips once (`set_on_deadman`), the device side
enters its safe state, and a recovery is reported when the link returns.
The judge is skipped while the control channel is inactive (no heartbeat
path → no false trip), and it never fires twice for the same state.
`EngineConfig::deadman_enabled` / `deadman_timeout_ms` carry it; the
defaults are off, so every other profile is unchanged.

The control plane rides the same transport stack as media for teleop
(`transport.strategy = "teleop-ultra-low-latency"`: both planes are
`raw-udp-arq`, §5.3 Rule 2). That is what protects the 200 Hz control
stream from a saturated video path: the control plane has its own
socket, its own ARQ session and its own 5-tuple, so video never fills
its queue. Wire-level *preemption* only exists within one connection
(the Scheduler's strict priority, `sched.hpp` § Scope note); across the
two planes the guarantee is *independence*, which preserves the same
p99 (measured: 4.2 ms p99 against the 50 ms budget while the video link
dropped 85% of its datagrams). The legacy `sctp` datachannel backend is
a test-only loopback and cannot provide cross-plane priority.

**`relay`** — In-process relay gateway that forwards SRTP between
participants without decoding media. `relay_enabled=true` is the marker; the
loader (per ADR-010) treats it as loader-agnostic metadata. Pair with the
relay transport-stack plugin via `core::PluginRegistry::get_transport_stack`.

**Note:** The name "relay" describes capabilities, not a conference server.
**A from-scratch SFU module is *not* a v1.0.0 deliverable** (the §7 pre-1.0
decision window for SFU-1 / DC-3 / BENCH-1 closed as NO, BDFL 2026-10-19 — SFU
is not a project core goal; see `docs/plan/v1.0-plan.md` §7 + §12.5). If the
SFU track is reopened in a future cycle, it lands in a separate
`v1.1.0-plan.md`; for now the canonical way to compose multi-party forwarding
is multiple `relay` engines behind a routing layer.

**`relay-agent`** — relay + AI Agent hybrid. The relay direction skips L2
processing; the Agent side keeps WebRTC APM so the Agent pipeline can
subscribe to cleaned PCM via the post-3A tap. Timeline re-calibration on
egress so downstream consumers see a stable NTP↔RTP-TS mapping across the
hop (see `docs/zh/architecture.md` §7.1).

**`agent-gateway`** — Server-side media gateway that sits between WebRTC
peers and an AI Agent pipeline. Runs WebRTC APM so the Agent can tap
cleaned (post-3A) PCM via `set_post_process_tap` and raw (pre-3A) PCM via
`set_pre_process_tap` for wake-word / VAD self-training. Audio frames are
otherwise forwarded with minimal processing.

**`agent-low-latency`** — Real-time Agent pipeline where latency is the
dominant quality dimension. Tightest JB (20 ms initial), AGC's RNN-based
level estimator off (signalled via the `agent_low_latency` marker — AGC's
variable compute cost breaks sub-frame latency tracking), Opus FEC off
(prefer application-layer retransmission).

**`remote-desktop`** — An operator drives a remote machine's desktop. The
media plane carries the remote **screen** (`video_content_type="screen"`),
the control plane carries mouse / keyboard events on its **own**
`raw-udp-arq` stack so a saturated video path cannot starve the input
stream. The ladder is smoothness-first with a 720p resolution floor — a
remote-desktop user reads text, so dropping below 720p destroys the
product. The profile also **declares the per-stream bandwidth shares**
(`video_stream_weights`): the screen gets weight 3 and a camera thumbnail
weight 1, so the picture the operator reads survives the link while the
thumbnail does not crowd it out. See the remote-desktop plan
(`docs/plan/remote-desktop-plan.md`) K3 / D5.

## Schema version

- **v1.0** — `call` / `live` / `transport` / `agent` / `teleop` / `relay`.
  Full schema lives in [ADR-010](../docs/adr/ADR-010-profile-json-format.md).
- **v1.1** (PROFILE-1, v0.11.0) — adds `relay-agent` / `agent-gateway` /
  `agent-low-latency` and the **additive** v1.1 markers
  `relay_enabled` / `agent_gateway_enabled` / `agent_low_latency` /
  `max_sessions_per_engine` / `audio3a_name_explicit`. Loader-agnostic —
  the C++ loader ignores them (see ADR-010 §"Schema v1.1 incremental
  fields"). Engines that care consult these markers at composition time.
- **v1.2** (v1.4.0) — adds `remote-desktop` and the **additive** v1.2
  video-scene keys `video_codec_preference` / `video_resolution_floor` /
  `video_ladder_mode` / `video_content_type` / `video_stream_weights`.
  The schema lives at
  [`profiles/schema/profile-v1.2.json`](../profiles/schema/profile-v1.2.json).
  All five keys are **optional**: a v1.1 profile that omits them loads
  unchanged and yields the engine defaults (codec preference `"h264"`,
  resolution floor `"720p"`, ladder mode `"quality"`, content type
  `"camera"`, and an even bandwidth split). The ladder-mode vocabulary and
  the per-profile defaults are tabulated in
  `docs/plan/video-pipeline-v2-plan.md` §B.7.3 (OD-3(a)); the content-type
  vocabulary follows ADR-022.
  `video_stream_weights` is an **object**: the key is the video stream's
  stable id (`"default"`, `"screen"`, `"camera"`, ...) and the value is
  that stream's relative weight in the bandwidth split (an integer in
  0..255; 0 means "this stream takes nothing from the pool", and the
  default weight is 1 — an even split). The declaration is applied to the
  default stream at `open()` and to an extra stream when that stream is
  created; `NimRTCEngine::set_video_stream_weight()` overrides it
  afterwards. A declaration for a stream the session never creates is
  inert, not an error.

## How to use

```cpp
#include <nimrtc/assembly/profiles.hpp>

// Pick a built-in profile constant and feed it to the Builder.
auto profile = nimrtc::assembly::Builder{}
    .load_profile("agent-gateway")   // ← resolved via ProfileRegistry
    .override_bwe({.impl = "aimd",
                   .params = {.initial_bitrate_bps = 750'000}})
    .build();
```

Or load a JSON file directly (round-trip with the C++ constant):

```cpp
auto profile = nimrtc::assembly::profile_from_json_file(
    "/etc/nimrtc/profiles/agent-gateway.json");
```

## JSON ↔ C++ invariant

Every profile shipped under `profiles/<name>.json` round-trips with the
corresponding `kProfile<Name>` constant in
[`profiles.hpp`](../src/modules/assembly/include/nimrtc/assembly/profiles.hpp).
The invariant is enforced by
[`AssemblyTest.JsonFileMatchesBuiltinConstant`](../src/modules/assembly/tests/test_assembly.cpp)
— any drift (e.g. an edit to `profiles/relay.json` without updating
`kProfileRelay`) fails the build.

## Adding a new profile

1. Add `kProfile<Foo>` constant to
   [`profiles.hpp`](../src/modules/assembly/include/nimrtc/assembly/profiles.hpp).
2. Register it in
   [`assembly.cpp`](../src/modules/assembly/src/assembly.cpp) constructor
   (add to the `profiles_.emplace(...)` list).
3. Add the matching JSON file under `profiles/<foo>.json` with a header
   comment block explaining the use case and design rationale.
4. Add an invariant test (`Profile<Foo>DistinguishingFeature`) to
   `test_assembly.cpp` pinning the distinctive fields.
5. Update the matrix table at the top of this file.
6. If the profile introduces a new schema marker (e.g. `foo_enabled`),
   amend ADR-010 §"Schema v1.x incremental fields" with the additive
   contract before landing.
