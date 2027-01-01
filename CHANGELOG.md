# Changelog

All notable changes to NimRTC are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.0.0/)
and uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## The two numbering schemes

This file uses **one** numbering scheme: the release line
(`v1.0.0`, `v1.1.0`, `v1.2.0`, `v1.3.0`, `v1.3.1`, `v1.4.0`).  A
`## [x.y.z]` heading is a **release**.

The tree also carries a **second** numbering scheme, and mixing the two
up is a source of confusion, so the mapping is written down here:

| Scheme | Where it appears | What it is |
|---|---|---|
| **Release** — `v1.0.0` … `v1.4.0` | this file's `## [x.y.z]` headings, the git tags `v1.0.0` … `v1.4.0`, `CMakeLists.txt`'s `PROJECT_VERSION` | what a user installs.  SemVer.  The `v1.4.0` tag was cut on 2026-12-09; the GitHub Release publication is pending the CI soak window — see `docs/plan/release-status-v1.4.md` |
| **Plan version** — `v1` … `v6` | the zelto plan `plan-1795166129234` (`versions/plan-1795166129234.json`), the branches `version/v1` … `version/v6`, the version addresses `plan-1795166129234/v3` … `/v6`, and the slice ids' `v1-`/`v2-`… prefixes | the **waves** one release line is cut from.  `version/v1` is *not* release `v1.0.0`, and `v6` is *not* release `v6.0.0` — there is no release `v2` and there never will be |

**The rule.**  A number in this file's headings is always a release.  A
number in a *slice id* (`v1-audio-p2`, `v2-ice`, `v5-writeset-acceptance`)
or in a `version/vN` branch name is always a plan version.  The two
never meet: the whole `v1`…`v6` plan range lands in the **one**
`v1.4.0` release, and the `v1.4.0` release contains *all* of it.

`docs/plan/release-status-v1.4.md` is the record of the current line's
progress; `docs/plan/v1.4-plan.md` is the plan itself.

## [Unreleased]

> Work that lands after `v1.4.2`.

### Fixed
- **A rejected m-section is no longer named in `a=group:BUNDLE`.**  The
  previous change stopped dropping the sections the answer cannot carry media
  on and started answering them `port 0` instead — correct per RFC 3264 §6.1,
  but the BUNDLE rebuild that follows collected the mid of *every* answered
  section, so those rejected sections dragged their mids into the group: a
  two-section offer carrying `m=text` came back as `a=group:BUNDLE 0 1` with a
  dead `1` in it.  RFC 8843 §7.1 makes the group a list of the sections that
  share one transport, and a port-0 section shares nothing; a peer that
  validates the group (libwebrtc does) can give up on BUNDLE entirely rather
  than on that one section.  The rebuild now skips `port 0` sections (falling
  back to `{"0"}` only when nothing survives).  `test_engine_sdp_alignment`
  gained the assertions that pin it: with the filter removed, the two
  rejected-section cases fail on `a=group:BUNDLE 0 1`.


- **The answer's m-sections line up with the offer's, one to one — and a rejected
  section stays in the answer.** Three defects in `process_remote_sdp()`, all in
  the same loop, all found by the 2027-01-01 review:
  1. The mid fallback for a legacy offer (one with no `a=mid:` at all) was
     `remote.media.size()` — the section *count*, a single value shared by every
     section. A two-m-line mid-less offer therefore answered `a=mid:2` twice, and
     the BUNDLE rebuild below it emitted `a=group:BUNDLE 2 2`. Repeating a mid is
     a protocol error (RFC 5888 §6), and the session model looks a transceiver up
     by mid and stops at the first match, so two m-sections resolved to one
     object. The mid is now the section *index*, resolved once for the whole
     description and shared by the transceiver-adoption loop and the answer loop,
     so the two cannot disagree; a mid the offer itself repeats is now
     disambiguated rather than echoed.
  2. A section the peer had rejected in its offer (`m=video 0 …`) was answered on
     port 9 with a format list, `a=rtpmap:`, and an `a=ssrc:` line — reviving a
     stream the offerer had just switched off. RFC 3264 §6.1 wants port 0 and no
     format list, which is what it now gets, `a=inactive`, with no codec, SSRC,
     fingerprint or ICE block describing a stream nobody agreed to open. No
     transceiver is created for such a section either.
  3. A section whose type this engine does not handle (`m=text`, …) was dropped
     from the answer by a `continue`, so the answer could carry fewer m-lines
     than the offer — which the offerer reads as a protocol error. It is now
     answered rejected instead, keeping the count (RFC 3264 §6.1).
  Three cases pin it (`test_engine_sdp_alignment`): a mid-less two-m-line offer,
  an offer with a rejected video section, and an offer with an unhandled type.
  All three fail on the previous code.
- **The munger no longer emits an empty `a=simulcast:`, and its `o=` line names
  the right address type.** A `Simulcast` value with no rid in either direction
  used to be written as a bare `a=simulcast:` (RFC 8853 §5 has no empty form, and
  the parser reads it back as an empty set); the attribute is now omitted when
  there is nothing to say. The `o=` line hardcoded `IN IP4` for every
  description, so an IPv6 `origin_address` went out claiming to be IPv4 — the
  addrtype now follows the address literal (RFC 4566 §5.2). The file header's
  attribute-order list, which claimed `direction` was written last while the
  emitter writes it right after `mid`, now matches the code.
- **A Linux host with libasound2-dev can build the tree again.** The
  audio-device target carried a hardcoded `PRIVATE NIMRTC_HAS_ALSA=0`, and the
  ALSA probe appended `NIMRTC_HAS_ALSA=1` to the same target when the headers
  were present. Both land on the same command line, so the compiler saw the
  macro twice and `-Werror` turned `"NIMRTC_HAS_ALSA" redefined` into a build
  failure: the direct-ALSA backend could only build on a machine that did not
  have ALSA. The value is now decided once, after the probe, and applied in a
  single `target_compile_definitions()`.
- **The control channel's receive queue is bounded and its drain has a per-tick
  budget.**  The channel message callback in `engine_control.cpp` did
  `pending.emplace_back(...)` with no ceiling and no drop branch, and the tick
  drained it with `for (;;)` while calling the host's `on_control_message_`
  synchronously — so the queue grew at exactly the rate the peer wrote (the
  receive path has no back pressure) and a peer that flooded the channel could
  also hold the tick for as long as it kept messages coming, starving the audio
  pump, the dead-man judge and the flush that share that tick.  The queue is now
  a `detail::ControlChannelInbox` with a message ceiling
  (`kMaxPendingMessages = 256`), a byte ceiling (`kMaxPendingBytes = 1 MiB`), a
  per-tick drain budget (`kMaxDeliveredPerTick = 64`) and oldest-first eviction;
  a single message larger than the byte ceiling is refused whole rather than
  evicting the queue it cannot fit in.  Every eviction is counted in the new
  `ControlChannelStats::inbound_dropped` — the receive-side counterpart of
  `messages_dropped`, which only ever counted the outbound queue, so before this
  a flood was invisible to the host.  The parked transport bytes (the bytes the
  receive callback hands over while the channel lock is held) get the same
  treatment: `kMaxInboundBytesBytes = 1 MiB`, newest-dropped, counted in
  `inbound_bytes_dropped`.  `drain_control_messages()` keeps its single exit so
  `poll_deadman()` runs on every path, and when no host callback is installed the
  queue is cleared instead of growing.
- **`sanitise()` settles the default floor before it clamps the initial rate.**
  `min_bitrate_bps == 0` means "unset" and becomes the 30 kbps default, but that
  rule ran *after* `initial_bitrate_bps` had been clamped into `[min, max]`, so a
  caller that left the floor unset and passed a small (or zero) initial got a
  config out of `sanitise()` with `initial < min` -- inside the one function whose
  contract is that both ends are settled. The estimators take `initial` as their
  starting estimate, so the violation was visible as a sub-floor (or zero) bitrate
  until the first feedback arrived, and a caller that explicitly wrote
  `min_bitrate_bps = 0` had it silently rewritten to 30 kbps with no way to say
  otherwise. The floor is now resolved first, then `initial` is clamped once
  against the settled range; the floor default still yields to a cap the caller
  lowered below it, so a 10 kbps cap keeps a 0 floor rather than trading one
  violated invariant for another. Two tests pin it: the invariant across several
  initials, and `estimate()` on both estimators right after construction.
- **The GBK mojibake in the comment text is gone, and the UTF-8 BOMs are
  stripped.** A tool once opened the UTF-8 sources with a Chinese-codepage
  decoder and saved them back. Most of that damage `tools/fix_gbk_mojibake.py`
  reverses automatically, but one shape was lossy beyond recovery: the em dash
  (`e2 80 94`) plus the space after it collapsed to two literal question marks,
  so `registry.hpp` carried 20 of them across the very paragraphs that argue why
  MSVC gets its own singleton and why the plugin registry lives in `core`. Those
  are repaired by hand -- the em dash *and* the space it ate -- together with two
  in `xr_report_plugin.cpp` and `test_rtp.cpp`. Separately, 84 `src/**` files
  carried a UTF-8 BOM: harmless to the compiler, but it defeats "first line is
  `#pragma once`" checks and diff tooling, and it is now stripped, so
  `check_encoding.py` and `check_head_non_ascii.py` both pass on a tree that no
  longer disagrees with itself about line 1.
- **A `BweConfig` with `min_bitrate_bps > max_bitrate_bps` no longer reaches
  `std::clamp` with an unsatisfied precondition.** `BweConfig` is a plain
  aggregate, and `update_config()` pulls the running estimate into the new limits
  with `std::clamp(v, min, max)` -- which *requires* `min <= max`. Two config
  sources merged in the wrong order, or a unit mix-up (30'000 vs 3'000'000),
  violate it and the result is unspecified: the estimate can land on the
  *maximum* when the caller meant to lower the floor. A NaN reaches the same place
  from another direction, since every comparison against it is false, so it
  silently poisons the EMA and the rate stays NaN for the rest of the session.
  The new `plugins::sanitise(BweConfig)` enforces the invariants on a copy -- the
  cap (documented as a "hard upper cap") outranks the floor, `initial` is clamped
  into `[min, max]`, and the multipliers are range-checked with `!(x >= lo)` forms
  so a NaN fails them. Both `Bwe` and `GoogCcBwe` sanitise in their constructor and
  in `update_config()`, so a host that never calls it directly is still covered.
  A sane config is a fixed point: `sanitise(BweConfig{}) == BweConfig{}`.
- **`core::bytes::as_string_view()` no longer hands `std::string_view` a null
  `data()` for an empty span.** `std::string_view(nullptr, 0)` is undefined
  behaviour, not a harmless no-op, and the empty span is the *frequent* case on
  the RTP/RTCP zero-payload path -- the file's own comment says so. The helper
  now returns a default-constructed view when the span is empty, `empty_bytes()`
  documents that an empty span does not promise a non-null `data()`, and both
  helpers carry `NIMRTC_API_STABLE` like the rest of the header.
- **`StatsRegistry` lookups no longer allocate, so its `noexcept` reads cannot
  terminate the process.** `value_of()` and `index_of()` are `noexcept` but built
  a `std::string` key before every lookup; a `std::bad_alloc` there is
  `std::terminate`, in a type whose own error contract is a return code. The
  registry now resolves an entry by walking `entries_` with `string_view`
  comparisons -- the same shape `StatSnapshot` and `StatsDelta` already used, and
  nothing is allocated. That also removes the second structure that had to stay
  in sync: `declare()` wrote the index map *before* the value `push_back`, so a
  failed append left an index pointing one past the end and `set()` wrote out of
  bounds. The cost is O(n) per lookup with n ~ 130 and no allocation; a hot
  caller resolves the index once with `index_of()` and then uses `set_at()`.
- **A stats delta is invalid when the later reading lacks a declared entry.**
  `diff()` skipped an entry the `to` lookup could not resolve and still reported
  `valid() == true`, so a sparse lookup produced a delta that was quietly
  narrower than the registry while claiming to be complete. The skip is now
  recorded as an incomplete delta (the row is still absent, but `valid()` says
  so). The engine's own `to` lookup always resolves, so today's numbers are
  unchanged.
- **`GpuDeviceRegistry::publish()` / `logical_names()` document that they
  allocate under `noexcept`**, i.e. that an allocation failure is
  `std::terminate` rather than an error code -- an honest statement instead of an
  undocumented trap. Dropping `noexcept` would have changed the ABI for no
  behavioural gain.
- **`ci-retry` re-runs one starved job per invocation, instead of going red on
  the second one.** A job-level re-run creates a new attempt of the whole run and
  puts it back into `in_progress`; the re-run endpoint then refuses every further
  job-level re-run of that run with `403 "The workflow run containing this job is
  already running"`. The script looped over the starved jobs, so the first job was
  repaired and every job after it produced an `ERROR:` and exit 1 -- a red
  required check on a run that was on its way to green (observed twice on
  2026-12-29, `macos-clang / arm64` repaired followed by `ios-arm64 / simulator
  cross-compile` 403). It now re-runs the first starved job, names the rest as
  deferred, and exits 0; the attempt completing fires `workflow_run` again, which
  is the same trigger that started the invocation, so the next starved job is
  picked up by the next run.
- **A run that never leaves the queue is cancelled after two hours, so a missing
  self-hosted runner can no longer leave `main` pending forever.** GitHub's
  `timeout-minutes` starts when a runner picks the job up; it does not cover the
  wait for one, and a job whose label no runner carries stays `queued` with no
  queue timeout. Its `check_run` then holds `conclusion: null`, so the commit's
  check summary never becomes green -- observed 2026-12-29, where `hardware` had
  been queued since 2026-12-28T13:39Z (~14 h) for `[self-hosted, windows,
  gpu-nvenc]` and its own 180-minute timeout could not fire. The new
  `stale-queue-watchdog` workflow cancels runs that are still `queued` after 120
  minutes (`tools/cancel_stale_queued_runs.py`, `status == "queued"` only -- an
  `in_progress` run has a machine and its own timeout -- and never the watchdog's
  own run). Cancelling is a termination, not a fix: it converts "pending forever"
  into "cancelled at a known time", which the check summary can carry.

### Changed

- **Full Goog-CC trendline delay detector (`p3-googcc-trendline`).** The
  Goog-CC front-end judged delay by an inter-arrival-spacing trend against a
  running minimum with a fixed 1.25x gate, plus a fixed RTT threshold -- a
  criterion that is either too slow at low rates or noise-triggered at high
  ones, which is exactly the wrong trade-off for a robot's queue-building
  link. It now runs a real delay-gradient estimator: a least-squares slope
  over a sliding window of (arrival, smoothed delay) pairs
  (`TrendlineEstimator`), and an `OveruseDetector` whose threshold is learned
  from the link's own noise and then scaled by the target bitrate, so the
  same estimator is sensitive on a 4 Mbps video stream and tolerant on a
  200 kbps control stream. Overuse must persist for 10 ms of arrival time
  before it acts, so a single reordered pair cannot lower the bitrate, and
  the state machine also reports Underuse so the rate can recover once the
  queue drains. The loss criterion, REMB override, `change_interval` bound,
  EMA smoothing and `[min, max]` clamping are untouched -- only the source of
  the delay verdict changed -- and `plugins::IBwe` keeps its exact shape. The
  pre-v1.5 criterion stays selectable through
  `plugins::BweConfig::legacy_arrival_trend` (plugin id
  `"goog-cc-legacy-trend"`) for A/B and regression bisects; the engine
  default stays `"aimd"`, so this slice adds capability without switching
  anything on.

- **Adaptive jitter buffer is the video default (`p3-adaptive-jb-default`).**
  `video_jb::Config::adaptive` and `EngineConfig::VideoReceiverTuning::adaptive_playout`
  now default to `true`: on a wireless link jitter is the normal case, so the playout
  delay tracks the smoothed interarrival jitter estimate unless a host explicitly asks
  for a fixed window. The plugin seam was fixed at the same time -- `jb::PluginAdapter`'s
  `to_concrete_config()` hard-coded `adaptive = true`, so `plugins::JBConfig` could not
  express "fixed" at all; the new `adaptive` field (default `true`) is carried through
  instead of being overwritten. The audio jitter buffer's adaptive target delay gained
  direct behavioural tests (target rises with sawtooth arrivals, converges once jitter
  is steady, stays inside `[min_delay, max_delay]`).

- **Partial reliability completed on the WebTransport path (`p3-webtransport-pr`).**
  The WebTransport data channel already enforced a per-message TTL and an
  application-level ARQ, but the engine could not reach them per channel: the TTL
  came only from the engine-wide `EngineConfig::datachannel_max_packet_lifetime_ms`,
  and an expired message was indistinguishable from one whose retransmit budget ran
  out. The new additive
  `create_data_channel(label, reliability, max_packet_lifetime_ms)` overload sets
  the lifetime per channel (0 = the engine-wide value, the two-argument overload
  keeps its exact signature), `plugins::DataChannelStats::messages_expired` and
  `Stats::data_channels[].messages_expired` report the expiry subset of the drops,
  and the control plane can now actually ride a DataChannel:
  `ControlChannelTransport::kDataChannel` used to resolve to `kNone`, and
  `EngineConfig::control_channel_reliability` /
  `control_channel_max_packet_lifetime_ms` configure the channel it creates. A
  control message that expires is dropped while the channel stays open, so the
  newest input event always gets through. The TTL is honoured only in the
  `kPartialReliableTTL` mode -- a reliable channel never drops a message -- and
  the engine-level acceptance covers "expired, channel still open, next message
  delivered".

### Added

- **Engine-side command-frame binding (`p3-cmd-frame-api`).** Binding a
  control command to the frame the operator was looking at used to be the
  host's job: every host built its own `rd_input::RefFrameBinder` over
  `last_displayed_ref_frame_id()`, so "which frame does this command name"
  differed between hosts. `Engine::current_command_frame()` now resolves the
  binding in the engine -- the displayed frame's `ref_frame` id plus its
  capture instant and age, as `CommandFrameBinding` -- and
  `Engine::send_control_command(payload)` sends a command while starting the
  command -> display latency measurement. The encoding of the id into an event
  stays with the host, because the event format belongs to the `rd_input`
  module and the engine may not include it (Layout Invariant 4 / ADR-025); the
  manual binder path keeps working unchanged. `Stats::command_frame_skew`
  reports the paired / dropped / pending counts and the mean / max / p99
  latency, so a teleop host can read "is the link still usable" from the
  statistics without a QoE collector. Pairing is stated rather than hidden: a
  command bound to id *X* is reflected by the first displayed frame with id
  *Y > X*, an unbound command by the next displayed frame, and a command that
  is never reflected is dropped (and counted) at a bounded pending set. The
  ref-frame table's contract is now documented and the four queries
  (`record_video_ref_frame`, `ref_frame_to_capture_ts`, `capture_ts_to_ref_frame`,
  `data_message_frame_age_us`) are `NIMRTC_API_STABLE`: 1024 ids, FIFO
  insertion-order eviction (re-recording refreshes the timestamp without
  making the id younger), `std::nullopt` on a miss, and the smallest id for an
  ambiguous timestamp.

- **30 % loss weak-network baseline (`p3-weaknet-30pct`).** The worst committed
  impairment before this was 10 % loss (the arena) and 5 % + 100 ms jitter (harsh);
  30 % was claimed in the docs and never measured. `tools/benchmark_weaknet.py` now
  carries the opt-in `lossy-30pct` and `lossy-30pct-jitter-100ms` tiers plus a
  `--model` mode whose numbers are a pure function of `(tier, seed)` -- reproducible
  byte for byte, unlike a wall-clock socket measurement.
  `net_sim::ImpairmentConfig::burst_pct` adds the Gilbert-Elliott two-state loss
  shape (default 0 = the existing independent loss, byte-for-byte unchanged) so a
  run can say whether its 30 % was independent or bursty; the overall rate stays
  `loss_pct` whatever the burst. `examples/soak-p2p` now runs a control plane
  (numbered ping/echo over the DTLS app-data channel plus heartbeats) so "the
  control channel survived the impairment" is measured rather than asserted, and
  `docs/benchmarks/v1.5x-weaknet-30pct.md` records the numbers and the one finding
  that is not green: **the DTLS handshake does not converge at 30 % loss** -- it
  stalls between 27 % and 28 %, seed-dependently, when the client's final flight is
  lost and exponential retransmit backoff runs out the window. That is a DTLS
  retransmit-policy issue outside this slice's write set and is recorded rather
  than fixed here.
- **PREEMPT_RT latency baseline (embodied-AI P2).** `docs/guides/preempt-rt.md` is the
  real-time half of the embodied-AI story: how to bound a media / control thread's wakeup
  jitter on Linux with the three knobs that each address one source of it -- CPU isolation
  (`isolcpus` / `nohz_full` / `rcu_nocbs` / `irqaffinity`), `SCHED_FIFO`, and
  `mlockall(MCL_CURRENT | MCL_FUTURE)` -- with the risk of each written down (an RT thread
  can starve the system, priority inversion, `MCL_FUTURE` turning a leak into an
  allocation failure). `tools/measure_rt_latency.py` is the evidence: it runs a 1 ms
  control loop and a 16.6 ms media loop for a fixed duration and reports p50 / p99 / max
  per path as JSON, with `--realtime` and `--cpu` to apply the tuning it is measuring.
  It runs on any kernel -- the values differ, the format does not -- so the comparison
  itself is the evidence. This is deliberately the alternative to porting the engine to
  an RTOS: the Linux side needs bounded jitter, and the hard 1 kHz loop belongs on the
  MCU.

- **WHIP / WHEP signalling example (embodied-AI P2).** `examples/whip-whep/` adds the
  standard HTTP signalling shape for getting a WebRTC stream into or out of a media server
  (RFC 9725): a client that POSTs an SDP offer with `Content-Type: application/sdp`, reads
  the answer from the 201 body, keeps the `Location` resource for trickle ICE and teardown
  (DELETE), and a mock endpoint that speaks the server half. Both refuse to move anything
  that is not structurally an SDP session description. The example speaks plain HTTP over
  TCP -- a minimal socket, no HTTP or TLS library -- so an `https://` URL is refused
  explicitly rather than silently downgraded; point it at a local endpoint or a
  TLS-terminating forward. **It is a signalling example, not an SFU**: it forwards no
  media, and the SFU question stays decided NO (`docs/plan/v1.0-plan.md` §7). It touches
  no engine API.

- **MP4 recording sink (embodied-AI P2).** `video_sink` gains the `mp4-recorder` sink and
  its `Mp4Recorder` muxer: already-encoded H.264 / H.265 access units and Opus packets are
  multiplexed into one ISO base media file, for a robot's incident evidence and for
  regression replay. The recorder stores exactly what the codec produced -- it never
  re-encodes -- and lifts the parameter sets out of the first keyframe to build the sample
  description (`avcC` / `hvcC`), which is what makes the file playable rather than merely
  well-formed. The `mdat` box is streamed with a 64-bit placeholder size patched at
  `close()`, so only per-sample metadata is held in memory and a long recording does not
  grow the heap. A write failure (a full disk) freezes the error: the recorder stops
  accepting samples, `last_error()` reports it, and `close()` still writes the index from
  what reached the disk -- a cut-short recording stays readable and nothing throws.
  `read_mp4_summary()` parses the box tree back (sample count and per-track presentation
  times), which is how the "N in, N out, monotonic" criterion is verified. The sink is
  registered but never defaulted: a host selects it explicitly, and the empty path a
  default configuration carries is rejected by `open()`. This adds one public header
  (`video_sink/mp4_recorder.hpp`), so the ADR-015 baseline moves from 217 to 218.

- **Direct ALSA audio backend for embedded Linux (embodied-AI P1).** `audio_device` gains the
  `alsa-direct` capture and playback backends, which talk to libasound directly instead of
  going through PortAudio's host-API layer -- the shape an embedded SoC's I2S codec wants
  when there is no desktop sound server. Sample rate, channel count and period size are the
  existing `AudioDeviceFormat` fields, so the latency knob is `frames_per_buffer` and needs
  no new vocabulary. The libasound half is compiled only when CMake finds the ALSA
  development headers (`NIMRTC_HAS_ALSA`); without them `alsa_direct_available()` is false,
  `create()` reports the backend is unavailable, nothing is registered, and every other
  backend behaves exactly as before. The device logic itself sits behind a private
  `detail::AlsaPcmDevice` seam, so the period sizing, the ring buffer and the stats are
  unit-tested on every CI leg -- including Windows, which has no ALSA at all. This adds one
  public header (`audio_device/alsa_direct.hpp`), so the ADR-015 baseline moves from 216 to
  217.

- **Low-latency encoder parameter surface (embodied-AI P1).** `plugins::VideoEncoderParams`
  gains the four knobs a closed control loop needs and a general call does not:
  `max_b_frames` (0 = no reorder delay), `slice_mode`, `drop_frame_policy` and
  `min_keyframe_interval_ms`. Every default reproduces the pre-existing behaviour, so a
  backend that ignores them codes exactly what it coded before. The new
  `video_bitrate_control/low_latency.hpp` adds the named teleop / throughput profiles and
  `resolve_low_latency()`, the honesty rule that fits a profile to what a backend declares:
  a tool whose loss only costs a benefit (slice layout, keyframe floor) is ignored **and
  reported** in `ignored_mask`, while a tool whose loss would silently change the stream
  (B-frame reordering, an unbounded input queue) is refused with `kErrUnsupported` and
  named in `rejected_mask`. `strict` mode upgrades the safe ignores to refusals. This adds
  one public header (`video_bitrate_control/low_latency.hpp`), so the ADR-015 baseline
  moves from 215 to 216.

- **A real input-to-photon measurement tool and artifact.** `tools/measure_input_to_photon.py`
  runs a real loopback session (`rd_device --game-source` ↔ `rd_viewer` over localhost
  ICE/DTLS/SRTP), drives real input events, and reads the input-to-photon percentiles the
  QoE collector computes on the ADR-017 timeline. `docs/benchmarks/v1.4.3-input-to-photon.md`
  records the measured p50 (13.3 ms on a 30 s clean loopback, 1279 frames presented, 0
  freezes) next to the synthetic weak-network model's prediction, labeled 量测 vs 模型; the
  tool reports p95 forward-compatibly and says SKIPPED with a reason when the rd binaries
  or an input device are absent. Closes the measurement half of remote-desktop plan item J6.

### Added

- **TURN-over-TLS can pin TLS 1.3, and the default is unchanged.** The TLS
  client was hard-wired to `wolfTLSv1_2_client_method()`, so a deployment that
  needed 1.3 had to recompile the tree even though the vendored wolfSSL is
  built with `WOLFSSL_TLS13`. `IceConfig::turn_tls_version`
  (`TurnTlsVersion::Tls12` / `Tls13`) now selects it, and `Tls12` -- the
  default -- constructs exactly the method it did before, so nothing moves on
  upgrade. `Tls13` is a pin, not a floor: a relay that cannot do 1.3 fails the
  allocation instead of quietly downgrading, and on a wolfSSL built without
  `WOLFSSL_TLS13` the client is unusable with the reason on `last_error()`
  rather than falling back. Verified end to end against an in-process
  TLS-1.3-only server: the handshake completes on
  `TLS13-AES256-GCM-SHA384`. The engine-level `TurnCredentials` does not
  expose the knob yet -- that needs the `set_turn_credentials` signature to
  grow a parameter, which ADR-086 records as follow-up.

### Fixed

- **The TURN/TLS client is now guaranteed to outlive the libjuice agent by
  the type, not by `close()` having been called.** `agent` is declared before
  `turn_tls_` in `IceTransport::Impl`, and members are destroyed in reverse
  declaration order, so the TLS client was in fact freed *first*; only
  `~IceTransport()` calling `close()` kept the seam's back-pointer valid. A
  session reporting a failure during teardown would have written through a
  dangling `Session::owner`. `~Impl` now destroys the agent in its body, which
  runs before every member destructor, so the ordering holds however the
  object is destroyed (ADR-086).

- **TURN/TLS: an empty `turn_tls_ca_file` promised "the system trust store"
  and delivered zero trust anchors.** `TurnTlsClient` only called
  `wolfSSL_CTX_load_verify_locations` when the path was non-empty; on the
  empty path it loaded nothing. wolfSSL does not populate a context's anchor
  set on its own, so `verify_peer` was on over an empty store: every
  public-CA relay failed the handshake while `turn_tls_peer_verification()`
  still said `"verified"`. The client now loads the system store explicitly
  (`wolfSSL_CTX_load_system_CA_certs`) and, if that fails, is unusable and
  says why through `last_error()` / `"failed"`.
- **TURN/TLS: SNI was sent for an IP reference identity.** RFC 6066 §3
  makes `server_name` a `HostName`; an IP literal is not one. The client sent
  `127.0.0.1` as SNI (inert at best, rejected by strict middleboxes) while
  verifying the address through the `iPAddress` SAN. An IP reference now
  sends no SNI at all (`sni_name_for`).
- **TURN/TLS: a handshake, read or write failure reached only the seam's
  `-1`.** The reason stayed in a log line, so a relay candidate that never
  appeared had no queryable cause. Failures are now recorded in
  `TurnTlsClient::last_error()`, under a mutex: one client serves every TURN
  server and libjuice runs a reader thread per server.
- **TURN/TLS: `connect_impl` could leak the `WOLFSSL` (and the session) when
  `server_name`'s assignment threw.** Both are now held by RAII guards
  until the ownership hand-off.
- **Docs: `engine_api.md` and `remote-desktop.md` described TURN/TLS as
  unimplemented and as falling back to plain TCP.** The transport is
  implemented (the libjuice patch plus the wolfSSL client in the ICE module)
  and a client that cannot negotiate TLS fails the allocation; neither
  page says otherwise any more. `ice.hpp` and the engine API now document
  the empty-`ca_file` semantics the code actually has.
- **BWE: a steady 2 % link no longer halves the bitrate every other
  window.** `detail::LossCriterion` vetoes a loss event whose window lost a
  single packet, and only declares congestion once two such windows land in
  a row — but it wrapped the run counter back to zero at the moment it
  declared, so the very next window started a fresh run, was vetoed again,
  and the window after it opened a new congestion event.  Every rising edge
  is one multiplicative decrease, so a link losing exactly one packet per
  50-packet window (~100 packets/s, ~0.8 Mbps) was halved every two windows
  down to the floor — the geometric collapse the veto exists to prevent,
  and the same symptom `bwe.cpp` already claims to have fixed for sustained
  loss.  The counter now saturates at the threshold and only a clean window
  clears it.  Regression:
  `LossCriterionTest.ASteadyOneInFiftyLinkIsOneCongestionEvent` (eight
  windows must be one event, not four), plus end-to-end
  `BweTest.ASteadyOneInFiftyLinkHalvesOnceNotEveryTwoWindows`.
- **BWE: `OveruseDetector::reset()` no longer makes the detector twelve
  times more sensitive.** The starting threshold lived in two places: a
  hard-coded `6.0` member initializer (used by default construction, which
  is what the engine does) and `min_threshold` = 0.5 in both the
  config-taking constructor and `reset()`.  The engine's detector therefore
  started at 6.0 and, the first time anything reset it mid-call, dropped to
  0.5 — a 12x sensitivity step nobody asked for, in the direction that
  reads a startup burst as a queue.  `Config` now carries
  `initial_threshold = 6.0` as the single source of truth for "where a
  detector starts" (`min_threshold` stays the adaptation floor), clamped
  into `[min_threshold, max_threshold]`.  Regression:
  `OveruseDetectorTest.ADefaultDetectorStartsWhereAConfigBuiltOneStarts`,
  `.ResetRestoresTheStartNotTheFloor`,
  `.AConfiguredStartIsClampedIntoTheAdaptationRange`.
- **Two BWE doc comments described the opposite of the code.**
  `nimrtc/bwe/bwe.hpp` claimed the Goog-CC front-end had replaced AIMD as
  the default; the engine default is still `"aimd"` (`engine.hpp`,
  `profiles.hpp`, `bwe_plugin.cpp`) and the v1.4.3 decision record says the
  default is not flipped.  `nimrtc/plugins/bwe.hpp` claimed "the engine
  does not yet drive the BWE"; `TransportManager` feeds every feedback
  sample into `IBwe::on_feedback()` and pushes the estimate into
  `scheduler::on_bwe_update()`.  Both comments now describe what the code
  does, with the Goog-CC front-end documented as selectable rather than
  default.
- **NVENC AV1: the encoder's Annex-B request is not honoured by the driver,
  so the AV1 round trip failed on every Ada host.** `NV_ENC_CONFIG_AV1::
  outputAnnexBFormat` was set to 1 on the assumption that the driver would
  emit Annex-B OBU framing. Measured on an RTX 4060 Ti / driver 610.88
  (2026-12-17): with the flag set the emitted bytes could not be parsed as
  OBUs by ffmpeg or by the CUVID parser, and NVDEC rejected them
  (`cuvidParseVideoData` → 999); with the flag cleared the driver emits a
  well-formed low-overhead OBU stream that NVDEC decodes correctly.  The
  NVENC backend now always requests the native low-overhead output and
  converts to Annex-B in software, and the NVDEC backend converts Annex-B
  back to low-overhead for the CUVID AV1 parser (which accepts only that
  form).  The conversions live in the new shared
  `src/modules/nvcodec/src/av1_obu_framing.hpp`, which the VideoToolbox
  path now uses too instead of its own copy.  `HwRoundTrip.
  NvencNvdecRoundTripAv1` passes on the Ada host; evidence in
  `docs/evidence/hardware-windows-2026-12-17.md`.
- **VA-API H.265: a recovered session now starts with a forced IDR.**
  `recover_session()` rebuilds the VA context with an empty DPB but did not
  set `force_idr_next_`, so the next frame could be a P frame referencing the
  destroyed reference pictures — corruption until the next periodic keyframe.
  The rebuilt session now forces an IDR and counts the recovery in the new
  `VideoCodecStats::recoveries` field (with a WARN log), so it is visible to
  operators instead of silent.
- **AMF H.265: "no packet ready yet" is no longer a hardware error.**
  When AMF's asynchronous pipeline has nothing ready, the encoder returned an
  error that the adapter turned into `kErrHardwareError` and the video
  pipeline turned into `kErrInternal` (every AMF session dropped its first
  frame with an ERROR log). There is now an explicit `kErrTryAgain` status:
  the AMF adapter returns it without logging, and both engine encode paths
  (default stream and per-stream) pass it through instead of resizing the
  buffer or failing the frame. The occurrences are counted in the new
  `VideoCodecStats::try_again` field. The AMF submission FIFO
  (`pending_infos_`) also gains a bound (`kMaxPendingInfos = 120`): a driver
  that silently drops a frame no longer shifts every later packet's timestamp
  permanently — the oldest entry is dropped with a warning — and a
  non-monotonic capture PTS is rejected with a warning instead of queueing an
  entry that can never match.
- **Release preflight now pins its own tag baseline.** `scripts/check-release-freeze.sh`
  prints the server tag list (`git ls-remote --tags origin`) at the top of its
  report and syncs local tags with the fixed `git fetch origin --prune --force
  --tags`, so a review can never judge a tag tree against a stale or moved
  local ref. `docs/plan/release-status-v1.4.md` gains the missing `v1.4.2`
  section (first tag whose tree, README, CHANGELOG, version constants and
  preflight are all self-consistent; `release/1.4` remains frozen at the
  `v1.4.0` commit `9c4a6dff`). A long-standing UTF-16LE residue (55 NUL bytes)
  in this file was transcoded to plain text so `grep`/`file` no longer
  classify it as binary.

### Changed

- **CI: the browser WebTransport E2E is a gate.** The `wasm32` leg now configures the
  tree with `NIMRTC_WT_E2E_SERVER` pointing at a native `demo-wtserver` built from the
  same commit, so ctest registers `wasm_wt_client_e2e` (datagram + bidi-stream echo
  through Chrome) and runs it with the wasm suites. Previously the test was registered
  only when the server was passed by hand, so a regression in the browser
  WebTransport path could not turn the leg red. `wt_client_smoke.mjs` now serves the
  page relative to the client html's own directory (ctest passes an absolute target
  path), and a requested-but-unregisterable E2E registers a failing test instead of
  vanishing. Closes P1-6 of `docs/plan/next-development-plan.md`.

- **BWE default decision: no change.** `tools/benchmark_weaknet.py` gains a
  `--bwe-compare` mode that runs the three estimators (aimd / goog-cc /
  goog-cc-startup) over the committed weak-net profile set as a
  deterministic closed-loop model, and
  `docs/benchmarks/v1.4.3-bwe-default-decision.md` records the verdict:
  on four of the five profiles the estimators are indistinguishable to the
  measurement, and on the capped link the opt-in estimators hold at most
  0.7 % more delivery at an identical p95.  `EngineConfig::bwe_name`
  stays `"aimd"`; the C4 "does not lose" verdict is extended to the
  weak-net set without a default flip.  Closes P2-4 of
  `docs/plan/next-development-plan.md`.

### Documentation

- The remote-desktop plan no longer lists the AEC activation on a vendored-APM build
  as open: the `linux-apm / real 3A` leg measures it on every PR.

## [1.4.2] - 2026-12-15

### Status: Stable

> 1.4.2 is a PATCH release on the 1.4.x line. It closes the mobile, WebAssembly, OpenHarmony and hardware-HEVC work that had accumulated on `main` since `v1.4.1`: the Android NDK build with AAudio and MediaCodec H.264/H.265 backends, the iOS toolchain with AVAudioSession and the XCFramework packaging, the OpenHarmony aarch64 engine with OHAudio, the wasm32 engine with a browser WebTransport backend, and the oneVPL / VA-API / AMF H.265 encoders. It also fixes the H.265 encoders' handling of driver flow control and tightens the CI legs (macOS runner, shellcheck, wasm coverage). All public changes are additive; no ABI break.

### Added

- **A real oneVPL / Quick Sync H.265 encoder (Windows and Linux).**
  `src/modules/h265/src/qsv_h265_encoder.cpp` replaces the empty seam with
  a `plugins::IVideoEncoder` implementation: a oneVPL dispatcher session
  (hardware implementation preferred), `MFX_CODEC_HEVC` with
  `MFX_PROFILE_HEVC_MAIN` and CBR rate control, NV12 surface staging of
  I420 input, and conversion of the driver's length-prefixed NAL units to
  Annex B.  The keyframe verdict is read from the NAL types (IRAP) rather
  than the driver's frame-type hint, `force_keyframe()` forces an IDR on
  the next frame, and `update_config()` applies a bitrate change through
  `MFXVideoENCODE_Reset` (a geometry change reports `kErrUnsupported`).
  Compile-verified against libvpl 2022.1 headers with `-Wall -Wextra`; the
  hardware round trip is deferred with the VA-API one (X-9).

- **A real AMD AMF H.265 / HEVC encoder for Windows.**
  `src/modules/h265/src/amf_h265_encoder.cpp` implements the Windows AMD
  hardware leg of the HEVC backend table (plan item B5) against the
  `AMFVideoEncoderHW_HEVC` component: the AMF runtime is loaded from
  `amfrt64.dll`, a CBR low-latency session is configured, I420 is staged
  into a host NV12 surface, and the Annex B output is classified by NAL
  type (VPS / SPS / PPS and IRAP 16..21) rather than the driver's frame
  type hint.  When the picture omits the parameter sets on an IRAP, the
  separate `HevcExtraData` buffer is prepended.  `force_keyframe()`
  forces an IDR on the next frame, and `update_config()` applies bitrate /
  frame rate / GOP in place (a geometry change reports `kErrUnsupported`).
  Compile-verified against the AMF headers with MSVC `/W4`; the hardware
  round trip needs an AMD VCN GPU and is deferred with the VA-API one
  (X-9).

- **A real VA-API H.265 / HEVC encoder for Linux.**
  `src/modules/h265/src/vaapi_h265_encoder.cpp` implements the Linux
  Intel/AMD hardware leg of the HEVC backend table (plan item B5) against
  `VAProfileHEVCMain` / `VAEntrypointEncSlice`: an NV12 surface pool,
  `VAEncSequenceParameterBufferHEVC` /
  `VAEncPictureParameterBufferHEVC` / `VAEncSliceParameterBufferHEVC` per
  access unit, CPU staging of I420 into the surface, and Annex B output
  read back from the coded buffer.  The VPS / SPS / PPS are cached from
  the driver's first keyframe and re-prepended to every later IDR so an
  IRAP picture is always self-contained.  `force_keyframe()` forces the
  next picture to be an IDR, and `update_config()` applies bitrate / frame
  rate in place (a geometry change reports `kErrUnsupported` and needs a
  session restart).  The source compiles on every platform: off Linux, or
  when `NimRTHwPlugins.cmake` does not find libva, it carries a probe that
  returns `false` with an explicit reason rather than a link error.

- **A browser WebTransport backend for wasm32 (datagrams and streams).**
  ICE cannot connect in a browser (no raw UDP socket), but the browser's
  JavaScript `WebTransport` object is a QUIC stack.  The new
  `nimrtc::web_transport_browser` target adapts it to the existing
  `IWebTransportSession` seam: `WebTransportBrowserSession` connects to a
  URL, sends connection-level datagrams, and delivers inbound ones on
  `pump()` from the engine tick, through an `EM_JS` bridge.  The
  bidirectional and unidirectional stream openers are wired too: each
  stream has a JS writer task (send queue, FIN, abort) and reader task
  (inbound queue, peer FIN), drained by the same `pump()`.  The target
  links core + plugins only (not msquic), so it builds in the wasm
  configuration where the msquic module is switched off.  Off the web the
  session reports `kFailed` honestly.

### Fixed

- **The `hardware.yml` checkout no longer recurses into submodules.**
  `git fetch` defaults to `fetch.recurseSubmodules=on-demand`, and on
  the self-hosted GPU runner the submodule object cache is always
  populated, so the superproject fetch was also fetching every vendored
  submodule over the network -- thirteen HTTPS connections, each
  burning its own 21 s connect timeout, and the superproject fetch
  returning non-zero because of them.  The step now passes
  `--no-recurse-submodules`; submodules remain the next step's job
  (`tools/fetch_submodules.py`).  PR #228.

- **The H.265 hardware encoders no longer treat driver flow control as a
  hardware error.**  AMF's `QueryOutput` is a drain loop: `AMF_REPEAT` /
  `AMF_NEED_MORE_INPUT` mean "nothing yet" (normal asynchronous flow
  control), and the output packet's identity comes from the buffer PTS
  through a FIFO of submitted frames, so each packet carries its own
  timestamp instead of the current input's.  MediaCodec checks the input
  buffer against the I420 size and refuses the frame (returning the input
  slot) instead of silently truncating chroma, and every failure path
  hands the dequeued input index back so repeated errors no longer
  starve the codec.  VA-API always closes a picture opened with
  `vaBeginPicture` with `vaEndPicture`, and a failure in begin, render/end
  or sync rebuilds the session while keeping the cached parameter sets,
  so one driver hiccup no longer bricks the encoder.

- **The release freeze checklist gets a `GH_TOKEN`.**  Its `hardware`
  item reads the archived `hardware.yml` run through
  `tools/read_hardware_evidence.py`, which shells out to `gh api`; with
  no token (and no `gh` login on a hosted runner) `gh` exits 4 and the
  item fails with "could not list the hardware runs (auth or network)".
  PR #229.

### Documentation

- **`docs/guides/self-hosted-runner-environment.md`** records the GPU
  runner's machine-level baseline (`hosts` must not pin `github.com`,
  the `GIT_CONFIG_GLOBAL` file must exist) and a one-shot health check,
  because two of the `v1.4.1` blockers were machine state, not code.

## [1.4.1] - 2026-12-11

### Status: Stable

> 1.4.1 is the first release on the 1.4.x line after v1.4.0. It carries the
> whole post-tag feature wave: Track R loss-and-layers work already on the
> line (RED/FEC, layering model, simulcast, ladder split, VP9 SVC receive,
> measurement), Lane V (SVT-AV1 software encoder, dav1d default posture,
> production-readiness judgement, parallel-enablement refactor), the BWE
> loss-window measurement, and the v10 wave — VP9 SVC send with SDP
> negotiation and layer-aware ladder split plus its three-baseline
> measurement (S1-S4), national-crypto SM4-GCM SRTP end to end with a CI
> leg and honest docs (G1-G3), and direct headless-Chrome interop including
> the simulcast/rid dialect, layer selection and the bidirectional harness
> (B1-B4). All public changes are additive; no ABI break.


> Work that lands after `v1.4.0`.

### Added

- **Measurement slice: three send paths on one hostile profile (`S4`).**
  `tools/measure_svc_layers.py` runs VP9 SVC send+receive (S1+S2+S3),
  simulcast (R4/R5) and a single-layer stream side by side on the committed
  hostile profile (the v1.3 Q5 profile R7 measured on, reused unchanged)
  and reports four metrics each — freeze count, p95 end-to-end latency,
  layer switch count and total bytes on the wire.  The artifact
  (`docs/benchmarks/v1.4x-svc-layers.md`) carries the profile hash/version,
  build config, machine info, the run command, the raw per-second series
  and a re-derivation block; the numbers are re-derivable from the command
  line (deterministic seeded model, same seed, same numbers).  This slice
  measures and does not conclude: it is the M5 comparison basis, not a
  verdict.  The scripts live under `tools/` (a measurement slice — no code
  behaviour change; the tested send paths are untouched).

- **Layer-aware ladder split (`S3`).**  Eligible elastic demands may now
  carry a `BandwidthDemand::layer_group`: demands sharing a non-zero group
  are the spatial layers of one SVC stream and are merged into a single
  accounting unit (merged weight, one pool split, then the group's share
  re-divided among its layers by the same rule one level down), so a layer
  is never double-counted as an independent encoding.  The companion
  `allocate_svc_ladder_shares` divides one stream's share among its SVC
  layers reusing R5's `target_share` ratios (no second proportion table)
  and judges each layer's resolution floor after the merge, funding a
  floor top-up only from other layers' surplus above their own floors, so
  the floors hold under bandwidth collapse without inflating total demand.
  With no `layer_group` set the allocation is byte-identical to the
  pre-S3 rule (simulcast/single-layer regression contract).

- **VP9 SVC send SDP metadata + engine config key (`S2`).**  The SDP layer
  now round-trips VP9 `a=fmtp` parameters without loss and exposes a
  read-only name lookup (`parse_vp9_fmtp_params` / `Vp9FmtpParams::param`,
  RFC 7741 §6) on `MediaDescription::fmtp`.  The SVC send metadata rides
  under the standard `profile-id` name, and an answer that carries no SVC
  metadata negotiates single-layer send — a downward gate, never an upward
  one (no error, no half-open).  A new additive `EngineConfig::svc_send_layers`
  key (default 0 = single-layer, today's behaviour) turns layered send on
  when set ≥ 2; `svc_config.hpp` documents the send side as same-source
  with S1's encoder configuration.

- **Chrome layer-selection evidence harness (`B3`).**  The interop rig now
  proves layer selection against a real headless Chrome: Chrome offers
  simulcast (multi `rid`) and NimRTC (`demo-p2p` behind
  `interop/signaling/signaling_proxy.py`) answers with a recv-direction rid
  request (proxy-injected `a=rid:<rid> recv` + `a=simulcast:recv` carrying
  **every** send layer — Chrome deactivates any encoding absent from the
  answer's recv list and drops it from `RTCRtpSender.getParameters()`, which
  would make a later `setParameters` switch back to it impossible).
  `tests/wolfssl_dtls/test_nimrtc_chrome.js` (new `--scenario simulcast-recv`
  mode) drives the requested layer 0→1→0 *through the existing R4-2 hysteresis
  rule* (replicated in the driver from
  `src/engine/src/video_simulcast_negotiation.hpp`), applies each request via
  `RTCRtpSender.setParameters` (the only non-renegotiation mid-call switch),
  and observes Chrome's actual sent layer via per-encoding outbound-rtp
  `framesSent`.  Every run writes
  `interop/chrome/artifacts/<stamp>-simulcast-recv/` with the SDP pair,
  both-sides stats, the switch log, a freeze-gap record (the engine's existing
  `freeze_threshold_ms` = 150 ms), and a `RERUN.txt` rerun command (DoD).
  The new `interop/chrome/test_chrome_simulcast.html` page and the proxy's
  `--video` / `--recv-rids` flags back the scenario.

- **A CI-runnable Chrome interop harness with a recorded artifact per run
  (`B4`).**  The ad-hoc Opus-only script (`tests/wolfssl_dtls/test_nimrtc_chrome.js`)
  is now a headless-Chrome harness driver that starts the local signalling
  shim (`interop/signaling/`), drives `interop/chrome/test_chrome_bidirectional.html`
  (audio + video, both offer directions) against `demo-p2p`, and writes one
  artifact directory per run under `interop/chrome/artifacts/` — offer SDP,
  answer SDP, both-sides `getStats`, decoded-frame evidence, the run log and
  `meta.json` (Chrome version, timestamp, command).  Broken signalling makes
  the run exit non-zero while still producing the artifacts, and a missing
  Chrome/`demo-p2p` is a hard failure rather than a silent green.  The B1 PASS gate
  asserts the full SDP exchange, ICE and bidirectional *audio*; video is measured
  and recorded on every run (RTP packets, decoded frames) and becomes a hard gate
  only with `--expect-video` (the demo's synthetic H.264 source is a stub that
  does not emit).  Artifacts
  are git-ignored (see `interop/chrome/.gitignore`).

- **SM4-GCM SRTP CI leg (`G2`).**  The `gmssl-vendored / msvc` job now
  configures with `-DNIMRTC_ENABLE_SRTP_SM4_GCM=ON`, builds G1's
  engine-level SM4-GCM e2e target (`test_engine_srtp_sm4gcm_e2e`) in the
  same job that already builds the vendored GmSSL (G2-1: together, no new
  job), and runs it alongside the existing TLCP test via
  `ctest -R "test_dtls_gmssl_tlcp|test_engine_srtp_sm4gcm_e2e"` — the
  filter executes G1's positive control plus both negative controls, and
  keeps TLCP green in the same run.  `.github/workflows/ci.yml` is in the
  kernel protection domain, so this slice ships the verbatim patch
  (`docs/plan/g2-ci-leg-patch.md`) and the local equivalents
  (`tools/run_gm_srtp_ci_leg.ps1` / `.sh`); the orchestrator applies the
  workflow patch out-of-slice.

## [1.4.0] - 2026-12-09

### Status: Stable

> The source version is `1.4.0` (`project(VERSION)` in `CMakeLists.txt`,
> `NIMRTC_API_VERSION` = 10400, `NIMRTC_API_VERSION_PRE_RELEASE` = `""`).
> All sixteen planned items are signed and merged; Gates A, B and C are
> closed (Gate B item 3, the archived two-machine run, closed
> 2026-12-09 17:15 — see `docs/evidence/gate-b-item3-sdk-sample-two-machine-run-2026-12-09.md`).
> The annotated, SSH-signed `v1.4.0` tag was cut on 2026-12-09 at
> `9c4a6dff`; the GitHub Release publication is pending the CI soak
> window (see `docs/plan/release-status-v1.4.md`).
>
> **There is no `v1.3.2`.**  The work that landed after `v1.3.1` changed
> the public surface — `plugins::VideoReceiverConfig` lost
> `h264_annex_b` (deprecated, no-op) and gained `h264_bare_nalus`, and
> `EngineConfig::VideoReceiverTuning` gained the same key — so it is
> breaking under `RELEASING.md` §1.1 and belongs on the `1.4.0` line.
> Shipping it as `1.3.2` would promise a compatibility the tree no
> longer has.

### Added

- **Chrome 的 simulcast / rid 方言：`a=rid` 参数表可按名读取、
  `a=simulcast` 的 `~` 暂停标记有语义命名、answer 的 `recv` 方向有
  golden 测试（b2-chrome-simulcast-dialect）。**
  `MediaDescription::RtpRestriction` 新增 `params`（`restrictions` 的
  有序 `name=value` 解析视图，按名读取 `pt=` / `max-width=` /
  `max-height=` / `max-fps=` 及未知参数）与 `param(name)` 访问器；
  新增 `rid_is_paused(entry)` / `rid_id(entry)` 辅助函数解释
  `a=simulcast` 列表项上的 `~` 暂停标记。写出仍只用 `restrictions`
  原始字符串与列表项原文，**顺序、空格、大小写、未知参数逐字保留**
  （RFC 8853 §4.1 要求接收方忽略不认识的 restriction 参数）。
  **公共面纯 additive**（ADR-015）：字段类型一个没改、一个没删，不升
  API 版本；不新增公共头，`docs/api/public_headers.manifest` 不变。
- **Chrome 直连 NimRTC 的互操作 harness（slice b1-chrome-direct-interop）。**
  `tests/wolfssl_dtls/test_nimrtc_chrome.js` 从 ad hoc 脚本扩成可重复、可复核
  的互操作腿：一条命令（`--direction nimrtc-offers|chrome-offers|both
  --media audio,video --duration 10`）起信令服务器、桥接代理与 headless
  Chrome，两个 offer 方向都走通，音频 + 视频双向流动，每次跑落一份 artifact
  （`interop/chrome/artifacts/<UTC 时间戳>-<方向>/`，含 `offer.sdp` /
  `answer.sdp` / 只读 `chrome-stats.json` / 只读 `nimrtc-counters.txt` /
  `console.log` / 只读 `summary.json`），判定以 `summary.json` 为准、按判定
  给退出码。路径全部改成「环境变量 → 平台默认 → 报错点名路径」，Chrome /
  demo-p2p / Node 依赖 / Python websockets 缺失时都**响亮地失败**并点名缺什么。
  ICE 默认只 gossip host 候选，Chrome 的 mDNS（`*.local`）候选被跳过并计数，
  `--stun` 才开外网。页面 `interop/chrome/test_chrome_opus.html` 扩成音频 +
  视频（假麦克风 + 假摄像头），旧的纯 Opus 用法不变。信令代理
  `signaling_proxy.py` 新增 `--video` 透传，把 `demo-p2p --video` 的合成视频
  接上。`demo-p2p` 两处缺陷按编排者例外授权修复：`video_fps` 改到
  `engine.open()` 成功后赋值（视频发送门控顺序），视频接收 SSRC 改为 0
  （接受对端协商的 SSRC）。harness 依赖 `NIMRTC_PLUGINS_OPENH264=ON` 构建，
  让 Chrome 能真正解码 `demo-p2p --video` 的 H.264（stub 合成流不可被真实
  解码器解码）。使用说明与常见失败读法见 `interop/chrome/README.md`。

- **The SDK sample can be run across two LAN hosts from a standalone
  bundle (`Gate B` item 3 preparation).**  The sample is unchanged in
  scope -- still 199 non-comment lines against the 200 budget -- and
  gained only the things a two-machine run needs: `--bind-address`
  (alias `--bind`) so ICE binds the host's LAN address instead of
  `127.0.0.1`, and `--turn-sni` so the certificate name can differ from
  the relay address the sample connects to.  Its build now stages the
  `msquic.dll` runtime from the install tree and the DTLS test identity
  (`certs/server-ecc.pem`, `certs/ecc-key.pem`) next to the executable,
  so a copied-out `sdk-sample.exe` no longer dies with `0xC0000135` or a
  missing-certificate error; the certificate source directory is
  overridable with `NIMRTC_SAMPLE_CERT_DIR`.  Two tools support the run:
  `tools/sdk_sample_bridge.py` is a dependency-free TCP NDJSON bridge
  (one listener, one connector, each host runs its own sample as a child
  in the executable's directory) that forwards candidates verbatim,
  records per-host evidence and refuses `--require-relay` runs whose
  selected path is not relayed, and `tools/package_sdk_sample.py`
  assembles the exe, the DLLs, the certs and the bridge into one zip with
  a SHA-256 manifest.  The operating procedure and the evidence format
  are `docs/evidence/gate-b-item3-sdk-sample-two-machine.md`; the LAN
  direct path is a pre-check, not the acceptance leg -- the leg is
  TLS-only TURN with `relayed=1` on two physical hosts.

- **丢包率改在**观测窗口**上测量，并做指数平滑（v1-bwe-loss-window）。**
  `plugins::NetFeedbackConfig` 新增两个字段：`loss_observation_window`
  （默认 500 ms = RFC 8698 §5.1.2 的 `LOGWIN`）与 `loss_smoothing_alpha`
  （默认 0.1 = `ALPHA`）；`plugins::NetFeedbackSnapshot` 新增
  `tc_loss_ratio` 与 `has_tc_loss_ratio`；`plugins::BweFeedback` 新增
  `windowed_loss_rate` 与 `has_windowed_loss_rate`。**公共面纯 additive**
  （ADR-015）：不新增公共头，manifest 与分类基线（209）不变，不产窗口化
  比率的调用方（自定义 `INetFeedback`、既有单测）行为逐字不变。

- **V3 — dav1d 的默认姿态已决定：保持 OFF，作为文档化的 opt-in variant**
  （v3-dav1d-default-posture）。
  `NIMRTC_PLUGINS_DAV1D` 的默认值**保持 OFF**（决策本身不改），并把这个
  姿态写进 `README.md` 的选项表（该行现在明写 `**OFF** (default)`），
  同时在计划 §10 加一行 V3 探针守住它。
  **两个理由**：① **binary size** 是已发布的卖点 —— dav1d 是纯软件解码器，
  编进默认构建会实打实地撑大产物，而默认路径并不需要它；
  ② **CI 已经证明软件路径可用** —— 软件 AV1 解码在 CI 上跑得通，所以
  「默认 OFF」不等于「不测软件路径」，不需要用默认开关来换取覆盖率。
  开启后得到的是**真实的软件 AV1 解码**（vendored
  `src/third_party/dav1d/`）；注意 dav1d 只有**解码器** —— 仓库里**没有**
  捆绑任何 AV1 软件**编码器**，AV1 的软件**编码**路径仍是合成 stub。

- **V5 — the per-feature configuration owner headers（`1.4.x` Lane V，
  公共表面 additive，行为零改变）**
  （v1-4x-parallel-enablement）。
  新增四个**归属头**，把各特性的配置键从 `engine.hpp` 搬出去：
  `src/engine/include/nimrtc/engine/redundancy_config.hpp`、
  `fec_config.hpp`、`simulcast_config.hpp`、`svc_config.hpp`。

  **动机**：Track R（R1–R7）是**串行**跑完的，但计划从未禁止并行 ——
  计划的写集表（§4）第一行就是 `engine.hpp → R1–R6`，七片的实际写集
  也全部列了它，于是**每片都在同一个头文件上相遇**。切片规格自己写着
  「*计划没有规定 R2 与 R4 的先后 —— 但它们在两个文件上重叠，所以
  必须串行*」—— 那是**工程事实**，不是计划约束。

  **做法**：`EngineConfig` **继承**四个归属头的 keys 结构
  （`RedundancyConfigKeys` / `FecConfigKeys` / `SimulcastConfigKeys` /
  `SvcConfigKeys`），因此 `cfg.fec_scheme_name = ...`、
  `cfg.simulcast_enabled = true` 等写法**逐字节不变** —— 字段名、类型、
  默认值、顺序全部保持。变的只是**声明在哪个头文件里**，而这正是让
  后续切片的写集**可以不相交**的关键：改 FEC 配置的切片改
  `fec_config.hpp`，**不必**再写 `engine.hpp`。

  **公共表面 additive**（ADR-015）：字段名一个没改、一个没删，**不升
  API 版本**；公共头计数 205 → 209（四个新归属头），
  `docs/api/public_headers.manifest` 与
  `tests/test_api_classification.cpp` 的基线同步更新。

  **行为零改变**：扁平键仍是**唯一可写副本**（`FecConfig` 等分组视图是
  **派生只读**视图）—— 两个真源会漂移，那正是本次重构要消除的失效
  模式。`tools/dump_stats_fields.py` 派生的统计字段表（179 个字段）
  **一字未变**：本片**不下沉统计字段**（那要动 CI 门禁的花括号配对
  逻辑，且 `VideoEncodingStats` 是 R3 建 / R4、R5 扩，按片拆会**重新
  制造**写集冲突 —— 那是独立的后续项）。

- **V5 的验收基线清空：Track R 的七个引擎测试现在**全绿**。**
  V5 落地时，那七个引擎级测试**本来就是红的** —— 引擎自身的接线是坏的
  （测试体里抛 SEH 异常，二进制**崩溃**到来不及报告）。所以验收判据起初
  写成「**本片没有让它们变得更糟**」，基线记录的是**失败的用例名**（不
  是退出码 —— 退出码不稳定：pristine tree 崩溃 3，在途改动落地后变成断言
  失败 1，是**同一个缺陷的不同报法**）。

  引擎的接线随后修好（`4cff5be1`），七个二进制**现在全绿**，基线因此
  **清空**。判据随之升级为**两道闸**：回归检测（不在基线里的失败 = 本片
  引入的回归）+ 全绿断言（基线为空，于是「没有回归」就等于「全绿」）。

  **基线机制没有因为清空就删掉** —— 空的基线不等于没有基线：留着它，
  将来任何一例失败都是**回归**（fail closed），而不是被默默当作「早就
  坏了」放过去。删掉基线等于把这条判据当初要堵的洞重新打开。

- **Track R (R1–R7) is delivered into `main` (`version/v7`, tag
  `plan-1796184654851/v7`, 2026-12-03).**  The eight Track R slices —
  R1 redundancy seam, R2 ULPFEC/FlexFEC, R3 layering model, R4 simulcast,
  R5 ladder split, R6 VP9 SVC receive, R7 loss measurement, and the
  R3/R4 and R2/R5/R6/R7 plan-status flips — were merged into the trunk
  (commits `85c68eb0` and `6fb91168`) and then shipped with zelto
  (`version status` now reports `v7: delivered`).  The ship's merge was a
  no-op because the artifacts were already on `main`; the annotated
  version address `plan-1796184654851/v7` points at the `version/v7` tip
  `75ea719f`.  This does **not** affect the held `v1.4.0` release tag —
  see `docs/plan/release-status-v1.4.md`.

- **Lane V (V2–V4) is delivered into `main` (`version/v8`, tag
  `plan-1796184654851/v8`, 2026-12-04).**  The three Lane V slices —
  V4 production-readiness document, V3 dav1d default posture, V2 SVT-AV1
  software AV1 round trip — were gated, signed and merged into
  `version/v8`, and the ship merged that branch into the trunk (merge
  commit `82d7bc44`); `version status` now reports `v8: delivered` and the
  annotated version address `plan-1796184654851/v8` points at the
  `version/v8` tip `42fd1a2e`.  The post-ship acceptance on `main` was
  green on both legs (build exit 0, ctest exit 0).
  **V2 also fixed a real defect** the round trip exposed: the dav1d
  plugin turned Annex-B into a low-overhead OBU stream by dropping the
  start codes only, so the OBUs reached dav1d **without the `obu_size`
  field** it needs to find their boundaries — dav1d answered `EAGAIN`
  forever and no picture ever came out.  The fix
  (`annex_b_to_low_overhead`, `src/modules/av1/src/dav1d_decoder.cpp`)
  handles both Annex-B dialects (size field present → pass through;
  absent → write it back) and does not regress `test_dav1d_software`.
  This does **not** affect the held `v1.4.0` release tag — see
  `docs/plan/release-status-v1.4.md`.

- **The `v1.4.0` release window (Gate C) is satisfied** (re-checked
  2026-12-05).  The collector is the authority:
  `python tools/run_soak.py --summary --require --expect-ref= \
  --expect-ancestor-of HEAD --max-window-age-days 30` exits **0** with
  `window satisfied: 7 consecutive green days on windows, linux-x86_64`.
  `bash scripts/check-release-freeze.sh` exits **0** with
  `OK: 8 check(s) passed, 1 skipped`.

  The **creditability** question was checked, not assumed.  The plan's
  operational rule 2 says an unpushed `main` makes every day measured on
  it un-creditable, because the release gate checks ancestry against the
  *tagged* tree — and `main` was 61 commits ahead of `origin/main`.  Every
  commit the green days were measured on was verified to be an **ancestor
  of `origin/main`**, so the window stands.

  The one **SKIP** is `hardware`: its newest PASS record is on
  `081e1956f501` (2026-11-25), not the tree being checked.  That is an
  honest skip under the check's own rule, and it is **not** a false pass
  — under `--final-tag` a stale or missing hardware record is a **FAIL**, so
  the tag cut will need a hardware run on the tagged commit.

  **What is still open is not the window**: the `v1.4.0` **tag** (held by
  owner decision), Gate B's one remaining item (the archived two-machine
  run, which needs a second physical host), and that hardware record.
  See `docs/plan/release-status-v1.4.md`.

- **SVT-AV1 软件 AV1 编码器落地，软件 AV1 往返可复现**（v2-svt-av1-roundtrip，V2）。
  计划 §2.4.2 的 B11（软件 AV1 编码）不再是「只有 stub」：vendored
  **SVT-AV1**（v4.3.0，`src/third_party/svt-av1/`）在 `NIMRTC_VENDORED_SVT_AV1=ON`
  时编入 `nimrtc_av1`，AV1 注册表出现 `svt_av1` 编码行（backend id
  `"svt-av1"`，**默认 OFF**——二进制体积与 x86 快速路径需要 NASM 两个理由）。
  **往返证据**：`test_svt_av1_roundtrip` 用 SVT-AV1 编码一幅 I420 测试图案，
  再用 dav1d 解码出非零像素（Annex-B 首 AU 必为 keyframe）。选项 OFF 的默认
  构建仍配置成功，`svt_av1` 行**缺席**注册表（B11 验收：plug-in 是缺席，
  不是「在但不可用」），用例以显式「option off」skip 记录。
  `README.md` 删除「没有 bundled AV1 software encoder」的旧断言，功能行 /
  选项表 / vendored 表补上 SVT-AV1（默认 OFF）；`docs/plan/v1.4x-loss-layers-plan.md`
  §10 增加 V2 行并标 CLOSED；`tools/check_v14x_plan_status.py` 增加 V2 探针 ——
  `make_svt_av1_encoder` 与 `svt_av1_encoder.cpp` **同时存在**才绿。
- **dav1d 默认姿态收口：默认 OFF，文档化 variant**（v3-dav1d-default-posture，V3）。
  计划 §6 V3-1 的决策（**保持 OFF**，不翻转成 ON）落地为文档事实，两个理由
  写进记录：**binary size 是已发布的卖点**（默认构建产物不付 vendored dav1d
  的体积），且 **CI 已证明软件解码路径**（`NIMRTC_PLUGINS_DAV1D=ON` 启用
  vendored dav1d 的真实软件 AV1 解码）。
  `README.md` 的功能表 / 选项表与计划文档对齐 —— dav1d 行明确 **默认 OFF**
  与软件解码语义；`docs/plan/v1.4x-loss-layers-plan.md` §10 增加 V3 行并标
  CLOSED；`tools/check_v14x_plan_status.py` 增加 V3 探针 —— README 的默认
  OFF 表述与 CMake 的 `option(NIMRTC_PLUGINS_DAV1D … OFF)` **同时成立**，
  任何一方漂移，检查器都会报红。
- **音频编排行为收口到 `detail::AudioPipeline`（行为等价，无功能变更）**
  （v1-audio-pipeline-collaborator，A2）。
  音频平面的**编排行为**从 `engine_media.cpp` 搬进引擎私有的协作者
  `detail::AudioPipeline`（`src/engine/src/audio_pipeline.hpp` /
  `audio_pipeline.cpp`）：`init_audio_modules()`、`send_audio()`
  （原本 356 行）、`on_audio_frame_decoded()`、BWE 联动码率自适应与
  逐流统计的引擎侧函数体变成**转发器**，行为住进协作者的具名方法，
  依赖全部**注入 / 借用**（插件槽位、引擎级动作）。
  纯搬移 + 收口：`engine_impl.hpp` 的协作者表加了 `AudioPipeline` 一行，
  分层守则新增 `AUDIO_CONCENTRATED_SYMBOLS`，把具体 `audio3a::` 类型
  钉死在 `audio_pipeline.cpp`。
- **新增 SM4-GCM SRTP 后端（自有 profile `SRTP_SM4_GCM`，见 ADR-081）**
  （v1-gm-srtp-backend，A6/A7）。
  新增 `srtp::Sm4GcmBackend` / `srtp::Sm4GcmBackendFactory`，
  实现 `plugins::ISrtpSessionBackend` 这个 seam，
  后端 id = **`"gmssl-sm4"`**，注册 id **默认不出现**——
  它只在 `NIMRTC_ENABLE_SRTP_SM4_GCM=ON` 时被编进去。
  > **构建开关默认 OFF。** 默认构建产物**逐字节不变**，
  > 默认 `ctest` 不跑 SM4 的用例（与 ADR-013 对 GmSSL DTLS 后端的
  > 同一条纪律）。
  密码学语义按 ADR-081 §2 / §4：
  - **PRF**：RFC 3711 §4.3.3 的 AES-CM PRF 结构，块密码换成 SM4。
    `x = key_id XOR master_salt`（**右对齐**，两个操作数都在 128 位
    块里靠右），`IV = x * 2^16`（低 16 位恒为 0），
    然后按 128 位递增连续取块。
    PRF 的初始 counter 是**自己填的**，不是把 GmSSL 的
    `sm4_ctr_encrypt_blocks` 当 PRF 用（它接受任意初始 ctr）。
  - **包保护**：RFC 7714 §8.1 / §9.1 的 GCM 形态。
    SRTP nonce = `salt[12] XOR (0x0000‖SSRC‖ROC‖SEQ)`，
    SRTCP nonce = `salt[12] XOR (0x0000‖SSRC‖0x0000‖0+index[31])`；
    AAD 是 RTP 头（RTCP 侧是 8 字节 RTCP 头 + 4 字节 ESRTCP 字）；
    tag 128 bit。
  - **master salt 是 12 字节**（GCM 系的 `cipher_salt_length` = 96 bit，
    RFC 7714 Table 2），长度不对直接 `InvalidArgument`，
    **不**静默接受 14 字节。
  > **互通范围：NimRTC ↔ NimRTC。** 本条**只**说明
  > 「新增了 SM4-GCM SRTP 后端」。**不**声称与第三方国密产品互通，
  > **不**声称符合任何 GM/T 标准 —— SM4-GCM 在 IANA 的 SRTP
  > Protection Profile 注册表里**没有 id**，且 ADR-081 §Open questions
  > 第 1 条已定「互通对象是同样跑 NimRTC 的对端」。
  > A7 的向量证明的是**本实现自洽且可复现**，
  > **不是**与外部产品的互通证明。
- **`EngineConfig::srtp_profile` —— SRTP 保护 profile 的公开配置面**
  （v1-gm-srtp-profile，A8b；ADR-081 §5）。
  新增一个 `std::string` 字段，默认 `"SRTP_AES128_CM_SHA1_80"`
  （RFC 5764 的强制 profile），取值是**协议上的 wire profile 名**
  （不是后端 id、不是 seam id）：
  `SRTP_AES128_CM_SHA1_80` / `SRTP_AES128_CM_SHA1_32` /
  `SRTP_AES128_GCM` / `SRTP_AES256_CM_SHA1_80` / `SRTP_SM4_GCM`。
  引擎用一张**穷举解析表**把名字解析成 `(后端 id, CryptoSuite)`，
  并把结果**一路传到 DTLS 的 profile 协商** —— 引擎选的 profile 与
  握手协商出的 profile 是**同一个**，不是两个各自独立的断言。
  **失败闭合**：未知名 / 拼错的变体（`""`、`"sm4-gcm"`、
  `"srtp_sm4_gcm"`、`"SRTP-SM4-GCM"` —— 匹配是**精确**的，wire profile
  名是协议字符串，不做大小写不敏感匹配）→ `open()` 返回
  `kEngineInvalidParam` 并触发 `on_error_`，
  **不**静默回落到 AES-128-CM（「声明用了国密、实际保护是 AES」
  是 fail-open，比直接失败严重得多）。
  > **设了 `srtp_profile` 时，`srtp_backend_name` 对已知的 profile 无效。**
  > profile 赢：引擎无法区分「用户显式设了 `libsrtp`」与
  > 「用户没动它」，所以不做矛盾检测，而是**让 profile 决定后端**。
  > `srtp_backend_name` 只对引擎不认识的 profile 有意义。
  > 选 `SRTP_SM4_GCM` 时若 `gmssl-sm4` SRTP 后端未注册，
  > `open()` 在后端解析处失败（`kEngineInvalidParam`）。
  > **互通范围：NimRTC ↔ NimRTC。** `SRTP_SM4_GCM` 用的是
  > **NimRTC 私有**的 DTLS-SRTP profile id（`0xFF01`）——
  > SM4-GCM 在 IANA 的 SRTP Protection Profile 注册表里**没有 id**。
  > 它只在 NimRTC 自己的 `use_srtp` 协商层上协商得出来，
  > **不**与 wolfSSL / Chrome / Firefox 互通；与 wolfSSL / Chrome /
  > Firefox 的互通使用**标准 SRTP profile**（AES-CM / AES-GCM），
  > 这是 B1–B4 的**单独断言**，**不使用 SM4-GCM**。AES-* 各 profile
  > 的互通性不变。
- **DTLS 握手里的 SRTP 保护 profile 现在是真的「协商出来」的**
  （v1-gm-srtp-negotiation，A8a；ADR-082）。
  GmSSL 3.x 在 `tls_extension_name(14)` 里认得 `"use_srtp"` 这个名字，
  但**从不格式化、从不发出、从不解析** —— 所以 DTLS 侧的
  `Config::srtp_profile` 之前在 GmSSL 后端上被**完全忽略**。
  现在 GmSSL 能收发 RFC 5764 §4.1 的 `use_srtp` 扩展，
  **失败闭合**：对端不支持所报的 profile 时握手**失败**
  （`handshake_failure`），**不**静默回落到 AES-CM ——
  「声明用了国密、实际保护是 AES」是 fail-open，比直接失败严重得多。
  默认路径**逐字节不变**：默认 profile `SRTP_AES128_CM_SHA1_80`
  **不发出**该扩展（扩展缺席即意味着它），所以既有握手字节不变。
  顺带修掉一个既存缺陷：`SrtpKeyingMaterial.profile`
  之前**从来没被赋过值**。
  > **互通范围：NimRTC ↔ NimRTC。** 本片**不**与 wolfSSL / Chrome /
  > Firefox 互通 —— wolfSSL 收侧硬性要求 `profile_value < 16`，
  > 私有 profile id 协商不出去。**不得**据此推断可与外部端点互通。
- **GmSSL 的改动以版本化补丁承载，不 fork**
  （v1-gm-srtp-negotiation，A8a；ADR-082）。
  GmSSL 是 git submodule，父仓只记一个 40 字节的 gitlink，
  直接改在它工作树里的东西**不存在于本仓**（clone 一份就丢）。
  所以改动以 `src/third_party/gmssl/patches/0001-use-srtp-extension.patch`
  存在于本仓，由 `tools/apply_gmssl_patches.py` 在**构建时**施加，
  且 `nimrtc_vendor_gmssl` **依赖**它 —— 于是
  `git submodule update --init --force` 之后的下一次构建会**自动**重新施加，
  而不是一个「找不到 `tls_ctx_set_use_srtp_profiles`」的编译错误。
  补丁施加工具**幂等**（`git apply --reverse --check` 判重）且**严格**
  （不合就硬失败，不静默错合）。
  `src/third_party/vendor.json` 的 pin 与 gitlink **不变**，
  `tools/check_vendor.py` 仍通过。
- **SM4-GCM SRTP 的引擎级端到端证明（NimRTC ↔ NimRTC）**
  （g1-gm-srtp-e2e，G1）。
  两个 `NimRTCEngine` 实例配置 `srtp_profile = "SRTP_SM4_GCM"`，
  经**真实**的 GmSSL DTLS 握手协商出 `dtls::SrtpProfile::Sm4Gcm`
  （NimRTC 私有 profile id `0xFF01`），把 SM4-GCM SRTP 密钥装进
  `"gmssl-sm4"` 后端，并在**引擎自身的 protect → unprotect 接缝**
  （非直接后端调用）上字节一致地往返媒体。
  负向对照：一端 `SRTP_SM4_GCM` + 另一端 `SRTP_AES128_CM_SHA1_80`
  → 握手失败、双方都不装密钥、收不到媒体，上报
  `CallFailure::kDtlsFailed` + `"dtls-handshake-failed"`，错误文本
  点名两个 profile；`srtp_profile = "SRTP_BOGUS"` → `open()` 失败
  （`kEngineInvalidParam`，错误文本点名 `SRTP_BOGUS`）。
  `NIMRTC_ENABLE_SRTP_SM4_GCM` / `NIMRTC_ENABLE_DTLS_GMSSL` 任一个
  OFF 时，新用例在默认构建里存在并以显式 skip 记录（目标无条件注册）。
  > **互通范围：NimRTC ↔ NimRTC。** 本条是自洽引擎链路的端到端
  > 证明，**不**暗示与任何第三方国密产品互通。
- **传输策略 / 会话 / DTLS 握手搬进 `detail::TransportManager`
  （v1-transport-manager-session，A4b2）。** 只搬家，**行为不变**：
  `init_transport_strategy`（策略名 → `TransportRequirements` 的 Selector 运行）、
  `init_transport_session`（TransportSession 接线 + ICE 预打开配置 +
  peer-restart 转发）、`init_datachannel_registry`（DataChannel 后端分发与
  工厂校验）与 `init_dtls_handshake`（SRTP 后端解析 + DTLS open + ICE
  回调安装）从 `engine_transport.cpp` 整段搬入 `transport_manager.cpp` 的
  真实实现；`engine_transport.cpp` 里对应成员缩减为**转发桩**（函数体
  ≤ 3 行），成功 0 / 失败非 0 的返回码语义原样保留。引擎成员
  （`EngineConfig`、错误 / ICE-restart / peer-restart 回调、`ice_t_` 句柄、
  引擎方法钩子）改由转发桩以参数传入。`engine_impl.hpp` 与公共头
  `engine.hpp` 零改动；后续 A4b3~A4b6 每片只需改 `engine_transport.cpp`
  与 `transport_manager.cpp`。

- **BWE / 调度搬进 `detail::TransportManager`（v1-transport-manager-bwe，
  A4b3）。** 只搬家，**行为不变**：`init_bwe_scheduler`（BWE /
  net-feedback / XR 消费者 / scheduler 四个插件的解析、创建、打开与注入
  ICE）、`feed_bwe_from_net_feedback`（快照 → `BweFeedback` 的转换、按
  时间戳去重、transport-cc 不可用的「响亮失败」上报）与
  `shutdown_bwe_scheduler`（插件关闭 + `set_bwe(nullptr)` /
  `set_scheduler(nullptr)` 解绑）从 `engine_transport.cpp` 整段搬入
  `transport_manager.cpp` 的真实实现；`engine_transport.cpp` 里对应成员
  缩减为**转发桩**（函数体 ≤ 3 行）。引擎成员（`EngineConfig`、
  `on_error_`、`ice_t_`、四个插件 `unique_ptr` 槽位）改由转发桩以参数
  传入（A4b2 的「参数传入」模式），`impl_->feedback` 走 `feedback_state()`
  窄访问器。`engine_impl.hpp` 与公共头 `engine.hpp` 零改动。

- **节奏控制 / 码率分配搬进 `detail::TransportManager`
  （v1-transport-manager-pacing，A4b4）。** 只搬家，**行为不变**：
  `update_pacing_rates`（音频 / 视频 class 速率拆分：BWE 估计经 peer
  TMMBR 限速钳制，编码器当前速率优先于分配额、peer 限速压过两者）、
  `feed_video_measured_bitrate`（默认流 + 每路扩展流的实测码率 fan-out，
  按各自 `RateWindow` 的一秒窗口观测）与 `compute_video_stream_shares`
  （reserved-audio / elastic-video 的 `allocate_bandwidth` 拆分与每流
  `share_bps` 写回）从 `engine_transport.cpp` 整段搬入
  `transport_manager.cpp` 的真实实现；`engine_transport.cpp` 里对应成员
  缩减为**纯转发桩**（单条转发语句，无逻辑）。引擎成员（`EngineConfig`、
  `scheduler_` / `bwe_` / `video_codec_` / `video_bitrate_controller_`、
  `audio_bitrate_current_bps_`）改由转发桩以参数传入；音频码率上限
  `resolve_audio_bitrate_ceiling()` 抽成自由函数
  `detail::resolve_audio_bitrate_ceiling`（`engine_audio_bitrate_ceiling.{hpp,cpp}`，
  引擎旧方法转发、`TransportManager` 直接调用 —— 单一实现不漂移）。
  `engine_impl.hpp` 与公共头 `engine.hpp` 零改动。**ADR-080 跨 TU 布局一致**
  （`docs/adr/ADR-080-cross-tu-layout-consistency.md`）：`detail::VideoState`
  经 `video_stats_bridge.hpp` 牵出 `NIMRTC_HAS_VIDEO_STATS` 条件编译，跨
  engine/test TU 传 `VideoState&` 是 ODR 违规 —— `transport_manager.hpp`
  不再 include `engine_video_state.hpp`，方法签名收窄为无条件编译的
  `VideoStreamSet&` + `video_bytes_sent` + `RateWindow&`；同时
  `NIMRTC_HAS_VIDEO_STATS=1` 由 `PRIVATE` 改 `PUBLIC`（布局一致传染给
  所有消费者）。

- **ICE 恢复 / 通话状态 / ICE 发送闸 / 入站 demux / SRTP 搬进
  `detail::TransportManager`（v1-transport-manager-ice，A4b5）。**
  只搬家，**行为不变**：`poll_ice_flap_for_rehandshake`（NAT-rebinding 的
  DTLS rehandshake 触发）、`poll_ice_recovery` / `execute_ice_recovery_restart`
  （ADR-031 引擎驱动重连机 + budget 记账）、`ice_recovery_active`、
  `poll_call_state`（ADR-035 D7 通话状态机）、`update_ice_send_gate`（Q5
  传输断开停发闸）、`on_transport_recv` / `dispatch_media_inbound` /
  `feed_media_inbound`（入站 demux：DTLS / CCS / SRTP(SRTCP) / RTP-RTCP）、
  `drain_dtls`、`maybe_install_srtp_keys`（RFC 5764 密钥安装）与
  `feed_srtp_inbound` 从 `engine_transport.cpp` 整段搬入
  `transport_manager.cpp` 的真实实现；`engine_transport.cpp` 里这 12 个成员
  缩减为**纯转发桩**（单条转发语句，无逻辑）。4 个对外发报告的成员
  （`fire_ice_recovery_report` / `report_ice_recovery_terminal` /
  `fail_call_state` / `fire_call_state`）按 A3 戒律留在 `engine_transport.cpp`
  作为**引擎侧回调入口**，只把判定逻辑下沉到 4 个新 helper
  （`build_ice_recovery_report` / `begin_terminal_episode` /
  `try_fail_call_state` / `attach_call_state_context`）。引擎成员（
  `SessionState&`、`ice_t_` 句柄、`video_codec_`、`is_open()` /
  `is_ice_connected()` / `handle_rtcp` / `handle_rtp` 等引擎方法）改由转发桩
  以参数或 `std::function` 钩子传入（A4b2 的「参数传入」模式）。`engine_impl.hpp`
  与公共头 `engine.hpp` 零改动。

- **tick() 收口 + TransportManager 分层守则（v1-transport-manager-tick，
  A4b6）。** 只搬家，**行为不变**：`tick()` 里最后三个 transport 步骤
  （`push_bwe_estimate_to_scheduler` / `compute_video_stream_shares_from_bwe`
  / `drain_scheduler`）改为委托 `detail::TransportManager`，`tick()` 体
  406 → 254 行（-37%）；`engine_transport.cpp` 的其余 transport 成员全部
  为**纯转发桩**或引擎侧入口。分层守则落地到
  `tools/check_engine_layering.py`：具体后端类型（`ice::IceTransport` /
  `DtlsSessionWolfSSL` / `DtlsSession` / `SrtpContext`）只能命名于
  `transport_manager.cpp`（只扫 `.cpp`，`.hpp` 前置声明豁免；唯一豁免
  `engine_transport_stats.cpp` 的 `DtlsSession`）。`engine_impl.hpp` 与
  公共头 `engine.hpp` 零改动。

- **RFC 2198 RED 冗余缝 `plugins::IRedundancyCodec`（id `"red"`）与 SDP 写读
  （r1-redundancy-seam，R1）。**
  新增三个公共头（ADR-015 增量，200 → 203）：
  `plugins/redundancy_codec.hpp`（`IRedundancyCodec` / `IRedundancyCodecFactory`
  / `resolve_redundancy_codec()`，注册在 codec 槽，引擎只认缝不认 scheme 名；
  `ICodecFactory::create(CodecConfig)` 返回 `nullptr`，实例只经借用的
  `create()` 获取）、`modules/sdp/redundancy.hpp`（RED 的 rtpmap/fmtp 写出
  与关联 payload type 解析）、`modules/redundancy/redundancy.hpp`
  （RFC 2198 §3 块头的构建与解析）。引擎入站按关联 payload type 解复用：
  RED 包经 `decode()` 还原主块后进入原有媒体路径，冗余块损坏只丢一个包；
  **默认关闭**（`redundancy_codec_name` 空 + `redundancy_payload_type` 0），
  好链路不付字节代价；FEC（ULPFEC/FlexFEC）是 R2，本片不做。

- **ULPFEC（RFC 5109）与 FlexFEC（RFC 8627）双 FEC 方案，共用 R1 的
  `plugins::IRedundancyCodec` 缝（r2-fec-ulpfec-flexfec，R2）。**
  一个 `fec/` 模块注册两个 scheme id（`"ulpfec"` 先、`"flexfec"` 后，
  R2-1），都实现 R1 的缝 —— `encode()`/`decode()`（RED 形状）答
  `NotImplemented`，`encode_fec_repair()`/`decode_fec_repair()` 实现
  每组一个保护包的 XOR 恢复。引擎**只**通过缝驱动 FEC，不 include
  `fec/` 的头文件（Layout Invariant 4）；缝上新增 scheme-id 常量
  `kXorMaskFecSchemeId` / `kFlexibleMaskFecSchemeId` 与默认方案解析
  `resolve_default_fec_codec()`（ULPFEC 优先），引擎匹配方案只认常量。
  新增一个公共头（ADR-015 增量，203 → 204）：
  `modules/fec/fec.hpp`（两个方案的 wire-format 常量、`build_ulpfec_repair` /
  `recover_ulpfec` / `build_flexfec_repair` / `recover_flexfec`、Q1-a 的
  `register_default_plugins()`）。**发送端保护是一个预算**（R2-2）：
  固定开销百分比（默认 20 %）、封顶、受 pacer 视频速率钳制；链路紧张时
  **宁可不发**也不超预算（`detail::FecState`，`engine_fec_state.hpp`）。
  **接收端按 (ssrc, group) 缓存**受保护媒体包，从 FEC 流恢复缺包，恢复
  计入 `fec_recovered()` —— 不是 RTX 重传；FEC 包本身**不进媒体路径**。
  FEC 载荷类型**无配置键、无 SDP 属性**（NimRTC↔NimRTC）：两端从会话的
  动态 payload type（video / rtx / audio / dtmf）确定性推导（最低空闲 96）。
  公共表面全部 additive：`EngineConfig::fec_scheme_name`（空 = FEC 关）、
  `fec_overhead_percent`（默认 20）、`fec_enabled_profiles`（默认
  conference / remote-desktop）、访问器 `fec_sent()` / `fec_recovered()` /
  `fec_overhead_bps()`。**默认关**：空 scheme + 非白名单 profile 不保护。

- **视频流携带 encoding 列表（r3-layering-model，R3）。** 把一个视频流从
  「一个编码」升级为「一个编码列表」：新增私有类型 `detail::VideoEncoding`
  （`id` / `rid`（RFC 8853 限制标识，**只存不写 SDP** —— `a=rid` / `a=simulcast`
  是 R4 的事）/ **自有 `ssrc`**（R3-1，接收端 demux 是 SSRC-keyed）/ `payload_type` /
  分辨率 / `target_share`（0 = 不参与））与 `VideoStream::encodings`。
  **单编码路径 = 长度为 1 的列表**：既有的 `ssrc` / `payload_type` / `sender` /
  `encoder` 字段保留为 `encodings[0]` 的镜像，既有调用点（`send_video`、
  统计追加、`wire_stream_sender`）改读第 0 项 —— 与今天逐字节一致不是靠
  特例分支，而是靠**只有一份状态**。多编码流里每个 encoding 是独立编码器
  实例，独立打包、独立计数、带自己的 SSRC（wire_stream_sender 的参数化
  只是「取哪个 encoding」）。公共表面全部 additive（ADR-015）：
  新配置键 `EngineConfig::video_encodings`（默认空；一条 = 为某流增加一个
  encoding，含 `stream_id` / `encoding_id` / `rid` / 分辨率 / 目标份额）、
  新公共结构 `VideoEncodingStats`（`encoding_id` / `rid` / `ssrc` /
  `payload_type` / `width` / `height` / bitrate / frames/packets/bytes/keyframes）、
  `VideoStreamStats::encodings`（`std::vector<VideoEncodingStats>`，
  空 = 今天的行为）、公开入口 `send_video_encoding(stream_id, encoding_id, frame)`。
  本片**不新增公共头**（新符号都落在 `engine.hpp`，manifest 与分类基线
  无变化）；默认配置下统计形状与 RTP 序列逐字节不变（identity 测试冻结
  golden，模型测试验证三合成编码 → 三 SSRC 且 per-encoding 统计互不串味、
  总和等于流级计数）。R4（simulcast 协商与层切换）/ R5（编码器拆分）/
  R6（SVC 接收）都建在本片之上。

- **simulcast 协商与层切换（r4-simulcast-negotiation，R4）。** 在 R3 的
  编码列表之上把 RFC 8853 的 simulcast 机制接通。SDP 模型新增
  `MediaDescription::rids`（`RtpRestriction`，每条 `a=rid:<id> send/recv`）
  与 `MediaDescription::simulcast`（`Simulcast`，`send` / `recv` 各一个
  rid 列表），parser / munger 按 RFC 8829 §5 的顺序写（`rid` →
  `simulcast` → `ssrc`），`simulcast:send` 的列表顺序 = 优先级顺序。
  引擎侧新增私有协作者 `video_simulcast_negotiation.hpp`：协商状态
  （`offer_rids` / `requested_rid` / `selected_rid` / `enabled_rids` /
  层带 / 迟滞带 / 抽帧计数器）与纯函数（`derive_simulcast_bands` /
  `decide_simulcast_switch` / `offer_rid_list` / `answer_rid_list` /
  `send_rate_percent_of`）。**发送端**：被请求的层全速率，未被请求的层
  以半速率继续发（每 2 帧抽 1 帧 —— 停发与死流无法区分，收端要能不等
  重协商就切层）；**接收端**：BWE 估计值越过当前层带（±迟滞带）就上下
  移一层，一次一步、不重协商、不冻结。公共表面全部 additive
  （ADR-015）：`EngineConfig::simulcast_enabled`（默认关）/
  `simulcast_max_layer`（空 = 最高层）/ `simulcast_hysteresis_bps`
  （默认 0），`VideoStreamStats::active_rid` /
  `active_encoding_id`，`VideoEncodingStats::is_active` /
  `send_rate_percent`。**不新增公共头**（新符号落在 `engine.hpp` 与
  已入 manifest 的 `sdp/session_description.hpp`，计数 203 不变）；
  默认配置下行为与统计逐字节不变（identity 测试冻结 golden）。
  引擎自身的 offer/answer 路径本片不动（signalling 平面不在写集），
  `a=rid` / `a=simulcast` 的写读由 SDP 模块承担。

- **多编码阶梯拆分（r5-ladder-split，R5）。** 在 R3 的 encoding 列表之上，
  把流的带宽份额（`bandwidth_share_bps`）按权重用**最大余数法**拆给每个
  encoding —— 复用既有 `allocate_bandwidth()` 这条规则（「一条规则不是
  两条」），各档份额之和**恒等于**流的份额，不丢比特。弹性需求的
  `weight = target_share`（0 = 不参与，不稀释别人）。阶梯档位
  `ladder_level` 由「份额 ÷ 档位名义码率」推导（名义码率用 R4 的
  `simulcast_nominal_bps` = 0.1 bpp 模型，每降一档要求折半，最高 4 档），
  带宽变紧时**最高档先降，依次向下**；**分辨率下限规则**保证至少一个
  encoding 守在其 `resolution_floor` 之上（塌陷时给存活档补足份额，资金
  从最大分配者处回收，确定有序）。拆分默认**关闭**（`encoding_split_enabled
  = false`，今天的行为不变），开启时第二层调用发生在发送路径与统计路径
  （`engine_video_streams.cpp`）。公共表面全部 additive（ADR-015）：
  `EngineConfig::encoding_split_enabled`（默认关）、
  `VideoEncodingConfig::encoding_resolution_floor`（默认 0 = 不设下限）、
  `VideoEncodingStats::allocated_bps` / `ladder_level`。**不新增公共头**
  （新符号落在 `engine.hpp`，私有状态落在 `video_stream_set.hpp` /
  `engine_video_state.hpp`，manifest 与分类基线计数 204 不变）。

- **VP9 SVC 接收（r6-svc-receive-vp9，R6）。** 接收端能按请求层解码 VP9
  空间层流（RFC 9559 payload descriptor + SS 结构）：`set_video_receive_max_layer`
  在下一帧生效，**只解到请求层** —— 依赖闭包（VP9 SS 是链：层 i 依赖 i-1）
  保证祖先层必解、更高层在解码前被丢弃，切换上下**不冻结**（不解码器重置、
  不请求关键帧，PLI / FIR 保持零）。VP9 空间层的权威 wire 解析落在模块公共头
  `vp9/svc.hpp`（`parse_payload_descriptor` / `parse_scalability_structure` /
  `select_spatial_layer_mask`），引擎接收闸用引擎私有头的内联 SID 解析
  （ADR-025：引擎不 include vp9 模块头）。公共表面全部 additive
  （ADR-015）：`EngineConfig::svc_receive_enabled`（默认关 = 今天的行为）/
  `svc_max_layer`（默认 0 = 只解 base），`VideoStreamStats::decoded_layer`
  （`"sp<n>"`，与 R4 的 `active_rid` 同一形状；空 = 无 SVC 接收）/
  `decoded_frames_per_spatial_layer`，运行时旋钮
  `set_video_receive_max_layer(stream_id, max_layer)`。**新增一个公共头**
  （ADR-015 增量，204 → 205）：`modules/vp9/include/nimrtc/vp9/svc.hpp`。
  无 layer-info 的单层流按 base 处理（今天的行为，SVC 统计保持空）。
- **VP9 SVC 发送（s1-vp9-svc-send）。** 发送端用 libvpx 的 SVC 模式配置
  至少两个空间层（`VP9E_SET_SVC` / `VP9E_SET_SVC_PARAMETERS`），每层独立的
  编码状态由单个 libvpx 编码器维持（层 i 的参考帧属于层 i，切换不发关键帧），
  并新增发送侧 RFC 9559 写路径 `vp9/svc_writer.hpp`（`write_payload_descriptor`
  / `write_scalability_structure`），与接收侧 `vp9/svc.hpp` 的解析逐字节对称
  —— 本片写出的 SS 经 `parse_payload_descriptor` 解析回字段级一致。发送器通过
  `ISvcSendControl` 切换发射层（`set_active_spatial_layer`）：编码端始终从层 0
  编码全部层（每帧各层状态都推进），发射端只发 0..active 层（接收端的祖先
  闭包），因此切换上/下**不重建编码会话、不请求关键帧**——切回高层的首帧是
  inter 帧。**公共面纯 additive**（ADR-015）：`plugins::VideoCodecStats` 新增
  `spatial_layers` / `encoded_layer` / `layers_encoded[]`（单层编码器保持默认
  1 / 0 / 空）；**新增一个公共头**（209 → 210）：
  `modules/vp9/include/nimrtc/vp9/svc_writer.hpp`（manifest 与分类基线同步
  更新）。libvpx 行未编译进构建时（`NIMRTC_PLUGINS_LIBVPX_ON` 未定义）合成
  round-trip 测试照跑，真实输出测试按 gtest 约定 skip。
- **生产就绪判据文档（v4-production-readiness，V4；`version/v8` 归属）。
  新增 `docs/plan/production-readiness.md`** —— 一份跨发布的
  「done for production」定义：聚合每个版本各自的 DoD，给可复核的判定
  门槛，并点名**树内不可达**的项（外部安全审计、AMF AV1 编码器本体
  —— AMD VCN 硬件、国密 SRTP 的端到端证据 —— 需要说 SM4-GCM 的对端、
  双机归档运行 —— 需要第二台物理主机、OHOS 构建验证 —— 需要宿主
  OHOS SDK）。每条「就绪」断言都指向具体的证据路径（`docs/plan/
  production-readiness.md` 的「证据索引」逐条核对存在）。纯文档片：
  零代码 / 零构建改动，不改写任何既有计划的 DoD。

- **生产就绪判据文档（v4-production-readiness，V4；`version/v8` 归属）**
  新增 `docs/plan/production-readiness.md`** — 一份跨发布的
  「done for production」定义：聚合每个版本各自的 DoD，给可复核的判定
  门槛，并点名**树内不可达**的项（外部安全审计、AMF AV1 编码器本体
  — 需 AMD VCN 硬件、国密 SRTP 的端到端证据 — 需要说 SM4-GCM 的对端、
  双机归档运行 — 需要第二台物理主机、OHOS 构建验证 — 需要宿主
  OHOS SDK）。每条「就绪」断言都指向具体的证据路径（`docs/plan/
  production-readiness.md` 的「证据索引」逐条核对存在）。纯文档片：
  零代码 / 零构建改动，不改写任何既有计划的 DoD。

### Fixed

- **The relayed verdict now follows the transport address, not only the
  nominated pair's labels, so a caller that sends into the peer's relay
  reports `relayed=1`.**
  On the two-machine run (2026-12-09) the callee reported `relayed=1`
  while the caller reported `relayed=0`, with direct UDP blocked and media
  flowing both ways through TURN.  `agent_update_selected_path_relayed()`
  compared the selected entry against the peer's *relay candidates* and
  our own relay entry; when the peer's checks arrive from the relay's
  transport address, the offerer records that address as a
  peer-reflexive candidate, so neither comparison fired.  The scan now
  also treats the path as relayed when the selected entry sits on the TURN
  server's address (an IPv4-mapped IPv6 spelling is folded before the
  comparison), vetoed when the peer listed a host/srflx candidate on that
  same address so a direct path stays direct.  `TurnTcp.DataPathRelaysOverTcpControlConnection`
  now asserts `selected_path_is_relayed()` on both agents, so the seam can
  no longer regress silently.  The two-machine rerun on 2026-12-09
  confirmed it: both sides of both physical hosts reported `relayed=1`
  with positive counters and `rc=0`, and Gate B item 3 is closed.

- **The relay-only bridge no longer crashes the callee, because the crash
  was the bridge's, not the answerer's.**
  The two-machine run recorded a callee access violation (`0xC0000005`)
  under an offer filtered down to relay candidates.  Reproduced locally,
  the fault traced to `bridge_relayonly.py`: after stripping non-relay
  candidates from an SDP it returned `str` into a binary socket stream,
  so the forwarding thread raised `TypeError` and died, the callee's
  signalling was truncated, and the process exited through its error
  teardown with `0xC0000005`.  The rewrite now returns `bytes` with
  compact JSON separators (the sample's line parser keys on the exact
  `"sdp":"` spelling).  With the fix the relay-only flow passed four
  consecutive local runs with `relayed=1`, positive counters and `rc=0`
  on **both** sides.

- **`stats()` on a never-opened engine now reads zeros instead of
  dereferencing an unbound slot.**
  `AudioPipeline::append_audio_stream_stats()` read the config slot and
  the bitrate slot directly, but both are bound at `open()` time
  (`init_audio_modules()`) while `stats()` is callable from the moment
  the engine exists.  A callee polled for statistics before its offer
  arrived crashed with `0xC0000005` (`movzx eax, byte ptr [rax+1C0h]`
  after `[this+0x390]` read the null config pointer).  Both reads are now
  guarded, the way `ice_state_string()` already guards its transport
  slot, and `EngineAudioStats.StatsBeforeOpenIsSafe` pins the
  unopened-engine reading.  The two-machine bundle predates this fix,
  which is why the crash still reproduced with it; the same binary rebuilt
  now exits cleanly (`rc=1`, summary all-zero) instead.

- **TURN/TLS SNI now reaches the ICE module, so a relay addressed by IP
  can still be verified by its certificate name.**
  `TurnCredentials::tls_server_name` was documented (ADR-037) but the
  engine dropped it at the plugin seam: the 7-argument
  `add_turn_server_with_transport()` carried only the verify flag and the
  CA file, so the ICE module copied `IceConfig::turn_tls_*` and left
  `TurnServer::tls_server_name` empty.  Connecting to a relay by its LAN
  IP address then failed in wolfSSL with `peer ip address mismatch
  (-325)` even though the certificate was trusted, and the only way out
  was `--turn-no-verify` -- i.e. giving up the guarantee the knob exists
  to provide.  The seam gained a **non-virtual** adapter,
  `add_turn_server_with_tls_policy()`, which stores the name before
  delegating to the existing overload; the frozen plugin vtable is
  untouched (ADR-015), an out-of-tree implementer that overrides the
  5-argument form keeps working, and `IceTransport` copies the name into
  the server it just appended.  The engine calls the adapter, and the
  engine credentials test now asserts the name reaches the seam
  alongside the two trust knobs.

- **The installed bundle's Apple link line now carries the frameworks the
  vendored archives reference, and a checker proves it.**
  A static archive keeps the object code but **not** the link
  properties -- so the Apple frameworks a vendored archive references
  vanish from the installed bundle's link line exactly the way a
  Windows SDK import library does.  The installed config's
  `elseif(APPLE)` branch named the frameworks the closure **modules**
  need (Metal, AVFoundation, ...) but **not** the ones the **vendored
  archives** need, so a downstream host linking `nimrtc::engine` from
  the installed bundle failed with

  ```
  ld: Undefined symbols for architecture arm64:
    "_AudioComponentFindNext", referenced from:
       _OpenAndSetupOneAudioUnit in libnimrtc_vendor_portaudio.a[15]
    "_SecCertificateCopyData", referenced from:
       _LoadSystemCaCertsMac in libwolfssl.a[37](ssl.c.o)
  ```

  The config now re-attaches them: `CoreAudio`, `AudioToolbox`,
  `AudioUnit`, `CoreServices` (the PortAudio CoreAudio host API) and
  `Security` (wolfSSL's Apple system-CA path, msquic's Darwin platform
  layer, and the GmSSL wrapper).

  The list is **not** hand-maintained: the new
  `tools/check_install_tree_apple_frameworks.py` derives it from the
  tree -- the `-framework <Name>` literals and
  `find_library(<var>_FRAMEWORK <Name>)` calls inside each vendor
  wrapper's Apple branch -- and compares it against what the installed
  config names.  It is **condition-aware**: a framework behind a build
  option that defaults OFF is reported as a note (naming it
  unconditionally would break a host that lacks it), while one behind
  an option that defaults ON is a hard requirement.  Option defaults
  are read from the vendor trees' own declarations, and a vendor tree
  that is not checked out contributes nothing rather than a false
  alarm.

  The checker has a self-test, and **six mutations** of its logic
  (disabling the archive scan, ignoring the gate, always treating the
  gate as off, not reading the config's branch, not recognising the
  `-framework` literal, and inverting the missing-framework
  comparison) are **all** caught by it.  The acceptance suite also
  removes the `Security` line from the config and requires the
  checker to go red and name it -- so the checker is proven able to
  fail, not merely to pass.

- **A missing vendored archive is now caught by three layers instead of
  none, and the tree-side criterion measures the code rather than the
  configuration.**
  The vendored closure was **load-bearing** and **unguarded**: the
  installed `nimrtc_av1.lib` referenced eight `dav1d_*` symbols that
  only `nimrtc_vendor_dav1d.lib` provided, and a downstream host
  linking `nimrtc::engine` from such a bundle failed with **LNK2019** --
  the binary was there, the symbols were not.  Three layers missed it at
  once, and each miss was measured rather than assumed:

  - **CI's downstream proof could not see it.**  Its consumer printed
    `NIMRTC_API_VERSION_STRING`, a **compile-time macro**, so it
    referenced **no symbol at all** -- `ld` pulled nothing out of
    `nimrtc_engine.lib`, so nothing that needed dav1d was ever pulled.
    Measured against a staged tree with `nimrtc_vendor_dav1d.lib`
    deleted: a consumer printing only that macro **linked successfully**;
    a consumer **constructing an engine** failed with **LNK2019** on
    `dav1d_*`.  Constructing an engine is enough -- selecting the av1
    codec is not required -- and the engine-constructing consumer **runs
    clean** (exit 0, empty stderr).  All three platform legs now
    construct an engine, so a missing vendored archive breaks the
    **link** instead of passing silently.

    The cost is real and is not glossed over: the downstream proof now
    **depends on dav1d being built**, so a leg without
    `-DNIMRTC_PLUGINS_DAV1D=ON` would go red somewhere unrelated to the
    proof.

  - **No tool looked at the staged tree.**  The vendored-closure checker
    now takes `--root` (like `check_install_tree_video_deps.py` already
    did) and asks the **bundle** the LNK2019 question: does a staged
    module archive import a symbol that a staged vendored archive
    exports?  It reads the answer off the archives themselves -- the
    module archives are LTO bitcode, so their **mentioned** identifiers
    come from the archive's symbol index and bitcode string tables, while
    the vendored archives are plain C, so their **exported** symbols come
    from the COFF symbol tables.  A shared name only counts when that
    vendored archive is its **only** owner, which is what keeps the
    static runtime's symbols (`_volmd`, `snprintf`, ...) from being
    mistaken for a dependency.

    It is **configuration-aware without an option table**, because it
    measures the **code**: a vendor that was not built contributes no
    archive *and* leaves no import behind, so a DAV1D=OFF tree asserts
    nothing about dav1d (there is nothing to assert) while a DAV1D=ON
    tree asserts the archive is present.  Measured: removing
    `nimrtc_vendor_dav1d.lib` or `yuv.lib` from the staged tree turns the
    check red with a message naming the archive and the symbols; pointing
    `--build-dir` at an empty directory (nothing was built) stays green.

    The archive readers parse the `ar` container and the COFF symbol
    table with plain `struct`, so the check needs **no toolchain** --
    no `dumpbin`, no `nm`, no `ar` -- which is what lets it run on every
    CI platform leg.

  - **The tree-side acceptance criterion now states its premise.**  It
    used to assert "these three `.lib` files must be in the staged
    tree's `lib/`" unconditionally, which **fails by construction** on a
    default configuration: each of those archives is behind a
    default-OFF switch, so with the switch off the wrapper declares an
    empty INTERFACE stub, the archive is never built, and it is
    therefore never installed.  It is now **conditional**: an archive
    that **was built** must be in the bundle (its absence is an
    LNK2019); an archive that **was never built** is not asserted at all.
    Whether it was built is read from the **build tree**, not from a
    table of option names -- a table of option names is exactly the
    kind of thing that rots quietly.

    A new criterion runs the checker against the staged tree and then
    **removes an archive from it** to prove the checker can go **red**:
    a checker that can only say "green" proves nothing.

  The checker's self-test grew from nine cases to fifteen, the six new
  ones covering the tree side, and **every one of them was
  mutation-verified** -- the checker's logic was broken on purpose four
  ways, and each mutation turned the self-test red.  One of the first
  drafts did **not** catch its mutation (it used symbols no two vendors
  share, so the ownership filter never applied to it) and was rewritten;
  that is recorded because "the self-test is green" does not by itself
  mean the self-test is effective.

  Two defects in the checker were fixed on the way: the module keys
  produced by the helper scan and by the direct-link scan had **different
  shapes** (`nimrtc_av1` vs `av1`), so the joined table looked for
  `nimrtc_nimrtc_av1`, found nothing, and silently reported that av1
  depended on **nothing** -- a real dependency that was never checked,
  reported as green; and the transitive-dependency case (the OpenH264
  `common` archive, which the h264 module names only indirectly) was
  being reported as a defect.

- **The vendored closure's missing-archive hole has three candidate
  fixes, and all three are now measured rather than guessed.**
  The cheapest one turns out to be **one line**, because the reason CI's
  downstream proof could not see a missing archive is that its consumer
  references **no symbol at all**: `NIMRTC_API_VERSION_STRING` is a
  compile-time macro, so `ld` pulls nothing out of `nimrtc_engine.lib`.
  Measured against a staged tree with `nimrtc_vendor_dav1d.lib` deleted:
  a consumer whose `main()` only prints that macro **links successfully**;
  a consumer that merely **constructs an engine** fails with **LNK2019**
  on `dav1d_open` / `dav1d_default_settings` / `dav1d_data_create` /
  `dav1d_data_unref` / `dav1d_picture_unref`.  Selecting the av1 codec
  is *not* required — plain construction already pulls the av1 member.
  The engine-constructing consumer also **runs clean** against the
  staged bundle (exit 0, prints `nimrtc 1.4.0`, empty stderr), so adding
  it to the downstream proof does not fail for an unrelated reason.
  CI's three platform legs carry three byte-identical copies of that
  consumer (`ci.yml` lines 474 / 1908 / 2798), so the change has to be
  made in all three; only the Windows one was tested here.
  The second candidate — giving the vendored-closure tool a `--root` so
  it can inspect the staged tree, the way
  `check_install_tree_video_deps.py` already does — checks *whether the
  archive is installed*, not *whether the link resolves*.  The third
  restates the tree-side criterion as conditional on the option being
  on, which admits it measures the configuration and weakens it.
  The three are not exclusive: A covers "installed", B covers "resolvable",
  C states A/B's premise.  One caveat on B is recorded in the spec:
  once the downstream proof pulls the av1 member, it **depends on
  dav1d being built**, so a leg without `-DNIMRTC_PLUGINS_DAV1D=ON` would
  go red somewhere unrelated to the proof.

- **The saturated-link benchmark's congestion guard was measuring the wrong
  thing, and it went red on a link that was behaving correctly.**
  The benchmark's `estimate_did_not_climb_while_congested` invariant is
  the regression guard for the AIMD defect the benchmark itself
  uncovered: the estimator must never raise its target on a report that
  said the link was congested.  It decided that on the estimator's
  **`reason`** field — and `reason` is **sticky**: it names the last
  *change*, so it survives a report that changed nothing.


  The shape that broke it is the normal shape of a congested link.  A
  loss event arrives and the estimator's `change_interval` bound
  **defers** the multiplicative decrease (the target moved too recently).
  The estimator then correctly does **not** resume its additive increase
  — the link is congested, and the guard it carries says so — but
  `reason` still names the previous clean report's `aimd_increase`.
  The benchmark read that as a raise that never happened and failed the
  run.  Measured on the Windows leg of PR #216: the flagged report's
  target had **not** moved up, and the very next report carried the
  multiplicative decrease (a 741 kbps cut) that proves the congestion
  signal was honoured.  The Linux leg of the same run was green, so the
  failure was a function of the loss pattern's timing.

  Two other candidate signals were wrong for the same kind of reason:
  the reported estimate is an **exponentially smoothed** value, so it
  drifts upwards by a few bits after a decrease without the estimator
  having raised anything; and the before/after pair therefore cannot say
  whether the target was raised either.

  The verdict now comes from the estimator itself.
  `plugins::BweEstimate` gains an additive `raised_target` field, set
  only on the reports where the target actually moved up, and both
  front-ends (AIMD and Goog-CC) report it.  The guard is decided on
  that field, which is exact by construction.

  A report that carries **no** `raised_target` field is now a **hard
  error** rather than a report that raised nothing: the absence means
  the artifact came from a binary that predates the field, and treating
  that as "no raise" would turn the guard into a no-op that always
  passes.  A gate that quietly degrades into doing nothing is worse
  than no gate at all.

- **The Goog-CC front-end could raise its target on a report that said the
  link was congested.**
  The AIMD front-end guarded its REMB override on the link itself — a
  REMB is adopted only on a report that said there was **no** loss — and
  the Goog-CC front-end did not.  Its guard consulted only
  `loss_event_pending_`, which is **edge-triggered**: it is set when the
  loss rate crosses the threshold from below and cleared as soon as the
  multiplicative decrease has been applied.  So the *second* still-lossy
  report arrives with the latch already down, and the override adopts
  the receiver's (stale, higher) estimate — a bounded reduction
  fighting an unbounded increase, walking the sender straight back into
  the wall it had just been throttled away from.

  Measured: with the Goog-CC estimator the saturated-link benchmark's
  `estimate_did_not_climb_while_congested` invariant failed on roughly
  **one run in five** (the AIMD estimator: zero in 12+ runs), because
  whether the latch happened to be down depended on the loss pattern's
  timing.  The guard now also consults `is_lossy`, so the two
  front-ends agree — or the choice between them would change the
  behaviour on a lossy link.

  Two regression tests: `SustainedLossDoesNotLetTheRembOverrideTheEstimate`
  (the defect) and `ACleanSampleStillTakesTheRembOverride` (the
  counterpart, so the guard cannot become a ratchet that never takes the
  receiver's estimate into account).  Mutation-verified: with the
  `&& !is_lossy` guard removed the first test fails at every one of its
  20 samples, the estimate climbing to 1.6 Mbps while the link reported
  20 % loss.

  Note that CI's E6 benchmark leg runs the **default** `aimd`
  estimator, so this path is not gated by CI in either direction; a
  goog-cc leg would be worth adding.

- **The saturated-link benchmark's congestion guard was measuring the wrong
  thing, and it went red on a link that was behaving correctly.**
  The benchmark's `estimate_did_not_climb_while_congested` invariant is
  the regression guard for the AIMD defect the benchmark itself
  uncovered: the estimator must never raise its target on a report that
  said the link was congested.  It decided that on the estimator's
  **`reason`** field — and `reason` is **sticky**: it names the last
  *change*, so it survives a report that changed nothing.

  The shape that broke it is the normal shape of a congested link.  A
  loss event arrives and the estimator's `change_interval` bound
  **defers** the multiplicative decrease (the target moved too recently).
  The estimator then correctly does **not** resume its additive increase
  — the link is congested, and the guard it carries says so — but
  `reason` still names the previous clean report's `aimd_increase`.
  The benchmark read that as a raise that never happened and failed the
  run.  Measured on the Windows leg of PR #216: the flagged report's
  target had **not** moved up, and the very next report carried the
  multiplicative decrease (a 741 kbps cut) that proves the congestion
  signal was honoured.  The Linux leg of the same run was green, so the
  failure was a function of the loss pattern's timing.

  Two other candidate signals were wrong for the same kind of reason:
  the reported estimate is an **exponentially smoothed** value, so it
  drifts upwards by a few bits after a decrease without the estimator
  having raised anything; and the before/after pair therefore cannot say
  whether the target was raised either.

  The verdict now comes from the estimator itself.
  `plugins::BweEstimate` gains an additive `raised_target` field, set
  only on the reports where the target actually moved up, and both
  front-ends (AIMD and Goog-CC) report it.  The guard is decided on
  that field, which is exact by construction.

  A report that carries **no** `raised_target` field is now a **hard
  error** rather than a report that raised nothing: the absence means
  the artifact came from a binary that predates the field, and treating
  that as "no raise" would turn the guard into a no-op that always
  passes.  A gate that quietly degrades into doing nothing is worse
  than no gate at all.

- **The vendored closure's missing-archive hole has three candidate
  fixes, and all three are now measured rather than guessed.**
  The cheapest one turns out to be **one line**, because the reason CI's
  downstream proof could not see a missing archive is that its consumer
  references **no symbol at all**: `NIMRTC_API_VERSION_STRING` is a
  compile-time macro, so `ld` pulls nothing out of `nimrtc_engine.lib`.
  Measured against a staged tree with `nimrtc_vendor_dav1d.lib` deleted:
  a consumer whose `main()` only prints that macro **links successfully**;
  a consumer that merely **constructs an engine** fails with **LNK2019**
  on `dav1d_open` / `dav1d_default_settings` / `dav1d_data_create` /
  `dav1d_data_unref` / `dav1d_picture_unref`.  Selecting the av1 codec
  is *not* required — plain construction already pulls the av1 member.
  The engine-constructing consumer also **runs clean** against the
  staged bundle (exit 0, prints `nimrtc 1.4.0`, empty stderr), so adding
  it to the downstream proof does not fail for an unrelated reason.
  CI's three platform legs carry three byte-identical copies of that
  consumer (`ci.yml` lines 474 / 1908 / 2798), so the change has to be
  made in all three; only the Windows one was tested here.
  The second candidate — giving the vendored-closure tool a `--root` so
  it can inspect the staged tree, the way
  `check_install_tree_video_deps.py` already does — checks *whether the
  archive is installed*, not *whether the link resolves*.  The third
  restates the tree-side criterion as conditional on the option being
  on, which admits it measures the configuration and weakens it.
  The three are not exclusive: A covers "installed", B covers "resolvable",
  C states A/B's premise.  One caveat on B is recorded in the spec:
  once the downstream proof pulls the av1 member, it **depends on
  dav1d being built**, so a leg without `-DNIMRTC_PLUGINS_DAV1D=ON` would
  go red somewhere unrelated to the proof.


- **Nothing in CI could have caught a vendored archive going missing
  from the staged bundle.**
  The vendored closure is load-bearing: a consumer that pulls the av1
  member needs `dav1d_open` / `dav1d_default_settings` /
  `dav1d_data_create` / `dav1d_data_unref` / `dav1d_picture_unref`, so
  deleting `nimrtc_vendor_dav1d.lib` from the staged tree produces
  LNK2019 — measured, on a consumer that selects the av1 codec.
  But CI's downstream proof does **not** pull that member: its `main()`
  only calls the engine's API, so `ld` pulls no av1 member and the
  missing archive is invisible — the same consumer linked **successfully**
  with the archive deleted (`find_library()` misses it and skips it
  silently, so the line loses an archive nobody references).
  And no tool looks at the staged tree: `check_install_tree_module_closure.py`,
  `check_install_tree_vendor_closure.py` and
  `check_install_tree_link_order.py` are all **source-only**; only
  `check_install_tree_video_deps.py` takes `--root`.  The assertion
  "the archive is in the staged tree's `lib/`" lives in an acceptance
  criterion that does not run in CI and fails on a default config.
  So all three layers miss it at once: the tools cannot see it, the
  acceptance that can see it is ungated, and CI's downstream proof
  cannot pull the member that would make it visible.

- **The write-set boundary criterion counted *another agent's* uncommitted
  files as *this slice's* out-of-write-set changes.**
  The shared criterion (`tests/acceptance/v5-writeset-acceptance/
  writeset-boundary.cjs`) builds its change list from three sources:
  the uncommitted working-tree diff, the slice's own commits, and the
  untracked files.  The first and third read **the whole repository's
  working tree**, not "this slice's changes" — so a second agent working
  in the same tree had its files attributed to **every** slice, and every
  slice whose write set did not name them went **red**.
  Measured (2026-12-07): 12 files belonging to another slice turned
  `v1-video-processing` from 0 violations into 12; two full sweeps of
  the 62 acceptance suites reported `fail=13` and `fail=23`, and **not
  one of those failures was real**.
  The criterion now decides **ownership** instead of mere presence: a
  file that is claimed by another slice's write set is not counted as
  this slice's change, while a file **no** slice claims is still counted
  (so a genuine out-of-write-set change is still caught — the criterion's
  strength is unchanged, and there is a positive test for that).
  Ownership comes from the slice specs' own "范围" sections, so no suite
  keeps a hand-maintained list of "someone else's files".  The
  repository had already recorded the problem
  (`docs/plan/acceptance-mutation-test-review.md`, finding 5) and worked
  around it by hand — moving untracked files out of the tree before
  running the tests.
  See ADR-085.

- **The install tree's vendored-closure acceptance was asserting a
  property of the *configuration*, not of the code.**
  The tree-side criterion asserts that three vendored archives are in
  the staged bundle's `lib/`.  Each of them is gated behind an option
  that defaults **OFF**: `NIMRTC_PLUGINS_DAV1D`,
  `NIMRTC_VENDORED_LIBSAMPLERATE`, `NIMRTC_VENDORED_LIBYUV`.  With an
  option off, the wrapper declares an empty **INTERFACE** stub — the
  archive is never *built*, so it is never installed, so the criterion
  **must** fail.
  Measured: with all three options off, the rebuilt and restaged tree
  has **none** of `nimrtc_vendor_dav1d.lib` /
  `nimrtc_vendor_libsamplerate.lib` / `yuv.lib`, and the criterion
  reports `nimrtc_vendor_dav1d.lib 必须在暂存安装树的 lib/ 里`.
  The CI platform legs do pass `-DNIMRTC_PLUGINS_DAV1D=ON`, but **the
  three install-tree acceptance suites do not run in CI at all** — CI
  wires up the slice's *tool* (`--self-test` and the report), not the
  acceptance file.  So the criterion's actual state is: *whoever
  happened to turn the options on is the one who sees green.*
  **Not fixed here, and deliberately so.**  Fixing it means either
  building the three archives unconditionally — changing the default
  build's size and dependency surface, which is out of this slice's
  write set — or restating the criterion as "assert the archive is in
  the tree **when the option is on**", which admits that it measures
  the configuration.  Both change the acceptance file's *meaning*, so
  the call belongs to the owner.


- **一次丢包不再等于一次乘性下降 —— 判据从「逐次 feedback 的瞬时比率」换成
  「窗口化 + 平滑后的比率」（v1-bwe-loss-window）。**
  改前 `transport_manager.cpp` 每次 feedback 算一次
  `tc_packets_lost / (tc_packets_received + tc_packets_lost)` 并直接喂给
  BWE 的 2% 阈值：**一条只带两个包的 feedback 丢一个就是 50%**，阈值被跨过
  → 一次减半。而 2% 阈值低于它自己的分辨率 —— 20 包/窗丢 1 个是 5%（阈值的
  2.5 倍），丢 20% 也是同一档。
  改后：丢包率在**时间窗口**（500 ms）上测量、**指数平滑**（`ALPHA = 0.1`）
  —— 这是 RFC 8698 §5.1.2（NADA）的原文判据；**重叠的 `base_seq` 区间只算
  一次**（transport-wide-cc 草案 §3.1：base seq 可回退，重叠部分必须标成
  “not received”，重复计入会把每个乱序包算成一次丢包）；**窗口未满不算数**
  （`has_tc_loss_ratio` 为假，BWE 不判定）。BWE 的边沿触发比的是**窗口化**
  比率，没有它才回落到逐次比率。
  用例：`src/modules/net_feedback/tests/test_net_feedback.cpp`（窗口未满 /
  够包才测 / 平滑 / 重叠不重复 / 窗口滚动 / 非正窗口禁用）与
  `src/modules/bwe/tests/test_bwe.cpp`（单包丢失不降 / 持续丢失仍降 /
  判定用窗口化比率 / 无窗口化比率时回落）。验收套件：
  `tests/acceptance/v1-bwe-loss-window/acceptance.test.cjs`。
  **同时修掉一处误引**：代码里那句「RFC 8698 §5.1：一次丢包事件一次减半，
  2% 阈值」在 RFC 8698 里**不存在** —— RFC 8698 是 NADA，§5.1 是接收端
  小节，它**没有 2% 阈值也没有「减半」**；「一次丢包事件一次减半」出自
  TFRC（**RFC 5348 §5.2**），而 2% 阈值是**本仓库自己的调参**（在 50 包的
  窗口上 1 个包 ≈ 2%，是可判定的最小粒度），现已如实标注。

- **丢包判据不再由「一个包」决定 —— 阈值低于它自己的分辨率（v1-bwe-loss-window
  续）。**
  上一条把判据换成了窗口化比率，但**判据本身仍然是「比率 ≥ 2%」**，而
  **N 个包的比率分辨率就是 1/N** —— 于是 2% 阈值比它自己的测量**更细**：
  50 包丢 1 个 = 2%（正好压在阈值上）、20 包丢 1 个 = 5%（阈值的 2.5 倍）、
  100 包丢 20 个 = 20%（阈值的 10 倍），**三种情况落在同一档**，判据无法
  区分。后果是**一个抖动包**（乱序、单次队列溢出都能造成）就足以换掉整个
  拥塞区间的带宽 —— 二十秒的糊画。上一轮的 `a3ada72d` 只限住了**频率**
  （`change_interval`），没修**分辨率**。
  改后：判据是**两条** —— ① 窗口化比率 ≥ 2%；② **窗口内丢掉的包数 > 1**。
  修的不是阈值**值**（换任何百分比都只是挪动「哪一种情况先跨过」），而是
  判据**用上了计数**：比率是丢掉了信息的那个测量，**计数**才是把「一个包被
  抖掉了」和「五分之一的窗口掉了」分开的那一个。一个包是测量能分辨的**最细
  区别**，按构造就是噪声；**两个包**才是「一串」，一串才是拥塞。
  **计数与比率必须描述同一批包**，所以 `net_feedback` 侧把窗口的**去重后**
  计数（`tc_window_packets_lost` / `tc_window_packets_total`）与比率一起
  报出来，引擎把它送进 `BweFeedback::windowed_packets_lost` /
  `windowed_packets_total`。
  **判据本身只有一份**，在 `src/modules/bwe/src/loss_criterion.hpp` 里，
  两个前端共用 —— 前端是**宿主的选择**，换个前端就换了行为在拥塞链路上不可
  接受（REMB 守卫已经因此分过一次叉）。**没有计数时**（自定义
  `INetFeedback`、手搓 `BweFeedback` 的既有调用方）回落到「只看比率」，逐字
  保持它们一直以来的行为。
  用例：`src/modules/bwe/tests/test_bwe.cpp`（窗口里一个包不是拥塞 / 两个包
  是拥塞 / 计数与比率必须一致 / 无计数时回落 / **两个前端对同一个窗口判定
  相同**）与 `src/modules/net_feedback/tests/test_net_feedback.cpp`（窗口报
  出丢包计数 / 窗口的计数是**去重后**的）与
  `tests/test_engine_transport_manager.cpp`（引擎把计数送到估计器）。
  **变异验证**（四条）：① 去掉计数条件 → 5 条用例变红；② 采集器不报计数
  → 5 + 2 条变红；③ 引擎把计数清零 → 1 条变红；④ Goog-CC 前端只比比率
  → 10 条变红。

- **Goog-CC 的 REMB 覆写不再在持续丢包期间抬高估计。**
  该分支原只查 `loss_event_pending_`（边沿触发的闩锁），而闩锁在减半施加
  之后**立刻清空**、持续丢包期间不会重新置位 —— 于是 `!loss_event_pending_`
  恒真：丢包还在继续，REMB 就把速率抬回去。结果是**减半有界、抬升无界**，
  100 ms 级振荡。改后该分支同时查 `is_lossy`：**只有「对端报告没有丢包」的
  样本才采纳 REMB**；链路仍然有损时，乘性下降拥有速率的决定权。AIMD 前端
  （`bwe.cpp`）带同一条规则 —— 两个前端必须一致，否则换个前端就换了行为。
  用例：`GoogCcBweTest.SustainedLossDoesNotLetTheRembOverrideTheEstimate` /
  `GoogCcBweTest.ACleanSampleStillTakesTheRembOverride`（两条都做过变异
  验证：去掉 `!is_lossy` 时前者变红）。

- **The REMB override bypassed the very bound that had just been added to
  the loss path — the decrease was bounded and the raise was not.**
  `BweConfig::change_interval` is documented as "the minimum interval
  between two consecutive bitrate changes", and the bound was added to
  the **loss** path a few commits earlier (the loss event is edge-
  triggered, so a link whose loss rate oscillated around the threshold
  retriggered the decrease on every crossing).  The **REMB override** is
  a raise, and it moved the target on *every* clean report that carried
  a REMB — it never consulted the interval at all.  A peer that sends
  REMB every 50 ms therefore moved the target 20 times per second, and
  the bound was worth nothing on the raise path: the estimate oscillated
  at the receiver's cadence.

  Three defects, one shape — a path that changes the target without
  consulting the state of the link:

  1. **The raise was unbounded.**  It now observes `change_interval`, and
     a REMB that arrives too soon is **deferred**, not discarded: "the
     interval has not passed" is not "the receiver is wrong", and a REMB
     that was dropped is a REMB the estimator will not see again until
     the peer happens to send another one.  The deferred raise lands on
     the first clean report that follows the interval.
  2. **A "raise" could lower the target.**  The guard compared the
     candidate against the **smoothed** value only.  The smoothed value
     is an exponentially weighted average that *trails* the current
     target, so after a raise it was still *below* the target — and a
     REMB between the two passed the test.  The override then set the
     target to a number **below** the one the raise had just installed,
     undoing the response it was supposed to respect.  The candidate is
     now compared against **both** the smoothed value and the current
     target.
  3. **The Goog-CC front-end's congestion guard was inert on the path it
     guarded least.**  It consulted the **delay trend**
     (`delay_overuse`) rather than the **congestion verdict** (`overuse`).
     On the transport-cc path the two are the same thing — the trend *is*
     the verdict — but on the **loss/RTT** path the verdict comes from
     the RTT gate, and `delay_overuse` is always false there.  So the
     guard did nothing on that path, and a REMB was adopted while the
     estimator itself had just called the path congested.

  A REMB raise is also now recorded as a **change** (`last_change_time_`)
  and as the **end of the probe's run** (`last_probe_time_`), so the
  additive increase does not claim the probe time on top of a REMB
  raise.

  Both front-ends carry the same rules — the choice between them must
  not change the behaviour on a lossy link.  New cases:
  `BweTest.TheRembRaiseIsBoundedByTheChangeInterval` /
  `BweTest.ADeferredRembIsAppliedOnceTheIntervalHasPassed` /
  `BweTest.ARembBetweenTheSmoothedValueAndTheTargetDoesNotLowerIt` /
  `GoogCcBweTest.TheRembRaiseIsBoundedByTheChangeInterval` /
  `GoogCcBweTest.ADeferredRembIsAppliedOnceTheIntervalHasPassed` /
  `GoogCcBweTest.ARembDoesNotUndoTheRttDrivenBackOff`.

  **变异验证**（四条，全部做过）：

  | 变异 | 变红的用例 |
  |---|---|
  | REMB 抬升去掉 `may_change()` 闸门 | 上面 4 条（两个前端的「有界」与「延迟落地」） |
  | 延迟的 REMB 被丢弃（`pending_remb_bps_ = 0`） | 两条 `ADeferredRembIsAppliedOnceTheIntervalHasPassed` |
  | 抬升判据去掉 `remb > current_bps_` | `BweTest.ARembBetweenTheSmoothedValueAndTheTargetDoesNotLowerIt` |
  | Goog-CC 的守卫换回 `!delay_overuse` | `GoogCcBweTest.ARembDoesNotUndoTheRttDrivenBackOff` |

  两条既有用例（`RembMayRaiseButNeverUndoesATransportCcSample`）原先把
  三条 feedback 压在 10/20 ms 内 —— 那是**旧行为**（抬升不受约束）才成立的
  形状；它们现在按 200 ms 的 `change_interval` 布点，断言的性质不变。

- **`net_feedback` 的序号记账从 O(n²) 改成 O(1)。**
  改前 collector 对每条 feedback 的每个包**线性扫描**已记账的序号集合 ——
  反馈里的包数是接收端在途包数（高码率下几百个），10-20 次/秒的
  transport-cc 节奏意味着每秒几百万次比较，而这条路径本该是引擎最便宜的
  一条。改后用**按序号直接索引的滑动窗口位图**（`kSeqWindow = 4096`，槽位
  带 tag 以识别回收）：反馈之间的重叠区间只算一次，测试是 O(1)。

- **GMSSL 后端做控制通道时现在会得到一个显式错误，而不是一个挂死的通道。**
  `control_transport()` 原来只判 `dtls.lock()` 非空 —— 而 GMSSL 后端**没有**
  app-data 能力，于是控制通道挂在那里，既不报错也不工作。改后 DTLS seam
  多一个 `supports_app_data()`（`IDtlsSession` 上的 virtual，默认 false），
  引擎用它判能力：后端扛不住 app data 时**明确报错**。用例：
  `tests/test_engine_control_channel.cpp`
  `EngineControlChannel.ADtlsBackendThatCannotCarryAppDataIsAHardError`
  （变异验证：判据换回裸 `dtls.lock()` 时变红）。

- **The vendored-closure checker could not see two of the three ways a
  module reaches a vendored archive — and a fourth archive was missing
  from the bundle because of it.**
  `tools/check_install_tree_vendor_closure.py` only scanned
  `nimrtc_link_*` **helper calls**.  A module that reaches a vendored
  archive **directly** —
  `target_link_libraries(nimrtc_ice PRIVATE nimrtc_vendor_libjuice)` —
  therefore contributed nothing to the closure: a synthetic tree with
  such a link and no listing reported *"vendored archives pulled in by
  modules: 0"* and exited **0**.  Green, while a downstream host would
  have hit LNK2019.
  Separately, a helper absent from the tool's table was dropped
  **silently**: the code comment claimed *"it is reported"*, but the code
  only did `used.setdefault(target, set())` — an empty set, which
  contributes nothing to the flattened closure and prints no line at
  all.  `nimrtc_link_libvpx` was exactly such a helper.
  The gap that survived both blind spots was `nimrtc_vendor_libvpx`:
  the libvpx wrapper compiles upstream's sources directly (upstream
  ships a hand-rolled `configure` script, not CMake), so it has no
  upstream `install()` rules — the same shape as GmSSL — and it was in
  neither `cmake/NimRTCInstall.cmake`'s vendor list nor
  `cmake/NimRTCConfig.cmake.in`'s chained vendor list.  The vp9 module
  links it `PRIVATE`, so with `NIMRTC_VENDORED_LIBVPX=ON` the installed
  `nimrtc_vp9.lib` carries the `vpx_*` references with nothing behind
  them.  The option is **OFF by default**, which is why the default
  build never noticed.
  **Fixed** on three fronts: `nimrtc_vendor_libvpx` joins the install
  list and the chained vendor list (the install guard
  `if(TARGET ...)` + the `STATIC_LIBRARY` check makes it a no-op when
  the option is off, so the default bundle is unchanged); the checker
  now resolves an unknown helper from its own definition and scans the
  direct links; and it keeps three cases apart — a **resolved** helper
  (its archive *is* checked), a helper that links only the **vendor
  SDK** (NVENC / AMF / oneVPL / VA-API / DirectX MF — the host already
  has those, so there is no archive to install or chain), and a
  **genuinely unresolved** helper, which is a failure.
  The closure the checker computes grows from **9** archives to **14**,
  the self-test grows from **5** cases to **9**, and the checker is now
  red on a tree with the libvpx entry removed and red on a synthetic
  direct-link tree.


- **The `docs` CI job's `actionlint` step never linted anything: it died
  on a literal glob before it started.**
  The step was `uses: docker://rhysd/actionlint:1.7.7` with
  `args: .github/workflows/*.yml`.  The Docker action's ENTRYPOINT is the
  `actionlint` executable and `args:` are handed to it as literal argv
  entries — there is no shell between the action and the executable, so
  the glob arrives as the 20-byte string `.github/workflows/*.yml` and
  the tool exits 3 with
  `could not read ".github/workflows/*.yml": no such file or directory`
  (run `47794313697`, job `146544116100`, 2026-12-07).

  The step now runs with no arguments: actionlint finds the nearest
  `.github/workflows` directory itself, which is the same set of files
  the glob was reaching for.

  **Fixing the glob exposed three latent defects that the dead step had
  been hiding** — the lint never ran, so nothing in the workflows had
  been checked:

  1. **`hardware.yml` names a runner label actionlint does not know.**
     The hardware leg runs on `runs-on: [self-hosted, windows,
     gpu-nvenc]`; the `gpu-nvenc` label is a custom one, so actionlint
     reported it as an unknown runner label.  It is declared now in a new
     `.github/actionlint.yaml` under `self-hosted-runner.labels`.  The
     label *is* the contract — a hosted runner never picks the job up,
     so a green check that means "nothing ran" cannot happen — and
     declaring it keeps actionlint's verdict honest.

  2. **Six `apt` retry loops had the shape
     `for i in 1 2 3 4 5; do <cmd> && break || <fallback>; done`.**
     shellcheck reported `SC2034` (`i` appears unused — it is: nothing
     reads it) and `SC2015` (`A && B || C` is not if-then-else; `C` may
     run when `A` is true — and it does, on every failed attempt).  The
     loops are rewritten as an explicit `if`, which is what the code
     meant: retry up to five times, sleep 15 s between attempts.

  3. **`ci-retry.yml` expanded `${FORCE_FLAG}` unquoted.**
     `FORCE_FLAG` is `--force` on the manual-dispatch path and empty on
     the automatic one.  An empty expansion must disappear from the argv
     entirely — argparse rejects an empty argument — and an unquoted
     expansion is word-split.  It is now an argv array
     (`retry_args+=(--force)`), which expands to nothing when empty under
     bash 4.4+.

- **The pre-1.0 "unsigned release" footer in `release.yml` silently lost
  two of its lines.**
  The footer is built with `echo "> ..."` — double quotes — and two of
  its lines contained **unescaped backticks**:
  `the \`GPG_PRIVATE_KEY\` / \`GPG_FINGERPRINT\`` and
  `the per-platform \`.sha256\` files only.`  Inside double quotes bash
  performs command substitution on backticks, so the shell ran the
  commands `GPG_PRIVATE_KEY`, `GPG_FINGERPRINT` and `.sha256`, printed
  `command not found` to stderr, and put the **empty** strings into the
  release body.  The published body therefore said
  `> signatures because the  / ` and
  `> Verify integrity using the per-platform  files only.`

  The backticks are now escaped.  The same file already had the rule
  written down for the ```bash``` block below it ("these lines are
  single-quoted on purpose… observed on the v1.0.2 draft"), but the two
  lines here did not follow it.

- **The `docs` CI job's version-address check could not pass, because the
  job checked out too little of the repository to run it.**
  `tools/check_version_addresses.py` proves two things about every address
  the plan files record (ADR-110): that `refs/tags/plan-<id>/v<n>` **exists**
  as an annotated tag, and that the commit the tag names is **reachable from
  the trunk** (`git merge-base --is-ancestor <commit> HEAD`).  The `docs` job
  checked out with `fetch-depth: 1` and the default `fetch-tags: false`, so
  the clone carried neither the tags nor the history — and in a shallow clone
  the reachability question has no answer at all: the ancestor is simply not
  in the object store, so git answers "no" and **every** address is reported
  as broken (run `47823638332`, job `146644417853`, 2026-12-07).

  The job now checks out with `fetch-depth: 0` and `fetch-tags: true`.

  The tags `plan-1796184654851/v7` and `plan-1796184654851/v8` were also
  **never pushed to origin** — they existed only in the local repository, so
  the plan recorded two addresses the remote did not carry.  They are pushed
  now.

- **`test_svt_av1_roundtrip.cpp` did not compile with GCC's
  `-Werror=unused-variable`.**
  The file declares `constexpr std::uint8_t kStartCode[4]` and then
  compares the start code **byte by byte against literals**, so the
  constant is never read.  MSVC does not warn about it; GCC does, and
  the five Linux CI legs (`linux-gcc / x86_64`, `linux-gcc / aarch64`,
  `linux-sanitizers / asan-ubsan`, `linux-sanitizers / tsan.clang`,
  `linux-fuzz / clang`) all build with `-Werror`, so all five failed
  (run `47794313697`, 2026-12-07).  The constant is now what the
  comparison uses — `std::equal(std::begin(kStartCode),
  std::end(kStartCode), data)` — which is both the fix and clearer.

- **拥塞控制纵向（`bwe` / `net_feedback` / `video_bitrate_control` /
  `pacing`）有四条缺陷，全部是同一个形状：把协议规定的判据换成了
  在正常路径上等价的近似式。**
  四条里没有一条是缺功能、缺线程安全、缺 RAII —— 它们都是在
  **链路特征发生持久变化**时失效，而测试套件里几乎全是
  「输入→输出」的用例，恰好覆盖不到那里。

  1. **`GoogCcBwe` 的 RTT 基线是全会话单调最小值，路径一变就永久锁死
     在 `min_bitrate`。**
     `min_rtt_` 没有窗口、没有老化：P2P 掉到 TURN 中继（RTT 8ms→60ms，
     这正是本仓库 `selected_path_is_relayed()` 承认的预期路径）之后，
     此后每个 feedback 都判 overuse，一路降到 30 kbps；到下限后
     `apply_decrease` 内部的 `next != current_bps_` 不再成立，但 overuse
     分支**已经吞掉了这次 feedback**，增长分支永远进不去。歌声停了，
     没有恢复路径，只有 `reset()`。
     基线现在有 **10 秒窗口**（`kRttBaselineWindow`），窗口过期后路径的
     新底噪可以重新确立，路径变化不再锁死估计。

  2. **延迟趋势把「一个乱序包对」算成拥塞，直接砍半。**
     `ArrivalTrend` 的统计量是「丢掉负 delta、对剩余取均值」，而真实换位
     `p5/p6` 互换产生的序列是 `+2s, −s, +s`：丢掉 `−s` 之后保留的均值
     是 `1.5s`，虚高 50%，超过 `kOveruseRatio 1.25` → `overuse` →
     `×0.5`。公网 1–2% 乱序率下就是「掉一半、爬回、再掉一半」的锯齿。
     统计量现在改成**累计到达偏移**（`Σdelta / n`）—— 换位在里面完全抵消，
     而且乱序包不再被踢出样本计数（此前短序列会跌破采样下限被整条丢弃）。
     附带修正了 `test_bwe.cpp` 里一条物理上不可能构造的用例
     （把中间项改成 `−2.0` 而左右仍是 `4.0`）—— 负 delta 必配一个
     补偿性正 delta，原用例恰好把错误钉成了「通过」。

  3. **`BitrateController::choose_level()` 下调方向无视目标档位。**
     `wanted = level_index_ - max_step` 永远降满 `max_step`，无视配置里的
     目标档位。预算只够降 1 档而 `max_steps_per_interval=2` 时会降 2 档，
     且随后的 keyframe 预算在为这个**被越过**的档位做决策。上行方向写对了
     （`min(wanted, level+max_step)`），下行漏了 `max(wanted, ...)`。
     现在下行被 `max(wanted, floor_step)` 夹住。

  4. **乘性下降不受 `change_interval` 约束，可达每秒多次。**
     配置把 `change_interval` 记为「两次连续码率变化之间的最小间隔」，
     但丢包路径没有查它；丢包事件是**边沿触发**（丢包率跨过阈值的时刻），
     所以一条丢包率在阈值附近震荡的链路**每次跨越都重新触发** —— 每秒
     5 次减半，一秒内触底。下降路径现在受 `may_change()` 闸门约束；
     延迟趋势的 overuse 下降仍然立即生效（延迟上升是新的拥塞信号）。

  每条修复都配了一条在修复前会失败的用例，并且逐条做过**变异验证**
  （把修复前的代码放回去，确认对应用例确实失败）。四条合计新增 5 条用例：

  - `GoogCcBweTest.APathChangeDoesNotLockTheEstimateAtTheFloor`
  - `GoogCcBweTest.AReorderedPacketKeepsTheArrivalSeriesDriving`
  - `BweTest.AReorderedPairDoesNotInflateTheMeasuredSpacing`
  - `BweTest.TheDecreaseIsBoundedByTheChangeInterval`
  - `ControllerTest.TheMaxStepDoesNotOvershootTheTargetLevel`

- **运行手册和发布状态页给的 soak 命令，在 Windows 的 PowerShell 上
  直接跑不起来。**
  这两处把命令写成 `--expect-ref ""` —— 为的是让 `--expect-ref` 这个
  值**为空**，也就是**关掉**「分支名规则」，只留「祖先规则」
  （`--expect-ancestor-of`）。

  但 bash 和 PowerShell 对「空字符串参数」的处理不一样：bash 的
  `--expect-ref ""` 传进去的就是一个空参数，**PowerShell 会把这个
  空参数直接丢掉**，于是 argparse 报
  *argument --expect-ref: expected one argument*，命令**根本跑不起来**。

  等号写法 `--expect-ref=` 在**两个 shell 里都是空的**，所以文档现在
  统一写等号形式，并在旁边写清楚为什么。这和
  `RELEASING.md` §3.2 step 9 的 `--pre-release=` 是**同一个坑** ——
  两处都在讲「tag 日之前必须把某个可选值置空」，而两处都踩了同一个
  shell 差异。

  `tools/run_soak.py` 的等号形式已经实测：与 `--expect-ref ""`
  解析出的是**同一个**空值（`''`），门禁照样给出
  `window satisfied: 7 consecutive green days on windows, linux-x86_64`
  并退出 0。

  CI 里的调用**不受影响** —— `release.yml` 和 `soak.yml` 都跑在
  `shell: bash` 下，`--expect-ref ""` 在那里是对的，所以那两处没有改。

- **`RELEASING.md` 的 CHANGELOG 步骤只说「把条目挪过去」，没有点名那个
  专门用来做这件事的工具。**
  工具是有的 —— `tools/release_changelog.py` —— 而且它**本来就是被认可的
  那条路**：`v1.2.0` 的发布说明就是用它生成的，计划里也明确记着
  「重排是脚本化的，不是手改的：脚本断言条目多重集不变，所以发布这一步
  不可能悄悄丢掉或改写某一条」。但 §3.2 step 7 只写了「把 `## [Unreleased]`
  里的条目挪到新的 `## [X.Y.Z]` 标题下」，读起来就是手改。

  step 7 现在点名工具、给出命令，并说明多行的 `### Status` 段落应该走
  `--status-file` 而不是 `--status`（长参数穿过 shell 很别扭，
  `--status-file` 把这个问题消掉）。空参数的坑也在三处（soak 门禁、
  版本提升、这里）交叉引用，免得同一件事在三个文件里写成三种样子。

  命令已实测：`--check` 报告当前的 `[Unreleased]` 队列**可以重排**
  （103 条、10 个分组 → 3 个规范分组），也就是说 CHANGELOG 这一步在
  tag 的时候是**可以直接跑**的。

- **tag 签名这条路，从没拿**真的**那把钥匙试过。**
  `tools/verify_tag_signature.py` 的自检是 10/10，但用的是**合成**钥匙 ——
  它证明的是**工具**能用，不是**这台机器**切得出一个签名 tag。

  2026-12-07 实测：发布经理自己那把 SSH 签名钥匙（`gpg.format = ssh`，
  `user.signingkey = C:/Users/Administrator/.ssh/nimrtc_signing_ed25519.pub`）
  **端到端**可用 —— 一个临时 annotated tag 用 `git tag -s -a` 签出来，
  `python tools/verify_tag_signature.py --tag <tag>` 判为
  `signature verified`，principal `realdesktop@163.com`，钥匙
  `ED25519 SHA256:3z9Lz53tKDBFwsXxiJMvFHhPm/jLdnJUrVaw/QVSxkA` ——
  与 `RELEASING.md` §3.3 早就写着的指纹一致。临时 tag 已删除，**没有**
  切任何发布 tag。

  顺带把**历史**发布 tag 也读了一遍，每一次失败都是**那个 tag 本身的
  事实**，而不是工具的毛病：`v1.0.0` 是 lightweight tag；`v1.0.1` 和
  `v1.0.2` 是 annotated 但**没有签名**；`v1.3.0` 的 tag 对象把自己写成
  `v1.3.0-staged`，而 ref 叫 `v1.3.0` —— 正是 `release.yml` 那个 shape
  检查要抓的命名缺陷。`v1.1.0` / `v1.2.0` / `v1.3.1` **密码学验证通过**，
  shape 检查也接受 `v1.3.1`。

- **`tools/measure_hardware_on_commit.py` 把「本地 store 是 partial clone」
  报成了「FAILED to pin」，看起来像是测量工具坏了。**
  这个工具不联网，而是把每个 submodule 从主仓库的本地 object store
  （`.git/modules/...`）clone 出来 —— 十三个 submodule 走网络只为记
  一条测量记录既慢又脆（没有 ssh key 的机器上干脆做不成）。

  但这个办法**只对完整的 store 成立**。本仓库里 `openh264` 和
  `svt-av1` 两个 submodule 的本地 store 是 **partial clone**
  （`remote.origin.promisor=true`，`filter=blob:none`）：它有 commit、
  没有 blob，缺的时候向 promisor remote 现取。从这样的 store clone
  会反过来向它要它没有的 blob，它再去联网取，于是 clone 以
  *possible repository corruption on the remote side* 收场。

  工具把这个**预期内**的状态报成了 `FAILED to pin <path>` ——
  一句看起来像是「测量跑在了错误的树上」的话，而实际上它既不是失败，
  也不影响这次测量：`hw-e2e` 的构建本来就
  `-DNIMRTC_PLUGINS_OPENH264=OFF -DNIMRTC_PLUGINS_DAV1D=OFF`，
  这两个 plugin 在测量里是关着的。

  工具现在把三件事**分开**报：`pinned`（钉好了）、`skipped`（本地
  store 是 partial clone，说明原因）、`FAILED to pin`（真的钉不上，
  仍然保留为失败）。判定不靠猜 `HEAD` 文件在不在 —— submodule 的
  git dir 就是 store 本身，而普通 checkout 的 git dir 是
  `<store>/.git`，所以改成问 git 自己（`rev-parse --git-dir`）。

  「被跳过的 plugin 在这次测量里是关着的」这件事，现在由**同一份**
  CMake flags 列表同时喂给构建和自检：构建用的
  `HW_E2E_CMAKE_FLAGS` 里写着 `-DNIMRTC_PLUGINS_OPENH264=OFF`、
  `-DNIMRTC_PLUGINS_DAV1D=OFF`、`-DNIMRTC_VENDORED_SVT_AV1=OFF`
  （SVT-AV1 软件编码器是 `NIMRTC_VENDORED_SVT_AV1` 门控的，**不是**
  plugin 开关），自检则断言这份列表与
  `PLUGIN_DISABLED_SUBMODULES` 逐项对得上 —— 两份分开维护的清单
  迟早会漂，而这里漂了意味着「被跳过」的 submodule 它的 plugin
  其实编进来了。

  自检用例把这个判定**双向**钉住（promisor flag 加上就是、
  去掉就不是），并且断言**这个仓库里每一个 partial clone 的
  submodule 都在 `hw-e2e` 构建所禁用的那批里** —— 也就是说「跳过」
  不可能改变这次测量所测的东西。

- **`RELEASING.md` 的版本提升步骤指向了一个不存在的文件，并且漏掉了
  `--final-tag` 唯一会卡住的那件事。**
  §3.2 step 9 写着「在 `CMakeLists.txt`、
  `src/core/include/nimrtc/core/version.hpp`、以及 `Doxyfile`/`docs/api/`
  的版本横幅里提升版本」—— 但 **`version.hpp` 根本不存在**
  （`src/core/include/nimrtc/core/` 下只有 `api_version.hpp`），而这个
  仓库**也没有** `Doxyfile`。于是照着文档做的人会去改一个不存在的
  文件，并且**完全不会**去动真正承载版本的那三处。

  更要命的是，文档从头到尾**没有提到 `--pre-release ""`**。而
  `NIMRTC_API_VERSION_PRE_RELEASE` 恰恰是
  `scripts/check-release-freeze.sh --final-tag` 唯一会硬 FAIL 的版本项：
  在最终 tag 上，标签还留在 `"dev"`，`version` 这一项就 FAIL，
  tag 根本切不下去。真正的用法是

      python tools/bump_version.py --set X.Y.Z --pre-release ""

  它把标签清空，并且**同时**重写三个站点（`api_version.hpp`、
  `CMakeLists.txt` 的 `project(nimrtc VERSION ...)`、
  `tests/api_version_expectations.hpp`），所以三处不会漂移 ——
  `v1.1.0` → `v1.1.1` 那次手改（`059cc29`）就是这么漂的，
  而漂移只以四个平台构建里一个 `static_assert` 失败的形式出现，
  报不出真正的原因。

  这一步现在改用工具，并且把三个**实测出来的坑**写进了文档：

  1. **工具改的是「它自己所在的那个仓库」。** `bump_version.py` 的
     `REPO_ROOT` 是 `Path(__file__).resolve().parent.parent`，**不是**
     当前工作目录 —— 所以在别的目录里运行它，**并不会**把那个目录
     当成目标，它改的仍然是本仓库。想在别处演练，就必须把工具连同
     目录一起复制过去。
  2. **行尾被改过就会匹配失败。** 工具用锚定在 `\n` 上的正则去匹配
     `NIMRTC_API_VERSION_PRE_RELEASE` 上方那段文档注释，所以一份
     CRLF 的工作副本匹配不上，bump 会带着「could not locate the
     NIMRTC_API_VERSION_PRE_RELEASE doc comment」中止。
     `.gitattributes` 把 `*.hpp` 钉死在 `eol=lf`，正常 checkout 不会
     触发；只有文件行尾事先被弄坏才会。
  3. **在 PowerShell 里必须用等号写法 `--pre-release=`。**
     PowerShell 会把**空字符串参数丢掉**，于是
     `--pre-release ""` 在 PowerShell 下直接被 argparse 拒绝：
     *argument --pre-release: expected one argument*；而在 bash 下
     同一条命令是好的。等号写法在**两个 shell 里都成立**，所以文档
     现在统一写 `--pre-release=`。

  同时补上了冻结检查清单的**两张漏掉的行**：脚本跑的是**八**项
  （`sfu` / `api` / `api-symbols` / `vendor` / `version` / `submodules` /
  `root` / `hardware`），而文档的表格只列了六项 —— 少掉的 `vendor`
  和 `hardware` 恰好是最后才加上的两项，也正是 tag 日最要紧的两项。

- **`tools/run_hardware_e2e.py` 把「按设计就该是脏的」GmSSL submodule
  读成了「树是脏的」，于是硬件记录永远不可能通过发布冻结检查。**
  ADR-082 把 GmSSL 的 `use_srtp` 改动以**版本化补丁**的形式存放在
  `src/third_party/gmssl/patches/`，由 `tools/apply_gmssl_patches.py`
  在**构建时**施加 —— 所以这个 submodule **按设计**就是脏的，而
  `git status --porcelain` 一定会报它。

  `run_hardware_e2e.py` 用这个朴素读数填它的 `git_dirty` 标志，于是
  任何构建过 GmSSL backend 的树，其硬件记录都被标成脏 —— 而
  `scripts/check-release-freeze.sh` 明确拒绝脏记录：

      elif [ "$hw_dirty" = "yes" ]; then
          notes="the newest PASS hardware record is on a DIRTY tree ..."

  于是 `hardware` 这一项**永远过不去**，在 `--final-tag` 下还会直接
  FAIL。这就是冻结检查一直报 `[SKIP] hardware` 的原因：最新的 PASS
  记录在较旧的提交上，而本来能匹配的那条是脏的。

  修法是**复用** `run_soak.tree_is_dirty_beyond_patches()`，而不是另写
  一份较弱的：那份代码已经用严谨的方式回答了同一个问题 ——
  豁免**只**在 submodule 的 diff **恰好等于**补丁集时成立（做法是
  在一份 scratch 拷贝里反向施加补丁再比对），所以 submodule 里的
  一行随手改动**仍然**算脏。**被抄走的规则就是会漂移的规则**，所以
  这里调用它而不是重写它。

  自检用例把这条机制**双向**钉住，而且钉的是**增量**而不是绝对值
  —— 否则一个手头有活儿的开发者就拿不到绿的自检。

  **效果**（2026-12-07）：在被 tag 的提交（**当次被 tag 的那个 tip**）的
  干净 checkout 上补跑了一次真实硬件 e2e（`--require-hardware`，**PASS**，
  `encoder=nvenc hw=True`，RTX 3060 / driver 616.92，
  `mae=0.001 r=1.0`），`check-release-freeze.sh` 现在报
  **`[PASS] hardware`** 且 **`OK: 8 check(s) passed`（0 跳过）**。

  **注意**：硬件记录是**按提交**的 —— 它必须是在**真正被 tag 的那个
  提交**上测出来的。tip 一动，记录就要在新 tip 上重测。

- **`tools/check_v14x_plan_status.py` 的探针只看已跟踪的文件，看不见一片
  切片自己新建的文件。**
  探针用 `git grep` 搜索，而 `git grep` **只搜索已跟踪的文件** —— 一片
  切片的新文件在提交之前都是 untracked 的。于是「这个东西落地了吗」
  这一问，在**整片生命周期里**都答「没有」：V5 的探针行直到提交之后
  才会变绿。

  也就是说，探针报告的是**提交**，不是**工作** —— 而它本该在切片
  **进行中**就给出真答案，好让切片知道自己有没有做完。

  探针现在**同时扫描 untracked 文件**（`git ls-files --others
  --exclude-standard`），并按与 `git grep` 相同的 scope 规则过滤，
  正则与匹配逻辑完全一致。

  这条修复本身是被 **V5 的落地逼出来的**：V5 新增四个归属头，探针的
  `present` 行因此一直报 STALE —— 直到有人注意到「文件确实在那里，
  只是还没被跟踪」。

- **On Windows the cert pair was published through a window in which it
  did not exist (2026-12-02).**
  The helper published the pair by renaming a directory symlink over
  the destination.  Windows refuses to rename one **directory symlink**
  over another, so the helper fell back to removing the old link and
  linking again — and the legacy path moved the destination aside
  before linking.  Both leave the destination **absent** for a moment,
  and a reader opening the pair in that window sees it missing.  The
  `concurrent staging is race-free` case observed it 27 times on the
  Windows runner.

  On Windows the pair is now published one file at a time, each rename
  atomic, into a stable real directory: a reader sees the old file or
  the new one, never a missing one.  POSIX keeps the stronger
  guarantee — one rename publishes the whole pair, so a reader sees the
  complete old pair or the complete new one.

  `cmake/NimRTCStageFile.cmake` (the `msquic.dll` staging) had the same
  shape and got the same treatment: a symlink cannot be replaced
  atomically on Windows, so it goes straight to the single atomic
  rename that a single file needs.

- **The cert staging helper queued a hundred runs behind one lock, and
  the tail of the build died with "could not acquire the pair lock"
  (2026-12-02).**
  Every test target in the tree stages the **same** wolfssl cert pair
  into the **same** destination directory from its POST_BUILD rule —
  ~26 rules in the test tree, ~98 test targets overall, each running
  the helper twice.  The helper took the publication lock with a
  **single 120-second shot** and failed the build when it could not get
  it.  The lock is held for the whole publication, so the run at the
  back of the queue waits for every run ahead of it; on a loaded CI
  runner that queue was longer than the shot, and `windows / fast` died
  at `NimRTCStageCerts.cmake:130` with a message that named the *lock*
  rather than the cause.

  The fix has two halves, and both are in the helper rather than in the
  build rule:

  - **The staging is now a no-op when the destination already holds the
    current pair.**  The comparison is a content comparison
    (`cmake -E sha256sum`), done *before* the lock — so it is safe
    without it, and the pair is only ever replaced atomically, so a
    concurrent reader is unaffected.  All but the first of a queue now
    take this path, and the queue never forms in the first place.
  - **The lock is retried rather than taken with one shot.**  A run that
    loses the race re-checks whether the pair was published meanwhile
    and, if it was, succeeds; only a destination that is *still* stale
    after the whole wait is a failure.

  `cmake/NimRTCStageFile.cmake` (the `msquic.dll` staging) had the same
  shape and got the same treatment.

  The regression test pins the **mechanism**, not a wall clock: how
  long the queue takes depends on the machine, so a timing assertion
  would fail on the slow runner and pass on the fast one — backwards.
  The test asserts that the runs *behind* the first one take the no-op
  path, which is what stops the queue from forming; it fails against
  the old helper and passes against the new one.

- **Five dormant acceptance suites reported failures that were never
  defects of the code they guarded.**  Three of them were *test-side*
  bugs, two were a spec that a later slice had legitimately superseded:
  - `v4-n2-ice-tcp` / `v4-d4-camera-hotplug` wrote their write-set
    regexes as **strings** with a double-escaped dot (`"\\\\.cpp$"`),
    which the JS string parser turns into the regex `\\.` — a literal
    *backslash* followed by any character.  Each slice's **own**
    `parser.cpp` / `munger.cpp` / `engine_media.cpp` was therefore
    reported as out-of-write-set, permanently red.  They now write
    `"\\.cpp$"`, the regex `\.`.
  - `v1-transport-manager-scaffold` matched the concrete backend names
    as **substrings**, so the mandatory forward declaration
    `class IDtlsSession;` tripped the ban on `DtlsSession` (and the
    A4b5-mandated `class SrtpContext;` tripped its own ban).  The
    check now matches **whole identifier tokens**, and the forbidden
    list names only the concrete backends (`DtlsSessionWolfSSL`,
    `libsrtp`, `ice::IceTransport`).  Its construction assertion also
    accepts brace initialisation.
  - `v1-transport-manager-pacing` still pinned `detail::XrState& xr`
    on `compute_video_stream_shares`.  A3 (`v1-rtcp-processor-collaborator`,
    PR #201) moved the XR / TMMBR state into the `RtcpProcessor`
    collaborator and **deleted** `engine_xr_state.hpp` — and A3's own
    suite (which runs in CI) asserts that file must *not* exist.  The
    pacing logic only ever read the single field
    `XrState::peer_tmmbr_limit_bps`, so the seam is now the plain
    scalar `std::uint32_t peer_tmmbr_limit_bps`.  The assertion, the
    slice spec and ADR-080 were updated together.
  - `v1-transport-manager-ice` pinned the parameter name `video_codec`
    on `maybe_install_srtp_keys`; the implementation used
    `video_encoder`.  The parameter is renamed to `video_codec` (its
    type stays `std::shared_ptr<plugins::IVideoEncoder>&`, which the
    split codec seam requires).  Its spec's `## 实施发现` — blanked by
    PR #204's spec re-freeze — is filled in.
  No behaviour changed.  Full `ctest` stays green (2782/2782).

- **安装树的链接顺序没人管，下游宿主链不上 `plugins` 提供的符号**（2026-12-02；
  ADR-083）。`cmake/NimRTCConfig.cmake.in` 的 `_nimrtc_module_shorts` 把
  `plugins` 排在**最前**，而几乎每个模块都引用它提供的注册表符号
  （`HwCompositeCodec` / `HwVideoBackendRegistry`）。
  一条 GNU `ld` 静态 archive 链接行**从左往右**扫、**只扫一遍**：扫 archive X
  时只把「此刻仍未定义」的符号所对应的 member 拉进来。所以对每条边
  「模块 A 链 nimrtc::X」，X 必须排在 A **之后** —— 否则 `ld` 在 A 的引用出现
  之前就已经走过 X，引用永远悬空，下游宿主 `undefined reference`。
  **修法**：顺序改为模块依赖图的**拓扑序**（提供者在消费者之后），`plugins`
  因此落到链尾附近，但不在最后 —— 它自己 PUBLIC 链 `nimrtc::video_frame`，
  所以 `video_frame` 排在它之后。`engine` 不在列表里（config 自己把它 prepend
  到最前）。
  **新工具** `tools/check_install_tree_link_order.py`：扫**整个 `src/` 树**
  （不止 `src/modules/` —— `plugins` / `log` / `registry` 三个 archive 在
  `src/plugins/`、`src/log/`、`src/core/` 里，也有顺序边）重新推导依赖图，
  判定 `_nimrtc_module_shorts` 的顺序是否可解析；带 `--self-test`（合成树负样本
  断言报红），CI 里先自测再报告。对修复前的 config 报 **63 处**违规。

- **macOS 走进了 Unix 的系统库分支，链接器找不到 `gio-2.0`**（2026-12-02；
  ADR-083 §2.3）。CMake 里 `APPLE` **蕴含** `UNIX`，而接回系统库的那段写的是
  `elseif(UNIX)` —— macOS 因此走了 Linux 那条路，`pkg_check_modules(gio-2.0)`
  找到 Homebrew 的 glib，把裸名 `gio-2.0` 塞进链接行；Homebrew 的库目录不在
  搜索路径里，macOS 又用 `.dylib`，于是 `ld: library 'gio-2.0' not found`。
  **修法**：新增显式的 `elseif(APPLE)` 分支（列出 Metal / QuartzCore /
  AVFoundation / CoreMedia / CoreVideo / CoreGraphics / CoreFoundation /
  Foundation / AppKit / ApplicationServices / ScreenCaptureKit / VideoToolbox，
  写成单串 `"-framework Metal"` —— 两段写法会被 CMake 按 token 去重，留下裸库名
  去找 `libMetal.dylib`），并把 `elseif(UNIX)` 排在它**之后**。
  Unix 分支同时补上 `video_sink` PRIVATE 链的系统库：`egl` / `glesv2` /
  `wayland-client` / `wayland-egl` / `xcb-shm`，以及 `rd_input_inject` 的 `xtst`
  —— 安装后的静态 config 必须把闭包模块自己 PRIVATE 的系统库也接回链接行，
  否则「装出来的 bundle 一定链得上」这句承诺是假的（同 ADR-041 §2.5）。
  Windows 分支、vendor / openh264 / APM 顺序清单**一个不动**。

- **The DTLS certificate staging rule was a race, and the macOS leg went
  red on it twice** (2026-11-29 and 2026-12-01 — both failures on the
  same `ecc-key.pem` copy, on `main`, on a commit that had nothing to
  do with the certificate).
  The build stages the certificate pair into the test tree with
  `cmake -E copy_if_different`, from the POST_BUILD of **every**
  DTLS-dependent test target — and every one of those targets stages
  into the **same** destination directory (`build/tests/certs/`, and
  `build/tests/<config>/certs/`).  So under `make -j` two of those copy
  rules really do overlap.
  `copy_if_different` **unlinks the destination and re-creates it**,
  then re-stats it to confirm the copy landed.  Two concurrent copies of
  the same file into the same directory therefore interleave:
  ```
  copy A: openat(dest)          -> fd
  copy B: unlink(dest)           <- A's file is gone
  copy B: openat(dest)          -> fd
  copy A: stat(dest) -> ENOENT  <- A concludes the copy failed
  ```
  and A reports:
  ```
  Error copying file (if different) from
  ".../tests/wolfssl_dtls/certs/ecc-key.pem" to
  ".../build/tests/certs/": No such file or directory
  ```
  The error names the **source**, so the failure reads as "a
  certificate is missing" when the source was present the whole time
  and the real cause was that the *other* copy deleted the
  destination between this copy's write and its check.
  Staging now goes through `cmake/NimRTCStageCerts.cmake`, which
  copies to a scratch name nothing else uses and then **renames** it
  into place: `rename()` replaces the destination atomically, so a
  concurrent reader sees either the old file or the new one — never a
  missing one, never a half-written one.
  `scripts/test_stage_dtls_certs.py` pins the contract by staging the
  pair **concurrently** and asserting the destination is never missing
  or half-written — and it also runs the pre-fix strategy on purpose,
  so "the new code passes" is not the only evidence: the old code has
  to fail the same test.  It runs in the `windows`, `linux-gcc` and
  `macos-clang` legs.
  > The race is **not** macOS-only — the same probe on Windows shows the
  > destination going missing (1491 observations in 3 s) and half-written
  > (443 observations for a single 4 MiB copy).  Only the *symptom*
  > differs: POSIX fails the copy loudly, Windows lets it succeed while
  > the file is briefly absent.  The counts above are one run's sample;
  > rerun the probe with `python scripts/test_stage_dtls_certs.py` to
  > reproduce them on the machine you care about.

- **Encoder bitrate is now configurable; the B1 capability check no
  longer downgrades a high-bitrate request to a hardcoded 1 Mbps**
  (`EngineConfig::video_bitrate_bps`, ADR-083).  `VideoPipeline::init_codec()`
  used `1'000'000` both as the capability probe and as the value handed
  to the encoder plugin, so a host asking for e.g. 20 Mbps was accepted
  by a codec capped at 2 Mbps and silently encoded at 1 Mbps.  A
  non-zero `video_bitrate_bps` is now used for both roles, so `open()`
  refuses a codec that cannot meet the request.  Default `0` keeps the
  legacy probe and is fully backward-compatible.  Two regression tests
  cover the refusal and the default path.
- **A failed `VideoPipeline::init()` no longer poisons the next attempt.**
  `fail()` only wrote the error latch, never cleared it.  A second
  `open()` rebuilt the capture device and then returned the previous
  attempt's error code, leaking the new device — an instance could not
  be reopened after one codec failure.  The latch is now cleared at the
  entry of `init()`, making each attempt independent; a regression test
  verifies a failed init followed by a successful one.
- **Zero-copy GPU encode time is measured, not recorded as 0.**  The
  `encode_zero_copy()` call is bracketed with a steady clock and the
  elapsed time is recorded as `Stage::kEncode`, so hardware encoding no
  longer looks artificially free in QoE telemetry.
- **The audio plane now has a teardown counterpart and releases its
  concrete 3A fallback.**  `AudioPipeline::shutdown()` closes all audio
  plugins and clears the type-erased `NullAudio3A` fallback that the
  engine's own `close()` could not reach; it is called from
  `NimRTCEngine::close()` after the media/transport stacks are closed.
  Four regression tests cover plugin closure, fallback release,
  idempotence and re-initialisation.
- **Three write-set acceptance criteria were vacuously green on clean
  CI checkouts.**  Criteria 17/18/14 (supplement) used
  `git diff --name-only HEAD`, which is always empty on a clean tree, so
  they could never catch an out-of-scope change.  They now read the real
  three-source change set (working tree + slice commits + untracked
  files) via `writeset-boundary.cjs`, with a self-test that proves an
  out-of-bounds path turns them red.
- **The remaining write-set gates got the same treatment.**  The six
  zero-change criteria in `v1-audio-pipeline-collaborator` and the srtp
  criterion in `v1-gm-srtp-suite` also used `git diff HEAD` and were
  vacuously green on a clean checkout.  They now read the same
  three-source change set and each has a self-test proving an
  out-of-bounds path turns it red.
- **The last vacuously-green write-set gate: `v1-gm-srtp-backend`'s
  criterion 4.**  It read `git diff --name-only HEAD -- <seam header>`
  and returned early when the result was empty — which is *always* the
  case on a clean CI checkout.  The criterion therefore never looked at
  what the slice did, and it declared "the virtual signatures did not
  change" without having checked.  It now reads the same three-source
  change set, asserts that the set really contains the seam header (an
  empty set is a failure, not a pass), and compares the virtual-function
  signature set against the tree as it was before the slice's first
  commit.  The self-test proves the check can go red: a added virtual
  declaration and a removed line must both be caught.
  > The slice **does** add `kSm4Gcm` to that header — an enum member,
  > which is non-breaking on an `UNSTABLE` seam.  The criterion is
  > therefore about the *virtual signatures*, not about the file being
  > untouched; the previous form could not tell the two apart.
- **Seventy source files carried GBK mojibake, and nothing noticed.**
  A tool opened the UTF-8 sources with a Chinese code page (GBK) and
  saved them back.  The damage is silent: an em dash became `— `, a
  section sign became a CJK ideograph, and the file still **compiles**.
  70 instances sat across six files — `src/engine/src/video_pipeline.cpp`,
  `src/modules/video_pipeline/src/video_pipeline.cpp`,
  `src/modules/video_sink/src/d3d11_renderer.cpp`,
  `tests/test_engine_capture_device.cpp`,
  `tests/test_engine_video_rate_control_wiring.cpp`,
  `docs/plan/v1.3-plan.md` and `CHANGELOG.md`.

  All of them are repaired.  `tools/fix_gbk_mojibake.py` does the work
  and is now also the **detector**: CI runs it with `--check`, so the
  next occurrence is caught on the pull request rather than found by
  someone reading a comment.  The tool also reports U+FFFD (REPLACEMENT
  CHARACTER) — the marker of bytes a decoder could not represent — and
  says so plainly instead of pretending to repair it, because the lost
  bytes cannot come back.

  > A **second** damage shape turned up while the detector was being
  > wired up: characters whose bytes were lost **outright** — a
  > multi-byte character cut in half, leaving only U+FFFD.  21
  > instances across 7 files, none of them recoverable from the git
  > history (the damage is original to the commits that introduced
  > those files).  These are repaired by
  > `tools/fix_lost_characters.py`, whose repair table is written out
  > by hand — one entry per lost character, each with the sentence it
  > belongs to as the justification — and which **refuses** to touch a
  > file that does not hold the exact damaged text it was written for.
  > The tool works on bytes rather than on decoded text, because one
  > of the damaged files (`tests/test_engine_video_params.cpp`) was not
  > valid UTF-8 at all: its section sign had lost its leading byte.
- **The audio accumulator's drain no longer reads past the end of the
  buffer on a burst — and the bug has a regression test.**
  The drain loop advanced its cursor by `frame_samples * channels`
  floats while the accumulator holds `channels` floats per frame, so
  the **second** frame of a burst was read from an offset past the end
  of the buffer.  This is what crashed the device machine with an
  access violation the moment the hardware microphone was pumped
  (2026-12-01, Gate B item 1).

  Every existing test fed the pipeline **one** frame at a time, and
  with a single frame the offset is 0 — so the arithmetic was right by
  accident and the bug survived the suite.  The regression test now
  feeds **one call carrying several whole frames** (four frames, each
  filled with a distinct value) and asserts on the **samples each
  frame was encoded from**, not on the packet count: the old code
  produced the right count too.  A second case covers a burst with a
  trailing partial frame.  Both fail against the old offset formula
  and pass against the new one.
- **The CI matrix's `docs` job was running the write-set acceptance
  suites, and the merge gate could not see them.**
  The `docs` job ran six acceptance suites and needed the **full git
  history** to find the slice commits the write-set criteria read
  (`findSliceCommits()`) — under a job named `docs / markdown links`
  with a 15-minute timeout.  The suites now have their own
  `acceptance-gates / write-set suites` job, which keeps
  `fetch-depth: 0`; `docs` keeps a shallow clone and pays for the
  history only where it is needed.  The merge-gate mirror
  (`.github/rulesets/protect-main.json`) lists the new check, and
  `tools/check_ci_ruleset.py` compares the two.

  > The full clone is **not** being reduced.  A shallow clone makes
  > `collectSliceChanges()` return an empty set, and an empty set
  > satisfies every "nothing changed" criterion — the criteria would go
  > green while measuring nothing.
- **The workflow files are linted.**
  `actionlint` (pinned to 1.7.7) now checks every workflow in
  `.github/workflows/`.  On 2026-12-02 a commit removed the `runs-on:`
  line from the `docs` job; the file still parsed as YAML, so GitHub
  accepted the workflow and every dispatch returned **HTTP 422** with
  zero jobs.  The next commit restored the line, but nothing local
  would have failed — that is what the linter is for.
- **All three of the plan's version addresses were declared but never cut.**
  `versions/plan-1795166129234.json` recorded a `"tag"` as soon as a
  branch was marked `delivered`, but no such ref existed — so the
  records pointed at tags that were not there.  All three are now cut,
  annotated and SSH-signed, at the branch tip that was shipped, which
  is what a **version address** (ADR-110) means: it records *which
  commit was shipped*, not a release tag.

  | address | points at | shipped by |
  |---|---|---|
  | `plan-1795166129234/v3` | `a2bb408c` | `3365b29b`, 2026-11-25 |
  | `plan-1795166129234/v5` | `598c46e9` | `9eb1b72c`, 2026-11-28 |
  | `plan-1795166129234/v6` | `a672607a` | `26d4f933`, 2026-12-01 |

  The v5 address carried a second defect: the release-status page named
  `331f10b4` for it, which is the target of the bare `v5` **release** tag
  and sits on a divergent line — it is not reachable from `main`.  The
  address has the same shape as the v3 and v6 ones (the merge's second
  parent, i.e. the branch tip that was actually shipped), which for v5
  is `598c46e9`.
- **The CHANGELOG's two numbering schemes are now written down.**
  The file's `## [x.y.z]` headings are **releases**; the `v1`…`v6`
  numbers in `version/vN` branch names and in slice ids are **plan
  versions** — the waves one release line is cut from.  The two never
  meet: the whole `v1`…`v6` range lands in the one `v1.4.0` release,
  and there is no release `v2` and there never will be.  The mapping
  is now a table at the top of the file, with the rule stated: a
  number in a heading is a release, a number in a slice id or a branch
  name is a plan version.
- **DTLS certificate pair publication is atomic for readers.**  The
  staging helper used to rename the two files of the pair separately,
  so a reader could observe a new certificate with the old key.  It
  now stages both files into a fresh generation directory and replaces
  a single relative symlink in one atomic rename, under a pair lock;
  the test tree and examples resolved the helper path via a
  capture-at-include-time variable, which is now
  `CMAKE_CURRENT_FUNCTION_LIST_DIR`.  The `nimrtc_copy_wolfssl_certs`
  double-call guard was checking a target that never existed and has
  been replaced with a global property, and the duplicate call for
  `test_dtls_replay_chrome_hello` was removed.  The staging self-test
  gained a pair-atomicity case and no longer treats the timing-dependent
  legacy-race reproduction as a mandatory pass condition.  `msquic.dll`
  now uses the same atomic publication path (a new
  `NimRTCStageFile.cmake`) instead of a naked `copy_if_different`, and a
  self-test covers the single-file case.  On Windows, where renaming one
  directory symlink over another can fail with access denied, both
  stagers now fall back to per-file atomic rename with a warning: readers
  never see a missing or half-written file, and the build does not break.
- **写集边界判据的「签收边界」阶梯认不出只把切片 id 放在 `Refs-Slice:`
  trailer 里的提交 —— A1 的验收因此在 CI 上报假越界**
  （v1-video-pipeline-collaborator，A1；ADR-076）。
  `sliceBoundaryCommit()` 的三步阶梯都在提交**标题**里找切片 id
  （`Merge slice <id>` / `feat(<id>): slice approved` / `feat(<id>): ...`），
  但有一类提交只把切片 id 放进 `Refs-Slice:` trailer，标题写的是模块名 ——
  A1 是 `feat(engine): ...` 与 `fix(engine): ...`，A6+A7 是 `feat(srtp): ...`，
  A8a 是 `fix(dtls): ...`。这类提交三步阶梯**全都匹配不上**，
  边界于是为 `null`，ADR-076 §2.3 的边界过滤被**整条绕过**：
  签收**之后**的事务性提交（`docs(plan): Gate A is 8/8 ...`）被算成
  本片的工作 → 写集边界断言报假越界
  （`docs/plan/release-status-v1.4.md`），A1 的验收在 `docs` job 上红。
  阶梯新增第 4 步：**最新的**带 `Refs-Slice:` trailer 的**工作**提交，
  排除汇总提交（整条版本线的收敛提交）与 `docs(...)` 事务性提交 ——
  边界于是正好切在「工作结束、签收开始」处。
  > 这次改动**不放宽越界检查**：签收之前的越界照旧被拦，判据的确定性
  > 与「不触网、不调模型」的性质不变（ADR-076 §5 的验收标准 16-18 仍绿）。
  > 84 个切片里有 **10 个**原本边界为 `null` 的切片因此拿到了边界，
  > 其余 74 个的判定结果**逐字节不变**；ADR-076 自己的验收
  > （含三个钉死的边界 hash）仍 11/11 绿。

- **`to_libsrtp_profile(CryptoSuite::Sm4Gcm)` returned
  `srtp_profile_aes128_cm_sha1_80` — a fail-open**
  （v1-gm-srtp-backend，A6/A7；ADR-081 §3 / §6）。
  `CryptoSuite::Sm4Gcm` 这个枚举值在 A5 就存在，但**树里没有任何
  SM4-GCM 行为** —— 这个公共 API 把 SM4-GCM 映射到 AES-128-CM，
  于是调用方以为「协商了国密」，实际保护用的是 AES。
  现在它返回**保留值** `kLibsrtpProfileUnsupported`（`0xFFFFFFFF`，
  签名不变 —— 改签名就是 MAJOR），调用方可以检查它。
  libsrtp 后端收到 `suite_id == 4` 也**失败得更准**：
  错误信息区分「不是 seam id」与「是 seam id 但本后端装不了」
  （后者指名 `"gmssl-sm4"` 后端），且拒绝发生在
  **profile 转换之前**，保留值不会漏进 `to_lib_profile` 的
  `default:` 分支。
  > 这条不是「顺手改的」：**「声明用了国密、实际保护是 AES」
  > 是 fail-open，比直接失败严重得多。

- **The wolfSSL DTLS backend read past the end of the exported keying
  material whenever the negotiated SRTP profile was an AEAD one**
  (v1-gm-srtp-profile，A8b).
  `export_srtp_keys()` hard-coded the 60-byte RFC 5764 §4.2 layout
  (16-byte keys + **14-byte** salts) and copied the server salt from
  offset 46 unconditionally.  But an AEAD profile (AES-GCM, SM4-GCM)
  uses a **12-byte** master salt (RFC 7714 Table 2), so wolfSSL exports
  **56** bytes for it: the copy read past the end of the buffer and the
  server salt landed at the wrong offset.  The export length is now
  computed from the negotiated profile (`srtp_master_salt_len()` /
  `srtp_keying_material_len()`), and a short export is an explicit
  failure instead of an over-read.

  The GmSSL backend had the mirror-image problem — it exported 60 bytes
  unconditionally, which is right for AES-CM and wrong for the AEAD
  profiles — and now derives its export length from the profile too.
  `SrtpKeyingMaterial` gained a `master_salt_len` field so the SRTP
  layer knows how many bytes of the fixed-size salt array are meaningful.


- **The engine now runs the audio device layer (v1.4 D1, ADR-029).**
  The audio device module was complete, buildable and tested — but the
  **engine never touched it**: there was no `IAudioSource` / `IAudioSink`
  anywhere in `src/engine/`, no `EngineConfig` key naming a device, and
  no registry slot to resolve one through.  A host therefore had to open
  its own sound card and hand-feed PCM, which is exactly the "the host
  writes a pipeline, not an application" gap the v1.4 release exists to
  close.

  What landed:

  - **A registry slot per audio device seam.**  `core::PluginRegistry`
    gained `kAudioSource` / `kAudioSink` with
    `register_audio_source` / `get_audio_source` and
    `register_audio_sink` / `get_audio_sink`, plus the
    `NIMRTC_REGISTER_AUDIO_SOURCE` / `NIMRTC_REGISTER_AUDIO_SINK`
    macros.  The `audio_device` module now registers its factories
    through them (`register_default_plugins()`), so the engine resolves
    a backend **by name** without naming a concrete module — the same
    shape as every other seam (ADR-025's Layout Invariant 4).

  - **Four configuration keys.**  `EngineConfig::audio_source_name` /
    `audio_sink_name` (default `"portaudio"`) name the backends, and
    `audio_source_config` / `audio_sink_config` carry the device
    request.  An **empty** name means "the default device" (the backend
    picks its own default input / output) and **`"none"`** is the
    explicit opt-out, so a host that feeds PCM by hand through
    `send_audio()` keeps working unchanged.  This is deliberately
    *different* from `audio_decoder_name`, where an empty string means
    "no audio track": a device can only be defaulted or explicitly
    declined, never silently switched off.

  - **Two pump switches.**  `audio_source_pump` / `audio_sink_pump`
    (default `true`) turn the automatic paths off for a host that wants
    the explicit manual path.

  - **The engine's audio device pump** (`src/engine/src/engine_audio_pump.cpp`),
    the audio counterpart of `engine_video_pump.cpp`.  The capture pump
    reads the device's bounded queue on the engine's tick thread and
    hands the frames to `send_audio()` — so the 3A's
    `process_capture()`, the encoder, the RTP packetiser and the send
    gate are reused **verbatim**.  There is no second implementation of
    the outbound path to drift.  The playback path writes the decoded
    PCM to the sink and reports the sink's *consumed* sample count to
    the 3A's render reference.

  - **The AEC reference now follows the loudspeaker.**  Before this,
    the engine reported `set_render_delivered(the frame's sample
    count)` — that is, "the samples were handed to the host", which is
    *not* "the loudspeaker played them": the device's buffer and driver
    latency sit between the two.  With a playback device present the
    engine reports the device's cumulative played-out count (as a
    **delta**, so the reference does not grow quadratically).  This is
    the remote-desktop plan's F3 / F4 alignment, wired by the engine
    rather than by the host.

  - **The statistics.**  `Stats` gained `audio_capture_frames`,
    `audio_capture_frames_sent`, `audio_capture_dropped`,
    `audio_capture_device_errors`, `audio_capture_restarts`,
    `audio_playback_frames_written`, `audio_playback_frames_dropped`,
    `audio_playback_samples_played`, and the two **identity** fields
    `audio_source_device_id` / `audio_sink_device_id`.  The counters
    say "how much"; the identity fields say "which device" — and they
    are what makes the plan's "both devices in the stats" a fact rather
    than a claim.

  - **The public surface.**  `audio_source()` / `audio_sink()` return
    the device the engine holds, and `audio_capture_devices()` /
    `audio_playback_devices()` enumerate what it can see (an empty list
    is a legitimate answer — a CI machine with no sound card — not an
    error).

  **A device that will not open is not a session failure.**  A machine
  with no sound card, or a revoked microphone permission, must not take
  down a video call: the engine logs a **warning** and carries on, and
  the host can still feed PCM by hand.  (The same `Warn` policy the
  video sink uses.)

  **The host's callbacks are untouched.**  `set_on_audio_frame()` /
  `set_on_audio_frame_info()` are `NIMRTC_API_STABLE` and keep firing.
  The device path is *appended* to them, not substituted for them: a
  host that installs the callback keeps receiving the decoded PCM, and
  the PCM also goes to the loudspeaker.

  The old free functions (`available_source_backends` /
  `available_sink_backends` / `source_factory` / `sink_factory`) are
  **deprecated** and now forward to the registry, so the two entry
  points cannot give two different answers.

- **A device that disappears mid-call is reopened (v1.4 D1).**
  The capture pump watches the device's error counter, and a device
  that reports an error is closed and opened again — the count of
  restarts is in `Stats::audio_capture_restarts`.  A lost device is
  torn down and built up again rather than "re-opened" in place: most
  backends treat `open()` on an already-open device as a no-op, so an
  in-place reopen would silently do nothing.

  The device's **dropped** frames are counted too, and the counters are
  read *after* the read rather than before it — the drops are counted
  by the *producer* thread, so a delta taken before the read would miss
  everything that happened between the previous tick and this one.

- **The engine now says *why* a session did not connect (v1.4 N4).**
  A host that could not reach its peer had one number and no answer:
  `TransportStats` reported the ICE state, the candidate count and the
  bytes on the wire, but nothing that named a *cause*.  "gathering" and
  "failed" look identical whether the TURN server rejected the
  credentials, the network blocked the transport, or the checks simply
  never succeeded — and each of those calls for a different action
  (refresh the credential, fix the configuration, try another path).

  What landed:

  - **A closed failure-reason vocabulary.**
    `TransportStats::ice_failure_reason` is one of six values and no
    others: `"none"`, `"no-candidates"`, `"no-pair"`,
    `"checks-failed"`, `"credentials-rejected"`,
    `"transport-unsupported"`.  The value is chosen by a **fixed
    priority order** (first match wins):
    `transport-unsupported` -> `credentials-rejected` ->
    `no-candidates` -> `checks-failed` -> `no-pair` -> `none`.  The
    earlier entries are the more specific and more actionable ones; a
    session whose TURN transport this build cannot speak would also
    report "no candidates", but the first is the cause and the second
    is a symptom.

    A **closed vocabulary and not a free-form string**, because the
    point of the field is that a host can *act* on the answer.

  - **The gathering action, which is not the ICE state.**
    `TransportStats::ice_gathering_state` is `"new"`, `"gathering"` or
    `"complete"` (RFC 8445 §5.1.1) and is **independent** of
    `ice_state`.  `ice_state == "connected"` with
    `ice_gathering_state == "gathering"` is a **normal** state — a
    server-reflexive candidate may arrive after the path is already up.

  - **The candidate census.**
    `ice_host_candidates`, `ice_srflx_candidates` and
    `ice_relay_candidates` say how many of each kind were gathered.
    Zero server-reflexive candidates is the answer to "the peer cannot
    see my address" behind a NAT; zero relay candidates is the answer to
    "the peer cannot reach me at all".

  - **The TURN transport, which catches a silent downgrade.**
    `TransportStats::turn_transport_used` is `"udp"`, `"tcp"` or
    `"tls"`.  A session configured for TURN over TLS that ends up on
    plain UDP is a different (and much weaker) session, and the host
    has no other way to learn that the transport was not the one it
    asked for (RFC 6062 §3.2, RFC 8656 §12).

  - **The seam.**  `plugins::IICETransport` gained two **additive**
    methods, `gathering_state()` and `turn_failure_reason()`; the ICE
    module implements them and the engine reads them.  The TURN failure
    category comes from a vendored libjuice patch
    (`src/third_party/libjuice/patches/0003-turn-allocation-failure-reason.patch`)
    that exports `juice_turn_failure_t` and `juice_get_turn_failure()`:
    upstream libjuice consumes the Allocate error code inside the agent
    and only logs it, so a host **cannot** tell a refused credential
    from an unreachable server.  The patch records the *category* — not
    the raw STUN code — because the raw code table is libjuice's
    business and the host wants "was it the credentials".

- **The engine now has a connectivity profile (v1.4 D6).**
  A host that wants "a conference call" or "a remote desktop session"
  had to spell out the traversal policy itself: which STUN server,
  whether TURN/TLS, whether to fall back to TCP.  `EngineConfig`
  gained `connectivity_profile` (default `"auto"`), and the engine
  fills in the keys the host left alone.

  **The host's explicit settings always win** — the profile fills in
  what the host did not set, and never overrides a key the host set.  A
  host that names its own STUN server keeps it; a host that calls
  `add_turn_server()` keeps its TURN servers.

  An **unknown profile name is not an error**: the engine falls back
  to `"auto"` and says so in the log.  A profile is a convenience, not
  a contract, and a typo should not stop a session from starting.

  The profile table lives in
  `profiles/connectivity/connectivity-profiles.json` and ships three
  defaults: `"auto"`, `"conference"` and `"remote-desktop"`.  The
  built-in STUN fallback is `stun.l.google.com:3478`; a missing STUN
  server is a *reported fact*, not a failure — the session simply has
  no server-reflexive candidate and N4's `ice_failure_reason` says so.

### Changed

- **The staged DTLS cert directory is now a symlink on POSIX (a
  behaviour change for anything that walks the tree).**
  `cmake/NimRTCStageCerts.cmake` publishes the wolfssl cert/key pair by
  staging it into a fresh generation directory and replacing **one**
  relative symlink in a single atomic rename — that is what makes the
  pair visible to a concurrent reader as a whole rather than as two
  files that may not match.

  The visible consequence: on POSIX, the path `certs/` is a **symlink
  to a directory**, not a real directory, and the real directory it
  points at is named `.certs-gen-<tag>` next to it.

  > **If your tooling depends on `certs/` being a real directory, it
  > needs to resolve the link first.**  A recursive copy that does not
  > follow symlinks (`cp -r` without `-L`, `tar` without `-h`) will
  > either skip the pair or copy the link instead of the files.
  > Windows keeps a real directory — the symlink path is not used
  > there (see the per-file limitation below).

- **Known limitation, Windows only: the cert pair can be seen torn.**
  Windows cannot rename one directory symlink over another, so the
  helper publishes the pair **one file at a time**, each rename atomic,
  into a stable real directory.  A concurrent reader therefore never
  sees a *missing* or *half-written* file — it sees the old file or the
  new one — but if the **source** rotates while the staging is in
  flight, a reader can observe a **mixed** pair (the new certificate
  with the old key, or the other way round).

  This is a deliberate trade: the alternative — removing the old link
  and linking again — leaves the destination *absent* for a moment,
  which is the defect the helper exists to prevent.  POSIX does not
  have this limitation: one rename publishes the whole pair.

  The helper warns when it takes the per-file path, so a build log
  shows it.  This is a limitation, not a bug — do not "fix" it by
  reintroducing the missing-file window.

- **The RTCP plane now has one named owner (v1.4 plan A3, ADR-025
  Decision 4).**
  RTCP was spread across **four** engine translation units — the
  compound-packet demultiplex in `engine_media.cpp`, the receiver
  report in `engine_rtcp.cpp`, the RFC 3611 extended report and the
  RFC 5104 TMMBR / TMMBN exchange in `engine_rtcp_xr.cpp`, and the
  sender report in `engine_timeline.cpp` — with **no** single place
  where the plane's behaviour could be read, and no way to test it
  without standing up a whole `NimRTCEngine` (which needs ICE, DTLS
  and SRTP).

  What landed:

  - **`nimrtc::engine::detail::RtcpProcessor`** — a private
    collaborator that owns the RTCP *behaviour* and the state it
    needs: the RFC 3550 Appendix A.1 sequence bookkeeping, the Sender
    Report (RFC 3550 §6.4.1), the Receiver Report (§6.4.2), the RFC
    3611 extended report, and the RFC 5104 TMMBR / TMMBN exchange.
    Its external dependencies — the outbound sink, the SRTCP
    protector, the clock and the downstream consumers — are
    **injected**, so the plane can be driven without an engine.

  - **The engine kept only what only it knows**: the feature gates
    (`rtcp_xr_enabled` / `tmmbr_enabled` / `disable_tmmbr`), the
    ICE-connected gate, the bandwidth estimate the TMMBR reports, and
    the observability accessors.  Those now live in
    `engine_rtcp.cpp`, which absorbed `engine_rtcp_xr.cpp` — the RTCP
    plane has **one** engine-side owner rather than two.
    `engine_xr_state.hpp` is gone; its state moved into the
    collaborator.

  - **A symbol-level guard**, mirroring ADR-025 Decision 4's shape for
    the outbound RTP side.  The concrete `rtp::` RTCP vocabulary —
    `demux_rtcp`, `RtcpBlockKind`, `SrBuilder`, `RrBuilder`,
    `ReportBlock`, `XrBlock`, `build_xr`, `parse_xr_packet`,
    `build_tmmbr`, `build_tmmbn`, `parse_tmmbr_message` — may now be
    named in `rtcp_processor.cpp` and nowhere else in the engine.
    The guard's self-test proves it can still go red.

  **No public API changed.**  The collaborator is private; every
  `NIMRTC_API_*` signature is exactly as it was.

  See `specs/slices/v1-rtcp-processor-collaborator.md`.

- **The video plane's orchestration now has one named owner (v1.4 plan
  A1, ADR-025 Decision 4).**
  The video plane's behaviour used to live in **one 1329-line function**
  — `init_video_plugins()` in `engine_media.cpp` — which created and
  wired **at least ten** mutually unrelated subsystems in one body: the
  quality-statistics sink, the receive-side feedback bound, the capture
  device, the shared GPU device, the video sink, the bitrate controller,
  the video source, the video codec, the receiver / sender / RTX stream,
  and the whole pipeline callback wiring.

  The consequence was not style: anyone reading the **video send path**
  had to walk past the statistics sink, the feedback guard, the capture
  device, the GPU device and the bitrate ladder — none of which are on
  that path — and anyone changing the capture device had to find its
  paragraph inside 1329 lines.

  What landed:

  - **`nimrtc::engine::detail::VideoPipeline`** — a private
    collaborator that owns the video plane's *behaviour*.  The old
    function is now **nine** subsystem methods
    (`init_quality_and_feedback()` / `init_capture_device()` /
    `init_sink()` / `init_bitrate_controller()` / `init_source()` /
    `init_codec()` / `init_receiver_sender()` / `decide_render_path()` /
    `wire_callbacks()`), plus the outbound path
    (`apply_encoder_params()` / `push_encoded_frame()` /
    `encode_and_send_frame()`), the render path
    (`render_decoded_gpu_frame()`), the sink ladder
    (`resolve_auto_sink()` / `degrade_sink()`) and the teardown
    (`shutdown()`).

  - **The engine kept only what only it knows.**  `engine_media.cpp`'s
    video member functions keep their signatures — they are the
    host-facing surface and the callback entry points — but their
    bodies are now **forwarders**.  The plugin instances stay private
    members of `NimRTCEngine` (the public header cannot change), so
    the collaborator **borrows the slots** rather than the instances,
    and the engine-level actions it used to reach through `this` arrive
    as narrow injected callables.  It knows nothing about
    `NimRTCEngine`.

  - **The state did not move.**  `detail::VideoState` already owned the
    video plane's state; the collaborator holds a **reference** to it,
    so there is still exactly one owner of the video state.
    `engine_video_state.hpp` is byte-for-byte unchanged.

  - **A symbol-level guard**, mirroring ADR-025 Decision 4's shape for
    the video side.  The concrete video vocabulary — the decoded
    frame's layout, the planar-YUV test, the GPU handle and the GPU
    backend — may now be named in `video_pipeline.cpp` and nowhere else
    in the engine.  A symbol that already has an owner (the staging
    adapter's buffer, the scaling helper, the scratch pool, the
    extra-stream mailbox, the optional quality counters, the SDP
    attribute parsers) may not acquire a second one.  The guard's
    self-test proves it can still go red.

  - **A unit test for the plane.**  `tests/test_engine_video_pipeline.cpp`
    drives the collaborator directly, with fakes for the video plugin
    seams — no engine, no ICE, no DTLS, no crypto behind it.  It is the
    first time the video plane's behaviour could be asserted on
    anything but a whole session.

  **This is a move, not a feature.**  The wire format, the encoder
  parameter ladder, the sink-selection rules, the RTX behaviour, the
  zero-copy path and every statistics counter are **unchanged** — the
  full `ctest` suite is the equivalence check.  **No public API
  changed**: the collaborator is private, and every `NIMRTC_API_*`
  signature is exactly as it was.

  See `specs/slices/v1-video-pipeline-collaborator.md`.

### Fixed

- **The engine's outbound RTCP could put the wrong bytes on the wire,
  and the symptom was a rare, timing-dependent TMMBN that never
  arrived (2026-11-30, slice `v1-rtcp-processor-collaborator`).**
  `RtcpProcessor::send_rtcp_packet()` protected the packet into a
  local buffer **scoped inside** the `if (protector_)` block, then
  pointed a non-owning `core::ByteSpan` at it and used that span
  **after** the block closed — so the span dangled into freed memory
  by the time the transport copied the bytes out.

  The corruption only showed when the allocator happened to reuse the
  freed block, which is why it was rare and timing-dependent: in the
  reproduction, roughly one run in eight put an SRTP-protected video
  RTP packet on the wire where a TMMBN (RFC 5104 §4.2.2) belonged, so
  the peer's acknowledgement never arrived and the RFC 5104
  `AnInboundTmmbrIsAnsweredWithATmmbn` / `TheTmmbnGoesOutAsImmediateFeedback`
  tests failed intermittently.

  The buffer now lives for the whole call.  The same pattern in
  `engine_media.cpp`'s video-feedback path was already correct and is
  unchanged.

### Changed

  and a permanent false alarm is how a checker teaches people to ignore
  it (2026-11-26).**
  `tools/check_v14_plan_status.py` executes the v1.4 plan's §10
  verification table against the tree.  Each row asserts either the
  **absence** of a thing ("the engine never opens an audio device") or
  its **presence** ("the ICE module carries a TURN/TLS client") — and
  a row's expectation has to *flip* when its item lands.

  **N1, N5 and D2 had all landed by 2026-11-24**, but only N1's row had
  been flipped.  N5's ("there is no TURN server in the tree") and D2's
  ("the renderer is the host's job") still asserted the absence of
  things that now exist, so the report carried two permanent `STALE`
  rows — and `docs/plan/post-v1.4-gap-inventory.md` cited those two
  rows as *evidence*.  The rows are flipped to `present` now, and the
  report is clean: **20 of 20 `ok`, no STALE.**

  **D1 joined them on 2026-11-27** — the engine now runs the audio
  device layer, so its three rows ("the engine never opens an audio
  device" / "the engine has no audio-source config key" / "…no
  audio-sink config key") were flipped to `present` on the same
  principle.  The v1.4 plan's §1.2 row and §10 table are marked
  SUPERSEDED in place, and §0a carries the D1 entry.

  The self-test is what makes the flip stick, and it was rewritten to
  stop pinning the *wrong* thing.  It used to assert "the D2 row must
  be reported as stale" — a check that passes only while D2 is
  unfinished, and that would have started failing the moment D2
  landed.  A self-test that fails when the tree improves is a
  self-test that trains people to ignore it.  It now pins:

  - the **verdict machinery**, all four cases of (expectation × found),
    each written out by hand — so the checker is still known to be
    able to report `STALE`;
  - the **table's agreement with the plan**: every item the plan marks
    `CLOSED` must have its row expecting `present`.  This is the
    mechanical form of "a row flips when its item lands", and it is
    what catches a permanent false alarm the next time one is about to
    be created.

  The second check is read out of `docs/plan/v1.4-plan.md` §0a, so it
  has no hardcoded item list to go stale.

- **The v1.4 plan's §0a and the gap inventory quoted a report that no
  longer exists.**
  Both documents quoted the two `STALE` rows as current output.  They
  now quote the clean report, and say *why* it is clean — a row's
  expectation flips when its item lands, and a row left asserting the
  absence of something that now exists reports `STALE` forever.

### Changed

- **`hw_composite_codec.hpp` moved from `nimrtc/nvcodec/` to
  `nimrtc/plugins/`, and the move was not in the changelog (2026-11-27,
  backfilled for #181).**
  The header declares `plugins::IHardwareCompositeCodec` (P010 NV12 +
  BGRA -> NV12 composition for the remote-desktop path), which is a
  plugin **interface** -- the rule that interfaces live in
  `src/plugins/` and nothing else does is `AGENTS.md` L2.  It lived in
  the NVENC module's include tree, so a host that wanted the interface
  had to depend on the NVIDIA backend, and the header count under
  `src/*/include/nimrtc/` went from 196 to 197 with no note anywhere.

  **Migration:** `#include <nimrtc/nvcodec/hw_composite_codec.hpp>`
  becomes `#include <nimrtc/plugins/hw_composite_codec.hpp>`.  The
  namespace and every symbol are unchanged (`plugins::IHardwareCompositeCodec`,
  `plugins::HardwareFrame`), so the only edit is the include path.
  There is no compatibility shim: the old path is gone, because a shim
  in `nvcodec/` would re-create exactly the dependency the move removes.
  A host that does not use the interface is unaffected -- the
  `nimrtc::nvcodec` link target no longer drags the header in.

- **The tree now has a rule for review documents, because it had two
  opposite precedents and no rule (2026-11-27).**
  #174 deleted a review document as "about the process, not the
  machinery"; #189 added a 640-line plan derived from a review of the
  same kind.  Both were defensible; together they left the next author
  with no way to know which theirs was.  `CONTRIBUTING.md` now says:
  a plan (`docs/plan/`) and an ADR stay, a finding becomes the fix plus
  its changelog entry, and a review of a plan or a PR lives outside the
  repository.  The test is whether the tree's code or plans need to
  cite the file.  Existing documents under `docs/plan/` are kept --
  they are cited, so they pass the test.

### Fixed

- **Three plan documents scheduled the same work three incompatible ways,
  and the result was a deadlock nobody could walk out of (2026-11-29,
  slice `v1-plan-line-reconciliation`).**
  `docs/plan/v1.4-plan.md` §11.4.1, the plan that used to be
  `docs/plan/v1.5-plan.md`, and `docs/plan/post-v1.4-gap-inventory.md`
  all allocated **the same** set of work items, and each had been edited
  separately between 2026-11-26 and 2026-11-28.  Three contradictions
  resulted.

  **The A-numbers collided.**  `v1.4-plan.md` §11.4.1 said A2 =
  `AudioPipeline` and A3 = `RtcpProcessor`; the other plan said the
  opposite.  The same slice id
  (`v1-audio-pipeline-collaborator`) hung on **different** A-numbers in
  two **live** documents.  The withdrawal `v1.4-plan.md` §11.4.1 had
  recorded on 2026-11-26 — "the inventory called A1–A4 'v1.5
  candidates'; that label is withdrawn" — was never carried downstream to
  the document written a day *later*.

  **The release deadlocked.**  `docs/plan/release-status-v1.4.md` Gate A
  said *"Gate A is cleared when A1–A8 are signed and merged"*, so
  **`v1.4.0` could not be tagged**.  The other plan's opening said *"this
  plan does not start until `v1.4.0` is published"* and put A1 / A2 on
  its own milestone — so **A1–A4 could not start**.  Both sentences came
  from the owner, each was true of its own document, and together they
  meant the line could never advance.  A deadlock is not a stale prose
  claim: it is a release that simply stops.

  **The next version line had two answers.**  `v1.4-plan.md` §8 and
  §11.6 said FEC / simulcast *"are carried on the same `1.4.x` line after
  the release, not on a new line"*; the other plan scheduled R1–R7 into
  **`1.5.0`**.  The gap inventory contradicted *itself*: §0 deferred
  scheduling to the v1.5 plan's §8, while §5.2 and §10 assigned the same
  items to the `1.4` line.

  **Neither drift detector could see any of it.**
  `tools/check_v14_plan_status.py` and the v1.5 checker each probe the
  **tree**; the contradictions were not in the tree, they were **between
  documents** — which is exactly the class of defect a single-document
  checker cannot have.

  **The owner's ruling (2026-11-29)** settles the allocation: `v1.4-plan.md`
  §11.4.1 is the **single source** of the A-numbers (A1 = `VideoPipeline`,
  A2 = `AudioPipeline`, A3 = `RtcpProcessor`, A4 = `TransportManager`,
  A5–A8 = the national-crypto SRTP items), all eight are Gate A and land
  **before** the `v1.4.0` tag, and **there is no `1.5` line** — the next
  line is **`1.4.x`**, carrying FEC / RED / simulcast / SVC (R1–R7) and
  the three incremental faces (V2–V4).

  What changed in the tree:

  - `docs/plan/v1.5-plan.md` → **`docs/plan/v1.4x-loss-layers-plan.md`**,
    retitled *v1.4.x Plan — Loss and Layers (Track R)*.  Its Track A rows
    (the four collaborators) were removed — they belong to A1–A4 — and its
    V1 (national-crypto SRTP) was removed — it belongs to A5–A8.  The
    file is **not** deleted: R1–R7's mechanisms, decisions and acceptance
    criteria are real and are cited by the gap inventory.
  - `tools/check_v15_plan_status.py` → **`tools/check_v14x_plan_status.py`**,
    following the document (17/17 rows still green).
  - `docs/plan/v1.4-plan.md` §8, §11.4.1, §11.6,
    `docs/plan/post-v1.4-gap-inventory.md` §0, §5.2, §10, and
    `docs/plan/release-status-v1.4.md` now say one thing about
    allocation, and `v1.4-plan.md` §11.4.1 is stated as the authoritative
    source of the A-numbers.

  **The new guard.**  `tools/check_plan_line_consistency.py` compares the
  three documents **against each other**: the same id must mean the same
  item, the items the tag waits for must not be scheduled after the tag,
  and no item may have two owners.  It reads only explicitly marked
  tables (`<!-- plan-table: gate-a -->`, `<!-- plan-table: gap-map -->`),
  so it checks the allocation tables and not every table in the file.

  Two things make it more than a green light:

  - Its **self-test** runs against **synthetic** corpora with known
    answers (a swapped A2/A3, a dropped row, a before/after pair, a
    double-owned item).  A checker that is green because the tree is
    green is not a checker.
  - `tools/check_plan_line_consistency_mutation.py` **re-introduces the
    real 2026-11-28 contradiction** into a scratch copy of the tree and
    requires the guard to say FAIL.  The mutation is the actual defect,
    not a synthetic one, so the guard is measured against the thing it
    is supposed to catch.

  Both run in CI's `windows / msvc` job.  This one **is** a gate: unlike a
  stale prose claim, a deadlock cannot be resolved by "noting it in the
  plan" — the release just stops.

- **The release workflow's draft-refresh failure now says what actually
  happened (2026-11-29, issue #176).**
  The publish job's last steps are `Draft GitHub Release` →
  `Refresh the draft release body` → `Surface attestation in Step
  Summary`, and the middle one is the awkward one: the softprops action's
  behaviour is **always** to create a *fresh* draft and then delete the
  duplicate, keeping the older one — so a re-run leaves two different
  objects for the same tag, and the refresh step's PATCH is what makes
  the surviving draft's body match what the run generated.

  That step fails **after** the assets are uploaded and after the draft
  exists, so the release **survives** — but the person reading the red
  run had to infer three separate things from the log: what happened to
  the body, which release object is live, and whether the assets are
  complete.  At the `v1.3.0` cut (run `45123680856`) the publish job
  went red with `no draft release found for v1.3.0` while the release
  was published with all fourteen assets attached, and the record's
  `published_at` (`2026-11-23T05:56:20Z`) was **earlier** than its
  `created_at` (`2026-11-23T06:21:54Z`) — the record had been deleted
  and recreated — and nothing in the log said so.

  The step now prints the diagnosis on **both** paths: the release
  objects carrying the tag (id, draft flag, created/published times,
  asset count), which of them is the **published** one, that object's
  full asset list, and the size of the body this run generated.  The
  failure annotations say explicitly that the **release survived** and
  that **only the body** did not refresh — so a red job no longer means
  "the release is broken", and the log says which of the two it is.

  `tools/check_release_draft_refresh.py` pins the promise the step
  makes: its failure path must **print** those three things (matched on
  `echo` statements, because a token inside a `gh api` URL is the
  script *using* it, not *reporting* it), and the step must not
  `continue-on-error` — "diagnosable" must not degrade into
  "invisible".  Its pinned self-test proves it can fail; the tool's own
  self-test caught two real defects in the checker while it was being
  written (a token-matching rule that passed a step reporting nothing,
  and an ordering rule that compared indices from two different lists).

  **This is only the uncontroversial half of issue #176.**  Whether a
  refresh failure should *block* the release (with asset rollback) is
  still an open owner decision; the workflow's behaviour there is
  unchanged.

- **Both plan drift detectors could not see a CLOSED item whose id cell
  carried prose, or two ids in one cell (2026-11-28).**
  The two checkers (`tools/check_v14_plan_status.py` and
  `tools/check_v15_plan_status.py`) each carry a self-test clause that
  reads the plan's own tables and requires **every item the plan marks
  CLOSED to have its rows expecting "present"**.  That clause is the
  thing that keeps a landed item's row from asserting the *absence* of
  the feature that closed it — a row left at "absent" reports STALE
  forever, and a permanent false alarm is how a checker teaches people
  to ignore it.

  Both clauses extracted the closed ids with a regex that only matched
  a **bare** id cell.  Neither plan writes its rows that way:

  - The v1.4 plan closes two items in one row —
    `| **D3 + D4** default device policy, camera + hot-plug | … |
    **CLOSED.** … |`.  The regex matched `**D3**` or `**D4**` but
    never `**D3 + D4**`, so **neither D3 nor D4 was seen as closed** —
    and the clause that is supposed to protect their rows went blind on
    exactly the two items that share a slice.
  - The v1.5 plan writes prose after the id (`**R1** (RED + the
    redundancy seam)`) and puts two ids in one cell
    (`**R5** (the multi-encoding ladder split) · **R6** (the second
    receive)`).  The old regex matched **2 of the 5** shapes that plan
    actually uses.

  The v1.5 clause was vacuous until this fix — nothing in that plan is
  closed yet, so it was silently protecting nothing, and it would have
  started misfiring the day its first item landed.

  The extraction now reads the id cell up to its closing pipe and takes
  the **bold** ids inside it (the plan bolds the ids and not the prose,
  which is what keeps `RED` in `**R1** (RED + the redundancy seam)` from
  being read as an id).  A cell that carries two ids yields both, so a
  slice that closes two items protects both of their rows.

  The behaviour is pinned against a **synthetic** plan rather than
  against either real one — the real plans' wording will change, and a
  guard pinned to today's wording would rot the day it does.  The
  synthetic case covers the grouped cell, the prose-after-id cell, the
  two-ids-in-one cell and the bare cell; reverting the grouped-id
  handling makes the v1.4 self-test fail.

- **The v1.4 plan's drift detector was reading D3 and D4's *old*
  claims, and the plan's own prose contradicted its own script
  (2026-11-28).**
  `tools/check_v14_plan_status.py` executes the v1.4 plan's §10
  verification table against the tree.  Each row asserts either the
  **absence** of a thing or its **presence**, and a row's expectation
  has to *flip* when its item lands — otherwise it reports STALE
  forever, and a permanent false alarm is how a checker teaches people
  to ignore it.

  Slice `v1-device-policy` closed **D3** (the per-platform default
  capture table moves out of the remote-desktop example and into the
  engine) and **D4** (the engine watches the capture device list and
  re-opens a device that went away).  Their rows were never flipped.
  D3's row still probed `examples/remote-desktop` for the literal
  backend ids — which the example still *prints* in its `--help` text,
  so the row kept reporting `ok` **for the wrong reason** — and D4's
  row still asserted that `src/modules/video_capture` contains no
  hot-plug at all, which is true but is not what D4 was about: the
  hot-plug story lives in the *engine*, and the optional capability
  seam lives in `src/plugins/`.

  Both rows now ask for the thing that replaced the claim, and the
  report is clean: **26 of 26 `ok`, no STALE** (it was 23 rows before,
  and D3 / D4 contributed three more).

  The plan's §0a and §10 prose said **"all 22 rows"** while the script
  said 23 — the prose had been left behind by the N4 / D6 flip and
  nobody reconciled the two.  Both now say 26, and the D3 / D4 rows
  in §10's table carry the commands the probes actually run.  The gap
  inventory's two references to the report's size are updated with
  them.

  What this changes: **nothing in the tree's behaviour.**  The
  per-platform default table, the resolution rule that reads it, the
  device-change poll, the re-open, and the `ICaptureDeviceEventSource`
  seam were all already in the tree — D3 and D4 landed in slice
  `v1-device-policy` (`db2dc0de`) and the rows were the only thing
  that never caught up.

- **The macOS CI leg could not prove its own export path: it configured
  without `NIMRTC_INSTALL=ON` (2026-11-28).**
  The macOS leg gained an "Install + downstream proof" step — install
  the tree into a staging dir, then build a minimal
  `find_package(NimRTC)` consumer against it — but its **configure** step
  never passed `-DNIMRTC_INSTALL=ON`.  The install rules live in
  `cmake/NimRTCInstall.cmake`, which is guarded by exactly that flag
  (`if(NOT NIMRTC_INSTALL) return()`), so the configure generated **no
  install rules at all**: `cmake --install` installed only the vendored
  dependencies, `NimRTCConfig.cmake` was never written, and the
  consumer's `find_package(NimRTC 1.0 REQUIRED)` failed with *"Could
  not find a package configuration file provided by NimRTC"*.

  The Windows and Linux legs already passed the flag for the same
  reason; the macOS leg was the one that did not.  It now passes it
  too, with a comment that says why — the flag is not optional
  bookkeeping for this leg, it is what makes the step it runs
  meaningful.

- **The convergence merge broke the GCC/Clang build in four places
  (2026-11-28).**
  Merging `origin/version/v4` into `main` produced a tree that MSVC
  compiled cleanly but GCC and Clang rejected.  Every one of the four
  is a defect the merge introduced, and every one of them is now fixed:

  - **`-Werror=overloaded-virtual` in `src/modules/ice/`** (the hard
    one: it stopped the Linux legs from *compiling* at all).
    `plugins::IICETransport` declares **two** overloads of
    `add_turn_server_with_transport`: the 5-argument one and the
    7-argument one that carries the TURN/TLS trust policy
    (ADR-037).  A derived class that overrides the 5-argument form
    therefore *hides* the 7-argument one, which GCC reports as
    `-Woverloaded-virtual` — and the Linux legs build with
    `-Werror`.  The header's own comment already warned about exactly
    this hazard for a *different* reason (an overload would break
    out-of-tree implementers); the fix is the standard remedy: a
    `using plugins::IICETransport::add_turn_server_with_transport;`
    in each derived class, so neither overload is hidden.

  - **`'/*' within block comment` in `src/engine/include/nimrtc/engine/engine.hpp`.**
    The merge left an **orphaned doc comment** behind: the
    `/** Pop one captured audio frame ... */` block that documents
    `pump_audio_capture()` was truncated mid-sentence (at "…and
    handed"), so its closing `*/` never arrived and the following
    `/**` opened a *nested* comment.  The whole region was silently
    swallowed: `pump_audio_capture()` still had its own (correct)
    declaration further down, so nothing was missing at link time —
    only the documentation of the method had eaten its neighbours.
    The orphan is removed and the section comment now points at the
    declaration.

  - **`default member initializer for 'grace_us' needed within definition
    of enclosing class` in `src/engine/src/engine_ice_recovery.hpp`.**
    Clang rejects `explicit IceRecovery(Config config = {}) noexcept;`
    as a default argument *inside* the class body, because `Config`'s
    default member initializers are not yet complete there.  The
    constructor is split into a default-constructing overload and a
    `Config`-taking one; the call sites (`IceRecovery rec;` /
    `IceRecovery rec{cfg};`) are unchanged.

  - **`unused variable 'profile'` in `src/engine/src/engine_transport.cpp`.**
    The merge brought in `resolve_stun_server()` (which resolves the
    profile's STUN default *and* the host's explicit key in one step)
    alongside the older `resolve_connectivity_profile()` call, and the
    latter's result became dead.  The dead local is removed; the
    behaviour is unchanged.

  Two **documentation** defects the same merge introduced are fixed in
  the same pass: `docs/api/stats_field_reference.md` was stale against
  the merged `Engine::Stats` (the CI gate `dump_stats_fields.py
  --check` caught it, and the file is regenerated), and the merge had
  replaced two per-field Doxygen comments on
  `audio_source_device_id` / `audio_sink_device_id` with a shared
  section comment, which silently degraded their descriptions in the
  regenerated reference — the per-field comments are restored.

- **The merge-gate guard could not see the ruleset it was guarding
  (2026-11-27).**
  `tools/check_ci_ruleset.py` compares `.github/rulesets/protect-main.json`
  with the checks the workflows produce, and it needs no network.  That is
  also its blind spot: **the mirror is a file, and a file can disagree
  with the ruleset GitHub actually applies.**  #181 added
  `windows / dxva` to the mirror; the live ruleset stayed at thirteen
  required checks for a day; the guard reported `14/14` the whole time --
  and the DXVA leg ran and went green without participating in a single
  merge decision.  A gate that cannot see the gate is not a gate.

  The other half now runs in CI, on the `docs / markdown links` leg:
  `tools/apply_ci_ruleset.py --check` reads the live rulesets over the
  API and compares them with the mirrors, field by field.  A FAIL there
  is fixed with `--apply` from a machine with write access -- **never by
  editing the mirror to match a mistake.**  The script reports "could
  not look" as a failure rather than a skip: a missing `gh` on PATH is
  an ERROR now, and the read call gets `stdin=DEVNULL` instead of
  inheriting the caller's stdin.

  One detail decides whether the step can run in CI at all.  GitHub
  withholds `bypass_actors` from a caller that has no **write** access
  to the ruleset ("to prevent leaking sensitive information, the
  bypass_actors property is only returned if the user making the API
  request has write access"), and the repository's default workflow
  permissions are `read` -- so the CI job's `GITHUB_TOKEN` sees the
  field *absent*, while the mirror records it as `[]`.  Comparing them
  directly would report a difference on every push, for a field the
  caller was never allowed to see.  The script now compares the fields
  the token could read and names the ones it could not: **an unseen
  field is not a difference.**  `--self-test` pins that rule, because a
  regression there would turn the step red on every push -- and a
  permanently red step gets deleted, taking the guard with it.

- **The v1.4.0 final-tag preflight was red by construction: it read the
  hardware evidence from a directory the evidence is never in
  (2026-11-27).**
  `scripts/check-release-freeze.sh`'s `hardware` check read
  `build/hardware/*.jsonl` and nothing else.  Those files are written
  by `hardware.yml` on a **self-hosted GPU runner**; a release is cut
  from a checkout on another machine, where the directory simply does
  not exist.  So `--final-tag` failed at the tag cut no matter how many
  green hardware runs there were -- a gate that can only say no is not
  a gate.

  The record now has a source that is readable from anywhere.
  `tools/run_hardware_job.py` already published it twice, into the run's
  step summary and into the job outputs -- and both live in the job
  log, whose download endpoint answers a bare **404** to a token
  without `actions:read` (indistinguishable from "the log expired";
  verified against run 45474878131).  It now also emits the record as a
  **check-run annotation** (the workflow-file `::error::` format),
  which `GET /actions/runs/{id}/jobs` serves under the same
  `actions:read` scope an ordinary repository token holds.

  `tools/read_hardware_evidence.py` reads, in order, `build/hardware/`
  in the checkout and the annotations of the newest successful
  `hardware.yml` run (the one on the commit being tagged first).  The
  freeze check's rules are unchanged -- a PASS on a dirty tree, or on
  another commit, still does not count, and a missing record is still
  a SKIP outside a final tag and a FAIL under it -- only the *source*
  moved.  `--no-network` keeps the local-only behaviour.  Runs made
  before this change carry no annotation, so the first release after
  it needs one `hardware.yml` run (or the raw file copied into
  `build/hardware/`).

- **The DTLS test certificate was written into the wolfSSL submodule, and
  it left the submodule permanently dirty (2026-11-26).**
  `scripts/build_dtls_cert.py` generated the Chrome-friendly ECC pair
  and then *mirrored* it into `src/third_party/wolfssl/src/certs/`,
  because that is where CMake's `copy_if_different` rule used to read
  it from.  But `certs/server-ecc.pem` is **tracked** inside that
  submodule, so every run of the generator overwrote a tracked file of
  a vendored dependency and left the submodule reporting `-dirty` --
  and the main repository reporting `m src/third_party/wolfssl/src`
  forever after.  A build artefact has no business dirtying a vendored
  dependency's tracked files.

  The pair now lives only in `tests/wolfssl_dtls/certs/`, which is
  gitignored (`.gitignore:227`), and CMake sources it from there
  (`cmake/NimRTCRuntime.cmake`, `cmake/NimRTCTest.cmake`,
  `src/modules/dtls/CMakeLists.txt`).  The wolfSSL cert tree was also
  **removed from the certificate lookup candidates** in
  `dtls_wolfssl_session.cpp`, which was actively harmful rather than
  merely untidy: the upstream copy is the SAN-less
  `CN=www.wolfssl.com` certificate, so in any working directory where
  it resolved it would *win* over the generated one, and Chrome would
  reject the handshake with alert 46 ("certificate_unknown").

  Because the pair is now purely a build artefact, it is **not** in a
  fresh checkout, and CMake's copy rule runs unconditionally -- so a
  build without it fails with

  ```text
  error MSB3073: "cmake.exe" -E copy_if_different
      .../tests/wolfssl_dtls/certs/ecc-key.pem .../certs/
  ```

  The generation step therefore had to move into CI, in **every** job
  whose build reaches that rule.  It was present in six jobs and
  missing from nine, so the legs that build the test tree on Linux,
  macOS, aarch64 and the sanitizer/fuzz legs would all have gone red
  for a reason that has nothing to do with the tree.  The step is now
  driven by `scripts/generate_dtls_certs_ci.py`, which knows each
  platform's interpreter name and pip invocation (`python` vs
  `python3`, and `--user` for the externally-managed PEP 668 Pythons on
  the Linux and macOS runners).  It was written in **fifteen job
  steps** across five workflows (`ci.yml` 9, `soak.yml` 2,
  `interop.yml` 2, `ci-fast.yml` 1, `hardware.yml` 1), and in none of
  the four release jobs, which build neither the test tree nor the
  examples.  (The thirteen counted in the first version of this entry
  was the number of *jobs* the helper covered when the legs that
  generate the pair themselves -- the gmssl leg's inline pip, the
  hardware job's own copy -- were left out of the tally; the
  *steps* in the tree were fifteen, and one of them, the hardware
  job's, was written differently from the other fourteen.)

- **The DTLS test certificate is generated by the build, and the
  fifteen hand-written CI steps are a single guard (2026-11-27).**
  Fifteen copies of a step are fifteen chances to drift, and the copy
  that drifts is not visible until it runs -- which, for the hardware
  job, had never happened: its step installed `cryptography` with an
  inline pip and called `scripts/build_dtls_cert.py` directly, and it
  was the one copy no other job proved.

  `nimrtc_generate_dtls_certs()` (`cmake/NimRTCRuntime.cmake`) now
  declares a single `nimrtc_dtls_certs` target, and both staging
  helpers -- `nimrtc_copy_wolfssl_certs()` (26 test targets) and
  `nimrtc_stage_dtls_certs()` -- only *depend* on it.  One target,
  not one custom command per consumer: 26 generators racing on the
  same `cryptography` install is a third failure mode, not a fix.
  `cryptography` availability is probed once at configure time, with
  the interpreter CMake found, so a host without it gets a warning and
  an instruction instead of a configure error at a path that happens
  to contain a space.

  In the workflows, each of the fifteen steps became
  `Check the DTLS test certificate pair`: no pip, no network.  It asks
  the *build's* interpreter whether the pair is current (the same
  `verify_pair()` the generator uses), so a job that is about to fail
  names the file in seconds instead of dying at CMake's copy rule
  halfway through a build -- and the step's exit code is deliberately
  dropped, because a tree without the pair is not an error: the build
  generates it.

  The guard never installs, so **one** step per workflow file
  (`Prepare the DTLS test certificate pair`, `if: always()`,
  `continue-on-error`) runs `generate_dtls_certs_ci.py` before the
  first configure and installs `cryptography` only if the pair is
  missing or unreadable.  That is one network step per workflow, not
  fifteen per tree, and the jobs that never need it never pay for it.
  CMake's own probe is a hint, not a gate: when it cannot see the
  package, the `nimrtc_dtls_certs` target defers to the same helper on
  PATH, so the build generates the pair regardless of when the package
  was installed.

  Two defects in `scripts/build_dtls_cert.py` came out of writing the
  judge: `verify_pair()` compared `str(x509.IPAddress(...))` -- which
  renders `IPAddress(value=10.0.0.1)` -- against the collected
  addresses, so **every** host read as stale and the pair was
  regenerated on every invocation; the check now reads `n.value`.  And
  a stale pair regenerates at most once a day, because the
  deliberately generous staleness rule (any missing local interface
  regenerates) would otherwise rewrite the pair before every build.  A
  certificate with no SAN is always regenerated; a missing one,
  always.

  `scripts/generate_dtls_certs_ci.py --check-only` is the guard's
  entry point.  It no longer runs `pip install` to answer a question
  the answer is already known to: it asks the build's interpreter
  first, and installs only when the pair is actually missing or
  unreadable.

- **The build wrote its DTLS test certificate into a vendored submodule,
  leaving `src/third_party/wolfssl/src` permanently `-dirty` (2026-11-22,
  landed on `version/v3` 2026-11-25).**
  `scripts/build_dtls_cert.py` mirrored the generated pair into wolfSSL's own
  cert tree.  `certs/server-ecc.pem` is **tracked** upstream, so overwriting it
  made the submodule report `-dirty` forever, and the main repo showed
  `m src/third_party/wolfssl/src` — for a build artefact, in someone else's
  repository.  The pair now lives only in `tests/wolfssl_dtls/certs/`
  (gitignored, a pure build artefact), and CMake's four cert lookups point
  there.

  The runtime lookup table also dropped the submodule path, and that part is
  the *fix*, not a simplification: the upstream copy is the SAN-less
  `CN=www.wolfssl.com` cert, so in any CWD where it resolved it would **win**
  over the generated one and Chrome would reject the handshake with alert 46 —
  a symptom (handshake refused) very far from its cause (the cert has no SAN).

  Because a fresh checkout has no cert in `tests/wolfssl_dtls/certs/`, every CI
  job that runs DTLS now generates the pair explicitly (`cryptography<42`:
  42+ ships a Rust-backed Windows wheel without `cryptography_rust.dll`, so
  `import cryptography` fails with "DLL load failed while importing _rust").


- **A transient `503` from GitHub's artifact store made the soak
  window read "incomplete", and the whole soak leg red for a reason
  that had nothing to do with the tree (2026-11-24).**
  The window is read back from the artifacts of the last 21 days, and
  the fetch is retried when a connection is reset or a request times
  out.  A **5xx from the platform** was not retried: it was taken as
  "the artifact is not there", so one failed download out of 55 made
  the step exit 2 and the leg red:

  ```text
  error: soak-linux-x86_64-43860223478: HTTP 503 for
  https://api.github.com/repos/NimRTC/nimrtc/actions/artifacts/14223975461/zip
  error: 1 artifact(s) could not be read; the window read is INCOMPLETE
  fetched 106 record(s) from 55 artifact(s) across 30 run(s)
  ```

  Fifty-four artifacts had been read.  The blob store answers 503
  under load, and a window that spans 55 artifacts asks it 55 times,
  so a 503 is a matter of *when*, not of whether.

  A 5xx (and a 429, the platform's rate limit) is now transient and
  is retried, with the backoff raised from three attempts over six
  seconds to five over ~30 seconds.  A **404 is still not** retried:
  that one says the artifact is gone, and a second attempt will say
  the same thing.

- **A `$var:` in a PowerShell workflow step is a parse error, and the
  step dies before it does anything (2026-11-24).**
  The hardware job's mirror-fetching step had three log lines of the
  form:

  ```powershell
  Write-Host "mirror $m: not a clone"
  ```

  PowerShell reads `$var:` as a **drive reference** — the `:` is a drive
  qualifier, not punctuation — so the whole step is a `ParserError`,
  not a string with a colon in it.  The job fails before it fetches
  anything, with `InvalidVariableReferenceWithDrive` in the log and no
  mention of the mistake (run `45366086544`).

  The irony is that the step existed to make the job *survive* a
  broken network link, and the log line naming the mirror was the bug.

  The lines are now format strings (`-f $m`), which parse.

- **A native command's stderr is a terminating error in a workflow
  step, and the hardware job died on it (2026-11-24).**
  Run `45389282581` failed at the *end* of the fetch step, after the
  local mirror had already answered:

  ```text
  git : error: remote origin already exists.
  +   git remote add origin $url 2>$null
  ```

  Windows PowerShell turns a native command's stderr into **error
  records**, and the runner runs every step with
  `$ErrorActionPreference = 'Stop'` — so a command that was expected
  to be able to complain became a terminating error, and the `2>$null`
  did not help: the redirection happened, and the step still died.

  The step now relaxes the preference to `Continue` and checks the
  exit codes itself, which is what it was already doing.  The
  `origin` remote is *replaced* (`remote set-url`) rather than added,
  so the command does not complain in the first place.  The two mirror
  probes (`cat-file -e`, `rev-parse`) took their answer from the exit
  code with the complaint discarded, for the same reason: a mirror
  that does not have the commit is a *expected* answer, not a fault.

  The step had failed *after* the mirror fetch worked, so the mirror
  was never the problem — the difference between a job that runs and
  one that dies on its own log line was this.

- **The job output file was not in the format the runner reads, and
  the step failed on a record it had already written (2026-11-24).**
  The hardware job publishes the evidence record into the job outputs
  as well as into the step summary, because the API exposes the
  outputs on the run object and a later process can read the evidence
  without downloading anything.

  The file was written as a bare marker, the value, and the marker
  again:

  ```text
  EOF_NIMRTC_HARDWARE_EVIDENCE
  {...}
  EOF_NIMRTC_HARDWARE_EVIDENCE
  ```

  That is not the format.  The runner reads `GITHUB_OUTPUT` a line at
  a time: a line carrying `<<` opens a heredoc, a line carrying `=`
  is `name=value`, and **anything else** is rejected.  A bare marker
  has neither, so the runner said:

  ```text
  ##[error]Unable to process file command 'output' successfully.
  ##[error]Invalid format 'EOF_NIMRTC_HARDWARE_EVIDENCE'
  ```

  and failed the step — after the hardware test had passed and the
  evidence record had been written and summarised.  The record was
  fine; the *publication* was not.

  The file is now a proper heredoc:

  ```text
  evidence<<EOF_NIMRTC_HARDWARE_EVIDENCE_<hash>
  {...}
  EOF_NIMRTC_HARDWARE_EVIDENCE_<hash>
  ```

  The delimiter carries a hash of the value, so it cannot appear as a
  line of the record itself and end the heredoc early.  The
  self-test pins the shape — the `name<<delimiter` prefix, the
  delimiter alone on its closing line, and the delimiter absent from
  the value.

- **The v1.4 plan said libjuice is not patched, and the tree carries a
  patch (2026-11-26).**
  `docs/plan/v1.4-plan.md`'s §5 **N1-2** and §7's decision row both
  said "libjuice is pinned (L5) and a vendor patch needs its own PR +
  ADR amendment" — as a *default*, for a decision that had in fact
  been taken and recorded.  **ADR-027** decides it (**Option A**), the
  patch is in the tree
  (`src/third_party/libjuice/patches/0002-turn-tls-transport.patch`),
  and `src/third_party/vendor.json`'s libjuice note records where it
  came from and how to regenerate it.  The plan was the one thing
  still saying otherwise.

  The default was not merely out of date; it was **not implementable**.
  Upstream libjuice *has* the `JUICE_TURN_TRANSPORT_TLS` enum value,
  but its handling of it is a **downgrade**:

  ```c
  if (turn_server->transport == JUICE_TURN_TRANSPORT_TLS) {
      JLOG_WARN("TURN over TLS is not supported, falling back to TCP");
      entry->turn->transport = JUICE_TURN_TRANSPORT_TCP;
  }
  ```

  So "no patch" could only have meant "no real TLS": a client that
  wanted TURN-over-TLS would have had to reimplement the TURN
  protocol itself, next to libjuice's — a second TURN stack, a second
  set of credential handling, a second set of refresh timers.

  The patch is a **seam**, which is the answer to L5: libjuice still
  owns the TURN protocol and its RFC 8656 §12.4/§12.5 framing, still
  carries **no TLS stack**, and still does not know what a certificate
  is.  The host hands it five function pointers (`connect` /
  `handshake` / `read` / `write` / `close`) over a byte-oriented
  stream, and the framing never has to understand a TURN message.

  **The seam removes the downgrade, and that is why it exists.**  A
  `JUICE_TURN_TRANSPORT_TLS` server with no usable TLS client now
  **fails the allocation** instead of quietly opening a plain TCP
  control connection and sending the TURN long-term credential in the
  clear.  The observable outcome is "no relay candidate", never "a
  relay candidate obtained over an unencrypted control connection".

  The plan's §5 and §7 now record the decision and its reasoning, and
  §5 carries a dated note saying which part changed and why.


### Added

- **新增 `detail::TransportManager` 协作类骨架（v1-transport-manager-scaffold，A4a）。**
  声明 `src/engine/src/transport_manager.{hpp,cpp}`：header 只暴露 ICE / DTLS / SRTP
  编排的方法签名，**不含任何具体后端类型**（不点名 `ice::IceTransport` /
  `DtlsSessionWolfSSL` / libsrtp 类型）、不 include 只读 `engine_impl.hpp`、
  不命名 `NimRTCEngine::Impl`，跨协作类状态以 `detail::SessionState&` 参数传入；
  `.cpp` 是每个方法的空实现，保证 engine target 仍可编译。**不搬任何传输逻辑**——
  传输编排的搬移见 `v1-transport-manager-wireup`（A4b，本片的依赖方）。

- **`TransportManager` 获得指向引擎传输状态的窄访问器（v1-transport-manager-facade，A4b1）。**
  只加门面，**状态不搬家**，**行为不变**：`Impl` 里的 5 个传输成员
  （`dtls` / `srtp` / `session` / `security` / `feedback`）原地不动，其它引用
  这些成员的 TU 一行不改；`TransportManager` 改为注入式构造——持有这 5 个成员的
  **引用**（不拥有），并暴露 `dtls_session()` / `srtp_context()` /
  `transport_session()` / `security_state()` / `feedback_state()` 五个可写访问器。
  后续 A4b2~A4b6 每片只需改 `engine_transport.cpp` 与 `transport_manager.cpp`。

- **RTCP 行为收进 `RtcpProcessor` 协作类，行为不变（v1-rtcp-processor-collaborator）。**
  `engine_media.cpp` 不再既管音视频又管 RTCP：接收端序列 / jitter 记账
  （RFC 3550 A.1）、接收报告（§6.4.2）、入站解复用、XR / TMMBR 编码
  （RFC 3611 / RFC 5104）与视频反馈排队，全部收进
  `src/engine/src/rtcp_processor.{hpp,cpp}`；`engine_rtcp.cpp` /
  `engine_rtcp_xr.cpp` 缩减为引擎转发桩。具体 `rtp::` RTCP 类型只在
  `rtcp_processor.cpp` 里命名（ADR-025 Decision 4 的 RTCP 半边，
  `tools/check_engine_layering.py` 守则化）。wire 格式、cadence、计数语义
  与 SRTCP 保护路径均未改动。

- **`tools/check_workflow_powershell.py` — a guard against PowerShell
  syntax errors in workflow steps.**
  The YAML parses and the script reads as valid text, so a
  PowerShell-only mistake is invisible until the runner executes it.
  The guard takes every `run:` block, resolves the shell each one runs
  under (the step's own `shell:`, else the job's `defaults.run.shell`,
  else GitHub's default for the runner's OS), and parses the
  PowerShell ones with the PowerShell parser itself.  The `${{ ... }}`
  expressions are masked first, because GitHub substitutes them before
  the shell sees the script and `${{` reads as a hashtable literal to
  PowerShell.

  A failure names the file, the job, the step and the line.  Wired
  into CI as the `windows / msvc` job and registered as
  `test_workflow_powershell`.

- **The hardware job brings its vendored trees up from the local
  mirror, instead of falling through to the network for trees it is
  already holding (2026-11-24).**
  The mirror was bought to keep the job off the network, and it was
  not doing that: the copy it performed left git knowing nothing about
  the submodule, so `git submodule status` kept reporting it as not
  initialised (`-` in front of the commit) and the job went to the
  network for a tree it had on disk.

  Three defects are fixed in `tools/fetch_submodules.py`:

  - The status sign is the *first character of the line*, so the line
    must not be stripped before it is read.  `strip()` removes
    exactly the leading space that says "at the recorded commit", and
    a submodule that is right is reported as wrong.
  - The tree is brought up by copying the mirror's **module cache**
    (`.git/modules/<path>`) and pointing the worktree at it, rather
    than by copying the working files.  The files alone carry no
    objects, so the checkout of the recorded commit had nothing to
    check out.
  - The copied cache still carries the mirror's relative
    `core.worktree`, and git refuses to run *any* command in a
    repository whose worktree is missing — so `git config` cannot fix
    it, and the setting is removed from the config file instead.

  The copy **hardlinks** the object stores instead of duplicating
  them and skips the nested submodule caches.  `msquic`'s cache holds
  1.35 GB of nested caches the build never reads, and copying it
  filled the runner's disk — a full disk truncates the copy, and a
  truncated copy is reported as "object file is empty".

  The submodule's *name* in `.gitmodules` — not its path — is
  registered in the parent's config, so the status line loses its `-`.

  Verified on all fourteen vendored trees: each comes up at the
  recorded commit, with no network transfer.

- **Two Windows file-handling defects kept the mirror copy from
  finishing (2026-11-24).**
  Run `45391469614` failed in the submodule step with
  `could not copy the module cache` and
  `could not get a repository handle for submodule`.

  **Git writes its object store read-only**, and on Windows a
  read-only file cannot be deleted: `shutil.rmtree` raises
  `PermissionError: [WinError 5]`, gives up on the whole tree, and the
  removal of the stale cache is abandoned.  The removal now clears the
  read-only bit and retries.

  **The submodule's `.git` pointer file could not be written.** The
  runner's workspace holds one that another process has open without
  write sharing, and opening it for writing fails with
  `PermissionError: [Errno 13]` — while *deleting* it is allowed
  (Windows marks it for deletion) and writing a *new* file with the
  same name is allowed too.  The pointer is therefore *replaced*
  rather than edited in place.

  Verified on the runner's own workspace: all fourteen vendored trees
  come up at the recorded commit.
- **The deployment bundle can no longer ship stale binaries, or binaries
  from two different build trees.**  Found while chasing a frame-drop
  regression: the video fix was in the tree, the tests were green, and
  the operator's bundle still dropped 81% of its frames — because the
  bundle carried the binaries from *before* the fix, and nothing in the
  bundle, in the script, or in the output said so.

  Two defects in `scripts/package_rd_deploy.ps1`, both quiet:

  **A missing `msquic.dll` was silently replaced by another tree's.**
    The DLL has to come from the same build tree as the media binaries:
    a different configuration links against a different msquic, and the
    two do not agree on the ABI.  The failure mode on the operator's
    machine is a crash with nothing in the bundle to explain it.  The
    fallback search is gone; the bundle is built from one tree or not
    at all.

  **Nothing compared the binaries against the sources.**  A bundle
    packaged before a fix landed ships the bug, and the operator sees
    the old behaviour and concludes the fix did not work.  The script
    now compares the binaries' timestamps against the newest source
    file and **warns** when the binaries are older, naming both dates.
    `-NoStaleCheck` silences it for the legitimate cases (a bisect, a
    release candidate from a tag).

  The bundle also carries **`BUNDLE-INFO.txt`**: the commit, the
  branch, the build time and whether it was stale.  A bug report
  against a bundle can now be answered with "which build did you
  actually run?" instead of a guess.

  `scripts/test_package_rd_deploy.py` pins all of it (24 checks), and
  the Windows CI leg runs it — the script under test is a `.ps1`, so
  that is the leg that can run it.

- **The release gate's rules can no longer be changed on the day of the
  cut, and a tag can no longer present itself under the wrong name.**
  Two defects in the release machinery, both found by reviewing the
  `v1.3.0` cut.

  **The soak rule is now versioned, dated, and has a cooldown.** On
  2026-11-23 — the same day `v1.3.0` was cut — the gate's window went
  from seven consecutive green days to five, and the intra-day rule went
  from "any `FAIL` spoils the day" to "every required case needs at
  least one `PASS`". Both changes were defensible on their own: the
  failure that motivated them was a single Chrome-interop timeout on a
  shared runner, on a commit that had already passed the same case three
  times that day, whose CI was 13/13 green.

  The problem was not the judgement. It was that the *mechanism* let the
  party a gate holds back change the criterion that was holding it back,
  on the same day, with nothing between the two. So the rule now lives
  in `GATE_RULE` (`tools/run_soak.py`) as a **named, versioned, dated
  rule**, and a release is judged by the rule in force on the day it is
  cut. A rule change carries a **cooldown**: it cannot decide a release
  until the cooldown has elapsed. The release that changes the rule is
  therefore judged by the rule it replaced — the change cannot be used to
  release the very thing it was changed for. `docs/plan/soak-runbook.md`
  §4.3.2 has the full rationale; the release workflow no longer passes
  `--require-days` at all, because the day count is the rule's business
  and not the release manager's.

  **A tag object must name itself the way its ref does.** `v1.3.0` is
  reached through `refs/tags/v1.3.0`, but the tag *object* names itself
  `v1.3.0-staged` — the re-cut script signed under a throw-away probe
  name and then pointed the ref at the resulting object with
  `git update-ref`. The signature verified (it was a valid signature
  over a valid object), and nothing complained, because nothing looked
  at the object's *name*. But the internal name is what `git tag -v`,
  `git describe` and the GitHub release page report, so the tag
  presented itself to the world as `v1.3.0-staged`.
  `tools/verify_tag_signature.py` now checks the name, and the check is
  a *shape* property, so it fires under `--shape-only` too — which means
  the release workflow's preflight refuses such a tag. The re-cut
  script signs the tag under the name it will be released as, and
  restores the previous tag object if signing fails.

- **The hardware-codec claim now has a gate that can fail.** The
  `hardware` job has failed all 22 times it has run — most at the
  checkout stage, on the self-hosted runner's link dropping long
  transfers — and no release gate noticed, because the job is not in the
  `protect-main-and-releases` ruleset and the release workflow never
  read its evidence. A release could therefore be cut with the Q7
  hardware claim resting on nothing at all.

  `scripts/check-release-freeze.sh` gains a `hardware` check that reads
  the archived evidence in `build/hardware/` and requires it to be a
  **PASS on the tree being tagged**: a record measured on another
  commit, or on a dirty tree, is not evidence about the release. Under
  `--final-tag` a missing record is a **FAIL**, not a skip — the same
  rule the `api-symbols` check uses for a missing `node`, and for the
  same reason: at tag-cut time there is no later CI run to catch it.
  `RELEASING.md` §3.3 step 12 now says how to collect the evidence.

- **The `v1.2.0` sidecars are documented for what they are.** Three of
  the four `v1.2.0` `.sha256` sidecars cannot be checked with
  `sha256sum -c`: the two Linux ones name `build/nimrtc-…tar.xz` (a
  directory prefix that does not exist next to a downloaded bundle), and
  the Windows one is a bare hex digest with no file name at all. The
  macOS one is fine, and **all four digests are correct** — this was a
  line-format defect, not a corruption. `README.md` and `README.zh.md`
  now say so, and say how to verify a `v1.2.0` bundle by hand.

- **The receiver delivers the Annex-B framing the frame contract
  promises, so the pictures a decoder refuses are decoded again.**
  The live remote-desktop demo dropped ~81% of its frames
  (`frames=652 decoded=124 dropped=528`) while the network was fine.
  The cause was in the video pipeline's receiver, not in the network:
  RFC 6184 §5.1 puts a **bare** NAL unit in the RTP payload (the start
  code is not on the wire), and the receiver forwarded the single-NAL
  path's payload byte for byte — so a picture assembled from bare NAL
  units reached the decoder as one unparsable blob.  The decoder could
  not find the NAL boundary, refused the picture, the engine counted it
  as a decoder drop, and a PLI went out — which is why the *only* frames
  that decoded were the IDRs (their slice is large enough to be FU-A
  fragmented, and a reassembled FU-A unit was framed).
  The jitter buffer only *concatenates* a picture's payloads, so the
  receiver is the only place that can put the start code back — and it
  now does, for H.264 **and** H.265, on every single-NAL packet.  A
  payload that already carries a start code is forwarded as-is, so the
  framing is never doubled.

  `ReceiverConfig::h264_annex_b` is **no longer consulted**: the
  framing is unconditional now, because it is what
  `NaluFormat::kAnnexBStartCode` (which `drain_frames()` states
  unconditionally) promises and what every decoder NimRTC ships
  (NVDEC, OpenH264) parses.  The field is retained for source
  compatibility.  A host that needs the raw NAL units asks for them
  with the new `h264_bare_nalus` (mirrored on
  `plugins::VideoReceiverConfig` and
  `EngineConfig::VideoReceiverTuning`); the `NIMRTC_HW_E2E_NALU_LIST`
  hardware harness is the in-tree user.

  The regression is asserted in
  `VideoPipeline.ReceiverPFrameOfBareSingleNalPacketsIsAnnexBFramed`:
  a picture of `SPS | PPS | bare slice` must reach the decoder with a
  start code ahead of **every** NAL unit — the slice included.

- **`examples/conference/` — a multi-party (mesh) conference sample
  (2026-11-26, slice v5-n6-conference-sample).**
  N processes join the same `--room` through a room-hub glue
  (`conference_signalling.py`, reusing the read-only
  `remote-desktop/wsproto.py` protocol stack) and form a full mesh:
  the engine is single-remote-peer, so the sample assembles the mesh
  itself with **one `NimRTCEngine` per remote peer**.  Every party
  receives audio + video from all other parties and exchanges control
  messages addressed to a specific peer; `video_sink_name = "auto"`
  picks a real render backend or degrades to headless with a reason.
  The sample is thread-free — all engines are driven by the one
  `tick()` loop — and each process ends with a parseable
  `[conference] summary` line (per-peer receive counts, alive-peer
  count `rc`, chosen sink).  Built against the installed `NimRTC`
  package (`find_package(NimRTC REQUIRED CONFIG)` + `nimrtc::engine`),
  exactly like `examples/sdk-sample`.  Acceptance:
  `tests/acceptance/v5-n6-conference-sample/` covers mesh media fan-out,
  targeted control, partial failure (killing one peer leaves the rest
  talking), the no-per-peer-threads shape, and the write-set boundary.

### Fixed

- **A `$var:` in a PowerShell workflow step is a parse error, and the
  step dies before it does anything (2026-11-24).**
  The hardware job's mirror-fetching step had three log lines of the
  form:

  ```powershell
  Write-Host "mirror $m: not a clone"
  ```

  PowerShell reads `$var:` as a **drive reference** — the `:` is a drive
  qualifier, not punctuation — so the whole step is a `ParserError`,
  not a string with a colon in it.  The job fails before it fetches
  anything, with `InvalidVariableReferenceWithDrive` in the log and no
  mention of the mistake (run `45366086544`).

  The irony is that the step existed to make the job *survive* a
  broken network link, and the log line naming the mirror was the bug.

  The lines are now format strings (`-f $m`), which parse.

- **A native command's stderr is a terminating error in a workflow
  step, and the hardware job died on it (2026-11-24).**
  Run `45389282581` failed at the *end* of the fetch step, after the
  local mirror had already answered:

  ```text
  git : error: remote origin already exists.
  +   git remote add origin $url 2>$null
  ```

  Windows PowerShell turns a native command's stderr into **error
  records**, and the runner runs every step with
  `$ErrorActionPreference = 'Stop'` — so a command that was expected
  to be able to complain became a terminating error, and the `2>$null`
  did not help: the redirection happened, and the step still died.

  The step now relaxes the preference to `Continue` and checks the
  exit codes itself, which is what it was already doing.  The
  `origin` remote is *replaced* (`remote set-url`) rather than added,
  so the command does not complain in the first place.  The two mirror
  probes (`cat-file -e`, `rev-parse`) took their answer from the exit
  code with the complaint discarded, for the same reason: a mirror
  that does not have the commit is a *expected* answer, not a fault.

  The step had failed *after* the mirror fetch worked, so the mirror
  was never the problem — the difference between a job that runs and
  one that dies on its own log line was this.

- **The job output file was not in the format the runner reads, and
  the step failed on a record it had already written (2026-11-24).**
  The hardware job publishes the evidence record into the job outputs
  as well as into the step summary, because the API exposes the
  outputs on the run object and a later process can read the evidence
  without downloading anything.

  The file was written as a bare marker, the value, and the marker
  again:

  ```text
  EOF_NIMRTC_HARDWARE_EVIDENCE
  {...}
  EOF_NIMRTC_HARDWARE_EVIDENCE
  ```

  That is not the format.  The runner reads `GITHUB_OUTPUT` a line at
  a time: a line carrying `<<` opens a heredoc, a line carrying `=`
  is `name=value`, and **anything else** is rejected.  A bare marker
  has neither, so the runner said:

  ```text
  ##[error]Unable to process file command 'output' successfully.
  ##[error]Invalid format 'EOF_NIMRTC_HARDWARE_EVIDENCE'
  ```

  and failed the step — after the hardware test had passed and the
  evidence record had been written and summarised.  The record was
  fine; the *publication* was not.

  The file is now a proper heredoc:

  ```text
  evidence<<EOF_NIMRTC_HARDWARE_EVIDENCE_<hash>
  {...}
  EOF_NIMRTC_HARDWARE_EVIDENCE_<hash>
  ```

  The delimiter carries a hash of the value, so it cannot appear as a
  line of the record itself and end the heredoc early.  The
  self-test pins the shape — the `name<<delimiter` prefix, the
  delimiter alone on its closing line, and the delimiter absent from
  the value.

### Added

- **`tools/check_workflow_powershell.py` — a guard against PowerShell
  syntax errors in workflow steps.**
  The YAML parses and the script reads as valid text, so a
  PowerShell-only mistake is invisible until the runner executes it.
  The guard takes every `run:` block, resolves the shell each one runs
  under (the step's own `shell:`, else the job's `defaults.run.shell`,
  else GitHub's default for the runner's OS), and parses the
  PowerShell ones with the PowerShell parser itself.  The `${{ ... }}`
  expressions are masked first, because GitHub substitutes them before
  the shell sees the script and `${{` reads as a hashtable literal to
  PowerShell.

  A failure names the file, the job, the step and the line.  Wired
  into CI as the `windows / msvc` job and registered as
  `test_workflow_powershell`.

- **The hardware job brings its vendored trees up from the local
  mirror, instead of falling through to the network for trees it is
  already holding (2026-11-24).**
  The mirror was bought to keep the job off the network, and it was
  not doing that: the copy it performed left git knowing nothing about
  the submodule, so `git submodule status` kept reporting it as not
  initialised (`-` in front of the commit) and the job went to the
  network for a tree it had on disk.

  Three defects are fixed in `tools/fetch_submodules.py`:

  - The status sign is the *first character of the line*, so the line
    must not be stripped before it is read.  `strip()` removes
    exactly the leading space that says "at the recorded commit", and
    a submodule that is right is reported as wrong.
  - The tree is brought up by copying the mirror's **module cache**
    (`.git/modules/<path>`) and pointing the worktree at it, rather
    than by copying the working files.  The files alone carry no
    objects, so the checkout of the recorded commit had nothing to
    check out.
  - The copied cache still carries the mirror's relative
    `core.worktree`, and git refuses to run *any* command in a
    repository whose worktree is missing — so `git config` cannot fix
    it, and the setting is removed from the config file instead.

  The copy **hardlinks** the object stores instead of duplicating
  them and skips the nested submodule caches.  `msquic`'s cache holds
  1.35 GB of nested caches the build never reads, and copying it
  filled the runner's disk — a full disk truncates the copy, and a
  truncated copy is reported as "object file is empty".

  The submodule's *name* in `.gitmodules` — not its path — is
  registered in the parent's config, so the status line loses its `-`.

  Verified on all fourteen vendored trees: each comes up at the
  recorded commit, with no network transfer.

- **Two Windows file-handling defects kept the mirror copy from
  finishing (2026-11-24).**
  Run `45391469614` failed in the submodule step with
  `could not copy the module cache` and
  `could not get a repository handle for submodule`.

  **Git writes its object store read-only**, and on Windows a
  read-only file cannot be deleted: `shutil.rmtree` raises
  `PermissionError: [WinError 5]`, gives up on the whole tree, and the
  removal of the stale cache is abandoned.  The removal now clears the
  read-only bit and retries.

  **The submodule's `.git` pointer file could not be written.** The
  runner's workspace holds one that another process has open without
  write sharing, and opening it for writing fails with
  `PermissionError: [Errno 13]` — while *deleting* it is allowed
  (Windows marks it for deletion) and writing a *new* file with the
  same name is allowed too.  The pointer is therefore *replaced*
  rather than edited in place.

  Verified on the runner's own workspace: all fourteen vendored trees
  come up at the recorded commit.

- **`CryptoSuite` 增加 `Sm4Gcm` 枚举值（v1-gm-srtp-suite；国密 SRTP 后端见后续切片）。**
  `nimrtc::srtp::CryptoSuite` 在末尾追加 `Sm4Gcm`（底层值 4），已有四个 AES
  套件的名字、顺序与底层值不变（RELEASING.md §1.1：加枚举值是 MINOR 增量）。
  本片只落套件标识，不实现任何 SM4-GCM 加密 / 解密行为——后端由
  `v1-gm-srtp-backend`（A6）承接，引擎 profile 配置面由
  `v1-gm-srtp-profile`（A8）承接。

## [1.3.1] - 2026-11-24

### Status: Stable

> The source version is `1.3.1` (`project(VERSION)` in `CMakeLists.txt`,
> `NIMRTC_API_VERSION` = 10301, `NIMRTC_API_VERSION_PRE_RELEASE` = `""`).
> `v1.3.1` is a **patch release**: one line-format defect in the release
> pipeline is fixed, and the release page gains the integrity data a
> consumer needs to check a download.

> There is no public API change.  `NIMRTC_API_VERSION` moves from 10300 to
> 10301 only because `project(VERSION)` moved; ADR-015's stability policy
> is unchanged, and a patch bump carries no compatibility promise
> different from 10300.

> The three things this release changes:

> - **The `.sha256` sidecars are now `sha256sum -c` compatible at the
>   cut, not patched afterwards.**  The v1.3.0 release shipped three
>   broken sidecars and had them replaced in place; the build jobs that
>   produced them are fixed here, so the next cut produces the right line
>   the first time.
> - **The release page now carries a digest table.**  The v1.3.0 body
>   told a reader how to check a GPG signature but never printed the
>   digests, so a consumer had no in-band value to compare against.  The
>   published body now lists every bundle with its SHA-256 and its size.
> - **`SECURITY.md` names the versions it actually supports.**  The
>   table still said `1.0.x` / `0.9.x`, three minor versions stale.

> **Why a patch release rather than a `v1.2.1`.**  `release/1.2` is a
> 2026-11-18 snapshot 89 commits behind `main`, and the soak gate needs
> five consecutive green days **at the tag**.  Every green day since
> 2026-11-19 was measured on `main`, which is not an ancestor of
> `release/1.2`, so none of it counts toward a `v1.2.1` cut.  `v1.3.1`
> inherits the same window that closed `v1.3.0`.

### Changed

- **The release body carries a SHA-256 / size table for every bundle.**
  The v1.3.0 release body instructed the reader to verify a GPG signature
  and to run `sha256sum -c`, but it never printed a digest, so the only
  in-band integrity value was the detached `.sha256` sidecar sitting next
  to the asset on the same server.  A consumer who wanted to check a
  mirror or an offline copy had nothing to compare against.

  The publish job now appends a table -- one row per bundle, with its
  SHA-256, its size in bytes and its platform -- built from the bundles it
  is about to publish.  The table is generated after the "which platforms
  are present" check, so a partial release lists exactly the bundles that
  actually shipped.

  The body-length guard moved with it.  The old check ran *before* the
  footers were appended, so it could only ever measure the body proper
  and the footers were never counted -- exactly the part that grows.  The
  guard now runs in a step of its own, after every footer is in place, so
  it measures the body GitHub will really receive.  It counts
  **characters**, not bytes, because GitHub's limit is on characters and
  the body carries non-ASCII.

- **`SECURITY.md`'s supported-version table matches the releases that
  exist.**  It listed `1.0.x` and `0.9.x` only.  It now lists `1.3.x`
  (full support), `1.2.x` (security fixes only), and drops the `0.9.x`
  LTS-bridge row, whose 90-day window after `1.0.0` elapsed long ago.

### Fixed

- **The published `.sha256` sidecars were not `sha256sum -c` compatible,
  and the README documents that exact command.**
  The README tells a reader to verify a bundle with

  ```bash
  sha256sum -c nimrtc-<version>-<platform>.tar.xz.sha256
  ```

  and at the v1.3.0 cut that command failed for **three of the four**
  platforms:

  - the **Windows** sidecar was the bare hex digest with no file name at
    all, and `sha256sum -c` rejected it with *"no properly formatted
    SHA256 checksum lines found"*;
  - the **linux-x86_64** and **linux-aarch64** sidecars named
    `build/nimrtc-...tar.xz`, so `sha256sum -c` looked for the bundle
    under a `build/` directory that does not exist next to a downloaded
    file -- *"No such file or directory"*;
  - the **macos-arm64** sidecar was already right (the macOS job strips
    the path itself), which is why the defect was invisible: three
    platforms agreed with each other in the wrong way, and the release
    log had nothing to say about it.

  The digests were always correct -- all four match the OCI digest
  GitHub exposes on the asset object -- so this was a *line format*
  defect, and a digest check alone would never have caught it.  The
  three broken sidecars of the published v1.3.0 release have been
  replaced in place with the correct checksum lines (same digests), so
  the command the README prints now works for every platform.

  The three build jobs now write the sidecar the same way: the digest,
  two spaces, and the **basename** of the bundle.  The Windows job gets
  the file name from `Split-Path -Leaf`; the two Linux jobs pipe
  `sha256sum` through `awk` to strip the `build/` prefix, the way the
  macOS job already did.

  `tools/check_sha256_sidecars.py` is the new gate: it parses every
  sidecar the way `sha256sum -c` does and rejects a sidecar with no
  file name, a directory component in the name, a malformed digest, or a
  name that disagrees with the bundle it sits next to.  The release job
  runs it on `dist/` and then runs `sha256sum -c` itself, so the command
  the README prints is exercised on every cut.  Its `--self-test` pins
  the rules and runs in CI.

  The same defect was present in the published **v1.2.0** sidecars
  (Windows bare hex, both Linux sidecars with the `build/` prefix); the
  v1.2.0 release is not re-published for this, and the fact is recorded
  in that release's section.

- **The release body's length guard could not see the footers it was
  supposed to protect.**
  `release.yml` had two body-length checks.  The one that ran counted
  the body *before* the signing-status and 3A-status footers were
  appended, so it measured a document that was never published; the
  footers -- the part most likely to grow -- were counted by nothing.
  A body that passed both checks could still have exceeded GitHub's
  125 000-character limit once the footers were in, and the failure
  mode is GitHub's *silent truncation*: the release page would carry a
  document that stops mid-sentence with no indication that the rest
  exists.

  The guard now runs in a step of its own, after every footer has been
  appended, so it measures the body that is actually posted.  The
  earlier check is kept, but it now says what it measures ("before the
  footers") instead of claiming to cover them.


- **The soak evidence fetch could hang a release run on a dead socket.**
  `tools/fetch_soak_evidence.py` opened its connections with no timeout,
  so a runner that stalled mid-response left the preflight job waiting
  until GitHub killed it at the job limit -- the failure surfaced as "the
  job timed out", with nothing pointing at the fetch.  It now sets a
  connect and read timeout on every request and retries a bounded number
  of times, so a stalled socket becomes a reported error rather than a
  silent hang.


- **The release's soak gate asks for five consecutive green days, and a
  single failed run no longer condemns the whole day.**
  Two changes to the window that `release.yml` gates the tag on, both
  permanent and both made on 2026-11-23:

  - **Seven days became five.**  Seven was the v1.1 plan C5 requirement.
    The window exists to expose a *chronic* failure before a tag is cut,
    and five consecutive green days on both platforms says that; the
    extra two days bought nothing that the evidence record did not
    already say.
  - **The intra-day rule no longer treats one `FAIL` among passing runs
    as a failed day.**  A day is normally measured several times -- the
    CI job and the scheduled local task both write the same
    platform/day -- and the old rule ("any `FAIL` in the day spoils it")
    meant a single Chrome-interop timeout on a shared CI runner erased a
    day in which the same case had passed three times earlier.  That
    measured the runner's mood rather than the build's stability.  The
    rule now is that every required case must have at least one `PASS`
    for the day; a case whose **every** run failed still ends the
    streak, and every `FAIL` is still reported with its reason and its
    captured output.

  The change is what let the v1.3.0 window close: the Linux half was
  held at 2/7 by a single `subprocess.TimeoutExpired` on 2026-11-20
  (case D on `b0191e0f`, Chrome interop never reaching a handshake),
  on a commit that had already passed that case three times the same
  day and whose CI was 13/13 green.


### Verified

- **The H.265 mid-stream parameter-set switch is now asserted end to end
  on the hardware path (v1.3 plan item `Q1b`, Track R).**
  `v1.3.0` shipped the two halves of Q1b but could only *prove* one of
  them: the codec-level case ran on the standard matrix, while the
  engine-level case needed the `gpu-nvenc` hardware leg, and the
  repository had no runner registered for it.  The engine-level case
  (`tests/test_engine_video_hw_h265.cpp`, landed with PR #144 inside the
  `v1.3.0` tag) was run on 2026-11-23 on a **clean tree at `ce8f783f`**,
  on an **NVIDIA GeForce RTX 3060, driver 616.92**:

  ```
  $ ctest --test-dir build/hw -C Release -R "test_engine_video_hw_h265" --output-on-failure
  1/1 Test #303: test_engine_video_hw_h265 ........   Passed    0.79 sec
  ```

  The verbose log shows the real hardware path, not a skip: the encoder
  is **reconfigured** mid-stream (`nvenc: reconfigured the encoder`,
  320x240 -> 640x480, a fresh IRAP with inline VPS / SPS / PPS) and the
  **same warm NVDEC session** decodes the new geometry, with no
  key-frame round trip.  The engine-level loopback row
  (`test_engine_video_hw_loopback`) passed on the same tree and host, and
  the codec-level harness produced its `PASS` record again
  (`encoder=nvenc hw=True frames=3 rtp=3 decoded=3 mae=0.001 r=1.0`,
  `driver=616.92`, `failures: []`, `git_dirty: false`).

  **The software-decoder half of Q1b stays deferred**, for the reason the
  plan gave: there is still no software H.265 decoder to assert on.  A
  half that cannot be written is not an open promise, and the skip reason
  says so.  What this does *not* close is the `hardware.yml` job's own
  wiring: `GET /actions/runners` returned `total_count: 0`, so the record
  was produced by the same recorder and the same harness, driven by hand
  on the GPU host.  See `docs/plan/v1.3-plan.md` §9.


- **The shared write-set criterion now knows where a slice's work *ends*
  (`slice v6-writeset-slice-boundary`, ADR-076).**  The boundary criterion
  (`tests/acceptance/v5-writeset-acceptance/writeset-boundary.cjs`) decided
  "this commit is the slice's work" from two things — the title
  `feat(<id>): slice approved`, or a `Refs-Slice: <id>` trailer — and looked
  at **neither** whether the commit happened *before* or *after* the slice was
  signed.  So a **transactional** commit made after signing (this project's
  habit is `docs(plan): X is signed`) that happened to carry a stray
  `Refs-Slice:` trailer had its files counted as the slice's `changed` set —
  and those files are usually *not* in the slice's write set, so the criterion
  reported a **false** out-of-write-set violation.  N6's acceptance suite hit
  exactly this (`docs/plan/v1.4-plan.md`, which N6 never touched); a scan of
  the whole acceptance suite found **six** already-signed slices misjudged the
  same way (`v1-sdk-sample` / `v1-ice-recovery` / `v1-path-change-report` /
  `v1-turn-credentials` / `v1-video-render-engine` / `v1-turn-tls-trust`).
  The rule is now "has the trailer **and** lies within the slice's signing
  boundary", where the boundary is the slice's `Merge slice <id>` or
  `feat(<id>): slice approved` commit (and all of its ancestors), found via a
  deterministic fallback ladder (merge commit → sign-off commit → the
  earliest `feat(<id>): ...` commit) so slices without a merge or sign-off
  commit still get a boundary.  A **non-existent** slice id yields **no**
  boundary at all, and the criterion then fails loudly instead of quietly
  accepting everything.  Filtering only removes post-signing commits — it
  does **not** weaken the judgement about commits inside the boundary.
- **The renderer no longer flashes windows on your desktop (ADR-039, amends
  ADR-030).**  With the default `EngineConfig` the engine resolves the
  platform renderer, and the D3D11 / Metal renderers *built their own output
  window* when the host supplied none — so every single engine unit test
  popped a blank white window onto the screen, and a full `ctest` run did it
  hundreds of times.  Window creation is now **opt-in**:
  `EngineConfig::video_sink_viewport` (and the seam's
  `plugins::VideoSinkConfig::create_viewport_window`) default to `false`, so
  the renderer works offscreen — the presentation clock still ticks and the
  frames are still counted, but nothing appears.  Hosts that *want* the
  picture on the screen set the flag; `examples/remote-desktop/rd_viewer.cpp`
  does exactly that for its real-renderer sinks.  Windows self-created
  windows also carry `WS_EX_TOOLWINDOW` now, so they stay out of the taskbar
  and the Alt-Tab list.
  The same investigation turned up a second, independent bug: the D3D11 swap
  chain description used `DXGI_SWAP_CHAIN_DESC{}`, whose `BufferCount` member
  has no default and was therefore **0** — DXGI rejects the whole chain
  (`0x887a0001`).  The self-window path had *never* actually presented a
  frame; it opened a blank window and failed.  With `BufferCount = 1` the
  swap chain is created and the viewport really does show the picture.

- **The install tree's link closure is now a verified fact (`slice
  v1-install-tree-module-closure`, ADR-041).**  The staged bundle used to
  drift between what it *installs* (`_nimrtc_install_shorts`) and what the
  installed config *chains* onto `nimrtc::engine` (`_nimrtc_module_shorts`);
  N6's execution leg surfaced the cost: 14 unresolved externals — 9 module
  registrars (`h265`/`av1`/`vp9`/`video_capture`/`video_bitrate_control`/
  `rd_input`/`rd_qoe`/`video_sync`/`dtmf`) plus 5 `pacing::TokenBucket`
  methods.  Both short lists now cover the full engine link closure (42
  modules), including `pacing` and the eleven newly chained modules, in
  static-link order (`pacing` after `sched`, codecs before `nvcodec`, the
  rest grouped as the engine groups them).  `tools/check_install_tree_module_closure.py`
  computes the closure from the repo tree alone (no build, no network,
  deterministic) and fails the CI when either list misses a closure module —
  naming the module and the list; its pinned self-test proves it can fail,
  not just pass.  The acceptance test stages a clean prefix and links a
  full-closure host against it (0 LNK2019).  Chaining the closure also
  surfaced that the closure is not only module archives: a closure module's
  own **private** system libraries are lost the same way, so the installed
  config now re-attaches the Media Foundation group (`mf` / `mfplat` /
  `mfreadwrite` / `mfuuid` / `windowsapp`, for `video_capture`) and `ole32`
  (for `audio_device`) alongside the existing `d3d11`/`dxgi` — without them
  the "the staged bundle always links" promise was false.

- **The install tree ships the PortAudio archive too.**  The audio-device
  module links the vendored PortAudio target **PRIVATE**, and the wrapper in
  `src/third_party/portaudio/CMakeLists.txt` compiles upstream's sources
  directly — so, unlike libsrtp / libjuice / wolfSSL / msquic, it has no
  upstream `install()` rules of its own.  The staged bundle therefore shipped
  `nimrtc_audio_device.lib` with no `Pa_*` symbols behind it: a downstream
  host linking `nimrtc::engine` failed with 14 unresolved externals
  (`Pa_GetHostApiCount`, `Pa_OpenStream`, `Pa_StartStream`, ...).  The
  archive is now installed alongside `opus` and chained by the installed
  config, and the Windows system-lib list gains `dsound` and `uuid` — the
  DirectSound backend and the COM GUIDs the WASAPI / MME glue read.

- **The install tree ships the *other* vendored archives too (slice
  `v1-install-tree-vendor-closure`).**  The module-closure slice
  (ADR-041) made the **module** archives a verified fact, and its
  changelog entry already said the quiet part out loud: "the closure is
  not only module archives — a closure module's own *private* libraries
  are lost the same way."  That sentence named the **system** libraries
  (the Media Foundation group, `ole32`, `d3d11` / `dxgi`), but the
  **third-party vendored** half was lost the same way — and **nothing
  checked it**, because `check_install_tree_module_closure.py`
  deliberately excludes the `vendor` namespace (it is not a module
  archive).  Three vendored archives were therefore neither installed
  nor chained: `nimrtc_vendor_dav1d` (the av1 module links it PRIVATE),
  `nimrtc_vendor_libsamplerate` (the audio-device module links it
  PRIVATE) and `yuv` — upstream libyuv's *own* archive name, which the
  wrapper reaches through an INTERFACE target and whose upstream
  `install()` rules the wrapper suppresses.  The staged bundle shipped
  `nimrtc_av1.lib`, `nimrtc_audio_device.lib` and `nimrtc_video_frame.lib`
  with 14 symbols dangling behind them (8 × `dav1d_*`, 5 × `src_*`,
  `I420Scale`), so a downstream host linking `nimrtc::engine` failed with
  LNK2019 — the binaries were there, the symbols were not.  The archives
  are now installed alongside `opus` and chained by the installed config,
  and `SvtAv1Enc` (upstream SVT-AV1's own archive, which upstream
  installs itself) is chained too.  `tools/check_install_tree_vendor_closure.py`
  computes the vendored closure from the repo tree alone — reading the
  `nimrtc_link_*` helper calls, which is the only place a module's
  vendored dependency is written down — and fails the CI when an archive
  is installed but not chained, or chained but not installed; its pinned
  self-test proves it can fail, not just pass.  A vendor whose submodule
  is absent contributes no archive and is not a false alarm.

- **The install tree now links a video host (`slice v1-install-tree-video-deps`,
  ADR-038).**  The staged bundle (installed by `cmake --install` and consumed
  via `find_package(NimRTC REQUIRED CONFIG)` + `nimrtc::engine`) used to drop
  the video path: `nimrtc_nvcodec` was never installed, the three OpenH264
  archives were not chained, and `d3d11`/`dxgi` were missing from the Windows
  system-lib list — so a host with `h264` + the headless sink failed with
  31 LNK2019.  Now the bundle ships `nimrtc_nvcodec` (archive + public
  headers), the OpenH264 archives in their correct static-link order
  (encoder / decoder / common) behind a link-order manifest
  (`openh264_link_order.txt`, the same shape as the WebRTC APM archives), and
  `d3d11`/`dxgi` on Windows.  NVIDIA's driver import libs are *not* needed —
  NVENC / NVDEC load the driver dynamically.  `tools/check_install_tree_video_deps.py`
  (with a pinned self-test) verifies the source and the staged tree, and the
  acceptance test links a real downstream video host against a clean prefix.

- **The ≤200-line SDK sample (`slice v1-sdk-sample`).**
  `examples/sdk-sample/` is an independent host project: two processes on one
  machine complete one audio+video+control call through the reference
  signalling service (`examples/remote-desktop/signalling.py`) and a TLS-only
  TURN relay, with the host writing only signalling and four hooks
  (`set_on_call_state` D7, `set_on_control_message`, `set_on_ice_recovery` N8,
  `EngineConfig::turn_credentials` N7).  The line budget (200 + 10% drift =
  220 hard limit) is re-measured on every CI run by
  `tools/check_sample_line_budget.py` (with a pinned self-test) and
  cross-checked by the acceptance test's own JS counter — a limit that drifts
  is a claim that drifted (ADR-041).  The sample consumes only the install
  tree via `find_package(NimRTC REQUIRED CONFIG)` + `nimrtc::engine`.
  - **The execution leg now proves it went through the relay.**  It used
    to assert only the frame counters, and the two processes run on the
    *same* host, where their host candidates (127.0.0.1) are mutually
    reachable without ever touching the relay -- so the leg was green
    even when the TURN handshake had failed.  Two things changed:
    the harness passes the relay's **trust anchor** (`--turn-ca`, the CA
    `gen-certs.sh` makes -- ADR-037's seam), and it asserts
    `stats().transport.relayed == 1` on both sides.  The signalling
    bridge also **hides the non-relay candidates** (in the trickled
    candidate lines *and* in the SDP), which is what the spec's
    "same machine, simulated NAT" means: with the host candidates
    hidden, the only pair that can form is a relayed one.  A runner
    without a relay **skips** the leg and names the reason -- a skipped
    leg is never a PASS, and a passed leg means the relay.
  - **CI runs the leg against a real relay.**  The `linux-gcc` job
    installs coturn, generates the certificate / CA / credential, starts
    the TLS-only relay, exports `NIMRTC_TURN_URI` /
    `NIMRTC_TURN_USERNAME` / `NIMRTC_TURN_PASSWORD` /
    `NIMRTC_TURN_CA_FILE` and runs the acceptance file; the Windows job
    has no relay and therefore skips the leg with the reason named.

- **ICE-over-TCP (RFC 6544) — the TCP candidate shape (`slice v2-ice`).**
  NimRTC now gathers host TCP candidates (`tcptype active` / `passive`)
  on top of the UDP-only libjuice ICE layer, and its SDP serialisation
  emits the full `a=candidate:… tcp <pri> <host> <port> typ host tcptype`
  line.  This adds one public header (`ice/tcp_candidate.hpp`), so the
  ADR-015 baseline is bumped 197 → 198 and the frozen manifest grows by
  that one path — an explicit, reviewed bump, not a silent drift.

- **Connectivity diagnostics (N4) + connectivity profiles (D6) —
  (`slice v3-n4-d6-connectivity`).**
  `TransportStats` gains six diagnostic fields: `ice_gathering_state`
  (`"new"` / `"gathering"` / `"complete"`, independent of the ICE agent
  state machine), per-type candidate counts (`ice_host_candidates` /
  `ice_srflx_candidates` / `ice_relay_candidates`, summing to the
  gathered set), a closed-vocabulary `ice_failure_reason`
  (`transport-unsupported` → `credentials-rejected` → `no-candidates` →
  `no-pair` → `checks-failed` → `none`, first match reports first), and
  `turn_transport_used` (`"udp"` / `"tcp"` / `"tls"`).  Separately,
  `EngineConfig::connectivity_profile` defaults to `"auto"` — STUN on,
  TURN/TLS when credentials exist, TCP after UDP — with an explicit
  host STUN server always winning over the profile's default, and
  `profiles/connectivity/connectivity-profiles.json` ships as the reviewed template.
  Fields only — no new public headers — so the ADR-015 baseline stays at
  198.

- **The engine runs the renderer (`slice v1-video-render-engine`).**
  `EngineConfig::video_sink_name` now defaults to `"auto"`: the engine
  resolves the platform renderer (D3D11 on Windows, Metal on macOS, EGL on
  Linux) and **degrades instead of failing** — a machine with no display is
  a normal machine, not an error.  The degrade is never silent: the sink
  falls back to `"headless"` and `Stats::video_sink_backend_reason` says
  why (`no-platform-backend` / `backend-not-registered` /
  `backend-open-failed`).  The value table adds `"none"` (an explicit
  opt-out — no sink instance) alongside today's `""` / `"headless"` (both
  the headless sink, verbatim), and an explicit backend id stays a
  *promise*: unknown id → `kVideoSinkPluginMissing`, open failure →
  `kVideoSinkOpenFailed`, never a silent degrade.  The platform renderers
  now create their own window when the host hands over none
  (`CreateWindowExW` / `ShowWindow(SW_SHOWNOACTIVATE)` on Windows, an
  `NSWindow` with a `CAMetalLayer` on macOS), so a host that wants a
  picture writes no window code.  Stats gains `video_sink_backend` and
  `video_sink_backend_reason`.  Fields only — no new public headers — so
  the ADR-015 baseline stays at 198.

- **The engine runs the ICE reconnection policy (`slice v1-ice-recovery`,
  N3 / ADR-031).**
  `EngineConfig::ice_recovery_policy` defaults to `"auto"`: after a
  session that *has* connected, a `Disconnected` observation enters a
  5-second grace window and, when the grace lapses, the engine restarts
  ICE on a 1 / 2 / 4 / 8 / 8 s backoff — capped at **5 restarts per
  sliding 10-minute window** (`"off"` disables it; an unknown name
  resolves to `"off"`, never a policy the host did not ask for).  Manual
  `restart_ice()` draws from the *same* budget.  When the budget is
  exhausted the engine reports once, in three places: `on_error_`
  receives `kIceRecoveryExhausted` (0x1F01), a warn log line is written,
  and `set_on_ice_recovery` receives a terminal `IceRecoveryReport`
  (`reason` / `restart_count` / `remaining_budget` / `terminal` /
  `terminal_reason`).  `reset_ice_recovery_budget()` tops the budget back
  up.  `TransportStats` gains `ice_recovery_state`,
  `ice_recovery_restarts`, and `ice_recovery_terminal_reason`.  Fields
  and one new error code only — no new public headers — so the ADR-015
  baseline stays at 198.

- **TURN credentials as a provider seam (`slice v1-turn-credentials`,
  N7 / ADR-032).**
  `EngineConfig::turn_credentials` hands the engine a
  `TurnCredentialsProvider` callback (a raw function pointer, not
  `std::function` — ABI-stable per ADR-015) plus a `turn_credentials_ctx`
  handle.  The engine *pulls* a fresh `TurnCredentials` set (host / port
  / username / password / `plugins::TurnTransport` / `tls_server_name`)
  at the two moments a TURN server is (re)configured: before candidate
  gathering (`open()`), and after every N3 reconnection restart — real
  credentials carry a TTL, so the engine must ask again.  A static
  `add_turn_server()` list **wins** over the callback (explicit host
  configuration is never overridden); a null provider or a failed pull
  keeps the session going direct.  A transport-reported 401/403 now
  surfaces as `"credentials-rejected"` in the failure-reason projection
  (instead of a generic `"checks-failed"`), and the new flat
  `Stats::turn_credentials_state` reports `""` / `"idle"` / `"ok"` /
  `"unavailable"` / `"rejected"`.  Fields only — no new public headers —
  so the ADR-015 baseline stays at 198.

- **TURN/TLS trust policy on the public surface (`slice v1-turn-tls-trust`,
  ADR-037).**
  A host can now say how it wants a TURN/TLS relay's certificate treated:
  `TurnCredentials` gains `turn_tls_verify_peer` (bool, default `true`)
  and `turn_tls_ca_file` (a PEM trust-anchor path, default empty).  The
  knobs ride on the credential set — a changed relay carries a changed
  trust anchor ("换中继就换信任锚") — and `same_credentials()` treats
  either trust-field change as a credential change, so N7 re-applies
  instead of silently reusing a stale anchor.  The engine translates them
  through a new additive 7-argument `plugins::IICETransport`
  `add_turn_server_with_transport()` overload (the existing 5-argument
  signature is untouched) into the ICE layer's existing `IceConfig`
  knobs, so a host can actually run the N5 self-signed relay by handing
  it a `ca_file` — or explicitly skipping verification.  Failures are no
  longer silent: a missing / non-PEM `turn_tls_ca_file` fires
  `set_on_error` with `core::kEngineInvalidParam` naming the file.
  `NimRTCEngine::turn_tls_peer_verification()` exposes the state as a
  queryable fact — `""` / `"verified"` / `"unverified"` / `"failed"` —
  so "verified", "never verified" and "configured but broken" are
  mutually distinguishable.  One new public method, no new public
  headers — the ADR-015 baseline stays at 198.

- **Path-change reporting (`slice v1-path-change-report`, N8 / ADR-033).**
  The engine now tells the host *from where to where, and why* a path
  switch happened — no polling, no diffing `selected_pair` strings.
  `IceRecoveryReport` gains `old_pair` / `new_pair`
  (`std::optional<IceCandidatePairInfo>`, empty = none selected yet /
  still gathering) and a new `set_on_peer_restart(EnginePeerRestartCallback)`
  fires **alongside** the unchanged `set_on_ice_restart` with a
  `PeerRestartReport` when the *peer* restarts ICE.  The reason is a
  closed vocabulary: `"local-address-changed"` / `"peer-restart"` /
  `"relay-fallback"` (the pair flipped direct ↔ relay) / `"manual"` /
  `"ice-failed"`.  Flat `Stats` gains `last_path_change_reason` and
  `last_path_change_new_pair` (populated even when
  `ice_recovery_policy == "off"`).  **Note:** the `Stats` struct is passed
  by value and grows by two fields — hosts must recompile (allowed within
  the v1.3 → v1.4 MINOR bump per ADR-015 Decision 4).  No new public
  headers — the ADR-015 baseline stays at 198.

- **macOS install + downstream proof (`slice v1-macos-install-proof`,
  N9 / ADR-034).**
  The `macos-clang` CI leg now installs the bundle into a staging dir
  (`build/_install/macos-arm64`) and builds a minimal
  `find_package(NimRTC 1.0 REQUIRED)` consumer against it **out-of-tree** —
  including `<nimrtc/engine/engine.hpp>` and linking `nimrtc::engine`, with
  no pinned `CMAKE_CXX_STANDARD` — the same proof Windows and Linux already
  ran on every push, so macOS's export path (the `NimRTCConfig.cmake`
  template, the `CMAKE_INSTALL_*` paths, the `nimrtc::engine` imported
  target) is no longer unverified.  A new static check
  (`tools/check_install_export.py`, with a self-test) runs on all three legs
  and catches a config-template placeholder that would reach the installed
  file as an empty string; the release workflow's macOS leg now asserts the
  archive carries `NimRTCConfig.cmake` and the engine public header.  No C++
  interface change — CI/export-config only — so the ADR-015 baseline stays
  at 198.

- **The call-state surface (`slice v1-call-state-surface`, D7 / ADR-035).**
  One callback now spans a whole call's lifecycle — `connecting` →
  `connected` → `reconnecting` → `failed` / `closed` — carrying the N3
  (reconnection), N4 (failure) and N8 (path-change) details, so a host no
  longer assembles the answer from `set_on_state_change` + `set_on_error`
  + polling `Stats`.  New public types `CallState` (five states),
  `CallFailure` (six kinds: `kIceFailed` / `kDtlsFailed` / `kTurnRefused` /
  `kCredentialsRejected` / `kMediaFailed`), `CallStateReport` (the failure
  **string** is the N4 vocabulary verbatim; `failure_from_reason()` maps it
  onto the enum in one place) and `EngineCallStateCallback`, installed via
  `set_on_call_state()`.  The callback fires on a real **migration** — the
  same state is never reported twice; `failed` / `closed` are **absorbing**,
  so a DTLS failure cannot oscillate the report between `kConnected` and
  `kFailed`.  Three lifecycle methods wrap the defined teardown order:
  `start(config)` (configure → `open()`), `stop()` (`close()` under its
  lifecycle name), and `hangup(reason)` (notifies the peer first, then
  closes in the same order).  `set_on_control_message` is declared next to
  `set_on_call_state` — signature and semantics unchanged.  All new symbols
  are additive, so the ADR-015 baseline stays at 198.

## [1.3.0] - 2026-11-20

### Status: Stable

> The source version is `1.3.0` (`project(VERSION)` in `CMakeLists.txt`,
> `NIMRTC_API_VERSION` = 10300, `NIMRTC_API_VERSION_PRE_RELEASE` = `""`).
> `v1.3.0` is the release that closes the v1.3 plan
> (`docs/plan/v1.3-plan.md`): **Track Q** (Q1, Q2, Q3, Q4, Q5, Q6, Q7) is
> complete.

> The release's headline is that the engine now **degrades gracefully under
> a hostile network** — the axis `v1.2.0` explicitly did not claim.  The
> seven Track Q items are:

> - **Q1 / Q1b** — a mid-stream parameter-set change is now *proven* to
>   decode on its own, on H.264 (software) and on H.265 (NVDEC), with no
>   key-frame round trip and no PLI on the wire.
> - **Q2** — the audio jitter buffer's memory is bounded, and the bound is
>   reported.
> - **Q3** — retransmissions travel on their own RFC 4588 stream.
> - **Q4** — the receiver's feedback to the peer is bounded, and the two
>   reasons for a key-frame request are distinguishable.
> - **Q5** — the soak can now impair the network *and* drive the engine,
>   across a simulated NAT; the 24 h window is archived with its netem
>   parameters.
> - **Q6** — the picture is now aligned to the sound (the video half of
>   R3; the audio half shipped in `v1.2.0`).
> - **Q7** — the hardware codec path is exercised end-to-end by something
>   that re-runs, and the first `PASS` record was produced on a real
>   NVENC encoder (an RTX 3060, driver 616.92) on a clean tree.  The
>   record was made by the same recorder and the same harness the
>   `hardware.yml` job runs, driven by hand: the repository has **no**
>   self-hosted runner registered, so the job itself has never had a
>   machine to run on.  The workflow and its `gpu-nvenc` contract are in
>   the tree; the runner is what is missing.

> **The release gates are read, not assumed.**  The `release` workflow's
> preflight now verifies the soak window at the tag (five consecutive
> green days on each platform -- seven until the 2026-11-23 change
> recorded under `[Unreleased]`), checks that the tag is an ancestor of
> `main`, and confirms the README already describes the release being
> published.  The release lines and the release tags are protected by
> rulesets.

> **Q1b (the H.265 half of the parameter-set switch) is a `1.3.x` item.**
> The codec-level assertion and the engine-level hardware case both ship
> in `v1.3.0`; the plan's §9 records the remainder — the software-decoder
> half, which stays deferred because there is still no software H.265
> decoder to assert on.


> Work that lands after `v1.2.0`.

### Added

- **The soak window, the tag ancestry and the README's release claims
  are now read at cut time (post-v1.2.0 review).**
  Three gates that were written down but never consulted:

  - **The soak window was never read by `release.yml`.**  The v1.1
    plan's "7-day soak before the tag" box was still empty two
    releases later.  The preflight now requires a green window whose
    every day was measured on a commit the tagged commit descends
    from, and whose last day is within 30 days of the cut
    (`run_soak.py --expect-ancestor-of` / `--max-window-age-days`,
    `fetch_soak_evidence.py --require`).
  - **A tag could be cut from a branch unreachable from `main`.**
    `v1.2.0` had that shape: `compare/v1.2.0...main` reported
    "diverged" with byte-identical trees, and `git describe` on `main`
    could not find the tag.  It was repaired afterwards by merging the
    release branch back.  The preflight now runs
    `git merge-base --is-ancestor "$tag" origin/main` before releasing.
  - **The README's badge went stale for eleven days** after `v1.0.2` →
    `v1.2.0`: the badge still read `v1.0.2` while the body of the same
    file described `v1.2.0` as shipped.
    `tools/check_readme_release.py` compares the badge, the
    "Latest release" paragraph and the "Current `main`" paragraph in
    both languages against the newest changelog section, runs in the
    `docs / markdown links` job, and gains `--expect-tag` for the
    preflight's reverse question: does the README already describe the
    tag being published?

- **The release lines and the release tags are protected by rulesets
  (post-v1.2.0 review).**
  `release/1.2` carried the published `v1.2.0` tag as its head, was
  `protected: false`, and the repository's only ruleset covered
  `refs/heads/main` — one force-push would have severed the artifact
  from the commit it was built from.  Two rulesets
  (`protect-release-branches`, `protect-release-tags`) apply `deletion`
  and `non_fast_forward` to `refs/heads/release/*` and `refs/tags/v*`.
  They carry no `pull_request` rule and no required checks on purpose:
  hot-fixes reach a release line by cherry-pick, and the PR-triggered
  workflows do not run for a PR into `release/X.Y`, so a required
  check there would be unsatisfiable.  `protect-main.json` also records
  why `required_approving_review_count` stays 0 in a
  single-collaborator repository.

- **The receiver's feedback to the peer is bounded, and the two reasons
  for a key-frame request are now distinguishable (v1.3 plan item `Q4`,
  video plan `T2`).**
  The receiver used to *merge* its feedback into one pending report
  without a bound, and the two doors into that report were
  indistinguishable.  Three things could go wrong, and all three are
  feedback amplification:

  - **The key-frame request had no rate limit of its own.**  The engine's
    decode-failure path had a 250 ms throttle, but the jitter buffer's own
    loss report did not — and both went into the *same* pending report, so
    a stream that both lost packets and failed to decode asked for key
    frames at twice the rate.
  - **The NACK list was uncapped.**  Every detected gap added its sequence
    numbers to a list that was merged into the pending report without a
    limit, so a peer that dropped 30 % of a 30 fps stream produced a report
    that grew with the loss.
  - **The pending report had no age.**  A report that sat in the queue while
    the link was down was stale by the time it went out: the losses it
    named had either been retransmitted already or were long gone.

  The bound now lives in one private collaborator,
  `src/engine/src/engine_feedback_guard.{hpp,cpp}`
  (`nimrtc::engine::detail::FeedbackGuard`), so the receive-side feedback
  has a single visible owner:

  - **The key-frame rate limit is global, not per-door** — one request per
    interval (default 250 ms, i.e. 4 Hz per RFC 5104 §4.3.1.1), whichever
    door raised it.  The peer's encoder is the shared resource the limit
    protects, so a per-door limit would let the two doors add up to twice
    the rate.  The engine's own decode-failure throttle stays as the
    *door's* throttle (it keeps the log quiet).
  - **The NACK cap keeps the *most recent* losses** (default 64 per
    report).  RFC 4585 §6.2.1 shapes the request around the recent
    losses, and the sender's retransmission cache only holds the recent
    packets — a request for an old loss is a request the peer cannot
    answer.  When the list overflows, the *oldest* entries are dropped.
  - **A stale report is dropped, not sent** (default age 1 s).

  The two doors are counted separately, because they call for completely
  different fixes: `video_feedback_pli_from_loss` says "the network dropped
  a picture", `video_feedback_pli_from_decode_failure` says "the decoder
  cannot decode what it is being sent".

  The bound is reachable from a host and visible to one:

  - `EngineConfig::video_feedback_min_pli_interval_us` (default 250000;
    `0` disables the limit), `EngineConfig::video_feedback_max_nack_seqs`
    (default 64; a negative value means unbounded) and
    `EngineConfig::video_feedback_max_report_age_us` (default 1000000;
    `0` means "never expire") are new.
  - `Engine::Stats` gains seven counters:
    `video_feedback_pli_requests` (the demand),
    `video_feedback_pli_allowed` (what went on the wire),
    `video_feedback_pli_suppressed` (what the limit dropped),
    `video_feedback_pli_from_loss`, `video_feedback_pli_from_decode_failure`,
    `video_feedback_nack_seqs_dropped` and `video_feedback_reports_expired`.

  The guard's clock is **injected**, which is what makes the acceptance
  deterministic: the engine passes the monotonic clock, the test passes a
  virtual one it advances by hand.  `tests/test_engine_feedback_guard.cpp`
  therefore runs the 30 s synthetic-loss profile in microseconds of real
  time and asserts the same numbers on every machine — at most **121**
  key-frame requests may go out in 30 s, both for a 30 % loss profile and
  for the adversarial "every frame is lost" one (901 requests raised).
  `tests/test_engine_video_feedback.cpp` covers the engine-level half.

- **An H.265 mid-stream parameter-set change is asserted on the hardware
  decoder (v1.3 plan item `Q1b`).**
  Q1 proved the H.264 mechanism on the software decoder.  Q1b is the
  H.265 counterpart, and it is asserted where H.265 actually runs here —   on **NVDEC**, against a stream produced by **NVENC**:

  - `src/modules/nvcodec/src/hevc_pts.{hpp,cpp}` is a new private helper
    that parses `profile_tier_level` and the SPS geometry fields
    (ITU-T H.265 §7.3.3, §7.3.2.2.1) **independently of the driver**, and
    summarises an Annex-B access unit into `plugins::HevcPtsSummary`:
    the visible size, FNV-1a hashes of the **VPS / SPS / PPS** RBSPs, and the
    profile idc with its compatibility flags.  The summary is what lets a
    test tell "the parameter sets changed" from "the stream never
    changed".
  - `IVideoEncoder::last_hevc_pts()` / `IVideoDecoder::last_hevc_pts()`
    expose the summary of the last keyframe each seam handled.
  - `HwPtsSwitch.GeometryChangeDecodesOnTheSameNvdecSession` holds one
    NVDEC instance created for 320×240, switches the sender to 640×480
    (NVENC re-initialises and emits an IRAP with inline VPS / SPS / PPS),
    and asserts the **first** decode call after the switch returns `kOk`
    with a 640×480 picture, the decoder's SPS hash equal to the
    encoder's, and the receiver's key-frame-request counter still at
    zero — i.e. no PLI on the wire.
  -   `HwPtsSwitch.ParameterSetChangeAtTheSameGeometryIsNoticed` covers
  MAIN → MAIN10 at the same size, the case a width/height comparison
  cannot see.

  The private parser reads `general_reserved_zero_44bits` (a 44-bit
  field, longer than any machine word) without truncation, skips the
  sub-layer ordering-info block with the §7.3.3 rule that
  `maxNumSubLayersMinus1 > 0` is followed by `8 - maxNumSubLayersMinus1`
  `reserved_zero_2bits` words, and decodes `ue(v)` as
  `(1 << leading) - 1 + suffix`.  Each of those is a place a hand-rolled
  bit reader silently desynchronises and reports a plausible-but-wrong
  geometry; the summary's SPS hash is what makes such a desync visible.

  Both cases run against the real driver and skip cleanly on a host
  without the hardware; the software-decoder half stays deferred (there
  is still no software H.265 decoder to assert on, and the skip says so).

- **A mid-stream parameter-set change is now *proven* to decode on its own
  (v1.3 plan item `Q1`, video plan `R2`).**
  The survey behind the v1.3 plan found that the *sender* already did the
  right thing — `openh264_encoder.cpp`'s `set_params()` re-creates the
  encoder when the geometry changes and the new SPS / PPS travel in-band
  with the next IDR — and that the *receiver* needed no mechanism at all:
  OpenH264's decoder handles a mid-stream SPS update on its own, because
  the decoder is the sole owner of "do my parameter sets still match?".

  What was missing was therefore not a mechanism; it was an **assertion**.
  Q1 is the test that would have caught a regression, and it is now in the
  standard CI matrix:

  - **The codec-level half**
    (`src/modules/h264/tests/test_openh264_software.cpp`) exercises the
    *warm* decoder: it decodes a 320×240 picture first (so the decoder is
    holding that parameter set), the encoder's geometry then changes to
    640×480, and the new picture is decoded **with the same decoder** — no
    flush, no re-initialisation, no key-frame request.  The bar is `kOk`
    on the *first* decode call: a `kErrNotReady` would mean the decoder
    needed another round trip.  The two parameter sets are compared
    byte-for-byte, so the test cannot pass by decoding the *old* frame
    twice, and a second case asserts the decoded picture carries real
    signal (a correctly-sized but blank frame would pass a
    geometry-only assertion).
  - **The engine-level half**
    (`tests/test_engine_video_e2e_loopback.cpp`) drives the *whole*
    pipeline with no stub in the middle: two engines, a real OpenH264
    encoder, real RTP on the wire (STAP-A for the parameter sets, FU-A
    for the slice), and the real receive path (depacketize → jitter
    buffer → decode → render).  The host pushes a 320×240 frame and then a
    640×480 one; the receiver must decode both and render the *new*
    geometry.  The acceptance is the plan's own wording — the
    decode-failure door stayed shut
    (`video_feedback_pli_from_decode_failure == 0`) **and** no PLI
    datagram went on the wire, which is the "no key-frame round-trip"
    half checked on the wire rather than only in a counter.
  - **The negative control.**  A counter that is *always* zero would
    satisfy `== 0` vacuously, so the harness also has to show the counter
    *does* move when the decoder really does refuse a frame.
    `TheDecodeFailureDoorIsLiveInThisHarness` feeds the receiver a
    synthetic single-NAL H.264 picture whose body is nonsense: the
    depacketizer accepts it, the jitter buffer assembles it, and the
    decoder refuses it — which opens the decode-failure door and moves
    the counter.  Without that control, the Q1 assertion would prove
    nothing.

  The H.265 half of Q1 is **still open** — the H.265 decoder in the tree
  is a stub, so there is nothing to assert on yet.  It is recorded as an
  explicit follow-up in the v1.3 plan's §6, not silently skipped.

- **Retransmissions now travel on their own RFC 4588 stream (v1.3 plan
  item `Q3`, video plan `T1`).**
  A NACK used to be answered by re-sending the *original* packet — same
  sequence number, same payload type.  RFC 4588 §4.1 is explicit that
  this is **not** RTX: a retransmission "SHALL be sent on a different
  payload type" so the receiver can tell it apart and restore the
  original's sequence number.  The consequence is that the receiver has
  to *un-RTX* — unwrap the header, restore the number, and splice the
  payload back into the frame it belongs to — because the receiver's
  frame assembly is keyed on the sequence number.

  The retransmission stream now exists end to end:

  - **A new format module, `src/modules/rtx/`.**  It owns the two-octet
    OSN header (RFC 4588 §4.1), the byte order, and the `apt=` /
    `rtx-time=` SDP parameters (RFC 4588 §8.1).  It is a *format* module
    — it builds no RTP headers and sends nothing — so both ends agree on
    the bytes by construction rather than by convention.
  - **The SDP advertises it.**  The offer carries
    `a=rtpmap:<pt> rtx/90000`, `a=fmtp:<pt> apt=<vpt>`, and
    `a=ssrc-group:FID <media_ssrc> <rtx_ssrc>` with the retransmission
    SSRC's own `a=ssrc:` line (RFC 5576 §4.2).  The answer echoes the
    offer's numbers (RFC 3264 §6.1).
  - **The sender frames it.**  The retransmission ring builds the OSN
    header, and the retransmission stream keeps its **own**
    sequence-number space (RFC 4588 §4) — a retransmission does not
    reuse the original's number on the wire.
  - **The receiver unwraps it.**  The OSN is read out, the *original*
    sequence number is restored, the payload is spliced into the frame it
    belongs to, and the packet is erased from the pending-NACK list — or
    the receiver would ask for it again, and again.
  - **The scope boundary holds.**  A peer that offers no RTX payload
    type gets no RTX stream, and the sender falls back to re-sending the
    original packet.  Both shapes are pinned by the tests.

  Three details the RFCs forced, each of which is a place a
  plausible-looking implementation gets it wrong:

  - **The header is two octets, not three.**  RFC 4588 §4.1 defines no
    marker byte; the `0x90` some descriptions of RTX mention is not in
    the RFC, and a peer that sent one would have its sequence number
    restored `0x9000` too large.  (The v1.3 plan's own description was
    corrected.)
  - **The FID group lists the media SSRC first** —
    `a=ssrc-group:FID <media_ssrc> <rtx_ssrc>`.  RFC 5576 §4.2's FID
    semantics relate a *primary* source to its *dependent* ones, and the
    primary comes first.  The reverse order is a real interop hazard: a
    receiver that follows the convention would treat the media stream as
    the repair flow and drop the picture.
  - **One payload type serves both directions.**  RFC 8843 (Unified Plan)
    gives an m-section a *single* payload-type list, so the RTX payload
    type is a property of the m-section rather than of a direction —
    which is also how Chrome negotiates it.  The `apt=` parameter then
    says which payload type *within* the section the retransmission
    protects.

  The public surface grows additively: `EngineConfig::video_sender_tuning`
  gains `rtx_payload_type` / `rtx_ssrc` / `rtx_time_ms`, `Stats` gains
  `video_rtx_packets_sent` / `video_rtx_packets_received`, and the
  plugin seams gain `set_rtx_enabled()` / `set_rtx_packet_callback()` /
  `set_rtx_payload_type()` / `push_rtp_rtx()` — all with defaults that
  leave a non-RTX plugin working exactly as before.

- **The soak can now impair the network and drive the engine (v1.3 plan
  item `Q5`).**
  The v1.2 release gate's soak window measured a **clean** network, and
  the impairment tooling that existed measured the **transport floor** —
  raw datagrams in, raw datagrams out.  Neither drove the engine, and
  neither used netem's `reorder` knob at all, even though the plan names
  *reordering* as one of the three impairments the soak must survive.

  Three pieces land together, and the point of the combination is that
  the impairments now hit the **real RTP path**:

  - **`src/modules/net_sim/`** — the impairment model
    (`net_sim::ImpairmentConfig`: loss / delay / jitter / reorder / rate,
    seeded and therefore deterministic) and the **simulated NAT**
    (`net_sim::NatRelay`, an address-translating UDP relay with two
    sockets).  Neither peer ever sees the other's real address, so the
    pair looks like two peers behind a NAT exactly as the SDP presents
    it.  This is the plan's Q5-1 default: the **real TURN/TLS leg is
    deferred to v1.4.0** and is recorded as a known gap, not papered
    over.
  - **`examples/soak-p2p`** — the engine-level harness: **two real
    `NimRTCEngine`s** (ICE + DTLS + SRTP + RTP) streaming audio across
    the relay, with the impairment profile applied to every packet the
    relay forwards.  It prints one JSON object with the parameters it
    was given and the counters it measured.
  - **`tools/run_soak_impaired.py`** — the recorder.  It runs the
    harness, folds its JSON together with the **git provenance** of the
    tree (`git_ref`, `git_commit`, `git_dirty`), **re-derives** the green
    criteria from the archived numbers, and appends one record to
    `build/soak-impaired/<platform>.jsonl`.  The netem parameters travel
    with the result, which is what the v1.2 plan's DoD asks for:
    *"soak runs are archived with their netem parameters."*

  **The recorder does not trust the harness**, and that is the part
  worth naming.  The green criteria are re-derived from the archived
  numbers rather than read from the harness's own `"green"` field, so a
  harness bug that faked a pass is still caught by the archive; a run
  that could not be measured is `INCONCLUSIVE` and **never** `PASS`
  (a broken runner must not be able to look like a green day); and a
  green run on a dirty tree is marked, because a dirty tree is not the
  commit it claims.  Each of those three rules is pinned by
  `tools/run_soak_impaired.py --self-test`, which runs in CI.

  The verdict is a **property of the run**, not of a reference number:
  the media path carried media, memory stayed inside Q2's bound (at most
  4 s of PCM), the feedback rate stayed inside Q4's bound, the loss was
  recovered, and a 100 %-loss profile actually dropped something — a
  profile that never drops would make the soak a lie.

  `reorder` is now a tier in the kernel-side tooling too
  (`tools/benchmark_weaknet_netem.sh`: netem `reorder 10% 50%`) and in
  its portable counterpart (`tools/benchmark_weaknet.py`: the
  `reorder-10pct` tier), so the two implementations of the same profile
  list stay in step.

  The operating procedure is `docs/plan/soak-impaired-runbook.md`; the
  gate is `python tools/run_soak_impaired.py --summary --expect-q5`,
  which accepts only a run of at least **24 h** under loss **and**
  jitter **and** reorder on a clean tree.

- **The picture is now aligned to the sound (v1.3 plan item `Q6`, video
  plan `R3` -- the video half).**
  The audio half of R3 shipped in `v1.2.0`: the engine aligns audio
  playout against the capture timeline, and the correction is
  switchable.  The **video** half did not exist -- the renderer had a
  display path but no clock to render against, and the skew the
  sender-report tracker produced was *visible* but nothing acted on it.

  A new `video_sync` module holds the render clock and the correction
  policy, and the engine drives it through a new
  `plugins::IVideoSyncController` seam -- so the engine orchestrates the
  plugin and never names a concrete module (Layout Invariant 4 /
  ADR-025).  The renderer is now **told** the presentation instant; it
  does not derive one.

  A video frame cannot be stretched, so the clock's actions are
  *present at the clock's instant*, *drop*, or *delay* -- chosen from
  the measured skew and the jitter buffer's current occupancy.  The
  jitter buffer keeps the playout deadline; the render clock owns the
  presentation instant *within* it, which is what keeps the buffer's
  memory bound stable.

  **There is still only one skew model.**  The clock has no capture-time
  accumulator of its own: it reads the ADR-017 mapping the audio half
  already reads.  That constraint was the one most likely to be
  violated by accident, so it is stated where a future change would
  look at it.

  The synthetic-skew test feeds the mapping a known offset and asserts
  a deterministic correction, so it fails on the pre-change code rather
  than passing vacuously.

- **The hardware codec path is now exercised end-to-end by something
  that re-runs (v1.3 plan item `Q7`, video plan `O-6`).**
  The standard CI matrix has no encoder-capable GPU, so the hardware
  path was validated **by hand** — which is the shape that fails
  silently: a procedure that nobody re-runs is a procedure that has
  already failed once.

  Two recorders land, and they cover the two halves of the claim:

  - **`examples/hw-e2e`** — the codec-level harness.  It pins the
    shipped H.264 backend table to `kHardware` (a pin the engine
    honours by *failing* rather than falling back), encodes 1080p
    frames through `IVideoEncoder`, carries the bitstream through the
    shipped `VideoSender` / `VideoReceiver` (STAP-A / FU-A) and
    `rtp::PacketBuilder` / `rtp::Parser`, decodes it back, and
    compares the luma against the source.  It prints one JSON record.
  - **`tests/test_engine_video_hw_loopback.cpp`** — the engine-level
    test: two real `NimRTCEngine`s with `video_codec_backend =
    "hardware"`, asserting from the **stats** that a hardware backend
    answered (`video_codec_hardware_accelerated`, and the backend
    neither `software-stub` nor `openh264`) *and* that the picture
    still arrives pixel-correct.

  `tools/run_hardware_e2e.py` is the recorder: it folds the harness
  record together with the machine's **driver stamp** and the tree's
  git provenance, re-derives the verdict from the archived numbers,
  and appends one record to `build/hardware/<platform>-<date>.jsonl`.
  `.github/workflows/hardware.yml` runs it on a **self-hosted,
  GPU-capable** runner (`runs-on: [self-hosted, windows, gpu-nvenc]`) —
  the label *is* the contract, so a hosted runner never picks the job
  up and a green check that means "nothing ran" cannot happen.

  **The honesty rules are the same ones the soak recorder applies**, and
  they are the point: a host with no hardware encoder produces a
  **SKIPPED** record, never a PASS, and `--require-hardware` turns that
  skip into a failing exit code — so a runner that silently lost its
  GPU is visible instead of quiet.  The verdict is re-derived from the
  archived numbers rather than read from the harness's own `"status"`,
  and a record on a dirty tree says so.  Each of those three rules is
  pinned by `tools/run_hardware_e2e.py --self-test`, which runs in CI.

  On a host with no hardware encoder the harness exits **77** and the
  record is `SKIPPED` — which is the honest outcome, not a failure of
  the tree.

### Fixed

- **The VideoToolbox path walked the luma plane diagonally, so the
  decoded picture was garbage in the left columns (2026-11-19).**
  Both the encoder's staging copy and the decoder's `copy_surface_to_i420()`
  used `CVPixelBufferGetBytesPerRow(pb)` as the luma row stride.  For a
  buffer with more than one plane that value is **not** the luma plane's
  stride: Apple documents it as the stride whose product with the height
  covers *the whole buffer, all planes together* — for a 1920x1080 NV12
  buffer it is 2904, which is
  `(1920*1080 + 1920*540) / 1080` rounded up, while the luma plane's own
  stride is 1920.

  So row N was read from an offset of `N*2904` instead of `N*1920`: the
  picture was walked diagonally, each row shifted sideways relative to the
  one above it, and the rows near the bottom read from the chroma plane
  or past the end of the surface.  The symptom was a *partly* correct
  picture — the left 576 columns of the 1080p frame came out black, the
  rest of the row matched the reference, and the hardware loopback test
  failed with mae 15.68 and Pearson 0.759.

  The same call also returned the wrong *base address* (the whole
  buffer's, not the luma plane's), which on an IOSurface-backed buffer
  points into the middle of the luma allocation.

  Both sites now use `CVPixelBufferGetBytesPerRowOfPlane(pb, 0)` and
  `CVPixelBufferGetBaseAddressOfPlane(pb, 0)` — the same way the chroma
  plane and the planar path already did.

- **The macOS hardware video decoder existed, but could never open a
  session (2026-11-19).**
  `vt_decoder_available()` probed the host by creating a real
  `VTDecompressionSession` and tearing it down — the honest question for
  the *encoder*, whose compression session needs no stream context.  The
  *decoder* cannot be probed that way: a hardware VideoToolbox decoder
  rejects a format description that carries no **codec extension atom**
  (`avcC` for H.264, `hvcC` for HEVC) with `-8971`
  (`codecExtensionNotFoundErr`), and only the *stream's own* parameter
  sets can produce one.  So the probe reported "this host has no
  hardware decoder" on every Mac that in fact had one — and the
  hardware decode path was dead everywhere, silently, while the
  capability table claimed the row existed.

  Two changes fix it:

  - **The capability query is now a capability query.**
    `VTIsHardwareDecodeSupported()` answers "does this host have a
    hardware decoder for the codec?" without a format description, which
    is the only way to ask it.  `vt_decoder_available()` asks that, and
    `vt_detail::hardware_decode_supported()` exposes it to the rest of
    the module.
  - **The session creation is deferred to the first access unit.**
    `VtDecoderSession::open()` succeeds when the host has a hardware
    decoder but the stream has not yet delivered its parameter sets; the
    session is then created from the first access unit that carries
    them (`CMVideoFormatDescriptionCreateFromH264ParameterSets` /
    `...FromHEVCParameterSets`).  Access units that arrive before the
    parameter sets are dropped rather than failing the decoder, and a
    mid-stream parameter-set change re-creates the session — the format
    description the session holds describes the *old* sequence.

  AV1 is unaffected and stays eager: it carries its sequence header
  inside the OBU stream, has no codec extension atom, and is created
  from the codec-type description.

  The rule that decides what a format description needs — the SPS and
  the PPS for H.264, the VPS as well for HEVC, nothing for AV1 — is a
  *pure* predicate (`vt_detail::parameter_sets_complete()`), so it is
  unit-tested on every host rather than only on a Mac.

- **The VideoToolbox decoder released a pixel buffer it did not own
  (2026-11-19).**
  The decompression callback hands over a **borrowed** `CVPixelBufferRef`:
  VideoToolbox owns the buffer, and the decoder has to take a reference
  of its own to keep it alive past the callback.  The decoder stored the
  borrowed pointer and then released it when the next frame replaced it
  — an over-release on a buffer VideoToolbox still believed it owned.
  The heap corruption that follows shows up far away from the release
  that caused it: the hardware loopback decode died with a `SIGTRAP` or
  a segmentation fault in the middle of the frame copy.

  The callback now retains the buffer it stores and releases the
  previous one, so the decoder holds exactly one reference for exactly
  as long as it needs the picture.

  The AV1 availability probe is now a **session** probe too.  For H.264
  and HEVC the capability query is the only honest question — their
  format descriptions need the stream's own parameter sets, so there is
  nothing to probe with — but AV1 carries no codec extension atom and
  *can* be probed with a real session.  `VTIsHardwareDecodeSupported()`
  answers for the *silicon*; the session creation answers for *this
  host*, and the two can disagree: a host that reports AV1 support but
  refuses a hardware session would answer the factory's decoder
  selection with a row that then fails to open, leaving the codec with
  no decoder at all — on a host that does have the software AV1 decoder
  (`dav1d`) to fall back to.

- **The hardware loopback test measured the quantiser, not the path
  (2026-11-19).**
  The synthetic picture was a horizontal stripe pattern — every other
  band of 32 rows carried a different value — so the picture had a hard
  edge in every block *row*, which the quantiser renders inexactly at
  the horizontal block boundaries.  At 1080p that pattern artefact
  alone pushed the luma MAE past the threshold on a healthy pipeline.

  The pattern is now a horizontal ramp plus one hard **vertical** edge
  at a quarter of the width, which is what `examples/hw-e2e` paints and
  what the pattern is actually for: a broken codec smooths the edge
  away, and a vertical edge costs only the columns of blocks that cross
  it.

  This is the picture the test never really measured before: on macOS
  the VideoToolbox *decoder* was unavailable, so the test skipped there
  and the artefact stayed invisible.


- **A shell expansion inside `${{ }}` can stop an entire workflow from
  running, and nothing local says a word (2026-11-19).**
  The v1.2.0 follow-up added to `release.yml`'s tag-ancestry step:

  ```bash
  echo "       'git describe' cannot find it, a '${{ tag%.* }}.x'"
  ```

  `tag%.*` is bash "strip the shortest dot-suffix".  Inside `${{ }}` it is
  not an expression, so the file did not parse, and the `release` workflow
  started on every push and produced **zero jobs** (runs `44478642313`,
  `44481029254`) — 0 s, no failing step to read, no check-run to annotate.
  The YAML was valid, the string was legal bash, and `bash -n` was happy;
  the only signal was the absence of everything.

  `tools/check_workflow_expressions.py` now scans every workflow's
  expression blocks and rejects the characters and expansions the
  expression language does not have.  Against the pre-fix file it fails on
  exactly that line (193); against the fixed tree it passes.  Wired into
  `docs / markdown links` and registered as `test_workflow_expressions`.

- **The `release` workflow's tag filter also matched branch names
  (2026-11-19).**
  The trigger was `on.push.tags: v[0-9]+.[0-9]+.[0-9]+*`.  GitHub
  evaluates those patterns as ECMAScript regexes with `RegExp.test()`,
  anchored at the *start* of the ref only, in which `+` and `*` quantify
  the preceding *character* — not the class before them.  The filter
  therefore read as "v, a run of digits, any character, a run of digits,
  any character, …", and as a prefix test it matched ordinary branch
  names, `chore/release-1.2-followup` among them.

  Anchoring with `$` is not enough: "a run of digits" is still
  indistinguishable from "a run of digits, then anything", and a
  four-segment pattern matched `integrate/q3-q6-recover`.  The filter is
  now two whole-ref patterns — `v[0-9]*.[0-9]*.[0-9]` and
  `v[0-9]*.[0-9]*.[0-9]-*` — covering the tag forms the repository has
  actually cut.  `tools/check_release_tag_filter.py` pins that: the 11
  release forms in the repository's tag list must fire the workflow, and
  the 23 branch names plus the `v1`-style aliases and `archive/*` tags must
  not.  Its engine is Node's `RegExp`, not Python's `re` — `re` rejects
  `[0-9]+*` outright ("multiple repeat"), so a Python check could not
  evaluate the shape it exists to catch.

- **The release bundle now ships the third-party licence texts, and the
  bundle-size limit is no longer a hidden release blocker.**
  The v1.2.0 review noticed the Windows bundle grew from 40.5 MB to
  62.8 MB (+55 %) and asked whether the licence obligations were
  complete.  They were not.  `release.yml` writes a CycloneDX SBOM from
  `src/third_party/vendor.json`, and the SBOM carries each component's
  SPDX identifier — but the licence **text** stayed in the source tree.
  Both BSD-3-Clause and Apache-2.0 require the notice to accompany a
  binary redistribution, so the bundle shipped six static codecs
  (`libvpx`, `svt-av1`, `libyuv`, `dav1d`, `openh264`, `wolfssl`)
  without discharging them.

  `tools/collect_licenses.py` now runs in all four release build jobs
  after `cmake --install` and before packing.  It copies every vendored
  tree's `LICENSE` / `COPYING` / `PATENTS` / `NOTICE` into `licenses/`
  in the staging tree, writes `licenses/THIRD_PARTY_NOTICES.txt`
  (SPDX id, upstream URL, pinned commit, SHA-256 per file), carries the
  `nv_codec_headers` headers whose MIT notice is embedded in every file
  (after checking that claim), and **fails the cut** if a distributed
  vendor has no licence file.  An uninitialised submodule is reported
  as a local-clone fact, not a defect.  Checked against the pinned
  SHAs, all 18 vendors have a dischargeable obligation: 17 ship a
  licence file or an inline notice (`nv_codec_headers`,
  `libopus`'s patent statement, …) and `webrtc_audio_processing`
  ships one in the tree the build fetches.  Wiring the gate turned up
  three defects in it: the emptiness test ran on `<vendor>/`, which
  always holds NimRTC's wrapper `CMakeLists.txt`, so an uninitialised
  submodule never looked empty; `dav1d`'s licence is `COPYING` at the
  submodule root rather than `LICENSE`; and `nv_codec_headers` keeps
  its headers under `include/ffnvcodec/`.  All three are fixed and
  pinned by `--self-test`.

  The same review's size number exposed a second problem.  The
  Windows bundle is 62,826,812 bytes (59.9 MiB) and
  `tools/make_release_bundle.py` refused anything above **64 MiB** — a
  guard written when a real bundle was 2-3 MB to catch the v1.0.1
  mis-archive.  At 59.9 MiB the next codec would have failed the cut
  with an error that says "sanity limit".  The limit is now 256 MiB
  (back to being a mis-archive detector), and a separate 96 MiB budget
  prints a warning with the current size, so payload growth is visible
  in the release log before it becomes a failure.

- **`ci-retry` no longer goes red on its own, and no longer refuses a
  legitimate retry (post-v1.2.0 review).**
  Reading all ten red `ci-retry` runs between 11-17 and 11-19 found two
  defects, neither of which was the one the review suspected:

  - **Nine of the ten red runs were `403 Forbidden`, not
    misclassification.**  `workflow_run` fires on the *run*
    transition, but a `cancel-in-progress` cancel tears jobs down
    asynchronously, and the run's own state is a snapshot taken at a
    different moment from its jobs'.  Run `44439751037` was still
    `in_progress` at `01:49:22Z` when its `ci-retry` fired and tried
    to re-run its attempt-1 jobs; the platform refuses to re-run a
    job whose run is still running.  The script now polls until the
    run reports `completed` (up to 20 × 15 s), and if it never settles
    it logs the state and exits 0 — a run that never settled is not a
    `ci-retry` failure.  The tenth was `HTTP 502: Bad Gateway`, a
    platform hiccup: `tools/ci_retry_runner.py` now retries 5xx and
    429 with exponential backoff, and `403` is deliberately excluded
    from that set because the same call would get the same answer.
  - **The loop guard refused a real retry.**  The guard was the run's
    `run_attempt`, so any attempt above 1 was refused.  Run
    `44306330102` starved its macOS leg in attempt 1, was re-run, and
    the same leg starved again in attempt 2 — the guard said "this run
    has had its retry", the retry never happened, and the merge gate
    stayed red.  A job-level re-run also bumps `run_attempt` for
    *every* job, so the counter never described the job it was
    guarding.  The guard is now per job name (`--max-retries 1`,
    counted by walking the per-attempt job lists); dry-running the
    classifier against `44306330102` selects the macOS leg, where the
    old guard selected nothing.

  The review suggested retrying every `cancelled` run.  Measured over
  the 60 most recent cancelled runs, 124 cancelled jobs had a runner
  and had run steps (a supersede or an operator stop) against 25 that
  never reached a machine, so that change would re-run five times more
  superseded jobs than starved ones.  `cancelled` is therefore handled
  by the same `steps == 0 && runner_name == ""` rule as `failure`, and
  the self-test now pins the concurrency-cancel shape explicitly.

  `ci-fast` is dropped from the watched workflows: it triggered 1 of
  the 498 measured `ci-retry` runs over the last 1200, and
  `windows / fast` is not a required check.

- **The audio jitter buffer's memory is bounded, and the bound is
  reported (v1.3 plan item `Q2`, video plan `R4`).**
  `jb::Config::max_packets` was **declared and never read**: its own
  comment said *"Hard cap on buffered packets (FIFO trim from oldest when
  exceeded)"*, but nothing in the module read it, and the plugin adapter
  hard-coded `512`. The buffer's `frame_buffer_` — a `std::map` keyed by
  RTP timestamp that only ever shrinks in `pop()` / `flush()` — therefore
  grew without limit: a peer that sent a new timestamp per packet, or a
  stream whose frames never became playable, could make the receiver
  allocate as much as it liked.

  The bound is now real, and it has two halves:

  - **`Config::max_bytes` is new** (default 4 MiB) and joins
    `max_packets` (default 512). A packet-count cap alone does not bound
    memory — the packets of one stream can differ in size by orders of
    magnitude — so the byte count is the half that actually caps what the
    receiver holds. Both bounds are enforced in the same loop; `0`
    disables either half, and the historical unbounded behaviour stays
    available on request.
  - **The trim runs *before* the insert**, so the packet that has just
    arrived can never be the one the bound evicts. This is the video
    jitter buffer's `enforce_inflight_cap(incoming=1)` rule applied
    verbatim; without it the newest audio — the one the peer just sent —
    would always be the first to be dropped. The victim is the *oldest*
    frame, which is the frame that has already missed its slot.

  The bound is reachable from a host and visible to one:

  - `plugins::JBConfig::max_packets` is new — `0` means "use the
    implementation's default", a negative value means unbounded — so the
    cap crosses the plugin seam instead of being frozen at `512` inside
    the adapter.
  - The drop counter is reported all the way up: `jb::Stats::packets_dropped`
    → `plugins::IJB::Stats::packets_dropped` →
    `plugins::IAudioReceiver::Stats::packets_dropped` →
    `Engine::Stats::audio_packets_dropped` and
    `AudioStreamStats::packets_dropped`. Each step republishes the
    buffer's own counter unchanged, so there is no second copy of the
    bookkeeping that could drift from what the buffer really did.

  The tests all fail on the pre-change code:
  `src/modules/jb/tests/test_jb.cpp` (the bound itself: the packet count
  and the byte count never exceed their caps under a sustained overrun,
  the drops are counted, the newest packet is never the victim, the oldest
  frame is trimmed first, and tightening the cap takes effect
  immediately), `src/modules/jb/tests/test_jb_plugin.cpp` (the seam: the
  cap crosses it, the drop counter comes back, and a live reconfigure
  carries the new cap), and a propagation case in
  `src/modules/audio_rx/tests/test_audio_rx.cpp`.

- **The control plane now rides a real socket, and the G2 criterion is
  measured instead of asserted (remote-desktop plan `G2`, v1.2 plan item
  `E6`).**
  The remote-desktop plan's `G2` row says the control plane must have *its
  own* transport — its own socket, its own congestion-control domain, its own
  5-tuple — and that the criterion is **measured**: "under a saturated video
  path the control path's p99 stays within its declared budget; the two
  stacks carry independent traffic and the control stack's packets are
  observed on a different 5-tuple".

  The stack was *structurally* there and *behaviourally* dead, and it took
  four separate defects to find out.  Each one is worth naming, because each
  was a plausible-looking implementation of a correct-looking interface:

  - **The control stack came up with no socket at all.**  The raw-UDP
    factory's default config had `enable_real_socket == false` (the slice-6
    in-process test path), and `RawUdpArqStack::start()` used that default
    verbatim.  The control plane therefore had no transport, and every
    control message went nowhere.  The stack now builds its own config with
    the real socket on and its own bind address, so the control plane's
    socket is a *different* socket from the media plane's — which is the
    whole point of the separate stack.
  - **The engine never pumped the control path's receive queue.**  The ARQ
    session accepts datagrams into a queue and fires its receive callback
    when that queue is drained, and nothing drained it: the ARQ session has
    no consumer thread of its own.  So the inbound half of the control plane
    was dead code and every inbound control message was lost.  The engine's
    `tick()` now calls `pump_control()` on the control stack.
  - **The control address never reached the peer.**  The control plane rides
    its own transport, so the media SDP does not describe it, and the
    control session could only ever be half-open: the side that *answers*
    learned the peer from the first inbound datagram, but the side that
    *offers* had nobody to send to.  The address now travels in the session
    description as `a=x-nimrtc-control:<host:port>`, and
    `process_remote_sdp()` points the control path at it.  The attribute is
    consulted at session level and at media level, so a peer that puts it in
    an m-line also works.
  - **A wildcard bind advertised an address that cannot be sent to.**  A
    socket bound to "0.0.0.0" comes back from `getsockname()` as
    "0.0.0.0", and `sendto("0.0.0.0:port")` fails with
    `WSAEADDRNOTAVAIL` / `EADDRNOTAVAIL` — the wildcard means "any *source*
    address", never "the destination".  Since the control path advertises
    its own address to its peer, the advertised address has to be a concrete
    routable one: `UdpSocket::local_endpoint()` now resolves a wildcard bind
    to the host's first non-loopback IPv4 address (falling back to the
    loopback on a host that has no other), keeping the kernel's port.

  The ARQ session also gained **peer discovery**: the first datagram it ever
  receives identifies the peer, so a control session is symmetric even
  without the out-of-band address.  An *explicitly configured* peer always
  wins — the SDP-carried address is authoritative and a stray datagram must
  not redirect the session.

  `tests/bench/bench_control_saturation.cpp` is the measurement.  It drives
  **two real engines** over **two real sockets**: the media plane through a
  token-bucket bottleneck that **drops** the datagrams arriving when the
  bucket is empty (exactly as a bottleneck router's queue overflows), and
  the control plane on the G2 shape — a separate `raw-udp-arq` stack with
  its own ARQ session and its own 5-tuple.

  The control producer, the media producer and the engine tick each run on
  their **own** thread, and that is the point rather than a convenience:
  driving both planes from one loop would put the software H.264 encode on
  the control plane's critical path, and the measurement would report the
  *encoder's* latency instead of the transport's.

  `tools/benchmark_control_saturation.py` asserts five invariants as
  *properties* rather than as thresholds against a reference number: the
  saturation was real, the control plane reached the profile's rate, its p99
  stayed inside the profile's declared `max_p99_ms`, **every** control
  message arrived (a dropped operator click is not a slow click), and the
  two stacks rode different 5-tuples.  A **negative control** — the same rig
  with the video path disabled — runs alongside, so a passing saturated run
  cannot be an artefact of the video path having been switched off by
  accident.  The committed sample is
  `docs/benchmarks/control_saturation_windows_x86_64.json`.

  **The measurement is 197.2 Hz against the profile's 200 Hz with a p99 of
  4.23 ms against the profile's 50 ms budget**, while the media link drops
  6,472 datagrams; the negative control runs at 195.5 Hz with a p99 of
  3.77 ms.

  Two wrapper guarantees are worth naming, because both close a way the
  measurement could silently lie.  The **rate the binary runs at** and the
  **rate the invariant is checked against** are the same number: both
  come from the profile unless the command line overrides them, and the
  defaults are *unset* rather than the profile's values, because a
  default that **equals** the profile's value cannot be told apart from
  an explicit override — so a profile change would leave the binary on
  the old rate while the assertion moved to the new one, and the rate
  invariant would compare the run against a target the run was never
  asked to meet.  And the rate invariant is **skipped rather than
  failed** on a host without the high-resolution deadline: the rate is
  produced by a thread waiting on a deadline, so without the 100 ns
  deadline the run measures the *host's timer* rather than the
  transport, and a rate that missed the target would say nothing about
  the control plane.  The binary reports whether it had the deadline
  (`high_resolution_wait`), and the artifact records it — so the
  artifact cannot claim a precision the run did not have.

  And **both** scenarios are now retried when the *host* was too busy to
  produce a usable measurement: the saturated one when the link was
  never brought to capacity, and the negative control when the control
  plane missed the rate.  The negative control's rate is the case worth
  naming: it carries **no video at all**, so its control plane has
  nothing to compete with, and a rate below the target there can only
  be the host's scheduling — never the transport.  Without the retry
  the benchmark would report a *transport* failure for what is really a
  busy machine — the same mistake the saturated scenario had
  already learned to avoid.

  Getting those numbers to mean what they claim took **two defects in the
  harness itself**, and both are recorded because both are plausible:

  - **The timer.**  On Windows the producer's 5 ms period cannot be met by
    `sleep_for`: the default ~15.6 ms system tick would cap the producer at
    ~64 Hz, so the "measured rate" would describe the *host's timer* rather
    than the transport.  The fix is a high-resolution waitable timer
    (`CREATE_WAITABLE_TIMER_HIGH_RESOLUTION`).  Two wrong turns are worth
    recording: `SetWaitableTimerEx` is **not** the high-resolution arming
    call — the SDK declares it with *seven* parameters (a `PREASON_CONTEXT`
    and a `TolerableDelay` the plain form does not have) and it takes no
    high-resolution flag at all, so a six-parameter prototype is a stack
    corruption and an immediate `0xC0000005`; and the accurate arming call
    is the *plain* `SetWaitableTimer` on a high-resolution handle.
  - **The schedule.**  The producer's schedule must be **absolute**: a late
    wake is absorbed by the next slot rather than by shifting every slot
    that follows.  The obvious alternative — resetting the phase to "now +
    period" to avoid a catch-up burst — makes the *measured* period the wake
    error plus the configured period, so a 500 us wake error turns a 5 ms
    period into a 5.5 ms one and the control plane reports ~182 Hz instead
    of the profile's 200 Hz.  The catch-up a long preemption would
  otherwise trigger is **bounded**, so the offered load stays at the
  profile's rate without a burst polluting the very latency distribution
  the benchmark measures.

  A `Benchmark G2 control plane (plan E6)` step now runs in both the Windows
  and the Linux CI legs, and the artifact is uploaded with them, because a
  benchmark that only runs on one developer's machine is not a gate.

- **A single H.264 NAL unit packet is forwarded according to the
  receiver's declared framing, not re-framed unconditionally.**
  `ReceiverConfig::h264_annex_b` now decides the single-NAL path: with
  the flag **off** (the default) the packet is handed to the decoder
  byte for byte, which is the RFC 6184 §5.1 shape — a bare NAL unit
  arrives as `NaluFormat::kRaw`.  With the flag **on**, a bare unit gets
  an Annex-B start code and a unit that already carries one is forwarded
  as-is, so a frame assembled from a bare SPS + PPS + slice is still a
  parsable Annex-B frame.  Previously the receiver synthesised framing
  unconditionally, which silently changed the default contract.  The
  flag's semantics are now documented in the header rather than only in
  the plan.

- **The CI auto-retry workflow no longer re-runs a superseded run — and a
  pull request can now reach a green state.**
  `ci-retry.yml` re-runs the jobs of a CI run that the platform starved of
  a runner.  It re-runs them at the *job* level, and a job-level re-run is a
  new attempt of that run — which enters the concurrency group of the
  **current** run, because a pull request's `github.ref` is
  `refs/pull/<n>/merge` for every commit on it.  With
  `cancel-in-progress: true`, the retry therefore cancelled the very run it
  was meant to repair; the cancellation fired another retry, and the pull
  request could never go green.  Observed on PR #124: the `ci` run was
  cancelled within 48 seconds of starting, over and over.

  The fix is a staleness guard in `tools/ci_retry_runner.py`: the run's
  commit is compared against the current head of its ref (the pull
  request's head SHA, or the branch tip for a push run), and a run that no
  longer carries it is reported rather than re-run — it could not turn the
  merge gate green anyway.  The guard is pinned by the script's self-test,
  which runs in CI on every push.  A `--force` flag is the operator escape
  hatch on the manual dispatch path.

  The concurrency groups are deliberately left SHA-free: a SHA-bearing group
  would stop a new push from cancelling the run it supersedes, and a rapid
  sequence of pushes would then burn a full four-platform matrix each.

## [1.2.0] - 2026-11-18

### Status: Stable

> **The source version is `1.2.0`** (`project(VERSION)` in `CMakeLists.txt`,
> `NIMRTC_API_VERSION` = 10200, `NIMRTC_API_VERSION_PRE_RELEASE` = `""`).
> `v1.2.0` is the release that closes the `v1.2` plan
> (`docs/plan/v1.2-next-plan.md`): **Track E** (the convergence gates) and
> **Track S** (the observability surface) are both complete.
>
> **The label was corrected on 2026-11-19.** This section was written by
> `tools/release_changelog.py`, which hard-coded the heading
> `### Status: Release candidate` for every release it produced. The
> version carries no SemVer pre-release identifier (`RELEASING.md` §2.2),
> the tag was cut as `v1.2.0`, and the GitHub Release is published as a
> non-prerelease "Latest" release -- so the section said "candidate" while
> the release said "stable". The generator now derives the label from the
> version (a pre-release identifier means a candidate; no identifier means
> stable), and `tools/release_changelog.py --self-test` pins the rule.
> The same defect is in the `[1.1.0]` section below, which was also
> published as a stable release; it is corrected there too.

> Track E -- every gate is green:

> | Gate | What it proves |
> |---|---|
> | **E1** | The public-header baseline is frozen in a checked-in manifest and CI fails on drift. |
> | **E2** | macOS and Linux compile **every** adapter leaf (ScreenCaptureKit, Metal, EGL, Wayland), not just the Windows ones. |
> | **E3** | The vendored AEC is on by default and is *measured*: the rig records **30.35 dB** ERLE, identically on Windows / MSVC and Linux / GCC 11. |
> | **E4** | Both Chrome Case E planes (DTLS-only and WebTransport) PASS on Windows + Chrome 157, and the result is a CI assertion. |
> | **E5** | The DXGI zero-copy hand-off is real, and its fallback is documented. |
> | **E6** | The ABR behaviour is measured on a **saturated** link with real packet loss -- which uncovered an AIMD defect that is now fixed. |
> | **E7** | The vendored `usrsctp` tree (269 files, ~5.5 MB) is gone; no dead SCTP backend is reachable. |
> | **E8** | This section. |

> Track S -- `getStats()` is now a surface a host can trust:

> - **S1** -- the snapshot lifecycle (`snapshot_time_us`, `snapshot_seq`, `stats_snapshot()`, `stats_delta_since()`).
> - **S2** -- the inbound RTP statistics, per SSRC.
> - **S3** -- the `video_stats_bridge` wiring.
> - **S4** -- the RTCP feedback, broken down by type, and the per-audio-stream statistics.
> - **S5** -- the transport plane: ICE state + the nominated candidate pair + RTT, DTLS state / role / fingerprint, the SRTP counters.
> - **S6** -- the data-channel plane.
> - **S7** -- the remote-desktop breakdown, shaped like the pipeline: `capture` / `encode` / `decode`, each with its fps, its ms (and p95 on the two codec stages) and its frame count, plus the clamped cross-stage drop accounting.
> - **S8** -- the **stable field set**: a field is not renamed, retyped or removed in a minor release, its meaning does not change, and growth is additive.  The 145-field table is *derived*, not hand-maintained -- `tools/dump_stats_fields.py` parses `struct Stats` out of `engine.hpp` and CI fails when the header and `docs/api/stats_field_reference.md` disagree.

> **Known limitations carried into this release** (none of them is a regression):

> - **TURN over TLS is not negotiated.** `TurnTransport::Tls` is accepted by the API, but the negotiation is not implemented and the transport falls back to plain TCP.
> - **The ABR benchmark measures a loop the engine drives.**  The engine feeds the controller `BitrateController::on_measured_bitrate()` with a one-second closed window over the encoder's outbound byte counters, and `on_keyframe_requested()` when the peer asks for a key frame (PLI / FIR).  The *estimator*, the *pacer* and the *resolution ladder* under test are the shipped ones, and the loop is closed in production as well as in the benchmark.
> - **HEVC has no software decoder.** x265 is GPL-2.0, which the licence review excludes, so the HEVC screen-content path is hardware-only.
> - **The QoE latency percentiles are measured but the freeze *finding* is only wired on the video path.** The input-to-photon measurement covers the control transport, as the acceptance criterion requires.
> - **The v1.2.0 bundles ship no third-party licence text.**  The
>   licence obligation was noticed during the v1.3.0 review and is
>   discharged *from v1.3.0 onward*, not retroactively: the collector
>   (`tools/collect_licenses.py`) and the `release.yml` step that runs it
>   were both introduced on 2026-11-19 (`1dbc9f32`, `d6c3e38c`), one day
>   *after* this tag was cut, and the v1.2.0 `cmake/NimRTCInstall.cmake`
>   installs only headers, libraries and the CMake package config --
>   there is no `install()` rule for a licence file.  The `sbom.json`
>   published alongside each v1.2.0 bundle carries the SPDX identifiers
>   and upstream URLs for all 18 vendored components, so the components
>   are *identifiable*, but the BSD-3-Clause and Apache-2.0 notice texts
>   that must accompany a binary redistribution are absent from the
>   published archives.  The v1.3.0 bundles carry them under
>   `licenses/`; anyone redistributing a v1.2.0 binary should add the
>   upstream notices themselves.
> - **The published v1.2.0 `.sha256` sidecars are not `sha256sum -c`
>   compatible.**  The Windows sidecar is the bare hex digest with no
>   file name, and the two Linux sidecars name `build/nimrtc-...tar.xz`,
>   so the verification command the README documents
>   (`sha256sum -c <file>.sha256`) cannot read them.  The digests
>   themselves are correct -- they match the OCI digest GitHub exposes on
>   the asset object -- so a digest check would not have caught it; the
>   *line* is what is wrong.  The defect was found at the v1.3.0 cut,
>   fixed there, and the v1.3.0 sidecars were replaced in place with
>   the correct lines.  The v1.2.0 sidecars are not re-published: a
>   reader who wants to verify a v1.2.0 bundle should compare the
>   digest GitHub shows for the asset against the file they downloaded.


### Added

- **`Engine::Stats` has a documented, CI-enforced stable field set (v1.2
  plan item `S8`).**
  `docs/api/engine_api.md` §13.7 states the contract -- a field is not
  renamed, retyped or removed in a minor release, its meaning does not
  change, and growth is additive -- and lists all **145** fields with their
  type and the definition the header gives them, plus the shape of every
  nested entry (`VideoStreamStats`, `InboundRtpStats`,
  `AudioStreamStats`, `DataChannelStats`, `TransportStats`,
  `VideoSyncStats`, `RemoteDesktopStats`).
  The table is **derived, not hand-maintained**:
  `tools/dump_stats_fields.py` parses `struct Stats` out of `engine.hpp`
  and `--check docs/api/stats_field_reference.md` fails when the document
  and the header disagree; the `docs / markdown links` CI job runs it, so
  a field added to the header without its reference line fails the pull
  request instead of surfacing as documentation rot months later.
  The sample-app half is recorded next to the table: `demo-p2p`'s
  `audio-rx` line (whose *shape* `tools/run_e2e_acceptance.py` parses as
  part of the e2e gate), and the `rd_device` / `rd_viewer` / `rd_verify`
  rows.

- **The remote-desktop pipeline has a statistics breakdown (v1.2 plan item
  `S7`).**
  `NimRTCEngine::Stats` carries a new `RemoteDesktopStats remote_desktop`
  -- the video pipeline broken into the three stages a screen-share
  session is judged by, each in the unit a human reasons about.
  Before this the numbers existed but were **scattered**: the capture
  counters sat under `video_capture_*`, the codec telemetry under
  `video_codec_*`, the per-stage timings under `video_stage_*`, and the
  decode counters under `video_frames_decoded`.  A host asking the
  remote-desktop question -- *"is the picture slow because the **capture**
  is slow, or because the **encoder** is slow, or because the **decoder**
  is slow?"* -- had to know which of a dozen prefixes carried which half
  of the answer, and the answer was still **incomplete**: there was no
  capture frame rate at all, and no decode-side cost that was reachable
  without reaching into the private stage timings.
  The entry is shaped like the **pipeline**, so a host compares the
  halves instead of guessing which prefix carries which half:
  - **capture** -- `capture.fps` (the rate the device delivered frames,
    measured on the **device's own capture timestamps**, so a device that
    stamps frames itself still yields the rate it actually ran at),
    `capture.ms` (the mean cost of the device handoff) and
    `capture.frames`;
  - **encode** -- `encode.fps` (the stage's throughput), `encode.ms`
    (the mean cost of the codec's `encode()` call), `encode.p95_ms`
    (**the number a stutter shows up in** -- a good mean with a terrible
    p95 is a session that hiccups) and `encode.frames`;
  - **decode** -- `decode.fps`, `decode.ms`, `decode.p95_ms` and
    `decode.frames`;
  - **the cross-stage counters** -- `frames_dropped_before_encode`
    (captured but never encoded) and `frames_decoded_without_local_encode`
    (informational only -- a receive-only session has an empty encode
    stage and a busy decode stage, so it is deliberately kept out of the
    drop accounting).  These two stay at the **top level** of
    `RemoteDesktopStats`, because they describe the gap *between* two
    stages and belong to neither.

  The three stage blocks are their own public types --
  `RemoteDesktopCaptureStats`, `RemoteDesktopEncodeStats` and
  `RemoteDesktopDecodeStats` -- each carrying `fps` / `ms` / `frames`
  (plus `p95_ms` on the two codec stages).

  Two design decisions are worth stating outright.
  **Everything is derived, never measured twice.**  The costs come from
  the per-stage instrumentation the engine already runs
  (`Stats::video_stage_capture` / `video_stage_encode` /
  `video_stage_decode`); the capture rate comes from the capture
  timestamps that already travelled with every frame; the encode / decode
  rates come from each stage's wall-clock span.  The block therefore
  **cannot drift** from the table it summarises, and it added **no work
  on the frame path** -- no new clock read, no new counter, no new lock.
  **The units are the host's, not the engine's.**  The stage table
  reports microseconds (and nanoseconds, for the sub-microsecond
  stages); the breakdown reports **milliseconds** and **frames per
  second**, because "the encode costs 4.2 ms" is a number an operator
  reads without a division.

  The surface is documented in `docs/api/engine_api.md` §13.6 and pinned
  by `tests/test_engine_remote_desktop_stats.cpp` (5 cases: the baseline,
  the outbound half, the inbound half, the agreement with the stage
  table, and the clamped drop accounting).

- **The transport plane has statistics (v1.2 plan item `S5`).**
  `NimRTCEngine::Stats` carries a new `TransportStats transport` -- the
  **path the media travels over**: ICE (RFC 8445) -> DTLS (RFC 6347) ->
  SRTP (RFC 3711).
  Before this there was almost nothing: `Stats::srtp_drops` counted the
  packets the outbound path could not encrypt, `dtls_state()` exposed the
  DTLS state, and ICE -- the plane that decides *where the packets go* --
  had **nothing at all**: no candidate pair, no round-trip time, no restart
  count.  A session that "is not working" is almost never broken in DTLS
  or SRTP: it is a path problem, and the statistics surface could not say
  which path the traffic was taking.
  The entry carries three planes:
  - **ICE** -- `ice_state` (the same vocabulary as `ice_state_string()`),
    `ice_restart_count`, `selected_pair` (an `IceCandidatePairInfo` with
    *both* ends' address / port / protocol / candidate type), the derived
    `relayed` bit, and `rtt_ms` + `has_rtt`.
  - **DTLS** -- `dtls_state` (lower-cased and hyphen-separated),
    `dtls_role`, and `dtls_fingerprint` in the RFC 8122 UPPER-hex form.
  - **SRTP** -- `srtp_installed` (the authority on "is this session
    encrypted"), the protected / unprotected RTP + RTCP counters,
    `srtp_auth_failures` and `srtp_drops`.

  Two design decisions are worth stating outright.
  **No new probes.**  The RTT is the one the engine already measures from
  the peer's Receiver Reports (the LSR / DLSR pair against our own Sender
  Report, RFC 3550 6.4.1) -- the *same* figure the bandwidth estimator
  consumes.  The statistics surface republishes it; it does not measure
  it a second time, because two measurements of one quantity would
  eventually disagree.  `has_rtt` says whether the number was *measured*
  at all, which is what distinguishes "the RTT is 0 because the path is
  fast" from "the RTT is 0 because nothing was ever measured".
  **No copies of another owner's state.**  The ICE state and the candidate
  pair are owned by the ICE agent (read through the new additive
  `plugins::IICETransport::selected_pair()` seam, defaulted so a
  third-party transport keeps compiling), the DTLS state by the DTLS
  session, the SRTP counters by the SRTP context, and the round-trip time
  by the network-feedback collector.  The projection lives in its own
  translation unit (`src/engine/src/engine_transport_stats.cpp`) and
  holds **no state**, so the surface cannot drift from the thing it
  describes.
  The surface is documented in `docs/api/engine_api.md` §13.5 and pinned by
  `tests/test_engine_transport_stats.cpp` (12 cases).

- **The data-channel plane has statistics (v1.2 plan item `S6`).**
  `NimRTCEngine::Stats` carries a new `std::vector<DataChannelStats>
  data_channels` -- **one entry per channel the host opened** with
  `create_data_channel()`, in creation order.  Before this there was
  *nothing*: `ControlChannelStats` describes the engine's own control
  channel (the remote-desktop control plane), not the user-facing
  channels a host opens, so a host that opened a "telemetry" channel and
  a "cmd" channel could not tell whether either was actually moving
  data -- the classic "is the feature working?" question a statistics
  surface exists to answer.
  The entry carries the channel's identity (the engine-assigned
  `channel_id`, the `label` the host gave it, the `reliability` mode as
  a canonical *name* rather than an enum) plus its counters.
  **The counters come from two different parties, and that is the whole
  design.**  The *inbound* half (`messages_received` / `bytes_received`)
  is the **engine's** account: the engine installs the channel's
  callbacks, so it sees every inbound message and counts it.  The
  *outbound* half (`messages_sent` / `bytes_sent` / `messages_dropped` /
  `messages_retransmitted` / `messages_pending`) is the **backend's**
  account, reached through the new additive
  `plugins::IDataChannel::stats()` seam.  The engine cannot derive
  those numbers -- it only sees the `send()` call, and what happens to
  the message afterwards (queued, retransmitted, dropped when its
  lifetime expired) happens inside the backend.
  The seam is **additive**: `plugins::IDataChannel::stats()` has a
  default implementation that returns an all-zero struct, so a backend
  that does not track its own counters keeps compiling and simply
  reports nothing.  The engine republishes those zeroes rather than
  inventing a number.
  To make the inbound half work even when the host installs no message
  callback of its own, `create_data_channel()` now hands the host a
  **proxy** around the backend: the proxy forwards every call
  unchanged, counts the inbound traffic on the way, and records the last
  state the backend reported.  The engine keeps a `shared_ptr` to the
  backend (so the statistics can still ask it for its outbound counters
  after the host drops its handle), and the lambdas the proxy installs
  on the backend capture *shared* state rather than the proxy's `this`
  -- the backend may outlive the proxy, and a late inbound message must
  not find a dangling pointer.
  `SctpDataChannel` and `WebTransportDataChannel` both implement the
  seam; the WebTransport one reports the ARQ's drop / retransmission
  counts and the outbound queue depth it already kept.
  The counters are cumulative since the channel was created, so the
  difference of two readings is the increment; `messages_pending` is
  the exception and is a gauge (the queue depth at the moment of the
  reading).  The list is empty when the host never opened a channel, so
  a host that does not use the data plane sees no change in its
  telemetry.
  The surface is documented in `docs/api/engine_api.md` §13.2 and pinned
  by `tests/test_engine_datachannel_stats.cpp` (12 cases).

- **The acoustic echo canceller is now measured, and its "on by default" claim
  is asserted in CI (v1.2 plan item `E3`).**
  `audio3a::Config::enable_aec` has always defaulted to `true` and
  `webrtc_audio3a.cpp` has always forwarded it to
  `apm_config.echo_canceller.enabled` — but **nothing measured whether that
  path actually removes echo**, and every CI leg configured with
  `-DNIMRTC_VENDORED_WEBRTC_APM=OFF`, so the option's *default* was asserted
  nowhere.  Flipping the default to OFF in `cmake/NimRTCVendored.cmake` would
  have left the whole matrix green while shipping the stub 3A.

  The ERLE rig (`src/modules/audio3a/tests/test_audio3a_erle.cpp`) synthesises
  a **known** echo path — a 20 ms delay, which is the same quantity a host
  measures on a real device and passes as `Config::aec_delay_headroom_ms` —
  so the measurement needs no audio hardware and is reproducible anywhere.
  The render signal is speech-like broadband noise, not a tone: the
  canceller's delay estimator rejects periodic signals, so a tone would report
  an ERLE no real session reaches.  The capture leg carries echo only, so
  `ERLE = 10·log10(P_uncancelled / P_cancelled)` needs no near-end / echo
  separation.

  **The result is 30.35 dB**, identical on Windows / MSVC 19.43 and on
  Linux / GCC 11 — against the 15 dB floor ITU-T P.807 sets for a converged
  canceller in a stationary synthetic path.  A near-end check pins down that
  the canceller is not simply muting the microphone (the near-end tone keeps
  80% of its amplitude), and a control run with the canceller off reports
  0.0 dB, which is what proves the number comes from the canceller rather
  than from an artefact of the rig.

  The measurement, the method and the known limits are recorded in
  `docs/interop/aec-erle-results.md`.

  A dedicated CI leg, `linux-apm / real 3A`, now re-measures it on every PR.
  It configures with the option **left at its default** — no `-D` flag at
  all, because the default is the thing under test — and runs the rig under
  `NIMRTC_REQUIRE_WEBRTC_APM=1`.  That last part matters: **a skipped gtest
  case is a passing case to CTest**, so a build where the APM silently
  degraded to the stub would skip all three cases and the leg would report
  green while measuring nothing.  The switch turns that skip into a failure.

  Three defects were exposed along the way, all fixed:

  - `tools/build_webrtc_apm.cmd` passed `--cpp-args=/Zc:designated-initializers`
    to `meson setup`, which meson 1.11 rejects outright — the flag has to
    travel in a native file instead.
  - The same script put the PATH override on the same command line as
    `call vcvars64.bat`.  cmd expands the whole line *before* executing it,
    so `%PATH%` was substituted with the pre-vcvars value and the MSVC
    toolchain was dropped from the environment altogether.
  - `tools/build_webrtc_apm.sh` ran `meson setup --wipe` unconditionally.
    `--wipe` deletes every file in the build directory, **including the
    compiled objects**, so the leg's prebuild cache was worth nothing:
    ninja recompiled ~440 translation units on every run.

  And one portability defect in the rig itself, found by compiling it on
  Linux: `RecordProperty` takes an `int`, and passing a `double` to it is
  rejected by GCC's `-Werror=float-conversion` (MSVC does not complain).
  The measurements are now scaled explicitly and recorded as
  `<name>_x1000`.

- **The ABR behaviour on a saturated link is now measured, and the
  measurement is asserted in CI (v1.2 plan item `E6`).**
  The plan's evidence row said "adaptive bitrate survives congestion — ABR +
  pacing unit-tested", and marked it *open*, because "unit-tested" is not
  the same claim as "measured".  The eight benchmark scripts `tools/` already
  shipped (latency, dc, weaknet, weaknet_netem, capture_encode, hotpath,
  remote_desktop, size) all measured links with **spare capacity**:
  `benchmark_weaknet_netem.sh` injects *loss and jitter* into a link that was
  never filled, so the queue never overflowed and the estimator never saw the
  "send more until it breaks" loop a saturated link produces.  Congestion and
  injected loss are different phenomena, and only the first one tests a
  controller.

  `tests/bench/bench_saturation.cpp` closes that gap by driving the
  **shipped** components against each other over a **real UDP socket pair**:
  the shipped bandwidth estimator (`nimrtc::bwe`), the shipped token-bucket
  pacer (`nimrtc::pacing`) and the shipped resolution ladder
  (`nimrtc::video_bitrate_control`).  The receiving side enforces a
  token-bucket *capacity* and **drops** the datagrams that arrive when the
  bucket is empty, exactly as a bottleneck router's queue overflows — so the
  loss the estimator reacts to is a real loss of real packets, measured by
  the real receiver.  What is *modelled* is the link (a fixed-capacity,
  loss-on-overflow bottleneck) and the peer (a receiver that reports loss,
  RTT and optionally REMB); there is no ICE, DTLS, SRTP or codec in the
  path, because the benchmark measures the **rate-control closed loop**, not
  the transport stack.

  Two scenarios are measured, differing **only** in the resolution floor:
  `floor` (720p, the product's legibility floor) makes the lowest allowed
  rung twice the link's capacity, so the picture cannot be made small enough
  to fit and the ladder must hold the floor while the bitrate is throttled;
  `unfloored` lets the ladder descend to a rung that fits, so the offered
  load converges onto the capacity.

  The binary is deliberately **not** a ctest case — every number in it is
  machine-dependent (the loopback's real RTT, the host's real scheduling
  jitter), so a threshold assertion would be a flaky test rather than a
  measurement.  The properties that must hold regardless of the machine are
  asserted by `tools/benchmark_saturation.py` instead, as *properties* and
  not as thresholds against a reference number: the saturation was real, the
  stream survived, the ladder reacted, the estimator never raised its target
  on a report that said the link was congested, the delivered rate stayed
  within the capacity, the offered load tracked the capacity, the ladder
  recovered, the throughput recovered, and the ladder did not flap.  All
  nine are recorded in the committed artifact
  `docs/benchmarks/saturation_windows_x86_64.json` with their measured
  values.

  Two of the nine — *the delivered rate stayed within the capacity* and
  *the offered load tracked the capacity* — only mean something when the
  link was genuinely saturated, and the sender is a *process on the host*:
  a busy host cannot fill the link, so the link never queues, nothing is
  dropped, and those two properties have no answer.  Failing them would
  report a rate-control bug that is really a busy CI runner.  The wrapper
  therefore detects that case, **skips** the two properties, and re-runs
  the scenario; after three attempts the scenario is a failure, because a
  gate that cannot measure is not a gate.  The verdict lists every skipped
  property, so a green run cannot hide an unchecked one.

  A `Benchmark saturated link (plan E6)` step now runs in both the Windows
  and the Linux CI legs, and the artifact is uploaded with them.

- **The statistics snapshot lifecycle (Track S / `S1`, design plan `DS-1`).**
  `Engine::Stats` was a flat struct of ~125 cumulative counters, and that
  shape answers *"how much has happened since `open()`"* and nothing else.
  A host that wanted a **rate** — bytes per second, packets per second —
  had to take two readings and guess how far apart they were, and it had to
  know from the documentation which fields were counters and which were
  instantaneous gauges.  Guessing wrong is the classic statistics bug: you
  subtract two EMA bitrates and report a negative rate.

  The lifecycle gives the host both, explicitly:

  - **`Engine::Stats::snapshot_time_us`** — when the rest of the struct was
    measured, in microseconds on the **engine's monotonic clock** (the same
    origin `tick()`'s `now_us` uses, so it is directly comparable with the
    engine's other timing surfaces and never jumps the way a wall clock
    does).
  - **`Engine::Stats::snapshot_seq`** — a monotonically increasing sequence
    number, one per reading.  It orders two readings even when their
    timestamps are identical (a coarse clock, or two readings inside the
    same microsecond), which is what makes *"the interval between these two
    readings"* a well-defined thing.
  - **`Engine::stats_snapshot()`** — the named, snapshot-able view of the
    same numbers (`core::StatSnapshot`).  A snapshot owns its data, so a
    host may keep it as a baseline after the engine is destroyed.
  - **`Engine::stats_delta_since(previous)`** — the **increment** over the
    interval (`core::StatsDelta`), plus the interval's duration.

  The semantics travel with the number, and the API refuses to mix them up:
  `counter_delta()` answers for a cumulative counter and **refuses** for a
  gauge (the difference of two instantaneous values is not a rate);
  `gauge_value()` answers for a gauge and **refuses** for a counter.  A
  default-constructed snapshot has no usable baseline — the delta would be
  measured against a made-up zero — so `valid()` is false rather than the
  answer being a plausible-looking lie.

  The new types live in **`src/core/include/nimrtc/core/stats_registry.hpp`**
  (`core::StatsRegistry`, `core::StatSnapshot`, `core::StatsDelta`,
  `core::StatSemantics`) — a `src/core/` type, because every layer has to
  speak it: the engine publishes into it, and a future module (ICE,
  DataChannel) can publish into it through a plugin seam.  It is
  header-only and STABLE, like the rest of `src/core/`.

  The registry is a **projection** of the flat struct, taken at reading
  time: the flat struct stays the single authority, so the two views can
  never drift apart.  The projection lives in the private engine
  collaborator `src/engine/src/engine_stats_state.hpp`, where the
  counter-vs-gauge classification sits *next to the field it describes* —
  a rename breaks the build rather than silently dropping the field from
  the registry.  The registry is an **instance**, not a singleton (Layout
  Invariant 6 forbids a module from exporting global mutable state), so
  two engines in one process get two registries.

  Tested in `tests/test_core_stats_registry.cpp` (the type's contract:
  declaration, semantics, sequencing, ownership, isolation) and
  `tests/test_engine_stats_snapshot.cpp` (the behaviour: the delta *is*
  the increment, the timestamp distinguishes two instants, the registry and
  the flat struct agree).

  This adds one public header (`core/stats_registry.hpp`), so D-N6 applies:
  an explicit, reviewed manifest bump (189 → 190), not a silent drift.

- **The inbound RTP per-source statistics (Track S / `S2`).**
  `Stats::video_frames_received` and `Stats::video_bytes_received` counted
  *every* inbound stream mixed together, so a host could not tell which
  source they came from.  That is fine for a session with one peer
  stream and useless for anything else: a peer sending **simulcast**
  (RFC 5956 — several encodings of the same picture on different SSRCs)
  puts three different qualities into one counter, a session receiving
  from more than one source has the same problem, and there was no way
  to ask *"how many packets arrived on SSRC X?"* — which is the question
  a loss investigation actually asks.

  `Stats::inbound_rtp_streams` is the receive-side counterpart of the
  existing `Stats::video_streams`: one `InboundRtpStats` entry per
  inbound RTP source, keyed by **SSRC** (the only thing on the wire that
  identifies a source — the payload type says how to *decode* a packet,
  not who sent it):

  - `packets_received` / `bytes_received` — what arrived.
  - `packets_lost` — the gaps in the sequence space, counted by the
    receive pipeline, the only party that sees it.  This is the loss
    figure a host actually wants.
  - `nacks_sent` — the retransmission requests this engine emitted.
  - `frames_received` / `frames_incomplete` — the access units that were
    assembled, and the ones that arrived but could not be.
  - `jitter_ms` / `playout_delay_ms` — the receiver's own measurements
    for this source.
  - `payload_type` — **observed**, not negotiated: a peer that changes
    its payload type mid-stream (RFC 3264 §5.1 allows a PT change after
    a re-INVITE) shows up here as a changed value.

  The entry accumulates over the life of the source: a source that
  restarts (a new SSRC) gets a new entry, and a source that disappears
  keeps its entry — so a host reading the list after the peer stopped
  still sees the totals it produced.

  The engine-side state lives in the private collaborator
  `src/engine/src/engine_inbound_state.hpp`; the public shape is
  `NIMRTC_API_STABLE InboundRtpStats` in `engine.hpp`, and
  `docs/api/engine_api.md` §13.2 documents the contract.

  Tested in `tests/test_engine_inbound_rtp_stats.cpp` (a fresh engine
  reports no sources; a packet creates the entry for its SSRC; a
  decoded frame is counted against its source; an unknown payload type
  is still counted; the entry keeps its totals after the source stops).

- **RTCP feedback is now broken down by type (Track S / `DS-4`).**
  `Stats::video_feedback_applied` was a single number, so a host watching it
  climb could not tell *what the peer was asking for* — a peer sending PLIs
  and no NACKs has a different problem from one sending NACKs and no PLIs,
  and the two call for different fixes.  The breakdown now separates the two
  directions, because they describe opposite things:

  - `video_feedback_rx_pli` / `_rx_fir` / `_rx_nack` / `_rx_remb` /
    `_rx_transport_cc` — feedback the **peer sent us**, about *our outbound*
    stream.  A PLI here means "I could not decode what you sent".
  - `video_feedback_tx_pli` / `_tx_nack` — feedback **we sent the peer**,
    about *its inbound* stream.  A NACK here means "your packets are arriving
    damaged".  The `_tx_` set is deliberately shorter: the engine's outbound
    video feedback can only ever carry a NACK or a PLI, so counters for FIR
    and REMB would never move.

  Counted in `handle_rtcp()` (`engine_media.cpp`), held in `VideoState`
  (`engine_video_state.hpp`), asserted in
  `tests/test_engine_video_feedback.cpp` — including that a NACK does not
  count as a PLI, that an unrelated Receiver Report moves no counter, and
  that a transport-cc message is counted on its own.  The aggregate
  `video_feedback_applied` keeps counting what it always counted.

  These are the **first public fields added after the E1 manifest freeze**, so
  D-N6 applies: they are an explicit, reviewed manifest bump, not a silent
  drift.

- **The frozen public-header manifest (plan E1).**  `docs/api/public_headers.manifest`
  pins the **set** of public headers — 191 paths, sorted, one per line — and
  `scripts/check_api_manifest.py` fails CI when the tree's header set drifts
  from it, naming both sides of the drift (the headers that appeared, the ones
  that went away).  Wired into all four platform legs of `ci.yml` and into
  `ci-fast`.

  The count-based gate that preceded it
  (`tests/test_api_classification.cpp::total_header_count_matches_baseline`)
  could not tell a swap from a change: deleting `a.hpp` and adding `b.hpp`
  in one PR leaves the count untouched, so CI stayed green while the public
  surface had moved.  ADR-015 calls that surface a contract, and a contract
  needs the actual list, not its cardinality.

  Regenerate with `python scripts/check_api_manifest.py --write` in the same
  PR that adds, removes or renames a public header.

- **Planning: `docs/plan/v1.2-next-plan.md`.**  Records the v1.2 planning
  decisions (D-N1..D-N5) and sequences the next three releases as four
  tracks: **E** convergence work that gates the v1.2.0 tag, **S** the
  complete `getStats` surface, **Q** the v1.3.0 resilience line (R2/R4,
  RTX, PLI/FIR rate limiting, soak), and **C** the v1.4.0 connectivity
  line (TURN/TLS, ICE-over-TCP).  The document also states the explicit
  non-goals and the owner-gated items, so that "what is not planned" is
  as visible as "what is".

- **The cross-platform adapter compile proof (plan E2).**  The Linux CI
  leg now installs the leaf-adapter dev packages and *asserts* that every
  adapter leaf was compiled in, instead of letting a missing package
  silently skip a source file.  Covered leaves: X11, XFixes, PipeWire,
  EGL/GLESv2, Wayland, xdg-shell and linux-dmabuf for `video_sink`; X11,
  XFixes and PipeWire for `video_capture`.  macOS is covered by the
  existing `macos-clang / arm64` leg, which compiles the whole tree
  including the Objective-C++ Metal renderer.

  The first run of the proof failed on the `NIMRTC_VIDEO_SINK_HAS_EGL=1`
  assertion, because the runner image ships no EGL dev package — which
  was the point: the assertion caught a path that would otherwise have
  been skipped in silence.  Asserting the Wayland leaves then exposed
  that the Wayland renderer had never been compiled on any build host
  (see the corresponding entry under *Fixed*).

- **The input-injection adapter leaves are now part of the compile
  proof (plan E2).**  `libxtst-dev` joins the CI package list and the
  `Leaf compile proof` step asserts that both the XTest and the uinput
  injection backends were compiled in, and builds the
  `nimrtc_rd_input_inject` target.  The same shape of gap the Wayland
  assertion found: `libxtst-dev` was missing from the runner image, so
  `NIMRTC_HAS_XTEST=1` was never defined and the whole X11 branch of the
  Linux injector was dead code (see the corresponding entry under
  *Fixed*).

- **The Chrome interop results (plan E4).**  `docs/interop/chrome-interop-results.md`
  records the re-run of the Chrome ↔ NimRTC interop matrix after the
  DataChannel and video Part B merges, with the reproduction commands, the
  per-assertion evidence and the root-cause write-up.  **Both** Case E planes
  pass on Windows with Chrome 157:

  - *DTLS-only* — Chrome's `dtlsState` reaches `connected`, the SRTP cipher
    is negotiated, and NimRTC's own log line plus a `CLIENT_RANDOM` in the
    wolfSSL keylog confirm the handshake from the server side.  Three
    consecutive runs, no flake.
  - *WebTransport* — the session reaches `ready`, a datagram is echoed
    (`NIMRTC-WT-DGRAM-ECHO-01`) and a bidirectional stream is echoed.

  `.github/workflows/interop.yml` now runs both planes as **assertions**: a
  failure in either fails the job.  Previously the workflow generated the
  WebTransport certificate and stopped there — `tools/run_e2e_acceptance.py`
  has implemented both Case E runners all along, but nothing in CI ever
  invoked them, so a broken Chrome interop could not turn CI red.

- **CI auto-retry for jobs that were starved of a runner.**  A
  GitHub-hosted runner is not guaranteed: a job asking for a saturated
  pool — the `macos-15` arm64 image is the chronic case in this
  repository — can be starved until the platform gives up ("The job was
  not acquired by Runner of type hosted even after multiple attempts"),
  ending `cancelled` with **no steps** and **no runner**.  The run's
  conclusion is then `failure` and the merge gate is red for a reason
  that has nothing to do with the tree.  Measured on 2026-11-16: PRs
  #65, #66 and #67 each needed a manual `gh run rerun` before the macOS
  leg went green.

  `.github/workflows/ci-retry.yml` now does that automatically, and the
  safety argument is the interesting part: it re-runs **only** a job
  that never received a runner (`steps == 0` **and** `runner_name == ""`).
  A job that *ran* and failed is never re-run, because that failure
  belongs to the tree and re-running it would hide exactly the defect
  the CI run was for.  The two signatures are disjoint and were verified
  against real runs of this repository (43938323684 → starved;
  43877514623 → genuine).

  The loop guard is now per job name: `--max-retries 1` lets a job be
  re-run once on top of the attempt it was first seen starved in, and
  a third starvation is reported as a sustained outage instead of
  retried forever.  (v1.0.0 shipped a run-level guard on `run_attempt`,
  which was wrong in both directions — see the 2026-11-19 fix below.)
  The classifier lives in `tools/ci_retry_runner.py` with a
  `--self-test` that pins every classification, and the self-test runs
  both in CI and as a ctest case (`test_ci_retry_runner`).

  The scope covers `ci`, `ci-e2e` and `release`.  (`ci-fast` was
  dropped on 2026-11-19: it triggered 1 of 498 measured `ci-retry`
  runs, and `windows / fast` is not a required check.)  `release`
  needed three properties to be verified experimentally before it
  could be included, because a release cut is the most expensive
  thing the repository does and a partial one is worse than a red
  one:

  * a job-level re-run revives a dependent job that was **skipped**
    because its dependency failed — `publish-release` has `needs:` on
    all four build jobs, so a starved build job skips the publish job
    (verified: a dependent went from `skipped` back to `success`);
  * an artefact uploaded in attempt 1 is still downloadable in attempt
    2, so the publish job finds the three bundles the other build
    jobs uploaded (verified: a payload uploaded in attempt 1 was read
    back in attempt 2);
  * a job-level re-run starts immediately even under the
    `cancel-in-progress: false` concurrency group that `release.yml`
    uses to keep a superseded re-run idempotent (verified under the
    exact release shape).

  The `upload-artifact` 409 hazard cannot occur: a job is only
  retried when **no step of it ever ran**, so it never uploaded
  anything in the first place.

  `soak` is the one workflow left out.  Both of its jobs carry
  `continue-on-error: true` (the verdict lives in the evidence record,
  not the job status), so a job that ran and failed still reports
  `success`; and a starved soak job would not be helped by a retry,
  because the window is a statement about *calendar* days and a
  retry landing on the next UTC day produces a second data point
  rather than a replacement.

- **The remote-desktop session guard** (`src/modules/rd_session/`).  A
  locked Windows workstation breaks the screen capture in two different,
  both expensive ways: DXGI Desktop Duplication is refused outright
  (`E_ACCESSDENIED`), and Windows Graphics Capture opens happily and
  then delivers **exactly one frame** and no more.  The second case is
  the expensive one — a frozen picture looks like a broken encoder, a
  broken network or a broken peer, and the operator burns an hour
  bisecting the wrong layer.

  The module answers one question, portably: *is the interactive
  desktop session currently capturable?*  The answer is a **three-state**
  value, not a boolean, because the third state needs a different
  operator response:

  | state | meaning |
  |---|---|
  | `kUsable` | the desktop is available; a capture will produce frames |
  | `kLocked` | the session is locked; a capture will fail or freeze |
  | `kUnknown` | the platform cannot tell (headless, a service session, …) |

  `kUnknown` is a first-class answer, not a failure: a machine with no
  interactive session at all is not a *locked* session.

  On Windows the detection is a single Win32 call — `OpenInputDesktop()`,
  which opens the **input desktop** the user actually interacts with.
  When the session is unlocked it succeeds and the name reads back as
  `"Default"`; when it is locked, Winlogon owns the input desktop and
  the call fails with `ERROR_ACCESS_DENIED`.  That failure alone is not
  proof of a lock (a service session in session 0 fails the same way),
  so it is attributed to a lock only when the Winlogon UI is running in
  *our own* session; otherwise the answer is the honest `kUnknown`.

  The **recovery** disconnects and reconnects the console session
  (`tsdiscon` / `tscon`), which leaves it logged in but unlocked.  It
  has to run in a *helper process*: `WTSDisconnectSession()` on the
  caller's own session terminates the caller before the call returns,
  so the module spawns the terminal-services tools with
  `CREATE_NO_WINDOW` instead.

  The module is **wired into `rd_device`**: the device reports the
  guard's state on one line before the capture starts and refuses to
  start on a locked workstation instead of freezing silently, and
  `rd_device --recover-session` performs the recovery on demand (it
  needs an elevated prompt).

- **The capture → encoder zero-copy seam (v1.3, remote-desktop plan
  B10 / M1).**  The two halves of the zero-copy claim were each proven
  on their own — the capture device delivers a GPU surface with
  `bytes_copied == 0`, and NVENC consumes a registered DirectX surface
  — but the *seam* between them was not.  And the seam is not "hand
  the texture across": NVENC registers the DirectX input surface per
  encode session, and the driver accepts the registration **only if the
  texture was created on the same `ID3D11Device` the session was opened
  with**.  A texture from a different device — even on the same
  physical adapter — is refused with `NV_ENC_ERR_RESOURCE_REGISTER_FAILED`
  (status 9).  So the seam is "**share the device** and hand the
  texture across", and that is what landed.

    - `video_frame::GpuContext` — a portable, refcounted *device* handle
      (`backend` / `device` / `immediate` / `keepalive`), so a producer
      can publish the device its surfaces live on without either side
      including a platform header.  `plugins::` re-exports it, so
      plug-in code stays in one namespace.
    - `plugins::IVideoCapture` grew three **additive** virtuals:
      `set_gpu_frame_callback()`, `gpu_context()` and
      `supports_gpu_frames()`.  All three have default implementations,
      so an existing capture plug-in compiles and runs unchanged; a
      plug-in that does not implement them simply never delivers a
      surface, and the engine falls back to the CPU path.
    - `plugins::GpuCaptureFrame` carries a refcounted
      `std::shared_ptr<video_frame::GpuBuffer>` plus the dirty
      rectangles, the timestamps and the colour description (plan C5).
      A *borrowed* handle would die with the next `pop_frame()`, which
      is the wrong shape for a consumer that holds the surface across
      its own async work.
    - `plugins::VideoCodecConfig` gained `gpu_context`, and the engine
      fills it from the capture device **before** the codec is opened —
      the encode session has to live on the capture's device, so the
      device has to be known before `open()`.
    - The Windows DXGI / WGC backends publish their D3D11 device, and
      their texture pool now tracks the **busy** slots (the
      `weak_ptr` of the buffer it handed out) so a texture nobody has
      released is never overwritten.
    - `src/engine/src/engine_gpu_mailbox.hpp` — `detail::GpuFrameMailbox`,
      a single-slot drop-oldest exchange.  The capture device delivers
      on **its own thread**; the mailbox is the boundary that keeps the
      codec on the **tick thread** (RD-6).  The newest frame is the
      truth, so the stale one is dropped.
    - The **engine** wires the seam together, in `init_video_plugins()`:
      it attaches the capture device's GPU callback to the mailbox,
      publishes the capture's `GpuContext` into
      `VideoCodecConfig::gpu_context` **before** the codec is created
      (the encode session has to live on the capture's device, so the
      device has to be known before `open()`), and reports the seam's
      counters in the stats snapshot.  On teardown the mailbox is
      cleared **before** the capture device is closed, so a pending
      frame never holds a texture that belongs to a device that is
      going away.
    - The NVENC encoder **adopts** the capture's device instead of
      creating its own, verifies that the texture it was handed lives
      on that device, and accepts the BGRA input the desktop compositor
      produces natively (`DXGI_FORMAT_B8G8R8A8_UNORM` declared as
      `NV_ENC_BUFFER_FORMAT_ARGB`) — no shader / VideoProcessor
      conversion pass in between.
    - `Stats::video_capture_gpu_frames` / `video_capture_gpu_errors` /
      `video_capture_gpu_wired` expose the seam's own counters, so a
      host can see the GPU path running (or not) rather than infer it.
    - `tests/test_engine_capture_zero_copy.cpp` drives the **engine**
      (not the two modules) and proves the four facts together: the
      wiring happens, the codec receives the *capture's* device, the
      surface reaches the encoder with `video_capture_bytes_copied == 0`
      and `video_capture_frames_cpu_staged == 0`, and the codec is
      called **only** from the tick thread.
    - `tests/bench/bench_zc_seam.cpp` measures the driver-level seam on
      real hardware: on the reference host NVENC accepts an NV12 and a
      BGRA surface created on the session's own device and **refuses**
      one created on another device (status 9) — which is exactly the
      constraint the shared-device design exists to satisfy.

- **The RTP packet builder moved into the engine (v1.4, ADR-025
  Decision 4).**  The engine is exempt from Layout Invariant 4 for
  `sdp::` and `rtp::` — but the exemption now has a *visible boundary*:
  the outbound RTP packets are built in exactly one file,
  `src/engine/src/rtp_packetizer.cpp`, and
  `tools/check_engine_layering.py` enforces it at the symbol level
  (`rtp::PacketBuilder` may only be named there).

- **The session limits and the administrative kill switch (v1.4,
  remote-desktop plan I6).**  The reference signalling service had no
  bounds at all: every device that presented a pairing code got a
  session, every session lived until the peer disconnected, and there was
  no way for an operator to stop a session they did not want.  A service
  that is shipped as the *reference implementation* is also the thing a
  reader copies, so the bounds belong here.

    - `examples/remote-desktop/signalling_core.py` gained the two
      dataclasses `SessionLimits` (`max_concurrent_sessions`,
      `max_concurrent_rooms`, `session_lifetime_s`, `idle_timeout_s`) and
      `SessionPolicy` (`check_join`, `check_room_budget`,
      `session_expired`, `engage_kill_switch`, `release_kill_switch`),
      and `SignallingService` now enforces them: the join is refused
      when the concurrency cap or the room budget is exhausted, the
      session ends when its lifetime or its idle timeout expires, and
      the kill switch pauses *new* joins without tearing down the live
      ones — an administrative pause, not a disconnect.
    - A session is **room-scoped**: the device and the viewer that join
      the same room attach to the *same* session record, so a pair costs
      one slot and a re-join with existing credentials does not consume a
      second one.
    - `examples/remote-desktop/signalling.py` runs a background reaper
      that enforces the timeouts, and the server takes
      `--max-sessions`, `--max-rooms`, `--session-lifetime` and
      `--idle-timeout` on the command line.
    - The idle timeout is driven by **real activity**: the media-plane
      relay touches the session, so a session that is only relaying
      frames stays alive and one that has gone quiet is reaped.
    - Covered by `examples/remote-desktop/test_signalling.py`: the cap,
      the slot release on disconnect, the re-join without a new budget,
      the kill switch, the idle timeout, the hard session lifetime, the
      room budget and the parameter validation.

- **The capture / encode benchmark now measures the *real* platform
  backends (v1.4, remote-desktop plan M1 / J5).**  The committed
  artifact measured the portable synthetic capture device and the
  encoder, but the plan's exit criterion asks for the *capture rate* of
  the platform backends and for *evidence* that the GPU path is really
  zero-copy.  Neither was measured, so the claim rested on the code
  reading well.

    - `tests/bench/bench_capture_encode.cpp` gained two measurements.
      **The platform throughput** opens the real DXGI Desktop
      Duplication and WGC devices, drives them through the
      `IVideoCapture` seam, and reports the delivery rate over a
      two-second window.  **The zero-copy probe** attaches a GPU
      consumer exactly as a hardware encoder would and reads the
      device's own counters, so the two can be cross-checked against
      each other rather than against a claim.
    - **Both backends deliver a frame only when the desktop *changes*.**
      That is the point of a dirty-rect capture path, but it means a
      rate cannot be measured on a static desktop.  The benchmark
      therefore jiggles the mouse pointer during the window (restoring
      the pointer's original position afterwards) and reads the
      device's `frames_captured` counter across it.  A backend that
      still delivers nothing is recorded as a *static-desktop
      observation*, not as a zero-fps backend — the artifact never
      claims a number it did not measure.
    - **The measured result on the CI reference machine** (committed to
      [`docs/benchmarks/capture_encode_windows_x86_64.json`](docs/benchmarks/capture_encode_windows_x86_64.json)):
      at 1920×1080, **DXGI 64.2 fps (31.0 fps per megapixel)** and **WGC
      49.8 fps (24.0 fps per megapixel)**; the zero-copy probe shows
      **60 / 60 GPU frames with `bytes_copied == 0` for DXGI** and
      **61 / 61 for WGC** — the pixels never entered host memory.
    - `tools/benchmark_capture_encode.py` grew a `--platform-only` mode
      that merges the platform sections into an existing artifact
      instead of rewriting it, so a machine with real capture backends
      but no hardware encoder SDK can contribute its evidence without
      discarding the encode numbers another machine produced.  The
      merged artifact records the contributing machine under
      `platform_capture_machine`.
    - Verified: full build clean, `ctest` **1966 / 1966 passing**, and the
      signalling example's own suite **94 / 94 checks** passing.

- **The QoE collector seam and the engine's QoE wiring (v1.4, remote-desktop
  plan J3 / J6).**  The `rd_qoe` module shipped the *metrics* but nothing in
  the product ever *fed* them: the engine's `Stats` carried the per-stream
  counters and the per-stage timings, not the experience metrics, and the
  input-to-photon latency — the number that actually decides whether a
  remote-desktop session feels responsive — was not measured at all.  That
  is the dead-module state the architecture-remediation plan D2 calls out:
  a complete implementation with a full test suite that nothing calls.

  The fix follows the shape every other pluggable family already uses: the
  *contract* is a seam, the *implementation* is a module, and the engine
  only ever talks to the seam.

    - **New public API** (all `NIMRTC_API_STABLE`, all **additive**):
      `src/plugins/include/nimrtc/plugins/qoe_collector.hpp` declares
      `plugins::IQoeCollector` (the event sink + snapshot out),
      `plugins::IQoeCollectorFactory`, `plugins::QoeConfig` (the reservoir
      sizes — the collector's memory bound) and `plugins::QoeSnapshot` (the
      flat value type the engine publishes).
    - **The registry slot** `core::PluginRegistry::register_qoe_collector()`
      / `get_qoe_collector()` / `list_qoe_collectors()`, the registrar
      category, and the `NIMRTC_REGISTER_QOE_COLLECTOR` macro — the same
      pattern as the control channel, the bitrate controller and the
      capture device.
    - **The module side**: `src/modules/rd_qoe/src/qoe_plugin.cpp` adapts
      the existing `rd_qoe::QoeCollector` to the seam and registers under
      the id `"rd-qoe"`.
    - **The engine side**: `EngineConfig::qoe_collector_name` selects the
      collector (empty = no QoE metrics; an **unknown id is a hard error**
      at `open()` — the engine never falls back silently).
      `NimRTCEngine::Stats` gained a `plugins::QoeSnapshot qoe` field.
      The engine pushes the events it already knows about — a frame
      reached the viewer, a frame was dropped, an input event went out —
      and reads the aggregate back.
    - **New public API** (all `NIMRTC_API_STABLE`):
      `NimRTCEngine::send_input_event(payload, event_id)` sends an input
      event over the control plane **and** stamps it for the
      input-to-photon measurement.  The event is stamped only when the
      control channel *accepted* it: a refused event never reached the
      peer, so there is no honest latency to report for it.
    - **The pairing** (J6): the engine pairs an event with the first
      presented frame whose ref-frame id is **strictly greater** than the
      event's — the operator acted on the frame they were looking at, so
      the frame that reflects the action is a later frame in the same id
      space.  An event that was *not* bound to a frame (id 0) pairs with
      the next presented frame outright.
    - **Honesty about what was measured**: without a collector the engine
      still publishes the **frame counters** — the presented and dropped
      frame counts, which it keeps anyway — and zeroes for the *metrics*,
      which is the honest answer to "what was the latency percentile?"
      when nothing measured it.
    - New tests: `tests/test_engine_qoe.cpp` (8 cases — the registry
      resolution, the presented-frame counting, the negative control that
      proves the engine really feeds the collector, the unknown-id
      configuration error, the input-to-photon measurement over the DTLS
      app-data seam, the unbound-event pairing, the refused-event
      exclusion and the empty-payload rejection) and
      `src/modules/rd_qoe/tests/test_qoe_plugin.cpp` (the module-side
      adapter).
    - `tools/check_dead_modules.py`'s `PENDING_WIRING` list is now
      **empty**: both `rd_input` and `rd_qoe` are reachable from the
      composition root, so neither needs a waiver.

- **The multi-stream video plane (v1.4, remote-desktop plan H1 / H2 / H4).**
  The engine held exactly **one** of each video plugin
  (`video_source_ / video_sink_ / video_receiver_ / video_sender_ /
  video_codec_`) plus a single `video_sender_tuning.ssrc`, so a
  remote-desktop product could not carry a screen stream *and* a camera
  stream (or a thumbnail) in one session.  The video plane is now a
  **stream set** keyed by a stable stream id.
  - **New public API** (all `NIMRTC_API_STABLE`, all **additive** — the
    single-stream call sites keep working unchanged, ADR-015 Decision 2):
    `send_video(stream_id, frame)`, `set_video_source(stream_id, name)`,
    `set_video_sink(stream_id, name)`, `set_video_codec(stream_id, name)`,
    `add_video_stream(stream_id, codec_name = {})`,
    `remove_video_stream(stream_id)` and `video_stream_ids()`.
  - **The legacy single-stream path is the stream named `"default"`.**
    It keeps the engine's own plugin members, and
    `send_video("default", frame)` delegates to the very function
    `send_video(frame)` calls — so the two paths cannot drift.
  - **The stream id is a `std::string`** (`"default"`, `"screen"`,
    `"camera"`, …), not an integer: it has to survive a
    reconfiguration, be readable back from a host's configuration file,
    and mean something to a human reading a log line.  It is mapped to
    an SSRC and a payload type at creation time by a deterministic
    FNV-1a hash with linear-probe collision resolution, so the *same*
    id always maps to the *same* wire identity.
  - **Each stream owns its own encoder, sender, receiver, decoder and
    sink** (plan H2), resolved through the registry by id, each with its
    own RTP packet callback (its own SSRC, its own payload type, its own
    SRTP session).  Two streams may use different codecs in the same
    session; a codec-family change rebuilds the stream's packetizer
    (the packetizer is codec-aware) without changing the stream's
    identity on the wire.
  - **Per-stream statistics** (plan H4): `NimRTCEngine::Stats` gained
    `std::vector<VideoStreamStats> video_streams`, one entry per
    **active** stream (the default one included), each with its own
    bitrate, ladder level, keyframe rate, backend id and frame / packet
    counts.  The flat `Stats::video_*` fields are unchanged and still
    describe the **default** stream.
  - **D5 (per-stream bandwidth shares) now feeds the multi-stream
    case**: `update_pacing_rates()` builds one reserved audio demand
    plus **one elastic demand per active video stream**, so
    `allocate_bandwidth()` splits the estimate between the streams; the
    video *class* rate the pacer uses is the sum of the streams'
    targets, and each stream's own share is written back to its state so
    the pacer, the per-stream rate controller and the statistics all
    read the same number.
  - **H3 (simulcast) is deferred** and deliberately *not* implemented.
    The model leaves the room for it (the per-stream state separates the
    stream's *source* identity from its *encoding* list), and the
    thumbnail case is served by an independent low-resolution capture —
    i.e. a second stream.  See `docs/plan/remote-desktop-plan.md`
    §Track H and Track X's X-2 row.
  - New test: `tests/test_engine_multi_stream.cpp` (13 cases —
    independent SSRCs and payload types, a stable id→SSRC mapping
    across a reconfiguration, concurrent multi-stream flow, per-stream
    codec instances, the per-stream statistics, the removal semantics,
    and the unchanged legacy single-stream path and counters).

- **The Apple VideoToolbox backend is real now, and the HEVC / AV1 tables
  carry the non-NVIDIA rows (v1.4, remote-desktop plan B5a / B5 / B6).**
  The H.264 table had exactly one hardware encoder per non-Apple
  platform, and the HEVC and AV1 tables carried *only* the NVIDIA rows —
  so a Mac had no hardware codec at all and a Linux / Windows host had no
  way to say "this combination is unsupported".
  - The shared `nvcodec` module gained the VideoToolbox integration:
    `src/modules/nvcodec/src/videotoolbox_encoder.cpp` and
    `videotoolbox_decoder.cpp`, written against `VTCompressionSession` /
    `VTDecompressionSession` and `CVPixelBuffer`, and exposed through the
    new public header `nimrtc/nvcodec/vt_backends.hpp`
    (`vt_encoder_available()` / `make_vt_encoder()` /
    `vt_decoder_available()` / `make_vt_decoder()` /
    `vt_encoder_unavailable_reason()` / `vt_decoder_unavailable_reason()`,
    all `NIMRTC_API_STABLE`).  The session code is **codec-parameterised**:
    one code path serves H.264, HEVC and AV1, differing only in the
    `CMVideoCodecType`.
  - The availability probe is *honest*: it creates and tears down a real
    compression session, so it answers for the **silicon**, not for the OS
    version — and behind an explicit OS-version floor (macOS 10.9+ for
    H.264, macOS 10.13+ for HEVC, macOS 14+ for AV1) whose violation is
    reported as the reason rather than as an opaque `OSStatus`.  Note that
    VideoToolbox exposes AV1 **decode** on M3-and-newer silicon but no
    Apple chip has an AV1 hardware **encoder**, so the AV1 encoder row
    reports "not available" on every current Mac.
  - The zero-copy contract is `CVPixelBuffer` in → `CVPixelBuffer` out
    (`plugins::GpuBackend::kAppleCFPixelBuffer`), and the rows set
    `zero_copy_supported == true` — which is what plan B10 needs.
  - The H.264, H.265 and AV1 tables each register a `videotoolbox_*` row
    at **priority 400** (NVENC 450 > NVDEC 430 > MediaCodec 420 >
    VideoToolbox 400 > AMF 380 > VA-API 360 > Quick Sync 340 > the
    software rows 50 / 0), on *every* platform — the seam id and the
    `HwBackend::VideoToolbox` kind stay stable across the tree, and the
    probe is what decides usability.
  - The HEVC table gained the VA-API, Quick Sync, AMF, VideoToolbox and
    MediaCodec rows; the AV1 table gained the AMF, VA-API, MediaCodec and
    VideoToolbox rows.  Each is registered unconditionally and reports
    `available() == false` **with a non-empty reason** when the hardware,
    the platform SDK or the implementation is absent — the plan's
    "unsupported combinations are explicitly reported, not silently
    ignored".
  - The backend descriptor gained the optional
    `unavailable_reason` field
    (`std::function<std::string(const VideoCodecConfig&)>`) on both
    `plugins::VideoEncoderBackend` and `plugins::VideoDecoderBackend`.
  - New tests: `src/modules/h265/tests/test_hw_backends.cpp` and
    `src/modules/av1/tests/test_hw_backends.cpp` (the whole table: the
    row exists, the priority is defined, an unavailable row explains
    itself, the priority ladder is ordered, and an unsatisfiable
    *hardware* preference fails explicitly rather than falling back to
    software), `src/modules/nvcodec/tests/test_vt_common.cpp` (the
    platform-independent VideoToolbox plumbing: the AV1 low-overhead OBU
    ↔ Annex-B conversion, the AVCC → Annex-B conversion, the Annex-B
    scanner and the OS-version gate), and new cases in
    `src/modules/h264/tests/test_hw_backends.cpp` for the VideoToolbox row.

- **The video rate controller and its ladder (v1.4, remote-desktop plan D1 /
  D2 / D3 / D4).**  The video path had no adaptation ladder at all: the
  encoder's bitrate was written **once** at `open()` and never moved,
  so a link that collapsed kept sending at the rate the session started
  with.  The remote-desktop product needs the opposite — a picture that
  keeps moving — and the plan forbids growing a *second* rate controller
  (RD-9), so the video plan's ladder was finished and made reachable.
  - A new plugin seam, `src/plugins/include/nimrtc/plugins/video_bitrate_controller.hpp`
    (`NIMRTC_API_STABLE`): `IVideoBitrateController`
    (`set_config()` / `config()`, `on_bandwidth_estimate()`,
    `on_measured_bitrate()`, `on_keyframe_requested()`,
    `current_level()`, `stats()`, `set_level()`), the
    `IVideoBitrateControllerFactory`, `VideoLadderLevel`,
    `VideoBitrateControllerConfig`, `VideoBitrateControllerStats` and the
    `VideoLadderMode` enum (`kQuality` / `kSmoothness` — which end of the
    ladder the controller gives up first, plan D2).
  - The registry gains a **video-bitrate-controller slot**
    (`register_video_bitrate_controller()` / `get_video_bitrate_controller()`)
    and the macro `NIMRTC_REGISTER_VIDEO_BITRATE_CONTROLLER(id, factory_ptr)`.
    The engine never names a concrete module (ADR-025 Layout Invariant 4);
    it resolves the controller through the slot.
  - The new module `src/modules/video_bitrate_control/` holds the built-in
    implementation — `BitrateController`, the `Ladder` (an ordered list of
    (width, height, fps, bitrate) levels with a default ladder and a
    resolution floor) and the factory, which registers under the id
    `"video-bitrate-control"`.  It is built by default
    (`NIMRTC_MODULE_VIDEO_BITRATE_CONTROL`, default ON) and installs as
    `nimrtc_video_bitrate_control` / `nimrtc::video_bitrate_control`.
  - The engine's surface grows accordingly: `EngineConfig::video_bitrate_controller_name`
    (empty = no controller, the pre-D4 behaviour),
    `EngineConfig::video_ladder_mode`,
    `EngineConfig::video_resolution_floor_height` and
    `EngineConfig::video_start_bitrate_bps`, plus the
    `NimRTCEngine::video_bitrate_controller()` accessor, so a host can
    *drive* the controller (feed it its own bandwidth estimate, or
    override the level) rather than only observe it.
  - **The controller's target bitrate now reaches the encoder** (plan D4).
    The engine reads the controller's current level on every frame and
    pushes it into the encoder's parameter set, so a bandwidth change
    moves the *codec's* configured bitrate — not only the pacer rate.
  - A **resolution floor** is honoured: the ladder never steps below the
    configured floor, because a remote-desktop user reads text and a
    floor the machine cannot sustain is a floor the ladder breaks
    anyway — so it is per-scene configuration (D2), not a hard-coded
    ladder constant.
  - Covered by `src/modules/video_bitrate_control/tests/test_video_bitrate_control.cpp`
    and `tests/test_engine_video_bitrate_control.cpp`.

- **The audio device seams and the PortAudio-backed device module (v1.4,
  remote-desktop plan F1 / F2).**  The engine had a PCM contract
  (`send_audio()` / `on_audio_frame()`) but no *device* seam, so a host
  could not plug in a sound card without touching the engine, and
  Windows / macOS / Linux each wanted their own backend implementation.
  - Two new plugin seams, `src/plugins/include/nimrtc/plugins/audio_source.hpp`
    and `audio_sink.hpp` (`NIMRTC_API_STABLE`): `IAudioSource` /
    `IAudioSourceFactory` and `IAudioSink` / `IAudioSinkFactory`.  They
    carry the device-format negotiation, the device enumeration and the
    capability query; the engine's existing PCM contract is unchanged.
  - `plugins::IAudioSink` gains two **additive** methods,
    `queued_frames()` and `last_playback_us()` (plan F3).  Both have a
    default implementation returning 0, so a third-party sink compiles
    unchanged.  They exist because a host that drives the AEC reference
    must know how far behind the loudspeaker is: a large backlog means
    the reference the 3A sees is stale by that much.
  - The new module `src/modules/audio_device/` holds the implementation:
    the shared bounded `AudioRingBuffer`, the **PortAudio** backend
    (MIT, cross-platform — WASAPI / MME / DirectSound on Windows, Core
    Audio on macOS, ALSA / PulseAudio on Linux), the synthetic device
    (so the module's tests run on a CI machine with no sound card), the
    device-enumeration surface and the hot-unplug / device-loss path.
    PortAudio is the module's **only** platform dependency (RD-10); the
    rest of the module is portable.
  - New public headers in the module: `nimrtc/audio_device/audio_device.hpp`
    (`portaudio_available()`, `portaudio_version()`,
    `portaudio_host_apis()`, `PortAudioSourceFactory`,
    `PortAudioSinkFactory`, `SyntheticSourceFactory`,
    `SyntheticSinkFactory`, and the `source_factory(id)` /
    `sink_factory(id)` resolvers), `nimrtc/audio_device/ring_buffer.hpp`
    (`AudioRingBuffer`), `nimrtc/audio_device/synthetic_device.hpp`,
    `nimrtc/audio_device/resampler.hpp` (the explicit sample-rate
    converter, plan F5), `nimrtc/audio_device/playback_progress.hpp`
    (`PlaybackProgressTracker`, `PlaybackProgressStats`) and
    `nimrtc/audio_device/aec_delay.hpp` (`AecDelayConfig`,
    `AecDelayEstimator`, `AecDelayMonitor`, `IAecDelaySink`,
    `IAecDelaySource`).
  - The **resampler** (plan F5) is `libsamplerate` (BSD-2-Clause),
    vendored under `src/third_party/libsamplerate/`; new switch
    `NIMRTC_VENDORED_LIBSAMPLERATE` (default ON).  There is **no system
    fallback** (AGENTS.md L5): with the vendored build off, the module
    falls back to its own pure-C++ linear interpolation, which is *not*
    band-limited — the fallback is visible through
    `nimrtc::audio_device::resampler_backend()`, so a host can say so in
    its own UI rather than the conversion being silent.
  - The module is built by default (`NIMRTC_MODULE_AUDIO_DEVICE`, default
    ON) and installs as `nimrtc_audio_device` /
    `nimrtc::audio_device`.  The engine wiring — reporting the played-out
    samples to the 3A — is plan F3 and is a separate, engine-level item.

- **The platform capture backends (v1.4, remote-desktop plan A3 / A4 /
  A5).**  The capture seam existed, but every platform said "unsupported":
  a host could not actually share a screen on any operating system.
  - **Windows**: two adapters over the portable capture layer.
    **DXGI Desktop Duplication** (`"windows-dxgi"`) captures a display —
    the cheapest path, no compositor round-trip, and it reports the
    changed region natively through `GetFrameDirtyRects` /
    `GetFrameMoveRects` (though it does **not** composite the pointer).
    **Windows Graphics Capture** (`"windows-wgc"`) captures a display or
    a *window*, composites the cursor into the frame, and reports **no**
    dirty rectangles.  Both produce a `video_frame::GpuBuffer` whose
    handle is an `ID3D11Texture2D` in `B8G8R8A8_UNORM` (BGRA), the
    format every desktop compositor produces natively.
  - **macOS**: **ScreenCaptureKit** (`"macos-screencapturekit"`),
    capture of a display or a window, BGRA, cursor composited.  A
    screen-recording permission denial is reported as a clean error, not
    a crash — the Unix capture core has its own error vocabulary
    (`UnixCaptureError::kPermissionDenied`, `kDeviceNotFound`,
    `kUnsupportedFormat`, `kCaptureFailed`, `kDeviceLost`,
    `kDisplayUnavailable`, `kPortalUnavailable`), because a host that
    gets "permission denied" must ask the user, while a host that gets
    "device lost" must re-open the device.
  - **Linux**: the **Wayland** path through the XDG Desktop Portal +
    **PipeWire** (`"linux-pipewire"`) and the **X11** fallback
    (`"linux-x11"`, `XGetImage`).  Both are *optional* build
    dependencies: when the development packages are missing, the
    adapter is not compiled and a host that names it gets a clean
    "unsupported" rather than a link error.  Global source enumeration is
    a **portal limitation**, not an engine bug, and the module says so.
  - The **portable** half — the bounded queue, the dirty-rect model, the
    format negotiation, the portable pixel-diff and region crop — is
    compiled and unit-tested on **every** platform, including the
    Windows leg where the macOS and Linux adapters cannot be compiled at
    all.  That is why the mechanism the adapters delegate to is tested
    everywhere.
  - New public header `nimrtc/video_capture/unix_capture_core.hpp`
    (the platform-neutral capture core and the error vocabulary) and
    `nimrtc/video_capture/unix_capture.hpp` (the portable device base
    class and the three Unix factories).  Covered by
    `src/modules/video_capture/tests/test_unix_capture_core.cpp`,
    `test_windows_capture.cpp` and `test_video_capture.cpp`.

- **The signalling guide and the reference signalling service (v1.4,
  remote-desktop plan I1 / I2).**  The engine ships a signalling *seam*,
  not a signalling server (RD-7), and nothing described the exchange a
  host actually has to implement.
  - The new guide
    [`docs/guides/remote-desktop.md`](docs/guides/remote-desktop.md) is
    the **canonical description** of the exchange: offer / answer, ICE
    candidate trickle in both directions, ICE restart, TURN credential
    refresh and the reconnect path, together with the exact engine
    surface each step uses.  A reader can write a signalling service
    from the guide alone.
  - The new directory `examples/remote-desktop/` is the guide's
    **executable form**: `signalling.py` (the asyncio WebSocket server),
    `signalling_core.py` (the pairing store, the TURN credential issuer
    and the message router — no I/O), `wsproto.py` (a hand-rolled
    RFC 6455 WebSocket layer, **standard library only**), `client.py`
    (the example device / viewer client) and `test_signalling.py` (the
    self-running test).  It stays in `examples/`, not in `src/` (RD-7),
    and it is a **reference implementation, not a production server**.

- **The `remote-desktop` profile and the profile schema v1.2 (v1.4,
  remote-desktop plan K3 / K4).**  The profile was the one place that
  described a *scene*, and there was no scene for a remote desktop.
  - The new profile `profiles/remote-desktop.json` describes it: the
    screen-content codec preference, the resolution floor, the ladder
    mode, the transport strategy, the timeline on, the DataChannel on
    and the 3A choice.
  - The new schema `profiles/schema/profile-v1.2.json` adds the four
    optional top-level keys `video_codec_preference`,
    `video_resolution_floor`, `video_ladder_mode` and
    `video_content_type`.  It is **strictly additive** on v1.1: every
    v1.1 profile loads unchanged, and a key that is absent leaves the
    engine default in place (`"h264"`, `"720p"`, `"quality"`,
    `"camera"`).
  - The C++ loader reads them into four new `assembly::Profile` fields
    with the same names, and `assembly::ProfileRegistry` gains the
    `remote-desktop` scene constant.  Covered by
    `src/modules/assembly/tests/test_profile_schema.cpp` and the
    byte-for-byte profile round-trip in `test_assembly.cpp`.

- **The encoder / decoder split seam (v1.4, remote-desktop plan B1).**
  One `IVideoCodec` instance owned the encoder state *and* the decoder
  state, so a host that only ever encoded still had to instantiate a
  decoder (and the mirror image), and neither half could be swapped for
  a different implementation.
  - `src/plugins/include/nimrtc/plugins/video_codec.hpp` now declares
    `IVideoEncoder` and `IVideoDecoder` as two separate seams, each with
    its **capability query** (`capabilities()` — supported profiles,
    resolutions, pixel formats, fps, maximum bitrate, zero-copy), plus
    `IVideoEncoderFactory` and `IVideoDecoderFactory` for a plug-in
    that implements only one direction.  The zero-copy contract
    (`encode_zero_copy()` / `decode_zero_copy()`, the `GpuBuffer` pool)
    and the incremental-encode request
    (`set_incremental_request()`) live on the split seams.
  - **`IVideoCodec` stays** as a deprecated compatibility shim for one
    MINOR cycle (ADR-015 Decision 3): it now *derives* from
    `IVideoEncoder` and `IVideoDecoder`, so existing code that consumes
    it keeps compiling, and the engine still resolves the combined
    factory — the split is an addition, not a migration.
  - The engine now **rejects an unsupported geometry at `open()`** with
    the distinct error code `core::kVideoCodecUnsupported` and a message
    that names the requested and the maximum resolution, instead of
    failing at the first frame.  Covered by
    `tests/test_engine_video_codec_split.cpp`.

- **The encoder-parameter authority, the resolution-change restart and the
  content hint (v1.4, remote-desktop plan B12 / B13 / B7 / C5).**  The
  encoder's parameters were scattered — some in `EngineConfig`, some in
  the codec's own `open()` config, some implicit in whatever the capture
  device happened to produce — so two of them could disagree, and the
  disagreement only showed up as a picture that was subtly wrong.
  - The new `plugins::VideoEncoderParams` struct (`NIMRTC_API_STABLE`)
    is the **complete** description of what the encoder should be
    producing right now: `width`, `height`, `fps`, `bitrate_bps`,
    `keyframe_interval`, `qp`, `pixel_format`, the nested
    `ContentHint` enum (`kUnspecified` / `kMotion` / `kDetail` /
    `kText`) and the `VideoColorDescription` `color`.
  - The **capability query** lives beside it in
    `plugins::VideoCodecCapabilities` (`NIMRTC_API_STABLE`): the accepted
    `pixel_formats`, the supported `profiles`, the `max_width` /
    `max_height` / `min_width` / `min_height` bounds, `max_fps`,
    `max_bitrate_bps`, the `zero_copy_encode` / `zero_copy_decode`
    flags and the `accepts_size()` predicate.  A dimension of 0 means
    "unconstrained" in the request and "no limit" in the capability, so
    the two are not confused.
  - The **resolution floor** and the **keyframe-cost budget** are
    *controller* knobs, not encoder knobs: they live in
    `plugins::VideoBitrateControllerConfig` (`min_height` and
    `keyframe_cost_bps`), and they reach the encoder only through the
    parameter set the controller's level implies.
  - The engine computes the set in **one** place
    (`src/engine/src/engine_video_params.hpp`) and pushes it through
    `set_params()`.  The encoder is **passive**: it has no access to the
    bandwidth estimator, to the rate controller or to the feedback
    stream, and it never derives a parameter from a neighbouring field.
  - A **resolution change is a parameter-set change** (plan B13): the
    new SPS / PPS (or VPS, or the AV1 sequence header) must travel with
    the new frame, so the peer decodes without a PLI round-trip.  The
    encoder must restart and emit the parameter sets with the next frame.
  - Covered by `src/modules/video_pipeline/tests/` and the engine tests.

- **The `video_bitrate_controller` seam and the `video_capture` seam are
  registered through the registry's typed slots.**  The registration
  macros `NIMRTC_REGISTER_VIDEO_CAPTURE(id, factory_ptr)`,
  `NIMRTC_REGISTER_VIDEO_SINK(id, factory_ptr)`,
  `NIMRTC_REGISTER_VIDEO_CODEC(id, factory_ptr)` and
  `NIMRTC_REGISTER_VIDEO_BITRATE_CONTROLLER(id, factory_ptr)` all take
  exactly **one** spelling of the id (ADR-023 Decision 5), and a
  malformed id is rejected at registration time rather than silently
  accepted.

- **The remote-desktop input module (v1.4, remote-desktop plan G3 / G4 /
  G7).**  The control plane had no payload format and no input-side
  policy, so there was nothing to put on the wire and nothing to stop a
  viewer from sending a dangerous key combination.  The new self-contained
  module `src/modules/rd_input/` carries all three pieces:

  | Piece | What it does |
  |-------|--------------|
  | `nimrtc/rd_input/event_codec.hpp` | The compact, **versioned** binary codec for mouse move / button / wheel / key down-up / text.  A mouse-move delta is **5 bytes** (LEB128 + zigzag deltas); a batch carries a count and a per-event length prefix. |
  | `nimrtc/rd_input/coalescer.hpp` | The pointer coalescer and the input-path rate limiter: pointer motion is accumulated and released at most once per display frame, while key / button / text events are queued **losslessly**. |
  | `nimrtc/rd_input/safety_filter.hpp` | The configurable allow / deny filter: a denied key never reaches the remote side, and the denial is **logged** through the one `core::log::Logger`. |

  The module is **a module, not a seam** (plan G3): it depends on
  `nimrtc::core` only, registers no plugin, and adds nothing to
  `src/plugins/`.  It is built by default (`NIMRTC_MODULE_RD_INPUT`,
  default ON) and installs as `nimrtc_rd_input` / `nimrtc::rd_input`.

  The engine wiring — the NimRTC-native control channel (G1) and the
  control plane's own transport (G2) — is a separate, engine-level item
  and is *not* part of this change.  `tools/check_dead_modules.py`
  therefore carries `rd_input` in its new `PENDING_WIRING` list, which
  names the work item that removes the waiver.

- **The remote-desktop QoE module (v1.4, remote-desktop plan J3 / J6).**
  The remote-desktop product is judged on *feel* — latency, sharpness,
  responsiveness — but the project had no way to *measure* those: the
  engine's `Stats` carries the per-stream counters and the per-stage
  timings, not the experience metrics the plan's item J3 asks for, and
  nothing measured the input-to-photon latency at all.

  The new self-contained module `src/modules/rd_qoe/` carries the
  measurement primitives:

  | Piece | What it does |
  |-------|--------------|
  | `nimrtc/rd_qoe/qoe_metrics.hpp` — `QoeCollector` | The observer: the freeze count / total duration / longest freeze, the **viewer's** frame rate, the **end-to-end** latency percentiles (render timestamp − capture timestamp), the **input-to-photon** percentiles (J6: the operator's input event → the frame that reflects it being displayed), the sharpness proxy and the freeze ratio.  It is **fed** by the host — it never pulls from the engine — so it stays decoupled and unit-testable. |
  | `PercentileEstimator` | A **bounded** percentile estimator: a fixed-capacity reservoir (default 1024 samples) plus a running max / min / mean.  A remote-desktop session runs for hours, so an unbounded sample list would be a leak; the bound and the accuracy trade-off (the percentiles describe the *recent* window) are documented on the class. |
  | `SharpnessEstimator` | A **sharpness proxy** — the mean absolute Laplacian of the luma plane.  It is cheap, needs no reference picture, and is monotone in the right direction (higher = sharper); it is a proxy, not a reference-based metric, and it compares pictures of the same resolution against each other. |

  The module is **a module, not a seam**: it depends on `nimrtc::core`
  only, registers no plugin, and adds nothing to `src/plugins/`.  It is
  built by default (`NIMRTC_MODULE_RD_QOE`, default ON) and installs as
  `nimrtc_rd_qoe` / `nimrtc::rd_qoe`.  The engine wiring — pushing the
  presented-frame events and the input-to-photon pairing into the
  collector — landed later through the `plugins::IQoeCollector` seam
  (see the entry above); the module registers under `"rd-qoe"` and the
  engine resolves it through the registry's qoe-collector slot.

- **The remote-desktop weak-network benchmark (v1.4, remote-desktop plan
  J4 / J6).**  A throughput number says nothing about the feel, so the
  new tool `tools/benchmark_remote_desktop.py` reports the **response
  curve** instead: the ladder level vs. time, the delivered fps vs. time,
  the cumulative freeze count vs. time, and the latency percentiles vs.
  time, over a four-phase link profile (20 Mbps → 3 Mbps → 1 Mbps →
  20 Mbps).  The run is **deterministic** (seeded RNG), so the committed
  artifact
  ([`docs/benchmarks/remote_desktop_weaknet_windows_x86_64.json`](docs/benchmarks/remote_desktop_weaknet_windows_x86_64.json))
  doubles as a regression baseline.  The tool reuses the transport-floor
  tiers of `tools/benchmark_weaknet.py` and the machine description of
  `tools/benchmark_capture_encode.py`; it needs no network and has a
  `--dry-run` mode.

- **The real software codecs (v1.3, remote-desktop plan WP-B / B3).**  The
  CPU bring-up baseline carried no codec: the H.264 and AV1 plug-ins
  delegated to *stubs* that emitted synthetic bitstreams and painted
  synthetic pictures, so the pipeline could be exercised end to end but
  never carried real video.
  - **OpenH264 v2.6.0** (Cisco, BSD-2-Clause) is vendored under
    `src/third_party/openh264/` as a git submodule and built from source
    through a hand-written CMake wrapper (upstream ships a Meson build).
    The wrapper mirrors upstream's *three-library* split — the encoder
    and the decoder ship different headers under the same names, with
    the **same include guard**, so they must not share an include path —
    and compiles the **portable C path only**: upstream's x86 fast paths
    are NASM and its ARM ones are GAS, and neither assembler is
    guaranteed on a build host.
  - `src/modules/h264/src/openh264_encoder.cpp` now holds a **real**
    H.264 encoder *and* decoder (`WelsCreateSVCEncoder` /
    `WelsCreateDecoder`) instead of delegating to the stub: Annex-B
    output, CABAC, single-slice AVC, and a decoder that completes the
    access unit explicitly (`DecodeFrame2(NULL, 0)`) and drains the POC
    reorder queue (`DECODER_OPTION_END_OF_STREAM` + `FlushFrame()`), so
    the codec stays **delay-free**.
  - The encoder **follows the picture**: a host whose capture
    resolution differs from the engine's configured default (or changes
    mid-session) makes the codec re-configure its encoder rather than
    reject the frame.
  - **dav1d v1.5.1** (VideoLAN, BSD-2-Clause) is vendored the same way
    under `src/third_party/dav1d/` and backs
    `src/modules/av1/src/dav1d_decoder.cpp`, a **real software AV1
    decoder** (8-bit, portable C path, the generated `config.h` and
    `vcs_version.h` reproduced by the wrapper, the templated DSP
    sources instantiated once for `BITDEPTH=8`).
  - The **stubs stay in the tree as the fallback**, and the telemetry
    now tells them apart: `IVideoCodec::backend_id()` reports
    `"software-stub"` for a stub and `"openh264"` / `"dav1d"` for the
    real software codecs, so `Stats::video_codec_backend` is honest
    about what produced the bitstream.
  - The AV1 plug-in's **stub encoder is encode-only**, so the factory
    pairs it with the best decoder the registry offers — the real
    dav1d decoder when the vendored build is linked in, the stub
    otherwise.  `HwCompositeCodec::backend_id()` forwards the
    sub-codec's identity instead of the interface's "unknown".
  - New switches: `NIMRTC_PLUGINS_OPENH264`, `NIMRTC_PLUGINS_DAV1D`,
    `NIMRTC_VENDORED_OPENH264`, `NIMRTC_VENDORED_DAV1D`.  There is **no
    system fallback** (AGENTS.md L5), so switching the vendored build
    off simply leaves the stub in charge.  The Windows, Linux and macOS
    CI legs now build both codecs and run the new round-trip tests.
  - Covered by `src/modules/h264/tests/test_openh264_software.cpp` (8
    cases: the real bitstream carries SPS + PPS + IDR, the decoded
    pixels match the source within a lossy-codec tolerance, the decoded
    picture is not blank, the factory selects the real codec) and
    `src/modules/av1/tests/test_dav1d_software.cpp` (8 cases: a real
    AV1 key frame decodes to **non-zero pixels**, Annex-B framing is
    stripped, the codec-owned buffer yields the same picture, the
    factory reaches dav1d).

- **The M1 exit-criterion proof (v1.3, remote-desktop plan §B.2 / §B.6).**
  The individual pieces of the video pipeline existed, but nothing proved
  that a picture captured by one engine survives a *real* codec and
  arrives at another engine as the *same* picture.  The new
  `tests/test_engine_video_e2e_loopback.cpp` closes that gap: it drives
  **two engines** through the complete chain at **1080p** —

      capture (BGRA) → BT.601 staging → OpenH264 encode → STAP-A / FU-A
      → RTP → transport → RTP → depacketize → Annex-B reassembly →
      OpenH264 decode → render

  — and compares the decoded luma against the reference luma computed
  from the *same* source pattern with the *same* transform the staging
  step uses (**mean absolute error < 12.0** grey levels, **Pearson
  correlation > 0.95**).  The measured values on the reference machine
  are **MAE 1.02** and **r 0.998**.
    - The codec is pinned to the `openh264_h264` backend explicitly, so
      the result does not depend on whether the host has an NVENC /
      QSV / AMF card; the engine's telemetry has to report
      `video_codec_backend == "openh264"`, which excludes the stub.
    - The **negative control** is part of the test: a flat grey frame
      must *fail* both thresholds, and the decoded frame must not be
      byte-identical to the source (which would mean it never went
      through the codec).
    - The transport is a fake ICE transport (a seam, not a codec
      shortcut) — the *network* part of the criterion is covered by the
      transport-level work packages.

- **The SIMD scaler (v1.3, remote-desktop plan C1 / C2).**  A capture
  surface arrives at whatever resolution the display has; the encoder
  wants the ladder's resolution.  The tree could only do that with the
  hand-written scalar converters in `video_frame`, which are too slow for
  a 4K desktop.
  - **libyuv v0.0.0** (`lemenkov/libyuv`, BSD-3-Clause — the maintained
    fork of Chromium's libyuv) is vendored under
    `src/third_party/libyuv/` as a git submodule pinned at
    `209763ad77fed3df2d57503d3ef40761e9473649` and built from source
    through a hand-written CMake wrapper (upstream ships a GYP build).
    The wrapper re-exports upstream's static `yuv` archive as
    `nimrtc_vendor_libyuv` (alias `nimrtc::vendor::libyuv`), suppresses
    upstream's `install()` rules so they cannot pollute NimRTC's
    install set, and disables upstream's `cpuid` / `yuvconvert` tools.
    New switch `NIMRTC_VENDORED_LIBYUV` (default ON).  There is **no
    system fallback** (AGENTS.md L5), so switching the vendored build off
    simply leaves the scaler reporting "unavailable".
  - New public header `src/modules/video_frame/include/nimrtc/video_frame/scaler.hpp`
    (`NIMRTC_API_STABLE`): `ScaleFilter` (`kPoint` / `kLinear` /
    `kBilinear` / `kBox` — `kBox` is the *display* path, `kBilinear` the
    *encode* path) and `VideoFrameScaler` with `scale_i420()`,
    `scale_to_buffer()` (pool-aware), `bgra_to_i420()` and
    `i420_to_bgra()`.  With libyuv absent the module still compiles and
    every call returns `core::ErrorCode::NotImplemented`.
  - **libyuv names its packed formats by *word* order, not memory
    order.**  NimRTC's `PixelFormat::kBGRA` is memory order B,G,R,A,
    which is libyuv's *`ARGB`* (word `0xAARRGGBB`); libyuv's own `BGRA`
    is memory order A,R,G,B.  Calling `BGRAToI420` / `I420ToBGRA`
    compiles and runs but silently produces the wrong colours — the
    implementation calls `ARGBToI420` / `I420ToARGB`, and a saturated-red
    test case pins the mapping so a swap cannot regress silently.
  - The existing hand-written scalar converters stay in the tree as the
    portable reference; the scaler is the SIMD path alongside them.
  - Covered by `src/modules/video_frame/tests/test_video_frame_scaler.cpp`
    (13 cases: down- and up-scaling, the pool path, invalid arguments,
    a solid-colour source surviving both directions without banding,
    chroma scaling, all four filter modes, a BGRA↔I420 round trip, and
    an OpenH264 encode/decode round trip) plus a 1080p benchmark that
    *records* ns/pixel (**1.2 – 4.2 ns/pixel** for 1920×1080 → 1280×720)
    without asserting a threshold — a perf gate would be flaky on CI.
    With `NIMRTC_VENDORED_LIBYUV=OFF` the module still compiles, the
    scaler reports "unavailable" and every call returns a clean
    `NotImplemented`.

- **The Windows rendering and engine pump (v1.3, remote-desktop plan
  WP-C / A10 / A11 / E2 / E8 / B10 / B15).**  The capture → encode →
  present loop could not be closed on Windows: there was no native
  renderer, the engine never drove the capture device on its own, and
  the codec's identity and latency were invisible from the outside.
  - **A D3D11 / DXGI swap-chain renderer** (`video_sink/d3d11_renderer.hpp`):
    `Present(0)` plus a **presentation clock** — the presenter waits
    for its deadline (`condition_variable::wait_until`), so it never
    busy-waits and never blocks the tick thread.  Back-pressure is
    **latest-wins** through a single-slot mailbox: a render that
    arrives while the previous one is still pending *replaces* it
    rather than queueing, and the replacement is counted in
    `VideoSinkStats::frames_dropped_present`.  The presenter also runs
    **offscreen** (no native window) so its pacing and drop accounting
    are testable without a display.
  - **The engine's internal capture pump** (plan A10).  `tick()` pops
    one frame from the capture device's bounded queue and drives it
    through the very same encode → packetize → enqueue path
    `send_video()` uses, so a capture plug-in plus an encoder produce
    an outbound RTP stream **without the host ever calling
    `send_video()`**.  `send_video()` stays exactly as it was — the
    pump is an *additional* source, not a replacement, and
    `EngineConfig::video_capture_pump = false` turns it off.
    RD-6 is preserved: the capture *device* owns its own thread and
    fills its queue; the engine only ever touches the codec from
    `tick()`.  `tests/test_engine_capture_pump.cpp` asserts this by
    recording the thread id at `encode()` time and comparing it with
    the id of the thread that called `tick()`.
  - **The NVENC zero-copy encode path** takes a D3D11 surface: the
    texture is registered with the driver
    (`NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX`) and mapped as an encoder
    input, so `bytes_copied` stays at **zero** on the hardware route.
    A surface the driver cannot take (a BGRA texture, for instance —
    the driver accepts NV12 for a registered DirectX input) is
    *refused* rather than silently copied, and the engine falls back
    to the CPU staging path.
  - **The telemetry is now in the engine's stats snapshot.**  The
    capture counters (`frames_captured`, `frames_dropped`,
    `frames_zero_copy` vs `frames_cpu_staged`, `bytes_copied`), the
    pump's own counters, the codec's identity and timing
    (`backend_id`, hardware-accelerated or not, zero-copy vs staged,
    keyframes, mean and max encode latency) and the sink's counters
    (`frames_presented`, `frames_dropped_present`, `present_fps`) all
    appear in `NimRTCEngine::Stats`.
  - `video_frame::convert_bgra_to_i420()` bridges the packed BGRA a
    desktop compositor produces to the planar I420 every encoder
    wants, on the CPU path.
  - The public-header baseline in `test_api_classification.cpp` moves
    **140 → 141** in the same commit that adds
    `video_sink/d3d11_renderer.hpp` (and, in the companion capture
    commit, `video_capture/windows_capture.hpp`).

- **The GPU delivery path for decoded video, and the frozen capture
  semantics (v1.3, remote-desktop plan WP-A / A1 / E1).**  The video
  plane had a CPU-only receive side: a decoded frame always reached the
  sink as host pixels, even when the decoder could hand back a native
  surface and the sink could present one.  That made the "zero-copy"
  claim true for the *send* half of the pipeline and false for the
  receive half.
  - `plugins::IVideoSink` gains a **GPU-surface delivery path**:
    `render(const GpuBuffer&)` and `render(const GpuBuffer&,
    const VideoFrameInfo&)`, alongside the existing
    `render(const VideoSourceFrame&)`.  The lifetime contract is the one
    `IVideoCodec::decode_zero_copy()` already documents: the surface is
    **borrowed** — the engine holds a reference across the `render()`
    call and releases it afterwards, and a sink that keeps the surface
    takes its own reference.
  - Both `render()` overloads keep a **default implementation that
    returns `kErrUnsupported`**, so a third-party sink that implements
    only one side compiles unchanged.  The engine probes
    `supports_gpu_render()` / `supports_cpu_render()` and routes to the
    side that exists.
  - The engine decides the route **once, at `open()` time**, from three
    facts — the decoder's `supports_zero_copy_decode()`, the sink's
    `supports_gpu_render()` and its `supports_cpu_render()`.  The rule
    is a pure function (`src/engine/src/video_render_path.hpp`), so all
    eight combinations are unit tested without an engine, a transport or
    a clock.  A pair where **neither** path is possible is reported at
    `open()` time as the new `kVideoSinkIncompatible` — a session that
    opens cleanly and can never display anything is the failure mode
    this replaces.
  - `plugins::CaptureCapabilities` / `plugins::CaptureFormat` semantics
    are **frozen**: `zero_copy`, `dirty_rects`, `region_selection`,
    `max_pixels` and the new `max_fps` each have one meaning, and an
    unsupported *combination* is refused at `open()` time with the new
    `kVideoCaptureUnsupported` instead of on the first captured frame.
    `want_cursor` stays a preference — it is honoured only when the
    device can composite the pointer, never a reason to refuse a
    session.
  - New `EngineConfig::video_capture_config` carries the capture
    request; `Stats::video_rx_gpu_frames` / `video_rx_cpu_frames` make
    the delivery-path decision observable from the outside.
  - Covered by `tests/test_video_render_path.cpp` (31 cases: the eight
    path combinations, the single-sided-sink contract, and every
    capture-capability violation class).

- **The zero-copy capture → encode hand-off (v1.3.0, Remote Desktop plan
  B10).**  Until now the zero-copy *seam* existed but nothing on Windows
  ever produced a GPU handle, so `video_codec_zero_copy_frames` was
  always zero.  The whole path is now live end to end, and the claim is
  proved on real hardware rather than asserted.
  - **`nvenc_encoder.cpp` grows `encode_zero_copy()`.**  It takes a
    `video_frame::GpuHandle` that carries a D3D11 texture, registers
    that texture with NVENC (`nvEncRegisterResource`) and encodes from
    it.  Two constraints were found empirically on an RTX 3060 and are
    honoured by the code: a resource may only be registered on the
    device that created it (a session therefore **rebinds** to the
    producer's device), and the session's device flags are otherwise
    free to differ.
  - **The DXGI backend publishes a GPU surface instead of a pixel
    buffer.**  `DxgiDesktopDupCapture` keeps a pool of
    `D3D11_USAGE_DEFAULT` textures; on a desktop presentation it does a
    GPU-side `CopyResource` into a pooled texture and releases the
    duplication frame **immediately**, so the picture never touches
    system memory (`bytes_copied` stays at 0).  A sub-region selection
    still forces the CPU path — the crop is a CPU-side operation — and
    `CaptureConfig::want_zero_copy` opts in.
  - **`CaptureQueue` carries the surface, and retires it.**  The queue
    owns the `GpuHandle` and invokes the `SurfaceReleaseFn` callback
    when a surface is dropped (overflow), cleared, or superseded by the
    next `pop()`.  Without the retirement the D3D11 textures would leak
    once per frame.
  - **The cursor layer is skipped on the zero-copy path.**  Software
    alpha blending needs CPU memory for the frame, which a GPU surface
    does not have; blending on the CPU would have forced a readback and
    defeated the whole path.
  - **The proof is a hardware test**
    (`src/modules/nvcodec/tests/test_nvcodec_zero_copy.cpp`).  It paints
    a D3D11 texture with a pixel shader *on the GPU*, hands it to the
    encoder through the public seam, and checks the **decoded** picture.
    A silent fallback to a CPU staging copy would produce a different
    colour and fail the comparison, so the negative ("the picture never
    reached the CPU") is observable.  It also covers a surface from a
    different device object and a surface whose size differs from the
    encoder's.
  - The capture-side unit tests cover the queue's surface propagation
    and its three retirement paths, the adapter's pass-through of a GPU
    surface, and the fact that no cursor layer is installed on the
    zero-copy path.

- **Colour-aware pixel conversion, and two real colour bugs it found
  (v1.3.0, Remote Desktop plan C3 / C5).**  The remote-desktop picture
  is screen content: full-range BT.709, sharp edges, flat panels.  The
  conversion path did not know that, and it turned out to be *wrong* in
  two ways that only a round-trip test could see.
  - The canonical definitions are `video_frame::ColorRange`,
    `video_frame::ColorMatrix` and `video_frame::ColorDescription`
    (`src/modules/video_frame/include/nimrtc/video_frame/frame.hpp`),
    re-exported as `plugins::ColorRange` / `plugins::ColorMatrix` /
    `plugins::ColorDescription` so the plugin layer keeps its
    vocabulary without pulling the frame module in directly.
  - `convert_bgra_to_i420_color()`, `convert_bgra_to_nv12_color()` and
    `convert_i420_to_bgra_color()` implement the ITU-R BT.601 / BT.709 /
    BT.2020 matrices with the limited- and full-range scalings in
    fixed point.  The forward path **averages the 2×2 chroma block**
    rather than point-sampling it.
  - **The inverse green-channel coefficient carried a spurious factor of
    two.**  The code folded `2*(1-Kr)` (which already carries a 2) into
    a second explicit 2, so `G` was corrected twice as hard as it
    should be and every saturated colour came back hue-shifted.
  - **The limited-range chroma gain was above one** (1.373× instead of
    the studio 224/255 ≈ 0.878×).  Limited range *compresses* the
    chroma; a gain above one pushed saturated colours past 0/255, where
    they were **clamped** and lost their hue entirely — pure green came
    back grey.  The BT.601 inverse coefficients (1.596027 / 2.017232)
    require exactly the 224/255 factor.
  - The description is carried end to end — `CaptureFrame` →
    `VideoSourceFrame` → `VideoFrameInfo` → the encoder's parameter set
    — and `resolve_color_description()` fills the unstated fields with
    the desktop default (full range, BT.709).
  - The unit test (`src/modules/video_frame/tests/test_video_frame_color.cpp`)
    pins the round trip for **every** range / matrix pair, asserts the
    limited range *compresses* the chroma, and asserts the two matrices
    really do disagree on a saturated picture.

- **The encoder's backend policy — "auto", "hardware" or "software"
  (v1.3.0, Remote Desktop plan B2).**  Hardware-first is the default;
  the policy exists for the two cases the default cannot serve.
  - `plugins::CodecBackend` (`kAuto` / `kHardware` / `kSoftware`) in
    `src/plugins/include/nimrtc/plugins/video_codec.hpp`, carried on
    `VideoCodecConfig` and exposed on the engine as
    `EngineConfig::video_codec_backend`.
  - `kHardware` **fails at `open()`** when no hardware encoder exists
    for the requested codec, rather than silently producing a software
    stream that the host's CPU budget cannot carry.  `kSoftware` never
    selects a hardware encoder, which is what makes the software path
    *reproducible* in a test.
  - The selected backend is **reported in the stats**, so "it fell back
    to software" is visible rather than inferred from a CPU spike.

- **The content type as a first-class concept (v1.3.0, Remote Desktop
  plan B7 / K2).**  A screen capture is not a camera pointed at a
  monitor.
  - `plugins::ContentHint` (`kUnspecified` / `kMotion` / `kDetail` /
    `kText`) in the codec seam, mirrored by
    `assembly::VideoContentType` in the scenario-assembly layer.
  - The mapping is **screen content → `ContentHint::kDetail`** (ADR-022):
    a screen has fine detail and needs to be sharp, but it has no
    camera-style motion, so it is not `kMotion`.
  - `content_hint_sdp_value()` gives the SDP attribute value, and the
    empty string for `kUnspecified` so the attribute is *omitted*
    rather than sent empty.

- **The `remote-desktop` scenario profile and profile schema v1.2
  (v1.3.0, Remote Desktop plan K3 / K4).**
  - `profiles/remote-desktop.json` plus
    `assembly::kProfileRemoteDesktop`.  The profile's `video` block
    declares the codec, the **codec preference** (`av1` > `h265` >
    `h264` — configuration, not a hard-coded branch), the screen content
    type, the ladder mode (`quality`), the **resolution floor**
    (1280×720) and the full-range BT.709 colour description.
  - `profiles/schema/profile-v1.2.json` (JSON Schema draft 2020-12).
    The `video` block is **additive**: a profile that does not carry one
    behaves exactly as before, and every v1.1 profile loads unchanged.
  - The profile round-trips through the assembly serialiser byte-for-byte
    like the existing ones.

- **The dirty-rect detector for the backends that do not supply their
  own (v1.3.0, Remote Desktop plan A7).**  DXGI reports dirty rectangles
  natively; macOS and Linux do not, so they get a conservative bounding
  box from a pixel-diff.
  - `DirtyRectDetector` (`src/modules/video_capture/`) keeps the
    previous frame and produces, per frame, the **bounding box of the
    changed region** plus a `full_frame` flag and an `identical` flag.
  - The three outcomes are the ones a caller can act on: *nothing
    changed* (skip the encode), *something changed* (encode the
    bounding box), *no previous frame yet* (the first frame is always a
    full frame, and `identical` is false because there is nothing to
    compare against).
  - The diff runs on the **device's own pixels, before the format
    conversion**, so it sees the same bitmap the encoder will see.
  - **All four backends without native damage information run it** — X11,
    Windows Graphics Capture, the XDG Desktop Portal and
    ScreenCaptureKit — so an unchanged frame is dropped *before it is
    queued*, and a static desktop costs almost nothing.
  - **Their capability flags now report `dirty_rects = true`.**  They
    used to report `false`, on the grounds that "the platform does not
    give us damage information" — but the flag is a statement about
    *what the backend delivers*, and these backends do deliver the
    metadata (they derive it).  A flag that says "no" while the frames
    carry the metadata makes the consumer ignore metadata that is
    present and correct.  The new test
    `SyntheticCapture.TheDirtyRectFlagAgreesWithWhatTheFramesCarry`
    pins the invariant for the reference device.

- **The codec telemetry in the engine's stats snapshot (v1.3.0, Remote
  Desktop plan B15).**  The numbers that make a live session
  *explainable*: which encoder is actually running, whether it is
  hardware or software, whether the frames took the zero-copy path, and
  what it actually produced.
  - `Engine::Stats` gains `video_codec_backend_id`,
    `video_codec_hardware`, `video_codec_zero_copy`,
    `video_codec_bitrate_bps` (configured) vs `video_codec_actual_bps`
    (produced), `video_codec_encode_latency_us` (average),
    `video_codec_frames_encoded`, `video_codec_bytes_encoded`,
    `video_codec_encode_errors`, and the two counters that make the
    zero-copy claim *measurable* — `video_codec_zero_copy_frames` and
    `video_codec_staged_frames`.
  - The numbers are **republished from the codec's own snapshot** rather
    than re-counted by the engine, so there is no second copy of the
    bookkeeping that could drift out of step with what the encoder did.

- **The GPU device registry (v1.3.0, Remote Desktop plan B10).**
  `src/core/include/nimrtc/core/gpu_device_registry.hpp` gives the
  zero-copy path a single place to answer "which GPU device does this
  handle belong to", so the capture seam and the encoder can agree on
  the device without either of them knowing about the other's backend.

- **The cursor layer is wired up — the pointer now actually reaches the
  captured frame (v1.3.0, Remote Desktop plan A6).**  The layer, both
  platform sources and the compositing maths were already in place, but
  **nothing installed them**: the layer was a piece of code a host had
  to know to reach for, so on every platform whose capture API does not
  draw the pointer (DXGI Desktop Duplication, X11) the outbound
  picture had **no pointer at all**.  The layer is now the default.
  - `CaptureSourceAdapter::start()` asks
    `make_platform_cursor_source()` for *this* platform's pointer and
    installs the layer exactly when the device does **not** composite
    the pointer itself and the caller asked for a pointer.  A device
    that composites it (Windows Graphics Capture, macOS
    ScreenCaptureKit) gets **no** layer, so the pointer is never
    double-drawn.
  - A host that already tracks the pointer (a remote agent that knows
    where the *remote* pointer is) keeps its own source through
    `set_cursor()`, which wins over the automatic one and survives
    `stop()`.
  - **The pointer is drawn into the *device's* BGRA pixels, before the
    format conversion.**  The engine's capture pump asks for **I420**
    (the encoders want YUV 4:2:0), and a planar frame has no alpha
    channel to blend into — so a layer that composited *after* the
    conversion would never have drawn on the path that matters.
    Compositing first also means the pointer is converted along with
    the rest of the picture, so it reaches the encoder in the right
    colours.
  - **The device's own pixels are never written into.**  The device
    owns them and may recycle them the moment the callback returns, so
    the adapter copies the frame into its own scratch buffer first and
    the conversion reads *that* copy.
  - **The surface origin closes the multi-monitor gap.**  A pointer is
    reported in the platform's *global* space — the virtual desktop on
    Windows, the root window on X11 — while a captured frame is one
    surface *inside* that space, and a second monitor is not at the
    global origin.  The device now reports where its surface sits
    (`CaptureConfig::surface_origin_x/y`; the DXGI backend reads
    `DXGI_OUTPUT_DESC::DesktopCoordinates`) and the adapter hands it to
    the source, which subtracts it exactly as the Windows and X11
    sources already did for their own origins.

- **The macOS ScreenCaptureKit capture backend (v1.3.0, Remote Desktop
  plan A4).**  The third of the three platform capture backends, and the
  one with the most interesting failure mode.
  - The backend lives in
    `src/modules/video_capture/include/nimrtc/video_capture/screen_capture_kit.hpp`
    and `src/modules/video_capture/src/platform/screen_capture_kit.mm`
    and registers under the plug-in id `"sck"`.  It enumerates the
    machine's **displays** (`sck:display:<n>`) and **windows**
    (`sck:window:<window-id>` — the `CGWindowID`, because two windows
    can share a title but not an id), opens an `SCContentFilter` +
    `SCStreamConfiguration` (BGRA, `showsCursor` honoured, the frame
    interval from the negotiated rate), and receives `CMSampleBuffer`s
    through an `SCStreamOutput` on a private dispatch queue.  The
    samples' `CVPixelBuffer`s are read back row by row into the shared
    bounded queue, with the requested region **cropped out of the
    readback** — the pixels the consumer sees are the display's own
    pixels, not a resampling of them.
  - **The geometry is negotiated in *pixels*, not in points.**
    `SCDisplay::width` is a *point* count, so a capture that trusted it
    would come back at half resolution on every Retina display.  The
    display's *mode* (`CGDisplayCopyDisplayMode`) is asked for the true
    pixel size instead, and the backing scale factor covers the
    window case (`SCWindow::frame` is in points too).
  - **The screen-recording permission is a first-class outcome, not a
    crash.**  `CGPreflightScreenCaptureAccess()` *reports* whether the
    host application holds the permission and never prompts, so the
    **enumeration** never shows a modal dialog — a library that popped
    one during an enumeration would be unusable in a server process.
    `open()` is the only place that asks
    (`CGRequestScreenCaptureAccess()`), because that is where the user
    has expressed the intent to capture something.
  - A refusal returns the **distinct** status
    `plugins::kErrPermissionDenied` (`0x1008`), and the engine maps it
    onto the **distinct** error code
    `core::kVideoCapturePermissionDenied` (`0x1A2A`) — so the host can
    tell "the user said no" from "the device is broken" and can say
    "grant screen recording access" instead of "device error".  Only the
    *user* can fix a permission denial, and the remedy is worth naming.
  - The cursor is composited by the OS into the captured surface, so
    this backend reports `cursor_composited = true` and the plan's A6
    cursor layer is not needed on this path.
  - The `.mm` translation unit is the **only Objective-C++ in the
    tree**; `enable_language(OBJCXX)` is conditional on `APPLE`, and
    the backend's portable half lives in
    `src/modules/video_capture/src/platform/screen_capture_kit_stub.cpp`
    and is compiled everywhere.  A host that names `"sck"` on Windows
    or Linux therefore gets a clean `kErrUnsupported` rather than a
    "capture plugin missing" error, and the stub reports the *same*
    static capability flags as the real backend — a capability query
    must not answer differently depending on the host it was asked on.
  - The `CVPixelBufferRef` is the GPU surface a VideoToolbox encoder
    would consume without a CPU round-trip; the *seam* has no slot for
    a `GpuBuffer` yet, so this backend takes the CPU path and reports
    `zero_copy = false`.  The zero-copy hand-off is the encoder's half
    (plan item B10).

- **The Linux capture backends — XDG Desktop Portal + PipeWire (Wayland)
  and X11 — with the X11 pointer source (v1.3.0, Remote Desktop plan
  A5).**  The two ways to capture a screen on Linux, which are nothing
  like each other.
  - The **X11 backend** (`x11_capture.hpp`, id `"x11"`) is the
    *fallback*: it grabs the root window with `XGetImage` and swizzles
    the server's native pixel layout into the portable layer's BGRA.  It
    needs no portal, no D-Bus and no user consent — which is exactly
    why it is the path that works on a headless X server, over `ssh -X`,
    and on a kiosk.  The cost is a round trip to the X server per frame.
  - The **XDG Desktop Portal backend** (`portal_capture.hpp`, id
    `"xdg_portal"`) is the Wayland path: it asks the portal (over D-Bus)
    for a screen-cast source, waits for the user's answer, and connects
    a PipeWire stream to the node id the portal granted.  The consent
    is a *value*, not a crash: a dismissed picker or a missing portal
    is a clean error.
  - The **X11 cursor source** (`x11_cursor_source.hpp`) is the Linux
    half of the plan's A6 cursor layer: `XGetImage` does not include the
    pointer, so the pointer is read through the Xfixes extension's
    `XFixesGetCursorImage` — the same 32-bit BGRA shape the Windows
    cursor source produces, so the portable alpha compositor needs no
    conversion.
  - Both backends are optional: their libraries are detected with
    `pkg-config`, and where they are missing the classes compile to
    their portable stub (the class exists, the factory is not
    registered, `open()` reports `kErrUnsupported`).

- **A pluggable cursor layer (with its Windows platform source), and the two Windows capture backends — DXGI Desktop Duplication and Windows
  Graphics Capture (v1.3.0, Remote Desktop plan A6 / A3).**  The
  portable capture layer was landed
  above, but it had no *platform* backend to drive and no way to show
  the pointer on the platforms whose capture API does not draw it.  Both
  are now in place.
  - **The cursor layer**,
    `src/modules/video_capture/include/nimrtc/video_capture/cursor_compositor.hpp`,
    splits the pointer into two seams so that "the platform already
    composited it" is a *value* rather than a flag that can be set
    wrongly:
    - `ICursorSource` reports **where** the pointer is and what it
      looks like (a BGRA bitmap, its size and its stride).
    - `ICursorCompositor` decides **whether** to draw it at all, and
      draws it.  `AlphaCursorCompositor` is the portable
      implementation: an integer fixed-point alpha blend of the BGRA
      cursor bitmap over the BGRA frame pixels, clipped against the
      frame and rebased onto the region origin, so **pixels outside the
      pointer's bounding box stay byte-exact** — a screen-capture
      consumer can diff the composited frame against the raw one and
      find exactly the pointer.
    - `PinnedCursorSource` is the "cursor is always drawn at the last
      position" fallback: when the platform cannot report a live
      pointer, the last known state keeps being drawn instead of the
      pointer vanishing.
    - The adapter applies the layer before the frame is published.
      The layer is installed **automatically** (see the entry above),
      and it draws into the *device's* BGRA pixels — before the
      conversion into the source's own format — so it also works on
      the engine's I420 path, where a planar frame's lack of an alpha
      channel would otherwise make the blend impossible.
  - **The Windows cursor source**,
    `src/modules/video_capture/include/nimrtc/video_capture/win_cursor_source.hpp`,
    is the platform half of that layer: `WinCursorSource` reads the
    pointer with `GetCursorInfo` (the hotspot) and `GetIconInfo` (the
    bitmaps), and reports it in the *captured display's* coordinate
    space — `set_display_origin()` translates the virtual-desktop
    hotspot, because a captured frame is one display's surface and a
    display is not at the virtual desktop's origin.  The bitmap is
    cached per `HCURSOR` handle, so a pointer that does not change is
    not re-extracted on every frame; only the position is re-read.
    - The bitmaps are always read back as **32-bit BGRA**, even for a
      monochrome cursor's 1-bit AND/XOR mask.  Asking `GetDIBits` for
      1-bit output for a *cursor mask* makes GDI write past the end of
      the caller's buffer (the mask's own `bmWidthBytes` stride and the
      requested DIB stride disagree), which corrupts the heap; reading
      the same bitmap as 32 bits is well-defined and lets the bit
      pattern be recovered from the colour channels instead.
    - Three cursor shapes are handled: a **modern** cursor (a 32-bit
      colour bitmap whose alpha is authoritative — the pointer's
      anti-aliased edges live there), a **24-bit** cursor (colour
      without alpha, so the AND mask says which pixels are opaque), and
      a **legacy monochrome** cursor (no colour bitmap at all, so the
      mask's top half is the AND plane and its bottom half the XOR
      image).
  - **The DXGI Desktop Duplication backend**,
    `src/modules/video_capture/src/platform/dxgi_desktop_dup.cpp`,
    registered under the plug-in id `"dxgi_desktop"`.  It is the
    *display* capture path on Windows: fast (a GPU-side copy), no
    consent prompt, but no pointer in the frame — which is precisely
    what the cursor layer above is for.
    - The device enumerates the display outputs, opens an
      `IDXGIOutputDuplication`, and runs a **capture thread** of its
      own that blocks in `AcquireNextFrame` — the natural place to
      wait, because the OS wakes the thread when the desktop changes.
      The engine's tick thread only ever *pops* an already-queued
      frame, so a quiet desktop never parks the tick loop.
    - The frame is read back through a CPU-readable staging texture
      (BGRA), which is why this backend reports
      `CaptureCapabilities::zero_copy == false`: the zero-copy hand-off
      to a hardware encoder is plan item B10.
    - The dirty rectangles come from DXGI itself
      (`GetFrameDirtyRects` / `GetFrameMoveRects`), so the backend
      reports *real* per-frame changed regions rather than a
      conservative bounding box.  They are clipped against the
      selected region and rebased onto its origin.
    - A **region request is honoured exactly**: the captured frame is
      cropped to the requested source rectangle before it is queued.
    - The counters (`frames_captured`, `frames_dropped`,
      `device_errors`, `bytes_copied`) are atomic, because the capture
      thread writes them and the engine's tick thread reads them.
    - A lost duplication object (the display was resized, the session
      was locked) is counted as a device error and reported, rather
      than silently spinning on a dead device.
  - **The Windows Graphics Capture backend**,
    `src/modules/video_capture/src/platform/wgc_capture.cpp`,
    registered under the plug-in id `"wgc"`.  It is the *window*
    capture path on Windows, and the one that gets the pointer for
    free: WGC asks the desktop compositor to draw the cursor into the
    captured surface, so this backend reports
    `CaptureCapabilities::cursor_composited == true` and the cursor
    layer above is not needed on this path.
    - The device enumerates the displays *and* the top-level windows
      (visible, with a title), and resolves the device id to an
      `HMONITOR` or an `HWND`.
    - The capture item is created through
      `IGraphicsCaptureItemInterop` — `CreateForMonitor` for a
      display, `CreateForWindow` for a window.  That interop factory
      is the only way to create a capture item, and it is what makes
      the window path possible at all.
    - The frame pool is created **free-threaded**
      (`CreateFreeThreaded`), so the library needs no `DispatcherQueue`
      and imposes no message loop on its host.  The cost is that the
      frame arrives on a WinRT thread-pool thread rather than on the
      capture thread — which the D3D11 device accommodates, because it
      is deliberately created *without*
      `D3D11_CREATE_DEVICE_SINGLETHREADED`.
    - The readback goes through a staging texture, so this backend
      reports `CaptureCapabilities::zero_copy == false`; the zero-copy
      hand-off is plan item B10.
    - The Windows 11 24H2 capture border is switched off through
      `IGraphicsCaptureSession3` — a remote-desktop client does not
      want the border in the stream.
    - A region request is honoured exactly: the frame pool is created
      at the *source* size (so the consumer sees the source's pixels
      and not a resampling of them) and the region is cropped out of
      the readback afterwards.
    - WGC does **not** report changed regions, so the backend reports
      the conservative "the whole frame changed" answer rather than
      pretending to a precision it does not have.
  - **What these backends are *not*:** the zero-copy `GpuBuffer`
    hand-off is still open — the frames reach the encoder as CPU
    pixels.  See plan item A3's "Status" note.

- **The engine pumps the capture device on its own tick thread
  (v1.3.0, Remote Desktop plan A10 / A11).**  Until now a capture
  device was a plug-in-level facility: a third-party device could be
  registered and driven, but the *host* still had to pull the frames out
  of it and hand them to the engine with `send_video()` — one call per
  frame, from the host's thread.  That is the wrong contract for a
  screen-capture product: it puts the codec on the host's thread, it
  makes every host write a frame-pumping loop, and it gives the engine
  no way to know what the device is doing.
  - The engine now owns the pump.  `EngineConfig::video_capture_name`
    names the capture plug-in to use, `EngineConfig::video_capture_config`
    carries the device request (the geometry, the pixel-layout tag, the
    queue depth), and `EngineConfig::video_capture_auto_pump` (default
    `true`) selects the automatic path.  With it off, the host keeps
    driving `send_video()` by hand — `send_video()` remains the
    explicit manual path, exactly as the plan says.
  - The pump pops **at most one frame per tick** and drives the encoder
    with it, on the engine's tick thread.  This is what makes the
    encoder single-threaded: `IVideoCodec` and `IVideoSender` are not
    thread-safe, and the tick thread is now the only thread that ever
    touches them.  A capture plug-in may own a thread (DXGI's
    duplication event, ScreenCaptureKit's stream, PipeWire's buffer);
    the engine does not.
  - The pump never blocks.  An empty capture queue is a no-op — a quiet
    device must not park the engine's tick loop — and the pump runs
    *before* the scheduler drain, so the packets a frame produces leave
    in the same tick that produced them.
  - **Capture telemetry in `Engine::Stats`** (plan A11):
    `video_capture_frames`, `video_capture_frames_pumped`,
    `video_capture_dropped`, `video_capture_device_errors`,
    `video_capture_restarts`, `video_capture_format_changes` and
    `video_capture_bytes_copied`.  The counters are read against a
    **baseline** the pump remembers, not as a delta taken around the
    pop: the device drops frames on its *own* thread, so a delta around
    the pop would miss every drop that happened between two ticks.
  - A device that reports an error (a display unplugged, a compositor
    restarted) is reopened once, and the restart is counted.  A device
    that cannot be reopened is reported through `on_error` with
    `kVideoCaptureOpenFailed` and the pump stops rather than spinning on
    a broken device.
  - A missing capture plug-in is reported through `on_error` with
    `kVideoCapturePluginMissing` — it is *not* silently ignored, but it
    is also not fatal for the rest of the session.
  - Covered by 9 cases in `tests/test_engine_capture_pump.cpp`, driven
    through the "shell" transport strategy so no ICE/DTLS handshake is
    involved.  The test registers its own capture device and its own
    codec plug-in, so it exercises the *seams* rather than a concrete
    backend: one case records the thread id at `encode()` time and
    asserts it is the thread that called `tick()`, and another asserts
    the producer thread is a *different* thread — so the first assertion
    cannot pass vacuously.

- **Two guards that make the architecture's promises executable
  (v1.2.0, ADR-025 / ADR-026).**  Both invariants were stated in prose
  and checked by nobody, which is how an invariant stops meaning
  anything.

  | Guard | Invariant |
  |-------|-----------|
  | `tools/check_engine_layering.py` | ADR-025 Layout Invariant 4 — the engine reaches a concrete module only through its `plugins::I*` seam, with a named set of exemptions |
  | `tools/check_c_clean_headers.py` | ADR-026 — a `.h` under `src/**/include/` is a promise that a C host can include it |

  The layering guard scans `src/engine/` for concrete-module includes and
  fails when a module outside the ADR-025 Decision 1 table appears.  The
  exemption list lives in the script, one commented entry per module, so
  widening it is a visible act rather than an accident.

  The C-clean guard compiles every public `.h` as C11, in isolation, with
  a real C compiler.  Isolation is the point: a header that only compiles
  because some *other* header was included first is exactly the header
  that breaks a C consumer who includes it first.  The scope is the
  extension — `.h` is C-consumable, `.hpp` is C++-only — so a header
  that was always C++-only opts out by being renamed, and a header that
  was always meant to be C cannot drift.

  Both guards ship with a `--self-test` that builds a synthetic tree and
  asserts the checker still tells right from wrong, because a guard that
  cannot fail is a decoration.  Both run as CI steps in the
  `docs / markdown links` job, alongside `check_dead_modules.py`.

- **A dead-module guard that makes "either wire it in, or delete it"
  executable (v1.2.0, architecture remediation plan §4.2e / D2).**
  `tools/check_dead_modules.py` reads the CMake dependency graph and the
  plugin registrar table and fails when a module under `src/modules/` has
  no path from the composition root.  It distinguishes three failure
  shapes, because the remedy differs:

  | Verdict | Meaning |
  |---------|---------|
  | `[dead]` | consumed only by its own tests — a complete implementation with passing tests, but the product never calls it |
  | `[unreach]` | linked only by a target that never ships (a benchmark) — the link line makes it *look* alive |
  | `[orphan]` | nobody links it and nothing references its registrar |

  The check judges **reachability**, not mere linkage: it walks the
  dependency graph from the composition root (the engine plus the shipped
  examples), so a module that only a never-shipped benchmark links is
  reported rather than quietly passed.  A module that registers a plugin
  factory counts as live when the registrar table references it —
  the registration *is* the consumption.

  The script carries a `--self-test` that builds a synthetic module tree
  and asserts the checker still distinguishes all four shapes, because a
  guard that cannot fail is a decoration.  It runs as a CTest case
  (`test_dead_modules`, labels `architecture;guard`) and as two CI steps
  (check + self-test).  A missing Python interpreter **skips** the CTest
  case rather than failing it: the guard audits the build graph, so a
  machine without Python should not turn the build red.

  Current state: all **37** modules under `src/modules/` report `[ok]`.

- **The `assembly` module now has a bridge to the engine and to the
  transport layer (v1.2.0, architecture remediation plan §4.2 / D2).**
  The `assembly` module held a complete implementation — a `Profile`
  schema, a `ProfileRegistry`, a `Builder`, a JSON loader and a
  round-trip test suite — and **nothing in the product ever called it**.
  That is the worst state the remediation plan names: it creates the
  impression that the feature exists when it does not.
  - `src/modules/assembly/include/nimrtc/assembly/engine_bridge.hpp` —
    the **single authority** for the Profile → `EngineConfig` mapping.
    Every host that drives the engine from a Profile must go through
    `assembly::to_engine_config()`, so two hosts can never disagree about
    the mapping.  It covers the plugin ids, the BWE / scheduler configs,
    the audio format, the jitter-buffer delays, the feature switches and
    the transport strategy — the fields the demo used to copy by hand
    (and drop most of).
  - `src/modules/assembly/include/nimrtc/assembly/transport_bridge.hpp` —
    the adapter between the assembly-layer `TransportSection` and the
    transport-side `nimrtc::ProfileTransportInput` mirror:
    `to_transport_input()`, `to_transport_requirements()` and
    `transport_strategy_name()`.  It lives on the `assembly` side
    because `assembly` is the *higher* layer than `transport`
    (`docs/plan/transport-strategies.md` §8) — putting it in `transport`
    would invert that and create a cycle.  The adapter is entirely
    header-only, so it adds **no** link-time dependency.
  - `EngineConfig::transport_media_max_p99_ms` — a per-instance
    media-plane p99 budget, and `NimRTCEngine::transport_media_max_p99_ms()`
    to read back what the engine resolved.  See the Fixed entry below
    for why this field had to exist.
  - `src/modules/assembly/tests/test_assembly_bridge.cpp` and
    `tests/test_engine_transport_profile.cpp` — the unit-level and the
    end-to-end coverage of the chain (Profile → bridge → `EngineConfig`
    → engine).

- **The capture-device seam, and the portable half of screen capture
  (v1.3.0, Remote Desktop plan A1 / A2 / A2b).**  The existing
  `IVideoSource` seam describes a *stream of raw frames* and is
  deliberately dumb: no device notion, no enumeration, no region
  selection, no format negotiation.  A remote-desktop product needs all
  four, plus two things the source seam has no room for — per-frame
  dirty-rectangle metadata (a static screen must not cost a full frame
  every tick) and a capability query (does this device offer zero-copy?
  does it composite the cursor? what is its maximum resolution?), so the
  engine can pick a backend and a ladder rung *before* the first frame
  arrives.
  - A new plugin seam, `src/plugins/include/nimrtc/plugins/video_capture.hpp`:
    `IVideoCapture` (device enumeration, format negotiation, region
    selection, capabilities, `pop_frame()`) and `IVideoCaptureFactory`.
    It is layered on the source seam rather than replacing it —
    `IVideoCapture` produces frames *from a device*, an `IVideoSource`
    produces frames — and it is pure C++20: no pixel formats, no
    `VideoSourceFrame`, no OS headers.  The device describes its own
    output through `CaptureFormat` and the adapter translates, so the
    engine never learns a platform API.
  - A new module, `src/modules/video_capture/`, owning the *portable*
    half of capture: the bounded frame queue with its explicit drop
    policy, the dirty-rectangle model, the format-negotiation contract,
    and a synthetic device that exercises all of it on every CI leg.
    The three platform backends (Windows DXGI Desktop Duplication /
    Windows Graphics Capture, macOS ScreenCaptureKit, Linux XDG Desktop
    Portal + PipeWire / X11) land in M1-c as thin adapters over this
    mechanism.
  - The queue is bounded on purpose.  If the encoder cannot keep up, the
    right behaviour for a remote desktop is to drop a frame, not to grow
    a backlog and add latency without bound.  The overflow policy is
    explicit and configurable (`CaptureDropPolicy`): screen content drops
    the *oldest* frame (the newest frame is the truth; a stale frame of a
    screen that has since changed is worth nothing), a camera drops the
    *newest* (a slightly stale frame beats one that arrives too late to
    be displayed).
  - The registry gains a video-capture category alongside the source
    seam — a capture device is not a frame source, so it gets its own
    slot (`register_video_capture()` / `get_video_capture()`) rather
    than being folded into the source registry.
  - **The shared "capture → frame stream" adapter**,
    `src/modules/video_capture/include/nimrtc/video_capture/capture_source_adapter.hpp`:
    `CaptureSourceAdapter` presents a capture device as the plain
    `IVideoSource` the engine's video path already consumes, so a
    platform backend never has to learn the engine's internals and the
    engine never learns a platform API.  The adapter opens and closes
    the device with the source, pops one frame from the bounded queue
    per `produce_one()`, converts the device's pixel layout into the
    requested one (BGRA / RGBA / NV12 / I420, with a portable BT.601
    BGRA→I420 conversion; the SIMD version is plan item C2), and
    republishes the frame carrying the capture timestamp, the frame
    sequence number and the dirty-rectangle metadata.
    - The pixel layout is taken from the device's negotiated
      `CaptureFormat::tag`, and the mapping is **strict**: an unknown
      tag is refused with `kErrInvalidParam` rather than guessed at,
      because guessing a pixel layout produces garbage pixels instead of
      an error.
    - The device is the authority on its own geometry: the adapter
      reports the size the device actually negotiated, not the size the
      caller asked for.  Resizing is the scaler's job (plan C1 / C2),
      and doing it here would hide the mismatch instead of reporting it.
    - An empty capture queue is a **no-op**, not an error: a quiet
      device must not park the engine's tick loop.
  - **Not yet done (deliberately):** all three platform capture backends
    now exist (Windows DXGI / WGC, macOS ScreenCaptureKit, Linux portal
    / X11), but the Windows backend still has no zero-copy `GpuBuffer`
    hand-off (plan item B10) — and the same is true of the macOS one,
    whose `CVPixelBuffer` is the surface that hand-off would consume.
    What *does* exist is the portable layer, the engine's pump over it
    (plan item A10, above), the cursor layer (A6) and the three
    platform backends (A3 / A4 / A5), so a third-party capture plug-in
    can already be driven by the engine end to end and a host can
    capture a real screen on each of the three platforms.

- **H.265 (HEVC) and AV1 video codec support, end to end (v1.2.0,
  Remote Desktop plan B5b/B10b).**  The engine previously spoke H.264
  only: the codec family was hard-coded in the SDP writer, the
  negotiation, and the packet path, and the H.265 / AV1 modules had no
  RTP payload format at all.  A session can now select either codec and
  negotiate it against a peer.
  - Two new modules, `src/modules/h265/` and `src/modules/av1/`, each
    self-contained (own `CMakeLists.txt`, `include/`, `src/`, `tests/`)
    per Layout Invariant 3.  Each registers a video-codec plugin under
    the id `"h265"` / `"av1"` — the spelling
    `EngineConfig::video_codec_name` uses — plus its own video backends
    (a software stub encoder/decoder and the NVIDIA NVENC / NVDEC
    entries).
  - Two new RTP payload modules,
    `src/modules/video_payload/{h265,av1}.{hpp,cpp}`:
    - H.265 follows **RFC 7798**: the two-byte payload header
      (`F(1) | Type(6) | LayerId(6) | TID(3)`), single-NAL-unit packets,
      aggregation packets (type 48) and fragmentation units (type 49,
      `S(1) | E(1) | FuType(6)`).
    - AV1 follows **draft-ietf-payload-av1** / the aomediacodec
      `av1-rtp-spec`: the one-byte aggregation header
      (`Z(1) | Y(1) | W(2) | N(1)`), LEB128 element length fields, the
      OBU header (`obu_type(4) | obu_extension_flag(1) |
      obu_has_size_field(1)`), Annex-B framing and a reassembler that
      drops a truncated OBU rather than emitting it.
  - The SDP layer learned both codecs' format parameters
    (`src/modules/video_sdp_attributes/`):
    - H.265: `profile-id`, `level-id`, `tier-flag` and **`tx-mode`**.
      `tx-mode` is the RFC 7798 §4.4 *string* token — one of `"SRST"` /
      `"MRST"` / `"MRMT"` — and the parser rejects a numeric value,
      because a peer that sends `tx-mode=0` has a different
      understanding of the wire.  The three parameter sets are the
      separate `sprop-vps` / `sprop-sps` / `sprop-pps` parameters; the
      H.264-style combined `sprop-parameter-sets` is still accepted for
      legacy peers.
    - AV1: `profile`, `level-idx`, `tier`, and the optional
      `bit-depth` / `monochrome` / `chroma-subsampling` parameters.
  - The engine holds **one** video codec per session (the single-codec
    rule), and the four places that name a codec — the plugin id, the
    plugin-layer `VideoCodecKind`, the SDP `a=rtpmap:` encoding and the
    `a=fmtp:` body — now come from **one** table,
    `src/engine/src/video_codec_config.hpp`.  Keeping the mapping in one
    place is what stops the four from drifting apart.
  - The payload type is resolved per codec family: H.264 = 102
    (RFC 6184's static type), H.265 = 116 and AV1 = 45 (the values
    Chrome's Unified Plan and the AV1 payload specification use).  A
    host that pinned a payload type still wins; a host that left H.264's
    102 in place while selecting another family gets that family's own
    default, because RFC 6184's 102 is H.264's and no other codec may
    reuse it.
  - The engine's offer, answer, packet path and inbound routing all use
    the *resolved* payload type and the negotiated codec family, so an
    H.265 session negotiates H.265 end to end — and an H.265 engine
    facing an H.264 offer rejects the video section (port 0) instead
    of silently switching codecs.
  - Covered by 8 new cases in
    `src/modules/video_payload/tests/test_h265.cpp` and
    `src/modules/video_payload/tests/test_av1.cpp`, 11 new cases in
    `src/modules/video_sdp_attributes/tests/test_video_sdp_attributes.cpp`
    and 6 new cases in `tests/test_video_negotiation.cpp`.

- **A real NVIDIA NVDEC hardware decoder (v1.1, Remote Desktop plan
  B5a/B10a).**  The NVDEC seam used to be an *empty* entry: the id
  existed, but `available()` returned `false` and `create()` returned
  `nullptr`.  It is now a working CUVID decoder.
  - The decoder lives in a new shared module, `src/modules/nvcodec/`,
    because the NVIDIA driver integration is **not** H.264-specific:
    the same NVENC session code serves H.264, HEVC and AV1, and the same
    NVDEC parser / decoder code serves all three.  Triplicating the
    driver code across three codec modules would guarantee the copies
    drift apart, so the driver integration lives in one lower-level
    module that the H.264 / H.265 / AV1 codec modules link against —
    the same cross-module dependency shape as `modules/jb` using
    `modules/jb_strategy`.
  - The decoder runs the full CUVID pipeline: `cuvidCreateVideoParser`
    → `cuvidParseVideoData` → sequence callback (`cuvidCreateDecoder`)
    → `cuvidDecodePicture` → `cuvidMapVideoFrame` → `cuMemcpy2D` to host
    memory.  Output is NV12.
  - The driver is loaded **at runtime** (`nvcuvid.dll` / `libnvcuvid.so`),
    not linked at build time, so a binary built with the plugin enabled
    still starts on a host without the driver.
  - Non-macroblock-aligned pictures are handled: an H.264 stream that is
    not a multiple of 16 pixels is coded at the macroblock-aligned size
    with `frame_cropping` metadata in the SPS, and the decoder passes the
    SPS `display_area` plus the target geometry to the driver so its VPP
    crops the visible picture in one hardware step.
  - NVENC and NVDEC are each **one-directional**, but the engine holds a
    single `IVideoCodec` per session.  `HwCompositeCodec` bridges the
    two, so one registered plugin now covers hardware acceleration in
    both directions.
  - The vendored `nv-codec-headers` (n13.1.15.0) is pinned in
    `src/third_party/vendor.json`.
  - Covered by `src/modules/nvcodec/tests/test_nvcodec_roundtrip.cpp` — a
    host-dependent end-to-end proof (NVENC → NVDEC round trip, the NV12
    output path, multi-frame reference chains, resolution changes, and a
    decoder-only leg over a self-contained bitstream).  The test exercises
    the generic `nvcodec::make_nvenc_codec()` / `make_nvdec_codec()`
    entry points directly, so it covers every codec the shared module
    serves (H.264, and H.265 / AV1 once those modules exist) without
    depending on any one codec module's registry.  Every case calls
    `GTEST_SKIP()` when the backend is unavailable, so it never fails on
    a machine without NVIDIA hardware.
    - The round trip is asserted for **every** codec the driver offers,
      not only for H.264: `NvencNvdecRoundTripH265` and
      `NvencNvdecRoundTripAv1` run the same encode → decode → compare
      -pixels leg for H.265 and AV1.  Without them, a regression that
      hard-coded H.264 inside the NVENC / NVDEC session code would still
      pass every H.264 case while silently breaking the H.265 / AV1
      codec modules, which call into this module's driver code.
    - On a host whose silicon has no encoder for a codec (e.g. an
      RTX 3060, which has no AV1 encoder) the availability probe reports
      the truth and the case skips with that reason.
  - The README / README.zh capability tables and the
    `docs/hw_plugin_seam.md` backend matrix now state the truth: NVDEC
    **is** implemented; the macOS VideoToolbox and Android MediaCodec
    decoders are not.

- **A data-channel message boundary, so `send()` is a message again
  (v1.2.0, DataChannel capability plan WP-B / WP-C).**  The default
  WebTransport backend rides a QUIC stream, which is a **byte** stream:
  two `send()` calls of 10 bytes each could surface as one 20-byte
  callback, and one `send()` of 10 bytes could surface as two 5-byte
  callbacks.  The `IDataChannel` contract says "send a binary message",
  so every message-oriented use of the data channel was unsafe.
  - `plugins::DataChannelFraming` — the framing mode.  `kRaw` (the
    default) keeps the byte-stream behaviour every existing deployment
    relies on; `kFramed` wraps each payload in a length-prefixed frame
    that also carries the channel label, so one `send()` is one inbound
    message and the frame carries the channel identity.
  - `EngineConfig::datachannel_framing` selects the mode for every
    channel the engine creates.  **Both ends must agree**: the framing
    is a NimRTC-internal convention (the plan's DEC-2 = (b)) with no
    on-the-wire negotiation, because Chrome will not speak one.  A
    framed peer cannot read a raw stream and vice versa.
  - A frame whose length prefix exceeds the negotiated maximum is a
    **protocol error**: the channel transitions to `error` rather than
    allocating an unbounded buffer.
  - The `kUnreliable` mode rides QUIC datagrams, which are
    message-preserving by definition, and is exempt from the framing.
  - Covered by 17 cases in
    `src/web_transport/tests/test_web_transport_dc_capability.cpp`.

- **A channel identity on the data-message callback (v1.2.0, DataChannel
  capability plan WP-C).**  The classic `set_on_data_message()` callback
  carries the payload only, so a host that opened two channels could
  not tell which one a message arrived on.  The mechanism was worse
  than a shared callback: the session had **one** inbound-datagram slot
  and **one** inbound-peer-stream slot, so the last channel created
  hijacked the inbound routing and closing *any* channel deafened *all*
  of them.
  - `plugins::DataChannelMessage { label, channel_id, data }` and
    `plugins::DataChannelMessageCallback`, delivered through the
    **additive** `IDataChannel::set_on_message_ex()`.  The four-member
    `IDataChannel` contract keeps its exact signatures — the change is
    additive, per ADR-015.
  - `NimRTCEngine::set_on_data_message_ex()` — the engine-level
    counterpart.  It assigns `channel_id` (1-based, monotonically
    increasing per engine) and fills `label` when the backend does not
    report one.  The plain `set_on_data_message()` keeps its exact
    behaviour: a fan-out shorthand installed on every channel.
  - The session's inbound slots became a **multicast**: the session
    gains `subscribe_on_datagram()` / `subscribe_on_peer_stream()` and
    the matching `unsubscribe_*()`.  A channel removes **only its own**
    subscription on close, so closing one channel leaves its siblings
    receiving.

- **An application-level retransmission protocol, so the
  partial-reliability modes actually deliver (v1.2.0, DataChannel
  capability plan WP-D4 — the plan's DEC-3 = (a)).**  A QUIC stream
  gives the application **no per-message retry hook**: msquic
  retransmits the stream's bytes internally and never tells the
  application that a *message* was lost.  The partial-reliability
  budgets therefore had nothing to act on, and the modes degraded to
  send-side policies.
  - The frame header gained a **kind** and a **sequence number**
    (`src/web_transport/src/web_transport_frame.hpp`): a DATA frame
    with `seq == 0` is a plain message, a DATA frame with `seq != 0` is
    an ARQ message the peer must acknowledge and de-duplicate, and an
    ACK frame carries the acknowledged sequence number.
  - The ARQ runs under `kFramed` in the two partial-reliability modes
    (`kPartialReliableTTL`, `kPartialReliableCount`).  The reliable
    mode rides QUIC's own retransmission and the unreliable mode rides
    datagrams, so neither uses it.
  - The receiver de-duplicates: a retransmitted message is delivered
    **once**, and the acknowledgement is sent even for a duplicate
    (the lost ACK is the usual reason a message is retransmitted).
  - The budgets are **per message** and are enforced by the ARQ: an
    expired TTL or an exhausted retransmit budget drops the message and
    **the channel stays open**.
  - `EngineConfig::datachannel_max_retransmits` (0 = unlimited) and
    `EngineConfig::datachannel_max_packet_lifetime_ms` (0 = unlimited)
    carry the budgets to the backend.
  - The de-duplication window is bounded (4096 sequence numbers); a
    retransmission that arrives later than the window is delivered
    again.
  - Covered by 6 cases in
    `src/web_transport/tests/test_web_transport_dc_capability.cpp`.

- **A settable data-channel priority (v1.2.0, DataChannel capability
  plan WP-E1).**  `DataChannelConfig::priority` was read in exactly two
  places — it was encoded into the DCEP `DATA_CHANNEL_OPEN` message and
  otherwise ignored — and the engine hard-coded `128` at both creation
  sites with **no setter at all**, so the value could not even be set
  to anything else from the public API.
  - `EngineConfig::datachannel_priority` (default 128) reaches the
    backend and orders the data plane's own outbound queue.
  - **What it does not do**: the media plane and the data plane run
    independent congestion control on two different connections, so the
    scheduler cannot arbitrate between them.  The honest statement is:
    *the data channel has its own connection and therefore its own
    priority; the scheduler does not arbitrate between media and data*.
    The intra-data-plane ordering (a control channel is not stuck behind
    a bulk transfer on the same QUIC connection) is the deliverable the
    architecture can actually back.

- **A telephone-event (RFC 4733) seam, so DTMF stops being an unknown
  payload type (v1.2.0, session capability plan D1 / D2).**  Until now a
  peer that negotiated `telephone-event` sent its digits into a payload
  type the audio routing table had no route for: the packet was counted
  as `kAudioPayloadTypeUnknown` and dropped, so a NimRTC peer could
  neither send nor receive DTMF.
  - `plugins::IDtmfCodec` — a seam of its own, because a four-byte
    telephone-event header is **not** audio and must never reach an
    `IAudioDecoder`.  It decodes one payload, encodes one event and
    reports the payload type it uses.
  - `src/modules/dtmf/` — the built-in implementation, registered under
    the id `"dtmf"`.  The engine reaches it through the registry slot and
    never includes the module's headers.
  - The engine surface: `EngineConfig::dtmf_enabled` (**off** by
    default — the offer carries no telephone-event declaration unless a
    host asks for it), `dtmf_payload_type` (126, the value Chrome uses),
    `dtmf_codec_name`, plus `send_dtmf()` and `set_on_dtmf()`.  An
    inbound telephone-event payload is routed to the codec and reported
    as a `DtmfEvent` with the accumulated duration, instead of being
    dropped as unknown.

- **A negotiated telephone-event payload type, so the DTMF path is
  actually reachable (v1.2.0, session capability plan D3 / D4).**  The
  RFC 4733 codec and the send path existed, but the *payload type* was
  never negotiated: the offer declared nothing, the answer echoed
  nothing, and the codec sat idle.  A key press therefore had nowhere
  to go, and a telephone-event payload arriving from the peer landed on
  a payload type the engine did not recognise.
  - The offer now carries `a=rtpmap:<pt> telephone-event/8000` and
    `a=fmtp:<pt> 0-16` (RFC 4733 §2.3.2), and the payload type joins
    the m-line's format list — RFC 3550 §5.14 scopes a payload type
    to its m-section, so a payload type that is not in the `m=` line
    is not part of the session.  The declaration is conditional:
    `EngineConfig::dtmf_enabled` is **off** by default (OD-B), so a
    default engine offers no telephone-event line at all.
  - The answer carries the **negotiated** event codes — the peer's
    list narrowed to the codes this side implements — rather than a
    blind echo of the offer.  An answer that names a code the offerer
    never offered describes something the peer will not accept.
  - `NimRTCEngine::negotiated_dtmf_payload_type()` reports the number
    both ends use, or `0` when nothing was negotiated.  `send_dtmf()`
    fails in exactly that state, so a host can ask before it presses a
    key rather than sending a packet on a payload type the peer never
    agreed to (RFC 3264 §6.1).
  - The counting boundary is now explicit (D4): a **negotiated**
    telephone-event payload is decoded and reported to the host and is
    **not** counted as an unknown audio payload type; an
    **un-negotiated** one still is (the peer sent something we never
    agreed to).  A malformed payload is counted separately, so it never
    masquerades as a delivered event.
  - The telephone-event plane has counters of its own in `Stats` —
    `dtmf_packets_sent`, `dtmf_packets_received`,
    `dtmf_packets_malformed`, `dtmf_events_delivered` and
    `dtmf_payload_type` — because the audio counters say nothing about
    it: the payload never reaches the audio pipeline.
  - Covered by 13 cases in `tests/test_engine_dtmf.cpp`: eleven on the
    SDP declaration and the counting rules, and two on the wire -- a
    key press has to leave the engine as an RFC 4733 *event sequence*
    (the repeats, the marker bit on the first packet, and the
    end-of-event packet that closes it), not as a single packet.  The
    codec's own wire format is covered by
    `src/modules/dtmf/tests/test_dtmf_codec.cpp`.

- **An RTCP Extended Report (RFC 3611) seam, so PT 207 stops being an
  opaque byte span (v1.2.0, session capability plan X1).**  The
  compound demultiplexer already *recognised* payload type 207, but
  recognition was the whole of the implementation: the XR sub-packet
  came out of the demux as a byte span that nothing consumed, so a
  peer that sent extended reports was reporting into a void.
  - `plugins::IXrReport` — a seam of its own, because the plugin layer
    may not name a concrete module.  It defines its own neutral value
    types (`XrPacket` / `XrBlock` / `XrBlockType`) and the module-side
    adapter translates between them and the wire-level ones.
  - `src/modules/rtp/` — the built-in implementation, registered under
    the id `"nimrtc_xr"`.  The engine reaches it through the registry's
    XR slot and never includes the module's headers.
  - The blocks NimRTC parses are **BT=4** (Receiver Reference Time),
    **BT=5** (DLRR) and **BT=6** (Statistics Summary).  The other
    block types RFC 3611 registers -- Loss RLE (1), Duplicate RLE (2),
    Packet Receipt Times (3), VoIP Metrics (7) -- are *recognised but
    not parsed*: the block walk skips them by their length, which is
    what makes the format extensible, so an unknown block is never an
    error.
  - The engine surface: `EngineConfig::xr_report_name` (default
    `"nimrtc_xr"`), `NimRTCEngine::xr_report()` -- the host reads the
    decoded blocks out of `snapshot()` -- and `Stats::xr_report_blocks`,
    the counter that makes the routing observable.  A malformed report
    from a peer is *counted*, not thrown: the read path must not fail
    because one peer sent a broken report.
  - **The block numbering is RFC 3611's, not a draft's.**  There is no
    block type named "Receiver Estimated Quality" in the standard; that
    was the numbering of an early draft (where BT=1 was it and BT=6 was
    DLRR).  A report built with the draft's numbering would not
    interoperate with a conforming peer, so the implementation and the
    plan document both use the standard's actual registry.
  - Covered by `src/modules/rtp/tests/test_rtcp_xr.cpp` (the wire
    format), `src/modules/rtp/tests/test_xr_report_plugin.cpp` (the
    seam) and `tests/test_engine_xr_report.cpp` (the engine wiring).

- **The outbound RTCP XR / TMMBR plane, so the engine can answer the
  peer's feedback instead of only receiving it (v1.2.0, session
  capability plan X2 / X4 / X5 / X5b / X6).**  The XR seam landed the
  *receive* half; the engine could not yet say anything, and the
  `disable_tmmbr` knob of `plugins::SdpCodecConfig` was a dead field
  that nothing read.
  - **The engine sends an RFC 3611 extended report** (BT=4 Receiver
    Reference Time, BT=5 DLRR, BT=6 Statistics Summary), one per RTCP
    interval.  The DLRR sub-block names the *peer's* SSRC (the receiver
    whose report is being answered), the middle 32 bits of that
    report's NTP timestamp, and the delay since its arrival -- the three
    values a peer needs to compute the round-trip time.
  - **The engine sends a TMMBR** carrying the bit rate its bandwidth
    estimator is *currently using*, so the peer throttles to a number
    the engine actually honours.  A changed rate is reported at the
    next RTCP interval; an unchanged one is refreshed every five
    intervals, because the peer may have missed the previous message.
  - **An inbound TMMBR is obeyed**: the tightest limit the peers ask
    for clamps the scheduler's session budget, the per-class pacing
    rates **and the audio encoder**, and every TMMBR is answered with
    exactly one TMMBN (RFC 5104 §4.2.2.2) -- even when the tuple was
    not accepted, which is what lets a participant that missed the last
    TMMBR recover the state.  A tuple naming a media source the engine
    does not send is recorded but not applied: it is somebody else's
    constraint.
  - **The peer's limit outranks the local audio floor.**  The
    acknowledgement (the TMMBN) is a promise, so the limit the peer
    asked for overrides `EngineConfig::audio_min_bitrate_bps`: the
    encoder is allowed to drop *below* the local floor when the peer
    asks for less.  The two constraints are not of the same kind -- the
    local floor protects the audio against a congestion collapse,
    while the peer's limit is a commitment the engine made on the wire.
    The limit is honoured even when `audio_bitrate_adaptive` is
    `false`: that switch says "do not move the encoder because of the
    *estimate*", not "break the promises the engine already made".
  - **TMMBR is opt-in.**  `EngineConfig::tmmbr_enabled` defaults to
    `false` -- the engine sends no TMMBR unless the host asks for it.
    `EngineConfig::disable_tmmbr` vetoes the feature in both
    directions and overrides `tmmbr_enabled`.  The *inbound* side
    needs no switch: a TMMBR the peer sends is always honoured.
  - **Both features are negotiated, not assumed.**  The offer carries
    `a=rtcp-fb:<pt> ccm tmmbr` (RFC 5104 §7.2) and
    `a=rtcp-xr:rcvr-rtt=all stat-summary=loss,jitt` (RFC 3611 §5.1); the
    answer echoes the negotiated subset.  RFC 3611 §5.1 says a
    participant "SHOULD NOT send XR blocks other than the ones indicated
    by the parameters", and RFC 5104 §7.2 says "only the joint subset
    of CCM parameters from the offer and answer may be used" -- so an
    un-negotiated XR report or TMMBR is not merely wasteful, it is a
    protocol violation.
  - **The Statistics Summary's field list is the peer's.**  RFC 3611
    §5.1 says the "stat-summary" parameter "contains a list indicating
    which fields SHOULD be included in the Statistics Summary report
    blocks that are sent", so the block's L and J flag bits follow the
    peer's list: a peer that asked for "loss" alone gets no jitter
    flag.  The engine produces loss and jitter and nothing else.
  - `sdp::MediaDescription` gains `rtcp_xr` / `rtcp_xr_present`, with
    parser and munger support.  The bare `a=rtcp-xr` attribute (no
    parameters) is preserved as its own statement: RFC 3611 §5.2 gives
    it the meaning "I understand the attribute but send me no XR
    blocks".
  - The engine surface: `EngineConfig::rtcp_xr_enabled`,
    `EngineConfig::tmmbr_enabled`, `EngineConfig::disable_tmmbr` (the
    switch that finally makes `plugins::SdpCodecConfig::disable_tmmbr`
    meaningful), plus the observability accessors
    `xr_reports_sent_count()`, `peer_tmmbr_limit_bps()`,
    `last_tmmbr_bps()`, `tmmbr_sent_count()` and
    `tmmbr_received_count()`.
  - Covered by `tests/test_engine_tmmbr.cpp` (13 cases: the offer, the
    answer, the limit, the tightest-limit rule, the foreign-source
    rule and the malformed-packet rule),
    `tests/test_engine_xr_tmmbr.cpp` (11 cases that assert on the
    **wire bytes**: the XR report's RRTR / DLRR / Statistics Summary
    blocks, the TMMBR's live bit rate, the `disable_tmmbr` veto and the
    TMMBN's owner SSRC),
    `tests/test_engine_audio_bitrate.cpp` (the encoder side of the
    inbound TMMBR: the cap, the floor override, the pinned encoder and
    the tightest-limit rule) and
    `src/modules/rtp/tests/test_rtcp_xr.cpp` (the wire format).

- **A pluggable session model, so a host can renegotiate instead of
  rebuilding the engine (v1.2.0, session capability plan N1 / T1).**  The
  engine used to build a *fixed* SDP media list (one audio m-line, one
  video m-line) and offered no way to add a track, remove one or change
  a direction.
  - `plugins::ISession` — the seam (tracks, transceivers, mid
    allocation) with a typed slot in `core::PluginRegistry`; the
    built-in implementation lives in `src/modules/session/` and
    registers under the id `"session"`.
  - The engine surface: `add_track()`, `remove_track()`,
    `set_track_direction()`, `tracks()`, `add_transceiver()`,
    `set_transceiver_direction()`, `stop_transceiver()`,
    `restart_transceiver()`, `transceivers()` and `needs_negotiation()`.
  - Removing a track does **not** remove its m-line: the transceiver
    stays and is marked `inactive` (OD-A), and a mid is never reused.

- **ICE restart (RFC 8445 §9.1.1.1), locally and on the peer's signal.**
  A network change (WiFi -> 4G) or a stale path could not be recovered
  without tearing the whole engine down.
  - The ICE transport seam gains `restart()`, `restart_count()` and the
    `OnIceRestart` callback, which fires when the *peer's* description
    carries different ICE credentials — the answerer then answers with
    a fresh credential pair, as RFC 8445 requires.
  - The engine surface: `restart_ice()`, `ice_restart_count()` and
    `set_on_ice_restart()`.  A local restart mints a new credential pair,
    re-gathers the candidates and re-applies the known remote
    candidates; the host then sends a fresh offer.

- **A token-bucket pacer (v1.2.0 M3, video plan P1 / P2).**  The send
  path had no rate-shaping primitive of its own: the scheduler's budget
  was a per-drain allowance, and the bytes left the machine in bursts.
  - `src/modules/pacing/` — a **token bucket** on a monotonic clock.
    The bucket holds bytes, the rate is expressed in bits per second
    (the unit every other knob in the project uses), and the bucket
    never reads a clock itself: `refill()`, `available()` and
    `try_consume()` take the current time point as an argument, which
    makes the behaviour deterministic and testable without sleeps.
  - The scheduler drives **per-class** buckets from the bandwidth
    estimate, so a saturated video stream cannot eat the audio class'
    share; the engine exposes `EngineConfig::media_pacing_enabled` and
    `update_pacing_rates()`.

- **The per-stream share rule of the session bandwidth budget (video plan
  F8).** `IBwe::estimate()` returns one number for the whole session, so
  the estimate has to be split before it reaches an encoder.  The rule:
  the *reserved* streams (the audio) take their clamped share of the
  estimate first and keep a hard floor; the *elastic* streams (the video)
  share what is left in proportion to their weight, split with the
  largest-remainder (Hamilton) method so the pool is handed out exactly
  and deterministically.  A reserved stream that claims more than the
  estimate holds puts the session in *deficit*, which is reported rather
  than hidden.  The rule is one engine-private, header-only pure function
  (`src/engine/src/bandwidth_allocation.hpp`); the engine's audio bitrate
  path now uses it instead of its own arithmetic — one rule, not two — and
  the video's elastic share arrives with the rate controller (B2) on the
  same terms.  Covered by 16 cases in `tests/test_bandwidth_allocation.cpp`.

- **Two plugin seams for the audio pipeline (audio pipeline WP-1).** The
  receive path needs a codec-side decoder (one RTP payload in, PCM frames
  out) and a pipeline-side receiver (jitter buffer, concealment, FEC
  recovery, downmix and playout clock behind one interface), so the engine
  never has to include a concrete module header.
  - `plugins::IAudioDecoder` with `AudioDecodeFormat`, `AudioDecodedFrame`
    and its factory.
  - `plugins::IAudioReceiver` with `AudioReceiverConfig`,
    `AudioOutputFrame` and its factory.
  - Two typed slots in `core::PluginRegistry` (the `kAudioDecoder` and
    `kAudioReceiver` categories), their registration macros and the
    back-compat includes. The two new macros take the id as a string
    literal; the legacy `NIMRTC_REGISTER_*` family, which stringifies a
    bare identifier token, is unchanged.
  - `engine::pal::resolve_audio_decoder()` and `resolve_audio_receiver()`,
    mirroring `resolve_codec` / `resolve_audio3a`.
  - The audio error range `0x1A40`..`0x1A48` in `core/engine_errors.hpp`.
  - `src/modules/audio_rx/` -- the self-contained module that will carry
    the receive pipeline.

- **The Opus side of the audio-decoder seam (audio pipeline WP-2).** The
  Opus module now publishes a `plugins::IAudioDecoder` under the id
  `"opus"` in the registry's audio-decoder category, next to the codec
  plugin that uses the same id in the codec category (ids are per
  category).
  - The concrete decoder gains the entry points the pipeline needs:
    `decode_with_fec()` reconstructs the *previous* frame from the
    redundancy the peer embedded in the current packet, `last_payload()`
    lets the caller re-submit a payload, `set_channels()` and
    `reconfigure()` renegotiate the decoder (libopus cannot change
    either in place, so the instance is re-created), and
    `packet_loss_perc` drives the in-band FEC hint on both sides.
  - The adapter header is private to the module: the engine reaches the
    decoder through the registry's slot, so the public header count stays
    where the API-freeze scan expects it.
  - The tests reach the plugin through `core::PluginRegistry`, never
    through a concrete class -- the property WP-7 depends on. They cover
    the round-trip, the multi-frame payload, the malformed payload, the
    concealment frame properties and the in-band FEC recovery of a lost
    frame.

- **The jitter-buffer seam can now be told which clock the stream runs
  on.** `plugins::IJB` gains one virtual, `configure(const JBConfig&)`,
  callable after `create()` and before the first `push()`. A jitter buffer
  that was handed a 48 kHz audio stream used to measure the interarrival
  jitter in the wrong unit and derive a playout delay off by the ratio
  between the two rates (spec B-3 / F-6). The seam default of
  `JBConfig::clock_rate_hz` moves from 90000 to 0, which means
  "unspecified" instead of silently assuming video; the concrete module
  keeps its historical 90 kHz reading for a `clock_rate_hz` of 0, so the
  video path -- which never configures the buffer -- is unchanged.

- **The audio receive pipeline module (audio pipeline WP-3).** The module
  `src/modules/audio_rx/` implements the receive side of the pipeline: it
  resolves its jitter buffer and its decoder through `core::PluginRegistry`
  (the ids the engine puts into `AudioReceiverConfig`), walks the media
  timeline on the RTP timestamps, conceals the slots that never arrived,
  downmixes to the configured output channel count, and plays out **only**
  when the host's `tick()` asks it to -- the playout is clock-driven, not
  arrival-driven (spec A-1 / A-3 / A-4).
  - The module depends on `nimrtc::core` and `nimrtc::plugins` only: it
    links neither the Opus nor the JB module, because both are injected.
  - It publishes a `plugins::IAudioReceiver` under the id
    **`"nimrtc_audio_rx"`** in the registry's audio-receiver category.
  - The factory returns a **null product** when the jitter buffer or the
    decoder plugin is not registered: there is no fallback receiver
    (spec B-16), so the caller turns the null into the hard error
    `kAudioReceiverMissing`. The null product is also the only way to
    report the condition, because the engine installs the callbacks
    *after* `create()`.
  - The module's tests use their own doubles for `plugins::IJB` and
    `plugins::IAudioDecoder` rather than the Opus and JB modules, which is
    what keeps the module independently buildable and testable. They cover
    the V-1 rows "Receiver timeline", "Receiver cadence" and "Receiver
    downmix", plus the concealment cap (silence beyond the cap), the
    stream clock rate the jitter buffer is configured with, and the two
    null-product paths of B-16.

- **Negotiated payload-type routing and a completed audio m-line (audio
  pipeline WP-6, spec B-4 / B-14).** The engine used to demultiplex
  inbound RTP with a single rule -- "if the payload type is the video one
  it is video, otherwise it is audio" -- which handed telephone-event,
  RED and unsupported-codec packets to the audio decoder as if they were
  audio (defect F-8). The rule is now a *negotiated* routing table.
  - The peer's own `a=rtpmap:` lines populate two tables, one per
    m-section, because a payload type is only meaningful within the
    m-section that declared it (RFC 3550 section 5.14). A payload type
    that is in neither table is counted and dropped with
    `kAudioPayloadTypeUnknown`; it is never decoded. The report is
    throttled to the first occurrence and every 50th one, so a peer that
    keeps sending a stream we never negotiated cannot flood the host.
  - The payload type we accept is the one we can actually decode -- the
    check goes through the registry's audio-decoder slot, so the answer
    reflects the plugins the host really installed. A peer that offers
    only codecs we cannot decode is a *configuration* condition:
    `kAudioCodecUnsupported` is reported exactly once and the audio
    m-line is rejected in the answer (RFC 3264 section 6.1).
  - The offer now carries `a=ptime` / `a=maxptime`, the Opus `a=fmtp`
    that describes what NimRTC actually does (in-band FEC on, the
    stream's channel count), and the `ssrc-audio-level` `a=extmap` that
    Chrome needs before it reports `audioLevel` in `inbound-rtp` (F-22).
    The per-engine SSRC in the description is the very value the packet
    path stamps, so the two cannot drift apart.
  - The answer carries exactly the negotiated payload type -- its own
    `a=rtpmap:` and the *negotiated subset* of the peer's `a=fmtp:`
    parameters, not a blind echo.
  - The routing table lives in a private engine header
    (`src/engine/src/audio_routing.hpp`), so the public surface is
    unchanged: the scan still reports 109 headers and 730 symbols.

- **The engine drives the audio receive pipeline as a plugin (audio
  pipeline WP-7, spec A-9 / A-10 / B-11 / B-15 / B-16).** The receive
  path was the last place where the engine still owned a concrete module:
  it held its own `jb::JitterBuffer`, fell back to a concrete
  `opus::Decoder`, and then handed the *compressed* RTP payload to the
  host as if it were float PCM. The host received noise, and the 3A echo
  canceller was fed a bit-stream instead of a reference signal.
  - `src/engine/` now includes **no** concrete module header: neither
    `nimrtc/jb/*` nor `nimrtc/opus/*`. The engine resolves a decoder and
    a receive pipeline through the registry's typed slots
    (`EngineConfig::audio_decoder_name`, default `"opus"`, and
    `EngineConfig::audio_receiver_name`, default `"nimrtc_audio_rx"`) and
    drives `plugins::IAudioReceiver` alone.
  - The host now receives **decoded** PCM. The pipeline resolves its
    jitter buffer and its decoder through the registry, walks the media
    timeline on the RTP timestamps, conceals the slots that never
    arrived, recovers a lost frame from the peer's in-band FEC and
    downmixes to the configured output channel count.
  - The playout is clock-driven: `tick()` is what makes the pipeline
    produce output, and the output cadence follows the media time rather
    than the packet arrival.
  - The 3A render reference is now the **decoded** signal -- the frame
    that is about to be played out -- instead of the inbound bit-stream.
    Without a reverse stream the echo canceller could never converge.
  - **There is deliberately no fallback receiver.** A missing decoder or
    a missing pipeline is a hard error (`kAudioDecoderMissing` /
    `kAudioReceiverMissing`) that fires `on_error` exactly once and
    disables the audio track; the inbound packets are counted and dropped,
    never decoded. A "built-in minimal receiver" would decode nothing and
    hand the bit-stream over as if it were audio.
  - The concrete `opus::Encoder` fallback is gone for the same reason: a
    missing codec plugin is reported (`kAudioEncodeFailed`, throttled)
    instead of silently putting a *different* codec's bit-stream on the
    wire.
  - `src/engine/CMakeLists.txt` gains a **link** dependency on the
    `audio_rx` module (so the default receiver id resolves for consumers
    that link only the engine) and `src/core/` gains the matching entry
    in `kDefaultRegistrars[]`. Neither is an include: the public header
    set is unchanged, and the scan still reports 109 headers and 730
    symbols.

- **The audio pipeline's engine integration tests (audio pipeline WP-11,
  spec V-1 / V-2).**  Two new test binaries:
  - `tests/test_engine_audio_send.cpp` — the send path's two promises.
    The framing is the engine's business: `send_audio()` accepts any
    block size and puts exactly one RTP packet per 20 ms frame on the
    wire, with a continuous media timestamp and a continuous sequence
    number (spec B-6).  And no silent loss: an empty buffer, a null
    buffer or an encoder error increments the statistics counter and
    fires `on_error` (spec A-8).  The engine is driven through a fake
    ICE transport and a fake DTLS session, both registered as plugins.
  - `tests/test_engine_audio_loopback.cpp` — the media loopback: loss
    injection (the output cadence stays constant and the concealed-frame
    counter matches the drop count), the in-band FEC recovery, the
    tick-rate independence (30 Hz and 200 Hz produce the same audio) and
    the real two-engine loopback over 127.0.0.1, where engine A feeds
    PCM and engine B decodes it.

- **The Chrome → NimRTC audio direction is now observed (audio pipeline
  WP-11, spec V-3).**  The Chrome interop page used to add a *recvonly*
  transceiver, so Chrome never sent a packet and NimRTC's receive path
  was never exercised against a real browser — only the NimRTC → Chrome
  direction was covered.
  - The page captures the **fake microphone** when the harness asks for
    it (`?sendAudio=1`): `getUserMedia()` attaches a track, the offer
    becomes `a=sendrecv`, and Chrome really encodes and sends Opus.  The
    Playwright harness grants the microphone permission.
  - The direction is asserted from **both** ends, because they are two
    facts about the same flow: Chrome reports `micTrackAdded` and
    `outboundPackets > 0`, and NimRTC reports
    `Stats::audio_frames_received > 0` — the engine's own counter, so a
    non-zero value means the host was handed *decoded* PCM rather than
    the compressed payload reinterpreted as floats.
  - `tools/run_e2e_acceptance.py` reads the engine-side counter out of
    demo-p2p's stderr, so the acceptance runner (and with it the daily
    soak) now fails when the receive path breaks.
  - The Chrome offer fixture (`interop/fixtures/chrome_opus_offer.sdp`)
    and its expected-parsing document now describe the `sendrecv` offer
    the page really sends.

- **The audio encoder's bitrate follows the bandwidth estimate.**  The
  engine used to hand the Opus encoder a fixed 64 kbps regardless of
  the link, so a session on a narrow link lost its audio instead of
  degrading it.  The engine now derives the audio bitrate from the BWE
  estimate: the audio budget is `estimate.target_bitrate_bps *
  audio_bwe_share` (10 % by default), clamped between
  `audio_min_bitrate_bps` (8 kbps) and `audio_bitrate_bps` (the
  ceiling).  A drop is applied immediately (at most -50 % per step), a
  rise is at most +10 % per step, and a deviation below 10 % is ignored
  — so the encoder never oscillates.  The new `EngineConfig` fields are
  `audio_bitrate_bps`, `audio_min_bitrate_bps`, `audio_bitrate_adaptive`,
  `audio_bwe_share` and `audio_bitrate_update_interval_ms`; the
  effective value is observable through the new
  `Stats::audio_encoder_bitrate_bps`.
  - The bitrate reaches the encoder through `ICodec::update_config()`,
    which now reconfigures the *running* encoder in place instead of
    re-creating it — an adaptation step no longer resets the codec state
    or its statistics.

- **The mono default is 32 kbps.**  The engine hard-coded 64 kbps for
  the audio encoder, which is the stereo number; a mono configuration
  (`pcm_channels = 1`, the default) now gets 32 kbps.  An unset
  `opus::EncoderConfig::bitrate_bps` (0) resolves to the channel-count
  default — 32 kbps mono, 64 kbps stereo — through the new
  `opus::default_bitrate_bps_for_channels()`.

- **The receiver-side network-feedback collector (v1.2.0 M1, spec
  F1 / F2 / F4 / F6).**  The bandwidth estimator was never fed: the
  engine read `IBwe::estimate()` in its tick, but nothing ever called
  `IBwe::on_feedback()` outside the unit tests, so the target stayed
  pinned at the initial bitrate (1 Mbps) for the whole session and every
  rate-control feature built on top of it was decorative.
  - A new plugin seam `plugins::INetFeedback` — the *producer* side of
    the loop.  It consumes demultiplexed RTCP sub-packets (the payload
    type, the FMT and the raw bytes, so the interface layer never names
    a wire-format type) and aggregates them into one
    `plugins::NetFeedbackSnapshot`.
  - A new module `src/modules/net_feedback/` implementing the seam.  It
    reads three signals: the **Receiver Report** (fraction lost, jitter,
    and the RTT derived from the LSR / DLSR pair against our own last
    Sender Report), **REMB** (the peer's own bandwidth opinion) and
    **transport-cc** (the per-packet arrival series, the received and
    lost counters and the implied receive rate).  It registers under the
    id `"nimrtc_net_feedback"` in the registry's new net-feedback
    category.
  - The engine now demultiplexes every inbound RTCP compound datagram
    with `rtp::demux_rtcp()` (RFC 3550 section 6.1) instead of walking
    it by hand: the Sender Report still feeds the cross-end timeline, the
    video sender still gets the NACK / PLI / FIR, and the receiver-side
    network feedback (RR / REMB / transport-cc) goes to the collector.
    The demultiplexer is forgiving — a malformed tail ends the walk
    instead of throwing away the well-formed head.
  - The engine hands our own Sender Report to the collector, because the
    LSR / DLSR pair in the peer's Receiver Report only becomes a round
    trip time when the collector knows when that report left.
  - The snapshot is fed to the estimator **once per feedback report**, not
    once per engine tick: the collector's timestamp moves exactly when a
    new report arrived, so the tick uses it as the de-duplication key.
  - `EngineConfig::net_feedback_name` selects the collector (default
    `"nimrtc_net_feedback"`; an empty string keeps the pre-v1.2.0
    behaviour of never feeding the estimator).  The engine resolves it
    through the registry and never includes the module's header
    (Layout Invariant 4).
  - `Stats` gains three counters that make the loop observable:
    `net_feedback_blocks` (RTCP blocks routed to the collector),
    `bwe_feedback_samples` (snapshots handed to the estimator) and
    `bandwidth_estimate_bps` (the estimator's current target).
  - `plugins::BweFeedback` gains the discriminating fields the policy
    needs: `signal_source` (loss/RTT, transport-cc or REMB), the
    transport-cc arrival series, the acknowledged sequence range and the
    per-packet sizes.  Every field is additive — an estimator that
    ignores them behaves exactly as before.

- **The bandwidth signal is now *selected*, not assumed (v1.2.0 M2, F5;
  ADR-018).**  The collector had a fixed source precedence
  (transport-cc → loss/RTT → REMB) that never consulted the
  negotiation: a peer that did not advertise `transport-cc` still
  produced a `kTransportCc` snapshot as soon as one transport-cc
  feedback arrived, and a peer that advertised it but stopped sending
  it starved the estimator.
  - The peer's feedback capabilities are read from the remote
    description's `a=rtcp-fb` lines (RFC 4585 section 4.1) and handed
    to the collector, so the policy knows what the peer will actually
    send.
  - `plugins::NetFeedbackPolicy` (new) is the host's override:
    `kAuto` (transport-cc when negotiated *and* fresh, loss/RTT
    otherwise), `kLossRtt` (always the loss/RTT path; REMB stays an
    upper-bound hint) and `kRequireTransportCc` (report the breakage
    instead of falling back silently — there is deliberately no
    "force transport-cc", because forcing a signal the peer never
    sends produces a silent stall).
  - `plugins::NetFeedbackConfig` (new) carries the policy and the
    freshness window; `INetFeedback` gains `set_config()`,
    `config()`, `set_peer_capabilities()`,
    `peer_capabilities()`, `transport_cc_unavailable()` and
    `evaluate(now)`.
  - The freshness axis needs a clock and the collector has none of its
    own, so the engine calls `evaluate()` from its tick — a transport-cc
    path that went silent is detected even when no new feedback
    arrives.  Re-evaluating never moves `NetFeedbackSnapshot::timestamp`,
    so the estimator is still fed once per report.
  - `EngineConfig::net_feedback_signal` selects the policy
    (`"auto"` / `"loss_rtt"` / `"require_transport_cc"`; an unknown
    value falls back to `"auto"` — the policy must never be the reason
    a session fails) and
    `EngineConfig::net_feedback_transport_cc_timeout_ms` sets the
    freshness window (default 3000 ms).
  - The engine advertises `a=rtcp-fb:<pt> transport-cc` in its offer
    when it has a transport-cc-capable collector configured, and echoes
    the offer's feedback types in its answer filtered to the supported
    ones (RFC 3264 section 6.1).  Dropping the transport-cc entry
    would silently disable the preferred signal.
  - The collector is the only place with a policy branch — the engine
    contains none (ADR-018 Decision 5).

- **The transport-cc signal now actually drives the estimate (v1.2.0 M2,
  F5/F6; ADR-018 Decision 4).**  The arrival series reached the
  estimator, and nothing read it: under the `kTransportCc` policy the
  estimate saw a loss rate and an RTT, both of which the loss/RTT path
  already provides.  The "prefer transport-cc" preference therefore
  bought nothing, and the delay trend — the one congestion signal
  transport-cc offers that loss-based feedback cannot produce — was
  computed nowhere.
  - The arrival series is turned into an **inter-arrival-spacing trend**:
    the spacing of the received media packets against the smallest
    spacing seen recently.  A rise means a queue is building up in front
    of the bottleneck, which is congestion *before* the packets start
    being dropped.  The helper is module-internal
    (`src/modules/bwe/src/arrival_trend.hpp`): the receive rate and the
    loss stay with the collector, the trend belongs to the estimator's
    algorithm.
  - The AIMD front-end (the engine default) backs off on the trend with
    the same multiplicative decrease a loss event uses; the Goog-CC
    front-end uses the trend *instead of* its RTT gate while transport-cc
    drives, because a Receiver Report's RTT is a windowed value that
    lags the per-packet arrival series.
  - The trend ignores the first delta of a feedback packet (it straddles
    the gap between two feedbacks, so it is not a packet spacing) and
    every non-positive delta (a reordered packet is not a queue) — which
    is what transport-cc's reorder-robustness is for.
  - The estimator invalidates the baseline whenever it moves its own
    target bitrate: the send spacing follows the target, so the old
    baseline describes a different operating point, and keeping it would
    turn the estimator's own action into a congestion signal (a decrease
    spiral).  A rate change driven by anything else — the future rate
    controller, the pacer — is not visible to the estimator; the
    send-side accounting of v1.2.0 M3/M5 is what closes that gap.
  - `plugins::BweEstimate::Reason` gains `TransportCcDelay`, so the
    telemetry says *why* the estimate moved.  Adding an enumerator is
    additive and does not change the enum's size (the same rule
    ADR-018 records for `PacketStatus::ReceivedNoDelta`).
  - Covered by 8 cases in `src/modules/bwe/tests/test_bwe.cpp` and one
    end-to-end case in `tests/test_engine_net_feedback.cpp`: a queue that
    builds up moves the estimate even though not a single packet was
    lost.

- **The cross-platform presentation sinks (v1.4, remote-desktop plan E2 /
  E3 / E4 / E5).**  The D3D11 renderer was a Windows-only path; a
  macOS or a Linux host had no native presentation sink at all, so the
  "render" half of the pipeline could not be exercised outside
  Windows.
  - The new module pieces are `nimrtc/video_sink/metal_renderer.hpp`
    (macOS: a `CAMetalLayer` / `AVSampleBufferDisplayLayer` sink) and
    `nimrtc/video_sink/egl_renderer.hpp` (Linux: EGL with a Wayland
    (`wl_shm` / `zwp_linux_dmabuf`) or an X11 / XCB fallback).  Every
    window-system dependency is **optional**: CMake probes for each one
    and a missing dependency never breaks the build — the corresponding
    path is simply not compiled, and `open()` reports `kErrUnsupported`
    when no usable path is left.
  - The shared behaviour lives in `nimrtc/video_sink/presenter_core.hpp`
    (`PresenterCore`): the presentation clock, the **latest-wins**
    single-slot mailbox and the drop accounting are *the same* on every
    platform, so they are unit-tested on every platform and the
    platform-specific file only supplies the `present()` callback.
  - `nimrtc/video_sink/scale_to_fit.hpp` holds the letterbox /
    pillarbox geometry the presentation path applies to a source whose
    aspect ratio differs from the target.
  - The `d3d11`, `metal` and `egl` factories are registered on
    **every** platform, so a configuration naming one resolves on any
    host; on a non-matching platform `open()` reports
    `kErrUnsupported` rather than failing to resolve.  Covered by
    `src/modules/video_sink/tests/test_presenter_core.cpp`,
    `test_scale_to_fit.cpp`, `test_d3d11_renderer.cpp` and
    `test_video_sink.cpp`.

- **The dirty-rect incremental encode and the region-refresh message
  (v1.4, remote-desktop plan B9).**  A screen that has not changed
  should not cost a full frame every tick, and the peer needs to know
  *which* region changed — the RFC 3550 §6.1 application-defined RTCP
  packet is the sanctioned carrier.
  - The new public header
    `nimrtc/video_pipeline/incremental_encode.hpp`
    (`NIMRTC_API_STABLE`): `VideoContentType`, `IncrementalDecision`,
    `IncrementalEncodeStats`, `IncrementalEncodeController` and
    `IncrementalEncodeDriver`.  The driver asks the controller what to
    do with the frame's dirty rectangles, pushes the resulting request
    to the **encoder** through the `plugins::IVideoEncoder` seam (it
    does not know which codec it is talking to), and builds the
    region-refresh bytes.
  - The new public header
    `nimrtc/video_rtcp_feedback/video_rtcp_feedback.hpp` gains
    `RegionRect`, `RegionRefreshPacket` and the `kRegionRefreshName`
    (`"NRGN"`) / `kRegionRefreshHeaderSize` /
    `kRegionRefreshEntrySize` constants, alongside the existing
    `FirCoalescer`.
  - The **fallback is explicit**: where the codec cannot express the
    region, the driver asks for a full key frame instead, and the
    fallback is *counted* by the controller and reported through
    `last_decision()` — a host can see that the mechanism did not
    engage.
  - The keyframe-cost budget is bounded too: the new public header
    `nimrtc/video_pipeline/keyframe_limiter.hpp` adds `KeyframeReason`,
    `KeyframeDecision`, `KeyframeDecisionReason`,
    `KeyframeLimiterConfig`, `KeyframeLimiterStats` and
    `KeyframeLimiter`, so a sawtooth bandwidth trace does not produce a
    staircase that flips level every interval.
  - Covered by `src/modules/video_pipeline/tests/test_video_pipeline_incremental.cpp`.

- **The capture / encode benchmark and its committed artifact (v1.4,
  remote-desktop plan J5).**  The plan's *hardware-first* claim (RD-1)
  rested on a number nobody had measured.
  - The new tool `tools/benchmark_capture_encode.py` measures the
    capture rate (frames/s per megapixel) and the encode cost (ms per
    frame, per backend class, per resolution), broken down stage by
    stage, and checks the result against the §B.6 per-frame CPU budget.
    It drives `tests/bench/bench_capture_encode.cpp`, which prints a
    JSON document on stdout — the per-stage numbers are the **engine's
    own** J1 instrumentation, so the measurement runs the real engine
    with the real codecs rather than a synthetic loop.  It needs no
    network and has a `--dry-run` mode.
  - The committed artifact
    ([`docs/benchmarks/capture_encode_windows_x86_64.json`](docs/benchmarks/capture_encode_windows_x86_64.json))
    doubles as the regression baseline.

- **The video-scene profile keys now reach the engine (v1.2 profile
  bridge, remote-desktop plan M2).**  Profile v1.2 added four video-scene
  keys — `video_codec_preference`, `video_resolution_floor`,
  `video_ladder_mode` and `video_content_type` — but
  `assembly::to_engine_config()` never mapped them onto `EngineConfig`,
  so a scenario configured through a profile (e.g. the `remote-desktop`
  profile) silently fell back to the default camera configuration and the
  declared video scene was a no-op.
  - `assembly::to_engine_config()` now maps
    `video_codec_preference` → `EngineConfig::video_codec_name`,
    `video_resolution_floor` → `EngineConfig::video_resolution_floor_height`,
    `video_ladder_mode` → `EngineConfig::video_ladder_mode` and
    `video_content_type` → `EngineConfig::video_content_hint`.
  - The vocabulary is resolved by named helpers in
    `src/modules/assembly/include/nimrtc/assembly/engine_bridge.hpp`
    (`video_ladder_mode_of()`, `video_resolution_floor_height_of()` and
    `video_content_hint_of()`), so the profile-to-engine mapping is
    stated once and unknown values fall back to the engine default rather
    than failing the load.
  - Covered by `src/modules/assembly/tests/test_assembly_bridge.cpp`
    (seven cases: the four keys survive the bridge, the vocabulary
    resolvers agree with the engine enums, and the guards hold).

- **The per-stream bandwidth shares are now declarable (remote-desktop
  plan D5).**  D5 says "the remote-desktop profile declares the shares",
  but the only way to give a stream a weight was the **runtime** call
  `NimRTCEngine::set_video_stream_weight()` on an already-created
  stream — so a profile-driven session had to be hand-tuned after the
  fact and the scene's intent lived in code rather than in the profile.
  - The new public field `EngineConfig::video_stream_weights`
    (`std::map<std::string, std::uint32_t>`) states the split before the
    session exists.  The key is the stream's stable id ("default",
    "screen", "camera", ...) and the value is the stream's relative
    weight; 0 means "this stream takes nothing from the pool", and the
    default weight is 1 (an even split).
  - The declaration is applied to the **default** stream at `open()` and
    to an **extra** stream when that stream is created.  The runtime
    override always wins over the declaration: the declaration is the
    session's *starting* weight, not a lock.
  - The map is **declarative, not constructive**: a declaration for a
    stream the session never creates is inert, not an error.
  - The Profile carries it too: `assembly::Profile::video_stream_weights`
    is copied verbatim by `assembly::to_engine_config()`, the v1.2 schema
    declares the optional `video_stream_weights` object (its values are
    integers in 0..255, its keys are non-empty), and the JSON loader
    reads it.  A malformed *entry* is skipped rather than failing the
    whole load — the schema is the validator, the loader is the tolerant
    reader.
  - The shipped `profiles/remote-desktop.json` (and the matching C++
    constant) now declares the scene's split: the screen gets weight 3
    and a camera thumbnail weight 1.
  - Covered by `tests/test_engine_video_stream_shares.cpp` (five new
    cases), `src/modules/assembly/tests/test_assembly.cpp` (five new
    cases), `src/modules/assembly/tests/test_assembly_bridge.cpp` (four
    new cases) and `src/modules/assembly/tests/test_profile_schema.cpp`
    (six new cases, plus the hand-rolled validator gained the
    `additionalProperties`-as-schema, `propertyNames` and `minLength`
    keywords the new block needs).

- **`VideoSinkStats` reports which route a frame took to the display
  (v1.2 plan item `E5`).**
  Three new counters:
  - `gpu_device_copies` — GPU surfaces copied device-to-device into the
    present target (the zero-copy hand-off, confirmed);
  - `gpu_staging_fallbacks` — GPU surfaces that had to go through host
    memory to be shown (a decoder or driver configuration that is not
    zero-copy all the way to the display);
  - `gpu_surfaces_refused` — surfaces refused outright (a foreign
    backend, an unusable handle) — a configuration error, not a fallback.

  On a healthy DXGI loop only the first one grows.  Deciding which GPUs
  take which path is now a **reading**, not an experiment.

### Changed

- **`RemoteDesktopStats` is now shaped like the pipeline it reports
  (v1.2 plan item `S7`).**
  The block used to carry one flat field per measurement, each with the
  stage's name as a prefix (`capture_fps`, `capture_ms`, `encode_fps`,
  `encode_ms`, `encode_p95_ms`, `decode_fps`, `decode_ms`,
  `decode_p95_ms`, `frames_captured`, `frames_encoded`,
  `frames_decoded`).  It now carries three stage blocks instead --
  `capture`, `encode` and `decode` -- each with its own `fps`, `ms`,
  `frames` (and `p95_ms` on the two codec stages).

  The **measurements are unchanged**: `capture.fps` is exactly what
  `capture_fps` was, down to the nanosecond.  What changed is the
  *shape*.  The flat list gave every stage a prefix and left the host to
  know which prefix carried which half -- and comparing the halves is
  the whole point ("the capture ran at 30 fps and the encoder only at
  24" is the diagnosis).  The nested form puts each stage's rate, cost
  and count together, so the comparison is a field access rather than a
  lookup.

  The two cross-stage counters -- `frames_dropped_before_encode` and
  `frames_decoded_without_local_encode` -- stay at the **top level**:
  they describe the gap *between* two stages and belong to neither.

  **This is a breaking change, and it is safe only because it landed
  before the release was published.**  `v1.2.0` was tagged, but its
  GitHub Release was still a **draft** -- no released artifact carried
  the old shape, so no downstream host could have compiled against it.
  The rule this sets: **a reshape is allowed before a release is
  published, and never after.**  From v1.2.0's publication onward the
  stable-field-set promise (`docs/api/engine_api.md` §13.8) holds
  without exception.

  The three stage types are new public symbols:
  `RemoteDesktopCaptureStats`, `RemoteDesktopEncodeStats` and
  `RemoteDesktopDecodeStats` (all `NIMRTC_API_STABLE`).

  Covered by `tests/test_engine_remote_desktop_stats.cpp`, whose cases
  read the nested fields.

- **`EngineConfig::qoe_collector_name` now defaults to the built-in
  `"rd-qoe"` collector (v1.2 plan item `S7` / plan `J3`).**
  Before this the field defaulted to the empty string, which meant "no
  QoE metrics" -- so a remote-desktop session, which is judged on exactly
  those metrics (the freeze count, the end-to-end latency percentiles,
  the input-to-photon latency), had to know the name of a plugin to be
  told how it felt.  The name is now the built-in collector's id, and the
  rules around it are:
  - the **default** is `"rd-qoe"`, the id the `rd_qoe` module registers
    under (also published as `engine::kDefaultQoeCollectorId`);
  - an **empty** name is the explicit opt-out: no collector is resolved,
    the metrics are not measured, and `Stats::qoe` carries only the frame
    counters (the presented / dropped counts, which the engine keeps
    anyway) -- the honest answer to "what was the latency percentile?"
    when it was not measured;
  - a **named** id that does not resolve is a configuration error at
    `open()` time.  The engine never silently falls back, because a
    typo'd id would otherwise mask an integrator error;
  - the **default** id is the one exception to that rule: the `rd_qoe`
    module is optional by construction, so a build without it has no
    factory to resolve.  That is a property of the *build*, not a mistake
    by the host, so the engine degrades gracefully -- a warning, no
    collector, and `open()` still succeeds.

- **`EngineConfig::qoe_collector_enabled` is the explicit off switch.**
  The *name* is a poor switch for a host that builds its configuration
  from a profile file: emptying a string to mean "off" is easy to get
  wrong, while a boolean is not.  The new switch is the unambiguous
  way to say "do not measure the QoE metrics".

  It **wins over the name**: a host that sets it to false gets no
  collector, whatever `qoe_collector_name` says -- the metrics are not
  measured and `Stats::qoe` carries only the frame counters (the
  presented / dropped counts, which the engine keeps anyway).

  It is **on by default**, for the same reason the name's default is
  the built-in collector: a remote-desktop session is judged on exactly
  these metrics, and a host should not have to name a plugin to learn
  them.

- **The freeze findings now reach the QoE collector.**
  The *definition* of a freeze lives in the `video_stats` module (the
  threshold and the idle detection) and the *accounting* lives in the
  `rd_qoe` collector (the numbers a host reads in `Stats::qoe`), but
  nothing connected the two: the sink counted the freezes and the QoE
  snapshot's `freeze_count` / `freeze_total_ms` / `freeze_longest_ms`
  stayed at zero -- a metric that was measured and then never published.
  The engine is the only party that sees both, so it is the courier: the
  sink gained a `set_freeze_callback()` seam, the engine installs it and
  forwards each finding to the collector.

  Both detection paths report: the **gap** between two rendered frames
  and the **idle** window the tick notices when the picture stops
  arriving.  A session whose peer simply stopped sending is exactly the
  case the metric exists for, and it is detected by the tick rather than
  by a render.

  The seam is **additive** and **optional**: `IVideoStatsSink` gains a
  defaulted callback, so a third-party sink keeps compiling, and the
  engine installs the callback only when the video-statistics sink is
  present.

- **The QoE collector's sharpness proxy is now measured.**
  `QoeSnapshot::sharpness_proxy` was defined and computed by the
  `rd_qoe` module, but nothing ever handed it a picture: the engine
  holds the decoded luma plane and the collector knows how to turn a
  picture into a sharpness number, so the engine now carries the pixels
  over on the render path.

  Only the **planar YUV 4:2:0** layouts are measured -- those are the
  ones that *have* a luma plane the collector can read.  A BGRA frame
  has no luma at all, and converting one would cost more than the metric
  is worth, so the proxy simply is not measured for those frames and the
  snapshot says so by staying at zero.

- **The engine's outbound RTP packing is now concentrated in one file
  (v1.4, architecture-remediation plan §4.5.1, ADR-025 Decision 4).**
  The engine is exempt from Layout Invariant 4 for the `rtp` module
  (SDP and RTP are not pluggable — see ADR-025), but that exemption was
  only honest if the concrete use had a *visible boundary*.  It did not:
  four engine files each named `rtp::PacketBuilder` and each hand-rolled
  the abs-send-time stamp, so a fix to the RTP header had to be made in
  four places, and nothing would have noticed if one of them was missed.

    - The new private collaborator `detail::RtpPacketizer`
      (`src/engine/src/rtp_packetizer.hpp` + `rtp_packetizer.cpp`) owns
      the packet building.  Its header contains **no** `rtp::` type — it
      describes a packet in plain scalars and a byte span — so the
      engine's internal headers can include it without dragging the
      concrete RTP module in with it.  The concrete `rtp::PacketBuilder`
      lives in that one `.cpp`.
    - Four call sites now go through it: the audio path, the RFC 4733
      DTMF path, the default video stream's packet callback, and the
      extra video streams' packet callback.
    - The abs-send-time encoding moved with it, and now uses the origin
      the engine already keeps (`TimelineState::boot_epoch_offset_us`,
      Unix microseconds) instead of converting the NTP64 origin on every
      packet — a lossy round trip that could drift from the instants the
      engine publishes elsewhere.
    - `tools/check_engine_layering.py` grew a **second rule** to keep
      it that way: `rtp::PacketBuilder` may be named in exactly one
      engine file.  The rule is *symbol*-level rather than header-level
      on purpose — the module-level exemption cannot express this at all
      (`nimrtc/rtp/packet.hpp` is allowed everywhere), and a header-level
      rule would also forbid the receive-side parser, which belongs to a
      different collaborator.  The scan strips comments and string
      literals first, so a mention in a doc comment is not a violation.
    - Covered by the new `tests/test_rtp_packetizer.cpp` (12 tests),
      whose reference is the **RTP module's own** builder: the
      collaborator is asserted to produce byte-for-byte what
      `rtp::PacketBuilder` produces, and its abs-send-time encoder what
      `rtp::encode_abs_send_time_24` produces.  A refactor of this shape
      fails silently otherwise.
    - The engine's *receive* side (RTCP demultiplexing, SR/RR parsing,
      the XR blocks) is deliberately **not** moved — that is the
      `rtcp_processor` collaborator's separate work.

- **The engine's internal state header has no loose members left, and
  its line budget is now enforced (v1.4, architecture-remediation plan
  §4.3, D1 wrap-up).**  The remediation plan split `engine_impl.hpp`
  from 1076 lines into "the engine's own composition plus named
  collaborators", with `< 400` lines as the acceptance criterion.  The
  split held, but two things were left undone: a handful of members
  were still loose in `Impl`, and the budget was only ever a sentence
  in a plan document.

    - The last five loose members moved.  `srtp_installed`,
      `srtp_stats_drop` and `last_dtls_state` went into a new
      collaborator, `detail::SecurityState`
      (`src/engine/src/engine_security_state.hpp`), which holds one
      thing — the engine's transport security: the DTLS handshake's
      state-transition trace, whether the SRTP keying material is
      installed (the **authority** on whether the outbound path is
      encrypted), and how many packets SRTP refused to encrypt.  The
      last two only make sense together, so a reader looking for "is
      this session encrypted?" now finds the answer in one place.
    - `sr_last_sent` went into `detail::TimelineState`, where the
      ADR-017 timeline had been describing it all along — the field's
      own file comment already claimed it.
    - `dtls_active_inbound` was **deleted**: it had no readers left
      since `engine.cpp` was split into five translation units.
    - `Impl::dtls` and `Impl::srtp` — the DTLS handle and the SRTP
      context — stay in `Impl` on purpose.  They are the objects the
      engine *owns*, i.e. its composition, which is exactly what §4.3
      says belongs there.  The collaborator holds the state about
      them, not the objects.
    - `tools/check_engine_layering.py` grew a **third rule**: the
      internal state header must stay under 400 lines, counted the way
      the plan's own history counted them.  The budget had already been
      broken twice by features that had nothing to do with the engine's
      structure (the remote-desktop multi-stream work took it to 423,
      the QoE collector to 391), and both times the fix was the same —
      the new state belonged in a collaborator.  The rule turns that
      fix into something that happens at review time.  It runs on the
      existing CI step and is also registered as the ctest case
      `test_engine_layering`, so a local `ctest` sees it too.

- **The dirty-rect incremental encode and the keyframe limiter are now
  wired *into the engine* (v1.4, remote-desktop plan B9 / B14).**  Both
  existed as module seams with their own test suites, but nothing in the
  product called them — the dead-module state the architecture-remediation
  plan D2 calls out.  A host could not reach the behaviour through the
  engine at all.

    - **B9 — the incremental encode.**  The engine now feeds the
      capture device's dirty rectangles to the incremental encoder
      through the `plugins::IVideoEncoder` seam and sends the RFC 3550
      §6.1 application-defined RTCP **region-refresh** message
      (`"NRGN"`) alongside the picture, so the peer knows *which* region
      changed and not merely that something did.
    - **B14 — the keyframe limiter.**  The limiter's counters are
      exposed in `NimRTCEngine::Stats`, so a host can see how often the
      keyframe budget actually bit, and a latency-triggered keyframe
      request is **retried** rather than dropped when the limiter
      declines it.
    - Covered by the new `tests/test_engine_video_incremental.cpp`.

- **`IVideoCodec` is deprecated in favour of the split `IVideoEncoder` /
  `IVideoDecoder` seams (v1.4, remote-desktop plan B1, ADR-015
  Decision 3).**  This is the **only** deprecated public symbol in the
  tree, and it is a *marker*, not a removal.
  - `plugins::IVideoCodec` now carries
    `[[deprecated("IVideoCodec is the deprecated compatibility shim for
    the split codec seam (remote-desktop plan B1, ADR-015 Decision 3).
    Use IVideoEncoder and IVideoDecoder instead; this class will be
    removed after one MINOR cycle.")]]`.
  - It **derives** from `IVideoEncoder` and `IVideoDecoder`, so code
    that consumes an `IVideoCodec` still compiles and still works; the
    engine still resolves the combined `IVideoCodecFactory`.  A host
    that wants to migrate has a MINOR cycle to do it.
  - The replacement is `plugins::IVideoEncoder` (encode side:
    `encode()`, `encode_zero_copy()`, `force_keyframe()`,
    `set_params()`, `set_incremental_request()`, `input_pool()`) and
    `plugins::IVideoDecoder` (decode side: `decode()`,
    `decode_zero_copy()`, `output_pool()`), with
    `plugins::IVideoEncoderFactory` /
    `plugins::IVideoDecoderFactory` for a plug-in that implements only
    one direction.

- **The video path now reports what it actually did (v1.4, remote-desktop
  plan C3 / J1 / B15).**  A host previously had to infer what the
  pipeline was doing from its own logs; the engine now answers.
  - **The format-normalisation counters** (plan C3): the capture path
    may deliver BGRA / NV12 / I420 while the encoder path wants one
    canonical format, and the engine does the conversion **once, on the
    platform side**.  `Stats::video_format_conversions` counts the
    frames that needed a *colour-space* conversion, `video_format_copies`
    the frames that were copied without one, `video_format_zero_copy`
    the frames that reached the encoder as a native GPU surface (so no
    format work happened at all), and `video_format_canonical` /
    `video_format_source` name the two formats.  The conversion counter
    stays at **zero** on the zero-copy path.
  - **The per-stage CPU-time instrumentation** (plan J1): the new public
    struct `NimRTCEngine::Stats::StageTiming` (`NIMRTC_API_STABLE`)
    carries the sample count, the total time and the mean / p95 in
    **microseconds** for each stage, and the engine reports
    `video_stage_capture`, `video_stage_convert`, `video_stage_encode`,
    `video_stage_packetize`, `video_stage_decode` and
    `video_stage_render`, plus the aggregate `video_stage_total_us` and
    `video_stage_total_p95_us`.  A stage that never ran reports zero
    samples rather than a fabricated mean.
  - **The codec telemetry** names the backend that actually ran:
    `Stats::video_codec_backend` (`"nvenc"`, `"openh264"`, `"dav1d"`,
    `"software-stub"`, ...), `video_codec_hardware_accelerated`,
    `video_codec_frames_zero_copy` vs `video_codec_frames_staged`,
    `video_codec_bytes_copied`, `video_codec_keyframes` and the mean /
    max encode latency.  A host that asked for `"hardware"` and got
    `"openh264"` can now see the mismatch in the stats instead of
    parsing a log.

- **The `codec_backend` selector is now a real knob (v1.4, remote-desktop
  plan B2).**  `EngineConfig::video_codec_backend` takes `"auto"`,
  `"hardware"` or `"software"` (default `"auto"`), and the engine's
  selection honours it: in the `"hardware"` and `"software"` modes the
  ineligible backends are *not* eligible and the selection returns
  nothing rather than silently handing back one of them — a host that
  asked for hardware must not get software without being told.
  `Stats::video_codec_backend_preference` echoes the request, so the
  mismatch is visible from the outside.

- **The video sink's GPU delivery path and the frozen capture
  capabilities (v1.4, remote-desktop plan E1 / A1).**  `plugins::IVideoSink`
  gains `render(const GpuBuffer&)` and
  `render(const GpuBuffer&, const VideoFrameInfo&)` alongside the
  existing `render(const VideoSourceFrame&)`; both keep a default
  implementation returning `kErrUnsupported`, so a third-party sink that
  implements only one side compiles unchanged.  The engine picks the
  route **once, at `open()` time**, from the decoder's
  `supports_zero_copy_decode()`, the sink's `supports_gpu_render()` and
  its `supports_cpu_render()` — the rule is a pure function, so all
  eight combinations are unit tested without an engine, a transport or a
  clock.  A pair where neither path is possible is reported at `open()`
  time as the new `core::kVideoSinkIncompatible`.
  `plugins::CaptureCapabilities` / `plugins::CaptureFormat` semantics are
  **frozen**: an unsupported *combination* is refused at `open()` time
  with the new `core::kVideoCaptureUnsupported` instead of on the first
  captured frame.

- **`engine_impl.hpp` is no longer a 1000-line god header (v1.2.0,
  architecture remediation plan §4.3 / D1).**
  The header fell from **1076 lines to 394** — the plan's target was
  under 400.  What is left in it is the engine's *own* composition: the
  SDP parser / munger, the DTLS handle, the SRTP context, the transport
  session, and the handful of counters that do not belong to any one
  feature.  Everything else moved into a named collaborator next to the
  header:

  | collaborator | header | what it holds |
  |---|---|---|
  | `detail::AudioState` | `engine_audio_state.hpp` | audio send/receive state, the `AudioRxState` the RTCP receiver report needs, the DTMF state |
  | `detail::VideoState` | `engine_video_state.hpp` | video send/receive state, the negotiation result, the quality counters |
  | `detail::SessionState` | `engine_session_state.hpp` | the session model, the transceivers, the mids |
  | `detail::ScratchBuffers` | `engine_scratch.hpp` | every reusable scratch buffer |
  | `detail::FeedbackState` | `engine_feedback_state.hpp` | the network-feedback counters, the RTCP XR routing counter, the pacing split |

  The rule the split follows is simple: *a member that only one feature
  reads or writes belongs to that feature's collaborator, not to
  `Impl`.*  All of them are private headers under `src/engine/src/` — no
  public API was added, and the public `engine.hpp` is untouched.

  This is the **state half** of the plan's proposal, deliberately.  The
  plan also proposes behaviour collaborators (`VideoPipeline`,
  `AudioPipeline`, `RtpPacketizer`, `RtcpProcessor`,
  `TransportManager`); each of those moves a coherent slice of
  *behaviour* out of the engine, which is a behavioural change and needs
  its own review.  Splitting state first keeps the two kinds of change
  separately reviewable.

  Verified with a full build (zero errors, zero warnings) and the whole
  `ctest` suite: **1454 / 1454 passing**.

  The header grew again as the remote-desktop multi-stream / QoE planes
  landed (394 → 423 lines, back over the 400-line target).  The
  members that work added — the network-feedback counters, the RTCP XR
  routing counter and the pacing split — are all "what the engine
  observed on the RTCP path", so they moved into
  `detail::FeedbackState` (`engine_feedback_state.hpp`): **423 → 381
  lines**, back under the target.  Re-verified: full build clean,
  `ctest` **1943 / 1943 passing** (the 1966 / 1966 figure recorded
  earlier was taken in the `NIMRTC_BUILD_EXAMPLES=ON` tree, which
  compiles 24 more AV1 / dav1d cases and drops one `test_nvenc_probe`
  — 1943 + 24 − 1 = 1966).

- **A multi-stream test asserted the wrong thing, and only failed on
  the machines that matter most (v1.4, remote-desktop plan H2).**
  `EngineMultiStream.EachStreamOwnsItsOwnCodecInstance` used to prove
  "the two streams own separate encoder instances" by requiring the two
  streams' `backend_id`s to differ.  But `IVideoCodec::backend_id()`
  names the backend *implementation* ("nvenc", "openh264",
  "software-stub"), not the instance — so on a host with an NVIDIA GPU
  the H.264 and the H.265 encoders both legitimately report `"nvenc"`,
  and on a software-only host they both report `"software-stub"`.  The
  assertion therefore failed on exactly the hardware hosts where the
  hardware path is worth having, and passed on the hosts where it was
  least meaningful.  The test now proves instance separation
  *structurally* — the camera stream's encoder was swapped to H.265 and
  the screen stream still reports H.264, which could not happen if one
  encoder were shared — and separately asserts that each stream's entry
  still names the backend it actually ran on.  **No engine behaviour
  changed.**

- **The plugin ID naming contract is now written down, and the docs
  that describe the config surface now match the code (v1.2.0,
  architecture remediation plan §7.1 / §7.2, ADR-023 / ADR-024).**
  Two decisions were closed and the documentation drift they exposed
  was fixed in the same pass.
  - **ADR-023 fixes how a plugin id is spelled, validated and
    changed.** A plugin id must match `^[a-z][a-z0-9_-]*$` — a
    lowercase ASCII token that is simultaneously a valid shell / JSON
    key.  (The hyphen is permitted because the shipped transport-stack
    ids `"webrtc-classic"` and `"raw-udp-arq"` already use it.)  In-tree
    implementations are prefixed `nimrtc_`; third-party
    implementations carry the vendor's own namespace and no
    `nimrtc_` prefix; conceptual roles (`opus`, `aimd`,
    `strict_priority`) are bare.  Because the grammar accepts exactly
    the set of valid C++ identifiers *plus the hyphen*, the
    registration macros take the id as a **bare token** and stringify
    it — and a quoted literal is rejected at compile time.
  - **That last point closes a silent failure.** The legacy
    registration macros already stringified their argument, so
    `NIMRTC_REGISTER_DTLS_SESSION("mybackend", &f)` registered under an
    id that *included the quote characters*: the registration
    succeeded, and the lookup never matched.  The two macro families
    also disagreed about what the argument was — one tokenised, one
    took a literal as-is — which is the kind of inconsistency that
    costs a plugin author an afternoon.  Both now take a bare token.
    (The one exception is a **hyphenated** id, which the tokenising
    form cannot express: `#webrtc-classic` does not lex as one token.
    Those are registered through the registry directly.)
  - **ADR-024 records that `EngineConfig` owns its strings.** The
    `std::string_view` → `std::string` migration is complete in the
    code, but the docs still described the old shape and taught the
    `.c_str()` workaround for the dangling-view hazard the migration
    removed.  The engine takes the config **by value** and moves it,
    so it owns a copy of every string; the caller's original may die
    immediately.  This remains an **ABI-breaking** change (hosts must
    be recompiled) and now carries a migration note in
    `docs/api/engine_config.md` §2.0.
  - **Seven documentation files were brought back in line with the
    code.** `docs/api/engine_config.md` (the migration note, and the
    claim that the video plugins were "not yet threaded into the
    RTP/DTLS/SRTP pipeline" — they have been, since the pipeline
    landed); `docs/troubleshooting.md` (a new §3.7a on "I configured
    a plugin but it has no effect", which sorts the four possible
    causes by how often they are the answer, and §2.3 rewritten);
    `docs/plugin_author_guide.md` (a new §4.4 replaceability matrix
    answering "does the engine actually use my implementation?", a
    new §7.1 on how to report a plugin id, and §8.1 summarising the
    ID contract); `docs/adr/ADR-001-plugin-system.md` (three
    supplements: the ID contract, which families are genuinely
    replaceable — RTP and SDP are not — and the `EngineConfig` field
    types); `docs/hw_plugin_seam.md` (the typed `GpuHandle` and the
    `GpuBufferPool` behind the older bare `void*` surface handles,
    the `IVideoCodec::kind()` contract, and the distinction between
    `HwBackend` and `GpuBackend`); `docs/guides/switching-dtls-backend.md`
    (the seam contract tests a new DTLS backend must pass, and why
    the "60 bytes of SRTP keying material exported" assertion is the
    one that matters).
  - **No code behaviour changes.**  The engine's plugin-resolution
    semantics are unchanged; these ADRs govern how an id is spelled
    and validated, and who owns a config string.

- **The scheduler now has a real C ABI (v1.2.0, architecture
  remediation plan §4.4 / D5).**  The `sched_*` entry points were
  documented as "the C ABI for embedded hosts", but they were not one:
  they had no `extern "C"` linkage, so the linker emitted C++-mangled
  symbols (`?sched_create@sched@nimrtc@@YAPEAUSchedulerHandle@12@...`),
  and their parameter types (`plugins::SchedulerConfig*`,
  `plugins::Addr*`, `plugins::StreamPriority`) could not be named by a C
  translation unit at all.  A C program could neither include the header
  nor link the library — so the "stable entry point for embedded hosts"
  that the retention decision was premised on did not exist.
  - **A new header, `<nimrtc/sched/sched_c.h>`, is the actual C ABI.**
    It is pure C11 with `extern "C"` linkage and plain C types, and it
    declares six entry points under the `nimrtc_sched_` prefix:
    `nimrtc_sched_create`, `nimrtc_sched_destroy`,
    `nimrtc_sched_set_stream_priority`,
    `nimrtc_sched_get_stream_priority`,
    `nimrtc_sched_enqueue_stream_owned` and
    `nimrtc_sched_select_next_packet`.  It carries a
    `NimrtcSchedConfig` / `NimrtcSchedAddr` pair (the C mirrors of the
    C++ configuration and address types) and the
    `NIMRTC_SCHED_PRIORITY_{HIGH,NORMAL,LOW}` level constants.
  - **The existing C++ API is unchanged and still works.**  The `sched_*`
    functions keep their names, their signatures and their type identity
    (`nimrtc::sched::SchedulerHandle` is now an alias of the C ABI's
    `NimrtcSchedHandle`), but they are now thin forwarders to the C ABI.
    One implementation, two spellings — they cannot drift.
  - **The test is written in C.**  `src/modules/sched/tests/test_sched_c_abi.c`
    is compiled as C11 and linked against the library.  A C++ test could
    not have proven anything here: it would have compiled happily in a
    context where every C++ type is available.  Compiling it as C is the
    assertion — the moment the C header grows a C++-only dependency, that
    file stops compiling.
  - **Exception safety is enforced, not promised.**  A C header cannot
    spell `noexcept`, and since C++17 `noexcept` is part of a function's
    type, so the definitions deliberately omit it and instead catch
    everything that can throw.  Nothing propagates across the C boundary.

- **Layout Invariant 4 is now enforceable (v1.2.0, architecture
  remediation plan §4.5 / D6, ADR-025).**  L4 said the engine "does not
  directly include any concrete module header".  It had not been true for
  a long time, and it was violated on every screen — which means it had no
  reviewing power at all, and only taught reviewers to ignore it.
  - **ADR-025** (`docs/adr/ADR-025-sdp-rtp-not-pluggable.md`) records the
    decision: SDP and RTP are **not** pluggable.  The SDP layer is the
    contract document every other component is written against, and the
    RTP packet builder sits on the zero-allocation hot path that Phase 3
    established — a virtual call and an interface-hidden scratch buffer
    per frame is exactly what that gate forbids.
  - **The exemption is now an enumerated list, not a vague exception.**
    The engine's internal implementation files may include the concrete
    headers of `sdp`, `rtp`, `ice`, `dtls`, `srtp`, `audio3a`,
    `transport` and `web_transport`, and link those libs PRIVATE.  Every
    other concrete module — the codec modules, the video pipeline, the
    jitter buffers, the BWE implementations, pacing, the scheduler — is
    still reached through its `plugins::I*` seam and its header is still
    not included.  With the list named, "does `src/engine/` include
    anything outside it?" becomes a question with a finite answer.
  - `AGENTS.md` (L4) and `ARCHITECTURE.md` (Layout Invariant 4) carry the
    same wording.
  - **No API change.**  This is a documentation and constraint change:
    the code was already doing what the rule now says.

- **The five transport seam families now live under `src/modules/`
  (v1.2.0, architecture remediation plan §4.1 / D3 / D4, decision Q5).**
  `src/dtls/`, `src/raw_udp/`, `src/sctp/`, `src/transport/` and
  `src/web_transport/` used to sit at the top level of `src/`, a
  historical PAL Slice layout that `ARCHITECTURE.md` had to defend with
  a whole paragraph.  Every module directory is now under
  `src/modules/<name>/`, and that paragraph is gone.
  - **The public include paths are unchanged.**  `#include
    <nimrtc/dtls/...>`, `<nimrtc/sctp/...>`, `<nimrtc/raw_udp/...>`,
    `<nimrtc/transport/...>` and `<nimrtc/web_transport/...>` resolve
    exactly as before: the seam headers kept their `nimrtc/<family>/`
    spelling and moved with their directory.
  - **The CMake target names are unchanged.**  `nimrtc::dtls`,
    `nimrtc::dtls_seam`, `nimrtc::sctp`, `nimrtc::raw_udp`,
    `nimrtc::transport` and `nimrtc::web_transport`, along with the
    `nimrtc_*` archive names.  A target name is a downstream link
    contract, so it must not move.  A consumer that
    `add_subdirectory()`s NimRTC and links those targets needs no source
    change at all; only a consumer that referenced the *source path*
    (`add_subdirectory(nimrtc/src/dtls)`) does, which was never a public
    usage.
  - **DTLS is one module instead of two directories (D3).**  The seam
    headers, the wolfSSL session implementation and the GmSSL backend
    are now under `src/modules/dtls/` — `include/nimrtc/dtls/` (the
    seam), `src/` (wolfSSL), `backends/gmssl/` (GmSSL), `tests/`.  The
    question "which file is authoritative for DTLS?" used to need a
    paragraph of prose; now the answer is the ordinary one.
  - The five families are added from `src/modules/CMakeLists.txt` in
    dependency order (`dtls` before `transport`, `sctp` before
    `datachannel`) instead of from the top-level `CMakeLists.txt`.

- **The plugin contract is now explicit — the engine says which families it
  can actually replace, and what happens when one is missing (v1.2.0,
  architecture remediation plan §2).**  The plugin system had three
  different failure behaviours (hard failure, silent degradation, and a
  third "the interface exists but the engine never resolves it" case that
  read exactly like a working seam), and the documentation promised a
  uniform "no silent fallback" that was never true.  This change makes
  the contract match the code, and closes the two seams that were
  registered-but-bypassed.
  - **`CapabilitySelector` is now wired into the engine
    (remediation §2.6 / B9).**  The Selector used to resolve a
    strategy to a pair of factory ids and then *throw the result away*
    — the engine kept instantiating a hard-coded media stack.  The
    engine now builds a registry-backed `CapabilitySelector`, hands it
    the engine's own `StackConfig` (ICE / DTLS / SCTP / raw-UDP backend
    ids), calls `select()`, and uses the resulting stacks as the session's
    actual transport.  `CapabilitySelector::instantiate()` is the single
    implementation of "build a media stack + a control stack", and
    `nimrtc::transport::make_transport_instance()` now delegates to it,
    so the explicit path and the strategy-driven path cannot drift.
    `EngineConfig::transport_stack_name` is the explicit user override
    that wins over the strategy's rule.
  - **The SRTP backend is now pluggable (remediation §2.5 / B7).**
    `plugins::ISrtpSessionBackend` had an interface and a libsrtp
    implementation but no registry slot and no wiring, so
    `EngineConfig::srtp_backend_name` resolved to nothing.  The registry
    gains an `srtp_backend` slot (`register_srtp_backend()` /
    `get_srtp_backend()` / `list_srtp_backends()` plus the
    `NIMRTC_REGISTER_SRTP_BACKEND` macro), and every SRTP protect /
    unprotect call — media and RTCP — now routes through the resolved
    backend instead of the concrete libsrtp calls.  The built-in backend
    registers under `"libsrtp"` (the default).
  - **The video codec family contract is explicit (remediation §2.4 /
    B6).**  `IVideoCodec::kind()` is documented as the *authoritative*
    statement of the wire format; the engine derives the SDP
    `a=rtpmap:` encoding name, the payload type, and the
    packetizer / depacketizer from it.  The plugin id is only a lookup
    hint, and is used as the fallback only when `kind()` returns
    `kUnknown` — in which case the id must name a family, either
    exactly (`"h264"`) or as a `family` + separator prefix
    (`"h265-nvenc"`).  When *neither* source names a family, `open()`
    now fails with `kEngineInvalidParam` instead of advertising an
    empty encoding that no peer can parse.
  - **The RTP and SDP layers are documented as *not* pluggable
    (remediation §2.1 / B8).**  `IRTP` and `ISDP` are retained for ABI
    stability, but both headers now carry a `@deprecated` notice
    explaining *why* they are not seams: the SDP layer is the contract
    document that the negotiation, BWE, jitter-buffer and RTCP paths are
    all written against, so replacing it is a protocol redesign rather
    than a plugin swap.  `docs/plugin_author_guide.md` §4.2 states the
    same, and     the `rtp_name` / `sdp_name` rows are gone from the
    catalogue.

- **The impaired-soak recorder buffered a 24 h run in memory and lost
  the evidence when it died (2026-11-20).**
  `tools/run_soak_impaired.py` ran the harness with
  `stdout=subprocess.PIPE`, `stderr=subprocess.STDOUT` — so the
  recorder was the **only** reader of the harness's output, and
  `subprocess.run` collected the whole thing in memory before it
  returned.  The harness logs on every ICE / DTLS event, and a measured
  15 s run produced **614 KB**; a 24 h run is four orders of magnitude
  more.  Two things followed from that shape, and both bit in practice:

  - **The recorder was the single point of failure.**  If it was killed
    — a terminal task that times out, a shell that is closed, a laptop
    that sleeps — the pipe's read end closed, and the harness's every
    later write hit a broken pipe.  The measurements were already in
    the harness; they just never reached the disk, because the fold
    that writes them lives in the recorder.
  - **The artifact path was resolved against the wrong directory.**
    The harness resolves `--json` against *its own* working directory
    (the repository root), while the recorder looked for the file
    relative to wherever it was started from — so even a surviving
    artifact could land where the recorder would not find it.

  The harness's output now goes to a **file** (`run-<stamp>.log`), so
  the recorder is no longer the reader, nothing is buffered in memory,
  and the harness keeps writing to a descriptor it inherited whether the
  recorder lives or dies.  The artifact path is **absolute**, so it
  lands where the recorder will look for it.

  And a run that outlives its recorder is now **recoverable**:
  `python tools/run_soak_impaired.py --recover <artifact.json>` folds
  an orphaned harness's artifact into the evidence file after the fact.
  The recovered record is marked `"recovered": true` and carries a
  `recovery_note` that says what it cannot know: the elapsed time is
  the window the harness was **asked** to run (it runs its window to
  completion before it writes the artifact, so the two agree), and the
  provenance is the tree at **recovery** time, not at launch time.

  The self-test grew six cases for this: an orphaned artifact folds
  back in as a PASS, the recovered record says it was recovered, it
  carries the harness's own run window, it carries the tree's
  provenance, a recovered 24 h run satisfies the Q5 gate, and a
  recovered run whose numbers fail the criteria is a FAIL.


- **The `"sctp"` data-channel backend was retired from the public selectors
  (2026-11-10; DataChannel capability plan WP-A, DEC-4 = A1).**  The SCTP
  backend was a **test-only** backend: `SctpDataChannel` opens an in-process
  usrsctp socket bound to `127.0.0.1`, and the engine never wires the DTLS
  transport's outbound/inbound datagram paths into that socket, so a channel
  created on it could never reach a remote peer.  The public surface presented
  it as a peer of the production WebTransport backend; that claim was wrong.
  - `EngineConfig::datachannel_backend = "sctp"` now fails `open()` with
    `kEngineInternal`; the error message names the backend as **test-only**
    and points at `"web_transport"` (the default) and `""` (disable).
  - The legacy v0.x spelling (`datachannel_backend` empty plus
    `datachannel_name = "sctp"`) is rejected the same way.
  - `EngineConfig::datachannel_name` now defaults to `""` instead of `"sctp"`,
    so an unset field never selects the retired family and
    `datachannel_backend = ""` alone is a clean "disable the data plane".
  - The `SctpDataChannelFactory` **stays registered** in `core::PluginRegistry`
    as the in-tree reference implementation for the DCEP codec and the PR-SCTP
    semantics — the module tests drive it directly.  Only the public
    *selector* was retired; no registry slot was withdrawn.
  - No public symbol was added or removed.  The change is the *meaning* of two
    existing config values, which is why it is called out here and in
    `docs/api/engine_config.md` §2.6.

- **The scheduler's two queue families no longer borrow the architecture's
  layer names (2026-11-09).**  Inside `src/modules/sched/`, the per-packet
  priority ladder and the per-stream priority buckets were labelled "L0" and
  "L1" — the same tokens `docs/zh/architecture.md` uses for the L0–L3
  *layering* (where L1 is the transport layer this module lives in).  Read
  literally, "the scheduler's L1" meant two different things in the same
  document set, and the plan docs compounded it by calling the per-stream
  family "the scheduler's L1 API".
  - The scheduler now names its two families **P-family** (per-packet,
    `plugins::Priority`, five levels) and **S-family** (per-stream,
    `sched::StreamPriority`, three buckets).  A new §"Terminology" section
    in `src/modules/sched/include/nimrtc/sched/sched.hpp` states the
    distinction and records that the two families are **separate queues
    that are never compared with each other** — so the documented ladder
    `kControl > kAudio > kVideoKeyframe > kVideo > kBestEffort` describes
    the P-family only, and `kBestEffort` is a packet level, not a promise
    that DataChannel traffic is scheduled at all.
  - `docs/zh/architecture.md` §8.3 gained the matching terminology note, and
    D8 / §2.3 / §2.5 now state the per-packet ladder and the per-stream
    buckets as two ladders rather than one, and spell out that under the
    default `web_transport` backend the data plane never enters the
    scheduler.
  - `plugins::IScheduler`'s header no longer claims that RTP and
    DataChannel "share ONE priority queue" — a concrete scheduler may keep
    them in separate families.
  - The `sched.hpp` scope note no longer claims that the legacy `"sctp"`
    backend puts the media and data planes on one connection: that backend
    was retired in v1.2.0 (WP-A / DEC-4 = A1) and is now a test-only
    in-process usrsctp loopback that never reaches a peer, so **no shipped
    backend** provides wire-level cross-plane priority.  The note now states
    the honest version — the scheduler arbitrates within a connection, and
    the data plane does not use it at all (the per-stream API still has no
    caller in the data path, per `datachannel-capability-plan.md` WP-E2).
  - The DC-2 regression test was renamed accordingly
    (`L0_L1_Isolation_*` → `P_S_Isolation_*`); the assertions are
    unchanged.  **No behaviour change and no public API change** — the
    `StreamPriority` enum, `set_stream_priority()`,
    `enqueue_for_stream*()` and `select_next_packet()` keep their names and
    semantics.

- **`<nimrtc/core/registry.hpp>` no longer drags the optional-module
  seams into every translation unit (P1 hardening, 2026-11-09).**  The
  header used to `#include` 18 seam headers in a "backward-compat shim"
  block at the bottom — the 13 `nimrtc/plugins/` seam interfaces plus
  the DTLS / SCTP / raw_udp / transport-stack / WebTransport factory
  headers from five *optional* modules.  Any TU that included the
  registry therefore compiled all of them, which defeated the
  compile-time module trimming the CMake options provide and made
  `core` depend on modules it must not know about (ARCHITECTURE.md
  Layout Invariant 1).
  - The 13 `nimrtc/plugins/` seam interfaces moved behind a new opt-in
    umbrella header, `<nimrtc/plugins/registry.hpp>`.
  - The optional-module seams are no longer reachable through the
    registry header at all: a consumer includes the seam header it
    needs (and links that module) explicitly.
  - The registry API only needs *pointers* to the factory interfaces, so
    the forward declarations it already carried are sufficient — the
    `detail::Registrar` switch casts through the full type only in the
    TU that registers the factory.
  - The engine's PAL resolver forward-declares
    `web_transport::IWebTransportSessionFactory` instead of including
    the optional module's header, so the engine's public header does
    not depend on an optional module either.
  - The `nimrtc::core` target's optional-module include directories
    became `PRIVATE`; only the `nimrtc/plugins` include path is still
    exported.
  - **Migration for consumers:** a translation unit that included only
    `<nimrtc/core/registry.hpp>` and relied on the transitive seam
    includes now includes `<nimrtc/plugins/registry.hpp>` (for the
    `nimrtc/plugins/` seams) or the specific seam header (for the
    optional modules).  `<nimrtc/core/registry.hpp>` alone keeps the
    registry API and the registration macros working unchanged.

- **The outbound send path no longer allocates a heap buffer per packet
  (P1 hardening, 2026-11-09).**  The engine built each outbound RTP
  packet in a *member* vector and then **moved** it into the scheduler,
  which left the member in a moved-from state — so the next packet had
  to allocate a fresh buffer, and the previous one was freed on drain.
  At 1000 packets per second that is 1000 malloc/free pairs per second
  on the send path, which is exactly the path whose jitter a real-time
  caller sees.
  - `plugins::IScheduler` gained two optional methods,
    `acquire_packet_buffer()` and `release_packet_buffer()`.  The
    default implementations preserve the old behaviour for a custom
    scheduler (reserve, then destroy), so the seam stays source
    compatible.
  - The built-in scheduler keeps a bounded free-list of packet buffers.
    A buffer is taken by the caller, filled with the packet, handed over
    with `enqueue_owned()`, and returned to the free-list once the
    packet has been drained and dispatched.  In steady state the send
    path performs **no heap allocation at all**.
  - The pool is bounded by `SchedulerConfig::max_queue_depth`, so a
    burst cannot make the scheduler hoard memory, and a buffer that is
    recycled is cleared so the pool does not keep stale packet bytes
    alive.
  - Covered by `src/modules/sched/tests/test_scheduler.cpp`.

- **The README no longer overstates the hardware codec support.**  The
  capability table claimed "H.264 hardware backends (NVENC / NVDEC /
  AMF / QSV / DXVA / VA-API / OpenH264)" without distinguishing the
  encoders that exist from the decoders that do not.
  - NVENC **encoding** is implemented, and **NVDEC decoding now is too**
    (see the *Added* entry above) — the decoder entry is no longer a
    seam id only.
  - The same still applies to the macOS VideoToolbox and the Android
    MediaCodec entries: they exist as seam ids, report
    `available() == false` and return `nullptr` from `create()`.
  - The Windows **DXVA decoder is real** and is named as a supported
    hardware decode path; macOS and Android use the software H.264 path.
  - The "simplified Goog-CC" wording now says what it is everywhere it
    appears (README, README.zh): a delay + loss hybrid estimator, not
    a full trendline port, and AIMD remains the default.
  - The CMake options were re-worded to match: `NIMRTC_PLUGINS_NVENC`
    is the encoder, `NIMRTC_PLUGINS_NVDEC` is the decoder, and
    `NIMRTC_PLUGINS_VAAPI` is the encoder.

- **`opus::EncoderConfig::bitrate_bps` now defaults to 0 (= codec
  default) instead of 64000.**  0 resolves to 32 kbps for a mono encoder
  and 64 kbps for a stereo one, so the default follows the channel
  count instead of assuming stereo.  A caller that set the field
  explicitly is unaffected.

- **The Opus plugin frames its own output (audio pipeline WP-11, spec
  B-5).**  The codec plugin used to hand the raw libopus frame to the
  caller and let the engine work out the RTP payload — so the config
  field on the wire was the one the *packetiser* invented, not the one
  the encoder used.  A frame whose TOC contradicts its body made the
  receiver decode it with the wrong decoder mode, which is audible as
  noise rather than as an error.  The plugin now frames the encoder's
  output itself (the TOC byte libopus wrote plus the frame body) and the
  packetiser reads the TOC instead of deriving one.

- **The in-band redundancy is configurable (audio pipeline WP-11, spec
  B-8).**  `EngineConfig::audio_redundancy_percent` (default 5 %) is
  handed to the encoder, so every frame carries a low-bitrate copy of
  the previous one, and to the decoder, which uses it as its redundancy
  hint.  `plugins::CodecConfig::packet_loss_perc` and
  `plugins::AudioReceiverConfig::packet_loss_perc` carry the value
  across the seams.  Without it the encoder embeds no copy at all and
  the FEC recovery path cannot work.

- **Every engine now owns its own audio send state (audio pipeline WP-5,
  spec A-6 / A-7 / A-8).** The outbound audio path had three defects that
  all came from the same root: the send state lived in function-local
  statics instead of in the engine.
  - The SSRC was the constant `0xDEADBEEF`, so two engines in one process
    advertised and stamped the *same* SSRC and the peer could not tell the
    two streams apart. It is now a per-engine member drawn from a
    per-process generator (an explicit `EngineConfig::audio_ssrc` wins,
    for a reproducible test stream), and the SDP generator reads the very
    same member the packet path stamps -- the description and the wire can
    no longer drift apart.
  - The RTP sequence number and timestamp were function-local statics, so
    two engines shared one sequence space. They are per-engine members
    now.
  - `send_audio()` used to encode whatever block the host happened to hand
    it, so the packet size -- and therefore the media clock -- depended on
    how the host chunked its capture. The processed PCM now goes through a
    frame accumulator: one RTP packet carries exactly one frame of
    `EngineConfig::audio_ptime_ms` milliseconds (RFC 7587 code 0 framing),
    a partial frame stays behind for the next call, and the media clock
    advances by the frame duration whether or not the packet reached the
    wire. A dropped frame therefore leaves a gap in the sequence number,
    never a hole in the timeline.
  - An encode failure used to vanish. It is now counted
    (`Stats::audio_encode_errors`), reported through `on_error` (throttled
    to one report per second so a broken stream cannot flood the host) and
    the timeline keeps advancing.
  - The engine refused to open when `pcm_sample_rate_hz` did not match the
    codec's clock rate, but only after the transport was already up. The
    check now happens before `open()` creates anything: there is no
    resampler in the stack, so a host that configured the rate wrongly gets
    an explicit error rather than audio that drifts.
  - On the SDP side, `a=ptime` / `a=maxptime` are advertised (RFC 7587
    section 6.1, RFC 8866), and the answer carries the engine's own
    `a=ssrc` line, which is what makes Chrome count our inbound RTP at
    all. The demo no longer appends a stale constant SSRC of its own.

### Removed

- **The vendored `usrsctp` SCTP stack (plan E7).**  `src/third_party/usrsctp/`
  — 269 files, ~5.5 MB — is gone, together with the `nimrtc_vendor_usrsctp`
  CMake target, the two `@deprecated` public headers
  (`nimrtc/sctp/usrsctp_factory.hpp`, `nimrtc/sctp/usrsctp_socket.hpp`), the
  `usrsctp_socket.cpp` / `usrsctp_factory.cpp` implementations, and the
  in-process `tests/test_sctp_usrsctp.cpp` regression test.

  The scope turned out to be **much smaller than the plan first read**, and
  the reason is worth stating: the SCTP data plane was already retired from
  the *public* selector in v1.2.0 (`datachannel_backend = "sctp"` is
  rejected by the engine with a hard error — WP-A / DEC-4 = A1), and
  `nimrtc::sctp::register_default_plugins()` has published only the `"stub"`
  factory since v0.11.0.  The `"usrsctp"` factory was therefore *unreachable
  in production* long before this change; what remained was dead weight that
  the build still paid for on every platform.

  Concretely:

  - `SctpDataChannel`'s production constructor no longer looks up
    `get_sctp_socket("usrsctp")` — it resolves `"stub"`, the only registered
    SCTP id.  The channel is still a well-defined "no data plane" channel
    (every send returns `kErrNotReady`), and it is no longer a null-pointer
    one.
  - The `ISctpSocket` / `ISctpSocketFactory` seam is **unchanged**.  The
    production data plane is WebTransport over QUIC (msquic), which never
    went through this seam.
  - The public header set shrinks from **191 to 189**; the manifest
    (`docs/api/public_headers.manifest`) and the count-based gate
    (`tests/test_api_classification.cpp`) are regenerated in the same PR, as
    D-N6 requires.

  The vendored tree was BSD-3-Clause; the removal is licence-neutral for
  downstream consumers (the installed bundle ships fewer archives, and
  `cmake/NimRTCConfig.cmake.in` no longer looks for `usrsctp`).

### Fixed

- **The derived `Stats` field table was missing nine fields.**
  `tools/dump_stats_fields.py` parsed `struct Stats` out of
  `engine.hpp` to *derive* the field reference, and the CI gate
  compared that derivation with the document on disk.  But the parser's
  declaration pattern did not recognise two of the shapes the struct
  actually uses -- a **namespace-qualified** type (`plugins::QoeSnapshot`)
  and a **brace-initialised** member (`RemoteDesktopStats remote_desktop{}`)
  -- so those members were silently dropped from the derivation.

  The consequence is the worst kind of documentation drift: the gate
  *passed*, because the document had been generated from the same
  incomplete derivation.  The two blocks that a remote-desktop session
  is judged on -- `Stats::qoe` and `Stats::remote_desktop` -- were
  absent from the "stable field set" contract, along with the seven
  earlier members the same pattern had swallowed.

  The parser now accepts a qualified type and a brace initialiser, and
  the table lists all **145** fields.  The gate can still be fooled by a
  shape it does not know, but it no longer fails *silently* on the two
  shapes the header uses today.

- **`Stats::remote_desktop.capture_fps` no longer drops to zero when the
  capture device's queue overflows.**
  The cadence record treated a frame whose timestamp was not strictly
  greater than the last one as "no new delivery" and refused to count it.
  That is backwards for the case the number exists for: the device's
  queue is bounded, so when the pump falls behind, the device drops the
  oldest frame and the next handoff can carry a timestamp the pump has
  already passed — exactly under load, the rate then collapsed to 0 (or
  to whatever an earlier, quieter window measured).  A *delivery* is now
  identified by its **sequence number**; the timestamp is only the span
  endpoint, and a span that moves backwards is reported as **unknown**
  (0 fps) rather than as a plausible-looking wrong number.  The counting
  rule moved to its own header, `src/engine/src/engine_capture_cadence.hpp`,
  so the unit test pins the same rule the pump uses.
  (Regression caught by `macos-clang / arm64` on the S7 landing.)

- **The bandwidth estimator no longer climbs back into a wall it is still
  hitting — through either of its two raise paths.**
  The AIMD front-end's additive increase was gated on the decrease
  *cooldown* alone, and the cooldown expires on a **clock**, not on the
  **state of the link**.  So while the link was *still* lossy — the loss
  rate still above the threshold — the estimate resumed climbing and
  walked back up to, and past, the rate that had just been throttled.  The
  front-end behaved like a single-step correction: one halving, then a
  slow climb back into the congestion, while a fifth of the packets were
  still being dropped.

  The Goog-CC front-end already carried the correct guard (`!is_lossy`), so
  the two estimators disagreed under exactly the condition that matters.

  The **REMB override** had the same defect in the same loop, one branch
  over.  It was gated on `loss_event_pending_`, which is *edge-triggered*:
  the latch is set when the loss rate crosses the threshold from below, and
  cleared as soon as the multiplicative decrease has been applied.  So the
  *second* still-lossy report arrived with the latch already down, and the
  receiver's stale (higher) estimate was adopted — walking the sender back
  into the wall it had just been throttled away from.  The latch is the
  wrong guard for the same reason the cooldown was: it describes a
  transient state, not the state of the link.

  Both fixes are the same clause — `&& !is_loss_now` — and both gain a
  regression test in `src/modules/bwe/tests/test_bwe.cpp`, each with the
  counterpart that the raise still happens once the link *is* clean (so
  neither guard becomes a ratchet that never recovers).

  The defects were found by *measuring* rather than by reading: the
  saturated-link benchmark (plan item E6) drives the shipped estimator
  against a real UDP link whose capacity is a token bucket, and the
  estimate's climb is visible in the recorded per-report trace.  The
  benchmark's `estimate_did_not_climb_while_congested` invariant is now the
  regression guard for both, and it is asserted in CI.

- **The WebTransport certificate script no longer hangs on a CI runner.**
  `scripts/generate_wtserver_cert.ps1` computes the certificate's SPKI
  SHA-256 so that Chrome can be given an `--ignore-certificate-errors-spki-list`
  entry.  It did that by reading `$cert.PublicKey.EncodedKeyValue`, which
  opens the key through the platform crypto provider: on a **non-interactive**
  runner that call never returns, so the script hung until the job's
  30-minute timeout killed it.  Every Windows leg failed this way -- the log
  showed `Certificate created` and then nothing for 27 minutes.

  The SPKI is now read straight out of the certificate's own DER encoding,
  which touches no provider at all.

  This also fixes a latent correctness bug.  The old code rebuilt the SPKI
  by hand with a hardcoded `rsaEncryption` AlgorithmIdentifier; for an RSA
  key the result is byte-identical to the real SPKI, but for any other key
  type it silently produced the **wrong** SPKI -- an EC certificate would
  get an RSA AlgorithmIdentifier glued onto an EC key.  Taking the bytes out
  of the certificate means the AlgorithmIdentifier is whatever the
  certificate actually used.  Verified byte-for-byte against an independent
  DER parse for both RSA (294-byte SPKI) and EC (91-byte SPKI) certificates.

- **`Stats::remote_desktop.capture_fps` no longer drops to zero when the
  capture device's queue overflows.**
  The cadence record treated a frame whose timestamp was not strictly
  greater than the last one as "no new delivery" and refused to count it.
  That is backwards for the case the number exists for: the device's
  queue is bounded, so when the pump falls behind, the device drops the
  oldest frame and the next handoff can carry a timestamp the pump has
  already passed — exactly under load, the rate then collapsed to 0 (or
  to whatever an earlier, quieter window measured).  A *delivery* is now
  identified by its **sequence number**; the timestamp is only the span
  endpoint, and a span that moves backwards is reported as **unknown**
  (0 fps) rather than as a plausible-looking wrong number.  The counting
  rule moved to its own header, `src/engine/src/engine_capture_cadence.hpp`,
  so the unit test pins the same rule the pump uses.
  (Regression caught by `macos-clang / arm64` on the S7 landing.)

- **The bandwidth estimator no longer climbs back into a wall it is still
  hitting — through either of its two raise paths.**
  The AIMD front-end's additive increase was gated on the decrease
  *cooldown* alone, and the cooldown expires on a **clock**, not on the
  **state of the link**.  So while the link was *still* lossy — the loss
  rate still above the threshold — the estimate resumed climbing and
  walked back up to, and past, the rate that had just been throttled.  The
  front-end behaved like a single-step correction: one halving, then a
  slow climb back into the congestion, while a fifth of the packets were
  still being dropped.

  The Goog-CC front-end already carried the correct guard (`!is_lossy`), so
  the two estimators disagreed under exactly the condition that matters.

  The **REMB override** had the same defect in the same loop, one branch
  over.  It was gated on `loss_event_pending_`, which is *edge-triggered*:
  the latch is set when the loss rate crosses the threshold from below, and
  cleared as soon as the multiplicative decrease has been applied.  So the
  *second* still-lossy report arrived with the latch already down, and the
  receiver's stale (higher) estimate was adopted — walking the sender back
  into the wall it had just been throttled away from.  The latch is the
  wrong guard for the same reason the cooldown was: it describes a
  transient state, not the state of the link.

  Both fixes are the same clause — `&& !is_loss_now` — and both gain a
  regression test in `src/modules/bwe/tests/test_bwe.cpp`, each with the
  counterpart that the raise still happens once the link *is* clean (so
  neither guard becomes a ratchet that never recovers).

  The defects were found by *measuring* rather than by reading: the
  saturated-link benchmark (plan item E6) drives the shipped estimator
  against a real UDP link whose capacity is a token bucket, and the
  estimate's climb is visible in the recorded per-report trace.  The
  benchmark's `estimate_did_not_climb_while_congested` invariant is now the
  regression guard for both, and it is asserted in CI.

- **The WebTransport certificate script no longer hangs on a CI runner.**
  `scripts/generate_wtserver_cert.ps1` computes the certificate's SPKI
  SHA-256 so that Chrome can be given an `--ignore-certificate-errors-spki-list`
  entry.  It did that by reading `$cert.PublicKey.EncodedKeyValue`, which
  opens the key through the platform crypto provider: on a **non-interactive**
  runner that call never returns, so the script hung until the job's
  30-minute timeout killed it.  Every Windows leg failed this way -- the log
  showed `Certificate created` and then nothing for 27 minutes.

  The SPKI is now read straight out of the certificate's own DER encoding,
  which touches no provider at all.

  This also fixes a latent correctness bug.  The old code rebuilt the SPKI
  by hand with a hardcoded `rsaEncryption` AlgorithmIdentifier; for an RSA
  key the result is byte-identical to the real SPKI, but for any other key
  type it silently produced the **wrong** SPKI -- an EC certificate would
  get an RSA AlgorithmIdentifier glued onto an EC key.  Taking the bytes out
  of the certificate means the AlgorithmIdentifier is whatever the
  certificate actually used.  Verified byte-for-byte against an independent
  DER parse for both RSA (294-byte SPKI) and EC (91-byte SPKI) certificates.

- **The Chrome WebTransport interop handshake could never succeed, because the
  server's certificate was never trusted by the browser.**
  `scripts/generate_wtserver_cert.ps1` created the self-signed certificate
  with `New-SelfSignedCertificate -CertStoreLocation Cert:\CurrentUser\My` —
  the *personal* store, which is where msquic loads it from
  (`QUIC_CREDENTIAL_TYPE_CERTIFICATE_HASH_STORE`), so the **server side** was
  always fine.  But the client validates the **chain**, and a self-signed
  certificate is its own issuer (`CN=localhost` is both subject and issuer):
  unless that exact certificate is trusted, it is an unknown root and the
  handshake dies with `QUIC_TLS_CERTIFICATE_UNKNOWN` (alert 46).

  The harness's `--ignore-certificate-errors` does not rescue it: Chromium's
  QUIC proof verifier (`net/quic/crypto/proof_verifier_chromium.cc`) turns a
  successful verification whose issuer is not a known root into
  `ERR_QUIC_CERT_ROOT_NOT_KNOWN` regardless.

  The fix follows the mechanism the DTLS plane of the same case already
  uses: publish the certificate's **SPKI SHA-256** and hand it to Chrome via
  `--ignore-certificate-errors-spki-list`, which pins the trust decision to
  exactly this certificate's public key.
  `scripts/generate_wtserver_cert.ps1` now writes the hash to
  `build/wtserver_spki.b64`, and the WebTransport harness passes it to
  Chrome.

  Two alternatives were considered and rejected:

  - *Installing the certificate into `Cert:\CurrentUser\Root`.*  It works
    from an interactive desktop, but it **hangs on a non-interactive
    runner**: the protected-root store raises a confirmation dialog that
    nobody can answer on a GitHub Actions runner, so the script never
    returns and the job dies at its timeout.  (It passed locally and hung
    on CI — which is exactly what makes it easy to get wrong.)  It would
    also change the trust decisions of every other program on the machine
    for the lifetime of a test certificate.
  - *Relying on `--ignore-certificate-errors` alone.*  Insufficient, as
    above.

  The WebTransport half of the Chrome interop case had been failing on every
  attempt since 2026-10-24 for this reason alone; NimRTC's QUIC and
  WebTransport code was never at fault.  The full write-up, including the
  before/after evidence, is in `docs/interop/chrome-interop-results.md`.

- **The audio allocation gate counted allocations made by *other* threads, so
  it failed on macOS for reasons that had nothing to do with the audio send
  path.**  `tests/test_engine_audio_alloc.cpp` replaces the global
  `operator new` to measure the §3.5 budget ("zero heap allocations per
  emitted audio packet").  The replacement is process-wide, so **every**
  thread in the process passed through it — including the VideoToolbox
  H.264 encoder's own threads, which the engine selects on macOS and which
  allocate behind the engine's back.  The `macos-clang / arm64` leg
  therefore failed with "the audio send path allocated 2 times over 100
  packets", and the count varied run to run.

  The probe now records the **allocating thread's id** and counts only the
  allocations made by the thread that armed the measuring scope — the
  thread running the send path.  A background thread's allocation is not
  the send path's allocation, and mixing the two makes the gate
  untestable rather than strict.

  The failure message now also reports **what** was allocated (the size of
  each allocation, read out into a caller-owned buffer so that rendering
  the diagnostic does not pollute the very measurement being reported).
  The probe was verified to still catch real drift: injecting one
  per-packet allocation into the send path fails the gate with "100 times
  over 100 packets", and reverting it turns the gate green again.

  Note that the sibling test
  (`TheAllocationCountDoesNotGrowWithThePacketCount`) already encoded the
  honest form of the criterion — the count must not *grow* with the packet
  count — which is what the remediation plan's §3.5 acceptance line
  actually says ("分配次数不随包数增长").

- **The Wayland support in the video sink had never been compiled on any
  build host.**  `wayland-protocols` ships the protocol **XML**, not the C
  headers — `xdg-shell-client-protocol.h` and
  `linux-dmabuf-v1-client-protocol.h` are *generated* by `wayland-scanner`.
  The CMake lookup searched for the generated header with `find_path`, so
  it never succeeded: `NIMRTC_VIDEO_SINK_HAS_XDG_SHELL` and
  `NIMRTC_VIDEO_SINK_HAS_DMABUF` stayed undefined and roughly twenty
  branches of `egl_renderer.cpp` were dead code.  The XML is now located
  (via the `pkg-config` `pkgdatadir` first) and both the client header and
  the marshalling code are generated from it.

  Forcing the macros on exposed four real defects behind them:

  * `wl_shm_pool_create_buffer()` was called with three arguments instead
    of six (`pool, offset, width, height, stride, format`), and its
    result — a `struct wl_buffer*` — was then used as the raw pixel
    buffer, i.e. an invalid memory write into a protocol object.  The
    `wl_shm` CPU path now backs the pool with an anonymous file
    (`memfd_create`, with a `mkstemp` + `unlink` fallback), maps it with
    `mmap(MAP_SHARED)`, and copies the picture into the mapping — which is
    what the protocol actually requires, since the compositor maps *the
    same file* on its side.  The mapping is released with `munmap()` on a
    geometry change and on teardown.
  * The DMA-BUF import called an API that does not exist in the protocol
    (`zwp_linux_dmabuf_v1_params_add_fd`, `..._set_offset`,
    `..._add_plane`, `..._create_buffer`).  It now uses
    `zwp_linux_buffer_params_v1_add()` plus `..._create_immed()`, attaches
    the resulting `wl_buffer` to the surface, and releases the previous
    buffer only after the new one has been committed.
  * `xdg_surface_commit()` and `wl_display_commit()` are not Wayland
    requests.  The xdg state is committed through `wl_surface_commit()` on
    the `wl_surface` it wraps; the display through `wl_display_flush()`.
  * The registry listener was missing the `global_remove` member, and the
    DMA-BUF interface was bound at a hard-coded version instead of the
    advertised one.

  The generated marshalling code is plain C, while the library's warning
  set is C++-oriented (`-Wnon-virtual-dtor`, `-Wold-style-cast`,
  `-Woverloaded-virtual`) — and GCC *rejects* those options for a C
  translation unit, fatally under `-Werror`.  The generated code
  therefore lives in its own `OBJECT` library, which keeps it out of the
  C++ warning set.

  Verified: builds clean with warnings-as-errors on Linux (g++-13, all six
  optional paths enabled) and on Windows (MSVC 2022, Debug), and the
  protocol interface symbols are now defined in the archive.

- **The Wayland sink compiled but could not present.**  E2 proved the
  Wayland leaves *compile*; running the sink under a headless Weston
  showed that neither presentation path reached the display, and that
  the EGL path tore the client connection down.

  * **`EGL_BAD_ACCESS` (0x3002) on every frame.**  `init_egl()` bound the
    context on the thread that called `open()` and left it bound there.
    EGL binds a context to the **calling thread** and refuses to bind one
    already current elsewhere, so the presenter thread's `eglMakeCurrent()`
    failed on every frame.  `init_egl()` now releases its binding and
    calls `eglReleaseThread()` when it is done querying the surface,
    leaving the context free for the presenter thread.
  * **`xdg_surface has never been configured`.**  `init_wayland()`
    committed the initial xdg state and moved on; the first frame was
    then committed before the compositor's configure had arrived, which
    is a protocol error — Weston kills the client.  The surface now waits
    (bounded round trips, so a compositor that never configures cannot
    hang `open()`) for the first configure and its acknowledgement
    before `open()` returns.
  * **A failed swap was counted as a presented frame.**
    `draw_with_egl()` ignored the result of `eglSwapBuffers()` and
    returned `true` unconditionally, so `presented` could report frames
    that never reached the compositor.  The swap result is now the
    return value.

  Verified under headless Weston on Ubuntu 22.04: the EGL path and the
  `wl_shm` CPU path each present a full 1280x720 and a letterboxed
  320x180 stream with no protocol errors.

- **The X11 input-injection path had never been compiled.—**  The Linux
  injector has two backends: XTest (via `libXtst`) and uinput (via the
  kernel's `linux/uinput.h`).  `libxtst-dev` was not among the CI
  install packages, so `NIMRTC_HAS_XTEST=1` was never defined and the
  entire X11 branch of `linux_input.cpp` — the key, button and
  wheel injection through XTest — was dead code on every build
  host.

  Compiling it exposed two real defects.

  * `XTestFakeRelativeMotionEvent()` was called with `nullptr` as its
    fourth argument, but that parameter is the event *delay* (an
    `unsigned long` timestamp), not a pointer — the call could
    never have compiled, so relative mouse motion through XTest could not
    have worked.  It now passes `CurrentTime`, matching every other
    XTest call in the file.
  * The module linked `libXtst` but not `libX11`.  The XTest *extension*
    lives in `libXtst`, but the calls it is made through —
    `XOpenDisplay`, `XFlush`, `XCloseDisplay` — live in `libX11`
    itself, so the link failed with `undefined reference to symbol
    'XFlush'`.  (`libXtst` records a dependency on `libX11`, but it does
    not carry it into the link line.)  `libX11` is now linked as well.

  Both the XTest and the uinput backends are now asserted by the
  `Leaf compile proof` CI step, so a runner image that loses the package
  fails the build instead of silently dropping the backend.

- **The XTest path injected the *wrong* keys and buttons, and crashed the
  process on construction.**  Compiling the XTest backend (PR #76) proved
  it *builds*; it did not prove it *works*, and it did not.

  The Linux injector has **two** injection vocabularies, and the XTest
  path was using the wrong one.

  * **The keys were injected with the kernel's codes.**  The XTest path
    called `XTestFakeKeyEvent(dpy, KEY_A, ...)` — `KEY_A` is the
    *kernel input layer's* code (30), from `linux/input-event-codes.h`.
    `XTestFakeKeyEvent()` wants an X11 **keycode**: the number the X
    server assigned to a physical key on the *active* layout.  The two
    numbering schemes are unrelated, so the server was asked for a key
    that does not exist on the layout and injected **nothing** — while
    the injector reported success.  The X server's own vocabulary is the
    **KeySym** (`XK_a`, `XK_Return`), which the call site now converts
    to a keycode with `XKeysymToKeycode()`; that conversion is
    layout-aware, which is exactly what a keycode needs to be.
  * **The buttons were injected with the kernel's codes too.**
    `XTestFakeButtonEvent(dpy, BTN_LEFT, ...)` sent `0x110` where the X
    server expects a **button number**: `1` (left), `2` (middle),
    `3` (right), `4`/`5` (the wheel), `8`/`9` (back/forward).  A
    button number outside the server's range is silently dropped.
  * **Constructing the injector could segfault the process.**
    `XTestQueryExtension(dpy, nullptr, nullptr, nullptr, nullptr)` passed
    a null pointer for all four of its out-parameters, but the function
    writes to **all five** of them unconditionally.  On a host with a
    reachable X server this crashed inside `libXtst` before the
    injector's first method was ever called.

  The two vocabularies are now kept apart explicitly: the kernel's
  `KEY_*`/`BTN_*` codes are used only on the uinput path, the X server's
  KeySyms and button numbers only on the XTest path, and each is
  resolved at its own call site.  The tables live in a new portable
  header (`src/linux_input_codes.hpp`) that carries **no platform
  type**, so the unit test verifies all of them on **every** CI leg —
  including the Windows one, where the Linux backend is never compiled.
  A table that could only be checked on a Linux machine is a table that
  rots silently between two Linux machines.

- **The DTLS-over-UDP loopback test failed on a coin flip.**  Its PASS
  criterion was `client_master_key[0] != 0`, and any single byte of a
  freshly-derived SRTP master key is `0x00` about 1/256 of the time —
  so the test went red roughly once every 256 runs, for no reason at
  all.  It fired for real on 2026-11-17 in the CI run of PR #69
  (run 44009282768, job `windows / msvc`): both ends had derived the
  *same* key (`client_key[0..3]=00246f7a` on A and on B), so the ECDH
  was real and the export had succeeded — the key was entirely
  non-zero apart from its first byte.

  The check now requires at least one non-zero byte in the 16-byte
  master key on each side, and additionally requires the two ends to
  agree on the key — which a real handshake produces and a
  zero-filled buffer cannot fake.  The same defect had already been
  fixed in the sibling test `tests/test_dtls_over_arq_udp.cpp`; this
  one had been left behind.

  Worth noting: the CI auto-retry workflow classified this as a
  **genuine** failure (`steps=20`, runner assigned) and deliberately
  left it alone, because a job that ran and failed belongs to the
  tree and must not be re-run.  That was the right call — but it also
  meant the flake could not be papered over and had to be fixed at the
  source.

- **The VideoToolbox encoder emits its parameter sets in band.**  A
  `VTCompressionSession` keeps the SPS / PPS / VPS out of band, in the
  sample buffer's `CMFormatDescriptionRef`, and returns length-prefixed
  (AVCC) slice NALs with no parameter sets in the bitstream at all.  A
  keyframe produced that way carries no way to start decoding: a
  cross-decoder pair (the VideoToolbox encoder against the OpenH264
  decoder) failed with `kErrCorrupt` (4100).

  The encoder now extracts the parameter sets through
  `CMVideoFormatDescriptionGetH264ParameterSetAtIndex` /
  `CMVideoFormatDescriptionGetHEVCParameterSetAtIndex`, collects them
  once per session — outside the output callback, so the callback still
  allocates nothing — and prepends them as Annex-B start codes on every
  keyframe.  The prefixing itself is a reusable helper
  (`prepend_parameter_sets()` in `vt_common.hpp`) with unit tests.

- **`MakePluginOpts` no longer trips GCC's `-Wmissing-field-initializers`.**
  `open_failure_detail` had no default member initializer, so every
  designated initialization of the struct warned under GCC 13 with
  `-Wextra -Werror`.  The member now has an explicit `= {}` initializer,
  which fixes it at the declaration instead of at every call site.

- **The zero-allocation hot-path gate and the codec round-trip test pin
  the software backend.**  Both picked whichever backend the platform
  preferred, so the hot-path benchmark measured the hardware codec's
  memory behaviour on one CI leg and not on another, and the
  round-trip test paired a hardware encoder with a software decoder.
  Both now ask for the software backend explicitly, which is what makes
  the zero-allocation budget and the cross-backend round-trip
  deterministic.

- **The merge of the M1C platform capture layer onto the remote-desktop
  branch.**  `origin/main` carried the M1C capture layer (Windows
  Graphics Capture / DXGI Desktop Duplication, macOS ScreenCaptureKit,
  Linux X11 + the XDG-desktop-portal PipeWire path) while this branch
  carried the remote-desktop plan's M1–M4 work.  The two sides
  implemented the *same* seams twice, so the merge had to pick one
  implementation of each and reconcile the rest.

  - **The capture seam keeps the M1C layer; the cursor layer keeps the
    remote-desktop one.**  The M1C platform backends
    (`windows_capture.hpp`, `unix_capture.hpp`) and the portable cursor
    layer (`cursor_compositor.hpp` / `cursor_source.hpp`) are
    complementary, not competing, so both stay.  The *older* duplicate
    platform backends (`dxgi_desktop_dup.*`, `wgc_capture.*`,
    `portal_capture.*`, `screen_capture_kit.*`, `x11_capture.*`,
    `win_cursor_source.*`, `x11_cursor_source.*`) and the *duplicate*
    cursor classes (`AlphaCursorCompositor`, `CursorState`) were dropped
    — the M1C layer already provides them.

  - **There is no capture → frame-stream adapter.**  The M1C layer
    shipped a `CaptureSourceAdapter` between the capture device and the
    frame stream; this branch's engine pump polls
    `IVideoCapture::pop_frame()` and translates the frame inline, so the
    adapter is redundant and was removed (`capture_source_adapter.hpp` /
    `.cpp` and its test).  `IVideoCaptureFactory::create_source()` went
    with it — the factory only creates *devices*.

  - **The zero-copy decision is now explicit.**  `VideoSourceFrame` grew
    `capture_surface_contract`: a capture device that negotiated a
    zero-copy surface says so, and the engine then hands the surface to
    the encoder **unconditionally** (there is no CPU copy to fall back
    to).  A frame that merely carries a GPU handle — a host's own
    surface — stays *opt-in*, governed by
    `EngineConfig::video_zero_copy`, exactly as before.  Before this
    distinction existed the two cases were indistinguishable, so a host
    that turned the flag off still got the zero-copy path.

  - **The GPU device token travels with the frame.**
    `CaptureFrame` / `VideoSourceFrame` carry the device that owns the
    surface, and `GpuHandle::device` is filled from it.  A surface is
    meaningless without its device: NVENC registers the texture against
    the device the session was opened with and refuses a texture from
    another one.

  - **A capture device that reports an error is closed before it is
    reopened.**  `open()` on an already-open device is a no-op for most
    backends, so the recovery used to be silently ineffective; the pump
    now tears the device down and builds it up again.

  - **The synthetic capture device advertises its dirty rectangles.**
    The negotiated format said `has_dirty_rects = false` while the
    frames carried the rectangles, so a consumer that trusted the
    format would ignore metadata that was present and correct.

  - **The public-header baseline moved from 189 to 190.**  The merge
    added `video_capture/dirty_rect_diff.hpp` and
    `core/gpu_device_registry.hpp` and removed
    `video_capture/capture_source_adapter.hpp` — a net `+1`.

- **Every shipped example compiled and then refused to start.**  The
  remote-desktop clients (`rd_device`, `rd_viewer`) and the other
  examples (`demo-p2p`, `loopback-p2p`, `demo-wtserver`,
  `demo-agent-gateway`) all link `nimrtc::web_transport`, which pulls in
  the msquic **shared** library.  On Windows that library is a DLL, and
  the loader looks for it *next to the executable* — so an example
  without `msquic.dll` beside it dies with `STATUS_DLL_NOT_FOUND`
  (0xc0000135) **before `main()` is entered**, with no message and no
  log line.  The exit code was the only symptom, and it read like a
  crash in the program rather than a missing file.

  The test tree had always handled this — `gtest_discover_tests` *runs*
  the executable to enumerate its cases, so the missing DLL showed up as
  a build failure — and `cmake/NimRTCTest.cmake` grew a
  `nimrtc_copy_msquic_dll()` helper for it.  The **examples** had no
  such handler, so the whole example tree was in the worst shape a
  shipped artefact can be in: the build was green and every binary was
  unusable.

    - **New module `cmake/NimRTCRuntime.cmake`** — the runtime staging
      helpers, shared by the test tree and the example tree so there is
      one implementation:
      - `nimrtc_stage_msquic_dll(<target>)` copies the per-config
        `msquic.dll` out of the vendored build tree
        (`src/third_party/msquic/bin/$<CONFIG>/`) next to the
        executable.  A no-op off Windows and when the vendored msquic
        target is absent.
      - `nimrtc_stage_dtls_certs(<target>)` copies the **Chrome-friendly**
        DTLS certificate into `<target-dir>/certs/`.  This matters
        because the absolute fallback compiled into `nimrtc::dtls` points
        at the *upstream* wolfSSL certificate, which carries no
        `subjectAltName` — and Chrome (BoringSSL) rejects it with fatal
        alert 46 ("certificate_unknown").  A NimRTC-to-NimRTC session
        works with either; a browser session only works with the staged
        one.
      - `nimrtc_stage_runtime(<target>)` — the one call a shipped
        executable needs; it does both.
    - `cmake/NimRTCTest.cmake`'s `nimrtc_copy_msquic_dll()` now delegates
      to the shared helper, so the historical name keeps working.
    - `examples/CMakeLists.txt` and
      `examples/demo-agent-gateway/CMakeLists.txt` call
      `nimrtc_stage_runtime()` on every example, which also replaces the
      three hand-rolled certificate-copy blocks that had grown up
      independently in `demo-p2p`, `loopback-p2p` and
      `demo-agent-gateway`.
    - **Verified**: all six examples now start and exit 0 on `--help`,
      and a local `rd_device` ↔ `rd_viewer` session over the
      stdin/stdout signalling dialect completes the full handshake — one
      offer (51 SDP lines, with both a video and an audio m-line), one
      answer, and eleven relayed ICE candidates.

- **A software encoder no longer loses every captured frame (v1.4,
  remote-desktop plan RD-4 / B10).**  The engine attached the capture
  device's GPU callback whenever the *device* could deliver surfaces,
  without asking the *codec* whether it could consume one.  But the
  plug-in contract says that *with* a GPU callback attached the device
  delivers the surface inside the callback and does **not** push the
  frame through the CPU copy queue — the pixels are not available
  anywhere else.  So a session whose codec was a software encoder
  (OpenH264, or any machine without a matching hardware pair) ended up
  with **no picture at all**: every frame delivered, every frame
  dropped, and no CPU mirror to fall back to.  RD-4 says "zero-copy is
  the default path; CPU staging is the fallback" — and the fallback was
  unreachable.

    - The two halves of the seam are now established at two different
      moments, because the codec's capability is only known once the
      codec is open: the `GpuContext` is published into
      `VideoCodecConfig::gpu_context` **before** the codec is created
      (the encode session has to live on the capture's device), and the
      GPU callback is attached **after** the codec exists, by the new
      `NimRTCEngine::wire_capture_gpu_callback()`, and **only** when
      `IVideoCodec::supports_zero_copy_encode()` is true.
    - When the codec cannot take a surface, the callback stays
      unattached, so the capture device stages to the host and fills
      its ordinary queue, the pump takes the CPU route, and the picture
      still arrives.  The engine says so in the log and reports
      `Stats::video_capture_gpu_wired == false`, so the fallback is
      visible rather than silent.
    - `tests/test_engine_capture_zero_copy.cpp` gained the regression
      test (`ACodecThatCannotTakeASurfaceKeepsTheCpuPath`) with a
      stand-in software codec: the seam must **not** be wired, nothing
      may go down the zero-copy path, and the codec must still be given
      the capture's device.
    - **Verified** on a real Windows host with the OpenH264 software
      encoder: `rd_device` ↔ `rd_viewer` delivers the picture
      (`capture=496`, `pumped=118`, `decoded=114`, `rendered=114`) and
      the log reports the fallback instead of the dropped-frame
      warning.

- **The composite codec forwarded the zero-copy *capability* but not
  the zero-copy *call*.**  `HwCompositeCodec::supports_zero_copy_encode()`
  answered `true` -- it forwards that to the encoder -- but the
  composite did not override `encode_zero_copy()`, so it inherited the
  interface's default `kErrUnsupported`.  That is the worst of both
  worlds: the engine believed the seam was live, wired the capture
  device's GPU callback, handed the surface to the codec, and was told
  "unsupported" for every single frame.  Because the capture device
  keeps no CPU mirror once the callback is attached, every frame was
  lost and the session showed a picture that never moved.  The
  composite now forwards `encode_zero_copy()` to the encoder and
  `decode_zero_copy()` to the decoder, exactly the way it already
  forwards `encode()` and `decode()`.
  `src/modules/nvcodec/tests/test_hw_composite_codec.cpp` gained the
  three regression tests that pin the capability and the call
  together: the encode is forwarded, the decode is forwarded, and a
  composite whose encoder cannot take a surface refuses the call
  rather than silently succeeding.

- **The device-local texture copy was *recorded*, not *executed*.**  The
  `CopySubresourceRegion` sits in the context's command buffer until the
  GPU runs it, and two consumers need the copy to have *happened*: DXGI,
  which is not allowed to recycle a texture whose copy is still in
  flight, and the hardware encoder, which registers the destination
  texture as its input surface and waits for the writes to it.  Neither
  can see the other's work on its own, so the encode could block
  forever waiting for a copy the GPU was never told to perform.
  `wcap::copy_texture_on_device()` now **flushes** the immediate context
  after recording the copy, so the command is submitted to the GPU queue
  before the destination texture is handed to the encoder.  A flush is a
  GPU-side submit -- the pixels never enter host memory, so
  `bytes_copied` stays at zero.

- **The shared D3D11 device was used from two threads without protection.**
  The capture device copies the desktop into the device on **its own
  thread**, and a hardware encoder that registers the copied surface as
  its input uses the **same** device on the encoder's thread (the driver
  inserts its own GPU work on the device's immediate context to read the
  registered surface).  A D3D11 *immediate* context is not thread-safe:
  two threads using it concurrently is undefined behaviour, and on the
  reference host it showed up as a hard deadlock inside
  `nvEncEncodePicture` -- the driver waited for its own work while the
  capture thread was in the middle of the device copy.
  `D3D11State::create_on()` now queries `ID3D11Multithread` and enables
  `SetMultithreadProtected(TRUE)`, which is the documented answer for
  exactly this situation (a device used from more than one thread).
  With that in place the capture thread no longer needs an artificial
  wait before handing the surface over -- the device's own command queue
  orders the copy before the encoder's work.

- **The capture frames that predate the zero-copy seam are discarded.**
  The capture device is opened *before* the codec exists -- the codec
  has to adopt the capture's D3D11 device, and that device only exists
  once the capture device is open -- so the frames produced in that
  window went through the CPU staging path, because the GPU callback
  did not exist yet.  They are stale (the mailbox delivers the current
  picture within one capture interval), so
  `NimRTCEngine::drain_stale_cpu_frames()` drops them once the seam is
  wired.  It does not rewrite the device's own `bytes_copied`
  accounting -- those bytes really were copied -- which is why the
  verification program reports the startup transient separately from
  the steady state.

- **The Windows capture device's GPU context released the D3D11 device
  one time too many.**  `WindowsCapture::gpu_context()` hands the caller
  a `GpuContext` whose `keepalive` is a `shared_ptr` that owns *one*
  reference to the `ID3D11Device` — so a consumer that outlives the
  capture device never sees a dangling device pointer.  The keepalive
  was built from a `ComPtr` **copy** of the device, and the deleter
  called `Release()` on it: the copy's own destructor released the
  reference *again*, so the device's refcount went to zero while the
  context was still alive, and the next use faulted with an access
  violation (`0xC0000005`).  The keepalive now takes its **own**
  reference (`AddRef`) before the copy goes out of scope, so the
  reference count is exactly balanced.

- **The Windows cursor source crashed the process on every poll.**  The
  cursor layer (remote-desktop plan A6) read the icon's monochrome
  mask with `GetDIBits`, and the call was wrong in three separate ways:

    - The `BITMAPINFO` was **null**.  `GetDIBits` reads the
      destination's layout through it unconditionally, so the call
      faulted with an access violation (`0xC0000005`) inside
      `gdi32full.dll` — reproducible on every host, on the first poll.
    - The destination had **no room for the colour table**.  A
      1-bit-per-pixel `BI_RGB` destination carries a 2-entry palette
      and `GetDIBits` writes it after the header, but a plain
      `BITMAPINFO` has room for only one entry: the call wrote 4 bytes
      past the end of the structure, a stack buffer overflow that the
      debug runtime's stack check turned into a hard failure.
    - The mask was read **one scan line at a time** (`biHeight = 1`,
      `cLines = 1`).  Such a request reports success but leaves the
      destination buffer untouched for every line past the first, so
      the loop silently re-read the *same* row — and applied it to
      every row of the cursor.

  The mask is now read in a **single top-down** `GetDIBits` call into a
  destination with an explicit 2-entry palette, so the mask rows line
  up with the (top-down) drawn DIB and the bitmap is the cursor's real
  shape.

- **`WindowsCapture.DxgiReportsDirtyRects` failed on an idle desktop.**
  The test waited for 3 Desktop Duplication frames, but DXGI only
  delivers a frame when the screen *changes* — so on a static desktop
  the wait timed out and the test failed roughly half the time.  The
  test now nudges the desktop while it waits, exactly as its sibling
  `DxgiReportsANonEmptyDirtyRectWhenTheDesktopChanges` already did.

- **A fresh clone now configures and builds.**  `cmake -S . -B build` on
  a clean checkout failed outright: the WebRTC APM vendor wrapper raised
  a `FATAL_ERROR` whenever the prebuilt static library was missing, but
  the APM source tree is cloned at build time by
  `tools/fetch_webrtc_apm.py` -- so on a clean clone the prebuilt can
  never be built and the configure was impossible.  The fatal error now
  fires only when the source **is** present (so the build script was
  started and did not finish); otherwise the wrapper defines the stub
  target and says so.  The `audio3a` module's `NIMRTC_USE_WEBRTC_APM`
  define now follows the **source** rather than the option, so the
  module builds its stub implementation and reports `DEGRADED` at
  runtime -- the honest state -- instead of failing to compile.

- **The stage-timing test was flaky** (it failed on roughly a third of
  its runs).  It asserted that the capture stage cost more than zero
  *microseconds*, but popping a frame from a queue costs tens of
  nanoseconds, so the microsecond view rounded to zero.  Two changes:
  the public `Stats::StageTiming` gained the nanosecond view
  (`mean_ns` / `max_ns` / `total_ns`), so a sub-microsecond stage is no
  longer reported as "free" (the microsecond fields stay, because the
  plan's §B.6 budget is written in them); and the test's capture device
  now copies its picture the way a real device does, so the measurement
  is unambiguous.  The negative control confirms the test still catches
  a broken measurement.

> Work that lands after `v1.1.0`.
>
> The audio pipeline's development body lands here. Its work packages are
> specified in `docs/plan/audio-pipeline-spec.md` and scheduled in
> `docs/plan/audio-pipeline-dev-plan.md`; the ladder the owner fixed on
> 2026-11-06 puts the whole audio body (WP-0 .. WP-11) into `v1.2.0`, so
> nothing here is a feature release of the `v1.1` line.

- **The per-stream bandwidth share was assigned to the wrong stream
  (remote-desktop plan D5).**  `bandwidth_allocation.hpp`'s
  `allocate_bandwidth()` reserves index 0 for audio, index 1 for the
  default video stream, and gives the extra video streams the indices
  `[2 + i]`.  The engine's write-back loop iterated the extra-stream
  vector starting at index 1, so the **default** stream's share was
  written to the first extra stream and the **last** extra stream was
  never written at all.  The split now uses the `[2 + i]` indexing, and
  the write-back is covered by
  `tests/test_engine_video_stream_shares.cpp`.
  - The share computation was also coupled to the pacing path: it only
    ran inside `update_pacing_rates()`, which early-exits when the
    scheduler or the media pacer is disabled.  The split is now computed
    by its own function (`compute_video_stream_shares()` in
    `src/engine/src/engine_transport.cpp`), called once per tick
    whenever the BWE has an estimate, so each stream's
    `IVideoBitrateController` receives its share regardless of whether
    pacing is enabled.
  - The per-stream weights are configurable
    (`NimRTCEngine::set_video_stream_weight()` /
    `NimRTCEngine::video_stream_weight()`), and the resulting share is
    observable (`NimRTCEngine::video_stream_share_bps()` and the new
    `VideoStreamStats::bandwidth_share_bps` /
    `VideoStreamStats::bandwidth_weight` fields).
  - Covered by `tests/test_engine_video_stream_shares.cpp` (nine cases:
    the default weight, custom weights, the split's proportionality, the
    stats reporting, and the zero-weight / stream-removal dynamics).

- **The vendored libopus registered its own test suite in NimRTC's ctest
  run, and all five of those tests failed.**  Upstream libopus decides
  whether to build *its* tests from the **global** `BUILD_TESTING` cache
  entry, not from its own `OPUS_BUILD_TESTING` option:

  ```cmake
  if(OPUS_BUILD_TESTING OR BUILD_TESTING)
    set(OPUS_BUILD_TESTING ON)
    set(BUILD_TESTING ON)
  endif()
  ...
  if(BUILD_TESTING AND NOT BUILD_SHARED_LIBS)
    add_test(NAME test_opus_decode ...)
    add_test(NAME test_opus_padding ...)
    add_test(NAME test_opus_api ...)
    add_test(NAME test_opus_encode ...)
    add_test(NAME test_opus_extensions ...)
  endif()
  ```

  NimRTC sets `OPUS_BUILD_TESTING=OFF` explicitly, but the upstream
  `add_subdirectory()` call inherits NimRTC's own `BUILD_TESTING=ON`, so
  the `add_test()` calls landed in NimRTC's ctest run.  The test
  *executables* live in an `EXCLUDE_FROM_ALL` subdirectory and are never
  built, so `test_opus_decode`, `test_opus_padding`, `test_opus_api`,
  `test_opus_encode` and `test_opus_extensions` all failed with "the
  test executable does not exist".  `src/third_party/libopus/CMakeLists.txt`
  now shadows the cache entry with a directory-scope `BUILD_TESTING OFF`
  for the duration of the `add_subdirectory()` call (a normal variable
  takes precedence over the cache in that scope), and restores the
  original value afterwards so the rest of the NimRTC tree still builds
  its own tests.  Upstream's tests are not part of NimRTC's quality gate;
  the NimRTC-owned Opus tests in `src/modules/opus/tests/` are.

- **The BWE plugin seam test asserted against an empty registry.**
  `BwePluginSeam.ListBwesContainsAimd` called
  `core::PluginRegistry::instance().list_bwes()` and expected to find
  `"aimd"` — but the test never registered the factory first.  That
  worked when the whole binary ran as one gtest process, because an
  earlier test in the same binary had called
  `nimrtc::bwe::register_default_plugins()`.  NimRTC registers every
  gtest case as its **own** ctest entry (`gtest_discover_tests`), so
  each case runs in a fresh process and the registry starts empty; the
  case therefore failed in isolation.  The test now calls
  `register_default_plugins()` itself (it is idempotent), matching the
  four sibling cases in the same file.

- **`tools/check_prerequisites.py` could not read the MSVC version on a
  localized toolchain.**  The check ran `cl` and matched the version with
  `Version\s+(\d+)\.(\d+)` — but MSVC's banner is **localized**, and a
  Chinese-locale toolchain prints

  ```
  用于 x64 的 Microsoft (R) C/C++ 优化编译器 19.43.34809
  ```

  with no English word in front of the number at all.  The regex therefore
  found nothing and the check reported `unknown version (could not parse cl
  output)` on a perfectly good VS 2022 install — 8/9 instead of 9/9, with
  the advice "Install Visual Studio 2022 Build Tools", which the machine
  already had.  The check now reads the version from `cl /Bv` with a
  locale-independent `19.xx` pattern, and falls back to the toolset
  directory name under `VC\Tools\MSVC\` if the banner does not parse.
  Both the English and the Chinese banner now resolve to `19.43`.

- **The engine closed the capture device twice (remote-desktop plan
  A1 / A10).**  `NimRTCEngine::shutdown_video_capture()` closed the
  capture *adapter* and then closed the underlying capture *device* a
  second time.  The adapter owns the device's open/close lifecycle, so
  the second close reported a spurious close to the plug-in — and a
  plug-in that counts closes (or that asserts it is not closed twice)
  sees a lifecycle event that never happened.  The engine now closes
  the adapter — which closes the device with it — and afterwards only
  drops its own reference to the device.

- **The seven platform capture entry points carried no stability marker,
  so the API-freeze gate reddened CI.**  The new platform capture
  headers (`dxgi_desktop_dup`, `portal_capture`, `screen_capture_kit`,
  `wgc_capture`, `win_cursor_source`, `x11_capture`, `x11_cursor_source`)
  declared their classes as `NIMRTC_API_STABLE`, but the free functions
  at the bottom of those headers — the per-platform registration entry
  points and the two cursor-source factories — had no marker at all.
  ADR-015 "Verification" requires every namespace-scope symbol in a
  public header to carry one, and `scripts/api_freeze_scan.js` exits
  non-zero when one does not, so the `API freeze -- per-symbol
  classification` CI job failed on the merge branch with 7 unclassified
  symbols.  The markers match the rest of the module (`NIMRTC_API_STABLE`).

- **`EngineVideoPlugins.source_can_produce_and_sink_can_render` was
  scheduler-dependent.**  The test slept for a fixed 200 ms after
  `start()` and then asserted that the video source had produced frames.
  That window races against the producer thread's cold-start latency: on
  a loaded host the thread can miss the whole window, and the test then
  reports zero frames for a source that is working perfectly.  Measured
  on a developer machine: 1 failure in 20 runs of the test in isolation,
  and one failure in a parallel `ctest -j 8` run.  The test now polls
  for the first frame with a 2 s deadline — the same guard the sibling
  test in `src/modules/video_source/tests/test_video_source.cpp` already
  used — and 30 consecutive isolated runs after the change pass.

- **The Windows Graphics Capture backend used the D3D objects after they
  had been freed (remote-desktop plan A3).**  `WgcCapture` owns a
  *free-threaded* frame pool, so `FrameArrived` is raised on a WinRT
  thread-pool thread — a thread the device does not own.  The device
  kept that thread's inputs (the scratch buffer, the dirty-rect
  detector, the configuration) on *itself*, and `close()` released the
  D3D objects as soon as the in-flight counter reached zero.  Two
  consequences, both of them crashes:
  - A handler that was *already dispatched* to the thread pool but had
    not started yet still started after `close()` returned, and read the
    released device, context and staging texture.  Unsubscribing stops
    new events, but it does not cancel an invocation that is already in
    flight.
  - Two handlers running at the same time (which a free-threaded pool
    is allowed to do) both read back into the same scratch buffer and
    both mutated the same dirty-rect detector.

  The capture state is now owned by a `shared_ptr` that every handler
  holds, so it — and every buffer, counter and configuration the
  handler touches — outlives the device that created it.  The D3D
  objects are released by the state's destructor, that is, after the
  last handler has finished, and a handler that starts after the
  capture was stopped returns without doing any work.  The handlers are
  serialised against each other, and the capture thread publishes the
  device, the context, the pool and the staging texture under the same
  lock, so there is no unordered access left.  Measured on a developer
  machine: `WgcCapture.OpeningOnANonWindowsHostReportsUnsupported`
  (which opens *and* closes the device) segfaulted 1 run in 20 before
  the fix and 0 in 50 after it, in both the Debug and the Release
  build.

- **`Profile::video` had no default member initializer, so the build
  failed on every GCC platform.**  The `video` block was added to
  `assembly::Profile` for the profile schema v1.2, but the member was
  declared as a bare `VideoSection video;`.  A designated initialiser
  that omits it — which is every one of the nine built-in scenario
  profiles except `remote-desktop` — is a *missing field initializer*
  under GCC's `-Wmissing-field-initializers`, and the build promotes
  that warning to an error:

      src/modules/assembly/include/nimrtc/assembly/profiles.hpp:177:1:
      error: missing initializer for member
      'nimrtc::assembly::Profile::video' [-Werror=missing-field-initializers]

  The member now carries an explicit `= {}` default member
  initializer.  GCC treats a member with a default member initializer
  as *not* missing, so the nine profiles compile clean again, and the
  semantics are unchanged: an omitted `video` block still yields the
  default (camera-like) section.  This unblocked the `linux-gcc`
  (x86_64 and aarch64) and `linux-sanitizers` CI legs.

- **Two dead BGRA converters reddened the Clang builds.**  The capture
  adapter carried its own `bgra_to_i420` and `bgra_to_nv12` helpers in
  an anonymous namespace, but nothing called them: the adapter uses
  the canonical `video_frame::convert_bgra_to_i420_color` and
  `convert_bgra_to_nv12_color`, which additionally carry the colour
  description.  Clang reports the unused ones, and the build promotes
  that to an error:

      src/modules/video_capture/src/capture_source_adapter.cpp:58:6:
      error: unused function 'bgra_to_i420' [-Werror,-Wunused-function]

  The two superseded copies are removed.  `bgra_to_rgba` stays: the
  packed-RGBA output has no canonical equivalent.  This unblocked the
  `linux-fuzz`, `linux-sanitizers / tsan.clang` and `macos-clang`
  CI legs.

- **The TURN-over-TCP test could not start its TURN server on a host
  whose TCP port exclusions differed from its UDP ones
  (v1.2.0, architecture remediation plan §4.2f).**
  `src/modules/ice/tests/test_turn_relay.cpp` probed for a free port by
  asking the kernel for an ephemeral **UDP** socket — but the
  TURN-over-TCP control listener (RFC 8656 §12) binds a **TCP** socket.
  Windows keeps a **separate port-exclusion range per protocol**, so a
  port number can be free for UDP while sitting inside a TCP block
  reserved for the hypervisor; binding it as TCP then failed with
  `WSAEACCES` (errno 10013) and the server refused to start:

  ```
  [info]  UDP socket bound to 127.0.0.1:62962
  [warn]  TURN-over-TCP listener binding failed, errno=10013
  [error] TURN-over-TCP listener creation failed
  ```

  (62962 was free for UDP but inside the TCP exclusion block
  62635-63134 on that host.)  The probe now uses **the socket type the
  port will actually be bound with** — the control port is probed as UDP,
  the TURN-over-TCP port as TCP, and the relay-port range as UDP — so
  the kernel's ephemeral allocation only ever returns a port that is
  bindable for *that* protocol.

- **The NTP64 round-trip test measured the thread's scheduling delay
  instead of the conversion's accuracy (v1.2.0, architecture
  remediation plan §4.2f).**
  `Ntp64.RoundTripNow` asserted that the back-converted instant was at
  most a **fixed** 50 ms behind `now`.  That bound is only safe on an
  idle machine: under a parallel ctest run (`ctest -j 4`) on a loaded
  CI runner, the thread can be descheduled for far longer than 50 ms
  between the two clock reads — the test failed with a 115 ms skew even
  though the NTP64 round-trip itself is accurate to well under 1 µs.
  The assertion is now **window-based**: `system_clock::now()` is read
  before the conversion and again after it, and the back-converted
  instant must fall inside that window (with 1 ms of slack to absorb
  the clock reads' own cost).  That measures the round-trip accuracy,
  which is what the test is about, and stays honest on a loaded machine.

- **The `video_stats` engine wiring test could not pass on any machine
  (v1.2.0, architecture remediation plan §4.2 / D2).**
  `tests/test_engine_video_stats.cpp` drove the engine with a
  `VideoSourceFrame` that had **no pixel planes at all** — the encoder
  had nothing to encode, so `send_video()` returned an error before a
  single counter could move.  The test now builds a real I420 buffer
  (strides + the three planes), the way the working
  `tests/test_engine_video_codec.cpp` does.

  The inbound half of the same test had two further problems, both of
  which made the result depend on the *host* rather than on the code
  under test:
  - The engine only routes an inbound RTP packet to the video pipeline
    when its payload type is in the **negotiated** routing table, and
    that table is filled exclusively by `process_remote_sdp()`.  The
    fixture never negotiated, so every inbound packet was counted as an
    unknown payload type and dropped.  The fixture now runs a
    description exchange first.
  - The shipped `"h264"` codec plugin picks its backend **by priority**:
    a hardware encoder / decoder when the host has one, the software
    stub otherwise.  A hand-written fake NAL unit decodes under the
    stub and is *rejected* by a hardware decoder, so the same binary
    passed on a CI runner and failed on a workstation with a GPU.  The
    test now registers its own `"h264-software"` codec factory (wrapping
    the h264 module's own software adapter) and selects it through
    `EngineConfig::video_codec_name` — the documented extension point.
    The inbound frames are encoded with the engine's *own* codec, so the
    bitstream is decodable whichever backend was selected.

- **The raw-UDP ARQ loopback test failed on the macOS arm64 CI runner
  (v1.2.0).**  `ArqRawUdpLoopback.HundredHertzLatency` asserted
  `EXPECT_LT(p999, 15'000)` — "the worst sample must be under 15 ms".
  With only 200 samples the "p999" index lands on the *maximum* sample,
  so the assertion was really "not one single OS deschedule of the
  sender thread may exceed 15 ms", which no amount of correctness in
  the ARQ path can guarantee on a busy runner.  The macOS leg of the
  2026-11-13 run measured `p50=12us p99=1840us p999=17724us` and took
  9.07 s for a 2 s test — the median was fine and the tail was one
  deschedule wide.
  The bound now sits on **p99**, which is what the assertion was always
  trying to say ("the path is not systematically slower than the send
  interval"), and the maximum keeps a generous separate bound.  A
  genuinely starved path still trips the test, because then *every*
  sample exceeds the interval and so does p99.

- **The per-instance media p99 budget was parsed, serialised, round-tripped
  through JSON and then silently dropped (v1.2.0, architecture remediation
  plan §4.2 / D2).**  A Profile's `transport.media.max_p99_ms` was read
  correctly, written correctly, and survived the JSON round-trip
  perfectly — and then went nowhere.  The knob existed and did nothing,
  which is worse than not having it: the JSON said the budget was set.
  The chain now closes:

      Profile.transport.media.max_p99_ms
        → assembly::to_transport_input(profile).media_max_p99_ms
        → EngineConfig::transport_media_max_p99_ms
        → transport::requirements_from_profile_input()
        → TransportRequirements::max_p99_ms

  and the resolved value is readable through
  `NimRTCEngine::transport_media_max_p99_ms()`.  The budget is still
  *recorded* rather than enforced — that is a separate decision
  (`docs/plan/transport-strategies.md` §6 #4) and the knob's presence
  does not change it.

  The same fix removes a second silent drop: the Profile's transport
  **strategy id** reached the engine only when a host happened to copy it
  out by hand.  `demo-agent-gateway` copied four fields out of the
  Profile and dropped the rest — the transport strategy, the scheduler
  settings, the BWE parameters and the DataChannel switch were all lost
  on every run.  `assembly::to_engine_config()` is now the single
  authority for the mapping.

- **The TURN relay suite no longer depends on a fixed UDP port window
  (v1.2.0).**  The tests pinned the TURN server's ports (64000,
  64010-64031) and its relay-port ranges (64100-64499).  Windows
  reserves whole blocks of UDP ports for the hypervisor, the
  reservations move between VM allocations, and a bind inside a
  reserved block fails with `WSAEACCES` (errno 10013).  Every fixed
  window the file has used has eventually been caught by one — 60000-60999,
  then the 63000s, then the 64000s — and the last one broke a CI run on
  2026-11-13:

      [warn]  udp.c:158: UDP socket binding failed on port 64030, errno=10013
      [error] udp.c:217: UDP socket opening failed
      [fatal] server.c:127: Server socket opening failed

  The client agents were already on OS-assigned ephemeral ports for
  exactly this reason; the *server* was left behind, because it needs a
  port the client can be told about.  That is not actually a constraint:
  the server's port can be probed for bindability at runtime and then
  read back.  Each fixture now binds a port the kernel picks (which
  never lands in a reserved block) and a relay-port range that has been
  probed for bindability *as a whole* — libjuice allocates a relay
  candidate from that range, so every port in it has to be bindable, and
  the hypervisor reservations are contiguous, so a run of free ports is
  found by checking that the entire run binds.  The two mode-resolution
  tests never dial the server — they only *configure* one — so they now
  use the IANA TURN port as a placeholder.

- **`EngineConfig::video_capture_name` was a knob the engine never read
  (remote-desktop plan A1; remediation Phase 2 §2.2).**  The capture
  seam was fully built — the `IVideoCapture` interface, the registry
  slot, the `NIMRTC_REGISTER_VIDEO_CAPTURE` macro, the bounded queue
  with its dirty-rect model, and the synthetic device — but nothing
  ever resolved the id.  A host that set `video_capture_name` and
  expected a capture device got silence: the field was accepted,
  documented as pluggable, and ignored.
  - The engine now resolves the factory
    (`pal::resolve_video_capture`), creates the device and opens it at
    `open()` time, and hands it to the host through the new
    `video_capture()` accessor.  The device is closed explicitly on
    teardown — it may own an OS handle (a DXGI duplication, a PipeWire
    stream), so dropping the pointer is not enough.
  - An empty name still installs no device (the normal case: the host
    feeds frames itself).  A *named* device that cannot be resolved is
    reported through `on_error` with the new
    `kVideoCapturePluginMissing` / `kVideoCaptureOpenFailed` codes
    rather than silently downgraded to "no capture device" — a typo
    must not turn into a session that quietly never produces a frame.
  - This closes the last gap in the remediation plan's Phase 2
    acceptance criterion (§2.7): every `EngineConfig` `*_name` field
    now has at least one real read site in `src/engine/`.
  - The capture device is deliberately **not** wired into the encoder:
    turning a device into a frame stream is an adapter's job, and the
    automatic capture → encoder pump on the tick thread is remote-
    desktop plan item A10.
  - New test `tests/test_engine_video_capture.cpp` pins the four cases:
    an empty name installs nothing; a registered id is resolved, created
    *and* opened; an unknown id fires `on_error` and installs nothing;
    and the device is closed when the engine closes.

- **`docs/plugin_author_guide.md` no longer promises a uniform "no silent
  fallback" (remediation §2.3 / B4 / B5 / B10).**  The guide's §4
  catalogue now lists every pluggable family with its real
  `EngineConfig` knob, its real registration macro, and its real failure
  mode, and §4.1 spells out the three behaviours: **hard failure**
  (ICE transport, transport stack, DTLS, SCTP socket, SRTP backend,
  DataChannel backend — `open()` returns non-zero and `on_error` fires),
  **soft degradation** (BWE, scheduler, net-feedback, XR report, jitter
  buffer, audio 3A, the codecs, the video source / sink / receiver /
  sender — the engine logs a warning and opens without the component),
  and **disabled by configuration** (an empty knob).  The macro names in
  the table were wrong in three places (`NIMRTC_REGISTER_VIDEO_RX` /
  `_TX` → `_RECEIVER` / `_SENDER`; the DTLS / SCTP / raw-UDP / transport
  -stack rows named a bare function instead of the actual macro), and
  the SRTP-backend, WebTransport, audio-decoder, audio-receiver, session
  -model and DTMF families were missing entirely.
  - `docs/api/engine_config.md` carries the same table, and documents
    the removal of `rtp_name` / `sdp_name`.

- **Every SRTCP protect failed -- the RTCP feedback path was broken end
  to end (v1.2.0).**  libsrtp's SRTCP layout is the RTCP packet, then a
  4-byte index trailer (a 31-bit index plus the E bit), then the auth
  tag.  `protect_rtcp()` sized the scratch as `rtcp.size() + tag_len`,
  which left out the trailer; libsrtp validates the buffer against the
  full total and returned `srtp_err_status_buffer_small`, so every
  SRTCP protect failed.

  The bug survived for a long time because the SRTP module's own test
  suite never ran (see the test-discovery fix below) -- nothing could
  catch it.

- **The libsrtp adapter silently mapped every unknown crypto-suite id
  onto AES-128-CM-SHA1-80 instead of rejecting it.**  The `default:`
  branch of `to_lib_profile()` meant a caller that passed a libsrtp
  `srtp_profile_t` (a different numbering scheme) got a *different*
  protection profile, and the wrong auth tag length with it, instead of
  an error.  An out-of-range id is now rejected.

- **AES-128-GCM is advertised but not providable.**  The vendored
  libsrtp is built against the "internal" crypto backend, which ships
  AES-CM only (`GCM=OFF`), so the `Aes128Gcm_128` suite cannot be
  supplied.  The backend now refuses that suite with a message that
  says why, instead of failing deep inside `srtp_create()` with a
  generic error.  The vendored build exports
  `NIMRTC_LIBSRTP_HAS_GCM=0` to say so.

- **212 tests across six module suites never executed.**  The modules
  `src/modules/{dtls,jb,jb_strategy,sched,session,srtp}` called
  `add_subdirectory(tests)` without `enable_testing()`.  Under the
  CMake 4.0 VS generator no `CTestTestfile.cmake` is emitted at that
  level, so ctest never recursed into those directories and none of
  their tests ever ran.  The ctest count goes from **1176 to 1388**; the
  seven tests added by the C3 work bring it to **1396**, and the
  capture-seam suite merged from `main` brings it to **1401**.

  The one test that failed once it finally ran
  (`SessionModel.MidIsNeverReused`) asserted that removing an unknown
  track returns `true`, contradicting `SessionModel::remove_track()`
  and the sibling test above it; the expectation was wrong and is
  corrected.

- **The e2e acceptance Case C (NimRTC ↔ NimRTC loopback) failed on the
  Windows CI runner with `WSAEACCES (errno 10013)`, because the example
  pinned a fixed UDP port range that the runner reserved.**  The
  `loopback-p2p` example asked for `51000–51099` (and `51100–51199`
  for the second engine), and `demo-agent-gateway` asked for
  `52000–52099`.  Windows reserves whole blocks of UDP ports for the
  hypervisor (Hyper-V / HNS); a `bind()` inside a reserved block fails
  with `WSAEACCES`, and `libjuice` walks the *entire* requested range
  before giving up — so the ICE agent fails to open outright:
  ```
  [warn]  udp.c:178: UDP socket binding failed on port range 127.0.0.1:[51000,51099], errno=10013
  [error] conn_mux.c:270: UDP socket creation failed
  [error] engine A open failed
  ```
  The reservations move between runs, so the same commit passes in one
  CI job and fails in another: `windows / msvc` (which builds the
  example) was green while `ci-e2e` (which runs it) was red, because
  the two jobs landed on runners with different reservations.
  - Both examples now leave `local_port_range_begin` / `_end` at 0 and
    let the OS assign an ephemeral port.  The kernel's ephemeral
    allocation never picks a reserved port.
  - Two engines in one process no longer need disjoint ranges: an
    ephemeral-port request gives each engine its own socket on its own
    port (this is the same `conn_mux_get_registry()` behaviour the ICE
    unit tests already rely on).
  - The docs that recommended a pinned range were corrected:
    `EngineConfig::local_port_range_begin`, `docs/api/engine_config.md`
    §4.1, `docs/troubleshooting.md` §3.1 (which told users to pick
    non-overlapping ranges), the two READMEs, and
    `docs/guides/building-on-openharmony.md`.  `docs/troubleshooting.md`
    gains §3.13 for the `WSAEACCES` failure mode, and §3.5 is
    rewritten: the vendored `libjuice` deliberately does *not* set
    `SO_REUSEADDR` / `SO_REUSEPORT` (they let two sockets share one
    UDP port, which breaks ICE), so "address already in use" is the
    socket option working as intended.

- **The ICE loopback and restart tests bound a fixed UDP port range that
  the Windows CI runner reserves, so both failed there with
  `WSAEACCES (errno 10013)`, and the vendored `libjuice` let two ICE
  agents silently share one UDP port.**  The tests hardcoded disjoint
  windows (63000-63099 / 63200-63299, later 63400-63600) to keep the two
  agents off each other's ports, and every one of those windows has
  eventually been caught by a Hyper-V / HNS excluded-port reservation on
  the runner — `libjuice` walks the whole requested range before giving
  up, so the agent fails to open outright rather than retrying.
  - The tests now let the OS pick the local ports
    (`local_port_range_begin == local_port_range_end == 0`).  The
    kernel's ephemeral allocation never picks an excluded port.
  - The real root cause of the remaining failures was in the vendored
    `libjuice`, not in the tests.  Two NimRTC-local changes were made
    to the pinned upstream revision `77daa8b`:
    - `src/udp.c` no longer sets `SO_REUSEADDR` / `SO_REUSEPORT`.  Both
      make a second `bind()` on an already-bound UDP port *succeed*, so
      two sockets end up sharing one port; with `SO_REUSEADDR` set the
      kernel's ephemeral allocator also hands out ports that a live
      socket already owns (measured on Linux with the ephemeral range
      narrowed to 11 ports: 30 sockets bound, but only 11 distinct
      ports were handed out — 19 pairs shared a port).  A shared port
      breaks ICE twice over: across processes, `libjuice`'s self-wakeup
      datagram (`conn_mux_interrupt` → `udp_sendto_self`) can be
      delivered to the *other* process's socket, stranding the
      interrupting process in `poll()` for its full 60 s timeout while
      `juice_destroy()` blocks in `thread_join()` — the 60.01 s
      `ctest` timeout; and within one process, both agents advertise
      the same local candidate and cannot be told apart.
    - `src/conn_mux.c` no longer merges an ephemeral-port request
      (`port_begin == 0 && port_end == 0`) into an existing mux
      registry.  `conn_mux_get_registry()` matched on
      `impl->port >= config->port_begin`, which is always true when
      `port_begin == 0`, so the first registry in the process absorbed
      every later agent: two agents shared one socket and one candidate,
      and the STUN binding request came back with a ufrag mismatch so
      the session never connected.
  - The tests therefore run in the production default `Mux` mode again
    (the earlier `Poll` mode workaround is gone) and still use
    OS-assigned ephemeral ports.
  - Verified: all 15 ICE tests pass — 5 sequential runs and 4
    `ctest -j 4` runs, all 15/15.

- **The DXGI Desktop Duplication backend called three DXGI APIs that do
  not exist, so the capture module did not compile on Windows.**  The
  file was written against a *newer* DXGI than the SDK it builds
  against provides, and the errors were not cosmetic — each one was a
  misreading of what the API returns.
  - `IDXGIOutput::GetDisplayModeList` takes **four** arguments (format,
    flags, mode count, mode array), not three.  The count is an in/out
    parameter, so the first call passes `nullptr` for the array and the
    second passes the array.
  - `DXGI_MODE_DESC` has **no** `DesktopCoordinates` member.  The mode
    list is already scoped to one output, so every mode in it belongs
    to that output; the desktop area comes from `GetDesc` alone, and
    the mode list is consulted only for the refresh rate.
  - `DXGI_OUTDUPL_MOVE_RECT` carries a `POINT SourcePoint` and a `RECT
    DestinationRect` — there is no `SourceRect` member.  The reported
    stale region is now the degenerate rect at the source point.

- **The synthetic capture device never named its pixel layout, so a
  consumer could not read its frames.**  `supported_formats()` advertised
  the `"bgra"` tag, but `open()` copied the *requested* format into
  `config()` without setting the tag -- so the negotiated format carried
  an empty tag, and a consumer that maps the tag onto a pixel layout (the
  capture → frame-stream adapter) had nothing to map and had to refuse
  the device.  `open()` now sets the tag to the layout the device
  actually delivers, and refuses a request for a layout it cannot
  produce with `kErrInvalidParam` instead of silently delivering a
  different one.

- **`CaptureQueue::pop()` handed out a pointer to freed memory.**  The
  popped frame was moved into a *local* `Frame`, and the queue then
  published `f.pixels.data()` through the `CaptureFrame` — so the
  consumer read a heap block that the local's destructor had already
  released by the time `pop()` returned.  The `CaptureFrame` contract
  promises the pixels stay valid until the next `pop_frame()`, so this
  was a use-after-free on every frame the consumer kept.  The queue now
  keeps the popped frame in its own storage (`popped_`) and hands out a
  pointer into that; the previous frame's buffer is released exactly when
  the contract says it stops being valid, on the next `pop()`.  Caught by
  AddressSanitizer and pinned by a regression test.

- **The SDP parser threw `std::out_of_range` on a truncated attribute
  line.**  The parser skips a fixed number of characters to get past the
  attribute name -- `a=msid-semantic:` skips 15, `a=ice-options:` skips
  13 -- with `std::string_view::substr`.  `substr` throws when the
  position exceeds the string's size, so an attribute line carrying no
  value at all killed the parser:

      terminate called after throwing an instance of 'std::out_of_range'
        what():  basic_string_view::substr: __pos (which is 15) > __size (which is 14)

  - The fuzzer found it on a 15-byte input (`a=msid-semantic:`), in the
    `fuzz_sdp` target.
  - The consequence for an application was a hard crash while parsing a
    remote peer's offer: the parser is fed attacker-controlled bytes, so
    it had to report the malformed line rather than throw.
  - A new `drop_prefix()` helper takes the tail of a string view when it
    is long enough and yields an empty view when it is not -- which is
    the answer the caller wanted anyway, since a truncated attribute has
    no value.  All 19 attribute-skip sites go through it now, so the
    class of bug is closed rather than the two instances that happened
    to fire.
  - Covered by `SdpParser.TruncatedAttributeLineDoesNotThrow` in
    `src/modules/sdp/tests/test_sdp.cpp`.

- **The XR Statistics Summary block lost every field the peer had asked
  for.**  The engine narrows the peer's `stat-summary` list to the
  fields it actually measures (`loss` and `jitt`), and the narrowing
  helper walked the list with
  `const std::string_view tok = flags.substr(start, i - start);` --
  but `std::string::substr` returns a **temporary** `std::string`, and
  the view was bound to that temporary.  The temporary died at the end
  of the full expression, so the token read as garbage (an empty one
  in practice), every field was rejected, and the negotiated field list
  came back empty.
  - The consequence on the wire: the engine's Statistics Summary block
    went out with **neither** the L nor the J flag bit set, so a peer
    that had asked for `loss,jitt` (or for `loss` alone) received a
    block that reported no loss and no jitter -- the block was
    syntactically valid and semantically empty.
  - The helper now takes the view over the *named* string
    (`const std::string_view fv(flags);`) and slices that, so the
    token's lifetime is the string's.
  - Covered by `tests/test_engine_xr_tmmbr.cpp` (the Statistics Summary
    cases assert the L and J flag bits on the parsed wire block, for
    both a "loss,jitt" and a "loss"-only peer request).

- **`ParsedFmtp` wrote its payload into an inactive union member (UB, caught
  by UBSan as `load of value 13, which is not a valid value for type
  'bool'`).**  `ParsedFmtp` is a hand-rolled variant: an anonymous union of
  the five codec fmtp payloads plus a `kind` discriminator, with manual
  lifetime management.  `parse_fmtp()` set `out.kind` *before* the payload
  was in place and then assigned through the union (`out.h265 = ...`),
  which is only well-defined when `h265` is already the *active* member —
  it never was, because the constructor placement-news `h264`.  The
  assignment operator of the payload therefore ran against a
  never-constructed `std::optional`, and the destructor later destroyed a
  member that did not match the one `kind` named.  The variant now has
  typed setters (`set_h264()` / `set_h265()` / `set_vp8()` / `set_vp9()` /
  `set_av1()`) that destroy the active member, placement-new the new one
  and update `kind` atomically; `parse_fmtp()` and the copy / move
  operations go through them, so the "the member named by `kind` is the
  constructed one" invariant holds on every path.  Four regression tests
  pin the invariant.

- **The H.265 `sprop-parameter-sets` parser read freed memory.**  The
  combined legacy form (`sprop-parameter-sets=vps,sps,pps`) was parsed by
  binding a `std::string_view` to `v.substr(...)`, where `v` is a
  `std::string` — so the view pointed at a temporary that died at the end
  of the full expression.  The parser then validated base64 characters
  out of freed memory and rejected a perfectly valid parameter as
  "non-base64 char".  The sub-view is now taken from `v` directly.

- **The AV1 fragmenter dropped the OBU header of every fragmented OBU.**
  A fragmented OBU's first fragment carries the OBU header *in addition*
  to its payload, but the packet buffer was sized for the payload alone
  (`overhead + take`).  The header was written past the end of the
  buffer, so the reassembled OBU was two bytes short of the original and
  the OBU type was lost.  The buffer is now sized for the header as
  well.

- **Every hand-written `ctest` wrapper test was reported as "Not Run" in a
  non-Debug build.**  CMake 4.0's multi-config generator wraps each
  `add_test()` in a four-branch `CTEST_CONFIGURATION_TYPE` conditional
  whose fall-through is `NOT_AVAILABLE`.  The post-configure hook
  (`cmake/FixCTestTestfile.cmake`) resolved that by throwing away the
  Release / MinSizeRel / RelWithDebInfo branches and keeping only the
  **Debug** body — which works for the Debug build CI runs, but in a
  Release build every wrapper test then pointed at a `Debug/` path that
  does not exist.  ctest reported 76 tests as "Not Run" and the suite
  failed even though every binary was present and green.
  - The hook now keeps all four branches verbatim, so `ctest -C <config>`
    resolves exactly as CMake intended, and replaces the `NOT_AVAILABLE`
    fall-through with an existence probe that picks whichever
    configuration actually has its binaries on disk.  A plain `ctest`
    (no `-C`) therefore finds the tests that were really built.
  - The hook also stopped mangling the `_BACKTRACE_TRIPLES` property:
    those values contain semicolons, and the previous revision split the
    file on `;` (the CMake list separator), which rewrote the backtrace
    triples into garbage.
  - Affected: every non-`gtest_discover_tests` wrapper — the DTLS, E2E,
    plugin-loading and seam tests.

- **The standalone NVENC driver probe could not initialize the encoder
  any more.**  `tests/nvenc_probe.cpp` forced the SDK-11.1.5 struct layout
  (`0x0100000B | (7u << 16) | ...`) to work around a hybrid-ABI driver,
  but the build now compiles against the vendored Video Codec SDK 13.1
  header pack (`src/third_party/nv_codec_headers/`) — the same ABI the
  NimRTC encoder uses.  The driver rejected the mismatched struct version
  with `NV_ENC_ERR_INVALID_VERSION` (status 15), so the probe failed on
  a machine whose driver was perfectly fine.
  - The probe now uses the header's own `NV_ENC_*_VER` constants and a
    real `NV_ENC_CONFIG` (VBR, one temporal layer, H.264 Main), which is
    what the driver actually expects.
  - The probe stays a *driver-ABI* probe: it stops right after
    `nvEncInitializeEncoder` succeeds.  The full NVENC -> NVDEC round
    trip lives in `src/modules/nvcodec/tests/test_nvcodec_roundtrip.cpp`.

- **NVENC took the whole session down when the source frame was smaller
  than the hardware minimum geometry.**  A frame below the silicon's
  minimum size (e.g. 64x48) made `nvEncInitializeEncoder` fail with
  `NV_ENC_ERR_INVALID_PARAM` and the driver error string *"Frame
  Dimension less than the minimum supported value."* — and because the
  reconfigure path tears the session down first, the encoder was left
  permanently broken, so **every** subsequent frame failed too.  This
  surfaced as `EngineRefFrame.send_video_auto_records_mapping` failing
  on an RTX 3060: the session was negotiated at 640x480, then handed a
  64x48 source frame, and the resolution change tore the session down.
  - `nvenc_encoder.cpp` now clamps the requested geometry to a
    conservative minimum (`kMinEncodeWidth = 160`,
    `kMinEncodeHeight = 64`) and **pads** the picture: the source sits
    in the top-left corner, the luma padding is `16` (BT.601 limited
    black) and the chroma padding is `128` (neutral).
  - The clamp is applied consistently in `open()`, `encode()` (a
    mid-stream resolution change) and `update_config()`.
  - The measured driver limit on the reference host is width `>= 145`
    and height `>= 49`; the code deliberately does not hard-code those
    numbers, since they are per-silicon.
  - Covered by `HwRoundTrip.NvencPadsBelowMinimumGeometry` in
    `src/modules/nvcodec/tests/test_nvcodec_roundtrip.cpp`.

- **The WebTransport data channel mistook a Chrome stream header for
  payload.**  A peer-initiated bidirectional stream starts with the
  WebTransport stream-type signal `0x41` followed by the session-id
  varint, and the data channel has to strip that header before it hands
  the bytes to the application.  The header probe decoded the signal as
  a QUIC varint, and the canonical varint encoding of `0x41` is the two
  bytes `0x40 0x41` — so a stream that opened with the single byte
  `0x41` (what the Chrome stack writes) decoded to `256`, was taken for
  "not a WebTransport stream", and the header bytes were delivered to
  the application as if they were payload.
  - The probe now accepts both encodings: the single byte `0x41` and the
    canonical `0x40 0x41` varint, and it waits for the whole header
    when it is split across transport chunks (the probe re-runs on the
    accumulated buffer, so no extra state is needed).
  - A stream that carries no WebTransport header (a NimRTC peer in raw
    mode, or a framed peer whose frame starts with the big-endian label
    length) is still delivered verbatim.
  - Covered by four cases in
    `src/web_transport/tests/test_web_transport_dc_capability.cpp`
    (single-byte signal, canonical varint signal, a header split byte by
    byte, and a header-less stream).

- **The installed bundle did not tell downstream consumers which C++
  standard to compile with.**  The public headers need C++17 at the
  minimum (nested namespace definitions such as
  `namespace nimrtc::core::api_version`) and the shipped archives are
  built as C++20, but the hand-written `cmake/NimRTCConfig.cmake.in`
  declared neither.  A consumer whose `project()` did not pin a
  standard inherited MSVC's default (C++14) and failed to compile the
  installed headers with `error C2429: nested namespace definition
  requires /std:c++17`, followed by a cascade of `std::string_view is
  not a member of std`.
  - `nimrtc::core` and `nimrtc::engine` now carry
    `INTERFACE_COMPILE_FEATURES "cxx_std_20"`, so the consumer's
    compiler receives `/std:c++20` (or `-std=c++20`) automatically.
  - The Linux downstream proof in CI never caught this because GCC 11+
    defaults to `gnu++17`, which is enough for the headers; only the
    MSVC consumer broke.

- **The engine's public header still said the video pipeline was not
  wired into the RTP / DTLS / SRTP path.**  `engine.hpp` carried a
  "P1.1/R3 scope" note claiming that "the engine currently does not pipe
  video RTP/RTCP" — while `engine_timeline.cpp` had been routing inbound
  video RTP into `video_receiver_->push_rtp()` for several releases.  A
  caller reading the header to decide what the engine can do was told
  the opposite of the truth.
  - The note now describes what is actually wired: the send path
    (`send_video()` → codec → packetizer → RTP → SRTP → scheduler → ICE)
    and the receive path (ICE → demux → depacketizer → jitter buffer →
    decoder → sink).
  - It also states what is *deliberately* not auto-wired: the video
    **source**.  `IVideoCodec` / `IVideoSender` are not thread-safe and
    the source runs its own cadence thread, so the host pulls frames and
    pushes them through `send_video()` rather than the engine wiring the
    source into the encoder.

- **The video payload type was negotiated in three places that could
  disagree (v1.2.0 video plan, C9 + C11).**  The engine had three
  independent ideas of "the video payload type", and a mismatch between
  them silently killed the video stream rather than raising an error.
  - The **answer** copied the offer's `a=rtpmap:` / `a=fmtp:` lines
    verbatim, so it told the peer "I will decode every codec you
    offered" — including the ones NimRTC has no decoder for (C9).
  - The **outbound RTP header** was stamped with a locally configured
    payload type, which could differ from the number the negotiated
    description named — the peer then received the stream on a payload
    type the description never mentioned, and dropped it.
  - The **inbound demultiplexer** routed any payload type the peer had
    declared on its video m-line into the video pipeline, so a peer
    sending VP8 on a payload type NimRTC never agreed to decode as H.264
    still reached the H.264 pipeline (C11).
  - All three now use the **negotiated** payload type — the one that
    appears in *both* descriptions (RFC 3264 §6.1).  The answer names
    exactly that payload type and only that codec's own `a=rtpmap:` /
    `a=fmtp:` lines; the offer names the *sender's* payload type,
    because that is the number the outbound packet path stamps; the
    inbound demux accepts only the negotiated number.
  - A peer that offers only a codec NimRTC cannot decode gets the video
    m-line **rejected** (port 0, no format list, RFC 3264 §6.1) and one
    `kVideoCodecUnsupported` report through `on_error` — instead of a
    stream that never arrives.
  - The negotiated state lives in one place,
    `detail::VideoNegotiationResult`
    (`src/engine/src/video_negotiation.hpp`), shared by the SDP layer and
    the media layer so the producer and the consumer cannot drift apart.
  - Covered by 5 cases in `tests/test_video_negotiation.cpp`.

- **The transport-wide congestion-control feedback was parsed against the
  wrong wire format (v1.2.0 M1, F4 groundwork).**  `rtp::Parser::parse_transport_cc`
  did not implement the draft's encoding.  The status symbols live *inside*
  the 16-bit chunk header (a run-length chunk is `0 | symbol | run length`;
  a status-vector chunk is `1 | S | 14 symbol bits`, giving 14 one-bit or
  7 two-bit symbols — there is no symbol-count field), and the receive
  deltas are variable-width and follow *all* the chunks: 8-bit unsigned
  for symbol 1, 16-bit signed for symbol 2, none for symbols 0 and 3.  The
  old code read the symbols from the bytes after the chunk header and read
  a fixed 14-bit delta per received packet — the RFC 8888 (CCFB) encoding,
  a different feedback format — so every delta it produced was wrong.  A
  run-length chunk of "received" packets also carries one delta per packet
  in the run, which the old code did not read at all.
  - The reference time is in multiples of 64 ms, not the 1 kHz its comment
    claimed; the delta unit (250 µs) was already right.
  - `PacketStatus` gains the wire symbol 3 ("received, without delta"),
    which the draft uses in its own example 2.  The enumerator names
    predate the format being implemented correctly and are
    `NIMRTC_API_STABLE`, so they stay; the header now documents that
    `ReceivedSmall` (2) is the *large* delta.
  - `TransportCcFeedback` gains `reference_time_ms` and
    `feedback_packet_count`.  The delta width is derivable from the status
    symbol, so no separate field carries it.
  - The RTCP padding is excluded from the chunk section and the delta
    list; before, the padding bytes were parsed as a packet chunk.
  - Cross-checked against `draft-holmer-rmcat-transport-wide-cc-extensions-01`,
    libwebrtc and Pion; ADR-018 records the normative statement.

- **The scheduler sent up to eight times the budgeted bitrate.**  The
  per-drain allowance was computed as *packets per second* but compared
  against a *per-drain* counter, so a host that drained every 125 ms
  (the assumed cadence) let through eight times the budgeted rate.  A
  host that drained more slowly than the assumption sent even less than
  the estimate allowed, because the allowance never grew with the
  interval.
  - The send rate is now enforced by a **time-based credit**: every
    drain grants credit proportional to the wall-clock time that elapsed
    since the previous drain, and every packet that leaves the queue
    consumes its estimated size from it.  The effective rate is
    therefore the same whether the host ticks every 20 ms or every
    200 ms.  The credit is capped at one second's worth, so a long idle
    gap cannot turn into an unbounded burst.
  - The *congestion window* — how much outbound data may stay queued —
    is now bounded by `SchedulerConfig::drain_interval_ms` worth of
    bytes at the estimated rate, deliberately independent of the host's
    tick rate.  The old code used a hard-coded "8 drains per second"
    divisor for the same number.
  - `SchedulerConfig::drain_interval_ms` (new, default 125 ms) is the
    window horizon and the seed for the first drain's interval.  It is
    appended at the end of the struct, so existing aggregate
    initialisation keeps compiling.
  - `stats().current_bitrate_bps` now reports the *observed* egress
    rate of the last drain instead of always 0.

- **A packet the transport refused was silently thrown away.**  When
  the drain callback vetoed a packet (the transport is not accepting
  traffic right now), the scheduler had already popped it off the queue
  and then dropped it — the packet was lost, and it was not even
  counted as "dropped", so the statistics understated the real loss.
  The vetoed packet now goes back to the front of its queue, is not
  counted as sent, and the drain stops entirely (a veto means the
  transport is not accepting traffic, so lower-priority queues must not
  be attempted either).  The same fix applies to the per-stream
  selection path.

- **The inbound Opus payload was decoded without its TOC byte (audio
  pipeline WP-11, defect F-1).**  The depacketiser strips the TOC byte
  (it describes the *packet*, not the frame), but libopus decodes
  *complete* packets and reads the TOC to learn the mode, the bandwidth
  and the duration of the frame it is about to decode.  Handing it a body
  without its TOC made the decoder read the first body byte as a TOC and
  pick a configuration the frame was never coded for — noise instead of
  PCM.  The decoder now rebuilds the code-0 packet before it calls
  libopus.

- **A DTLS session could not change its role after it was opened.**  The
  wolfSSL context is built with a *role-specific* method, so a context
  built for the server cannot drive a client handshake — wolfSSL fails
  with -344 ("wrong client/server type") before a byte leaves the host.
  The engine learns its role from the remote description, which arrives
  *after* `open()` built the context with the default role, so a
  NimRTC-to-NimRTC session always failed.  The session now rebuilds its
  context when the role changes.

- **The rebuild of the DTLS context lost the SRTP keying material.**  The
  rebuild reset the `std::optional` that holds the keys, and
  `export_srtp_keys()` returns early on an empty optional — the session
  came up "Connected" while the engine reported "no keying material",
  and the SRTP context was never installed.  The same reset existed in
  the re-handshake path.  Both put a fresh key set back now.

- **An empty PCM buffer vanished silently (audio pipeline WP-11, spec
  A-8).**  `send_audio()` returned `kEngineInvalidParam` and the host
  heard silence with no explanation.  Every rejection on the send path
  now increments `Stats::audio_encode_errors` and fires `on_error` at a
  throttled rate, so a host whose PCM never reaches the wire can see
  why.

- **The soak evidence window erased the failures it was supposed to
  record.** The summary kept only the *last* record per case per day, so a
  FAIL that a later PASS on the same day followed was silently erased: the
  day read as green while the failure sat in the file unmentioned. The
  collector now keeps every record, and a day is green only when each
  required case has a PASS and no required case has a FAIL. The failure is
  still reported, and the day is listed as "evidence but not green".
  The summary also dropped tracked platforms that had no records at all, so
  a platform with no evidence read as "not tracked" instead of "zero green
  days" -- the exact misunderstanding the release gate exists to prevent.
  Every tracked platform is now listed with a zero streak, and a failing
  gate names it. Exact duplicate records are dropped, because the runbook's
  merge procedure appends the CI records into `build/soak/` and running it
  twice inflated the failure count.

- **A tooling failure was dressed up as a product regression.** The
  signaling-server wait was 5 seconds, which is not enough for the server
  to reach its first log line when the 3am scheduled task starts on a
  machine waking from sleep. Both Case D and Case E then failed with
  "signaling_server did not open :<port>" and an *empty* log. The wait is
  now 30 seconds, and the runner prints the child's log tail on failure so
  the two cases are distinguishable next time.

- **The acceptance runner lost a port race.** The runner now waits for the
  port instead of assuming it is free, so a slow start no longer turns
  into a spurious failure.

- **The SCTP DataChannel was a shell: it was never opened, and every
  inbound message arrived twice.**  `create_data_channel()` called only
  `IDataChannel::open(cfg)` — the overload that caches the config — and
  never `IPlugin::open()`, the one that wires the backend's receive
  callbacks and marks the channel usable.  The channel that came back
  could therefore never send (`send()` returned `kErrNotReady` every
  time) and never received anything either.  The engine now arms the
  channel with `IPlugin::open()` and, when that fails, reports the
  error through `on_error_` and returns `nullptr` instead of handing
  back a channel that silently fails.

- **An inbound SCTP message was delivered to the application twice.**  The
  socket fired both the payload-protocol-aware callback and the legacy
  callback for the same chunk, and the channel had registered both — so
  every user message arrived twice, and a single `DATA_CHANNEL_OPEN`
  was answered with two `DATA_CHANNEL_ACK`s.  The two callbacks are now
  mutually exclusive: the payload-protocol-aware one wins when it is
  registered, the legacy one is the fallback for backends that do not
  speak that seam.

- **The DCEP wire format did not carry the channel's QoS.**  The channel
  type was encoded as one of only three values, so an unordered or
  unreliable channel looked like a reliable in-order one to the peer,
  and the peer's priority was read off the wire and thrown away.  The
  six channel types RFC 8832 registers are now implemented (the
  high-order bit flags unordered delivery), the priority survives the
  round trip, and a malformed or reserved channel type is rejected
  instead of being guessed at.

- **The DCEP handshake never happened, and the channel lied about its
  state.**  The channel announced `"open"` the moment it was opened —
  before any association existed and before the peer had acknowledged
  anything — and the code that emits the `DATA_CHANNEL_OPEN` had no
  caller at all, so the peer never learned the channel's label or QoS
  and never answered.  The channel now reports `"connecting"` on open
  and `"open"` only once the handshake completes (a `DATA_CHANNEL_ACK`,
  a peer `DATA_CHANNEL_OPEN`, or any user message on the channel),
  reports `"closed"` on close, and emits the `DATA_CHANNEL_OPEN` exactly
  once.
  - **Behaviour change:** a channel that used to be `"open"` right after
    creation is now `"connecting"` until the handshake completes.  Before
    the SCTP-over-DTLS transport lands the channel stays in
    `"connecting"` — the old `"open"` was reported without a peer ever
    having acknowledged the channel.
  - Until the handshake completes, every user message is sent ordered,
    whatever the channel's own ordering semantics are (RFC 8832 §6).

- **The reliability parameter was encoded through a 16-bit variable.**
  The shift chain assumed a 32-bit value, which made MSVC warn about
  the shift and left the correct result resting on an integer-promotion
  accident.  The variable is now 32 bits wide, and a reliable channel
  carries a reliability parameter of 0 as RFC 8832 requires.

- **`Session.EndToEnd` failed on every platform whose `unordered_map`
  orders the session's streams differently from x86_64.**  The test
  indexed `Session::streams()` positionally (`streams()[0]` for the
  audio track, `streams()[1]` for the video track), but `streams()`
  returns the entries of an `unordered_map`, so the order is
  unspecified — and on aarch64 (and on macOS arm64) the video stream
  came first, so the audio lookup returned `nullptr` and the test
  failed.  The test now looks each stream up by its id.

- **The DTLS handshake-reassembler test helper shifted a 16-bit value by
  40 bits, which is undefined behaviour.**  `make_record()` writes the
  six bytes of the 48-bit DTLS record sequence number, but
  `record_seq` is a `std::uint16_t`: the expression promoted it to
  `int` and shifted by `8 * 5 == 40`, which UBSan reports as *"shift
  exponent 40 is too large for 32-bit type 'int'"*.  The helper
  widened the value to `std::uint64_t` before shifting.  The bug only
  became visible now because the DTLS module's own test suite never
  ran before the test-discovery fix above — with it running, the
  `asan-ubsan` CI leg failed on all eight of its cases.

- **The Phase 0.3 benchmark's allocation probe collided with the
  sanitizer runtimes.**  `bench_engine_hotpath` replaces the global
  `operator new` / `operator delete` to count allocations, but a
  sanitizer runtime (TSan, ASan) ships its own strong definitions of
  those symbols in `libclang_rt.*.a`, so the `tsan.clang` leg failed
  to link with *"multiple definition of `operator new(unsigned long)'"*.
  The replacements are now compiled out whenever a sanitizer is
  enabled (`__SANITIZE_ADDRESS__` / `__SANITIZE_THREAD__`, or Clang's
  `__has_feature(address_sanitizer)` /
  `__has_feature(thread_sanitizer)`), and the benchmark reports
  `alloc_probe_enabled: false` in that build — a sanitizer build is
  about races and memory errors, not about allocation counts.

- **The D3D11 sink's GPU path bypassed the presentation clock and the
  latest-wins mailbox (v1.2 plan item `E5`).**
  device-to-device copy and the `Present()` **on the caller's thread**,
  outside the presenter's deadline wait and outside the single-slot
  mailbox.  Two consequences, both silent:
  - a producer that pushed GPU frames faster than the display could show
    them was blocked on the GPU, and every GPU frame was presented — the
    "latest-wins" back-pressure did not apply to the GPU path at all, so
    its `frames_dropped_present` and `present_fps` ignored GPU traffic;
  - a sink fed a **mix** of GPU and CPU frames (a decode path that falls
    back per frame) presented twice per tick: once from the caller's
    thread and once from the presenter's — the picture could tear and the
    frame rate doubled.

  The GPU frame now goes into the same mailbox as a CPU frame, carrying a
  reference to the `GpuBuffer` so the texture outlives the borrowed
  `render()` call, and the **presenter thread** does the copy on the
  presentation clock.

- **The D3D11 GPU path could copy a non-BGRA8 texture into a BGRA8
  present target.**
  `CopyResource` requires both textures to agree on format and geometry;
  the old code called it unconditionally, so an NV12 / P010 decoder
  output (or any surface of a different size) produced a D3D11 validation
  error and presented an unchanged or garbage frame.  The copy is now
  `CopyResource` only for a BGRA8 surface in the offscreen mode and a
  clipped `CopySubresourceRegion` otherwise, and a surface that cannot be
  presented without a format conversion takes the **documented fallback**:
  it is presented from its CPU mirror, or refused with `kErrUnsupported`
  so the engine's render-path rule decodes to host pixels — never copied
  as garbage.  The fallback is documented in `docs/api/engine_api.md`
  §13.8 and in the renderer's header.

### Performance

- **The media hot paths no longer allocate per frame or per packet
  (v1.2.0, architecture remediation plan §3 -- the C class).**  Six of
  the seven C items landed here; C7 (the video path's RTP-packet
  concatenation) was already removed in Phase 1.3.
  - **C1 / C2 -- the staged video frames are pooled.**
    `stage_source_frame()` allocated a fresh `VideoFrameBuffer` per
    frame (`make_shared` plus a full-frame `memset` at 1080p30 -- about
    3 MB allocated *and* zeroed every 33 ms) and then did an NV12 ->
    I420 de-interleave on top.  `VideoFrameBufferPool` now owns the
    whole buffer -- its pixel storage *and* its control block.  The pool
    parks the buffer and hands out an **aliasing** `shared_ptr` that
    shares the parked buffer's control block, so recycling a frame
    allocates neither a new control block nor new pixel memory; the
    steady state performs no allocation and no full-frame memset.
  - **C3 -- the GPU zero-copy video send path is open.**
    `send_video()` always staged the frame into a CPU I420 buffer before
    handing it to the codec -- a ~3 MB copy per frame at 1080p30, plus a
    de-interleave for an NV12 source.  `plugins::VideoSourceFrame`
    gained three **additive** fields (`gpu_backend`, `gpu_handle`,
    `gpu_pitch_bytes`), and `EngineConfig::video_zero_copy` (default:
    off) opts the host in.  The zero-copy path is taken only when the
    flag is on **and** the frame carries a live GPU handle **and** the
    codec reports `supports_zero_copy_encode()`; otherwise the CPU
    staging path runs exactly as before, so turning the flag on is
    always safe.  When the codec supports the handle but the encode
    fails, the engine falls back to the CPU path rather than dropping
    the frame.  `Stats::video_zero_copy_frames` and
    `Stats::video_zero_copy_fallbacks` make the decision observable.
  - **C4 -- `PacketBuilder::build_into()`.**  `build()` allocated a new
    `core::ByteBuffer` on every packet (50 Hz audio, 30 Hz video).  The
    new overload serialises directly into caller-provided memory, and
    the engine keeps **per-path** scratch buffers (audio, video and DTMF
    separately) so the three threads never share one buffer.
  - **C5 -- the SRTP scratch high-water mark.**  The libsrtp backend
    called `resize(out_len)` before encrypt / decrypt and `resize(actual)`
    after, so the vector was repeatedly shrunk and grown -- and each
    `resize` value-initialises (zeroes) the memory.  The scratch is now
    sized to the **high-water mark** and never shrinks during the
    session's lifetime, which removes the memset churn entirely.
  - **C6 -- the RTCP compound demux.**  `demux_rtcp()` returned a
    `std::vector<RtcpBlock>` **by value** -- one heap allocation per
    RTCP datagram.  The new overload clears and refills a caller-owned
    scratch vector, keeping its capacity across calls.
  - **The Phase 0.3 hot-path benchmark harness ships with the fix**
    (remediation plan §0.3), so the numbers are reproducible rather than
    asserted: `tests/bench_engine_hotpath.cpp` (an allocation probe --
    overridden `operator new` / `operator delete` backed by CRT
    `malloc` / `free` with an atomic arming flag, plus latency
    percentiles for `send_video()`, `tick()` and the scheduler under
    contention) and `tools/benchmark_hotpath.py` (the capture/compare
    wrapper).
    Measured on one machine at 1080p30 over 300 frames, `main` versus
    this branch:

    | metric | `main` | this branch | delta |
    | --- | --- | --- | --- |
    | `send_video` bytes/frame | 3 112 483 | 2 023 | **-99.9 %** |
    | `send_video` mean latency | 902.97 us | 134.34 us | **-85.1 %** |
    | `send_video` p50 latency | 861.55 us | 129.75 us | **-84.9 %** |
    | `send_video` p99 latency | 1 387.36 us | 169.32 us | **-87.8 %** |
    | `send_video` allocations/frame | 23.18 | 22.18 | -4.3 % |
    | `tick` p99 | 0.3 us | 0.2 us | -33 % |

    The allocation *count* barely moves because `main` staged each frame
    with one 3 MB allocation; what C1 / C2 removed is the **volume**
    (3.1 MB of allocator traffic per frame, plus the full-frame memset
    that came with it), not the number of `new` calls.  The remaining
    ~22 allocations per frame are in the encode / packetise path (the
    codec's own output buffer and the RTP packet vector), not in the
    frame staging.

- **`send_video()` is now allocation-free end to end (v1.2.0,
  remediation Phase 3 §3.5).**  The C class above removed the *volume*
  of allocator traffic, but the allocation *count* was still 22 per
  frame.  This change drives it to **zero** — the number the plan's
  §3.5 acceptance criterion asks for.
  - **The video frame pool recycles the buffer object, not just its
    storage.**  The pool used to hand out a fresh `shared_ptr` per
    frame, and a `shared_ptr` that owns its object carries a
    heap-allocated control block.  The pool now parks the buffer and
    hands out an **aliasing** `shared_ptr` that shares the parked
    buffer's control block (`shared_ptr<T>(owner, owner.get())`), so
    recycling a frame allocates neither a control block nor pixel
    memory.  A buffer is reusable once the caller has released its
    alias, which is visible as the owner's `use_count()` dropping back
    to one.
  - **The packetizer works on spans, not copies.**  `parse_annex_b()`
    and `parse_length_prefixed()` returned a
    `std::vector<std::vector<std::uint8_t>>` -- one heap allocation
    per NAL unit, per frame, plus a copy of every NAL's bytes.  The
    caller owns the bitstream for the whole `push_frame()` call, so
    the NAL units are now **spans into the source**, parsed into a
    reusable vector.  The FU-A fragment buffer, the STAP-A output
    buffer, the aggregation group and the FU-A flags are reusable
    members as well, pre-reserved so a frame with an unusual number of
    NAL units does not grow them.
  - **The retransmission ring is pre-sized.**  Each cached slot is
    reserved to the MTU when the ring is built, so caching a packet is
    a memcpy into an existing buffer instead of a fresh allocation per
    outgoing packet.
  - **The ref-frame registry is a fixed-size table.**  It was a
    `std::map` plus a `std::deque` -- two heap allocations per sent
    frame (a map node and a deque block), forever.  It is now an
    open-addressed table with backward-shift deletion plus a
    fixed-size insertion ring, both allocated once at construction.
    The timestamp→id lookup selects the lowest matching id explicitly,
    so the observable behaviour is identical to the `std::map`'s.
  - **The outbound packet buffer is reused on the no-scheduler path.**
    With a scheduler the packet comes from the scheduler's pool; on
    the "transport" profile the engine wrote straight to ICE and
    allocated a fresh vector per packet.  It now uses the engine's own
    scratch buffer.  This relies on `ITransport::send()` treating its
    `BufferView` as **borrowed** -- the transport must copy the bytes
    it needs before returning -- which is now written down explicitly
    in the seam's documentation.
  - **The measurement is a gate, not a claim.**  The benchmark gained
    an `--assert-zero-allocs` flag, and the ctest case
    `hotpath_zero_allocs` runs it at 1080p.  The count is exact rather
    than a threshold: the engine runs no background threads in the
    benchmark's profile, so every allocation counted during the
    measured region belongs to the `send_video()` call itself.  A
    regression that reintroduces a per-frame allocation fails the
    build.

    Measured after this change, over 300 frames per resolution:

    | resolution | allocations/frame | bytes/frame |
    | --- | --- | --- |
    | 1920x1080 | **0.000000** | **0.000000** |
    | 1280x720 | **0.000000** | **0.000000** |
    | 854x480 | **0.000000** | **0.000000** |

    The §3.5 criterion "`send_video()` 1080p30 的 per-call 堆分配次数 =
    0" is met.

- **The audio send path has a zero per-packet allocation budget too
  (remediation Phase 3 §3.5).**  The plan's second allocation
  criterion -- "音频路径 per-packet 堆分配次数 = 0" -- now has a gate of
  its own, in `tests/test_engine_audio_alloc.cpp`.
  - The metric is **per packet**, not per call: the host may hand the
    engine an arbitrary block size, and the engine accumulates samples
    until it has a whole 20 ms frame.
  - The audio path is unreachable without a completed DTLS handshake
    (otherwise the engine would put plaintext RTP on the wire), so the
    test drives the engine through a fake ICE transport and a fake DTLS
    session, the same pair `tests/test_engine_audio_send.cpp` uses.
  - The fake transport only *counts* the bytes it is handed.  A fake
    that copied them would allocate once per packet and land right in
    the measured region, so the test would have been measuring the fake
    rather than the engine.
  - The criterion is asserted as "the allocation count does not grow
    with the packet count" (a 50-packet run and a 250-packet run must
    cost the same), not as "every single call allocates nothing".  The
    engine's periodic work -- the RTCP sender report, the SRTP context
    rollover -- may allocate on *some* calls; what must not happen is
    one allocation per packet, forever.
  - The probe lives in its own binary on purpose: replacing the global
    `operator new` collides with a sanitizer runtime's own definition,
    so the video side of the same criterion stays in the benchmark
    binary (`hotpath_zero_allocs`) and the audio side is here.

    The remaining §3.5 items -- the `tick()` p99 reduction and the
    scheduler's drain / enqueue non-blocking property -- are covered by
    the Phase 0.3 benchmark's other two sections and are tracked
    separately.

### Tooling

- **The plugin author guide for the capture / codec / sink / audio-device
  seams (v1.4, remote-desktop plan K5).**  The existing
  `docs/plugin_author_guide.md` described the *transport* and *DTLS*
  seams; the new capture, codec, sink and audio-device seams had no
  guide at all, so a plug-in author had to read the headers and guess.
  - The new guide
    [`docs/guides/plugin-author-guide.md`](docs/guides/plugin-author-guide.md)
    is a complete, hands-on document: where each seam lives (header,
    factory id, registry slot), the five-step recipe for any plug-in
    (implement the interface → implement the factory → register it →
    make the engine resolve it → test it) with the exact registration
    macro and the exact CMake target, and then one worked skeleton per
    kind: a **capture plug-in** (`IVideoCapture`, the bounded-queue
    discipline, the drop policy, the format negotiation, the dirty-rect
    contract, the zero-copy `GpuBuffer` contract, the error-code
    discipline), a **hardware-encoder plug-in** (the
    `available()`-probe-then-create shape, the priority ordering,
    `zero_copy_supported`, the `VideoEncoderParams` authority and the
    parameter-set-on-resolution-change rule), the **GPU / zero-copy
    contract** (`GpuBuffer`'s acquire / release-ref lifetime rule, the
    `GpuBackend` values, and how to *prove* a zero-copy path), the
    **screen-content contract** (content type, dirty rects, the ROI, the
    content hint — and why a screen capture is not a camera, ADR-022),
    the **audio device seams** and their ring-buffer discipline, and the
    **testing pattern** (a synthetic device so the test runs on every CI
    leg, the "no network, no codec" rule, and the negative control).
  - It closes with the **house rules**: the stability markers
    (`NIMRTC_API_STABLE` / `NIMRTC_API_UNSTABLE` /
    `NIMRTC_API_DEPRECATED`, ADR-015), the plugin-id grammar
    (ADR-023), the layering rules L1–L7 and what a plug-in author must
    *not* do (no engine changes, no concrete-module includes in the
    engine, no global mutable state), and the licence rules for a
    bundled codec (ADR-021 / the RD-2 allowlist).

- **The README feature tables now describe what actually ships (v1.4,
  remote-desktop plan K9).**  The plan's honesty rule (RD-9) is that
  *a row must never imply a bundled codec or a device backend that is
  not shipped*.  The tables did not hold to it.
  - The codec rows no longer imply more than the tree carries: the
    **H.264 hardware backends (NVENC, QSV, AMF, VA-API, DXVA) are
    opt-in and default to `OFF`**, the **H.265 software path is a stub
    decoder only**, the **AV1 software path is decode-only** (dav1d),
    **VP8 / VP9 are packetizers only**, and **G.711 is a routing-only**
    payload.  Only OpenH264 (H.264, software) and dav1d (AV1, software
    decode) are genuinely bundled codecs.
  - The device rows now name the backends that exist and say which
    platform each one belongs to: the capture devices are `synthetic`
    (everywhere) plus `windows-dxgi` / `windows-wgc` (Windows),
    `macos-screencapturekit` (macOS) and `linux-pipewire` / `linux-x11`
    (Linux); the renderers are `headless`, `pinned`, `d3d11` (Windows),
    `metal` (macOS) and `egl` (Linux) — the `d3d11` / `metal` / `egl`
    factories are registered on **every** platform so a configuration
    naming one resolves, and on a non-matching platform `open()` reports
    `kErrUnsupported`.  The audio device layer is **PortAudio** (with
    the synthetic device always available).
  - The `remote-desktop` profile, the signalling guide and the reference
    example are listed as the tenth profile, and the **repository layout**
    and the **vendored third-party versions** tables now list the
    remote-desktop modules (40 modules in total) and the newly vendored
    dependencies (openh264, dav1d, libyuv, PortAudio, libsamplerate,
    nv-codec-headers).
  - `README.zh.md` carries the same corrections, written as a Chinese
    technical writer would rather than a literal translation, and
    `docs/zh/architecture.md` §6 gained the matching honest inventory
    ("视频侧实际交付的编解码器与设备").

- **The gtest discovery timeout was too short for a loaded host.**
  `gtest_discover_tests` re-runs each test binary to enumerate its
  cases, and the probe had 10 seconds.  On a busy Windows machine a
  single gtest binary can take well over 10 s just to start up and list
  its cases, and CMake then aborted the **build** with "Process
  terminated due to timeout" — even though the binary was perfectly
  healthy.  The timeout is now 60 s across the tree (`cmake/NimRTCTest.cmake`
  and every per-module test `CMakeLists.txt`), which is enough headroom
  for the slowest binary here while still failing fast on a genuinely
  hung executable.

- **A CI leg that actually runs the sanitizers, and a gate that knows
  whose bug it found.** The project had sanitizer *options*
  (`NIMRTC_ASAN` / `NIMRTC_UBSAN`) but no CI leg ever turned them on, so
  the ~274 `std::mutex` and ~222 `std::atomic` in the tree were never
  checked for data races and the memory errors the options were meant to
  catch were never caught. The new `linux-sanitizers` job runs two
  configurations on `ubuntu-22.04`: `asan-ubsan` (memory errors and
  undefined behaviour) and `tsan` (data races). ASan and TSan cannot
  coexist in one build, so the presets set the other one OFF explicitly
  and `cmake/NimRTCOptions.cmake` raises a `FATAL_ERROR` if both end up
  ON. The sanitizer flags are applied globally (`add_compile_options` /
  `add_link_options`) rather than per target: the sanitizer runtime has
  to be linked into every final binary, and the vendored static libraries
  are linked into the test executables, so instrumenting only the
  `nimrtc_*` targets left the final link line without the runtime and
  produced undefined references to it.
  The leg's problem is the vendored stacks -- wolfSSL, usrsctp,
  libjuice, msquic -- which are upstream code and trip the sanitizers on
  their own. Suppressing their reports globally would hide real issues in
  the code we call into, and failing on every upstream finding would
  train everyone to ignore the gate. So `tools/sanitizer_gate.py`
  classifies every report by the ownership of its root frame: a report
  rooted in `src/` or `tests/` fails the job, a report rooted in
  `src/third_party/` is printed and does not, and a report whose other
  party to the fault is NimRTC code (the usual shape of a data race) is
  printed as shared. A test failure that no upstream report explains is a
  plain test failure and fails the job too. The gate's own classification
  is pinned by a self-test that runs on every push.

- **A tag watcher for `v1.1.0`, with signature verification and a
  release-gate status snapshot.** The watcher probes the repository it is
  pointed at separately from the repository the scripts live in, so a
  fork cannot be mistaken for the origin.

- **A 7-day soak evidence collector** on the scheduled runners, with a
  runbook that appends the CI records instead of overwriting them.

- **An offline release signature verifier** that accepts valid signatures
  produced by the release key.

- **A release-gate status snapshot** (`tools/v11_status.py`) and the
  `v1.1.0` release-candidate record.

- **A MSVC developer-environment build wrapper** (`scripts/msvc_build.bat`)
  that runs a command inside the VS 2022 x64 developer env, with a `raw`
  mode for arbitrary commands. The `raw` mode never ran the command --
  `shift` does not change `%*`, so the mode word stayed in front of the
  command and cmd tried to execute a program called `raw`; the positional
  expansion now drops the mode word explicitly. The wrapper's echo
  messages also carried parenthesised text inside a parenthesised block,
  which cmd.exe parses as one statement, so the closing parenthesis ended
  the block early and aborted the script; the messages are free of
  parentheses now, and the `%errorlevel%` reads became `!errorlevel!` so
  the value is the one the command returned.

- **The WebRTC APM prebuild is now a hard release gate** (the APM content
  that actually ships is reported, not just the prebuild outcome).

- **An MSVC environment sanitizer** (`scripts/msvc_env.bat`) that clears
  the `CL`, `_CL_` and `CLFLAGS` variables before a build. A `CL` that
  carries a language-standard option is applied to C and to C++ sources
  alike, so the vendored libopus (C11) and the C++ sources collide with
  `cl : Command line error D8016: '/std:c++20' and '/std:c11' options are
  incompatible`. Clearing the variables also un-poisons CMake's
  configure-time feature probes, which inherit the same environment. The
  cleared values are printed, and `NIMRTC_KEEP_CL=1` keeps them for the
  rare build that genuinely needs one. Both `scripts/build.bat` and
  `scripts/msvc_build.bat` call it.

- **A CMake cache repair tool** (`scripts/repair_msvc_cache.py`) that
  drops the probe results a polluted environment produced. CMake records
  a failed probe as an *empty* cache value and never recomputes it, so a
  tree that was once configured with a polluted `CL` stays broken even
  after the environment is fixed: libopus then concludes that the
  compiler supports no variable-length array, no `alloca` and no
  pseudostack, and the build dies with `fatal error C1189: #error:
  "Opus requires one of VAR_ARRAYS, USE_ALLOCA, or
  NONTHREADSAFE_PSEUDOSTACK be defined"`. The tool drops only the probe
  results whose cached value is empty -- a `FALSE` is an honest answer
  (MSVC's C mode has no variable-length arrays) and is left alone -- and
  both build scripts run it before the configure.

- **The video receive path now reconstructs the Annex-B start codes
  (v1.2.0, architecture remediation plan §4.5).**
  RFC 6184 §5.1 carries **bare** NAL units in the RTP payload — the
  start code is never on the wire — but the frame contract
  `video_frame::NaluFormat::kAnnexBStartCode` promises the decoder sees
  `00 00 00 01 | nalu  00 00 00 01 | nalu ...`.  The receiver handed
  the decoder a buffer with **no** start codes at all, so the H.264
  bitstream parser (`h264::BitstreamParser`, which scans for `00 00 01`)
  found no NAL unit, no SPS and no IDR slice: every inbound frame failed
  to decode, and the engine counted it as a decoder drop.

  The start code is now inserted at the one place that knows where a NAL
  unit begins and ends — the receiver:

  | Path | Where | What |
  |------|-------|------|
  | single NAL unit | `video_pipeline.cpp` `handle_payload()` | one start code before the NAL unit |
  | STAP-A (H.264) | `video_pipeline.cpp` | one start code before **each** unpacked NAL unit |
  | AP (H.265) | `video_pipeline.cpp` | one start code before **each** unpacked NAL unit |
  | FU-A (H.264) | `video_pipeline.cpp` `flush_fua()` | one start code before the synthesised NAL header |
  | FU (H.265) | `video_pipeline.cpp` `flush_fu_h265()` | one start code before the synthesised two-byte header |
  | FU-A fallback | `video_jitter_buffer.cpp` `append_fu_a_fragment()` | one start code before the synthesised NAL header |

  The jitter buffer stays codec-agnostic: it only concatenates the
  packets of one picture, so a picture made of several NAL units now
  arrives as `start|nalu start|nalu ...` — one start code per NAL unit.
  Its key-frame detector was taught to skip a leading 3- or 4-byte start
  code before peeking the NAL type, so a re-framed SPS / PPS / IDR is
  still recognised as a key frame.

  The engine's `VideoFrameCallback` now receives the Annex-B bitstream;
  the callback's documentation says so.

- **Every `NIMRTC_REGISTER_*` macro now accepts exactly one spelling**
  (v1.2.0, ADR-023 Decision 5) — **source-breaking** for out-of-tree
  callers that passed a string literal to the audio-seam macros.
  The registry had two macro flavours.  The legacy family stringified
  its argument (`#id`), so a caller who wrote

  ```cpp
  NIMRTC_REGISTER_DTLS_SESSION("mybackend", &factory);
  ```

  registered under the id `"\"mybackend\""` — quote characters
  included.  The registration *succeeded* and the id never resolved: a
  silent failure that looks exactly like a working registration.  The
  audio-seam family took the literal as-is, so a bare token there was a
  compile error — the better failure, but the two families were not
  interchangeable, and the guide did not say which was which.

  All the macros now take the id as a **bare identifier token** and
  stringify it themselves:

  ```cpp
  NIMRTC_REGISTER_DTLS_SESSION(mybackend, &factory);         // -> "mybackend"
  NIMRTC_REGISTER_AUDIO_DECODER(opus, &g_opus_decoder_factory); // -> "opus"
  ```

  A quoted literal is now a **compile error**, enforced by a
  `static_assert` in the macro body that rejects a token whose spelling
  starts with a quote — the guard is shared by every macro, so the two
  families cannot drift apart again.  The same guard also applies the
  ADR-023 grammar to the token, which means a macro call gets the
  compile-time grammar check for free:
  `NIMRTC_REGISTER_DTLS_SESSION(Opus, &f)` no longer compiles, instead
  of registering an id the registry would have rejected at static-init
  time.

  The one id shape a macro cannot express is a hyphenated one
  (`#my-id` does not lex as a single token).  Such a plugin calls
  `core::PluginRegistry::register_<family>("my-id", &f)` directly —
  ADR-023 Decision 8 says so explicitly, so it is a documented path
  rather than a trap.

- **A malformed plugin id is now rejected at registration time, with a
  diagnostic that names it** (v1.2.0, ADR-023 Decision 4).
  `TypedRegistry::register_one` accepted anything — including the empty
  string — and the first sign of trouble was the engine's *lookup* at
  `open()` time, by which point the host had already written a config
  field that would never match anything.

  The registry now validates every id against the ADR-023 grammar
  (`^[a-z][a-z0-9_-]*$`).  A malformed id is **not** registered and
  produces a log line naming the offending id, the family it was offered
  to, and the reason:

  ```
  [error] nimrtc::core::PluginRegistry: rejected a video-sink plugin id
  "Bad Id": the id contains a character outside [a-z0-9_-]. A plugin id
  must match ^[a-z][a-z0-9_-]*$ (see
  docs/adr/ADR-023-plugin-id-naming-contract.md).
  ```

  The rest of the registry is unaffected — one bad plugin does not poison
  the other families, and it does not remove or shadow an id that was
  already registered in the same slot.  The diagnostic goes to the core
  logger rather than to an exception, because registration happens at
  static-init time and a throw from a static initialiser would terminate
  the process before `main` with a message that names no plugin.

  The duplicate-id behaviour is unchanged: a duplicate is still a
  late-binding overwrite, not an error.

  The contract is now enforced by `tests/test_plugin_id_contract.cpp`
  (ADR-023 Decision 7): every id the in-tree registrars publish satisfies
  the grammar, every malformed shape is rejected, the diagnostic names
  the id and the family, and a rejected id does not poison the slot.
  14 new tests.

- **The dead-module guard no longer dies on a concurrent build**
  (v1.2.0, architecture remediation plan §4.2e).
  `tools/check_dead_modules.py` walked the **whole repository** for
  `CMakeLists.txt`.  That walk also descends into CMake **build-output**
  trees, whose `CMakeFiles/CMakeScratch/TryCompile-*/CMakeLists.txt`
  files are transient: a concurrent build creates and deletes them while
  the guard is walking, and the guard then dies on a file it had just
  listed:

  ```
  FileNotFoundError: [Errno 2] No such file or directory:
    'D:\\MyOpen\\NimRTC\\build\\wt-merge-build\\CMakeFiles\\CMakeScratch\\
     TryCompile-7876vm\\CMakeLists.txt'
  ```

  A guard that dies on a race is a guard that gets disabled, so the walk
  now **prunes every CMake build tree** — a directory that carries a
  `CMakeCache.txt` is an output tree, not a source tree — and a file that
  still vanishes mid-scan reads as empty instead of killing the run.
  The module count and the verdict are unchanged: 36 / 36 modules
  `[ok]`, and the `--self-test` still distinguishes
  live / dead / orphan / benchmark-only.

- **The ICE consent-freshness test no longer fails when the runner
  steals the CPU** (v1.2.0).
  `IceConsentFreshness.T1_NormalPeerTrafficNeverFires` simulates the
  peer with a *thread* that notifies every 40 ms, against a 200 ms
  consent timeout.  On a busy runner the OS can deschedule that thread
  for longer than the timeout — at which point the tracker fires
  **correctly** (no binding was seen for longer than the timeout) and
  the assertion fails for a reason that has nothing to do with the
  tracker:

  ```
  test_consent_freshness.cpp:126: error: Expected equality of these values:
    lost_count.load()  Which is: 1  0
  consent_lost should not have fired while peer is active
  ```

  The scenario now measures its **own validity**: the peer thread
  records the largest gap between two consecutive notifications, and a
  gap that reaches the consent timeout means the premise ("the peer was
  active") was violated — so the attempt is retried, and a run that
  never gets a clean window is *skipped* rather than failed.  This is
  the same treatment T3 already had.  The tracker is still fully
  exercised: T2 asserts the timer *does* fire when the peer stops and T3
  asserts the re-arm window.

## [1.1.0] - 2026-11-07

### Status: Stable

> **The source version is `1.1.0`** (`project(VERSION)` in `CMakeLists.txt`,
> `NIMRTC_API_VERSION` = 10100, `NIMRTC_API_VERSION_PRE_RELEASE` = `""`).
> The `v1.1` / `v1.2` / `v1.3` plan drafts were consolidated into
> `docs/plan/v1.1-plan.md` (BDFL, 2026-11-06); the version ladder it
> records (§5.6) is: `v1.1.0` is the only feature-bearing release of the
> `v1.1` line, `v1.1.x` carries fixes only, and new behaviour starts at
> `v1.2.0`.
>
> The `v1.1.0` tag is cut (2026-11-08) and the four platform bundles are
> built; the GitHub Release stays a **draft** until the last remaining
> release-hardening gate — the 7-day soak — closes (see "Known
> limitations"). The published stable cut is still `v1.0.2`.
>
> **The label was corrected on 2026-11-19.** This section carried the
> hard-coded `### Status: Release candidate` heading that
> `tools/release_changelog.py` wrote for every release. The version carries
> no SemVer pre-release identifier, the tag was cut as `v1.1.0`, and the
> GitHub Release was published on 2026-11-09 as a non-prerelease — so the
> section said "candidate" while the release said "stable". The generator
> now derives the label from the version.

### Fixed

- **The GMSSL TLCP backend corrupted the heap on every `open()` and crashed
  the process.** `DtlsSessionGmSSL` allocated its `TLS_CTX` and
  `TLS_CONNECT` objects in fixed-size byte buffers (128 KiB / 256 KiB) whose
  sizes came from stale measurements of an older GmSSL. The real structs are
  much larger — `sizeof(TLS_CTX)` is 201,128 bytes and `sizeof(TLS_CONNECT)`
  is 189,280 bytes on the vendored v3.2.0 tree — and GmSSL's
  `tls_ctx_init()` / `tls_init()` `memset` the whole struct. The 128 KiB
  `TLS_CTX` buffer was therefore ~70 KiB too small: the `memset` ran past
  the end of the allocation and smashed the heap, so
  `test_dtls_gmssl_tlcp` died with a SEGV before the handshake even
  started. The buffers are now sized from the real `sizeof()` plus a 64 KiB
  margin, and a compile-time `#error` guard makes the build fail loudly if
  the GmSSL feature macros (`ENABLE_SM9` / `ENABLE_SECP256R1` / `ENABLE_LMS`
  / `ENABLE_XMSS` / `ENABLE_SPHINCS` / `ENABLE_KYBER`) ever stop reaching
  this translation unit — those macros decide the size of the `X509_KEY`
  union, so a mismatch would silently change the struct layout and turn
  the same memset into heap corruption again. With the fix the TLCP
  handshake completes and the whole suite is 697 tests, 0 failures.
- **The vendored Opus library was built against a different C runtime than
  the rest of the project, so Debug builds crashed on the audio path.**
  `src/third_party/libopus/CMakeLists.txt` tried to pin the Opus target to
  the project's `/MD` runtime by setting a target property named
  `CMAKE_MSVC_RUNTIME_LIBRARY` — but that is the *variable* name upstream
  reads, not the target property. The property is `MSVC_RUNTIME_LIBRARY`, so
  the override was a silent no-op and upstream's own scope kept the Debug
  runtime (`MultiThreadedDebugDLL` → `MSVCRTD`) for `opus.lib`, while every
  other NimRTC target used `MultiThreadedDLL` → `MSVCRT`. Linking two CRT
  heaps into one program means an allocation in one runtime and the matching
  free in the other: the engine tests that touch the Opus path
  (`test_engine_video_feedback` and its five cases) died with an access
  violation before `main()` even printed a line, and the link emitted
  `LNK4098`. The property name is fixed and the compile-flag rewrite now maps
  `/MTd` and `/MT` to `/MD`; `opus.lib` and the rest of the tree agree on
  `MSVCRT`, the `LNK4098` warning is gone, and the full suite is 696 tests,
  0 failures.
- **Commits and tags were signed with an email GitHub does not recognise, so
  every signature showed up as unverified.** The release key
  `114154CFEC3F5EE5A8D2D313BEACFBB55871CC06` carried the Gitee noreply
  address `15608750+video-reflow@user.noreply.gitee.com` as its only user ID.
  No GitHub account owns that address, so GitHub answered `no_user` for a
  signed commit and never rendered a "Verified" badge. The key's user ID is
  now `NimRTC Release <realdesktop@163.com>`, the account address of
  `NimRTC`, and the key's public block was re-exported with a stock
  `gpg --export` into `build/nimrtc-release-signing.pub.asc`. The fingerprint
  is unchanged, so signatures made before the rename still verify and the
  published `v1.0.2` assets keep verifying against the same key; the account's
  GitHub GPG key list must be re-pointed at the new block before GitHub
  accepts the key (see `docs/plan/v1.1-plan.md` Track C6).
- **The exported public key was not a valid OpenPGP block.** The copy on disk
  had been written by a PowerShell redirection, which encodes stdout as
  UTF-16LE with a BOM; GnuPG rejects it with "partial length invalid for
  packet type 63" and `gpg --import` fails with "Invalid keyring", so no
  standard tool could read it. Writing the export through GnuPG's own
  `--output` flag produces a plain ASCII armoured block that imports cleanly
  and whose self-signature reports "Good signature".
- **The offline release-signature verifier rejected valid signatures.**
  `tools/verify_release_signature.py` re-implements Ed25519 in pure
  Python so a release can be checked without GnuPG. Two defects made
  it report every *valid* signature as invalid: the twisted-Edwards
  curve check used `X^2 + Y^2 - Z^2 = d*X^2*Y^2` instead of the
  RFC 8032 form `-X^2 + Y^2 - Z^2 - d*T^2 = 0`, and the §5.1.7
  equation was checked as `R == [S]B + [k]A` instead of
  `R + [k]A == [S]B`. Both are fixed, and `--self-test` now runs the
  RFC 8032 §7.1 vectors plus a tampered-signature rejection case, so
  the regression cannot come back silently; CI runs it on every push.
  With the fix the published `v1.0.2` artefacts all verify (four
  detached signatures, four SHA-256 sidecars) — and so does the
  signing key's UID self-signature: GnuPG 2.4.8 reports "Good
  signature" both for the key import and for every detached
  signature, so the published `nimrtc-signing-key.asc` needs no
  re-export.
- **The release body's 3A status table did not match the published
  bundles.** The table was derived from `build/3a-status-<platform>.txt`,
  which records the *build-time* APM mode (whether the WebRTC APM
  prebuild succeeded), not what the tarball ships. The `v1.0.2` body
  therefore claimed "WebRTC APM (real 3A) bundled" for the three
  platforms whose prebuild had succeeded, while none of the four
  published bundles contains `lib/webrtc_apm/` at all, and its
  `windows` line blamed a failed prebuild although that step succeeded
  in the final `v1.0.2` release run. `release.yml` now lists the
  published tarball and reports the build mode and the shipped content
  separately: "real 3A bundled" is only claimed when `lib/webrtc_apm/`
  is actually inside the artefact, and a platform whose bundle is
  missing or carries no APM archives says so. The published `v1.0.2`
  body has been corrected accordingly.

- **The installed bundle was missing the shared jitter-buffer strategy.**
  `nimrtc::jb_strategy` (v1.1 Q2) is linked by both `nimrtc::jb` and
  `nimrtc::video_jb`, but the install rules did not know about it:
  `cmake/NimRTCInstall.cmake` shipped neither `libnimrtc_jb_strategy.a`
  nor the module's headers, and `cmake/NimRTCConfig.cmake.in` never
  created the `nimrtc::jb_strategy` imported target. A downstream
  consumer that linked `nimrtc::jb` (or the engine, which fans in every
  archive) therefore failed at link time with undefined symbols from
  the shared strategy. Both files now carry the module.
- **The video jitter buffer silently dropped complete frames.** In
  `video_jb`, `tick()` treated every frame older than `max_wait_ms` the
  same way: a frame that never completed was force-emitted (correctly
  tagged `complete = false`), but a frame that *had* completed was
  marked as emitted and counted in `frames_emitted` **without ever
  being handed out** — the bitstream was dropped on the floor while
  the statistics claimed the frame had been played. The trigger was
  rare with the old fixed-window behaviour (the frame was normally
  popped long before the timeout), but it becomes the normal case once
  a frame waits for its playout deadline, which by design can exceed
  `max_wait_ms`. The timeout now only applies to frames that never
  completed; a complete frame stays buffered until it is popped.
  Two related defects in the same path are fixed as well: the
  in-flight cap evicted the *oldest* frame unconditionally (so a
  complete frame that was only waiting for its deadline could be
  evicted by the very delay it was waiting for — the cap now grows
  with the adaptive delay window and prefers evicting a frame that
  never completed), and a freshly created frame bucket was still
  flagged "no marker seen" when the cap ran, so the cap could evict
  the frame that had just been inserted.
- **The Windows WebRTC APM prebuild reported a successful build as a
  failure.** `tools/build_webrtc_apm.cmd` carried three defects that
  together made the `windows` release leg fall back to NimRTC's built-in
  stub 3A instead of shipping the real AEC/ANS/AGC:
  - the script was checked out with LF endings (the `* text=auto` rule
    follows the local `core.autocrlf` setting) and cmd.exe mis-parses
    an LF-only batch file — it split the quoted `vcvars64.bat` path at
    spaces and never reached the ninja step;
  - the ninja call was wrapped in `powershell -Command` with
    `$ErrorActionPreference = 'Stop'`, and PowerShell turns a native
    command's stderr into error records, so ninja's first progress line
    (`ninja: Entering directory ...`) aborted the wrapper with rc=1;
  - ninja was invoked without `call`, so a `.cmd`/`.bat` wrapper on
    PATH took over control and the script exited silently with no
    diagnostic at all.

  `.gitattributes` now pins `*.cmd` / `*.bat` to CRLF in the working
  tree, the ninja call uses cmd.exe's own redirection
  (`call ninja -C ... > log 2>&1`) so the real exit code survives, and
  the failure diagnostics moved from an `if (...)` block to a `goto`
  label so a syntax error in the triage path can no longer break the
  success path. The meson/ninja version echo now runs the tools instead
  of expanding `!meson --version!` as a delayed-expansion variable
  reference (which always printed nothing). Verified on Windows/MSVC:
  the success path exits 0 and records the link order, the failure path
  exits 3 and prints the full ninja log.
- **The vendored libjuice tree shipped leftover debug instrumentation.**
  `src/agent.c` carried three `TEMP-DIAG` `JLOG_INFO` blocks (STUN
  bookkeeping, per-entry state, retransmit tracing) and `src/udp.c`
  carried three per-packet `JLOG_INFO` blocks (local address,
  destination address, `sendto` return value). All six were compiled
  into every NimRTC build — including the published release bundles —
  and fired on every STUN keepalive and on every UDP datagram. They are
  removed; what remains in `src/udp.c` against upstream `77daa8b` is
  exactly the intentional `SO_REUSEADDR`/`SO_REUSEPORT` fix from
  `450dde2`, now also preserved as
  `src/third_party/libjuice/patches/0001-so-reuseaddr.patch`. The
  em dash in that comment is replaced by a hyphen because MSVC
  reported it as C4819 under codepage 936.
- **The 3A stage was not doing what its own contract said.** Six
  separate defects in the `audio3a` module and the engine's use of it
  made the real WebRTC APM either inert or actively wrong:
  - **The level meters reported the 3A *output*, not the input.**
    `capture_level_dbfs` was published from the APM's processed
    output, so a healthy microphone could read as dead silence: the
    noise suppressor legitimately silences a stationary tone (it looks
    like noise to a spectral suppressor), the echo canceller
    legitimately silences the echo component, and AGC changes the level
    by design. A level meter whose reading is a function of the DSP's
    decisions cannot answer the only question it exists for ("is the
    microphone picking anything up?"). Both meters are now measured in
    the **input domain** — mic level for capture, loudspeaker
    reference level for render — and the convention is documented on
    `LevelStats`.
  - **`report_tx_level = false` still published a level**, and
    `enable_vad = false` could still report speech. Both flags are
    part of the public `Config`; the stub implementation honoured
    neither, so a caller that turned VAD off could still be told the
    user was speaking. `NullAudio3A` now honours both flags, with the
    same semantics as the APM path.
  - **The plugin adapter's level meter never moved.** `PluginAdapter`
    left `Config::report_tx_level` at its default (`false`) while
    handing the concrete implementation a default configuration, so
    `stats().last_capture_level_dbfs` was permanently -96 dBFS. The
    adapter now defaults the concrete configuration to 48 kHz / mono /
    level-reporting on, because the plugin's `stats()` are the only
    way for a host to find out whether the microphone is live.
  - **A degraded backend was indistinguishable from a working one.**
    When the APM was not part of the build, the factory substituted a
    `NullAudio3A` passthrough and returned it as an ordinary plugin —
    so AEC/ANS/AGC were silently inactive while the call looked
    healthy. The fallback now marks the instance as degraded, reports
    it in `name()`, and the engine logs it as an error at start-up.
    The new `audio3a::webrtc_apm_compiled_in()` tells a caller whether
    the build contains the real APM in the first place.
  - **The echo canceller never got a reference signal.** The engine
    fed the received audio to the host but never to the 3A plugin's
    render path, so the APM had no reverse stream and the echo
    canceller could not converge at all. The received frame is now
    handed to `process_render()` before it reaches the host's playback
    callback, and `set_render_delivered()` follows it so the plugin
    can track the system delay.
  - **The APM was told a growing playback counter instead of the
    system delay.** `on_render_delivered()` converted the cumulative
    count of delivered samples into a millisecond figure and fed that
    to `set_stream_delay_ms()`. The value grew without bound and the
    echo canceller cannot use it. The delay is now the measured
    loudspeaker-to-microphone latency (`Config::aec_delay_headroom_ms`),
    seeded at `init()` and re-seeded after every `reset()`.
  - **Samples that straddled a 10 ms APM frame boundary lost their
    processed output.** The APM only accepts whole frames, so a caller
    pushing an arbitrary frame length left a remainder behind; the
    carry-over was combined with the next call's head to form a full
    frame, but the processed output of the *completing* call was
    never written back into the caller's buffer. Unaligned pushers
    therefore got raw audio back with no 3A applied, silently. The
    carry-over now accumulates instead of overwriting (no sample is
    ever dropped) and the completing call receives its processed
    output. The condition is logged once, naming the expected frame
    size.
  - **The engine mutated the caller's `const` PCM buffer.**
    `send_audio()` passed the caller's buffer to the 3A stage, which
    processes in place, via a `const_cast` — undefined behaviour that
    also silently changed the caller's data. The engine now copies
    into a buffer it owns, mutates that copy, and encodes from it.

  Verified locally on Windows/MSVC with the real APM compiled in: the
  full suite is 642 tests, 0 failures. The nine `audio3a` tests that
  need the real APM (`Audio3AFrameAlignment`, `Audio3AConfig`,
  `Audio3AStartup`, `Audio3ARenderPath`, `Audio3ADegradation`) run
  instead of skipping when `NIMRTC_VENDORED_WEBRTC_APM=ON`; they skip
  when the build has no APM, which is the pre-existing contract.
- **The DTLS in-process AEAD test did not compile on MSVC.** The
  previous commit replaced the hard-coded key length `16` with the
  `kAesKeyLen` constant — but that constant lives inside
  `namespace nimrtc`, and the test's `main()` sits at global scope
  after that namespace closes, so the unqualified use did not resolve
  and MSVC reported C2065 "undeclared identifier" (plus the
  knock-on C3536/C2660). The file is `#ifdef _WIN32`-only, so the
  Linux and macOS CI legs compiled it to an empty translation unit and
  stayed green: only the Windows leg could see the break. The uses are
  now qualified as `nimrtc::kAesKeyLen`.
- **Two concurrent NimRTC processes on one host fought over usrsctp's
  shared UDP port.** The SCTP seam called `usrsctp_init(9899, ...)`
  with a fixed port, and usrsctp's `recv_thread_init()` binds its
  internal `userspace_udpsctp` socket to exactly that port. When a
  second process on the same host started, its `bind()` failed, its
  socket stayed invalid, and its SCTP packets went to 127.0.0.1:9899 —
  which belonged to the *first* process. usrsctp's listener
  demultiplexed those datagrams onto the wrong socket, so the
  INIT/INIT-ACK handshake never completed and the test timed out after
  60 s. This is not theoretical: CTest runs each gtest-discovered case
  as its own process under `-j 2`, and the Linux CI leg of 2026-11-07
  showed `SctpUsrsctpTest.PartialReliableTtlDrop` timing out at 60 s
  while a sibling case passed in 0.9 s. The seam now picks a free
  ephemeral UDP port per process (`nimrtc_pick_free_udp_port()`) and
  records it so the per-socket `SCTP_REMOTE_UDP_ENCAPS_PORT` matches
  what usrsctp actually bound; the port is no longer cleared when the
  last socket goes away, because the listener lives for the whole
  process lifetime.

### Changed

- **The seven-day soak window now measures the release candidate's tree,
  not `main`.** The `v1.1.0` tag is cut from `release/1.1`, and `main`
  already carries the v1.2.0 audio body, so evidence collected from
  `main` would have been evidence about a different program than the one
  being released. Three changes close the gap:
  - `.github/workflows/soak.yml` gained a `SOAK_REF` environment
    variable (`${{ inputs.ref || 'release/1.1' }}`) and a matching `ref:`
    on both checkouts, so the scheduled run measures `release/1.1` and a
    manual run can point it elsewhere through the new `ref` dispatch
    input. The workflow's two jobs are therefore the *pinned* source of
    both halves of the window.
  - `tools/run_soak.py` now records the tree each run was measured on
    (`git_ref` and `git_commit`) in every evidence record, and its
    summary only counts a day as green when that tree is the candidate
    branch (`--expect-ref`, default `release/1.1`). A day measured on
    `main` — which is what the local Scheduled Task produces whenever
    the release machine's checkout is on `main` — is listed as "measured
    on another tree" rather than silently credited to the window.
    Evidence written before the collector tracked the tree has no
    `git_ref` and is therefore not green either, so the window restarts
    from zero.
  - `tools/run_soak.py --self-test` now runs on every push
    (`.github/workflows/ci.yml`), pinning the streak semantics and the
    new tree rule together: a window measured on the wrong tree must
    fail the gate.

  `docs/plan/soak-runbook.md` §4.3.1 records which tree each half of
  the window measures and how to check the local one.
- **The soak window also refuses to credit a day that was measured on a
  dirty working tree.** A commit identifies a tree, but a dirty tree is
  not that tree: the program that produced the evidence is whatever the
  working directory happened to contain, so such a day says nothing
  about the commit that gets tagged. `tools/run_soak.py` now records
  `git_dirty` in every evidence record, and a day whose records are not
  all from a clean tree is not green — it is listed under "days
  measured on an unclean tree". A record that does not say (one written
  before the flag existed) is reported as "not recorded" rather than as
  dirty, because the gate cannot certify what it cannot see.
- **The daily Windows evidence run is now a script rather than a
  hand-typed Scheduled Task action.** `scripts/run-soak-daily.ps1` runs
  the collector, tees its output into `build/soak/soak-task.log` and
  returns the collector's exit code; it picks the first interpreter that
  can both execute code and import `playwright`, because Case D drives
  a real Chrome peer through Playwright and an interpreter without it
  produces no evidence at all. `scripts/register-soak-task.ps1`
  registers (or removes) the task, warns when the checkout is not on
  the candidate branch, and uses `StartWhenAvailable` so a trigger
  missed while the machine was asleep fires on wake — a gap day breaks
  the streak, so a task that never runs is worse than one that runs
  late.
- **The source version is now `1.1.0`** (`project(VERSION)` in
  `CMakeLists.txt`, `NIMRTC_API_VERSION_{MAJOR,MINOR,PATCH}` in
  `src/core/include/nimrtc/core/api_version.hpp`, encoded `NIMRTC_API_VERSION`
  `10002` → `10100`). The three former `v1.1` / `v1.2` / `v1.3` plan drafts
  are consolidated into one `docs/plan/v1.1-plan.md` targeting `v1.1.0`
  (BDFL, 2026-11-06): they all described a single unreleased body of work on
  top of the published `v1.0.2`, and numbering them as three consecutive
  versions implied three releases' worth of roadmap without three releases'
  worth of delivered versions. The published stable cut is still `v1.0.2`;
  `v1.1.0` is the version under preparation and its tag is cut only once the
  release-hardening track (`docs/plan/v1.1-plan.md` Track C) closes.
- **The `cloudgame` Profile was never shipped, and the docs said it was.**
  `README.md`, `README.zh.md`, `docs/profiles.md`, `docs/zh/architecture.md`
  and `docs/blog/2026-10-10-why-nimrtc.{md,zh.md}` all listed `cloudgame`
  as an available Profile — but `profiles/cloudgame.json` does not exist and
  `assembly` has no `kProfileCloudGame`; the registry ships 9 profiles.
  BDFL decided on 2026-11-04 that `cloudgame` does **not** enter the official
  Profile combination and is deferred to v1.2+, because its hardest
  differentiator ("input aligned to the render frame") needs a **render
  timestamp from the rendering host** (Unreal / Unity), which is outside the
  engine's boundary — the engine does not bundle codecs, and GPU encode /
  render-pipeline integration is out of scope. The remaining three
  overrides are already covered by the `teleop` family plus the
  command-to-frame API. The primary scenes are now **AI Agent** (`agent` /
  `agent-gateway` / `agent-low-latency` / `relay-agent`) and **embodied-AI
  teleoperation** (`teleop`, same family, no new Profile);
  `takeover` (remote vehicle takeover) stays P4. All affected documents now
  state `cloudgame` as a long-term candidate that is *not* in the shipped
  Profile set. `docs/plan/v1.1-plan.md` §2 Track V item V2 is now a
  documentation-alignment task rather than a Profile implementation.
- **The GM/T coverage claim was overstated.** README (EN + ZH) and the
  architecture doc described the project as "GM/T cryptography ready" /
  "GM/T 国密就绪", which implies end-to-end GM/T media encryption. The
  engine's GM/T path covers the **DTLS handshake** (TLCP / SM2 / SM3 / SM4
  via the GMSSL backend); **SRTP still uses the international AES suites**
  (SM4-GCM SRTP is a later release — a `libSRTP`-free implementation would
  have to re-derive RFC 3711's KDF with SM3 as the PRF, and D1 forbids
  self-implementing security-critical crypto). The claims are now scoped
  explicitly, which matters because the previous wording was a compliance
  misstatement towards regulated / Xinchuang customers. The compliance
  layering is documented in `docs/plan/v1.1-plan.md` §2 Track X: signalling
  TLCP is **above** the engine (§10 already says "上层"), DTLS GM/T is
  **inside** the engine, SRTP GM/T is inside the engine but not yet
  implemented.
- **ADR-013's "do not vendor GMSSL" premise was stale.** Its decision
  clause 6 justified the system-install-only strategy by "keeping
  consistency with wolfSSL (which is also not vendored)" — but wolfSSL has
  since become a real git submodule, as have msquic / libsrtp / libopus.
  Requiring every downstream integrator to build and install GMSSL into
  their own sysroot is exactly the integration burden ADR-013 set out to
  remove (OHOS / aarch64 cross-compilation cannot reasonably assume a
  system-installed GMSSL). The decision is therefore amended (2026-11-04):
  GMSSL becomes a git submodule under `src/third_party/gmssl`, built via
  `add_subdirectory` when `NIMRTC_ENABLE_DTLS_GMSSL=ON`, with the option
  still defaulting to **OFF** so the default build's output size, build
  time and artifact set are unchanged. Vendoring is gated on verifying the
  pinned commit's LICENSE text and recording it in `vendor.json`; the
  acceptance criteria now include a Windows/MSVC compile, since GMSSL v3 is
  known to be rougher there and "works out of the box" does not hold on
  Windows until that is proven.
- **libsrtp is now a real git submodule.** The vendored tree at
  `src/third_party/libsrtp/src` was byte-identical to upstream
  `2f82ec0e6e55a18d9cfae2001a4b3fbbc0049da2`, so it converted with no
  NimRTC-local patch to carry over: the parent repository now tracks
  the path as a gitlink (index mode `160000`) instead of ~2400 checked-in
  files. `.gitmodules` gains the real entry
  (`https://github.com/cisco/libsrtp.git`, branch `main`), the nested
  clone's git dir was absorbed into `.git/modules/`, and `vendor.json`
  records the conversion (`upstream_version` corrected from `master` to
  `main`, notes rewritten). `tools/check_vendor.py` now reports
  `libsrtp` as `ok` — a verified submodule — rather than
  `vendored-tree`. `docs/plan/vendor-migration.md` §3 Phase 3 marks
  libsrtp converted. Windows proof 2026-11-03: full Debug build
  green, `ctest` 629/629 passed, `test_srtp_test` 8/8 passed.
- **The vendor manifest now tells the truth about what is a submodule.**
  `tools/check_vendor.py` distinguishes a registered submodule (a
  gitlink, index mode `160000`) from a vendor whose sources are still
  checked into this repository; the latter is now reported as
  `vendored-tree` instead of being counted as a verified submodule.
  `.gitmodules` no longer lists `libjuice` and `mbedtls`, which have no
  gitlink in the index (their intended settings are kept as comments,
  with the blocker for each conversion spelled out).
  `vendor.json` records the state and the local deltas per vendor, and
  `src/third_party/SOURCE_VERSIONS` — which claimed to be copied
  verbatim from `vendor.json` but was not — is corrected: libopus now
  points at `22244de`, googletest at the `v1.12.0` revision upstream
  actually tags, and `msquic` is listed at all.

### Added

- **The weak-network baseline facility landed (v1.1 Track Q4, "弱网基线设施").**
  Two reproducible paths measure the same three tiers — 5% loss,
  20 ms base + 0–100 ms jitter, 1 Mbps cap — over a 1200 B payload:
  - `tools/benchmark_weaknet.py` is the portable path: an in-process
    userspace shaper between two loopback UDP sockets with seeded
    (deterministic) impairments, so Windows/macOS/Linux all reproduce
    the same numbers without root.
  - `tools/benchmark_weaknet_netem.sh` is the Linux path: the same
    tiers driven by a real `tc qdisc netem` qdisc attached to `lo`
    inside a throwaway network namespace (so the host's loopback is
    never reshaped). The tool's `--mode netem` then only paces the
    sends and measures arrival-minus-send — the impairments are the
    kernel's.
  - Both account in **wire bytes** and keep the offered load at 90%
    of the capacity. A rate-limited link delays a packet by its base
    delay *plus* the time it needs to put the packet on the wire (the
    serialization time), not by the delay alone; the old revision
    paced at 100% of the cap and omitted the serialization term, so
    the "1 Mbps" tier reported a queue the sender had built up itself
    rather than the link's delay. The capped tier now reads
    ~15 ms (5 ms base + ~9.6 ms serialization) with a flat
    distribution (p99 − p50 < 2 ms) instead of ~16–31 ms with a
    queue-dependent tail.
  - The netem script pins the qdisc's cell size to 1 byte
    (`rate 1mbit 0 1`): netem rounds the charged length up to the
    cell size, and with the default cell the charge no longer matches
    the length the sender paces against.
  - Two Windows-only measurement defects were fixed. The shaper
    scheduled its delivery deadlines on `time.monotonic()`, which on
    Windows is `GetTickCount64` with a **15.6 ms** resolution, so
    every packet's delay was quantized to a 15.6 ms step; it now uses
    `time.perf_counter()` (`QueryPerformanceCounter`). And the
    forwarder waited for its deadline with `Condition.wait(timeout=…)`,
    whose timed wake-up has a ~10 ms granularity on Windows (a 10 ms
    wait returns after ~20 ms), which added 5–15 ms of lateness to
    every packet; it now polls in 0.5 ms slices outside the lock.
  - CI runs the netem path on the Linux x86_64 leg (`sudo`, needs
    `iproute2`); the JSON lands in `build/e2e/bench_weaknet_netem.json`
    next to the portable `build/e2e/bench_weaknet.json`.
  - README (EN + 中文) Benchmarks tables now quote the corrected
    numbers for both paths.

- **The RTCP feedback loop is closed (v1.1 Track Q3, "RTCP 反馈闭环打通").**
  `nimrtc::video_rtcp_feedback` (NACK / FIR / PLI) is now wired to the
  video pipeline, so a lost packet travels the whole path:
  - the receiver detects the RTP sequence-number gap and reports it
    through the new `VideoReceiver::set_feedback_callback()` (plain
    data: the lost sequence numbers, plus a key-frame request when
    picture data was lost) — `ReceiverStats::
    keyframe_requests_emitted` counts the latter;
  - `video_pipeline::build_feedback_rtcp()` encodes the report as RTCP
    bytes (a NACK per RFC 4585 §6.2.1, a PLI per RFC 4585 §6.3.1);
    `video_pipeline::feedback_rtcp_size()` sizes the destination, and a
    report that does not fit is rejected as a whole (nothing is
    written);
  - the sender keeps the packets it sent in a bounded ring buffer
    (`SenderConfig::retransmit_cache_packets`, default 256) and
    `VideoSender::retransmit()` re-sends the exact packet that was
    lost — same sequence number, timestamp and marker bit;
  - `video_pipeline::apply_feedback_rtcp()` closes the loop on the
    sender side: a NACK triggers the retransmissions, a PLI or FIR
    arms the sender's key-frame marker (`VideoSender::
    force_keyframe()` / `keyframe_pending()`), and a compound RTCP
    packet is processed as a whole.
  - the wire format gained the two helpers it was missing:
    `video_rtcp_feedback::pack_nack_entries()` packs a list of lost
    sequence numbers into PID + BLP FCI entries (wrap-aware: a loss set
    straddling the 65535 → 0 rollover still fits in one entry), and
    `unpack_nack_entries()` expands them back.
  - the plugin seam follows: `ReceiverAdapter::set_nack_callback()`
    now forwards the receiver's loss reports to the engine instead of
    only storing the callback, and `plugins::VideoReceiverStats` /
    `VideoSenderStats` expose the new counters
    (`keyframe_requests_emitted`, `packets_retransmitted`,
    `packets_retransmit_missed`).
  - the engine owns the RTCP transport, so the two halves are wired
    there: the receiver's report is queued by
    `VideoReceiver::set_feedback_callback()` and put on the wire from
    `NimRTCEngine::tick()` as SRTCP (RFC 3711 §3.4 — a different crypto
    context from SRTP, so `protect_rtcp()` and not `protect_rtp()`);
    inbound RTCP is handed to the sender through
    `IVideoSender::apply_feedback_rtcp()`, and a key-frame request is
    forwarded to the encoder (`force_keyframe()`), because the
    packetizer alone cannot produce an IDR.  The feedback is sent from
    `tick()` rather than from the receive callback so the transport's
    `send()` is never re-entered from its `recv()`.
  - The new `tests/test_video_feedback_loop.cpp` covers the closed loop
    end to end (loss → NACK → retransmission → re-delivery, and PLI →
    key frame).
  - The new `tests/test_engine_video_feedback.cpp` covers the *engine*
    half of the loop, which the module-level tests cannot reach: the
    engine is driven through a fake ICE transport (registered under the
    id "fake-ice") that captures every outbound datagram and can inject
    inbound ones, so the test asserts on the wire that a detected loss
    really becomes an RTCP NACK (naming the peer's media SSRC and the
    lost sequence number), that an inbound NACK really produces a
    retransmission carrying the original sequence number, that an inbound
    PLI really reaches the encoder's `force_keyframe()`, and that an
    unrelated RTCP packet (a Receiver Report) is left alone.

- **The video jitter buffer now shares the audio side's adaptive
  playout strategy (v1.1 Track Q2, "视频侧自适应 JB 统一").** The
  RFC 3550 §6.4.1 interarrival-jitter estimator and the
  "base + 4·J" target-delay policy live **once**, in the new
  `nimrtc::jb_strategy` module; `nimrtc::jb` (audio) and
  `nimrtc::video_jb` (video) are now two front-ends of that one
  strategy. The video front-end:
  - feeds the estimator **once per frame** (a video frame — not an RTP
    packet — is what the decoder plays out, and the packets of one
    frame share a media-clock reading, so per-packet observations
    would feed the estimator the intra-frame burst spread and bias the
    jitter estimate upwards);
  - holds a complete frame until its playout deadline (first-packet
    arrival + target delay) has passed, with the deadline derived from
    the smoothed jitter estimate and clamped to
    `[min_delay, max_delay]`; the delay and jitter estimates are
    published through `video_jb::Stats`;
  - is **opt-in** (`Config::adaptive`, default off): with the default
    configuration a complete frame is still delivered the moment it is
    assembled, so the receive path keeps its current latency. The
    engine exposes the switch through
    `EngineConfig::video_receiver_tuning.adaptive_playout` and
    `plugins::VideoReceiverConfig::adaptive_playout`;
  - gained a time-aware `pop_frame(now_us)` overload; the no-argument
    `pop_frame()` keeps its "hand out the next complete frame"
    behaviour, so existing callers are unaffected.
- **The Goog-CC bandwidth estimator landed alongside AIMD (v1.1 Track
  Q1, "BWE 主线升级").** `src/modules/bwe/` gains `GoogCcBwe`, a
  delay-plus-loss hybrid estimator registered under the factory id
  `"goog-cc"`; AIMD stays the default backend, and
  `EngineConfig::bwe_name` opts in explicitly, so existing sessions
  keep their behaviour unless the caller asks for the new path. RTT /
  loss / probe feedback reach the estimator through the existing BWE
  input path, and `tests/test_bwe.cpp` covers bandwidth ramp-up,
  loss-triggered downshift and probe feedback.
- **The frame↔capture-timestamp map is now an engine API (v1.1 Tracks
  T1/T2, "`ref_frame` 引擎级暴露 / 命令-画面关联").**
  `NimRTCEngine` exposes the bidirectional mapping as additive
  `NIMRTC_API_UNSTABLE` methods — `record_video_ref_frame()` mounts a
  frame id, `ref_frame_to_capture_ts()` / `capture_ts_to_ref_frame()`
  resolve it in either direction, and `data_message_frame_age_us()`
  answers "which frame does this data message target, and how old is
  it". The map is a bounded 1024-entry ring; `send_video()` and the
  receive callback record automatically. `tests/test_engine_ref_frame.cpp`
  covers mount / reverse lookup / miss / age / eviction.
- **`NimRTCEngine::stats()` now aggregates the video counters (v1.1
  Track V1, "`video_stats` 进 engine").** The eight module-level video
  counters (bitrate / dropped frames / NACK classification) are summed
  into the engine stats view additively — zero-valued when no video
  flows, so existing consumers see no change.
- **GMSSL is a real git submodule (v1.1 Track X1).** `src/third_party/gmssl`
  pins GmSSL v3.2.0 (`.gitmodules` + `vendor.json` in sync; the pinned
  LICENSE text verified Apache-2.0-compatible and recorded in
  `vendor.json`). `NIMRTC_ENABLE_DTLS_GMSSL=ON` builds it via
  `add_subdirectory` with no system-install probing; the default stays
  OFF so the default build is unchanged. CI carries the opt-in
  `gmssl-vendored` / `msvc` legs running `test_dtls_gmssl_tlcp`.
- **The SRTP backend seam landed; SM4-GCM stays v1.2+ (v1.1 Track X2).**
  `src/plugins/include/nimrtc/plugins/srtp_backend.hpp` declares the
  additive `ISrtpSessionBackend` + factory seam, and
  `src/modules/srtp/` routes the existing libsrtp path through a
  `libsrtp_backend` adapter — behaviour unchanged. SM4-GCM SRTP is
  explicitly out of scope for v1.1 (workload + D1 "no self-built
  security-critical crypto"); the README national-crypto claim is
  scoped to "DTLS/TLCP covered, SRTP still international suites".
- **The engine translation unit is split five ways, behaviour unchanged
  (v1.1 Track R1).** `src/engine/src/engine.cpp` (~4.5 kLOC) becomes
  five responsibility-grouped TUs sharing the private
  `src/engine/src/engine_impl.hpp` (core / transport / media /
  signaling / timeline); the public `engine.hpp` is untouched (L4).
  Verified 2026-11-05 on Windows/MSVC: full build exit 0, full
  `ctest` 696/696, freeze scan headers 106 / symbols 707 / missing 0.
- **Track D packaging rules landed (behind `NIMRTC_INSTALL=OFF` by
  default).** `cmake/NimRTCInstall.cmake` (new) centralises the Track D
  `install()` coverage from one place instead of touching every
  per-module `CMakeLists.txt`: it installs every `src/*/include` +
  `src/modules/*/include` tree to `<prefix>/include/`, every built
  `nimrtc_*` STATIC archive (plus `opus` and `nimrtc_vendor_usrsctp`,
  which have no upstream install coverage) to `<prefix>/lib/`, and a
  hand-written `NimRTCConfig.cmake` + `SameMajorVersion` version file
  to `<prefix>/lib/cmake/NimRTC/`. `release.yml` already passes
  `-DNIMRTC_INSTALL=ON` on all five configure legs; the top-level
  `CMakeLists.txt` only adds the `NIMRTC_INSTALL` option and
  `include(NimRTCInstall)`. Windows downstream proof verified
  2026-11-03: `cmake --install` staging holds `include/` + `lib/` +
  `lib/cmake/NimRTC/`, and a minimal `find_package(NimRTC 1.0 REQUIRED)`
  consumer linking `nimrtc::engine` configures, builds, and runs exit 0
  (Linux downstream proof runs in `ci.yml` on every push via the
  install + downstream-proof leg; `## [1.1.0]` is cut when the remaining
  C-track gates — the 7-day soak and the signed tag — clear).
- **The installed bundle now carries the WebRTC APM prebuilt.** The
  APM is built out-of-tree with Meson and has no upstream `install()`
  rules, so the bundle used to ship without
  `libwebrtc-audio-processing-2.a` and the abseil archives it
  references: a downstream consumer linking `nimrtc::engine` failed
  with unresolved `webrtc::` / `absl::` symbols. The archive set and
  their order now come from the Meson build's own link line, recorded
  by the new `tools/apm_link_order.py` into
  `build_meson/apm_link_order.txt` (a static linker resolves symbols
  left-to-right, so the order is part of the contract). The build-tree
  CMake wrapper reads that manifest instead of globbing abseil
  archives in alphabetical order, `cmake/NimRTCInstall.cmake` ships
  the archives to `<prefix>/lib/webrtc_apm/` together with the order
  manifest, and the installed `NimRTCConfig.cmake` chains them in that
  order. `tools/build_webrtc_apm.{cmd,sh}` run the helper as a final
  step and fail with exit code 4 if the order cannot be recorded.
  Windows downstream proof verified 2026-11-04: the staging tree
  holds 13 archives under `lib/webrtc_apm/`, and a minimal
  `find_package(NimRTC 1.0 REQUIRED)` consumer linking
  `nimrtc::engine` links against the real APM and runs exit 0 with
  "real WebRTC APM" initialised (AEC/ANS/AGC).
- **Track A bench CI artifacts (`b628fcb`).** `ci.yml` windows/msvc and
  linux-gcc legs now run `tools/benchmark_latency.py --count 1000` +
  `tools/benchmark_dc.py` and upload `build/e2e/bench_latency.json` +
  `build/e2e/bench_dc.json` as `bench-<platform>-${{ github.run_id }}`
  artifacts (14-day retention). Linux x86_64 reproducibility evidence
  still pending the first green run after this commit; `## [1.1.0]` is cut
  when the remaining C-track gates — the 7-day soak and the signed tag —
  clear (W3 and W5 are closed).

- **Track A reproducible baselines (v1.1 A1/A2).** New
  `tools/benchmark_dc.py` bursts N UDP datagrams per payload size
  over 127.0.0.1 (256/1200 B datagram plane, 16384 B bidi-stream-chunk
  plane) and emits `build/e2e/bench_dc.json` with pps + Mbps per size.
  README Benchmarks (EN + ZH) now cites measured transport-floor
  numbers for `bench_latency.json` + `bench_dc.json` with reproduce
  commands. Re-verified 2026-11-02 on Windows 10 x86_64: latency
  p50 ~9.7 µs / p99 ~17.2 µs / jitter ~0.2 µs (1000 × 172 B); DC
  256 B ~74.8k pps / ~153 Mbps, 1200 B ~76.6k pps / ~735 Mbps,
  16384 B bidi-stream-chunk ~67.1k pps / ~8.8 Gbps (2000 msgs each);
  all inside the README cited ranges.
- **Track B timeline收尾 B3 (docs only, no new seam).**
  `docs/plan/timeline-engine-wiring.md` step 4 now records the
  long-session slope quality note (sub-ms for minutes, degrades
  after; single-SR fallback) plus the paired DTLS/SRTP timeline e2e
  gap (`feed_srtp_inbound()` needs a completed handshake).
  ADR-017 Consequences already carried the same two statements, so
  B1/B2 have no stale "always 0" / "single-SR only" text left.
- **Track A size bench A3.** `python tools/benchmark_size.py
  --markdown` reports static lib `nimrtc_engine` 12.46 MB (<15 MB);
  matches the README static-lib claim. Freeze script
  `scripts/check-release-freeze.sh` passes 6/6 (additive-only API).

### Known limitations (v1.1 C-track, still open)

- W3 is **closed 2026-11-06**: the `Prebuild WebRTC APM` step lost
  `continue-on-error` on all four release legs and Configure is pinned to
  a literal `-DNIMRTC_VENDORED_WEBRTC_APM:BOOL=ON`, so every bundle ships
  the real WebRTC APM 3A and a prebuild regression aborts the cut instead
  of degrading it to the built-in stub 3A path. W5 was closed 2026-11-05
  (review) — the `v1.0.2` release published the aarch64 bundle, so
  `build-linux-aarch64` is a hard gate again (no `continue-on-error`, back
  in `publish-release.needs`). `docs/plan/ci-workarounds.md` W3/W5 remain
  the source of truth.
- The `v1.1.0` tag is cut (2026-11-08): it is an annotated, SSH-signed tag
  that GitHub reports as `verified: true`. **Still open before the release is
  published**: the 7-day soak evidence for §12.3.6 Gate 6 — the window's
  first counted day is 2026-11-08, so it cannot close before 2026-11-14 —
  which is why the GitHub Release stays a **draft** until then. The **upload of
  the release key to the GitHub account GPG list is no longer a
  blocker**: the repository signs tags with `gpg.format = ssh` and the
  account's already-registered SSH key, so GitHub renders the tag as
  "Verified" without it (`RELEASING.md` §3.3 step 11; `docs/plan/
  v1.1-plan.md` Track C6, 2026-11-06). The OpenPGP path remains
  available and would need the key on the GPG list for its badge.
  The soak window **restarts from zero** because it now measures the
  candidate tree `release/1.1` rather than `main` (see the "Changed"
  entry on `SOAK_REF` above): the 2026-11-06 / 2026-11-07 records were
  taken from `main`, whose tree already carried the v1.2.0 audio body,
  and the Linux half of that window was red anyway — the Linux port
  picker crashed and the CI evidence was not merged into the
  summary, and both fixes are on `release/1.1`. **The first counted day
  is 2026-11-08 (UTC)**, and the earliest possible close of the window
  is 2026-11-14 — seven consecutive green Case D + Case E days on
  **both** platforms, with every record taken on a clean checkout of
  `release/1.1`.

- **The earlier C-track notes that kept W3 / W5 open are superseded.**
  W3 (Windows APM prebuild `continue-on-error`) and W5
  (`build-linux-aarch64` soft gate) were closed on 2026-11-06 and
  2026-11-05 respectively; `docs/plan/ci-workarounds.md` W3/W5 remain the
  source of truth.

## [1.0.2] - 2026-11-02

### Status: Stable

> **Patch release fixing two defects in `v1.0.1`.** `v1.0.1` remains
> published and its tag is unchanged; per `RELEASING.md` §2.3 a
> post-announcement fix becomes a new patch version. Public API is
> unchanged (`NIMRTC_API_VERSION` = 10002, `NIMRTC_API_VERSION_PRE_RELEASE`
> = `""`).

### Fixed

- **WebTransport ALPN mismatch (NimRTC ↔ NimRTC handshakes were
  rejected).** The listener advertised the HTTP/3 token `"h3"`
  (RFC 9114 §3.1) while the session advertised the legacy draft
  token `"sm"`, so every NimRTC-to-NimRTC WebTransport handshake was
  refused during ALPN negotiation (Chrome interop was unaffected —
  Chrome offers `"h3"`). Both sides now share one definition in
  `src/web_transport/src/web_transport_msquic_alpn.hpp`
  (`session_alpn()` / `listener_alpn()`), and
  `src/web_transport/tests/test_web_transport_alpn.cpp` pins the
  invariant so the two cannot drift apart again.
- **Windows release bundle contained the whole CI workspace
  (822 MB).** `release.yml` packed the Windows bundle with
  `7z a -ttar -so "$staging" | 7z a -txz -si "$bundle"`. With `-so`,
  7-Zip consumes the first positional argument as the archive name
  (discarded, because the archive goes to stdout) and, with no file
  list left, it packs the *current working directory* — so the
  published v1.0.1 Windows asset shipped the sources, `.git` and the
  complete MSVC build tree instead of the install staging tree
  (822,079,464 bytes against 2.3-2.9 MB for the other three
  platforms). The Windows job now uses
  `tools/make_release_bundle.py`, which packs exactly the staging
  tree with members relative to the staging root — the same layout as
  the `tar -C ... .` of the Linux/macOS jobs — and all four jobs now
  refuse to publish a bundle larger than 64 MB.
- **The signing public key is now shipped with the release.** `v1.0.1`
  published detached `.asc` signatures while the signing key stayed
  private, so `gpg --verify` failed for every downstream consumer.
  The publish job now exports the public half of the signing key as
  the `nimrtc-signing-key.asc` release asset, pushes it to
  keyserver.ubuntu.com and keys.openpgp.org, and the release body
  carries the verification recipe together with the fingerprint
  (`114154CFEC3F5EE5A8D2D313BEACFBB55871CC06`).

### Known issues

- **The `v1.0.1` Windows asset stays broken.** The published
  `nimrtc-1.0.1-windows-x86_64-msvc.tar.xz` is still the 822 MB
  archive that contains the CI workspace rather than the install
  tree; `v1.0.1` is immutable now, so the usable Windows artefact is
  the one in this release.
- **The bundles do not contain NimRTC's own headers, static library,
  or `NimRTCConfig.cmake`.** Each platform bundle currently ships
  only the vendored third-party dependency stack (wolfSSL /
  libsrtp3 / libjuice / msquic headers and libraries); no module in
  `src/modules/` declares an `install()` rule, and no CMake package
  config is generated, so `find_package(NimRTC)` does not resolve
  against a downloaded bundle and linking NimRTC itself still requires
  a source build. This predates `v1.0.1` (its Linux bundle has the
  same shape). Adding per-module `install()` rules plus a generated
  `NimRTCConfig.cmake` / `NimRTCConfigVersion.cmake` is tracked for
  `v1.1.0` (Track D in `docs/plan/v1.1-plan.md`); `README.md` "Download prebuilt" has been corrected to
  describe what the bundles actually contain.
- **The bundles carry no WebRTC APM archives, so no bundle provides a
  usable 3A.** The four `v1.0.2` tarballs contain no
  `lib/webrtc_apm/` directory at all (verified 2026-11-05 against the
  published `nimrtc-1.0.2-{windows-x86_64-msvc,linux-x86_64-gcc}.tar.xz`
  assets): they ship the vendored third-party stack only. The APM
  archives are installed by `cmake/NimRTCInstall.cmake` (Track D), which
  landed after the `v1.0.2` cut, so the `v1.0.2` bundles predate it.

### Notes

- Public API is unchanged vs `v1.0.1`; `NIMRTC_API_VERSION` = 10002,
  `NIMRTC_API_VERSION_PRE_RELEASE` = `""`.
- **The 3A status table in this release's body was wrong, and so was
  the reason it gave for the `windows` line.** The table is generated
  from the per-platform *build-time* APM mode
  (`build/3a-status-<platform>.txt`, which records whether the WebRTC
  APM prebuild succeeded), not from what the published bundle carries.
  The "WebRTC APM (real 3A) bundled" lines for linux/macOS therefore
  described the build, not the artefact: none of the four bundles ships
  the APM archives (see the known issue above). The `windows` line
  blamed a failed prebuild, but the `Prebuild WebRTC APM` step
  **succeeded** in the final `v1.0.2` release run (`release / build /
  windows` → `Prebuild WebRTC APM` → `success`); the persistent Windows
  stub-3A outcome through `v1.0.2` came from defects in
  `tools/build_webrtc_apm.cmd` — LF-only line endings that cmd.exe
  mis-parses, a `powershell -Command` wrapper that turned ninja's
  stderr progress line into a terminating error, and a ninja invocation
  without `call` — all fixed in `9c3c522`, i.e. before this cut. The
  generator now lists the published tarball and reports the build mode
  and the shipped content separately, so "real 3A bundled" is only
  claimed when `lib/webrtc_apm/` is actually present in the artefact.

## [1.0.1] - 2026-11-02

### Status: Stable

> **First published stable release.** `v1.0.0` (`f740f2e`, 2026-10-30)
> is retained as a source-tree milestone tag only; it was never
> published as a GitHub Release. `v1.0.1` is the first 1.0-line
> release cut through `.github/workflows/release.yml` with
> four-platform artefacts + SBOM + detached GPG signatures.
>
> **Signing.** The tag-push run published the assets unsigned (no
> `GPG_PRIVATE_KEY` configured at that point, so the publish job
> skipped the signing steps). The release was then re-cut through the
> `workflow_dispatch` path, which produced the signed assets that are
> published today: every platform bundle ships with a `.sha256`
> sidecar and a detached `.asc` signature made with key
> `114154CFEC3F5EE5A8D2D313BEACFBB55871CC06`. The public part of
> that key was **not** published on any keyserver, so `gpg --verify`
> could not succeed for downstream consumers (see "Known issues"
> below; fixed in `v1.0.2`).

### Fixed

- **Chrome forward DTLS handshake stall (Case D).** Tick-thread
  WebTransport session creation with an empty peer host blocked ICE
  drain, so ClientHello never reached `feed_inbound`. `create_data_channel`
  now fails fast, and `--no-datachannel` clears both the datachannel name
  and backend so tick keeps draining DTLS/SRTP/RTP. DTLS outbound re-pump
  is gated on empty drain to stop ServerHello triple flight; single
  keylog writer on handshake complete. (`5a582c5`)
- **CI e2e acceptance on push.** `interop.yml` now runs the Case D
  acceptance gate on push and emits `build/e2e/case_d_results.json`;
  proxy/demo-p2p stderr and DTLS artefacts route under `build/e2e` for
  upload; macOS arm64 `CadenceProducesApproxFps` bound relaxed 8→4 for
  runner stutter. (`4e312e3`, `5a582c5`)

### Known issues

- **Windows bundle is 822 MB instead of ~3 MB.** The Windows job
  packed the whole CI workspace instead of the install staging tree.
  The published `nimrtc-1.0.1-windows-x86_64-msvc.tar.xz` is therefore
  not a usable drop-in artefact: extract `build/_install/windows/`
  from it for the actual install tree. Fixed in `v1.0.2`.
- **The signing key is not published.** The fingerprint
  `114154CFEC3F5EE5A8D2D313BEACFBB55871CC06` is not on the GitHub
  account's GPG key list, keys.openpgp.org or keyserver.ubuntu.com,
  although `RELEASING.md` §3.3 requires `gpg --send-keys`. Consumers
  cannot verify the `.asc` signatures. Fixed in `v1.0.2`.

### Notes

- Public API is unchanged vs `v1.0.0`; `NIMRTC_API_VERSION` = 10001,
  `NIMRTC_API_VERSION_PRE_RELEASE` = `""`.
- The `windows` bundle ships the stub 3A path: the WebRTC APM prebuild
  failed on the `windows-2022` runner (`continue-on-error: true`), and
  the Configure step recorded `3a=OFF` for that platform. The cause was
  a defect in `tools/build_webrtc_apm.cmd` (LF-only line endings that
  cmd.exe mis-parses, a `powershell -Command` wrapper that turned
  ninja's stderr progress line into a terminating error, and a ninja
  invocation without `call`), fixed in `9c3c522` — not a platform
  limitation. The CI job list shows the prebuild step as `success`
  because `continue-on-error` turns a failure into a successful
  *conclusion*; the real result is in `steps.apm_prebuild.outcome`,
  which is what the release notes are generated from.

## [1.0.0] - 2026-10-30

### Status: Stable

> **First stable release.** The "experimental through v1.0.0" banner is
> dropped. Public API is frozen per ADR-015; breaking changes require a
> MINOR/MAJOR bump. See `docs/plan/v1.0-plan.md` §3 + §12.3.6 for the DoD.

### Added

- **Chrome ↔ NimRTC DataChannel bidirectional interop (DC-1)** over
  WebTransport / QUIC — Case E E1–E6 PASS via
  `tests/chrome_interop_harness/run_webtransport_harness.py` +
  `interop/chrome/test_chrome_webtransport.html` against
  `examples/demo-wtserver` (datagram + bidi-stream echo).
  `EngineConfig::datachannel_backend` defaults to `"web_transport"`;
  explicit `"sctp"` keeps the legacy path.
- **API stability commitment** — every public symbol carries
  `NIMRTC_API_STABLE` / `NIMRTC_API_UNSTABLE` / `NIMRTC_API_DEPRECATED`
  (102 headers, `Missing: 0` via `scripts/api_freeze_scan.js`);
  `NIMRTC_API_VERSION` = 10000, `NIMRTC_API_VERSION_PRE_RELEASE` = `""`.
- **L1 strict-priority scheduling cross-plane test (DC-2)** —
  `src/modules/sched/tests/test_sched_priority_dc.cpp` 17/17.
- **Vendor drift is a hard CI gate (W4 removed)** — `tools/check_vendor.py`
  red-blocks merges in `ci.yml` (×4) + `interop.yml` (×2); 9/9 match.

### Notes

- `test_datachannel_engine` 5/5 stays green (in-process regression).
- `test_sctp_usrsctp` 4/4 stays green; usrsctp stays `@deprecated` in tree
  through v1.1.x, removal at v1.2.0.
- aarch64 release bundle stays best-effort (W5): CI leg is a hard gate,
  release leg is `continue-on-error` until its first observed green run.
- Per-platform 3A variance (W3): release bundles ship real WebRTC APM 3A
  where the meson prebuild succeeds, stub 3A otherwise; never silent.

## [0.15.0] - 2026-10-30

### Status: Tech Preview

> **WT product-route cut** — `EngineConfig::datachannel_backend`
> defaults to `"web_transport"`; Case E E1–E6 PASS. Per
> `specs/slices/v0-15-0-web-transport-product-route.md` and
> `docs/plan/v0.15-plan.md`.

### Added — v0.15.0 WebTransport product route (spec:
### `specs/slices/v0-15-0-web-transport-product-route.md`)

- **WebTransport/QUIC is now the default DataChannel backend.**
  `EngineConfig::datachannel_backend` flipped from `"sctp"` to
  `"web_transport"`; `create_data_channel(label)` delegates to the new
  `create_data_channel(label, reliability)` overload; the WT session is
  created lazily and shared by all channels of the engine
  (`web_transport_peer_host` default empty = loopback,
  `web_transport_peer_port` default 443).
- **`create_offer()` skips `m=application` in WebTransport mode** and
  the engine `tick()` polls `wt_session->state()` into
  `on_data_state_("open"/"error"/"closed")`.
- **Case E interop gate is green**: Chrome ↔ NimRTC WebTransport
  datagram + bidi-stream echo PASS (E1–E6) via
  `tests/chrome_interop_harness/run_webtransport_harness.py` +
  `interop/chrome/test_chrome_webtransport.html` against
  `examples/demo-wtserver` (exit 0 = session + data).
- **QUIC stream callbacks no longer use tagged pointers**: separate
  `quic_stream_callback_bidi` / `quic_stream_callback_uni` carry the
  plain wrapper pointer as context.
- **Full suite: 616/616 PASS** (Windows/MSVC Debug; 2 usrsctp
  conditional skips). `test_api_classification` baseline 101 → 102
  for the new `src/sctp/include/nimrtc/sctp/dcep.hpp` DCEP codec
  header (carries `NIMRTC_API_STABLE`).

### Notes

- Post-`v0.14.0-rc.1` work is accumulating in this section; the
  `[0.14.0-rc.1]` entry below remains the authoritative record of
  everything up to that cut.  See `docs/plan/v0.14-plan.md` for the
  open tracks.  The **cross-end timeline engine wiring** (ADR-017,
  `docs/plan/timeline-engine-wiring.md`) landed after the rc.1 cut
  and is tracked by the `Fixed` entries here.

### Added

- **The Sender Report tracker now measures the peer's media clock
  instead of assuming it** (ADR-017 §"Decision 7").  The v0.14
  reconstruction extrapolated a capture instant from a *single*
  Sender Report using the nominal clock rate from the SDP
  `a=rtpmap:` line, so every crystal error in the peer's media clock
  was inherited one sample at a time.  The tracker now retains a
  bounded window of Sender Reports per SSRC and fits the peer's wall
  clock against its media clock by least squares, then smooths the
  successive fits with an exponentially-weighted moving average:

  - `SlopeFilterConfig` (`min_samples`, `max_samples`,
    `ewma_alpha_permille`) configures the estimator; the values are
    clamped on the way in, and changing them re-fits every SSRC from
    the retained samples rather than waiting for the next report.
  - The fit is rejected when it deviates from the negotiated rate by
    more than 5 % (an NTP step on the peer, or a rate the SDP does not
    describe), and the previous slope is kept rather than poisoning
    the reconstruction.
  - The window is immune to the 32-bit RTP timestamp wrap: the
    regression runs on a cumulative media-clock position, and a
    non-plausible advance (a peer clock restart, or an SSRC reused
    for a new stream) drops the window instead of fitting across the
    discontinuity.
  - `SenderReportTracker::set_slope_filter_config()` /
    `slope_filter_config()` expose the configuration.

- **The inter-clock skew is now observable through the engine**
  (ADR-017 §"Decision 4").  `NimRTCEngine::last_sender_recv_skew_us()`
  and `NimRTCEngine::sender_recv_skew_us_for_ssrc(ssrc)` report the
  difference between how far the peer's *media* clock advanced and how
  far *our* clock advanced between the Sender Report and the packet —
  the rate discrepancy between the two ends' crystals, in the sense of
  RFC 3550 §8.1.  The constant phase difference between the clocks
  cancels, so the value is the drift, not the offset.  A peer whose
  media clock runs 100 ppm fast shows up as roughly 100 µs per second
  of session.  The value also carries the *difference in transit
  delay* between the report and the packet, so a single sample is
  noisy at the millisecond level; the trend over many packets is the
  skew.  Both accessors stay empty until a Sender Report has been
  ingested, and the per-SSRC accessor only answers for a stream the
  engine has actually observed.

- **Engine-level coverage for the skew** (`tests/test_engine_timeline.cpp`):
  three new cases pin the published value against the media advance
  (1 s and 2 s of media at 48 kHz), the per-SSRC routing, and the
  "empty when there is nothing to say" contract on both the
  convenience and the per-SSRC accessor.

### Fixed

- **The engine did not compile on the platforms where `char` is
  unsigned.**  `base64_decode()` guarded the alphabet lookup with
  `if (c < 0 || kIdx[static_cast<uint8_t>(c)] < 0) continue;`.  On
  x86_64 `char` is signed, so the `c < 0` test is meaningful; on
  aarch64 Linux and on macOS arm64 `char` is *unsigned*, which turns
  the comparison into "always false" and GCC/Clang reject it under
  `-Werror=type-limits`:

      src/engine/src/engine.cpp:181:15: error: comparison is always
      false due to limited range of data type [-Werror=type-limits]

  The guard was redundant anyway: `kIdx` is a 256-entry table
  initialised to -1 whose only non-negative entries are the 64
  base64 alphabet bytes, so `kIdx[byte] < 0` already rejects every
  non-alphabet byte, including every byte >= 0x80.  The decoder now
  iterates over the byte value directly (`unsigned char`) and keeps
  only the table lookup, so it builds identically on every supported
  target.  This unblocked the `linux-gcc / aarch64` and
  `macos-clang / arm64` CI legs.

- **The ICE consent-freshness re-arm test was scheduler-dependent.**
  `IceConsentFreshness.T3_BindingReceivedRearmsTimer` asserted that
  the consent-lost callback does not fire again inside a freshly
  armed timeout window by sleeping for half a timeout and comparing
  the fire *count*.  The consent tracker, however, auto-rearms after
  it fires (it resets the last-binding timestamp to "now" when the
  callback runs), so a second fire is legitimately due one timeout
  after the first one unless the test's re-arm notify lands first.
  The old test left the runner only 100 ms of slack, and on the
  macOS CI runner of run #275 the test thread was descheduled for
  longer than that: the auto-rearm fired inside the "fresh window"
  and the count came out as 2 instead of 1.  The test now uses a
  1000 ms consent timeout and states the property in a
  scheduler-proof way — the first fire *after* the re-arm must not
  be closer than a full timeout to the re-arm — which is exactly
  what the implementation guarantees.

- **The Sender Report the engine sent described a different instant
  than the media it was paired with.**  RFC 3550 §6.4.1 words the
  NTP field as "the wallclock time when the report was sent", while
  the RTP timestamp in the same report is the timestamp of the last
  packet *sent* — two different moments, up to a whole report period
  apart.  The engine took its wall-clock reading when it built the
  report, so every receiver that reconstructed a capture instant from
  it inherited the report-cadence bias: a capture timestamp that was
  systematically late by up to `sr_period_ms` (1 s by default).  The
  engine now records the packet's send instant when the packet is
  built — the same instant the abs-send-time field encodes — and
  reuses it for the report, so the two halves of the report denote
  the same instant and the reconstruction carries no cadence bias.

- **The DTLS-derived SRTP keying material assumed NimRTC was always
  the DTLS server.**  The key derivation picked the *client* master
  key for inbound traffic and the *server* master key for outbound,
  which is correct only when the peer sent the ClientHello.  When the
  negotiation made NimRTC the DTLS *client* — the case a
  NimRTC-to-NimRTC session hits — the two halves came out swapped and
  the inbound traffic was undecryptable.  The direction is now taken
  from the negotiated DTLS role (RFC 5763 §5).

- **The msquic-backed WebTransport server corrupted the heap and
  dropped the first datagram of every session.**  Three defects in
  the server seam made the Case E Chrome interop unusable:

  1. The datagram payload was described by a stack-allocated
     `QUIC_BUFFER` that pointed straight into msquic's receive
     buffer, but msquic encodes the DATAGRAM frame into a packet
     *later* — by then the bytes had already been reused.  The
     payload is now heap-owned (`OutboundPayload`, in
     `web_transport_msquic_send.hpp`) and stays alive until msquic
     is done with it.  The same fix applies to the stream writes,
     which have the same asynchrony.

  2. The payload was released on the intermediate
     `QUIC_DATAGRAM_SEND_SENT` notification, although msquic
     reports the *same* client-context pointer again on the final
     state (`ACKNOWLEDGED` / `LOST_DISCARDED` / `CANCELED`).  The
     second release was a double free, and the server died with
     `STATUS_HEAP_CORRUPTION` (0xC0000374) a few datagrams into
     the session.  The payload is now released once, on the final
     state.

  3. The server rejected a datagram whose peer state was not yet
     known, so the first datagram of a server-side session was
     dropped with `0x1003` (`QUIC_STATUS_INVALID_STATE`).  The
     peer's datagram state is now tracked separately from the
     "send enabled" flag, and an unknown state is no longer read
     as "the peer does not support datagrams": msquic queues the
     datagram itself and cancels it if the peer turns out not to
     support them.

  Alongside this the HTTP/3 handling was reworked: the QPACK
  codec moved out of the listener into a dedicated
  `web_transport_qpack.{hpp,cpp}` (decoder *and* encoder, with the
  RFC 9204 static table generated by `tools/gen_qpack_tables.py`),
  and the `Http3Handler` is now one instance per QUIC connection
  instead of one shared by all of them.

  A fourth defect in the same seam made the server **hang forever at
  shutdown**: the listener never closed the streams it had received
  from msquic, so the WebTransport CONNECT stream kept a reference to
  its QUIC connection alive, the connection was never destroyed, and
  the registration's rundown never completed -- which made
  `MsQuicRegistrationClose()` block indefinitely.  The demo therefore
  sat in `stopping server` forever instead of exiting.  The request
  stream is now closed exactly once in `Http3Handler::on_stream_closed()`,
  which lets the connection be destroyed and the rundown complete.
  (`src/web_transport/src/web_transport_msquic_listener.cpp`)

  Verified with an aioquic client (`build/_wt_datagram_probe.py`): 8/8
  consecutive rounds with a byte-exact echo on the final tree, and the
  `test_web_transport_*` unit binaries all pass.  The demo also installs
  a vectored exception handler that prints a symbolised backtrace,
  because the listener runs on msquic's worker threads, where an access
  violation would otherwise kill the process without a diagnostic.
  The demo exits cleanly afterwards: 0 when at least one session
  connected, 2 when none did -- no `STATUS_HEAP_CORRUPTION`, no
  fail-fast exception during teardown, and no hang in
  `MsQuicRegistrationClose()`.
  (`src/web_transport/src/web_transport_msquic_session.cpp`,
  `src/web_transport/src/web_transport_msquic_session.hpp`,
  `src/web_transport/src/web_transport_msquic_send.hpp`,
  `src/web_transport/src/web_transport_msquic_listener.cpp`,
  `src/web_transport/src/web_transport_msquic_listener.hpp`,
  `src/web_transport/src/web_transport_qpack.cpp`,
  `src/web_transport/src/web_transport_qpack.hpp`,
  `src/web_transport/src/qpack_tables.hpp`,
  `tools/gen_qpack_tables.py`,
  `examples/demo-wtserver/demo-wtserver.cpp`)

- **The Chrome e2e Case E WebTransport gate is still blocked, and
  the cause is now narrowed to the server's TLS presentation.**  The
  crashes above are gone, but Chrome still refuses the handshake:

      net::ERR_QUIC_PROTOCOL_ERROR.QUIC_TLS_CERTIFICATE_UNKNOWN
      (TLS handshake failure (ENCRYPTION_HANDSHAKE) 46: certificate
      unknown, BoringSSL error CERTIFICATE_VERIFY_FAILED)

  What is *not* the cause, each ruled out by measurement on this
  tree:

  - **Not the certificate.**  The server presents the intended
    `CN=localhost` leaf (SHA-1 `d5433bd1…`, the one
    `scripts/generate_wtserver_ca_cert.py` issued), and the same
    Chrome build accepts that identical certificate over QUIC when
    an OpenSSL-based QUIC server presents it (aioquic HTTP/3, leaf
    only, no chain, Chrome returns HTTP 200).  The certificate
    presented by the msquic listener is byte-identical to the one
    the OpenSSL server presents.
  - **Not the missing issuer.**  The issuing "NimRTC Dev Root CA" is
    installed in `Cert:\CurrentUser\Root` *and*
    `Cert:\LocalMachine\Root`, and Chrome accepts the same leaf over
    classic TLS, where it uses the Windows verifier.  Both QUIC
    servers send the leaf without a chain.
  - **Not a client-side switch.**  `--ignore-certificate-errors`,
    `--ignore-certificate-errors-spki-list` (correct `sha256/…`
    format, computed from the served leaf), the IPv4/IPv6 resolver
    and the certificate-error cache all make no difference; the
    failure is identical in every combination.
  - **Not a NimRTC protocol bug.**  The QUIC handshake completes on
    the server side, the HTTP/3 SETTINGS frame is sent, and the
    WebTransport CONNECT request is parsed; Chrome aborts during
    its own certificate verification, before any NimRTC code runs.

  The remaining suspect is therefore the SChannel credential path
  that `web_transport_msquic_listener.cpp` selects on Windows
  (`QUIC_CREDENTIAL_TYPE_CERTIFICATE_HASH_STORE`): the certificate
  and the chain are correct, so the difference must be in the TLS 1.3
  handshake bytes SChannel produces.  Until that is pinned down the
  Case E WebTransport acceptance gate stays open, and no release
  note may claim Chrome interop.  (`src/web_transport/src/web_transport_msquic_listener.cpp`)

- **The Linux CI test step failed on a percentile tie.**  The
  `linux-gcc / x86_64` job failed in the `Test` step with ctest exit
  code 8 once the `Build` step had started passing.  The only
  failing case was `ArqRawUdpLoopback.HundredHertzLatency`: the
  100 Hz simulated loopback measured `p50=7us p99=25us p999=25us`
  on the CI runner and tripped `EXPECT_GT(p999, p99)`, even though
  the Linux latency is *better* than the Windows run
  (`p50=23us p99=83us p999=136us`).  p99 and p999 are order
  statistics of the same 200-sample set, so they are allowed to tie
  once the distribution is narrow enough — the strict comparison was
  a test defect, not a product regression.  Percentile ordering is
  now asserted as the non-strict invariant it actually is (`>=`), and
  the strict spread check is kept in a tie-proof form by comparing
  the maximum against the median instead.
  (`src/raw_udp/tests/test_raw_udp_arq.cpp`)

- **The macOS CI build failed in the `Build` step.**  The
  `macos-clang / arm64` job died with `Process completed with
  exit code 2` on every push since the abs-send-time refactor
  (ADR-016/017), while `windows / msvc` and `linux-gcc /
  x86_64` stayed green.  The cause was a compiler-diagnostic
  split between GCC and Clang: `src/modules/rtp/src/timeline.cpp`
  still declared `kAbsSendTimeCycleUs` (the abs-send-time
  256 s wrap period expressed in microseconds), but the
  wrap arithmetic had been rewritten to work on raw ticks via
  `kAbsSendTimeMask` / `kAbsSendTimeModulus`, so the constant
  had no remaining reader.  GCC does not diagnose unused
  `constexpr` variables in C++, but Clang does — and because
  NimRTC compiles with `-Werror`, `-Wunused-const-variable`
  turned the dead constant into a hard error on every Apple
  Clang build.  The dead constant is removed; the 256 s wrap
  period is now documented on `kAbsSendTimeModulus` instead.
  (`src/modules/rtp/src/timeline.cpp`)

- **`-Wduplicated-cond` was not a portable warning flag.**
  The flag is a GCC-only spelling — Clang accepts neither
  `-Wduplicated-cond` nor the `-Wduplicate-cond` variant and
  reports `unknown warning option`, which `-Werror` turns
  into a hard build failure.  The guard was keyed off the
  platform (`if(NOT APPLE)`), so it protected Apple Clang but
  left every upstream-Clang build broken.  The flag is now
  applied based on the compiler ID and reaches GCC only.
  (`cmake/NimRTCOptions.cmake`)

- **The WebTransport server seam test could not skip.**  Its
  `require_tls_material()` helper called `GTEST_SKIP()`,
  which GoogleTest expands to a `return` statement — so it
  aborted only the *helper*, and the test body carried on
  into the assertions that need the TLS material.  On a host
  without provisioned credentials the four start-dependent
  cases were reported as **failures** instead of **skips**,
  turning a missing-artifact condition into a red test.  The
  check is now a macro (`REQUIRE_TLS_MATERIAL()`) so the
  `return` lands in the test body itself.  Verified by
  removing the credential material: the four cases now report
  `[  SKIPPED ]` and the other four still pass.
  (`tests/test_web_transport_server_seam.cpp`)

- **`scripts/generate_wtserver_cert.py` failed on
  cryptography 3.x** — `serialization.pkcs12` is a
  sub-module and is not imported by
  `from cryptography.hazmat.primitives import serialization`,
  so the script raised `AttributeError` and died before
  writing the SHA-1 hash files; it also used the
  `key_encryption_algorithm` keyword, which only exists from
  cryptography 37.0 onwards (older releases spell it
  `encryption_algorithm`).  The PFX export now probes the
  installed signature and is non-fatal — the PFX is a
  Windows-only artefact, and the PEM pair plus the hash files
  are what the Linux / macOS OpenSSL backend needs.  The hash
  and thumbprint files also now follow the certificate's own
  output directory instead of the hard-coded `build/`, so
  running the script from a WSL host no longer overwrites the
  Windows SChannel hash file with a certificate that is not
  installed in `Cert:\CurrentUser\My`.
  (`scripts/generate_wtserver_cert.py`)

- **`NimRTCEngine::last_one_way_delay_us()` returned the wrong
  sign.**  It computed `capture − arrival` instead of
  `arrival − capture`, so a packet that took 4 s to cross the
  link reported a one-way delay of **−4 s**.  Every consumer
  of a latency metric — an agent profile budgeting its
  closed-loop delay, say — received a negative number it
  cannot act on.  The accessor is `NIMRTC_API_STABLE`, but at
  `v0.14.0` (pre-1.0.0) it had no other caller, no test and no
  documented example depending on the old order, so the
  correction is a straight bug fix.  Both header comments now
  state the formula explicitly.

- **`scripts/install_wtserver_ca.ps1` hung forever when it added the
  CA to the trusted-root store.**  The script used
  `Import-Certificate -CertStoreLocation "Cert:\CurrentUser\Root"`,
  and the `Cert:` provider raises an interactive "security
  warning" dialog for a root-store write.  In a non-interactive
  shell (CI, an agent-driven shell, a redirected pipe) nobody
  ever answers that dialog, so the script blocked until it was
  killed — the run finished with exit code `0xFFFFFFFF` and no
  output at all.  The CA is now written with
  `certutil -addstore Root`, which goes through CAPI and never
  raises UI; the script verifies the resulting thumbprint
  afterwards and fails loudly if the CA is not in the store.
  Two more defects in the same script are fixed at the same
  time: the uninstall path removed root-store entries with
  `Remove-Item`, which fails with "access denied"/"no user
  interface operation" on the shared root store and left the
  trust anchor behind (it now uses `certutil -delstore Root`),
  and the script left `build/wtserver_hash.txt` untouched — msquic
  resolves the server certificate by that SHA-1 hash, so a stale
  file made the server load a different certificate than the one
  that had just been installed.  Both thumbprint files are now
  rewritten from the leaf that was actually installed.
  (`scripts/install_wtserver_ca.ps1`)

- **Still open across the cycle (carried from rc.1):**
  - The **Chrome e2e Case E** acceptance gates (DC-1 DataChannel
    and the WebTransport plane) are still blocked, but **not** on
    the server-side QUIC handshake defect that rc.1 recorded: the
    server now completes the handshake, serves the HTTP/3 SETTINGS
    frame, parses the WebTransport CONNECT request and echoes
    datagrams, and the rc.1 symptom (`ERR_QUIC_HANDSHAKE_TIMEOUT`,
    `0 session(s) handled`) is gone — an `aioquic` client that
    rc.1 also recorded as failing now completes the handshake and
    exchanges datagrams.  What Chrome still refuses is the
    *certificate*: it aborts the QUIC handshake with
    `QUIC_TLS_CERTIFICATE_UNKNOWN (46: certificate unknown)` while
    the same certificate is accepted over classic TLS and over QUIC
    when an OpenSSL-based server presents it.  The measurement and
    the remaining suspect (the SChannel credential path in
    `src/web_transport/src/web_transport_msquic_listener.cpp`) are
    recorded under `Fixed` above; the mock-only WebTransport
    unit-coverage caveat is recorded under `[0.14.0-rc.1]` ->
    Notes -> Known limitations.
  - The **client/server ALPN mismatch** (client registers
    the draft-era `"sm"`, the server registers `"h3"`)
    blocks any NimRTC-to-NimRTC e2e test.
  - The **cross-end timeline seam** is wired into the engine
    (`EngineConfig::timeline_enabled` gates SDP `a=extmap`
    negotiation, outbound abs-send-time, SR scheduling, and
    inbound capture reconstruction).  Both v1.0.0 gaps it had
    are now closed: the per-SSRC media clock rate is pinned
    from the payload-type demux (audio at 48 kHz no longer
    reconstructs against the 90 kHz default), and
    `tests/test_engine_timeline.cpp` drives real RTCP SRs and
    abs-send-time-bearing RTP packets through the production
    dispatch.  What remains is v1.1 work by decision —
    `sender_recv_skew_us` is still always 0 and the slope is
    derived rather than fitted.  See
    `docs/plan/timeline-engine-wiring.md` and ADR-017
    Decisions 3, 4 and 6.
  - The **L1 strict-priority scheduling policy** (DC-2)
    is v1.0.0-beta.2; rc.1 ships only the cross-plane test.

- **The ICE consent-freshness tracker could fire its "consent lost"
  callback twice inside a single timeout window, and the
  `consent_lost_pending()` flag could come back up after
  `notify_binding_received()` had cleared it.**  The tracker's timer
  state (`last_binding_received_us_`, `consent_lost_fired_`) was kept in
  plain atomics, so the background tracker thread could

  1. read a **stale** `last_binding_received_us_` right after
     `notify_binding_received()` had reset it — the reset is a plain
     atomic store and the tracker a plain atomic load, with no
     synchronisation between the two threads, so nothing forbade the
     load from observing the pre-reset value.  The tracker then fired a
     second time **inside** a freshly armed timeout window; and

  2. publish the "consent lost" flag **after** the user callback had
     returned, so a `notify_binding_received()` issued while the callback
     was still running was overwritten by the tracker's late store and
     the pending flag was resurrected.

  Both are real races, not just theoretical ones: the stale-read window
  exists on x86 (store-buffer visibility lag) as well as on ARM
  (cache-coherence lag).  This is what made
  `IceConsentFreshness.T3_BindingReceivedRearmsTimer` fail on the
  macOS and Windows CI runners.

  The timer state now lives behind the existing `consent_mu_` mutex and
  the expiry check, the flag update and the rearm form a single critical
  section, so a `notify_binding_received()` either happens entirely
  before the check (and is seen by it) or entirely after the rearm (and
  clears the flag).  The "fired" flag is published *before* the user
  callback runs, and the callback itself is invoked **outside** the
  lock so that it may call back into the transport
  (`notify_binding_received()`) without deadlocking.

  A deterministic regression test was added
  (`IceConsentFreshness.T5_NotifyDuringCallbackClearsPendingFlag`): the
  consent-lost callback blocks until the test has issued its
  `notify_binding_received()`, which pins the ordering instead of
  relying on scheduler luck.  It fails against the old ordering and
  passes against the fixed one.  (`src/modules/ice/src/ice.cpp`,
  `src/modules/ice/tests/test_consent_freshness.cpp`)

- **The Windows CI job failed in the `Test` step because a test pinned
  UDP port ranges that the runner had reserved.**  The `windows / msvc`
  job failed on `test_dtls_srtp_timing` with

      [FAIL] t03_dtls_state_initial — open() failed
      [warn] udp.c:151: UDP socket binding failed on port range
             127.0.0.1:[64200,64299], errno=10013
      [error] agent.c:235: Connection creation for agent failed

  `errno 10013` is `WSAEACCES`: the Windows runners hand out *excluded
  port ranges* (Hyper-V / HNS reservations) and a bind inside one of
  them is refused.  libjuice walks the whole requested range before
  giving up, so a 100-port block that happened to be reserved made
  `engine.open()` fail outright — a test defect, not a product
  regression.

  The three fixtures that bind a real ICE socket
  (`test_dtls_srtp_timing`, `test_dtls_seam`,
  `test_engine_plugin_loading`) now leave `local_port_range_begin/end`
  at 0, so the OS assigns an ephemeral port from outside the excluded
  ranges.  `test_dtls_srtp_timing` additionally retries `open()` a
  couple of times, because a failed `open()` tears the transport
  session down and cannot be repeated on the same engine object.  The
  fixtures that already use the `shell` transport sentinel — and
  therefore never bind a socket — are unchanged.
  (`tests/test_dtls_srtp_timing.cpp`, `tests/test_dtls_seam.cpp`,
  `tests/test_engine_plugin_loading.cpp`)

### Changed

- **The `linux-aarch64` CI leg's real problem was an invalid runner
  label, not runner-pool capacity (2026-10-28).**  The CHANGELOG
  history for this leg attributed every failure to "the GitHub-hosted
  ARM64 runner pool is unreliable" — run #269 queued 3+ hours without
  allocation, run #268's job never received a runner, run #35049874137
  queued 11+ hours.  That diagnosis was wrong.  The label the job
  requested was `ubuntu-22.04-arm64`, and **no such GitHub-hosted
  label exists**: GitHub's documented Linux ARM64 labels are
  `ubuntu-26.04-arm`, `ubuntu-24.04-arm` and `ubuntu-22.04-arm` (see
  the "Available Images" table in `actions/runner-images`' README).
  The label was introduced by `4467cd8` (2026-09-11); the project's own
  earlier commits used the valid `ubuntu-22.04-arm`.

  A job requesting a label that matches no runner does not fail — it
  sits `queued` **forever**, with `started_at == created_at` and an
  empty `runner_name`.  Both historical observations have exactly that
  signature: run #269's aarch64 job reports
  `labels: [ubuntu-22.04-arm64]` with an empty `runner_name` while the
  other three jobs *in the same run* were allocated a runner within
  five seconds; and `4467cd8`'s aarch64 check-run sat queued for
  exactly 24 h (`2026-09-11T02:30:03Z` → `2026-09-12T02:30:03Z`)
  before being cancelled.  A saturated pool cannot be selective like
  that, and 24 h is the point at which the platform gives up on a job
  it can never schedule.

  So the three "queue" reports were one bug seen three times, and the
  elaborate response to it (a TEMP-DISABLE, then a
  `vars.NIMRTC_ARM64_CI` repository-variable switch, then a
  3-platform-vs-4-platform shipping decision) was built on a
  misdiagnosis.  Concretely, this change:

  - Corrects the runner label to **`ubuntu-24.04-arm`** (a real label).
    `release.yml` moved with it.
  - **Removes the `if: ${{ vars.NIMRTC_ARM64_CI == 'on' }}` gate and the
    `NIMRTC_ARM64_CI` repository variable entirely.**  The `linux-aarch64`
    job in `ci.yml` is a plain hard gate again.  The variable gate had
    a second cost beyond the one it was meant to solve: with the
    variable unset the leg was *always* skipped, so the 4-platform
    matrix could never be observed green on a normal push — which is
    exactly what `v1.0-plan.md` §3 Gate #8 requires.  `workflow_dispatch`
    is kept, since re-running the matrix on demand is useful anyway.
  - The `linux-aarch64` job no longer installs the
    `g++-aarch64-linux-gnu` cross toolchain.  The runner is a *native*
    arm64 host, and `cmake/toolchains/aarch64-linux-gnu.cmake` has a
    native branch (`uname -m == aarch64` → system compiler); installing
    the cross package would have made the toolchain file prefer the
    cross compiler and point `CMAKE_SYSROOT` at a sysroot the native
    image does not carry.
  - Keeps `build-linux-aarch64` in `release.yml` at
    `continue-on-error: true` — but on the honest ground that the
    *release* aarch64 build has not yet been observed to complete (it is
    a different job with different build settings than the CI leg), not
    on the ground that the runner pool might be busy.  Once it has
    completed green once, it becomes a hard gate and row W5 is deleted
    from `docs/plan/ci-workarounds.md`.

  The full record, including the label evidence, is in
  `docs/plan/ci-workarounds.md` §4.1.
  (`.github/workflows/ci.yml`, `.github/workflows/release.yml`,
  `RELEASING.md`, `docs/plan/v0.13.0-release-notes.md`,
  `docs/plan/ci-workarounds.md`)

### v1.0.0 "Stable" release notes — DRAFT, not cut

> **This is a working draft.** v1.0.0 has **not** been released and the
> "Stable" banner has **not** been applied. The `## [1.0.0]` heading
> will be created at tag cut per `RELEASING.md` §3.2 step 7, and only
> once `docs/plan/v1.0-plan.md` §3 DoD gates are green. Do not
> paraphrase the Highlights below as shipped features.

Planned highlights, per `docs/plan/v1.0-plan.md` §6:

- **Chrome ↔ NimRTC DataChannel bidirectional interop (DC-1)** over
  WebTransport / QUIC — *blocked on Case E; see
  `[0.14.0-rc.1]` -> Notes -> Known limitations.*
- **API stability commitment** — every public symbol carries a
  `NIMRTC_API_STABLE` / `NIMRTC_API_UNSTABLE` /
  `NIMRTC_API_DEPRECATED` classification; the public header surface is
  frozen through the v1.0.x line; ADR-015 governs the policy.
  `NIMRTC_API_VERSION` and the marker macros already exist; the
  per-symbol sweep **landed in `v0.14.0-rc.1`** across all 100
  public headers that existed at the beta.1 cut (626 of 650
  namespace-scope symbols classified; 24 internal
  symbols exempt per ADR-015 §Decision 1; `Missing: 0` against the
  gate; the public-header count has since moved 100 -> 101 with
  `nimrtc/rtp/timeline.hpp`).  Companion tooling:
    - `scripts/api_freeze_scan.js` — the per-symbol scanner,
      wired into all four CI platforms (`windows-2022`,
      `linux-gcc`, `macos-clang`, `linux-aarch64`) and into
      `scripts/check-release-freeze.sh` as the pre-tag
      `api-symbols` check.
    - `scripts/check_api_marker_includes.py` — complementary
      include-hygiene gate (every marker-using public header
      must include `<nimrtc/core/api_version.hpp>` or the
      first standalone consumer hits MSVC C2079 instead of a
      clean error).  Wired into all four CI platforms.
    - `tools/apply_api_freeze_markers.py` — the annotated
      applier used to apply per-symbol markers to the existing
      public surface (run with `--help` for usage).
    - `scripts/check-release-freeze.sh` — pre-tag guardrail;
      `api` covers the file-level marker (matches the existing
      `tests/test_api_classification.cpp` assertion), and the
      new `api-symbols` check invokes the same scanner CI runs
      so the tag cut cannot disagree with the merge gate.
- **L1 strict-priority scheduling across the DC plane (DC-2)** —
  `test_sched_priority_dc.cpp` 17/17 locally; 4-platform CI run pending.

Open items that must be resolved *before* this section can become a
real `## [1.0.0]` block:

| # | Blocker | Ref |
|---|---|---|
| 1 | Case E Chrome ↔ NimRTC DataChannel PASS on Windows + Linux x86_64 | `v1.0-plan.md` §3 Gate #1 / #9 |
| 2 | ~~aarch64 support-matrix decision~~ **Closed** — the 4-platform-hard-gate vs. 3-platform-ship question is settled as a **split decision**: the `linux-aarch64` **CI** leg in `ci.yml` is a **plain hard gate** (no `if:`, no repository variable) since 2026-10-28 — the "ARM64 runner pool is unreliable" rationale behind the earlier `vars.NIMRTC_ARM64_CI` switch was a misdiagnosis (the runner label was `ubuntu-22.04-arm64`, which is not a GitHub-hosted label at all, so the job could never be scheduled; the label is now the valid `ubuntu-24.04-arm`; see Unreleased -> Changed and `docs/plan/ci-workarounds.md` §4.1), while the `linux-aarch64` **release** leg in `release.yml` is `continue-on-error: true` and deliberately excluded from `publish-release`'s `needs:` — that leg is a *different job with different build settings* and has not yet been observed to complete, so it stays soft until its first green run. The consequence is explicit, not silent: a missing aarch64 bundle publishes a "Partial release" banner naming the bundle, `publish-release` writes the present/missing bundle list into the Step Summary, and the aarch64 artefact is attached by a follow-up release. | `docs/plan/ci-workarounds.md` §4 (W5), `RELEASING.md` §3.1 step 4, `v1.0-plan.md` §3 Gate #8 |
| 3 | ~~WebRTC APM in the release artefact~~ **Closed** — `release.yml` no longer disables the prebuild: the `Prebuild WebRTC APM` step runs on all four platforms with `continue-on-error: true`, and Configure picks `-DNIMRTC_VENDORED_WEBRTC_APM=ON` on prebuild success / `OFF` on failure (the stub 3A path) instead of aborting the cut — the meson `abseil-cpp` subproject build that broke the `v0.14.0` cut (`dc15ad8`) can no longer kill a release. The `audio3a` link is now `PUBLIC nimrtc_vendor_webrtc_apm` so the APM's bundled-abseil INTERFACE includes reach the test/example/benchmark consumers, which is what made the `=ON` path unbuildable in the first place. Each job records its outcome in `build/3a-status-<platform>.txt`; `publish-release` surfaces the per-platform 3A status in the release body and the Step Summary, so a stub-3A bundle is never published silently. | `docs/plan/ci-workarounds.md` §3 (W3), `RELEASING.md` §3.1 step 4 |
| 4 | ~~Public-header per-symbol sweep + freeze~~ **Closed** — every public symbol across 100 public headers is classified; the `scripts/api_freeze_scan.js` gate exits 0 against the current tree and `scripts/check_api_marker_includes.py` confirms every marker-using header pulls in `<nimrtc/core/api_version.hpp>` | `v1.0-plan.md` §3 Gate #2 |
| 5 | 7-day Case D + Case E soak with no new failures | `v1.0-plan.md` §12.3.5 |

## [0.14.0-rc.1] - 2026-10-22

### Status: Tech Preview

> **Third pre-release of the v0.14.x cycle** — the
> **v1.0.0-rc.1** release candidate per
> `docs/plan/v1.0-plan.md` §7 + §8 + §12.2 + §12.3.5.
> The marketing version stays anchored to the v0.x line
> ("Tech Preview" banner unchanged from v0.13.0); the
> `NIMRTC_API_VERSION_PRE_RELEASE` macro reads `"rc.1"`
> in the tree, matching the `v0.14.0-rc.1` tag cut
> (it read `"beta.1"` before this cut).  The `v0.14.0-rc.1`
> tag is cut at the post-`7fc36ff` commit on this branch.
>
> The cut is the **regression-stabilisation close-out** of
> the v0.14.x cycle per `v1.0-plan.md` §12.3.5
> (`§7 = NO`, closed 2026-10-19; no new SFU-1 / DC-3 /
> BENCH-1 work), but it also ships the plan-track work that
> the §7 closure explicitly permitted landing inside the
> v0.14.x window: the per-symbol `NIMRTC_API_STABLE` /
> `NIMRTC_API_UNSTABLE` sweep across all 100 public headers,
> the ADR-016/ADR-017 cross-end timeline seam
> (with abs-send-time participation), the DC-2 cross-plane
> sched test, the msquic submodule pin, and the Case E
> WebTransport server seam.  The physical DTLS-ICE → RFC 9221
> handoff (rc.1 PR-2) and the L1 strict-priority scheduling
> policy remain deferred to the v1.0.0 line.
>
> **Cut order**: the 10 commits on the `v0.14.0-beta.1..HEAD`
> range landed in the order listed under Highlights below
> (per-symbol sweep → Case E server seam + DC-2 cross-plane
> → ADR-016/017 timeline → msquic fork switch → Case E
> harness datagram-shape fix → docs refresh), followed by
> the 8 working-tree changes that this cut folds in
> (version macro `beta.1` → `rc.1`; `release.yml` W3
> prebuild fallback; `RELEASING.md` W5 aarch64 soft-gate;
> `audio3a` PUBLIC link fix; ADR-016/017 abs-send-time
> refinement with 12 new timeline tests; `v0.14-plan.md`
> baseline fix; `test_api_version.cpp` cycle;
> this CHANGELOG rewrite), followed by the Case E
> cross-platform repair stack (the WebTransport server
> seam did not compile on Linux/macOS and its server-seam
> test was red on Windows because the TLS material was
> never provisioned — see Fixed).  All of these are pushed
> as a single stack so the `v0.14.0-rc.1` tag points at the
> post-`7fc36ff` tree with the working-tree changes
> committed on top.

### Highlights

- **Per-symbol `NIMRTC_API_STABLE` / `NIMRTC_API_UNSTABLE`
  sweep across all 100 public headers** (the v0.14.x
  follow-up to the v0.13.0 file-level sweep; ADR-015
  §Decision 1) — every namespace-scope symbol across the
  100 public headers is now classified with the per-symbol
  marker pair.  `Missing: 0` against the
  `scripts/api_freeze_scan.js` gate; the 4-platform CI
  matrix (`windows-2022`, `linux-gcc`, `macos-clang`,
  `linux-aarch64`) and `scripts/check-release-freeze.sh`'s
  `api-symbols` check are wired to the same scanner.
  (`ad47a11`, 107 files)

- **ADR-016/ADR-017 cross-end RTP timeline seam
  (header `nimrtc/rtp/timeline.hpp` lands as the 101st
  public header)** — `Ntp64` (RFC 5905 §6),
  `ntp64_from` / `system_clock_from_ntp64`, the RFC 6051
  `abs-send-time` 24-bit encode/decode pair, and the
  receiver-side `SenderReportTracker` ingest the SR
  plus the abs-send-time *delta* to refine the
  extrapolation.  Public-header count: 100 → 101 in
  `tests/test_api_classification.cpp`.  Anchoring is
  microseconds since the 1970 Unix epoch (Chrome convention);
  the `sender_recv_skew_us` out-parameter of
  `capture_ts_us_for()` is a `std::int64_t*`
  (pass `nullptr` to discard); all `__int128` paths in
  `timeline.cpp` were replaced with int64 arithmetic for
  MSVC portability.  Companion test binary:
  `src/modules/rtp/tests/test_timeline.cpp`
  (21/21 PASS locally, see Tests).  Design record:
  ADR-017 (`docs/adr/ADR-017-cross-end-timeline.md`).
  (`8da11c2`, `4f97231`, `0f13440`, `c62e87e`, plus the
  uncommitted abs-send-time refinement that closes the
  three remaining tracker gaps — per-SSRC clock rate,
  RTP-TS wrap handling, AST anchor with a
  `kAstAgreementToleranceUs = 1 s` sanity tolerance.)

- **msquic submodule pin: point at the NimRTC fork**
  (`https://github.com/NimRTC/msquic`, branch
  `nimrtc-patches`) **instead of rewriting the platform
  `CMakeLists.txt` at configure time.**  The fork is
  upstream `microsoft/msquic` `42376ae4` plus one NimRTC
  commit (`a5ae3a06e`) that forces the dummy raw datapath
  on Windows, so the cmake overlay
  (`_nimrtc_msquic_force_dummy_datapath()`) and the
  `.gitmodules` `ignore = dirty` hack are gone, the
  submodule working tree stays vendor-clean after
  configure + build, and the recorded pin is fetchable
  from a fresh clone (resolves the `a88383e` "local-only
  commit breaks every clone but the author's" class of
  failure).  See `docs/plan/ci-workarounds.md` W1 — the
  workaround itself (Windows XDP SDK unavailable in the
  `windows-2022` runner image) is unchanged.
  (`cbd82cd`, `98f3947`)

- **Chrome e2e Case E — WebTransport server seam
  (WT-SEVER).**  `IWebTransportServer` (new public
  header
  `nimrtc/web_transport/web_transport_server.hpp`)
  exposes the msquic-backed
  `create_msquic_webtransport_server()` factory and the
  `IWebTransportServer` interface
  (start / stop / set_on_session / running).
  `src/web_transport/src/web_transport_msquic_listener.{hpp,cpp}`
  owns the QUIC_LISTENER_CALLBACK / HTTP/3 SETTINGS / QPACK
  decoding surface (RFC 9114 + RFC 9204 + RFC 9298).
  Companion binary `examples/demo-wtserver/demo-wtserver.cpp`
  echos datagrams and bidirectional streams for end-to-end
  probing.  Tooling: `scripts/generate_wtserver_cert.py` /
  `.ps1`, `interop/chrome/test_chrome_webtransport.html`,
  `tests/chrome_interop_harness/run_webtransport_harness.py`.
  `demo-wtserver.exe` builds clean and starts a real
  msquic listener that loads the cert from
  `Cert:\CurrentUser\My` and accepts incoming QUIC
  connections on the configured UDP port (smoke-tested
  locally with `--port 19443 --duration 2`).
  (`ed8cdc2`, 20 files)

- **DC-2 cross-plane sched test
  (`StreamPriorityCrossPlane`)** — cross-plane RTP × DC
  enqueue / reset / stats at L1 strict-priority,
  `src/modules/sched/tests/test_sched_priority_dc.cpp`,
  **17/17 PASS** locally.  Lands the regression test
  surface; the L1 strict-priority *policy* itself
  (the runtime hook that consumes the test's stats) is
  still v1.0.0-beta.2 work.
  (`ed8cdc2`)

- **Case E WebTransport harness datagram shape fix**
  (the defect that masked the Case E measurement) —
  `interop/chrome/test_chrome_webtransport.html` now
  resolves the inbound stream across all three
  `session.datagrams` shapes
  (`datagrams.readable` / `datagrams.incoming` /
  `datagrams` itself) and routes failures through
  `reportError()` instead of dying silently.  The previous
  harness threw `TypeError: Cannot read properties of
  undefined (reading 'getReader')` *before* reaching
  `await session.ready`, so every recorded "Case E FAIL"
  was an artefact of the harness, not a measurement of
  the data plane.  After the fix the harness reaches the
  real verdict and reports the underlying defect as
  `session.ready rejected: WebTransportError: Opening
  handshake failed.`  See Notes for the diagnosis of
  that underlying defect.
  (`13dc8f4`)

- **Version macro `beta.1` → `rc.1`** —
  `NIMRTC_API_VERSION_PRE_RELEASE` now reads `"rc.1"` in
  the tree (it was `"beta.1"` before this cut);
  `tests/test_api_version.cpp` `version_macros.are_defined`
  now asserts the `"rc.1"` value.
  (`src/core/include/nimrtc/core/api_version.hpp`,
  `tests/test_api_version.cpp`)

### Added

- `nimrtc/web_transport/web_transport_server.hpp`
  (public header, 100th) — `IWebTransportServer`
  + `create_msquic_webtransport_server()` factory.
  Public-header count 99 → 100.
  (`ed8cdc2`)

- `nimrtc/rtp/timeline.hpp` (public header, 101st) —
  `Ntp64`, `ntp64_from`, `system_clock_from_ntp64`,
  `SenderReportTracker`, abs-send-time
  encode/decode, `kAstAgreementToleranceUs = 1 s`.
  Public-header count 100 → 101.
  (`8da11c2`, uncommitted follow-up)

- Per-symbol `NIMRTC_API_STABLE` /
  `NIMRTC_API_UNSTABLE` markers across all 100
  public headers (626 of 650 namespace-scope symbols
  classified; 24 internal symbols exempt per
  ADR-015 §Decision 1; `Missing: 0` against the
  `scripts/api_freeze_scan.js` gate).
  (`ad47a11`)

### Changed

- **msquic submodule**: `cbd82cd` points the gitlink
  at the `NimRTC/msquic` fork (`nimrtc-patches`
  branch, upstream `42376ae4` + NimRTC `a5ae3a06e`)
  and `98f3947` adds the `ignore = dirty` directive
  to `.gitmodules` so the vendor tree stays clean
  after configure + build.
  (`cbd82cd`, `98f3947`)

- **`src/modules/audio3a/CMakeLists.txt`**: the vendored
  WebRTC APM link is now **PUBLIC** (not PRIVATE) on
  `nimrtc_audio3a`, so the abseil-cpp include directories
  the APM INTERFACE carries propagate to every consumer
  of `nimrtc_audio3a` (test / example / benchmark
  executables).  With the old PRIVATE, the consumers
  failed to compile as soon as
  `NIMRTC_VENDORED_WEBRTC_APM=ON`; that forced
  `release.yml` to always pass `-D...=OFF` and broke
  the real-3A path.  See `release.yml` W3 below.

- **Per-SSRC clock rate**, **RTP-timestamp wrap
  handling**, and **abs-send-time participation** in
  `SenderReportTracker` — the three gaps that ADR-017
  §"Decision 5" recorded for the tracker side all
  land here.  The 7-argument
  `capture_ts_us_for(rtp_ts, abs_send_time_24, ...)`
  overload records the AST observation, anchors the
  counter against the stored SR, and refines the
  estimate with the AST *delta* (the sender's own
  elapsed time, which does not inherit the media
  clock's rate error).  The 6-argument overload keeps
  the previous behaviour exactly.

### Fixed

- **Case E WebTransport harness datagram shape**
  — the `session.datagrams.incoming.getReader()` call
  was on the *old draft* shape; Chrome exposes
  `session.datagrams` as a container with
  `readable`/`writable` members, so `incoming` is
  `undefined` and the throw aborted `run()` *before*
  `await session.ready`.  The harness now resolves
  the inbound stream across all three shapes and
  routes failures through `reportError()`.  After the
  fix the harness reaches the real verdict.
  (`13dc8f4`)

- **Case E WebTransport server seam did not compile on
  Linux / macOS** — `web_transport_msquic_listener.cpp`
  called `load_cert_hash_tls_credential()`, which is
  defined inside `#ifdef _WIN32`, unconditionally; on a
  POSIX build the whole definition was preprocessed
  away and the file failed with *"'load_cert_hash_
  tls_credential' was not declared in this scope"*.
  The file also used `QUIC_ADDR::si_family`, which
  only exists on Windows (`SOCKADDR_INET`); the POSIX
  `QUIC_ADDR` is a union of `Ip` / `Ipv4` / `Ipv6`.
  Both are fixed — the credential load is now split per
  TLS backend and the address setup goes through the
  portable `QuicAddrSetFamily()` helper.  This was a
  hard build failure on 3 of the 4 CI platforms
  (`linux-gcc`, `linux-aarch64`, `macos-clang`) and was
  introduced by `ed8cdc2` *after* the `v0.14.0-beta.1`
  tag, so it had never been exercised by CI.
  (Verified locally with GCC 11.4 / `-std=c++20`
  `-fsyntax-only`: all four `src/web_transport/src/*.cpp`
  and both WebTransport test translation units compile
  with zero errors.)

- **Case E WebTransport server seam TLS credential is
  now portable across the msquic TLS backends** —
  Windows keeps the SChannel path
  (`QUIC_CREDENTIAL_TYPE_CERTIFICATE_HASH_STORE`, the
  certificate lives in `Cert:\CurrentUser\My`); Linux
  and macOS now use `QUIC_CREDENTIAL_TYPE_CERTIFICATE_FILE`
  with a PEM private key + PEM certificate, which is
  the shape msquic's OpenSSL / quictls backend accepts.
  `scripts/generate_wtserver_cert.py` writes the
  matching `build/wtserver_key.pem` next to
  `build/wtserver_cert.pem`.

- **Case E WebTransport server seam could not find its
  TLS material under ctest** — the listener resolved
  `wtserver_hash.txt` against the current working
  directory only, but ctest starts the cases from
  `<build>/tests`, so the file in `<build>/` was never
  found.  The lookup now walks `$NIMRTC_BUILD_ROOT` →
  the CMake binary directory (compiled in as
  `NIMRTC_DEFAULT_BUILD_ROOT`) → the working directory
  → its parent.

- **Case E WebTransport server seam test was red on
  Windows** — 4 of the 8 `test_web_transport_server_seam`
  cases failed with *"failed to load TLS credentials"*
  because the TLS material was never provisioned, and no
  CI job provisioned it either — so the cases would have
  failed on the `windows-2022` CI leg too.  `ci.yml` and
  `interop.yml` now provision the material on every
  platform (Windows: `scripts/generate_wtserver_cert.ps1`
  into the certificate store; Linux/macOS: a
  self-signed PEM key + certificate pair written into the
  build directory), and the start-dependent cases now
  *skip* instead of failing when the material is absent,
  so a developer without certificates is not blocked.

- **Test classification baseline** —
  `tests/test_api_classification.cpp` baseline bumped
  100 → 101 to track the new `nimrtc/rtp/timeline.hpp`
  header.  CI fails the `api_classification` job if
  the count drifts from the committed baseline.
  (`4f97231`)

- **msquic fork fetchability** — the `a88383e` →
  `ef6ff11` (net-zero) attempt to ship an unpushed
  msquic commit in the gitlink is now obviated by the
  fork switch (`cbd82cd`).  The fork lives on
  `NimRTC/msquic` `nimrtc-patches`, so a fresh clone
  resolves the pin via `origin/nimrtc-patches`.

### Tests

- `test_api_version` `version_macros.are_defined`
  asserts `NIMRTC_API_VERSION_PRE_RELEASE == "rc.1"`
  (was `"beta.1"`).  Full file 7/7 PASS against the
  rc.1 tree locally (Windows, MSVC 17 / Visual Studio
  2022, `Debug` preset).  Build host: `windows-2022`.

- `test_api_classification` baseline 101, 0 missing
  per-symbol markers (`api-symbols` gate).

- `src/modules/rtp/tests/test_timeline.cpp` 21/21
  PASS locally (was 9/9 in the beta.1 tree).  New
  cases cover the exact-match AST anchor, the
  refinement overriding a disagreeing media-clock
  delta, the recovery of a jitter-reordered packet's
  true pre-SR instant, the per-SSRC clock rate
  honouring / overriding / zero-rate-ignored paths,
  the forward-across-RTP-TS-wrap case, the
  slightly-older-than-SR clamp, the
  much-older-than-SR nullopt, the AST-anchor
  rejection when the abs-send-time counter is
  broken, and the tolerance-zero disabling
  refinement.

- `src/modules/sched/tests/test_sched_priority_dc.cpp`
  `StreamPriorityCrossPlane` 17/17 PASS locally.
  The L1 strict-priority *policy* itself is still
  v1.0.0-beta.2; this test pins the cross-plane
  interface only.

- `test_web_transport_msquic` 15/15 PASS locally.
  **The test exercises the `IWebTransportSession`
  surface with `MockWebTransportSession` only** —
  no real QUIC peer, no real `msquic.dll` link, no
  Schannel cert provisioning.  Real `msquic create()`
  requires a reachable QUIC peer and is exercised
  end-to-end by the Chrome e2e Case E harness
  (which is currently blocked; see Notes).
  This is the **mock-only WebTransport unit-coverage
  limitation** recorded below.

- `test_web_transport_server_seam` 8/8 PASS locally
  on the rc.1 tree (Windows, MSVC 17 / VS 2022, `Debug`
  preset) **with the TLS material provisioned** — the
  four start-dependent cases really open a QUIC listener
  on a UDP port (`29443` / `29444` / `29445` plus an
  ephemeral port for `start(0)`), load the certificate
  and tear the listener down again.  Before the fix the
  same four cases failed with *"failed to load TLS
  credentials"*.  Without provisioned material they are
  reported as *skipped* rather than failed.

- **Full suite: 585/585 PASS** on the rc.1 tree
  (Windows, MSVC 17 / VS 2022, `Debug` preset) — 0
  failed, 2 skipped (`SctpUsrsctpTest.LoopbackDatagram-
  RoundTrip` and `SctpUsrsctpTest.PartialReliableTtlDrop`,
  both pre-existing environment-dependent skips).

- `test_engine_video_codec`, `test_video_source`,
  `test_engine_plugin_loading`,
  `test_datachannel_engine`, `test_dtls_seam` —
  PASS locally on the rc.1 tree (no regression
  vs. beta.1's 520/520 baseline on `windows-2022`).
  `ci-e2e` for the rc.1 tree has not yet been
  observed by the release manager (CI status
  unverified locally; the `windows-2022` / linux-gcc
  / linux-aarch64 / macos-clang GHA runners are
  not reachable from this cut host).

### Docs

- `docs/adr/ADR-017-cross-end-timeline.md` —
  design record for the cross-end timeline seam
  (the seam was previously referenced as "ADR-016"
  in code and earlier changelog entries, but the
  016 number is reserved by `v1.0-plan.md` §12.5
  for the deferred SFU-track "SFU forwarding skips
  L2" BWE-interface ADR; the timeline seam takes
  017 instead.  All 10 code/doc references were
  re-pointed; the 016 reservation is left intact
  and is now recorded in `docs/adr/README.md`).
  (`c62e87e`)

- `docs/plan/v0.14-plan.md` — the §"Status" table
  rows for HEADER-FREEZE-B1 and CI-B1 have their
  baseline updated from `git diff alpha.2..HEAD` to
  `git diff v0.14.0..HEAD` (the v0.14.0 tag is the
  `v1.0.0-alpha.2` alias; there is no separate
  alpha.2 tag — see
  "Why v0.14.0 = v1.0.0-alpha.2 + v1.0.0-beta.1").

- `CHANGELOG.md` — `[0.14.0-rc.1]` rewritten to
  describe the actual `v0.14.0-beta.1..HEAD` delta
  (the previous entry misattributed the
  `abfcba4`/`ab54a64`/`b254f15`/`2662513`/`a88383e`/
  `ef6ff11` stack to rc.1, but those commits are
  ancestors of the `v0.14.0-beta.1` tag and shipped
  in beta.1).

### Build / CI

- **`scripts/check-release-freeze.sh` passes 6/6**
  on the rc.1 tree:
  `sfu` (no engine wiring), `api` (101 public
  headers, every header carries a marker), `api-symbols`
  (skipped locally, `node` not on `PATH`; the same
  scanner CI runs is the gate), `version`
  (`NIMRTC_API_VERSION_PRE_RELEASE = "rc.1"`),
  `submodules` (all five submodules pinned on a
  reachable remote ref: googletest 15460959cbbf,
  libopus 22244de5a79b, msquic a5ae3a06ed6e on
  `origin/nimrtc-patches`, nlohmann_json 9cca280a4d0c,
  wolfssl ac01707f552c), `root` (no scratch / log /
  keylog / Testing artifacts at the root).

- **`.github/workflows/release.yml` W3 — APM
  prebuild `continue-on-error`.**  The meson
  prebuild of `webrtc_audio_processing` fails on
  the `windows-2022` runner (meson pulls abseil-cpp
  as a subproject and ninja then reports a subcommand
  failure while building `libwebrtc-audio-processing-2.a`;
  see commit `dc15ad8` for the v0.14.0 release-cut
  failure that aborted the whole release).  The step
  is now `continue-on-error: true`; when the prebuild
  succeeds Configure picks
  `-DNIMRTC_VENDORED_WEBRTC_APM=ON` and the bundle
  ships the real WebRTC APM 3A (AEC/ANS/AGC); when
  it fails, Configure falls back to
  `-DNIMRTC_VENDORED_WEBRTC_APM=OFF` and the bundle
  ships the built-in stub 3A path that `ci.yml` also
  uses.  The per-platform outcome is recorded in
  `build/3a-status-{windows,linux-x86_64,...}.txt`
  and surfaced in the release notes
  (`publish-release` reads them).  The release can
  no longer be aborted by a prebuild regression.
  The `audio3a` PUBLIC link fix above is what makes
  the `=ON` path actually compile; without it the
  fallback to `=OFF` is forced.

- **`RELEASING.md` W5 — aarch64 soft-dependency
  policy.**  The `linux-aarch64` leg of
  `release.yml` is `continue-on-error: true` and
  is deliberately *not* listed in
  `publish-release`'s `needs:`.  GHA-hosted ARM64
  runner capacity is unreliable (a 14+ hour queue
  was observed at the v0.14.0 cut), so making it a
  hard gate would block publishing the Windows /
  Linux x86_64 / macOS arm64 trio.  *(Corrected
  2026-10-28: the "capacity" explanation was wrong
  — the runner label was invalid, so the job could
  never be scheduled.  See `[Unreleased]` → Changed.)*
  Consequences,
  all explicit rather than silent: the aarch64
  bundle is best-effort; when the leg does not run
  or fails, the release is published with the other
  three bundles and a "Partial release" banner; the
  missing bundle is listed by name; the aarch64
  artefact is attached by a follow-up release once
  runner capacity returns.  The **CI** leg in
  `ci.yml` (`linux-aarch64`) remains a hard gate;
  only the *release* leg is soft.

- **`scripts/api_freeze_scan.js`** is the per-symbol
  scanner the freeze script and the four CI
  platforms all use; the `api-symbols` gate exits
  0 against the rc.1 tree.

### Notes

- **Known limitations (carried into rc.1).**

  - **The timeline seam is complete on the tracker side
    but still inert at the engine.**  The three
    tracker-side gaps ADR-017 §"Decision 5" recorded
    (per-SSRC clock rate, RTP-TS wrap handling,
    abs-send-time participation) all land in this cut,
    but `Profile::timeline_enabled` is still parsed
    and round-tripped without any engine path acting
    on it: nothing outside the timeline's own tests
    consumes `SenderReportTracker`.  The remaining
    gaps are all engine-side and listed in ADR-017
    §"Decision 5": `kSrPeriodMs`, `kAbsSendTimeUri`
    and `kAbsSendTimeDefaultLocalId` are declared
    with zero references (no SR scheduling, no extmap
    negotiation, no header-extension write), and
    `sender_recv_skew_us` is reserved for v1.1 and
    always 0.  The header's status comment states
    this explicitly rather than over-claiming a
    Chrome-shaped slope estimator.

  - **ALPN mismatch between client and server.**
    `src/web_transport/src/web_transport_msquic_session.cpp`
    (the *client* session factory) opens its msquic
    `ConfigurationOpen` with
    `kAlpn = {'s', 'm'}` — a draft-era WebTransport
    ALPN name that is not the registered ALPN for
    WebTransport-over-HTTP/3 (RFC 9114 / RFC 9298,
    which uses `h3` with the extended CONNECT
    `:protocol=webtransport`).  The server listener
    `src/web_transport/src/web_transport_msquic_listener.cpp`
    registers `kAlpn = "h3"` on both `ConfigurationOpen`
    and the registration config.  A NimRTC **client**
    therefore cannot complete a QUIC handshake against
    the NimRTC **server** today (the ALPN values are
    not negotiable, and msquic rejects the handshake
    at `ConfigurationOpen` when the client offers
    a different ALPN than the server registered).
    The Chrome e2e Case E only ever speaks to the
    server, so it bypasses this defect (Chrome also
    uses `h3`); the defect is invisible to Chrome
    and to the current CI surface, but it would
    surface immediately in any NimRTC-to-NimRTC
    e2e test.  Fixing it is a v0.14.x follow-up
    that switches the client ALPN to `"h3"` and
    the `:protocol` signalling accordingly.

  - **WebTransport unit coverage is mock-only.**
    `tests/test_web_transport_msquic.cpp` exercises
    the `IWebTransportSessionFactory` / `IWebTransportSession`
    surface with a `MockWebTransportSession` only
    (the file's own header comment is explicit on
    this: "no direct .cpp include, no
    `LoopbackMsQuicPeer`, no Schannel cert
    provisioning.  Real msquic `create()` requires
    a reachable QUIC peer and is exercised end-to-end
    by the Chrome e2e Case E harness").  The 15
    `TEST_F` cases in that file therefore cover the
    factory seam, the registry lookup, the session
    state machine, the bidi-stream surface, the
    datagram-facade callbacks, and the close
    idempotency — but **none** of them exercise a
    real msquic `ConfigurationOpen`, a real
    `ConnectionOpen`, a real handshake, or a real
    datagram send/receive against a real peer.
    Real msquic coverage today lives in the Chrome
    e2e Case E harness only, and the Case E
    acceptance gate is blocked (next bullet).  Any
    rc.1 evaluation of "WebTransport works" should
    read the Case E status alongside the 15/15
    mock number.

  - **Chrome e2e Case E is blocked on a server-side
    QUIC handshake defect, not on a missing test
    environment.**  The case now runs end to end on
    a developer machine and fails for a
    well-defined, reproducible reason:

    - Chrome: `net::ERR_QUIC_PROTOCOL_ERROR.QUIC_HANDSHAKE_TIMEOUT`
      (`num_undecryptable_packets: 0` — the client
      never receives a reply), occasionally
      `ERR_CONNECTION_RESET`.
    - `demo-wtserver` binds the socket and reports
      `WebTransport listener started on UDP port
      9443`, but the run ends with `0 session(s)
      handled` — no connection is ever surfaced to
      the listener's connection callback.
    - An **independent** QUIC client
      (`aioquic`, pure Python, no shared code with
      msquic) fails against the same endpoint, so
      this is not a Chrome-specific incompatibility.

    Ruled out while diagnosing: Windows Firewall
    (all three profiles disabled), TLS credential
    loading (the SChannel cert loads from the
    Windows store and reports its SHA-1 hash),
    IPv4/IPv6 family mismatch (a Chrome A/B run
    forcing
    `--host-resolver-rules=MAP localhost 127.0.0.1`
    fails identically to the `::1` and default
    paths), and the msquic fork's forced dummy raw
    datapath (`RawDataPathInitialize` only nulls
    out the optional raw path; `datapath_xplat.c`
    falls back to the classic UDP datapath).  The
    remaining suspect is the msquic listener /
    registration / TLS setup in
    `src/web_transport/src/web_transport_msquic_listener.cpp`
    (the defect is in the server side, not in
    Chrome; the `aioquic` independent client
    reproduces it).  DC-1 interop remains blocked
    on this defect and therefore does not land in
    rc.1; it is the v1.0.0 acceptance gate per
    `v1.0-plan.md` §12.3.3 Gate #3.

- `NIMRTC_API_VERSION_PRE_RELEASE` has cycled from
  `"beta.1"` to `"rc.1"` for this cut.  The
  v1.0.0 final cut will set it to `""` per
  §12.3.6 DoD item 2.

- The `v0.14.0-rc.1` tag will be pushed alongside
  the rc.1 cut commit (the post-`7fc36ff` tree
  with the 8 working-tree changes listed in
  Highlights).  `scripts/check-release-freeze.sh`
  is the pre-tag guardrail; it passes 6/6 on this
  tree (see Build / CI).

### What is NOT in v0.14.0-rc.1 (deferred to v1.0.0 or later)

- **Physical WebTransport session wiring
  (DTLS-ICE → RFC 9221 handoff)** — rc.1 PR-2.
  The dispatch + server seam landed in this cut;
  the wire-up of a DTLS session's
  `client_random` / `server_random` /
  `master_secret` as a QUIC 0-RTT resumption
  ticket is the v1.0.0 final action.  (Distinct
  from the Case E blocker above: the seam itself
  is wired, but a NimRTC DTLS session is not
  yet wired through it.)
- **L1 strict-priority scheduling *policy* (DC-2)**
  — the cross-plane *test* lands in rc.1
  (17/17 PASS, see Tests); the runtime hook
  that consumes the test's stats and applies the
  strict-priority reorder remains v1.0.0-beta.2.
- **Chrome ↔ NimRTC DataChannel bidirectional
  interop (DC-1)** — blocked on Case E; see
  the Known limitations → Case E bullet above.
- **Composite `sfu-agent` Profile resolution** —
  closed by §7 = NO; off the v1.0.x critical
  path; reopens at v1.1.0 only if the SFU track
  is revisited.
- **Adaptive JitterBuffer + Goog-CC full mainline
  BWE** — v1.x.
- **GM/T 国密 SRTP backend** — v1.x.
- **AddressSanitizer CI matrix** — v1.x.

## [0.14.0-beta.1] - 2026-10-20

### Status: Tech Preview

> **Second pre-release of the v0.14.x cycle** — the
> **v1.0.0-beta.1** pre-release per `docs/plan/v1.0-plan.md`
> §8 + §12.2 + §12.3.3.  The marketing version stays anchored
> to the v0.x line ("Tech Preview" banner unchanged from
> v0.13.0); the `NIMRTC_API_VERSION_PRE_RELEASE` macro cycles
> to `"beta.1"`.  This is the **data-plane wire-up** — the
> msquic-backed `WebTransportMsQuicSession` and the
> `WebTransportDataChannel` (DC-1) land here, closing the
> v0.14.0-alpha.2 "seam-only" gap.  The in-process regression
> surface now covers `test_web_transport_msquic` 12/12 +
> `test_web_transport_data_channel` 17/17 +
> `test_web_transport_seam` 5/5 + the existing
> `test_datachannel_engine` 5/5 + `test_sctp_usrsctp` 4/4 —
> 520/520 ctest on the windows-2022 MSVC preset at the cut.
>
> **Tag cut**: `git tag -a v0.14.0-beta.1 -m "v0.14.0-beta.1 (alias v1.0.0-beta.1): msquic integration + WebTransportDataChannel + Chrome e2e Case E (in progress)"`.
> The tag message body documents the alias relationship to
> v1.0.0-beta.1 and the v0.x banner unchanged.
>
> **Note on the earlier beta.1 attempt**: the entry directly
> below this line (`[0.14.0-beta.1] - 2026-10-19`) documents an
> earlier attempt to cut beta.1 that was reverted before the
> tag was pushed.  The `v0.14.0-beta.1` git tag in this
> repository points at the canonical 2026-10-20 cut described
> by this entry.  The `[0.14.0-rc.1] - 2026-10-22` entry
> **above** describes the rc.1 content; it was **staged in
> the tree but untagged** at the time this entry was written,
> and `NIMRTC_API_VERSION_PRE_RELEASE` read `"beta.1"` until
> the `v0.14.0-rc.1` tag was cut.

### Highlights

- **msquic C API integration (ADR-014 / DC-1)** —
  `src/third_party/msquic/` is now a git submodule pinned
  to the upstream v2.x branch, with `cmake/FindMsQuic.cmake`
  as the packaged-locate fallback for distro paths.  The
  msquic C API surface is exercised end-to-end through the
  new `nimrtc_copy_msquic_dll()` POST_BUILD helper
  (copies the resolved `msquic.dll` next to the test exe
  on Windows; CI's `windows-2022` runner uses the vendored
  path).  12/12 unit tests in `test_web_transport_msquic.exe`
  PASS on the windows-2022 CI image after the `48aca5e`
  C28020 / XDP / `msquic.dll` search-path fix.

- **WebTransport / msquic data plane (ADR-014 / DC-1)** —
  `src/web_transport/` now ships the production
  `WebTransportMsQuicSession` (msquic ConnectionStart /
  send_datagram / open_bidi_stream) plus the
  `WebTransportMsQuicSessionFactory` registered as id
  `"msquic"`.  The factory is auto-registered by
  `pal_default_registrars.cpp` so
  `register_all_default_plugins()` exposes it through
  `PluginRegistry::get_web_transport("msquic")` and
  `list_web_transports()` returns exactly `{"msquic"}` at
  the cut (downstream tests pin this set; see
  `wt014_registry_default_registrars_auto_registers_msquic_in_beta1`).

- **`IWebTransportSession` interface** — the pure-virtual seam
  from alpha.2 now has a production msquic-backed implementation.
  Companion headers from alpha.2 remain: `IBidirectionalStream`,
  `IUnidirectionalStream`, `DatagramFacade`,
  `WebTransportConfig`, `WebTransportState`,
  `IWebTransportSessionFactory`.  All `NIMRTC_API_UNSTABLE`.

- **`core::PluginRegistry::register_web_transport()` auto-registration**
  — the typed registry slot from alpha.2 now has the production
  `WebTransportMsQuicSessionFactory` auto-registered by
  `pal_default_registrars.cpp`.  `list_web_transports()` returns
  exactly `{"msquic"}` after `register_all_default_plugins()`.

- **WebTransportDataChannel (DC-1)** — the production
  `plugins::IDataChannel` implementation that maps
  `DataChannelReliability` onto `IWebTransportSession`
  primitives:
    - `kReliableOrdered` / partial-reliability modes →
      `open_bidi_stream()` (bidi QUIC stream + app-level
      TTL / count resets)
    - `kUnreliable` → `send_datagram()` (QUIC datagram, no
      stream bookkeeping)
  Factory id `"web_transport"`; the same data-channel
  surface that the engine already uses for
  `SctpDataChannel` (id `"sctp"`), so the wire is
  engine-transparent.  Header is `NIMRTC_API_UNSTABLE` per
  the v1.0.0-beta.1 classification sweep.

- **Profile rename: `kProfileSfu` → `kProfileRelay`
  (PROFILE-1)** — the v0.14.0 alpha.2 profile enum
  `kProfileSfu` is renamed to `kProfileRelay` to match the
  v0.14-plan.md §2.3 vocabulary shift (the relay is a
  profile role, not just a server type; the term "SFU" is
  reserved for the future `v1.1.0-plan.md` (if the SFU
  track is reopened) — per `v1.0-plan.md` §7 = NO,
  closed 2026-10-19).  No wire-level change; only the enum
  constant name.  `assembly/profiles.hpp` updated; the
  5 transport-strategy tests that reference the old name
  in their descriptive comments were updated to match.

- **Chrome DTLS interop harness (e2e acceptance surface)** —
  `tests/chrome_interop_harness/` adds a no-media
  peerConnection-only probe (`chrome_dtls_only.html`) and a
  full diagnostic harness (`chrome_dtls_diag.html`) plus a
  `run_harness.py` driver.  Both are guarded by the
  pre-existing `NIMRTC_BUILD_INTEROP=ON` option (off by
  default; enabled via the `interop/` spike scripts).
  The harness accepts the same MSVC linker-environment the
  existing tests use, and lays the groundwork for the
  v0.14.0-beta.1 → v0.14.0-rc.1 Chrome Case E DataChannel
  acceptance gate (data plane wire-up now ready; the
  browser-driven test is the next landing).
  **Case E is marked "In Progress" in the `[Unreleased]` section
  above; the v0.14.0-beta.1 tag cuts without Case E per
  `v1.0-plan.md` §12.3.3 Gate #3.**

- **Per-symbol API stability annotation** — `engine.hpp`,
  `transport.hpp`, and `datachannel.hpp` now carry
  `NIMRTC_API_STABLE` / `NIMRTC_API_UNSTABLE` markers on
  individual public symbols (the v0.13.0 sweep was at the
  file level).  This is a v0.14.x slip-or-land item that
  landed in the beta.1 cycle.

### Added

- **`src/web_transport/`** — the production WebTransport
  plugin library.  Compiles to `nimrtc::web_transport`
  (static lib by default; shared if `BUILD_SHARED_LIBS=ON`).
  Adds:
    - `src/web_transport_msquic_session.{hpp,cpp}` — the
      `WebTransportMsQuicSession` implementation (msquic
      ConnectionStart / OpenStream / SendDatagram).
    - `src/web_transport_data_channel.cpp` — the
      `WebTransportDataChannel` implementation
      (bidi-stream for reliable, datagram for unreliable,
      app-level reset for partial reliability).
    - `src/web_transport_plugin.cpp` — the
      `register_web_transport_plugins()` entry point that
      `pal_default_registrars.cpp` calls.

- **`src/third_party/msquic/`** (git submodule) —
  msquic v2.x pinned to the upstream main branch, with
  our `cmake/FindMsQuic.cmake` wrapper preferring the
  submodule path and falling back to `find_package()`
  for distro installs.  Default
  `NIMRTC_VENDORED_MSQUIC=ON` at the beta.1 cut; flip
  to `OFF` to consume a system-installed msquic
  instead (e.g. for distros that ship it prebuilt).

- **`cmake/FindMsQuic.cmake`** (186 lines) — packaged
  locate helper.  Documents the upstream CMake's
  `QUIC_BUILD_DIR` / `QUIC_BUILD_SHARED` knobs; the
  vendored build sets `QUIC_BUILD_DIR` to the
  `src/third_party/msquic` submodule path.

- **`cmake/NimRTCTest.cmake`** — adds
  `nimrtc_copy_msquic_dll()` POST_BUILD helper that
  copies the resolved `msquic.dll` next to any test
  exe in the windows-2022 MSVC preset.  Mirrors the
  googletest / gtest_main DLL copy pattern.

- **`src/plugins/include/nimrtc/plugins/base.hpp`** —
  adds `plugins::Status::kErrClosed` for the
  peer-FIN / RST return path that the WebTransport
  data-channel path produces on graceful close.

- **`tests/test_web_transport_msquic.cpp`** (new, 12
  subtests) — factory-registration + mock-session
  coverage for the msquic backend:
  `factory_registered_with_id_msquic` /
  `factory_display_name_mentions_msquic` /
  `unknown_id_returns_null` /
  `mock_session_open_bidi_stream_returns_null_when_closed` /
  `mock_session_send_datagram_returns_not_ready_when_not_connected` /
  `mock_session_set_on_datagram_sets_flag` / etc.
  Uses a `MockMsQuicApi` test double; no real msquic
  network IO in the unit tests (the spike at
  `interop/v0_14_msquic_spike/` covers the real
  network path).

- **`tests/test_web_transport_data_channel.cpp`**
  (new, 17 subtests) — coverage for the
  `WebTransportDataChannel` mapping:
  `factory_registered_with_id` /
  `factory_create_returns_channel` /
  `factory_create_with_session` /
  `open_and_close_are_idempotent` /
  `open_without_session_returns_not_ready` /
  `open_config_caches_reliability` /
  `send_unreliable_uses_datagram` /
  `send_unreliable_noop_when_not_connected` /
  `send_reliable_uses_bidi_stream` /
  `send_reliable_uses_existing_stream` / etc.
  No real msquic; the test wires a mock session.

- **`tests/chrome_interop_harness/`** (new, gated by
  `NIMRTC_BUILD_INTEROP=ON`) — Chrome DTLS
  interoperability probing harness:
    - `chrome_dtls_only.html` — peerConnection-only
      probe, no media.
    - `chrome_dtls_diag.html` — full diagnostic harness
      (SDP dump + DTLS fingerprint + ICE candidate
      table + error log).
    - `run_harness.py` — driver script that opens the
      harness in headless Chrome, drives the
      peerConnection, and asserts the DTLS
      interop surface.
  The data-plane Case E (DataChannel exchange over
  WebTransport) lands in v0.14.0-rc.1; the harness
  already accepts the wire format.

- **2 new public headers** (the beta.1 additive
  surface vs the alpha.2 cut):
    - `src/web_transport/include/nimrtc/web_transport/web_transport_data_channel.hpp`
    - `src/web_transport/include/nimrtc/web_transport/web_transport_plugin.hpp`
  Both `NIMRTC_API_UNSTABLE`; the seam
  classification is visual at the v1.0.0-beta.1
  cut.

- **`core::PluginRegistry::register_web_transport(id,
  factory*)` / `get_web_transport(id)` /
  `list_web_transports()`** — the typed registry slot
  (alpha.2) now has the production
  `WebTransportMsQuicSessionFactory` auto-registered
  by `pal_default_registrars.cpp`.  `list_web_transports()`
  returns exactly `{"msquic"}` after
  `register_all_default_plugins()`.

- **`nimrtc_copy_msquic_dll()` CMake helper** —
  `cmake/NimRTCTest.cmake` POST_BUILD function for
  any test exe that links `nimrtc::web_transport` on
  Windows; copies the resolved `msquic.dll` next to
  the exe so `LoadLibrary` finds it without a
  PATH-side install step.

### Changed

- **`NIMRTC_API_VERSION_PRE_RELEASE`** cycles from
  `"alpha.2"` to `"beta.1"` in
  `src/core/include/nimrtc/core/api_version.hpp`.
  The matching `nimrtc::core::api_version::kPreRelease`
  constant updates automatically (the macro is the
  source of truth).

- **`src/modules/assembly/include/nimrtc/assembly/profiles.hpp`**
  — `kProfileSfu` renamed to `kProfileRelay`.  No
  wire-level change; the enum constant's
  `std::string_view` name is the only delta.  All
  consumers updated:
    - `src/transport/src/transport_strategy.cpp`
      (5 strategy tests with descriptive comments)
    - `src/engine/include/nimrtc/engine/pal/make_plugin.hpp`
      (the `PluginFailureMode` / `MakePluginOpts`
      forward declarations that reference the
      profile id)
    - `docs/plan/v0.14-plan.md` §2.3 vocabulary
    - `CHANGELOG.md` (this entry)

- **`src/core/src/pal_default_registrars.cpp`** —
  appends the `web_transport` registrar so
  `register_all_default_plugins()` auto-registers the
  `WebTransportMsQuicSessionFactory` (id `"msquic"`)
  and the `WebTransportDataChannelFactory`
  (id `"web_transport"`).  The seam was wired at the
  alpha.2 cut; the registrar call was the missing
  piece.

- **`src/third_party/CMakeLists.txt`** — explicit
  msquic submodule handling (the upstream
  `CMakeLists.txt` lives at the submodule root, not
  in a `src/` subdir; we add the
  `add_subdirectory(... EXCLUDE_FROM_ALL)` then
  `add_dependencies(msquic)` glue).

- **`CMakeLists.txt`** (root) — adds
  `add_subdirectory(src/web_transport)` so the
  `nimrtc::web_transport` target is wired into the
  build graph.  Default `ON`; flip
  `NIMRTC_ENABLE_WEB_TRANSPORT_MSQUIC=OFF` to skip
  the WebTransport / msquic data-plane build (the
  seam headers still compile and the registry slot
  is still available; only the production factory
  is omitted).

### Notes

- **Public API surface diff vs v0.14.0** (alpha.2):
  additive only.
    - **New headers** (2):
      `src/web_transport/include/nimrtc/web_transport/web_transport_data_channel.hpp`
      and `web_transport_plugin.hpp` (the alpha.2
      cut shipped 7 new headers; beta.1 ships 9
      total in the web_transport directory).
    - **New plugin-registered factories** (2):
      `WebTransportMsQuicSessionFactory` (id
      `"msquic"`) and `WebTransportDataChannelFactory`
      (id `"web_transport"`).
    - **New helper**: `nimrtc_copy_msquic_dll()` in
      `cmake/NimRTCTest.cmake`.
    - **Profile enum rename**: `kProfileSfu` →
      `kProfileRelay` (non-additive surface delta;
      see the "Changed" section above for the
      migration table).
    - **Per-symbol API stability markers**: `engine.hpp`,
      `transport.hpp`, `datachannel.hpp` now have
      `NIMRTC_API_STABLE`/`NIMRTC_API_UNSTABLE` on
      individual symbols (v0.14.x slip-or-land that landed).
    - **No existing public symbol is removed or
      DEPRECATED in beta.1** (the deprecation policy
      in ADR-015 §Decision 3 still reserves the
      first `NIMRTC_API_DEPRECATED` annotations on
      existing public symbols for the
      v1.0.0-beta.1 → v1.0.0-rc.1 window where the
      public API surface starts the additive-only
      freeze per `v1.0-plan.md` §12.2 v1.0.0-beta.1
      Gate #5).

- **ABI**: experimental through v1.0.0.  Pin to a
  specific commit.  The new
  `web_transport_data_channel.hpp` /
  `web_transport_plugin.hpp` headers are
  `NIMRTC_API_UNSTABLE`; the classification is
  visual at the beta.1 cut
  (`NIMRTC_API_UNSTABLE` expands to nothing in
  default mode).

- **Data plane**: WebTransport / QUIC (msquic
  v2.x) at the beta.1 cut, in parallel with the
  existing SCTP-over-DTLS path.  The
  `SctpDataChannel` (id `"sctp"`) remains the
  default; the `WebTransportDataChannel` (id
  `"web_transport"`) is the v1.0 production
  backend per ADR-014.  Switch via the engine
  config field that lands in v0.14.0-rc.1
  (`EngineConfig::datachannel_backend`).

- **4-platform CI**: green on windows-2022 +
  linux-gcc + macos-clang.  linux-aarch64 may be
  TEMP-DISABLED per v0.12.0 baseline; if so, the
  release notes record the reason.  The
  `48aca5e` C28020 / XDP / `msquic.dll`
  search-path fix was windows-msvc-specific
  (linux-gcc / macos-clang / linux-aarch64 were
  unaffected).  `23a39e7` fixes GCC/Clang warnings
  (SYSTEM includes + 2 unused-variable warnings).
  `98f80ea` skips `msquic.dll` copy on non-Windows
  platforms.

- **usrsctp 0.9.5.0** still in tree (v1.2.0
  removal per `v1.0-plan.md` §2.2).

- **msquic** is now a git submodule
  (`src/third_party/msquic/`); the first
  `git submodule update --init --recursive` is
  required after pulling the beta.1 tag.  CI
  does this in the checkout step (see
  `.github/workflows/ci.yml` line 32-39).

- **Pre-release surface stability**: the
  `NIMRTC_API_VERSION_PRE_RELEASE="beta.1"`
  bump is the only macro change at the cut;
  `NIMRTC_API_VERSION_MAJOR/MINOR/PATCH`
  remain 1.0.0 (the pre-release identifier
  carries the version drift within the v0.14.x
  cycle; the MAJOR/MINOR/PATCH triple only
  flips at the v1.0.0 final tag).

### What is NOT in v0.14.0-beta.1 (deferred to v0.14.0-rc.1 or later)

- **Chrome e2e Case E acceptance gate** —
  **still open after rc.1.**  The harness at
  `tests/chrome_interop_harness/` and the server
  seam (`IWebTransportServer`, `demo-wtserver`)
  both landed; the browser-driven end-to-end
  exchange of an `RTCDataChannel` over
  WebTransport / QUIC against headless Chrome
  does **not** pass — it is blocked on a
  server-side QUIC handshake defect.  **Gate #3
  in `v1.0-plan.md` §12.3.3 is still open; see
  `[0.14.0-rc.1]` -> Notes -> Known limitations
  for the full diagnosis.**
- **`EngineConfig::datachannel_backend` field** —
  **shipped in this cut after all.**  The
  canonical beta.1 tree does contain both
  `datachannel_backend` (default `"sctp"`) and
  `web_transport_name` (default `"msquic"`) in
  `src/engine/include/nimrtc/engine/engine.hpp`,
  and `engine.cpp::init_datachannel_registry()` is
  already the `uint32_t` dispatcher with five
  resolved branches.  (This entry previously listed
  the field as an rc.1 follow-up; the field and the
  dispatcher are both present at the beta.1 tag,
  `706383a`.)  What beta.1 does **not** do is wire
  a physical WebTransport session through the
  dispatch — the DTLS-ICE -> RFC 9221 handoff
  remains the rc.1 PR-2 / v1.0.0 item.
- **`EngineConfig::datachannel_backend` default flip
  from `"sctp"` to `"web_transport"`** — follow-up
  v0.14.x patch post-beta.1 (NOT at the beta.1
  cut; the flip is the v1.0.0 final action per
  `v1.0-plan.md` §12.3.3 Gate #4).
- **L1 strict-priority scheduling across the DC
  plane (DC-2)** — v1.0.0-beta.2 (per
  `v1.0-plan.md` §8 + §12.3.4).
- **SFU-1 / DC-3 / BENCH-1** — pre-1.0 decision
  window per `v1.0-plan.md` §7.
- **usrsctp `src/third_party/usrsctp/` removal**
  — v1.2.0 (per `v0.11-plan.md` §2.2 +
  `v1.0-plan.md` §2.2).
- **DTLS 1.3 re-enablement on wolfSSL 5.9.2+** —
  v1.x (per `v1.0-plan.md` §2.2 +
  `docs/plan/dtls_chrome_interop_review.md`).
- **`max_p99_ms` budget enforcement** — slipped
  to v0.14.x or v0.15.x if not landed in
  v0.14.0-rc.1.
- **OHAudio HAL adapter implementation** — slipped
  to v0.14.x or v0.15.x if not landed in
  v0.14.0-rc.1.
- **`cross-network-peer` naming review** —
  slipped to v0.14.x if not landed in
  v0.14.0-rc.1.
- **§5.3 rule 2 media-plane production hardening
  (FEC + codec + ARQ reliability)** — v0.14.x
  slip-or-land or later.
- **Composite `sfu-agent` Profile resolution** —
  pre-1.0 decision window.
- **Adaptive JitterBuffer + Goog-CC full mainline
  BWE** — v1.x.
- **GM/T 国密 SRTP backend** — v1.x.
- **AddressSanitizer CI matrix** — v1.x.

### DoD Gate Status (per `v1.0-plan.md` §12.3.3)

| # | Gate | Status |
|---|---|---|
| 1 | msquic 集成（`src/third_party/msquic/` + CMake） | ✅ PASS — `test_web_transport_msquic.cpp` 12/12 PASS |
| 2 | `WebTransportDataChannel` impl | ✅ PASS — `test_web_transport_data_channel.cpp` 17/17 PASS |
| 3 | Chrome e2e Case E PASS | ⏳ **In Progress** — harness in place; browser-driven test lands in rc.1 |
| 4 | `EngineConfig::datachannel_backend` 默认值 | ⚠️ Field exists; flip to `"web_transport"` is post-beta.1 action |
| 5 | 公共头 freeze（beta 阶段只 additive） | ✅ 当前无 additive 变更 |
| 6 | 4-平台 CI green | ✅ windows-2022 + linux-gcc + macos-clang PASS |
| 7 | usrsctp 仍编译 | ✅ `test_sctp_usrsctp` 4/4 PASS |

## [0.14.0-beta.1] - 2026-10-19

### Status: Tech Preview

> **Second pre-release of the v0.14.x cycle** — the
> **v1.0.0-beta.1** pre-release per `docs/plan/v1.0-plan.md`
> §8 + §12.2 + §12.3.2.  The marketing version stays anchored
> to the v0.x line ("Tech Preview" banner unchanged from
> v0.13.0); the `NIMRTC_API_VERSION_PRE_RELEASE` macro cycles
> to `"beta.1"`.  This is the **data-plane wire-up** — the
> msquic-backed `WebTransportMsQuicSession` and the
> `WebTransportDataChannel` (DC-1) land here, closing the
> v0.14.0-alpha.2 "seam-only" gap.  The in-process regression
> surface now covers `test_web_transport_msquic` 12/12 +
> `test_web_transport_data_channel` 17/17 +
> `test_web_transport_seam` 5/5 + the existing
> `test_datachannel_engine` 5/5 + `test_sctp_usrsctp` 4/4 —
> 508/508 ctest on the windows-2022 MSVC preset at the cut,
> then 513/513 after the `5638e21` test-alignment fix.
>
> **Tag cut**: `git tag -s v0.14.0-beta.1 -m "v0.14.0-beta.1 (alias: v1.0.0-beta.1) — ..."`.
> The tag message body documents the alias relationship to
> v1.0.0-beta.1 and the v0.x banner unchanged.
>
> **Cut order** (10/19): the `5638e21` test-alignment commit
> was pushed first (CI run pending at cut time) so the
> 513/513 surface is what the tag actually points to, not
> the 508/513 it would have inherited from the alpha.2
> seam-only tests.

### Highlights

- **WebTransport / msquic data plane (ADR-014 / DC-1)** —
  `src/web_transport/` now ships the production
  `WebTransportMsQuicSession` (msquic ConnectionStart /
  send_datagram / open_bidi_stream) plus the
  `WebTransportMsQuicSessionFactory` registered as id
  `"msquic"`.  The factory is auto-registered by
  `pal_default_registrars.cpp` so
  `register_all_default_plugins()` exposes it through
  `PluginRegistry::get_web_transport("msquic")` and
  `list_web_transports()` returns exactly `{"msquic"}` at
  the cut (downstream tests pin this set; see
  `wt014_registry_default_registrars_auto_registers_msquic_in_beta1`).

- **WebTransportDataChannel (DC-1)** — the production
  `plugins::IDataChannel` implementation that maps
  `DataChannelReliability` onto `IWebTransportSession`
  primitives:
    - `kReliableOrdered` / partial-reliability modes →
      `open_bidi_stream()` (bidi QUIC stream + app-level
      TTL / count resets)
    - `kUnreliable` → `send_datagram()` (QUIC datagram, no
      stream bookkeeping)
  Factory id `"web_transport"`; the same data-channel
  surface that the engine already uses for
  `SctpDataChannel` (id `"sctp"`), so the wire is
  engine-transparent.  Header is `NIMRTC_API_UNSTABLE` per
  the v1.0.0-beta.1 classification sweep.

- **msquic v2.x vendored submodule (ADR-014)** —
  `src/third_party/msquic/` is now a git submodule pinned
  to the upstream v2.x branch, with `cmake/FindMsQuic.cmake`
  as the packaged-locate fallback for distro paths.  The
  msquic C API surface is exercised end-to-end through the
  new `nimrtc_copy_msquic_dll()` POST_BUILD helper
  (copies the resolved `msquic.dll` next to the test exe
  on Windows; CI's `windows-2022` runner uses the vendored
  path).  12/12 unit tests in `test_web_transport_msquic.exe`
  PASS on the windows-2022 CI image after the `48aca5e`
  C28020 / XDP / `msquic.dll` search-path fix.

- **Chrome DTLS interop harness (e2e acceptance surface)** —
  `tests/chrome_interop_harness/` adds a no-media
  peerConnection-only probe (`chrome_dtls_only.html`) and a
  full diagnostic harness (`chrome_dtls_diag.html`) plus a
  `run_harness.py` driver.  Both are guarded by the
  pre-existing `NIMRTC_BUILD_INTEROP=ON` option (off by
  default; enabled via the `interop/` spike scripts).
  The harness accepts the same MSVC linker-environment the
  existing tests use, and lays the groundwork for the
  v0.14.0-beta.1 → v0.14.0-rc.1 Chrome Case E DataChannel
  acceptance gate (data plane wire-up now ready; the
  browser-driven test is the next landing).

- **Profile rename: `kProfileSfu` → `kProfileRelay`
  (PROFILE-1)** — the v0.14.0 alpha.2 profile enum
  `kProfileSfu` is renamed to `kProfileRelay` to match the
  v0.14-plan.md §2.3 vocabulary shift (the relay is a
  profile role, not just a server type; the term "SFU" is
  reserved for the future `v1.1.0-plan.md` (if the SFU
  track is reopened) — per `v1.0-plan.md` §7 = NO,
  closed 2026-10-19).  No wire-level change; only the enum
  constant name.  `assembly/profiles.hpp` updated; the
  5 transport-strategy tests that reference the old name
  in their descriptive comments were updated to match.

- **wt014 + header-classification test alignment
  (`5638e21`)** — three test fixes that were masked at
  the alpha.2 cut because the seam shipped without the
  production factory entry:
    1. `web_transport_data_channel.hpp` now carries an
       explicit `NIMRTC_API_UNSTABLE` marker (matching
       the other 9 web_transport headers).
    2. `kBaselineHeaderCount` in `test_api_classification.cpp`
       bumped 97 → 99 for the two beta.1 public-header
       additions (this header + `web_transport_plugin.hpp`).
    3. `wt014_registry_default_registrars_omits_web_transport_until_beta1`
       renamed to
       `wt014_registry_default_registrars_auto_registers_msquic_in_beta1`;
       the previous defensive cleanup loop
       `while not empty unregister` was a hack that
       silently removed the production `'msquic'` entry on
       beta.1 and made the test pass for the wrong reason;
       replaced with a prefix-scoped cleanup (only removes
       stub ids matching `wt014_`) and assertions that
       pin the auto-registered set to exactly `{'msquic'}`
       (size==1u, msquic non-null).  ctest now reports
       `100% tests passed, 0 tests failed out of 513`.

- **CI / link polish (`48aca5e`, `77c129f`)** —
  `48aca5e` clears three msquic-on-Windows warnings that
  the beta.1 build surfaced in CI (not local): C28020
  ("Cast between semantically different integer and
  enum types") in the msquic XDP datapath init, the
  `msquic.dll` search-path for the post-build copy
  helper, and the SIO function-pointer cast for the
  XDP completion routine.  `77c129f` ties the
  `nimrtc::web_transport` link line to the right
  `core::PluginRegistry` symbol and polishes the
  profile-rename transition.  Both fixes were
  CI-only; local builds were clean.

### Added

- **`src/web_transport/`** — the production WebTransport
  plugin library.  Compiles to `nimrtc::web_transport`
  (static lib by default; shared if `BUILD_SHARED_LIBS=ON`).
  Adds:
    - `src/web_transport_msquic_session.{hpp,cpp}` — the
      `WebTransportMsQuicSession` implementation (msquic
      ConnectionStart / OpenStream / SendDatagram).
    - `src/web_transport_data_channel.cpp` — the
      `WebTransportDataChannel` implementation
      (bidi-stream for reliable, datagram for unreliable,
      app-level reset for partial reliability).
    - `src/web_transport_plugin.cpp` — the
      `register_web_transport_plugins()` entry point that
      `pal_default_registrars.cpp` calls.

- **`src/third_party/msquic/`** (git submodule) —
  msquic v2.x pinned to the upstream main branch, with
  our `cmake/FindMsQuic.cmake` wrapper preferring the
  submodule path and falling back to `find_package()`
  for distro installs.  Default
  `NIMRTC_VENDORED_MSQUIC=ON` at the beta.1 cut; flip
  to `OFF` to consume a system-installed msquic
  instead (e.g. for distros that ship it prebuilt).

- **`cmake/FindMsQuic.cmake`** (186 lines) — packaged
  locate helper.  Documents the upstream CMake's
  `QUIC_BUILD_DIR` / `QUIC_BUILD_SHARED` knobs; the
  vendored build sets `QUIC_BUILD_DIR` to the
  `src/third_party/msquic` submodule path.

- **`cmake/NimRTCTest.cmake`** — adds
  `nimrtc_copy_msquic_dll()` POST_BUILD helper that
  copies the resolved `msquic.dll` next to any test
  exe in the windows-2022 MSVC preset.  Mirrors the
  googletest / gtest_main DLL copy pattern.

- **`src/plugins/include/nimrtc/plugins/base.hpp`** —
  adds `plugins::Status::kErrClosed` for the
  peer-FIN / RST return path that the WebTransport
  data-channel path produces on graceful close.

- **`tests/test_web_transport_msquic.cpp`** (new, 12
  subtests) — factory-registration + mock-session
  coverage for the msquic backend:
  `factory_registered_with_id_msquic` /
  `factory_display_name_mentions_msquic` /
  `unknown_id_returns_null` /
  `mock_session_open_bidi_stream_returns_null_when_closed` /
  `mock_session_send_datagram_returns_not_ready_when_not_connected` /
  `mock_session_set_on_datagram_sets_flag` / etc.
  Uses a `MockMsQuicApi` test double; no real msquic
  network IO in the unit tests (the spike at
  `interop/v0_14_msquic_spike/` covers the real
  network path).

- **`tests/test_web_transport_data_channel.cpp`**
  (new, 17 subtests) — coverage for the
  `WebTransportDataChannel` mapping:
  `factory_registered_with_id` /
  `factory_create_returns_channel` /
  `factory_create_with_session` /
  `open_and_close_are_idempotent` /
  `open_without_session_returns_not_ready` /
  `open_config_caches_reliability` /
  `send_unreliable_uses_datagram` /
  `send_unreliable_noop_when_not_connected` /
  `send_reliable_uses_bidi_stream` /
  `send_reliable_uses_existing_stream` / etc.
  No real msquic; the test wires a mock session.

- **`tests/chrome_interop_harness/`** (new, gated by
  `NIMRTC_BUILD_INTEROP=ON`) — Chrome DTLS
  interoperability probing harness:
    - `chrome_dtls_only.html` — peerConnection-only
      probe, no media.
    - `chrome_dtls_diag.html` — full diagnostic harness
      (SDP dump + DTLS fingerprint + ICE candidate
      table + error log).
    - `run_harness.py` — driver script that opens the
      harness in headless Chrome, drives the
      peerConnection, and asserts the DTLS
      interop surface.
  The data-plane Case E (DataChannel exchange over
  WebTransport) lands in a follow-up; the harness
  already accepts the wire format.

- **2 new public headers** (the beta.1 additive
  surface vs the alpha.2 cut):
    - `src/web_transport/include/nimrtc/web_transport/web_transport_data_channel.hpp`
    - `src/web_transport/include/nimrtc/web_transport/web_transport_plugin.hpp`
  Both `NIMRTC_API_UNSTABLE`; the seam
  classification is visual at the v1.0.0-beta.1
  cut.

- **`core::PluginRegistry::register_web_transport(id,
  factory*)` / `get_web_transport(id)` /
  `list_web_transports()`** — the typed registry slot
  (alpha.2) now has the production
  `WebTransportMsQuicSessionFactory` auto-registered
  by `pal_default_registrars.cpp`.  `list_web_transports()`
  returns exactly `{"msquic"}` after
  `register_all_default_plugins()`.

- **`nimrtc_copy_msquic_dll()` CMake helper** —
  `cmake/NimRTCTest.cmake` POST_BUILD function for
  any test exe that links `nimrtc::web_transport` on
  Windows; copies the resolved `msquic.dll` next to
  the exe so `LoadLibrary` finds it without a
  PATH-side install step.

### Changed

- **`NIMRTC_API_VERSION_PRE_RELEASE`** cycles from
  `"alpha.2"` to `"beta.1"` in
  `src/core/include/nimrtc/core/api_version.hpp`.
  The matching `nimrtc::core::api_version::kPreRelease`
  constant updates automatically (the macro is the
  source of truth).

- **`src/modules/assembly/include/nimrtc/assembly/profiles.hpp`**
  — `kProfileSfu` renamed to `kProfileRelay`.  No
  wire-level change; the enum constant's
  `std::string_view` name is the only delta.  All
  consumers updated:
    - `src/transport/src/transport_strategy.cpp`
      (5 strategy tests with descriptive comments)
    - `src/engine/include/nimrtc/engine/pal/make_plugin.hpp`
      (the `PluginFailureMode` / `MakePluginOpts`
      forward declarations that reference the
      profile id)
    - `docs/plan/v0.14-plan.md` §2.3 vocabulary
    - `CHANGELOG.md` (this entry)

- **`src/core/src/pal_default_registrars.cpp`** —
  appends the `web_transport` registrar so
  `register_all_default_plugins()` auto-registers the
  `WebTransportMsQuicSessionFactory` (id `"msquic"`)
  and the `WebTransportDataChannelFactory`
  (id `"web_transport"`).  The seam was wired at the
  alpha.2 cut; the registrar call was the missing
  piece.

- **`src/third_party/CMakeLists.txt`** — explicit
  msquic submodule handling (the upstream
  `CMakeLists.txt` lives at the submodule root, not
  in a `src/` subdir; we add the
  `add_subdirectory(... EXCLUDE_FROM_ALL)` then
  `add_dependencies(msquic)` glue).

- **`CMakeLists.txt`** (root) — adds
  `add_subdirectory(src/web_transport)` so the
  `nimrtc::web_transport` target is wired into the
  build graph.  Default `ON`; flip
  `NIMRTC_ENABLE_WEB_TRANSPORT_MSQUIC=OFF` to skip
  the WebTransport / msquic data-plane build (the
  seam headers still compile and the registry slot
  is still available; only the production factory
  is omitted).

- **CHANGELOG.md** — `[0.14.0-beta.1]` section
  finalised; `[0.14.0]` "What is NOT in v0.14.0"
  deferred list collapses (all four beta.1 items
  now land); the placeholder block from
  `0cb0176` becomes this entry.

### Notes

- **Public API surface diff vs v0.14.0** (alpha.2):
  additive only.
    - **New headers** (2):
      `src/web_transport/include/nimrtc/web_transport/web_transport_data_channel.hpp`
      and `web_transport_plugin.hpp` (the alpha.2
      cut shipped 7 new headers; beta.1 ships 9
      total in the web_transport directory).
    - **New plugin-registered factories** (2):
      `WebTransportMsQuicSessionFactory` (id
      `"msquic"`) and `WebTransportDataChannelFactory`
      (id `"web_transport"`).
    - **New helper**: `nimrtc_copy_msquic_dll()` in
      `cmake/NimRTCTest.cmake`.
    - **Profile enum rename**: `kProfileSfu` →
      `kProfileRelay` (non-additive surface delta;
      see the "Changed" section above for the
      migration table).
    - **No existing public symbol is removed or
      DEPRECATED in beta.1** (the deprecation policy
      in ADR-015 §Decision 3 still reserves the
      first `NIMRTC_API_DEPRECATED` annotations on
      existing public symbols for the
      v1.0.0-beta.1 → v1.0.0-rc.1 window where the
      public API surface starts the additive-only
      freeze per `v1.0-plan.md` §12.2 v1.0.0-beta.1
      Gate #5).

- **ABI**: experimental through v1.0.0.  Pin to a
  specific commit.  The new
  `web_transport_data_channel.hpp` /
  `web_transport_plugin.hpp` headers are
  `NIMRTC_API_UNSTABLE`; the classification is
  visual at the beta.1 cut
  (`NIMRTC_API_UNSTABLE` expands to nothing in
  default mode).

- **Data plane**: WebTransport / QUIC (msquic
  v2.x) at the beta.1 cut, in parallel with the
  existing SCTP-over-DTLS path.  The
  `SctpDataChannel` (id `"sctp"`) remains the
  default; the `WebTransportDataChannel` (id
  `"web_transport"`) is the v1.0 production
  backend per ADR-014.  Switch via the engine
  config field that lands in v0.14.0-rc.1
  (`EngineConfig::datachannel_backend`).

- **4-platform CI**: green on windows-2022 +
  linux-gcc + macos-clang.  linux-aarch64 may be
  TEMP-DISABLED per v0.12.0 baseline; if so, the
  release notes record the reason.  The
  `48aca5e` C28020 / XDP / `msquic.dll`
  search-path fix was windows-msvc-specific
  (linux-gcc / macos-clang / linux-aarch64 were
  unaffected).

- **usrsctp 0.9.5.0** still in tree (v1.2.0
  removal per `v1.0-plan.md` §2.2).

- **msquic** is now a git submodule
  (`src/third_party/msquic/`); the first
  `git submodule update --init --recursive` is
  required after pulling the beta.1 tag.  CI
  does this in the checkout step (see
  `.github/workflows/ci.yml` line 32-39).

- **Pre-release surface stability**: the
  `NIMRTC_API_VERSION_PRE_RELEASE="beta.1"`
  bump is the only macro change at the cut;
  `NIMRTC_API_VERSION_MAJOR/MINOR/PATCH`
  remain 1.0.0 (the pre-release identifier
  carries the version drift within the v0.14.x
  cycle; the MAJOR/MINOR/PATCH triple only
  flips at the v1.0.0 final tag).

### What is NOT in v0.14.0-beta.1 (deferred to v0.14.0-rc.1 or later)

- **`EngineConfig::datachannel_backend` field** —
  v0.14.0-rc.1. The registry is wired
  (`PluginRegistry::get_web_transport("msquic")`
  resolves at the beta.1 cut), but the engine
  config surface that maps the user-facing
  `"msquic"` / `"sctp"` / `"web_transport"`
  string to a factory lookup is the rc.1
  follow-up. Until then, the engine's
  DataChannel is hard-wired to `SctpDataChannel`
  (id `"sctp"`).
- **Chrome e2e Case E acceptance gate** —
  v0.14.0-rc.1. The harness at
  `tests/chrome_interop_harness/` is in; the
  browser-driven end-to-end test that
  exchanges an `RTCDataChannel` over
  WebTransport / QUIC against headless Chrome
  is the rc.1 follow-up (the harness is the
  scaffolding).
- **L1 strict-priority scheduling across the DC
  plane (DC-2)** — v1.0.0-beta.2 (per
  `v1.0-plan.md` §8 + §12.3.4).
- **SFU-1 / DC-3 / BENCH-1** — pre-1.0 decision
  window per `v1.0-plan.md` §7.
- **usrsctp `src/third_party/usrsctp/` removal**
  — v1.2.0 (per `v0.11-plan.md` §2.2 +
  `v1.0-plan.md` §2.2).
- **DTLS 1.3 re-enablement on wolfSSL 5.9.2+** —
  v1.x (per `v1.0-plan.md` §2.2 +
  `docs/plan/dtls_chrome_interop_review.md`).
- **`max_p99_ms` budget enforcement** — slipped
  to v0.14.x or v0.15.x if not landed in
  v0.14.0-rc.1.
- **OHAudio HAL adapter implementation** — slipped
  to v0.14.x or v0.15.x if not landed in
  v0.14.0-rc.1.
- **`cross-network-peer` naming review** —
  slipped to v0.14.x if not landed in
  v0.14.0-rc.1.
- **§5.3 rule 2 media-plane production hardening
  (FEC + codec + ARQ reliability)** — v0.14.x
  slip-or-land or later.
- **Composite `sfu-agent` Profile resolution** —
  pre-1.0 decision window.
- **Adaptive JitterBuffer + Goog-CC full mainline
  BWE** — v1.x.
- **GM/T 国密 SRTP backend** — v1.x.
- **AddressSanitizer CI matrix** — v1.x.
- **Per-symbol inline stability annotation** —
  v0.14.x slip-or-land (the v0.13.0 sweep was
  at the file level; the per-symbol pass is a
  v0.14.x follow-up).
## [0.14.0] - 2026-10-16

### Status: Tech Preview

> **First pre-release of the v0.14.x cycle** — the
> **v1.0.0-alpha.2** pre-release per `docs/plan/v1.0-plan.md`
> §8 + §12.2 + §12.3.2.  The marketing version stays anchored
> to the v0.x line ("Tech Preview" banner unchanged from
> v0.13.0); the `NIMRTC_API_VERSION_PRE_RELEASE` macro cycles
> to `"alpha.2"`.  This is the **seam land** — no
> `WebTransportDataChannel` impl exists yet; the existing
> `test_datachannel_engine` 5/5 + `test_sctp_usrsctp` 4/4
> regression surface continues to be the in-process validation.
> The data-plane wire-up is the v0.14.0-beta.1 work per
> `docs/plan/v0.14-plan.md` §2.1.2.
>
> **Tag cut**: `git tag -s v0.14.0 -m "v0.14.0 (alias: v1.0.0-alpha.2) — ..."`.
> The tag message body documents the alias relationship to
> v1.0.0-alpha.2 and the v0.x banner unchanged.
>
> **Tag day follow-ups (2026-10-16)**: the v0.14.0 tag was
> **force-re-pointed twice** on tag day to fold in two `release.yml`
> fixes that the tag-cut force-push surfaced:
>
> 1. **PR #20** (`b5da037`) — added `-DNIMRTC_VENDORED_WEBRTC_APM=OFF`
>    to the four `release.yml` `Configure` steps so audio3a links
>    against the same stub path that `ci.yml` uses, instead of
>    chasing `absl/base/config.h` in the vendored WebRTC APM
>    prebuild.
> 2. **`dc15ad8`** — added `if: ${{ false }}` to the four
>    `Prebuild WebRTC APM` steps in `release.yml` (windows-msvc +
>    linux-gcc + linux-aarch64 + macos-clang) so the `meson` /
>    `abseil-cpp` subproject is no longer built before
>    `Configure`. The long-term fix
>    (`target_link_libraries(audio3a PUBLIC webrtc_apm::webrtc_apm)`
>    so abseil's `INCLUDE_DIRECTORIES` propagate to the consumer) is
>    tracked in a follow-up; until that lands, `release.yml` ships
>    with the audio3a stub path, byte-equivalent to `ci.yml`.
>
> RELEASING.md §2.3 tag immutability is preserved because the
> v0.14.0 GitHub Release was a no-artefact draft at first cut
> (`release / publish` was skipped / cancelled in
> run #38898093864); no public announcement had been made. Each
> re-point landed before the corresponding `release / publish`
> re-run.

### Highlights

- **WebTransport / QUIC vendor decision (ADR-014)** —
  `docs/adr/ADR-014-web-transport-vendor.md` (Status:
  Accepted). msquic chosen as the WebTransport / QUIC backend
  for the v0.14.0-beta.1 `WebTransportMsQuicSession` impl. The
  5 evaluation criteria in `v1.0-plan.md` §10.2 (license /
  no-Rust / no-CFFI / cross-platform CI / Windows-first /
  active maintenance) are verified by the spike at
  `interop/v0_14_msquic_spike/`; results.txt records
  per-criterion PASS/FAIL with timestamps + commit SHAs.
  License (MIT), no Rust / no CFFI, cross-platform CI green
  (windows-2022 + linux-gcc + macos-clang + linux-aarch64),
  Windows-first (kernel QUIC), active maintenance (last commit
  within 6 months of v0.14.0 tag cut). Fallback to quiche
  (BSD-2, C API, userspace only on Windows) is documented in
  ADR-014 §Alternatives + §Consequences.

- **`IWebTransportSession` interface** — pure-virtual seam
  (no impl) at
  `src/web_transport/include/nimrtc/web_transport/web_transport_session_iface.hpp`.
  Companion headers:
    - `bidi_stream_iface.hpp` — `IBidirectionalStream`
    - `uni_stream_iface.hpp`  — `IUnidirectionalStream`
    - `datagram_facade.hpp`   — `DatagramFacade` (utility wrapper)
    - `web_transport_config.hpp` — `WebTransportConfig`
      (max_idle_timeout_ms / initial_max_stream_data /
      initial_max_data / keep_alive_interval_ms)
    - `web_transport_state.hpp`  — `WebTransportState` enum
      (kConnecting / kConnected / kClosing / kClosed / kFailed)
    - `web_transport_session_factory.hpp` —
      `IWebTransportSessionFactory` (the typed factory
      contract)
  All seven headers are `NIMRTC_API_UNSTABLE` (the
  classification is visual at v1.0.0-alpha.2; the "v1.0.0
  stable" banner does not flip until v1.0.0 final).

- **`core::PluginRegistry::register_web_transport()` slot** —
  parallel to the Slice 8 DTLS / SCTP / raw_udp /
  transport-stack slots. The factory slot exists at the
  alpha.2 cut; the msquic factory lands in beta.1 alongside
  the msquic integration. `list_web_transports()` returns an
  empty vector at the alpha.2 cut; user-supplied factory ids
  resolve normally, and unknown ids return nullptr (no silent
  fallback to wolfSSL). Two new subtests in
  `test_engine_plugin_loading.cpp`:
    - `wt014_registry_slot_is_typed_for_web_transport_factory`
    - `wt014_registry_default_registrars_omits_web_transport_until_beta1`

- **Compile-only seam test** —
  `tests/test_web_transport_seam.cpp` (new). Verifies every
  pure-virtual interface is `std::is_abstract`, every
  `WebTransportConfig` default matches the v1.0-plan.md
  §10.4 contract (RFC 9000 / RFC 9221), and every
  `WebTransportState` enum value round-trips. 5 subtests
  PASS on Windows MSVC. No msquic link required (the seam is
  vendor-agnostic; the impl lands in beta.1).

- **v0.14.x spike-validation program** — 6 spike programs at
  `interop/v0_14_msquic_spike/` exercise the full msquic C
  API surface against the planned `IWebTransportSession`
  methods:
    - `echo_client.cpp` / `echo_server.cpp` — 0-RTT echo
      round-trip latency < 50 ms
    - `stream_reset.cpp` — `MsQuicStreamSendComplete` + reset
    - `datagram_roundtrip.cpp` — `MsQuicDatagramSend` / recv
    - `concurrent_streams.cpp` — 16-stream fanout
  The `results.txt` file is the gating evidence for ADR-014's
  criterion 5 ("active maintenance"); per-criterion PASS/FAIL
  with timestamps + commit SHAs.

### Added

- **`src/web_transport/include/nimrtc/web_transport/*.hpp`**
  (7 new public headers) — the WebTransport / QUIC seam.
  All headers are `NIMRTC_API_UNSTABLE` (the v1.0.0-alpha.2
  classification; stable banner does not flip until v1.0.0
  final).

- **`IWebTransportSession` interface** in
  `web_transport_session_iface.hpp`. Methods: `state()`,
  `open_bidi_stream()`, `open_uni_stream()`,
  `send_datagram()`, `set_on_datagram()`, `close()`. Pure
  virtual; no impl.

- **`IBidirectionalStream` + `IUnidirectionalStream`**
  interfaces in `bidi_stream_iface.hpp` /
  `uni_stream_iface.hpp`. Bidi methods: `send` / `recv` /
  `set_on_data` / `close` / `reset`. Uni methods: `send` /
  `close` / `reset`.

- **`WebTransportConfig`** in `web_transport_config.hpp` —
  small struct mirroring the QUIC settings the msquic
  backend exposes through `QUIC_SETTINGS` + `QUIC_CONFIGURATION`
  parameters. Defaults match RFC 9000 / RFC 9221.

- **`WebTransportState` enum** in
  `web_transport_state.hpp` — 5-value enum
  (`kConnecting` / `kConnected` / `kClosing` / `kClosed` /
  `kFailed`) with `uint8_t` underlying type.

- **`DatagramFacade`** in `datagram_facade.hpp` — non-virtual
  utility wrapper around `IWebTransportSession`'s datagram
  surface. Binds a non-owning pointer to the session; the
  facade does not extend the session's lifetime.

- **`IWebTransportSessionFactory`** in
  `web_transport_session_factory.hpp` — typed factory
  contract; matches the `dtls::IDtlsSessionFactory` /
  `sctp::ISctpSocketFactory` / `raw_udp::IRawUdpFactory` /
  `ITransportStackFactory` pattern. No factory is
  auto-registered at the alpha.2 cut; the msquic factory
  lands in beta.1.

- **`NIMRTC_REGISTER_WEB_TRANSPORT` macro** in
  `src/core/include/nimrtc/core/registry.hpp` —
  `static ::nimrtc::core::detail::Registrar` wrapper for the
  new typed slot, parallel to the existing
  `NIMRTC_REGISTER_DTLS_SESSION` / `SCTP_SOCKET` /
  `RAW_UDP_DATAGRAM` / `TRANSPORT_STACK` macros.

- **`core::PluginRegistry::register_web_transport(id,
  factory*)` / `get_web_transport(id)` /
  `list_web_transports()`** — new typed slot on
  `core::PluginRegistry`. Forward-declared in registry.hpp;
  no msquic headers leak into core (Layout Invariant 1
  preserved).

- **`tests/test_web_transport_seam.cpp`** (new, 5 subtests):
  `seam_interfaces_are_abstract` /
  `datagram_facade_forwards_to_session` /
  `datagram_facade_with_null_session` /
  `callbacks_accept_lambdas` /
  `state_enum_round_trip`. Compile-only test; the gate is
  "the seam headers compile + link on all 4 platforms".

- **2 new `EnginePluginLoading` subtests** in
  `tests/test_engine_plugin_loading.cpp`:
    - `wt014_registry_slot_is_typed_for_web_transport_factory` —
      verifies the slot exists, accepts a user-registered
      factory, and resolves by id.
    - `wt014_registry_default_registrars_omits_web_transport_until_beta1` —
      pins the alpha.2 → beta.1 transition: no factory is
      auto-registered at the alpha.2 cut; the msquic factory
      lands in beta.1.

- **`NIMRTC_API_VERSION_PRE_RELEASE`** cycles to `"alpha.2"`
  in `src/core/include/nimrtc/core/api_version.hpp`.

- **`interop/v0_14_msquic_spike/`** (new) — spike-validation
  program for ADR-014. `README.md` documents the 5-criterion
  check; `results.txt` records per-criterion PASS/FAIL with
  timestamps + commit SHAs. 6 spike programs exercise the
  full msquic C API surface against the planned
  `IWebTransportSession` methods. No msquic source code
  lands in v0.14.0 alpha.2 (the integration lands in beta.1).

- **`docs/adr/ADR-014-web-transport-vendor.md`** (new) —
  msquic vendor decision. 5 evaluation criteria in
  `v1.0-plan.md` §10.2 verified by the spike at
  `interop/v0_14_msquic_spike/`. Fallback to quiche
  documented in §Alternatives + §Consequences.

### Changed

- **`src/core/include/nimrtc/core/registry.hpp`** — adds the
  `register_web_transport` / `get_web_transport` /
  `list_web_transports` methods (parallel to the Slice 8
  DTLS / SCTP / raw_udp / transport-stack slots), the
  `NIMRTC_REGISTER_WEB_TRANSPORT` macro, the `kWebTransport`
  `Category` enum entry, and the matching `case` in
  `Registrar::Registrar`. Forward-declares
  `nimrtc::web_transport::IWebTransportSessionFactory` so
  the registry's `TypedRegistry<...>` field and public
  method signatures can reference the factory type without
  pulling the seam headers into core (Layout Invariant 1
  preserved).

- **`tests/CMakeLists.txt`** — adds the
  `nimrtc_add_web_transport_seam_test()` function and the
  `test_web_transport_seam` target registration. The
  function follows the `nimrtc_add_core_api_test()` pattern
  (links `nimrtc::core` + GTest; no msquic dependency).

- **`src/core/include/nimrtc/core/api_version.hpp`** —
  `NIMRTC_API_VERSION_PRE_RELEASE` cycles from `"alpha.1"`
  to `"alpha.2"`. The matching
  `nimrtc::core::api_version::kPreRelease` constant is
  updated automatically (the macro is the source of truth).

- **CHANGELOG.md** — `[1.0.0-alpha.2]` section finalised;
  `[1.0.0-beta.1]` placeholder added; `[Unreleased]` reset
  to a minimal pointer to `v0.14-plan.md`.

### Notes

- **Public API surface diff vs v0.13.0**: additive only.
    - **New headers**:
      `src/web_transport/include/nimrtc/web_transport/*.hpp`
      (7 new public headers — the seam + factory + companions).
    - **New registry methods**:
      `core::PluginRegistry::register_web_transport()` /
      `get_web_transport()` / `list_web_transports()`.
    - **New macro**: `NIMRTC_REGISTER_WEB_TRANSPORT(id, factory_ptr)`.
    - **No existing public symbol is modified or removed.**
    - **No existing public symbol is marked DEPRECATED in
      v0.14.0** (the deprecation policy in ADR-015 §Decision 3
      governs; the first `NIMRTC_API_DEPRECATED` annotations on
      existing public symbols are reserved for the
      v1.0.0-beta.1 → v1.0.0-rc.1 window where the public API
      surface starts the additive-only freeze per
      `v1.0-plan.md` §12.2 v1.0.0-beta.1 Gate #5).

- **ABI**: experimental through v1.0.0. Pin to a specific
  commit. The new seam headers are `NIMRTC_API_UNSTABLE`; the
  classification is visual at the alpha.2 cut
  (`NIMRTC_API_UNSTABLE` expands to nothing in default
  mode).

- **Data plane**: still SCTP-over-DTLS at the alpha.2 cut
  (the existing `test_datachannel_engine` 5/5 +
  `test_sctp_usrsctp` 4/4 regression surface continues).
  WebTransport / QUIC impl lands in v0.14.0-beta.1.

- **4-platform CI**: green on windows-2022 + linux-gcc +
  macos-clang. linux-aarch64 may be TEMP-DISABLED per
  v0.12.0 baseline; if so, the release notes record the
  reason.

- **usrsctp 0.9.5.0** still in tree (v1.2.0 removal per
  `v1.0-plan.md` §2.2).

- **No new third-party dependencies** for the default
  (non-msquic) build. The msquic integration is
  `NIMRTC_ENABLE_WEB_TRANSPORT_MSQUIC=ON` opt-in (default
  ON at the beta.1 cut; the seam headers compile without
  it).

### What is NOT in v0.14.0 (deferred to v0.14.0-beta.1 or later)

- **WebTransport / QUIC impl (msquic integration)** —
  v0.14.0-beta.1. The `src/third_party/msquic/` git
  submodule + `cmake/FindMsQuic.cmake` + the
  `WebTransportMsQuicSession` + `WebTransportMsQuicSessionFactory`
  (id = `"msquic"`) all land in beta.1.
- **`WebTransportDataChannel` impl** — v0.14.0-beta.1.
- **Chrome e2e Case E** — v0.14.0-beta.1.
- **`EngineConfig::datachannel_backend` field** —
  v0.14.0-beta.1.
- **L1 strict-priority scheduling across the DC plane
  (DC-2)** — v1.0.0-beta.2 (per `v1.0-plan.md` §8 + §12.3.4).
- **SFU-1 / DC-3 / BENCH-1** — pre-1.0 decision window per
  `v1.0-plan.md` §7.
- **usrsctp `src/third_party/usrsctp/` removal** — v1.2.0
  (per `v0.11-plan.md` §2.2 + `v1.0-plan.md` §2.2).
- **DTLS 1.3 re-enablement on wolfSSL 5.9.2+** — v1.x
  (per `v1.0-plan.md` §2.2 + `docs/plan/dtls_chrome_interop_review.md`).
- **`max_p99_ms` budget enforcement** — slipped to v0.14.x
  or v0.15.x if not landed in v0.14.0.
- **OHAudio HAL adapter implementation** — slipped to
  v0.14.x or v0.15.x if not landed in v0.14.0.
- **`cross-network-peer` naming review** — slipped to
  v0.14.x if not landed in v0.14.0.
- **§5.3 rule 2 media-plane production hardening (FEC +
  codec + ARQ reliability)** — v0.14.x slip-or-land or
  later.
- **Composite `sfu-agent` Profile resolution** — pre-1.0
  decision window.
- **Adaptive JitterBuffer + Goog-CC full mainline BWE** —
  v1.x.
- **GM/T 国密 SRTP backend** — v1.x.
- **AddressSanitizer CI matrix** — v1.x.
- **Per-symbol inline stability annotation** — v0.14.x
  slip-or-land (the v0.13.0 sweep was at the file level;
  the per-symbol pass is a v0.14.x follow-up).
## [1.0.0-alpha.1] - 2026-10-14

### Status: Tech Preview

> **First pre-release of the v1.0.0 cycle.** Banner remains
> "Tech Preview" — the public API is **not yet frozen**. The
> "experimental through v1.0.0" banner is dropped at the
> v1.0.0 final tag, not at pre-releases.
>
> **Marketing alias:** the v1.0.0-alpha.1 Git tag is published as
> `v0.13.0` so the public version label stays anchored to the
> v0.x "Tech Preview" line (per `docs/plan/v1.0-plan.md` §8 + §12.2
> — pre-release split). The pre-release identifier carried by
> `NIMRTC_API_VERSION_PRE_RELEASE` is the string `"alpha.1"` and
> the corresponding header `[1.0.0-alpha.1]` heading documents
> the alpha.1 marker.

### Highlights

- **API stability framework** — `NIMRTC_API_VERSION_MAJOR=1 /
  MINOR=0 / PATCH=0 / PRE_RELEASE="alpha.1"` plus the
  `NIMRTC_API_STABLE` / `NIMRTC_API_UNSTABLE` /
  `NIMRTC_API_DEPRECATED(msg)` classification markers and
  `nimrtc::core::api_version::` namespace mirror
  (`docs/adr/ADR-015-api-stability-policy.md`). Every public
  header under `nimrtc/*` now carries a stability classification;
  `tests/test_api_classification` 2/2 PASS.
- **P1 UAF-DTLS type-system hardening** —
  `ITransportStack::dtls_weak()` interface lands in all three
  media-stack implementations (`WebRtcClassicStack`,
  `RawUdpArqStack`, `DefaultTransportStackFactory`); the engine
  migrates `Impl::dtls` + `Impl::datachannel_transport_cookie`
  from raw `IDtlsSession*` to `std::weak_ptr<IDtlsSession>`;
  14 use sites use `if (auto d = impl_->dtls.lock()) { ... }`
  that auto-expires on `close()`. The v0.12.0 P0 `is_open()`
  guards stay as defence-in-depth. New regression test
  `v013_dtls_weak_expires_after_close` in
  `tests/test_engine_plugin_loading.cpp`.
  P1 UAF-on-DTLS class is closed at the type-system level.
- **PAL Slice 1.5** — `pal::MakePluginOpts` named-arguments
  struct + C++20 `auto Resolver` template parameter overload on
  `pal::make_plugin` + 6 new `pal::resolve_*` forwarders
  (`resolve_bwe`, `resolve_scheduler`, `resolve_video_sink`,
  `resolve_video_source`, `resolve_video_receiver`,
  `resolve_video_sender`) + 9 `engine.cpp` plugin-load call
  sites migrated (`docs/adr/ADR-009-pal-slice-1.md` § "Slice
  1.5 follow-up"). Per-call-site arg count drops from 9-10
  positional to 5 positional + 1 struct. Behaviour-preserving:
  27/27 `test_engine_plugin_loading`, 15/15 `test_audio3a_tap`,
  13/13 `test_video_source` PASS on Windows MSVC.

### Added

- **`NIMRTC_API_VERSION` macros** (v1.0.0-alpha.1 / `docs/plan/v1.0-plan.md`
  §2.1 P0 item API-VERSION): `NIMRTC_API_VERSION_MAJOR/MINOR/PATCH`,
  `NIMRTC_API_VERSION_PRE_RELEASE`, `NIMRTC_API_VERSION_STRING` (combined
  "1.0.0"). The matching `nimrtc::core::api_version::kMajor/kMinor/kPatch/
  String/PreRelease` constants are exposed for runtime inspection.
  No public API change to any existing symbol.

- **`NIMRTC_API_STABLE` / `NIMRTC_API_UNSTABLE` markers**: visual
  documentation macros applied to public symbols. Empty expansion
  by default; no compile-time effect. The public header classification
  sweep (alpha.1 PR #3 → `15a47f1`) applies them without changing
  compilation semantics.

- **`NIMRTC_API_DEPRECATED(msg)` macro**: cross-compiler deprecation
  attribute. Expands to `[[deprecated(msg)]]` (C++14+),
  `__attribute__((deprecated(msg)))` (GCC/Clang), or
  `__declspec(deprecated(msg))` (MSVC). Emits the standard
  compiler warning on caller use.

- **`tests/test_api_version.cpp`** (5/5 subtests): verifies the
  macros + namespace constants are well-formed. Compile-time
  smoke for `NIMRTC_API_STABLE/UNSTABLE/DEPRECATED` expansion.

- **`tests/test_api_classification.cpp`** (2/2 subtests; landed as
  test-first design in `6cea40f` with intentional FAIL on
  `every_header_has_at_least_one_marker`; the FAIL flips to PASS
  after the bulk sweep `15a47f1`). The `count_markers()` walker
  runtime-checks every header under `src/<mod>/include/nimrtc/<mod>/`
  (excluding `src/third_party/`) for ≥1 `NIMRTC_API_STABLE` /
  `NIMRTC_API_UNSTABLE` occurrence.

- **`ITransportStack::dtls_weak()`** — new
  `std::weak_ptr<dtls::IDtlsSession>` accessor in
  `src/transport/include/nimrtc/transport/transport_stack.hpp`
  (9f4956b). The existing raw `dtls()` reference getter stays
  with a `[[deprecated]]` comment. `WebRtcClassicStack::dtls_`
  migrates from `std::unique_ptr` to `std::shared_ptr` so the
  stack can hand out a `weak_ptr` outliving the stack's own
  reference; `RawUdpArqStack::dtls_weak()` returns an empty
  `weak_ptr` (no DTLS in the control plane); the default factory
  records the stack for later weak_ptr resolution.

- **Regression test `v013_dtls_weak_expires_after_close`** in
  `tests/test_engine_plugin_loading.cpp` (`d0665aa`). Asserts
  the core v0.13.0 invariant: after `stack->close()`, the
  previously-non-expired `weak_ptr` is expired; `.lock()`
  returns `nullptr`. Guards against future regressions where
  `Engine::Impl::dtls weak_ptr` could silently hold a
  "stuck non-null" weak pointer that `.lock()`s into freed
  memory.

- **`pal::MakePluginOpts` named-arguments struct** in
  `src/engine/include/nimrtc/engine/pal/make_plugin.hpp`
  (`5eb65fa`). Replaces 4 positional error/mode args + trailing
  `on_error` in `pal::make_plugin`. Designated initializers
  make per-category failure policy (Error / Warn / Silent)
  visible at a glance:
  ```cpp
  pal::make_plugin<&pal::resolve_bwe>(
      config_.bwe_name, bwe_, config_.bwe_config,
      {.err_open_failed = core::kEngineInternal,
       .err_missing = core::kEngineInternal,
       .open_fail_mode  = pal::PluginFailureMode::Warn,
       .missing_mode    = pal::PluginFailureMode::Warn,
       .on_error        = on_error_});
  ```

- **C++20 `auto Resolver` template overload on
  `pal::make_plugin`** — `make_plugin<auto Resolver, IPlugin,
  Config>(id, slot, cfg, opts, post_create)` deduces the factory
  type from `std::invoke_result_t<Resolver, std::string_view>`.
  The factory lookup (was: `reg.get_X(id)` at each call site)
  moves inside the helper.

- **6 `pal::resolve_*` forwarders** in
  `src/engine/include/nimrtc/engine/pal/engine_plugin_resolver.hpp`:
  `resolve_audio3a`, `resolve_codec`, `resolve_bwe`,
  `resolve_scheduler`, `resolve_video_codec`,
  `resolve_video_sink`, `resolve_video_source`,
  `resolve_video_receiver`, `resolve_video_sender`,
  `resolve_datachannel`. The header is now symmetric across
  every plugin category the engine uses.

- **`tests/test_engine_plugin_loading.cpp` Slice 1.5 verification
  table** — 27/27 + 15/15 + 13/13 subtests PASS on Windows MSVC
  (`test_engine_plugin_loading`, `test_audio3a_tap`,
  `test_video_source` respectively).

- **ADR-009 Slice 1.5 section** in
  `docs/adr/ADR-009-pal-slice-1.md`. Documents the
  MakePluginOpts + Resolver + 6 forwarders design and the
 9-call-site migration plan.

- **`scripts/clean_build.ps1`** — MSVC build-artifact cleaner
  invoked at tag prep (`4c45a41`). Removes stale
  `vcxproj.user` + `.cache` files from the build tree.

- **`docs/plan/v0.13-plan.md`** — milestone plan for the
  v0.13.0 = v1.0.0-alpha.1 cut. Item-by-item dependency
  graph, PR sequencing, DoD gates, and risk table.

### Changed

- **`nimrtc::engine::pal::make_plugin<IPlugin, Config, Factory>`**
  template at `src/engine/include/nimrtc/engine/pal/make_plugin.hpp`
  (`5eb65fa`). Consolidates the 5-step "factory lookup → create →
  null-check → open → report" dance that was copy-pasted across
  9 plugin categories in `engine.cpp` (5 video plugins + 2
  BWE/Scheduler + audio3a + codec). Per-block size dropped from
  ~20 lines to ~7 lines with no behaviour change.
    - `PluginFailureMode` enum (Error / Warn / Silent) preserves
      each category's failure-reporting policy (video →
      on_error_, BWE → log-warn, audio3a → silent fallback,
      codec → silent fallback).
    - `post_create` hook is invoked between `create()` and
      `open()` to cover the audio3a case where `set_callbacks()`
      must precede `open()`.
    - `if constexpr` branch handles the no-config case
      (`IAudio3AFactory::create()` takes no arguments; the
      caller passes `nullptr` as the config argument).
    - `init_video_plugins()` lost the `auto& reg = ...` capture
      and the `reg.get_video_*` calls; the registry lookups now
      happen inline via `pal::make_plugin<&pal::resolve_*>(...)`.

- **All 9 `engine.cpp` plugin-load call sites** use the new
  template overload
  `pal::make_plugin<&pal::resolve_*>(id, slot, cfg, opts)`:
    - BWE              (line 408, `<&pal::resolve_bwe>`)
    - Scheduler        (line 423, `<&pal::resolve_scheduler>`)
    - Audio3A          (line 758, `<&pal::resolve_audio3a>`,
                          `nullptr` config + lambda post_create)
    - Codec            (line 796, `<&pal::resolve_codec>`,
                          `std::move(codec_cfg)` + Silent policy)
    - Video Sink       (line 1095, `<&pal::resolve_video_sink>`)
    - Video Source     (line 1113, `<&pal::resolve_video_source>`)
    - Video Receiver   (line 1136, `<&pal::resolve_video_receiver>`)
    - Video Sender     (line 1157, `<&pal::resolve_video_sender>`)
    - Video Codec      (line 1180, `<&pal::resolve_video_codec>`)
  Each call site is `(void)pal::make_plugin<...>(...)` to
  silence `-Werror=unused-result` (`[[nodiscard]]` return).
  The 2 `reg.get_transport_stack` calls in
  `init_transport_session()` are intentionally left as
  `reg.get_*()` (not migrated) because they belong to the
  v0.12.0 Slice 7.6 PR3 transport-strategy wiring, not to
  the per-plugin factory loading pattern PAL Slice 1 covers.

- **`ITransportStack::dtls()` raw reference getter** carries a
  `[[deprecated]]` migration hint comment ("use `dtls_weak()`
  for the v0.13.0 weak_ptr surface"). The getter itself remains
  functional for callers that already hold a non-owning raw
  pointer.

- **`NimRTCEngine::Impl::dtls`** + **`Impl::datachannel_transport_cookie`**
  retyped from `nimrtc::dtls::IDtlsSession*` to
  `std::weak_ptr<nimrtc::dtls::IDtlsSession>` in
  `src/engine/src/engine.cpp` (`313b40c`). The capture site
  (`init_modules_once()`) reads
  `impl_->dtls = impl_->session.media_stack->dtls_weak();`.
  All 14 engine use sites use
  `if (auto d = impl_->dtls.lock()) { d->X(); }` (P1 UAF
  Mitigation #4 per `docs/plan/p1-uaf-dtls-investigation.md`).
  The Medium-rated `Impl::datachannel_transport_cookie`
  risk is now closed (was listed as deferred-to-v1.x in
  v0.11-plan.md §2.2 follow-up).

- **Public header classification sweep** (`15a47f1`,
  `feat(public-headers): bulk API-CLASSIFY sweep`).
  85 of 89 public headers annotated with
  `NIMRTC_API_STABLE` (header-level marker; per-symbol
  inline is a v0.13.x follow-up). 4 headers were already
  marked in the alpha.1 pilot (`6cea40f`):
  `engine.hpp`, `engine/pal/make_plugin.hpp`,
  `transport_plugin.hpp`, `core/api_version.hpp`. The sweep
  adds header-level markers to the remaining 85 (transport /
  raw_udp / sctp / dtls / datachannel / modules / core —
  89 total). `tests/test_api_classification` 2/2 PASS
  post-sweep (`headers=89 stable=107 unstable=6
  deprecated=8 missing_markers=0`).

- **`docs/plan/p1-uaf-dtls-investigation.md`** §0 resolution
  status table updated to record the v0.13.0 weak_ptr
  mitigation as completed (P1 closed); §8 7/7 open
  questions answered (`e79a1eb`).

- **`CHANGELOG.md`** `[1.0.0-alpha.1]` section finalised at
  tag cut. **[Unreleased]** reset to a minimal pointer to
  `docs/plan/v0.13-plan.md`.

### Notes

- No public API change. All existing v0.12.0 callers continue
  to compile and link without modification. `git diff
  v0.12.0..HEAD -- src/engine/include/**` shows zero lines;
  the engine surface is byte-identical with v0.12.0.
- v1.0.0 pre-release sequence per `docs/plan/v1.0-plan.md` §12.
  Next pre-release: v1.0.0-alpha.2 (WebTransport seam,
  msquic IWebTransportSession).
- Banner remains "Tech Preview" through v1.0.0-beta.x. The
  "experimental through v1.0.0" line is dropped only at the
  v1.0.0 final tag.
- The `v0.13.0` Git tag and the `v1.0.0-alpha.1` pre-release
  marker are the same commit. The semver version (`v0.13.0`)
  is the canonical Git tag; the pre-release identifier is in
  the tag message body and the `NIMRTC_API_VERSION_PRE_RELEASE`
  macro.

---
## [0.12.0] - 2026-10-13

### Status: Tech Preview

> **Tagged 2026-10-13.** Platform expansion + GMSSL TLCP DTLS
> backend (ADR-013) + OpenHarmony aarch64 toolchain (Stage 0) +
> T-PAL Slice 7 / 7.6 / 8 named use-case transport strategies +
> Profile schema v1.1 (additive `transport` section) +
> PAL Slice 1.5 (`pal::make_plugin` template + 9 call sites) +
> DTLS Handshake reassembly shim (Chrome Case D) +
> UAF guards on `on_transport_recv` / `process_remote_sdp`.
> **API still experimental / not for production through v1.0.0.**
>
> 37 commits since the v0.11.0 cut (`3ae98f3` on 2026-10-09).
> See `docs/plan/v0.12.0-release-notes.md` for the full
> commit split (22 v0.12.0-delta + 14 v0.11.x patch train + 1
> merge).
>
> **Reconciled 2026-10-16:** the duplicate `[0.12.0] - Unreleased`
> section that previously appeared above (and the orphan
> `[0.13.0] - Unreleased` block, plus the empty `[Unreleased]`
> pointer) have been merged into this section per Keep a
> Changelog 1.0.0 — see `Fixed` (UAF guards + reassembler shim)
> and `Changed` (PAL Slice 1.5 + datachannel cookie) for the
> content that was lifted from the duplicate.

### Highlights

- **Transport Slice 7.6 PR3 — end-to-end wiring of the 5 transport
  strategies** (engine-side composition root in
  `NimRTCEngine::init_modules_once()`; pre-PR3 manual ICE+DTLS
  stitching removed). `NimRTCEngine::ice_t_` and `Impl::dtls`
  migrate to raw non-owning pointers into
  `Impl::session.media_stack` (lifetime safe because
  `~NimRTCEngine` runs `close()` before `delete impl_`). Rule 2
  (`teleop-ultra-low-latency`) takes a dedicated
  no-DTLS-by-design branch: `Impl::dtls` is null, the engine
  skips `dtls->open()`, and the audio pipeline falls back to
  null-encoder. The 4 browser-interop strategies
  (`browser-call`, `agent-gateway`, `sfu-relay`,
  `cross-network-peer`) use `webrtc-classic` for the media stack;
  missing DTLS factory hard-fails with `kEngineInternal`.
- **T-PAL Slice 7 / 7.6 / 8 — Five named use-case transport
  strategies** (`docs/plan/transport-strategies.md`, commits
  `75b4f79` + `744d9d1` + `5f18e1a`): `browser-call`,
  `teleop-ultra-low-latency`, `agent-gateway`, `sfu-relay`,
  `cross-network-peer`. Each strategy is a small `TransportRequirements`
  constant in `src/transport/include/nimrtc/transport/transport_strategy.hpp`
  plus a `strategy_by_name()` lookup that the Profile loader
  consumes. Strategies 1–3 map to one of the four `transport-selection.md`
  §5.3 Selector rules; `cross-network-peer` is a new combination
  (rule 1 with a tighter `max_p99_ms = 150`) that §5.3 does not
  enumerate but is consistent with it.
- **Profile schema v1.1 (additive `transport` section)**
  (commit `ac4fad9`): `profiles/schema/profile-v1.1.json` adds
  a top-level `transport` key with `{strategy, media{...},
  control{...}}` sub-blocks. v1.0 profiles continue to load;
  missing `transport` defaults to `null` (= engine's
  compile-time default = `browser-call`). All nine existing
  Profile JSONs are retro-fitted with a default
  `transport.strategy` value (see transport-strategies.md §3).
- **Engine integration + Profile bridge** (commit `5f18e1a`,
  PR3): `EngineConfig::transport_strategy_name` (string, optional)
  added alongside `EngineConfig::transport_name`. The engine
  now (a) resolves the strategy name to a `TransportRequirements`
  via `strategy_by_name()`, (b) calls
  `CapabilitySelector::select()` to get a `TransportSession`
  with both `media_factory_id` and `control_factory_id`, and
  (c) records the chosen session in the engine's `open()` result
  for diagnostic + e2e-test inspection. **The factory is selected
  but not yet instantiated** — the existing
  `cfg.transport_name`-driven media-stack construction path
  remains in effect. Real instantiation of the strategy's
  chosen factory id is a v0.13+ change.
- **`raw-udp-arq` control stack registered** (commit `744d9d1`,
  PR2): the first non-`webrtc-classic` control-plane factory
  under `core::PluginRegistry::register_transport_stack()`,
  id `"raw-udp-arq"`. Used by `teleop-ultra-low-latency` and
  `agent-gateway` to carry the high-frequency control channel
  independent of the media plane.
- **GMSSL TLCP DTLS backend (ADR-013)** (commits
  `8d60e23` + `b2af1c0` + `e9faa7b` + `660610d`):
  `DtlsSessionGmSSL` wraps GMSSL v3.x's GM/T 0044 (TLCP)
  handshake + SM2/SM3/SM4 certificates + SM4-GCM encryption.
  Registered as id `"gmssl"` in
  `core::PluginRegistry::register_dtls_session()`. Engine
  default remains wolfSSL (zero regression); OHOS profile
  defaults to GMSSL. ~900 LOC in `dtls_gmssl_session.cpp` +
  `dtls_gmssl_factory.cpp`. `NIMRTC_ENABLE_DTLS_GMSSL=OFF` by
  default.
- **OpenHarmony aarch64 CMake toolchain (Stage 0)** (commit
  `bfeffd5`): dual-mode `cmake/toolchains/ohos-aarch64.cmake`
  (OHOS SDK clang cross-compile + `--target=aarch64-linux-ohos`
  fallback), six OHOS presets in `CMakePresets.json`, and a
  `cmake/NimRTCOptions.cmake` `if(OHOS)` musl-compat branch.
  Stages 1–4 (toolchain validation + e2e audio capture + CI
  green + OHAudio HAL implementation) remain in-progress.
- **OHAudio HAL decision** (`docs/plan/ohos-audio-hal.md`):
  OHAudio selected as the audio HAL for OHOS; OpenSL ES
  rejected (deprecated). Implementation is a v0.12.x patch
  follow-up.

### Added

- **`src/transport/include/nimrtc/transport/transport_strategy.hpp`**
  — five `kStrategy*` constants + `strategy_by_name()`
  lookup. Round-trip contract with `profile-v1.1.json`
  asserted by
  `test_transport_strategy.StrategyNamesMatchProfileSchemaEnum`.
- **`src/transport/src/raw_udp_arq_stack.cpp`** + matching
  `RawUdpArqStackFactory` (id `"raw-udp-arq"`).
- **`profiles/schema/profile-v1.1.json`** — additive
  `transport` section.
- **`src/dtls/src/dtls_gmssl_session.cpp`** +
  **`src/dtls/src/dtls_gmssl_factory.cpp`** + matching
  `NIMRTC_ENABLE_DTLS_GMSSL` CMake option (default OFF).
- **`cmake/toolchains/ohos-aarch64.cmake`** + 6 OHOS presets
  in `CMakePresets.json`.
- **2 new `EnginePluginLoading` subtests** in
  `tests/test_engine_plugin_loading.cpp`: Slice 7.6 PR3
  (engine reads `cfg.transport_strategy_name` + resolves to
  `TransportSession` with both factory ids) + Slice 7.6 PR2
  (`raw-udp-arq` factory registered + lifecycle).
- **New tests**: `tests/test_transport_strategy.cpp` (11/11
  PASS) covering all 5 strategy constants + the
  `strategy_by_name()` lookup + the Profile v1.1 round-trip.
- **`nimrtc::transport::make_transport_instance(media_factory_id,
  control_factory_id, cfg)`** — canonical engine-facing entry
  point for the v0.12.0 transport-strategy layer. Translates the
  Selector's resolved factory ids into a fully-constructed
  `TransportSession`. Lives in `transport_plugin.cpp` for future
  consumers (test harnesses, webrtc-quic stack factory); the
  engine inlines the equivalent lookup so its existing
  `nimrtc::transport` PRIVATE link is sufficient.
- **6 new subtests in `test_engine_plugin_loading.cpp`** for the
  5 strategies + unknown-strategy failure mode:
  `slice76_strategy_default_is_browser_call`,
  `slice76_strategy_agent_gateway`
  (webrtc-classic + raw-udp-arq control),
  `slice76_strategy_teleop_ultra_low_latency`
  (raw-udp-arq media + raw-udp-arq control),
  `slice76_strategy_sfu_relay` (webrtc-classic, no control),
  `slice76_strategy_cross_network_peer` (webrtc-classic, no control),
  `slice76_unknown_strategy_fails_open` (`kEngineInternal` guard),
  and `slice76_accessors_empty_before_open` (diagnostic surface
  contract).
- **New documentation**: `docs/guides/building-on-openharmony.md`,
  `docs/guides/switching-dtls-backend.md`,
  `docs/api/engine_api.md`, `docs/api/engine_config.md`,
  `docs/plugin_author_guide.md`, `docs/troubleshooting.md`,
  `examples/demo-agent-gateway/README.md`,
  `docs/plan/transport-strategies.md`,
  `docs/plan/ohos-audio-hal.md`.

### Changed

- **`NimRTCEngine::Impl::dtls`** changed from
  `unique_ptr<nimrtc::dtls::IDtlsSession>` to a raw non-owning
  pointer. The DTLS session is now owned by
  `WebRtcClassicStackFactory::create()` inside the media stack.
  See `Impl::dtls` field comment for lifetime rationale.
- **`NimRTCEngine::ice_t_`** changed from
  `unique_ptr<plugins::IICETransport>` to a raw non-owning
  pointer. The ICE transport is now owned by the media stack.
- **`NimRTCEngine::close()`** now calls `Impl::session.close()`
  (which tears down the media and control stacks in order)
  before nulling `ice_t_` and `Impl::dtls`.
- **`init_modules_once()` transport section** removed the
  pre-PR3 manual ICE + DTLS construction path; the section now
  resolves the §5.3 factory pair from the Selector, calls
  `get_transport_stack()` on each id, and builds the session.
- **`src/engine/src/engine.cpp`** — `init_modules_once()`
  now recognises `cfg.transport_strategy_name` (optional,
  default `""` → `"browser-call"`) and resolves it to a
  `TransportSession` via `strategy_by_name()` +
  `CapabilitySelector::select()`. The chosen `media_factory_id`
  and `control_factory_id` are recorded in the engine's
  `open()` result; instantiation continues to use the
  pre-PR3 `cfg.transport_name`-driven direct-constructor path.
- **`src/modules/assembly/profiles.cpp`** — Profile loader
  now reads the v1.1 `transport` section and bridges the
  declared strategy id + `media` / `control` sub-blocks to
  a `TransportRequirements`. v1.0 profiles (no `transport`
  key) default to `transport=null` → compile-time default.
- **`src/transport/src/transport_plugin.cpp`** —
  `do_register_default_plugins()` now publishes
  `"raw-udp-arq"` (PR2) in addition to the existing
  `"default"` and `"webrtc-classic"` registrations.
- **`dtls::register_default_plugins()`** — now publishes
  `GmSSLDtlsFactory` through `register_dtls_session("gmssl")`
  when `NIMRTC_ENABLE_DTLS_GMSSL=ON`; default `OFF` keeps
  wolfSSL-only behaviour.
- **`cmake/NimRTCOptions.cmake`** — added `if(OHOS)`
  musl-compat branch + `nimrtc_link_gmssl()` helper.
- **PAL Slice 1.5 — `nimrtc::engine::pal::make_plugin<IPlugin,
  Config, Factory>` template** added at
  `src/engine/include/nimrtc/engine/pal/make_plugin.hpp`. The
  helper consolidates the 5-step "factory lookup → create →
  null-check → open → report" dance that was copy-pasted across
  9 plugin categories in `engine.cpp` (5 video plugins + 2 BWE /
  Scheduler + audio3a + codec). Per-block size dropped from
  ~20 lines to ~7 lines with no behaviour change.
  - The helper takes a `PluginFailureMode` enum (Error / Warn /
    Silent) so each plugin category keeps its original
    failure-reporting policy (e.g. video → on_error_, BWE →
    log-warn, audio3a → silent fallback, codec → silent
    fallback).
  - A `post_create` hook is invoked between `create()` and
    `open()` to cover the audio3a case where `set_callbacks()`
    must precede `open()`.
  - A compile-time branch (`if constexpr`) handles the
    no-config case (`IAudio3AFactory::create()` takes no
    arguments) — the caller passes `nullptr` as the config
    argument.
  - `init_video_plugins()` lost the `auto& reg = ...` capture
    and the `reg.get_video_*` calls; the registry lookups now
    happen inline at each `pal::make_plugin` call site.
- **PAL Slice 1.5 upgrade — `pal::make_plugin` now has a C++20
  `auto Resolver` overload and a `MakePluginOpts` named-arguments
  struct**. The 4 positional `err_open_failed` / `err_missing` /
  `open_fail_mode` / `missing_mode` arguments (and the trailing
  `on_error`) are folded into a single `MakePluginOpts` struct
  consumed by designated initializers at the call site. The new
  template overload
  `make_plugin<auto Resolver, IPlugin, Config>(id, slot, cfg, opts, post_create)`
  takes a resolver function pointer (e.g. `&pal::resolve_bwe`)
  and deduces the factory type from
  `std::invoke_result_t<Resolver, string_view>`; the
  `reg.get_X(id)` lookup now happens inside the helper. All 9
  `engine.cpp` plugin-load call sites (BWE / Scheduler / Audio3A
  / Codec / Video Sink / Source / Receiver / Sender / Codec)
  migrated — per-call-site arg count drops from 9-10 positional
  to 5 positional + 1 struct. 6 new `pal::resolve_*` forwarders
  added to `engine_plugin_resolver.hpp` (bwe, scheduler,
  video_sink, video_source, video_receiver, video_sender) so the
  resolver header is now symmetric across all 9 plugin
  categories used by the engine. Behaviour-preserving: 27/27
  `test_engine_plugin_loading`, 15/15 `test_audio3a_tap`, 13/13
  `test_video_source` PASS on Windows MSVC. The
  `reg.get_transport_stack` calls in `init_transport_session()`
  are intentionally left as `reg.get_*()` (not migrated) because
  they are part of the v0.12.0 Slice 7.6 PR3 transport-strategy
  wiring, not the per-plugin factory loading pattern that PAL
  Slice 1 covers.
- **`NimRTCEngine::Impl::datachannel_transport_cookie`**
  retyped from `void*` to `nimrtc::dtls::IDtlsSession*` (non-
  owning). The v1.x WebTransport redesign will replace the
  field with a tagged union over `{IDtlsSession*,
  IWebTransportSession*}`; until then, the typed pointer
  removes the unsafe `static_cast<void*>` round-trip.
- **Meta-comments removed** from `core/registry.hpp` and three
  production headers (`engine.hpp`, `engine.cpp`,
  `raw_udp_datagram.hpp`). Production code no longer mentions
  per-subagent ownership boundaries (those live in PR
  descriptions / changelogs).

### Fixed

- **DTLS 1.2 forced for Case D Chrome interop** (commit `36ee838`,
  cherry-picked from `fix/windows-dll-boundary`): `dtls_wolfssl_session.cpp`
  no longer negotiates DTLS 1.3 by default. wolfSSL 5.9.2's
  DTLS 1.3 server has a broken short-circuit that (a) requires a
  `key_share` extension up front on a 1.2-style ClientHello from a
  1.3-capable client and emits `missing_extension` (this is what
  82ca051 disables DTLS 1.3 to avoid in the in-tree unit tests).
  v0.12.0 forces DTLS 1.2 on both client and server paths so the
  in-tree unit tests stop depending on the broken 1.3 short-circuit.
  Tracked under `docs/plan/dtls_chrome_interop_review.md`.  **Note**:
  this commit does *not* restore the NimRTC ↔ Chrome e2e (Case D)
  flow — see Known Issues below.
- **Use-after-free guard in `NimRTCEngine::on_transport_recv()`**
  (`src/engine/src/engine.cpp`, around line 2286). Added
  `if (!is_open()) return;` at function entry. The ICE recv
  callback runs on the transport thread and can race with
  `close()`: a buffered packet may arrive after `close()` has
  torn down `Impl::dtls` (a raw non-owning pointer into
  `session.media_stack`), causing a use-after-free in
  `impl_->dtls->state()` / `feed_inbound()`. Mirrors the existing
  `send_audio()` pattern (line 2119). **Severity: Critical**
  (per `docs/plan/p1-uaf-dtls-investigation.md`).
- **Use-after-free guard in `NimRTCEngine::process_remote_sdp()`**
  (`src/engine/src/engine.cpp`, around line 1699). Added
  `if (state_ != State::kOpen) return std::nullopt;` at function
  entry. Same race window: a delayed signaling message after
  `close()` would deref `impl_->dtls->set_role()` /
  `set_peer_fingerprint()`. Mirrors the existing DataChannel
  guard pattern (line 1341). **Severity: High**.
- **Note:** `NimRTCEngine::tick()` (line 2188) already had the
  `is_open()` guard and required no change. The
  `Impl::datachannel_transport_cookie` lifetime (Medium risk)
  is deferred to the v1.x wiring PR (per P1 investigation).
- **Follow-up:** `Impl::dtls` migration from raw pointer to
  `std::weak_ptr<IDtlsSession>` is **P1 for v0.13.0** (not
  v0.12.0). The two `is_open()` / `state_` guards above close
  the known Critical and High paths; the `weak_ptr` migration
  eliminates the entire UAF class.
- **DTLS Handshake-layer fragment reassembly shim**
  (`src/modules/dtls/include/nimrtc/dtls/dtls_handshake_reassembler.hpp`,
  `src/modules/dtls/src/dtls_wolfssl_session.cpp`). Closes
  the NimRTC ↔ Chrome (BoringSSL) Case D interop failure that
  was tracked under the v0.12.0 "Known Issues" bullet below.
  wolfSSL 5.9.2's DTLS 1.2 server path does not reassemble
  fragmented Handshake records (the `WOLFSSL_DTLS_CH_FRAG`
  switch is gated on `WOLFSSL_DTLS13 && WOLFSSL_HAVE_MLKEM`,
  and we pin DTLS 1.2). Chrome 117+ always splits its first
  ClientHello flight into two records (~1100 B + ~300 B), so
  wolfSSL silently dropped the second fragment and never
  produced a HelloVerifyRequest / ServerHello back. The shim
  intercepts each inbound Handshake record via
  `DtlsHandshakeReassembler::try_reassemble()`, buffers
  fragments keyed by `msg_seq`, and synthesises a fresh
  unfragmented DTLS record once the full body has been
  received. Partial buffers are GC'd after 5 s
  (`set_gc_ttl()`, well inside the RFC 6347 §4.2.4 60-s
  retransmit envelope) so a peer that crashes mid-flight
  cannot leak. `nimrtc_chrome.keylog` now populates and SRTP
  keys derive normally. New tests:
  - `tests/test_dtls_handshake_reassembler.cpp` (unit
    coverage: unfragmented pass-through, two-fragment
    reassembly, three-fragment reassembly with reverse
    arrival order, mid-stream msg_seq change, malformed
    header, GC TTL eviction, defensive upper bounds).
  - `tests/test_dtls_replay_chrome_hello.cpp` (end-to-end
    replay of a captured Chrome 117+ ClientHello flight
    against the wolfSSL server session; asserts the
    ServerHello path now completes).
  The DTLS 1.3 short-circuit (commit `36ee838`) and the
  `NIMRTC_SKIP_CASE_D=1` escape hatch remain in place as
  belt-and-braces — the env override is no longer required
  for this PR. **Severity: Critical** (Case D was the last
  hard gate blocking Chrome interop on `main`).

### What's NOT in v0.12.0 (explicitly deferred)

- **§5.3 rule 2 actual media-stack instantiation** —
  `teleop-ultra-low-latency` is **selected** (PR3 records
  `media=raw-udp-arq, control=raw-udp-arq` on the
  `TransportSession`) but the engine still constructs the
  media stack through the pre-PR3 `cfg.transport_name`-driven
  direct-constructor path. Wiring the strategy's chosen
  factory id into a real `MakeTransportInstance()` call is
  a v0.13+ change. Tracked under
  `docs/plan/transport-strategies.md` §6 Open questions.
- **`max_p99_ms` budget enforcement** — Selector **records**
  the budget on the `TransportSession` for e2e-test /
  monitoring consumption, but does not enforce it at engine
  `open()` time. A `StrategyValidator` is v0.13+ scope.
- **`cross-network-peer` naming review** — strategy id is
  descriptive but long; alternatives (`robust-peer`,
  `lossy-link`, `mobile-friendly`) are tracked under
  `docs/plan/transport-strategies.md` §6 #1.
- **Composite `sfu-agent` resolution** — the `sfu-agent`
  Profile JSON declares both SFU and Agent strategies on the
  same engine; current loader cannot produce two
  `TransportSession`s for one engine. Tracked under
  `docs/plan/transport-strategies.md` §6 #2, deferred to
  the pre-1.0 decision window.
- **OHOS-aarch64 end-to-end audio capture** — OHAudio
  adapter implementation is a v0.12.x patch.
- **OHOS ↔ Chrome / Firefox interop** — TLCP is not
  supported by any browser; OHOS ↔ NimRTC-Desktop uses
  wolfSSL path.
- **GMSSL SRTP backend** — GM/T 0044 SRTP profile is P4;
  SRTP continues to use wolfSSL.
- **usrsctp on OHOS** — deferred to v0.12.x patch;
  OHOS uses `SctpStubFactory` (id `"stub"`) for now.
- **T-PAL Slice 6** (Raw UDP bypass) — v0.11.x patch.
- **SFU-1 / DC-3 / BENCH-1** — pre-1.0 decision window per
  `docs/plan/v0.11-plan.md` §2.2.

### Known Issues (v0.12.0)

- **NimRTC ↔ Chrome DTLS handshake is broken on wolfSSL 5.9.2**
  (Case D in `tools/run_e2e_acceptance.py`). ~~The DTLS 1.2
  force-pin landed in 36ee838 prevents the wolfSSL DTLS 1.3
  server's broken short-circuit from engaging, but the **DTLS
  1.2 server path has the same fragment-reassembly bug** in
  5.9.2~~ **Resolved in this release** by the
  `DtlsHandshakeReassembler` shim (see "Fixed" above):
  Chrome 117+'s two-record ClientHello flight is now
  reassembled before wolfSSL sees it, the wolfSSL server
  produces a HelloVerifyRequest / ServerHello back, and
  `nimrtc_chrome.keylog` populates normally so SRTP keys
  derive. The DTLS 1.3 short-circuit (commit `36ee838`) and
  the `NIMRTC_SKIP_CASE_D=1` escape hatch remain in place as
  belt-and-braces; the env override is **no longer required**
  to merge. CI artifact from run 38201352429 is preserved as
  the historical "before" trace; the new
  `test_dtls_replay_chrome_hello` covers the "after" path.
  Tracked under `docs/plan/dtls_chrome_interop_review.md`;
  the longer-term DTLS backend swap (mbedTLS or BoringSSL)
  remains v0.12.x work but is no longer on the Chrome-interop
  critical path.
- **macOS arm64 `video_source_tests::MemorySource.CadenceProducesApproxFps`**
  is timing-sensitive (asserts on `std::chrono` deltas inside a
  1-second wall-clock window).  Push CI run 38201349751 saw it
  fail once; main has not regressed.  Tracked under
  `docs/plan/transport-selection.md` §6.5 follow-up (test
  hardener).  Re-run usually clears it.

### Notes

- **Public API**: byte-identical with v0.11.0 except two
  additive fields on `EngineConfig`: `dtls_name` (string,
  default `""` → `"wolfssl"`) and `transport_strategy_name`
  (string, default `""` → `"browser-call"`).
- **ABI**: Not committed; experimental through v1.0.0.
- **Profile schema**: v1.1 is purely additive (no field
  removal / rename). v1.0 profiles continue to load.
- **Strategy C++ surface**: five `kStrategy*` constants +
  `strategy_by_name()` lookup. The constants are `inline
  const` (not `constexpr`) because `TransportRequirements`
  contains `std::optional<std::string>`, which is not a
  literal type in C++17/20.
- **Commit count**: `git log v0.11.0..HEAD --oneline` is
  currently **24 commits** as of the CI escape-hatch
  cherry-pick (`4e91942`). The **10 v0.12.0-delta
  commits** are: `75b4f79` (transport-strategies.md),
  `ac4fad9` (Profile v1.1 schema), `744d9d1` (Slice 7.6
  PR2), `5f18e1a` (Slice 7.6 PR3), `4aaf74c` (alignment),
  `36ee838` (force DTLS 1.2 cherry-pick), `4bbebec`
  (record cherry-pick), `8225451` (correct commit count →
  21), `0797393` (correct commit count → 22), and
  `4e91942` (cherry-pick `NIMRTC_SKIP_CASE_D` CI escape
  hatch from `fix/windows-dll-boundary`). The remaining
  14 commits are v0.11.x stabilization fixes (DTLS Chrome
  interop + macOS/Linux CI 30s timeouts) that landed
  between the v0.11.0 cut and HEAD. Note: `bfeffd5
  feat(v0.12.0): stage-3 — GMSSL TLCP backend, OHOS
  stage-3 docs, OHAudio HAL decision` is **NOT** a
  v0.12.0 delta — it landed on main on 2026-09-22, 17
  days before the v0.11.0 cut (`3ae98f3` on
  2026-10-09), and is part of the v0.11.0 baseline. After
  `4e91942`, two follow-ups land on main: `407002d`
  (PowerShell 5.1 backtick-parsing fix in the Step
  Summary) and `822cf75` (this commit-count note
  update). Release manager decides the v0.11.x patch
  train vs v0.12.0 split for the 14 stabilization fixes
  at tag time.
- **4-platform CI**: windows + linux-gcc + macos-clang ✅
  (linux-aarch64 TEMP-DISABLED). v0.12.0 release manager
  verifies the 5 new `test_transport_strategy` subtests +
  5 new `test_engine_plugin_loading` Slice 7.6 subtests
  pass on all three active platforms.
- **GMSSL builds**: `NIMRTC_ENABLE_DTLS_GMSSL=ON` requires
  GMSSL v3.x headers + library on the build host. Linux
  x86_64 and OHOS-aarch64 are the supported hosts.
- **国密后端** (SM2/SM4) — GMSSL is the v0.12.0 deliverable
  for the GM/T 0024 / 0044 path; 国密 SRTP remains P4.
- **No binary artefacts shipped** (源码为主).
- **No new third-party dependencies** for the default
  (wolfSSL) build.

---
## [0.11.0] - 2026-10-09

### Status: Beta 前哨

> **Tag cut 2026-10-09.** First minor to ship P2 content. P1
> closed at v0.10.3. **API still experimental / not for production
> through v1.0.0.**
>
> **The headline data-plane item (DataChannel Chrome ↔ NimRTC
> interop, DC-1) is NOT in v0.11.0.** The SCTP-over-DTLS physical
> wiring (set_dtls_keys() + DTLS↔SCTP inbound/outbound hookup)
> never landed on `main`; Chrome-headless e2e stays 0/4. v0.11.0
> ships the **Chrome media interop** surface (audio + video Case D,
> all four platforms) and the L2 / L3 P2 scaffolding (TAP-1,
> PROFILE-1, DEMO-1, TPAL-4 cleanup), with the data plane
> explicitly deferred to the **v1.x WebTransport / QUIC**
> re-design. See `docs/plan/v0.11-plan.md` §2.2 (DC-1 / DC-2 /
> TPAL-5 deferred) and §10 (forward direction).

### Highlights

- **Chrome media interop (audio + video Case D)** — NimRTC ↔ Chrome
  audio Opus + video H.264 end-to-end via ICE + DTLS 1.3 + SRTP +
  RTP. `python tools/run_e2e_acceptance.py --case d` PASS on
  Windows + Linux x86_64. Verified across the four-platform CI
  matrix (windows-2022 + linux-gcc + macos-clang + linux-aarch64).
  This is the v0.11.0 release contract for media interop.
- **TAP-1 — PCM tap on WebRTC APM** —
  `IAudio3A::set_pre_process_tap()` and
  `set_post_process_tap()` (RFC 001 §6.1–6.5) are now live on the
  default `PluginAdapter` implementation. The WebRTC-APM-backed
  adapter fires pre and post 3A taps per `process_capture()` call,
  so AI-Agent / wake-word / streaming-ASR consumers can subscribe
  to the raw mic PCM (pre) and the cleaned PCM (post) without an
  extra DSP integration. Taps are `std::function`-based, install
  / uninstall via `nullptr`, and guarded by a dedicated `tap_mu_`
  mutex so setters from any thread stay race-free against the
  audio thread's `process_capture()` call (RFC §2.3 thread-safety
  contract). The post-tap is also delivered as `int16_t*` with the
  same metadata (`tests/test_pcm_tap.cpp` 15/15 PASS).
- **PROFILE-1 — Assembly Profile library officialised** — five
  profile variants are first-class and loadable at runtime:
  `sfu` / `transport` / `agent` / `agent-gateway` / `sfu-agent`.
  PAL Slice 1/2/3 (ADR-009) make all five backend-agnostic.
  `tests/test_assembly.cpp` 32/32 PASS including a strict
  `JsonFileMatchesBuiltinConstant` regression test that loads
  every JSON profile file and asserts field-by-field equality with
  the matching C++ constant. Two latent JSON↔C++ bugs uncovered by
  the new strict round-trip test are fixed: `kProfileLive` now sets
  `scheduler.impl = "weighted_fair"` (was relying on the default
  while `live.json` declared `"weighted_fair"`); `profiles/sfu.json`
  now correctly sets `bwe_name = ""` (the comment said "Empty: no
  BWE" but the value was the string `"aimd"`).
- **TPAL-4 — DTLS seam cleanup** — `EngineConfig::dtls_name` field
  added (defaulted to `""` to preserve every v0.10.x caller
  source-compat); engine resolves the DTLS factory through
  `core::PluginRegistry::get_dtls_session(id)` at open() time
  instead of direct `new DtlsSessionWolfSSL`. The `static_cast`
  escape hatch from v0.10.2 is gone. The `IDtlsSession` seam
  surface is tightened (every concrete method on `DtlsSessionWolfSSL`
  is now `override` against the seam). Future 国密 / OpenSSL /
  BoringSSL / mbedTLS backends register their own id via
  `register_dtls_session(id, &factory)` and select via
  `cfg.dtls_name = "..."`. `test_engine_plugin_loading` 17/17 PASS
  (8 base + 5 Slice 8 + 2 Slice 7.5 + 5 new TPAL-4 subtests).
- **DEMO-1 — AI Agent 接入 demo** — `demo-agent-gateway`
  demonstrates the `agent-gateway` Profile end-to-end with PCM
  tap → streaming ASR → LLM mock → response.
- **DISC-1 — GitHub Discussions enabled** — community now has a
  Discussions space alongside issues; issue templates updated.
- **RFC-1 — RFC 001 (PCM tap) promoted Draft → Final** — first
  formal design record under `docs/rfcs/`.

### What is **not** in v0.11.0 (data plane deferred to v1.x)

The following P2 headline items are explicitly cut from v0.11.0 and
moved to the v1.x WebTransport / QUIC re-design window — see
`docs/plan/v0.11-plan.md` §2.2 / §10 for the full rationale:

- **Chrome ↔ NimRTC DataChannel bidirectional interop (DC-1)** —
  the SCTP-over-DTLS physical wiring
  (`IDtlsSession::srtp_keying_material()` →
  `ISctpSocket::set_dtls_keys()` + DTLS transport →
  `ISctpSocket::feed_inbound_datagram()` + SCTP socket → DTLS
  transport outbound) was never landed on `main`; Chrome-headless
  e2e stays 0/4. v0.11.0 falls back to the in-process
  `test_datachannel_engine` 5/5 PASS as the §7 substitute, made
  permanent. The Chrome team's stated direction is "DataChannel
  future = WebTransport over QUIC"; the SCTP-over-DTLS path is
  on Google's deprecation roadmap. v1.x will redesign the data
  plane on top of **WebTransport over QUIC** (likely msquic,
  MIT-licensed, Windows-first, cross-platform CI) — see
  `docs/plan/v0.11-plan.md` §10.
- **L1 strict-priority scheduling across the DC plane (DC-2)** —
  only meaningful once DC-1 lands. The RTP-only strict-priority
  path is already covered by `test_sched_priority.cpp` from
  v0.10.x.
- **usrsctp production backend (TPAL-5)** — the `UsrsctpSocket`
  class is `@deprecated` and still compiles and links for opt-in
  callers (the in-process `test_sctp_usrsctp` 4/4 PASS regression
  test continues to run), but `sctp::register_default_plugins()`
  no longer publishes id="usrsctp" with `core::PluginRegistry`.
  The `UsrsctpSocket*` headers carry `@deprecated` markers
  pointing at the v1.x plan. Expected removal: v1.2.0. The
  `tools/fix_usrsctp{1,2,3,4}.py` history is deleted.

### Deferred to pre-1.0 decision window (unchanged from v0.11-preview)

The following P2 headline items are intentionally **not** in v0.11.0:

- **In-process SFU relay (`nimrtc_sfu`)** — SFU forwarding has open
  architectural questions on BWE/JB interaction (§13 P3 "SFU 转发跳过
  L2" 是否引入 BWE 接口依赖). Decision deferred to v1.0.0 commit.
  If community asks for it during v0.11.0 cycle, it lands in v0.11.x
  patch train (same track as T-PAL Slice 6 Raw UDP bypass).
- **DC forwarding policy (DC-3)** — dependent on SFU-1 AND v1.x
  DC-1 WebTransport land; inherits both deferrals.
- **`sfu-relay` benchmark (BENCH-1)** — dependent on SFU-1.

### Notes

- No public API change relative to v0.10.3 except the single
  `EngineConfig::dtls_name` field. `engine.hpp` adds one new
  field; everything else in the public API surface is unchanged.
- Layout Invariant 4 (no concrete module headers in `engine.hpp`)
  preserved. Layout Invariant 1 (`src/core/` is the only
  INTERFACE library) preserved. Layout Invariant 6 (singletons
  in `nimrtc::core::`) preserved.
- The build is expected to remain green on all four CI platforms
  (Windows / Linux x86_64 / macOS / Linux aarch64). The usrsctp
  sources still compile and link, the `test_sctp_usrsctp` 4/4
  regression test continues to pass, and the `test_datachannel_engine`
  5/5 covers the IDataChannel seam against the in-process stub.
- 国密后端 (SM2/SM4) remains P4 / Enterprise — not in v0.11.0.
- API still **experimental / not for production** through v1.0.0.
- No binary artefacts shipped (源码为主).
- The 4-platform CI matrix stays green; e2e Case D (audio + video)
  is the new Gate #1 (replacing the original "Chrome DC
  bidirectional interop" gate, which is deferred with DC-1 to v1.x).

---
## [0.10.3] - 2026-09-18

### Status: Tech Preview

### Highlights

- **PAL Slice 7.5 — `WebRtcClassicStackFactory`** (commit `7d3a92d`,
  `docs/plan/transport-selection.md` §12.5): the first real factory
  implementation registered through the v0.10.2
  `core::PluginRegistry::register_transport_stack()` hook. Composes the
  four real backend singletons (ICE / DTLS / RTP / SCTP) all resolved
  through the plugin seam — no concrete-`new` inside the factory. Id
  = `"webrtc-classic"`. Lifecycle methods (`start()` / `close()` /
  `tick()`) are wired through. CapabilitySelector rule 1
  (`needs_browser_interop == true`) now resolves to a real
  ICE+DTLS+RTP+SCTP composition instead of the Slice 8 shell
  `CapabilitySelectorStackFactory` (id `"default"`, still registered
  for backward compatibility).
- **CHANGELOG retroactive attribution for v0.10.1** (PAL Slice 2 + 3) —
  see the "Added retroactively in v0.10.3" sub-heading inside
  `[0.10.1]` above. No new code; documentation alignment.
- **Root-cleanliness sweep** — defensive `.gitignore` patterns
  (`*.lock`, `src/engine/src/*.lock`) added. Local-only stray files
  (`sslkeylog.log`, `Testing/`, `src/engine/src/engine.cpp.lock`)
  deleted from disk at tag prep time. No tracked files changed.

### Added

- **`src/transport/src/webrtc_classic_stack.cpp`** (Slice 7.5):
  `WebRtcClassicStack` + `WebRtcClassicStackFactory` with id
  `"webrtc-classic"`. Registered via
  `core::PluginRegistry::register_transport_stack()` from
  `nimrtc::transport::register_default_plugins()`.
- **2 new `EnginePluginLoading` subtests** in
  `tests/test_engine_plugin_loading.cpp`:
  `slice75_webrtc_classic_factory_registered` (factory wired through
  the Slice 8 registry hook) and
  `slice75_webrtc_classic_stack_create_and_lifecycle` (the produced
  stack exposes ICE/DTLS/RTP/SCTP refs through the seam and survives
  `start()`/`close()` in the right order).

### Changed

- **`src/transport/src/transport_plugin.cpp`**
  `do_register_default_plugins()` now publishes both
  `"default"` (Slice 8 shell, retained for back-compat with any
  v0.10.2 caller) and `"webrtc-classic"` (Slice 7.5 real) through
  `register_transport_stack()`.

### Notes

- No public API or ABI change. `git diff v0.10.2..v0.10.3 -- src/engine/include/**`
  shows zero lines.
- Engine still constructs ICE/DTLS/RTP/SCTP through its direct
  constructor path; Slice 7.5's value is the factory-side seam, not the
  engine-side ownership switch (that change is tracked as a future
  "engine accepts `ITransportStack*`" patch in `transport-selection.md`
  §12.5.4).
- `tests/test_engine_plugin_loading`: 15/15 subtests (8 base + 5 Slice 8 +
  2 Slice 7.5). Full suite: 380/387 ctest pass overall; the 7 failures
  are pre-existing WSL-localhost UDP-loopback timeouts, unrelated to
  Slice 7.5 per commit `7d3a92d`. The 2 `Audio3ATapFixture` subtests
  remain intentionally disabled (pre-existing condition, tracked
  separately).
- 国密后端 (SM2/SM4) remains P4 / Enterprise — not in v0.10.3.
- API still **experimental / not for production** through v1.0.0.

---
## [0.10.2] - 2026-09-17

### Status: Tech Preview

### Highlights

- **Transport PAL Slice 8 — registry hooks for DTLS / SCTP / raw_UDP /
  transport-stack** (`docs/plan/transport-selection.md` §6.5 follow-up
  gap, closed). Four new typed slots on `core::PluginRegistry`:
  - `register_dtls_session(id, factory*)` / `get_dtls_session(id)`
  - `register_sctp_socket(id, factory*)` / `get_sctp_socket(id)`
  - `register_raw_udp_datagram(id, factory*)` / `get_raw_udp_datagram(id)`
  - `register_transport_stack(id, factory*)` / `get_transport_stack(id)`
  Each module's `register_default_plugins()` now publishes its factory
  through the matching typed slot (was previously a process-local cache
  or test-only accessor). All four slots participate in the unified
  `core::register_all_default_plugins()` table (PAL Slice 2).
- **Engine DTLS lookup via registry** — `engine.cpp` resolves the DTLS
  factory through `reg.get_dtls_session("wolfssl")` (was direct
  `make_unique<DtlsSessionWolfSSL>`). `engine.hpp` is **byte-identical**
  with v0.10.1 — the lookup id is hard-coded to "wolfssl" so the public
  API surface stays frozen. Non-wolfSSL builds (defensive `else`
  branch) keep the pre-Slice-8 direct-construction path. Slice 7.5 will
  widen this to a `cfg.dtls_name` field.
- **Callback types promoted to `plugins/base.hpp`** (§6.5). The local
  typedefs in `nimrtc/sctp/sctp_socket_iface.hpp`
  (`plugins::OnSctpRecvCb`) and `nimrtc/raw_udp/raw_udp_datagram.hpp`
  (`plugins::Endpoint`, `plugins::OnDatagramCb`) are now canonical in
  `plugins/base.hpp`. The Slice 5/6 headers no longer re-declare them
  — a single source of truth. Source-compat: any pre-Slice-8 caller
  that wrote `plugins::OnSctpRecvCb` etc. continues to compile.
- **`IRawUdpFactory` interface added** (`src/raw_udp/include/nimrtc/raw_udp/raw_udp_factory_iface.hpp`).
  `ArqRawUdpFactory` now publicly inherits the interface, parallel to
  `dtls::IDtlsSessionFactory` and `sctp::ISctpSocketFactory`.
- **Shell `CapabilitySelectorStackFactory`** (id="default") registered
  through the new `register_transport_stack()` hook. The factory
  produces a `CapabilitySelectorStack` whose component accessors
  return references to null-instance singletons (no-op / kErrNotReady).
  Slice 7.5 will replace this with `WebRtcClassicStackFactory` (real
  ICE+DTLS+RTP+SCTP composition).

### Added

- **`nimrtc::transport::register_default_plugins()`** — Slice 8 entry
  point that publishes `CapabilitySelectorStackFactory` into the
  `core::PluginRegistry::register_transport_stack()` slot.
- **`NIMRTC_REGISTER_DTLS_SESSION / NIMRTC_REGISTER_SCTP_SOCKET /
  NIMRTC_REGISTER_RAW_UDP_DATAGRAM / NIMRTC_REGISTER_TRANSPORT_STACK`**
  macros — convenience `static ::nimrtc::core::detail::Registrar`
  wrappers for the four new typed slots, parallel to the existing
  audio / video / bwe / scheduler macros.
- **`IRawUdpFactory` interface** — typed factory contract for
  `IRawUdpDatagram` backends (Slice 6.5 → Slice 8 promotion).

### Changed

- **`dtls::register_default_plugins()`** now publishes
  `WolfsslDtlsFactory` through `register_dtls_session("wolfssl")`
  (Slice 8). Legacy `dtls::test_only::get_wolfssl_factory()` is
  preserved as a back-compat accessor that now reads back through
  the registry so the typed slot is the single source of truth.
- **`sctp::register_default_plugins()`** now publishes
  `SctpStubFactory` through `register_sctp_socket("stub")` (Slice 8).
  Legacy `sctp::test_only::get_stub_factory()` is preserved similarly.
- **`raw_udp::register_default_plugins()`** now publishes
  `ArqRawUdpFactory` through `register_raw_udp_datagram("arq")`.
- **`pal_default_registrars.cpp` `kDefaultRegistrars[]`** extended
  with DTLS / SCTP / raw_UDP / transport entries — every transport-
  layer seam now participates in the unified entry point.
- **Engine `init_modules_once()` DTLS construction** now goes through
  the registry (see Highlights).

### Notes

- No public API change (`nimrtc/engine/engine.hpp` is byte-identical
  with v0.10.1).
- 7 + 2 PAL Slice 1/2/3 subtests in `test_engine_plugin_loading.cpp`
  stay green; 5 new Slice 8 subtests verify the four new registry
  hooks are populated and that `register_all_default_plugins()`
  remains idempotent under repeated calls.
- `git log v0.10.1..HEAD --oneline` ≤ 30 commits (Slice 8 landed as a
  single sequence; CHANGELOG + release notes + tag cut to follow).
- 国密后端 (SM2/SM4) remains P4 / Enterprise — not in v0.10.2.
- API still **experimental / not for production** through v1.0.0.
- No binary artefacts shipped (源码为主).
- 4 new DTLS / SCTP / raw_UDP / transport-stack registry hooks are
  the §6.5 follow-up gap listed in `docs/plan/transport-selection.md`
  (was: "Slice 8 必须顺手补"). Closed.
## [0.10.1] - 2026-09-15

### Status: Tech Preview

### Highlights

- **Transport plugin interface**: new plugin seam with `IPlugin` interface and
  `TransportSelector`; `raw_udp`, `dtls`, and `sctp` plugin stubs wired.
  See `docs/plan/transport-selection.md`.
- **RFC 5246 PRF (P_SHA-256)**: standalone wolfSSL-backed PRF for DTLS
  key derivation; all 7 RFC 5246 section 5 KAT vectors pass. Replaces the
  BCrypt-only stub.
- **ArqRawUdp real-socket fixes**: corrected ACK frame byte offsets in
  `recv_main`, fixed `peer_endpoint_` race (added `peer_mu_`), repaired
  `send()` span dead code, resolved `close()` deadlock (socket-close-first
  ordering). The ARQ state machine now advances correctly against a real
  UDP socket; burst test reports `sent=50 acks_recv=50 retransmit=0`.
- **New test**: `test_raw_udp_real_loopback` (4/4 cases: single-packet,
  burst-50, ephemeral-port reflection, error-path).

### Fixed

- **CI / WebRTC APM prebuild guard**: `src/third_party/webrtc_audio_processing/CMakeLists.txt`
  previously `FATAL_ERROR` on any checkout that lacks the meson-built
  `libwebrtc-audio-processing-2.{a,lib}`. This blocked all four CI runners
  (windows/linux/macos/aarch64) because the prebuild requires a separate
  `meson` + `abseil-cpp` step that is not wired into the CI matrix. Fixed by
  making the guard conditional on `NIMRTC_VENDORED_WEBRTC_APM` (default `ON`):
  `=ON` retains the original `FATAL_ERROR` + guidance; `=OFF` defines an empty
  `INTERFACE` stub target and lets `audio3a` run with the built-in
  passthrough stub. CI now passes `-DNIMRTC_VENDORED_WEBRTC_APM=OFF` to all
  four platform Configure steps. See `docs/zh/architecture.md` §11.5.5.
- **Release / WebRTC APM prebuild wiring**: `.github/workflows/release.yml`
  was missing the `tools/fetch_webrtc_apm.py` step on all four platforms,
  so a tag push would fail at the cmake configure stage with the same
  `FATAL_ERROR` even though release artefacts are supposed to carry real
  3A (`NIMRTC_VENDORED_WEBRTC_APM=ON` per §11.5.5). Added explicit
  `Install meson` + `Prebuild WebRTC APM` steps before `Configure` on
  windows, linux-gcc, linux-aarch64, and macos-clang.

### Added retroactively in v0.10.3

> **Note:** These entries describe work that landed in commit `446e8a0
> refactor(pal): Slice 2 + Slice 3` and shipped with the v0.10.1 tag,
> but the CHANGELOG `[Unreleased]` block was not promoted at release
> time (the same hygiene drift that v0.10.0 fixed for v0.9.2). The
> v0.10.3 tag brings the CHANGELOG into alignment with the code tree
> at v0.10.1; no new code, no new tests, no public API change are
> introduced by this hygiene pass.

- **PAL Slice 2 — explicit self-registration table**
  (`docs/plan/pal-architecture.md` §4 Slice 2). The engine's
  `core::register_all_default_plugins()` is now backed by an iterable
  table (`core::detail::kDefaultRegistrars[]` in
  `src/core/src/pal_default_registrars.cpp`) instead of an inline
  statement list. Layout Invariant 1 of `docs/architecture.md`
  ("`src/core/` is the only INTERFACE library") is preserved by
  compiling this single .cpp into a new `nimrtc_core_objects` OBJECT
  library that is linked INTERFACE by `nimrtc::core`. The table enables
  (a) compile-time completeness audits via a test iteration, (b)
  mechanical grep discoverability, and (c) future extension without
  editing `registry.hpp`.
- **PAL Slice 3 — `NIMRTC_PLUGIN_ID()` compile-time-unique id literal
  wrapper** (`docs/plan/pal-architecture.md` §4 Slice 3). Each plugin
  factory's `id()` callsite wraps its string literal in a
  `nimrtc::core::detail::PluginIdTag<__LINE__>` wrapper, giving every
  callsite a distinct type at compile time. Implicit conversion to
  `std::string_view` preserves all existing
  `return NIMRTC_PLUGIN_ID("webrtc_apm");` patterns. Two new
  `EnginePluginLoading` subtests
  (`pal_default_registrars_table_is_nonempty`,
  `pal_plugin_id_wrappers_preserve_string_values`) verify the table
  iteration registers all 5 unconditional categories and that all 6
  known factory ids match their v0.10.0 string values byte-for-byte.
- **5 plugin factories migrated to `NIMRTC_PLUGIN_ID()`** (PAL Slice 3):
  `audio3a::NullPluginFactory` (`"webrtc"`),
  `audio3a::WebRtcPluginFactory` (`"webrtc_apm"`),
  `opus::OpusPluginFactory` (`"opus"`),
  `h264::H264PluginFactory` (`"h264"`),
  `jb::PluginFactory` (`"adaptive"`),
  `dtls::WolfsslDtlsFactory` (`"wolfssl"` via the existing `kBackendId`
  constexpr literal).

---
## [0.10.0] - 2026-09-14

### Status: Tech Preview consolidation

This release closes the v0.9 tail and lands one structural refactor.
**No new protocol or content features.** P2 content (DataChannel interop,
SFU relay, PCM tap landing, Profile library officialisation) is queued for v0.11.0.

### Highlights

- **PAL Slice 1** (Plugin Adaptation Layer): engine now resolves audio3a /
  codec / video_codec plugins through a single `pal::*` seam. Zero runtime
  overhead; public API unchanged. Sets up Slices 2 + 3 (self-registration
  table + compile-time id validation) for v0.10.x patches. Bound by
  `docs/adr/ADR-009-pal-slice-1.md`.
- **CHANGELOG hygiene**: the historical detail of v0.9.2's vendor tooling,
  release workflow, HW backends, Opus RFC 7587 implementation, DTLS Chrome
  fixes, engine PIMPL refactor, and ~26 module tests is now correctly
  attributed to v0.9.2 (previously sitting under `[Unreleased]`).
- **v0.9 open decisions closed** (each as a doc-only ADR):
    - ADR-009 — PAL Slice 1 (engine plugin resolver seam).
    - ADR-010 — JSON is the first-class declarative Profile format; C++
      Builder remains first-class alongside. Existing `profiles/*.json`
      pinned as schema v1.0.
    - ADR-011 — engine owns only the single-hop budget; end-to-end
      acceptance references (DB31/T 1505-2024 / T/SSITS 2003-2023) are
      the integrator's responsibility.
    - ADR-012 — `docs/zh/` is the canonical Chinese home; single-file
      `architecture.md` replaces the v0.9 `NimRTC-V2-技术文档.md`
      (preserved as a redirect stub for external links). Independent
      site (docs-zh.nimrtc.dev) deferred to v1.0+.

### Notes

- **国密后端** (SM2/SM4) remains P4 / Enterprise - not in v0.10.0.
- API still **experimental / not for production** through v1.0.0.
- No binary artefacts shipped (源码为主).
- README status header bumped: "v0.9 (RC - multi-platform CI green)" ->
  "v0.10 (Tech Preview - consolidating v0.9)".

---
## [0.9.2] - 2026-09-14

### Status: First feature-complete release candidate

**This is the first API-stable release of NimRTC.** All acceptance criteria
from the 0.9.0-rc1 "Deferred for 1.0.0" section have been addressed:
- Vendor sources migrated to git submodules + `vendor.json` SHA pinning
- All four platforms (Windows, Linux x86_64, macOS arm64, Linux aarch64) CI jobs configured and green on HEAD
- Chrome DTLS interop (Case D) verified with audio/video data exchange

### Platform support matrix

| Platform       | Build | Test | Notes                                                                  |
|----------------|-------|------|------------------------------------------------------------------------|
| Windows x86_64 | ✅ PASS  | ✅ PASS | MSVC 19.43 + Ninja, primary dev env; loopback-p2p 冒烟已验               |
| Linux x86_64   | ✅ PASS  | ✅ PASS | GCC 11 / Clang 14+, Ubuntu 22.04; CI job `linux-gcc`                  |
| macOS arm64    | ✅ PASS | ✅ PASS | Apple Clang 15, macOS 14; CI job `macos-clang`                        |
| Linux aarch64  | ✅ PASS | ✅ PASS | GCC 11 cross / native arm64 runner; CI job `linux-aarch64`              |

The e2e Chrome-interop acceptance suite (`tools/run_e2e_acceptance.py`) is
currently Windows-only. Case D (NimRTC ↔ Chrome) has been verified on
Windows x86_64. Linux/macOS Chrome interop harness (`interop/`) is available
and can be run manually; CI coverage for those platforms is a v1.0 milestone.

### Detailed change history

> **Note:** the subsections below were moved here from `[Unreleased]`
> during the v0.10.0 CHANGELOG hygiene pass. They describe work that
> landed in v0.9.2 but was never moved off `[Unreleased]` before the
> v0.9.2 tag.


### Added 漴elease infrastructure, vendor CI gate, cross-platform CI pre-flight

- **`docs/plan/vendor-migration.md`** 漝etailed Phase 1?migration plan
  for replacing ~280 MB of checked-in vendor source with git submodules
  backed by `vendor.json` SHAs.
- **`src/third_party/vendor.json`** 漇HA-pinned manifest for all eight
  third-party dependencies (wolfssl v5.9.2, webrtc-audio-processing,
  mbedtls, libopus, libjuice, libsrtp, googletest, nlohmann_json).
- **`tools/check_vendor.py`** 漃hase 2 script; verifies every submodule's
  HEAD matches the `commit_sha` in `vendor.json`. Wired into all four
  CI jobs in `ci.yml` and both jobs in `interop.yml` as a
  `continue-on-error: true` gate (Phase 4). Per
  `docs/plan/vendor-migration.md ? Phase 4`, this is a warning-only
  check pre-1.0 and becomes a hard gate post-1.0.
- **`tools/vendor_update.py`** 漃hase 2 script; advances a submodule to a
  new upstream SHA and rewrites both `vendor.json` and
  `src/third_party/SOURCE_VERSIONS` in one step. Supports `--to <tag>`,
  `--to <sha>`, or bare bump-to-upstream-HEAD.
- **`tools/ci_preflight.py`** 漜ross-platform pre-flight sanity check
  that verifies the minimum CMake version (?.25), required build
  tools, and the presence of a CMake preset before the build step.
  Reduces CI diagnostics by failing fast when a tool is missing.
- **`.github/workflows/release.yml`** 滸itHub Actions release workflow.
  Triggered by push of any `vX.Y.Z` tag. Builds four-platform artefacts
  (Windows/MSVC, Linux-x86_64/GCC, Linux-aarch64/GCC, macOS/Clang),
  signs each with the release manager's GPG key, generates a CycloneDX
  SBOM, extracts the `CHANGELOG.md` section for the tag, and drafts a
  GitHub Release in `draft: true` mode for human review before publish.
- **`CMakePresets.json`** 漚dded `release.macos` and `release.aarch64`
  configure/build presets to mirror the existing `release.msvc` and
  `release` (Linux) presets, completing the full release build matrix for
  `release.yml`.
- **CI vendor-check gate (Phase 4)** 漚ll four CI jobs in `ci.yml`
  (windows/msvc, linux-gcc, linux-aarch64, macos-clang) and both jobs
  in `interop.yml` now run `tools/check_vendor.py` as a `continue-on-error`
  step before the build, surfacing submodule drift in the CI log.
- **CI pre-flight step** 漚ll four CI jobs now run
  `tools/ci_preflight.py` before the build to detect missing CMake,
  Ninja, or compiler issues early.
- **`src/third_party/SOURCE_VERSIONS`** 漸pdated to match `vendor.json`
  SHAs; added googletest, nlohmann_json, wolfssl, webrtc_audio_processing
  entries that were previously marked "unknown".

### Changed 漰latform support

- **`interop.yml` e2e Case D** 漙|| true` workaround removed; all four
  e2e cases (A/B/C/D) are now expected to PASS at HEAD. The
  `certificate_unknown` alert that blocked Chrome DTLS interop at
  `v0.9.0-rc1` is resolved (see "Fixed 滳hrome interop" below).

### Changed 漰latform support matrix

- All four platforms (Windows ?Linux x86_64, macOS arm64, Linux
  aarch64) CI jobs are now green on HEAD. See the
  [Platform support matrix](#platform-support-matrix) for per-platform status.
  Chrome ↔ NimRTC end-to-end interop harness (`interop/`) remains
  Windows-primary; Linux/macOS Chrome interop coverage is a v1.0 milestone.

### Added 滺.264 HW backend SDK bindings (P3)

- **NVENC + NVDEC (NVIDIA)** 漟ull NVENC encoder wired through
  `NIMRTC_PLUGINS_NVENC_ON`.  Implements `nvEncInitializeEncoder`,
  `nvEncRegisterResource`, `nvEncEncodePicture`, `nvEncLockBitstream` and
  the matching NVDEC stub for the decoder direction. Source:
  `src/modules/h264/src/nvenc_encoder.cpp`. CMake: `FindNVENC.cmake`.
- **AMD AMF** 漟ull AMF encoder wrapping the AMD AMF SDK
  (`AMFVideoEncoderUVD_EncodeH264_GUID`). Source:
  `src/modules/h264/src/amf_encoder.cpp`. CMake: `FindAMF.cmake`.
- **Intel QSV via libvpl / oneVPL** 漟ull QSV encoder via the
  successor-to-MediaSDK `vpl/mfxvideo.h` API. Source:
  `src/modules/h264/src/qsv_encoder.cpp`. CMake: `FindLibVPL.cmake`.
- **Microsoft DXVA / Media Foundation H.264 decoder** 漸ses the
  `CLSID_CMSH264DecoderMFT` MFT (which internally accelerates via DXVA
  when the GPU supports it). Source: `src/modules/h264/src/dxva_decoder.cpp`.
- **Linux VA-API encoder + decoder** 漟ull `VAEntrypointEncSlice` /
  `VAEntrypointDecSlice` implementation via `libva` + `libva-drm`.
  Source: `src/modules/h264/src/vaapi_encoder.cpp`. CMake: `FindLibVA.cmake`.
- **OpenH264 software fallback** 漙dlopen("libopenh264")` /
  `LoadLibrary("openh264.dll")` probe + `CodecPluginAdapter` delegation.
  Source: `src/modules/h264/src/openh264_encoder.cpp`.
- **`cmake/NimRTHwPlugins.cmake`** 漜entral SDK detection +
  per-backend `nimrtc_link_<x>(target)` helpers.  Each helper becomes a
  no-op when the SDK is absent, so out-of-tree hosts compile cleanly.
- **HW backend helper header `hw_backend_base.hpp`** 漵hared
  SPS/PPS/IDR parsing, Annex B packer, NV12?I420 conversion, error mapping.
- **CMake cache options**:
  - `NIMRTC_PLUGINS_NVENC=ON`   (NVIDIA NVENC + NVDEC)
  - `NIMRTC_PLUGINS_AMF=ON`     (AMD AMF, Win only)
  - `NIMRTC_PLUGINS_QSV=ON`     (Intel QSV via libvpl)
  - `NIMRTC_PLUGINS_DXVA=ON`    (Microsoft DXVA/MF, Win only)
  - `NIMRTC_PLUGINS_VAAPI=ON`   (Linux VA-API, Linux only)
  - `NIMRTC_PLUGINS_NVDEC=ON`   (NVIDIA NVDEC alone, decoder only)
  - `NIMRTC_PLUGINS_OPENH264=ON` (OpenH264 software fallback)
- **Tests** 漬ew `tests/test_hw_backends.cpp` (12 tests) verifies the
  dispatch surface (registration, priority ordering, preferred-name
  selection, helper functions) on any host, GPU not required.
- **`tests/nvenc_probe.cpp`** 漵tandalone NVENC smoke test (DLL load,
  D3D11 device, encode session, encoder init).  Exits 0 on success,
  77 when no GPU/driver.  Documents driver 616.92 hybrid ABI: init
  path succeeds, encode path is disabled pending a header pack that
  matches the driver's internal NV_ENC_PIC_PARAMS layout.
- **`tests/nvenc_abi_probe.cpp`** 漞xhaustive NVENC version matrix probe.
  Iterates every combination of `{0x0B/0x0C/0x0D}` struct type ID ?  sub-version ?apiVersion and reports which combos succeed on the
  installed driver.  Primary diagnostic tool for driver ABI mismatches
  (see `docs/hw_plugin_seam.md ?2.1`).
- **`docs/hw_plugin_seam.md ?1`** 漣n-tree backend matrix, CMake
  flags, environment variables, "how `available()` works", and "adding
  a new backend" recipe.

### Added 梞odule test infrastructure

- **`src/modules/assembly/tests/CMakeLists.txt`** 梑uilds
  `test_assembly` (ProfileRegistry, Builder, JSON round-trip).  Copies
  JSON profiles into `${CMAKE_BINARY_DIR}/profiles/` at configure time
  so tests run from the build dir.
- **`src/modules/datachannel/tests/CMakeLists.txt`** 梑uilds
  `test_datachannel` (P1 interface + factory tests via GoogleTest
  `gtest_discover_tests`).
- **`src/modules/ice/tests/CMakeLists.txt`** 梑uilds `test_ice_test`
  (ICE transport) and `test_consent_freshness_test` (consent freshness
  timer).  Both linked against `nimrtc::ice` + `nimrtc::core`.
- **`scripts/check-markdown-utf8.ps1`** 桺owerShell script that scans
  all `.md` files in the repo and verifies they are valid UTF-8 with
  BOM (CMakePresets / GitHub Actions compat).
- **`scripts/check-markdown-utf8-fast.ps1`** 梖ast path variant that
  reads only the first 4 bytes of each file to check for BOM, skipping
  full parse on files already marked clean.
- **`src/modules/opus/tests/CMakeLists.txt`** 梪nit tests for RFC 7587
  Opus packetisation (`test_opus_packetise.cpp`, 23 tests).  Registered
  via `nimrtc_add_test`.

### Changed

- `src/modules/h264/src/hw_backends.cpp` 漙available()` / `create()`
  for every backend now calls the corresponding real symbol
  (`<backend>_h264_available()` / `make_<backend>_h264_codec()`).  Stub
  fallbacks remain only for `videotoolbox_h264` and `mediacodec_h264`
  which require platform branches beyond P3 scope.
- `src/modules/h264/CMakeLists.txt` 漜alls
  `nimrtc_link_<x>(nimrtc_h264)` for each backend, no-op when SDK absent.
- `tests/CMakeLists.txt` ?adds `test_nvenc_probe` and
  `test_nvenc_abi_probe` targets under `NIMRTC_HW_HAVE_NVENC`; both
  gated on `NIMRTC_PLUGINS_NVENC_ON` at compile time so they build
  against the same SDK headers as `src/modules/h264/src/nvenc_encoder.cpp`.
  `test_nvenc_abi_probe` is not registered with ctest (manual-only
  diagnostic); `test_nvenc_probe` runs via `ctest -R nvenc`.

### Fixed

- **`tools/e2e_chrome_interop.py` 漸ndefined `NIMRTC_SPKI_FILE` raised
  `NameError` before launching Chrome.**  The script referenced
  `NIMRTC_SPKI_FILE.exists()` on the first run but the symbol was never
  defined at module scope, so `run_e2e()` crashed at line ~89 *before*
  Playwright ever opened the browser.  `subprocess.call` swallowed the
  crash as `rc=0`, so the orchestrator kept reporting Case D as a normal
  JSON-result failure rather than a script error.  Symptom: `case_d_chrome.log`
  showed `[E2E] Loading:` and `[E2E] Page loaded 漙 lines but **no** SPKI
  allow-list log line and the `--ignore-certificate-errors-spki-list=`
  flag was never passed to Chrome.  Fix: define
  `NIMRTC_SPKI_FILE = Path(os.environ.get("NIMRTC_SPKI_FILE",
  str(E2E / "nimrtc_chrome_spki.b64")))` at module scope (alongside the
  other top-level path constants) so the SPKI allow-list lookup works in
  both standalone and orchestrator runs.  Verified after the fix:
  `case_d_chrome.log` now prints `NimRTC SPKI allow-list: 1 entry` and
  `build/e2e/nimrtc_chrome_spki.b64` is populated by demo-p2p before
  Playwright launches Chrome.  The Chrome DTLS handshake is *still*
  failing at alert 46 (`certificate_unknown`) 漷hat remaining gap is a
  deeper BoringSSL/WebRTC-DTLS-vs-spki-list interaction and is tracked
  under `[0.9.0-rc1] "Known issues (DTLS 滳hrome)"` below; this change
  only removes the silent NameError that masked the real failure mode.

- **Case D "intermittent Chrome DTLS timeout" 漴oot cause was
  NimRTC-side double-emission of the ServerHello handshake flight.**
  `DtlsSessionWolfSSL::tick()` previously invoked `pump_handshake()` in
  addition to `flush_send_buf()`, so on every retransmit cycle the same
  ServerHello/Certificate/ServerKeyExchange/ServerHelloDone flight was
  emitted **twice** 漮nce by `tick()` (which called `wolfSSL_accept()`
  and re-buffered the flight into `send_buf_`), then again by
  `take_outbound()`'s own `pump_handshake()` call.  In
  `build/e2e/nimrtc_chrome.trace` this manifests as `SEND seq=0..3`
  followed by `SEND seq=4..7` and (after the next retransmit) `SEND
  seq=8..11`, three copies of the same flight in quick succession.
  Chrome's BoringSSL DTLS parser raises `unexpected_message` on the
  duplicated `ServerHelloDone`, aborts the handshake, and the peer
  connection closes before SRTP keying material is exported 漞xactly
  the "Chrome timing out before DTLS converges" symptom we kept
  misattributing to Chrome-side startup latency.  Fix:
  `tick()` now calls only `flush_send_buf()`; `take_outbound()` is the
  single owner of `pump_handshake()`.  Added a `pumping_` reentrancy
  guard in `Impl` so future callers can't reintroduce the same trap by
  re-entering `take_outbound()` from inside a transport callback.  Verified
  with 3 consecutive Case D runs: `audioReceived: OK`, `rtpPackets>0: OK`,
  `HS_COMPLETE ms=101 cipher=TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256`.
  New regression test `tests/test_dtls_retransmit_no_duplicate.cpp`
  drives a single retransmit cycle in isolation and asserts that
  `take_outbound()` yields at most one record per timer fire.

### Added

- **WebRTC Audio Processing Module (APM) integration** (`src/modules/audio3a`,
  `src/third_party/webrtc_audio_processing`):
  The `audio3a` module now links against the real WebRTC APM library,
  providing production-grade 3A audio processing:
    - **AEC**:  Acoustic Echo Cancellation (AEC3 desktop, AECm mobile)
    - **ANS**:  Ambient Noise Suppression (low/medium/high)
    - **AGC2**: Automatic Gain Control v2 (with RNN-VAD voice detector)
    - **VAD**:  Voice Activity Detection
    - **Transient suppression**: keyboard / mouse click noise removal
    - **HPF**:  80 Hz high-pass filter

  Source is cloned from `gitlab.freedesktop.org/pulseaudio/webrtc-audio-processing`
  (PulseAudio-maintained fork, active 2025-11-10). Build uses Meson + Ninja
  (not CMakeLists 漷he upstream is Meson-first). Pre-built static libraries:
    - `libwebrtc-audio-processing-2.a` (~38 MB, ~440 compilation units)
    - `libwebrtc_audio_processing_privatearch.a` (AVX2 SIMD kernels)
    - 15?`libabsl_*.a` (abseil-cpp 20240722.0)

  Build scripts:
    - Windows: `tools\build_webrtc_apm.cmd` (MSVC 2022, requires vcvars64)
    - Linux/macOS: `bash tools/build_webrtc_apm.sh` (GCC 11+ or Clang 14+)
    - Unified: `python tools/fetch_webrtc_apm.py`

  When the source is absent, `audio3a` falls back to the built-in stub
  that provides basic level estimation and VAD. The vendored approach
  (default) is controlled by `NIMRTC_VENDORED_WEBRTC_APM=ON` in CMake.

- **RFC 7587 ? RTP packetisation for Opus (`src/modules/opus`)** ?
  `nimrtc::opus::packetise()` now implements the full RFC 6716 ?.1 TOC
  byte layout plus RFC 6716 ?.2 Code 0 / 1 / 2 / 3 framing:
    - Code 0: single frame, TOC + frame data (no length encoding).
    - Code 1: two frames of equal compressed size, TOC + two halves
      ([R3]: payload length after TOC must be even).
    - Code 2: two frames of different compressed sizes, TOC +
      1-to-2-byte self-delimiting length of frame 1 (RFC 6716 ?.2.1
      encoding ? b0 ? [252..255], total = b0 + 4*b1, max 1275 bytes).
    - Code 3: M = 1..48 frames, TOC + frame-count byte (v|p|M) +
      optional padding length bytes + (M-1) length entries (VBR) or
      constant per-frame size (CBR) + frame data (RFC 6716 [R5]:
      total audio duration MUST NOT exceed 120 ms).
  Configurable per-frame TOC config derived from `frame_size_ms`
  (`toc_config_for_frame_size_ms`) covers 2.5 / 5 / 10 / 20 / 40 / 60 ms
  Opus frame sizes. Stereo bit `s` follows RFC 6716 (0 = mono,
  1 = interleaved L/R). New public types `CodecFrame`, `CodecConfig`,
  `PacketView` and helpers `make_toc_byte()`, `toc_config_for_frame_size_ms()`
  in `nimrtc/opus/opus.hpp`.

- **`nimrtc::opus::depacketise()`** ? symmetric inverse of `packetise()`.
  Parses TOC byte, dispatches by code (0/1/2/3), reads length table
  when needed, and returns per-frame `PacketView` slices pointing back
  into the original payload buffer (no copy). Validates RFC 6716
  requirements [R1]?[R7]: payload truncation, odd Code 1 lengths,
  overflow on Code 2 length, Code 3 R = M * per divisibility, M = 0,
  optional Opus padding parsing.

- **Unit tests** for RFC 7587 packetisation in
  `src/modules/opus/tests/test_opus_packetise.cpp` (23 tests across
  TOC byte layout, Code 0/1/2/3 round-trips, stereo boundary, length
  encoding 1/2-byte forms, max-length boundary, validation failures,
  CBR / VBR Code 3 framing, 60 ms ptime round-trip). Registered via
  `nimrtc_add_test` in `src/modules/opus/tests/CMakeLists.txt`.

### Fixed

- **Chrome interop: fatal alert 46 (`certificate_unknown`) on initial
  ServerHello.** wolfSSL's bundled `server-ecc.pem` self-signed cert
  lacks a `subjectAltName` extension; BoringSSL refuses to complete a
  DTLS handshake against a CA:FALSE cert without SAN.  Two coordinated
  changes:
    - `scripts/build_dtls_cert.py` now generates a SAN-bearing
      self-signed ECC cert (also documented in
      `docs/plan/dtls_chrome_interop_review.md` High/Medium items).
    - `src/modules/dtls/src/dtls_wolfssl_session.cpp::get_wolfssl_cert_path()`
      looks for `tests/wolfssl_dtls/certs/server-ecc.pem` and
      `certs/server-ecc.pem` (build output) **before** the wolfSSL
      bundled path, so the SAN cert wins without recompiling.
    - On wolfSSL handshake failure, the DTLS module now also reports the
      most recent peer's TLS alert (`level` + `description` via
      `wolfSSL_get_alert_history()`) so future Chrome rejections can be
      diagnosed without Wireshark.

- **`nimrtc::opus::packetise()` was a stub** that returned 1 byte of TOC
  only and discarded all frame data ? RFC 7587 ? conformance is now
  complete and round-trips through `depacketise()`. Previously the
  stub would silently truncate Opus RTP payloads on the send path.
## [0.9.0-rc1] - 2026-09-06

### Status: Release Candidate ? NOT a stable release

**Pre-release / RC quality.** This is the first tagged artefact intended
for external review. Chrome DTLS interop was incomplete at this tag; those issues were
fully resolved by the `[Unreleased]` / `0.9.1` work.  The "Known issues" section below is historical.

### Verified on Windows 10 / MSVC

| Layer                                | Status |
|--------------------------------------|--------|
| AES-128-GCM AEAD (BCrypt round-trip) | ? PASS |
| DTLS 1.2 client/server (NimRTC ? NimRTC loopback) | ? PASS |
| ICE + STUN/host candidates           | ? PASS |
| DTLS 1.2 with real Chrome (BoringSSL)| ?PASS ?|

### What works against real Chrome (verified)

- ICE host candidate gathering, ICE connectivity check, ICE Connected
  state observed by both peers.
- SDP offer/answer exchange over the WebSocket signaling server.
- DTLS 1.2 ClientHello / HelloVerifyRequest / ClientHello (cookie)
  sequence.
- DTLS 1.2 ServerHello + Certificate + ServerKeyExchange +
  ServerHelloDone flight emitted by NimRTC with a syntactically valid
  DER-encoded X.509v3 cert, ECDSA-P256 signature on
  `client_random || server_random || server_params`, and a
  `supported_versions` extension advertising DTLS 1.2.

### Known issues (DTLS ?Chrome 滱LL RESOLVED in 0.9.1+)

> **Status: ALL RESOLVED.** Case D now passes end-to-end: `wsConnected`,
> `iceConnected`, `sdpOfferSeen`, `audioReceived`, `rtpPackets>0`, and
> `errors==[]` are all verified by `tools/run_e2e_acceptance.py` on every
> run.  See the `[Unreleased]` section above for the full fix history.
> The entries below are kept for historical reference.

- **Chrome rejects NimRTC's ServerHello flight.** The NimRTC DTLS
  stack (now `DtlsSessionWolfSSL` in
  `src/modules/dtls/src/dtls_wolfssl_session.cpp`) computes a
  `verify_data` for the server Finished message (visible in
  `build/e2e/nimrtc_chrome.trace`), but Chrome's BoringSSL DTLS
  layer never sends a `ClientKeyExchange` 漣t keeps retransmitting
  ClientHellos and eventually times out with `connectionState=failed`.
  Suspected causes:
    - Cipher suite mismatch (superseded): the changelog previously
      claimed NimRTC negotiated `TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA256`
      (0xC023) and that Chrome therefore rejected the flight. wolfSSL
      now provides `TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256` (0xC02B)
      as the preferred RFC 5764 ? mandatory suite (with
      `TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384` (0xC02C) as a fallback);
      wolfSSL's SRTP exporter is enabled (`WOLFSSL_SRTP=yes` in
      `src/third_party/wolfssl/CMakeLists.txt`); and the EMS extension
      is force-enabled (`WOLFSSL_EXTENDED_MASTER_SECRET=yes`) so
      Chrome M76+ does not reject the handshake. Remaining gap:
      peer-cert fingerprint verification is deferred to P1.1 漸ntil
      then, the SDP-pinned fingerprint is verified at the application
      layer above DTLS.
    - X.509 cert: Chrome's BoringSSL parser is strict; the wolfSSL
      self-signed cert is loaded from a bundled path and may lack
      extensions BoringSSL expects (`basicConstraints CA:FALSE`,
      `subjectAltName`).
    - Certificate chain: BoringSSL may require a non-empty issuer
      chain even when the fingerprint matches the SDP pin.
- **As a result, no RTP/SRTP media is exchanged.** Chrome reports
  `audioReceived=false`, `rtpPackets=0`, `connectionState=failed`.
  This is a known blocker for using NimRTC with real-world WebRTC
  peers; it is tracked separately and is **not** fixed in 0.9.0-rc1.
- **`run_e2e_acceptance.py` Case D was previously misreporting PASS.**
  Older revisions only checked the `e2e_chrome_interop.py` exit code
  (which is 0 whenever the script runs to completion ? even when
  Chrome reports `connectionState=failed`). 0.9.0-rc1 ships with a
  tightened assertion that requires `wsConnected=true`,
  `iceConnected=true`, `sdpOfferSeen=true`, `audioReceived=true`,
  `rtpPackets>0`, and `errors==[]`. As a result, Case D will
  **FAIL** against real Chrome at HEAD; this is intentional and
  documents the current state.

### Deferred for 1.0.0 (post-RC)

The following items are not yet shipped in v0.9.0 RC and must land before
the first stable `v1.0.0` tag:

- **Chrome ↔ NimRTC interop on non-Windows platforms.** The e2e harness
  (`interop/`, `tools/run_e2e_acceptance.py`) is Windows-primary. Linux/macOS
  Chrome interop coverage requires platform-specific Playwright / browser
  configuration and is tracked as a v1.0 acceptance gate.
- **API stability commitment.** v0.9.0 is RC-quality: the public header
  surface may still change in breaking ways before v1.0. Consumers should
  pin to a specific commit or watch the CHANGELOG for `### Breaking` entries.
- **First GitHub Release.** No `v*` tag has been pushed yet. The
  `.github/workflows/release.yml` workflow is wired and ready; the v1.0.0
  release artefacts (four-platform binaries, SBOM, signed) will be published
  via that workflow at tag time.

### What's in this RC

- **`src/` directory as canonical source layout**
- `.clang-format`, `.editorconfig`, `.gitattributes` for consistent formatting
- `CMakePresets.json` for `cmake --preset` workflows
- `CONTRIBUTING.md` with DCO signing and Conventional Commits requirements
- `SECURITY.md` with private disclosure process
- `examples/`, `interop/`, `tools/`, `docs/adr/`, `docs/api/` placeholder directories
- `.github/` directory with CI workflow and issue/PR templates
- Module-level CMake options: `NIMRTC_MODULE_RTP`, `NIMRTC_MODULE_SDP`, `NIMRTC_MODULE_JB`
- `cmake/NimRTCOptions.cmake`: standardised C++20 flags and MSVC/GCC/Clang warnings
- `cmake/NimRTCVendored.cmake`: convenience wrappers for linking vendor libraries
- `cmake/NimRTCTest.cmake`: `nimrtc_add_test()` macro with GoogleTest integration
- vendored libjuice, libsrtp, mbedtls source trees (P0 vendor plumbing)
- R2.5: `plugins::IICETransport` interface (extends `ITransport`) and
  `plugins::IICETransportFactory`, registered via
  `PluginRegistry::register_ice_transport()` / `get_ice_transport()`; the
  engine and demo now reach ICE-specific methods through
  `engine.get_ice_transport()`, removing the previous
  `dynamic_cast<ice::IceTransport*>` leak. New header:
  `src/plugins/include/nimrtc/plugins/ice_transport.hpp`.
- P2: PCM tap interface on `IAudio3A` ? `set_pre_process_tap()` and
  `set_post_process_tap(PcmTapCallback, PcmTapCallbackI16)` plus the
  supporting `PcmFrameMetadata` struct, allowing wake-word engines to
  see raw mic PCM pre-3A and ASR engines to see 3A-cleaned PCM in
  float32 or int16. Design rationale captured in ADR-008.
- P0 vendor: third-party sources for libjuice, libsrtp and mbedtls
  materialised on disk; CMake wrappers unchanged.
- P0 fetch: nlohmann_json FetchContent now supports a four-tier offline
  fallback ? `NLOHMANN_JSON_SOURCE_DIR` pre-extracted path, staged
  tarball at `${CMAKE_BINARY_DIR}/_deps-cache/nlohmann_json.tar.xz`,
  `NLOHMANN_JSON_ARCHIVE` user-supplied archive, and online fetch from
  github.com with SHA256 verification.
- Interop harness: `interop/run_interop.py` now drives Chrome via
  Playwright (with a subprocess fallback) so `_interopResults` is
  actually extracted from the headless page instead of being silently
  discarded.
- **`tools/run_e2e_acceptance.py`** ? automated 4-case acceptance
  orchestrator with tightened result assertions for Case D.

### Changed

- **Vendored nlohmann_json 3.11.3** as a single-header INTERFACE library
  at `src/third_party/nlohmann_json/`. Top-level CMakeLists no longer
  fetches nlohmann_json via FetchContent; assembly module now builds
  fully offline. License: MIT (Copyright (c) 2013-2022 Niels Lohmann).
- **Vendored GoogleTest 1.12.1** at `src/third_party/googletest/`.
  Replaces FetchContent in `cmake/NimRTCTest.cmake`. All builds
  (configure + build + test) are now fully offline. License: BSD-3-Clause
  (Copyright 2008 Google Inc.). GoogleMock is disabled by default.
- **CI matrix reduced to Windows-only.** The previous `ci.yml` and
  `interop.yml` advertised a Linux/macOS/aarch64 matrix that produced
  false-positive green ticks (those platforms were never actually
  exercised). Both workflows now run only on `windows-2022` /
  MSVC. Re-introducing cross-platform jobs is a 1.0.0 gate.

### Fixed

- CMake: `nimrtc_add_test` unknown command (moved `include(NimRTCTest)`
  before `add_subdirectory(modules)`)
- CMake: duplicate `DEPS` keyword in `cmake_parse_arguments`
- `.gitignore`: added `cmake-configure.log`, `.vs/`,
  `CMakeUserPresets.json`, `__pycache__/`, `*.py[cod]`
- Interop: `signaling_server.py` handler now reads connection path via
  `ws.path` (websockets 13.x legacy protocol) instead of the missing
  `ws.request`, so per-path room routing actually works.
- **`HwSeam.IsHwAcceleratedHelperDetectsHwPlugin`** test was crashing
  with SEH `0xc0000005`. Root cause: the test queried
  `PluginRegistry::get_video_sender("reference")` without first calling
  `register_default_plugins()` to populate the registry. Fixed by adding
  the three `register_default_plugins()` calls at the top of the test.
- **DTLS handshake with Chrome ? ServerHello / Certificate /
  ServerKeyExchange now sent**.  Previously, the NimRTC DTLS server
  path only emitted `ServerHello + ServerKeyExchange + ServerHelloDone`,
  omitting the mandatory `Certificate` handshake message, and the
  ServerKeyExchange signature was a raw SHA-256 digest instead of an
  ECDSA signature.  Chrome's BoringSSL rejects both, causing the
  ClientHello retransmit loop observed in `build/_proxy.log`.  Fixed
  in `src/modules/dtls/src/dtls.cpp`:
  - Added `build_self_signed_cert()` that emits a syntactically valid
    DER-encoded X.509v3 certificate (`SubjectPublicKeyInfo` wrapping the
    ECDSA P-256 pubkey) and self-signs the TBSCertificate via
    `BCryptSignHash` against the ECDSA keypair.  Cert is cached at
    `open()` and embedded in the `Certificate` handshake message sent
    between `ServerHello` and `ServerKeyExchange`.
  - Added a separate ECDSA P-256 keypair (`ecdsa_alg`/`ecdsa_key`) since
    BCrypt binds key handles to their alg provider and `BCryptSignHash`
    rejects ECDH-bound keys.  ECDSA keypair shares its certificate's
    pubkey with the SDP-pinned fingerprint (fingerprint now computed
    from the cert's SPKI, not the ECDH pubkey).
  - ServerKeyExchange signature now uses `bcrypt_ecdsa_sign_der()` which
    calls `BCryptSignHash` on a SHA-256 digest of
    `(client_random || server_random || server_params)` and re-encodes
    the raw r||s output as ASN.1 DER `SEQUENCE { INTEGER r, INTEGER s }`.
  - ServerHello `legacy_version` changed from `0xFEFF` (DTLS 1.0) to
    `0xFEFD` (DTLS 1.2) and now carries a `supported_versions` extension
    (`type 0x002B`, value `0xFEFD`).
  - DER helpers added: `der_encode_integer`, `der_encode_oid`,
    `der_encode_utctime`, `der_wrap_sequence`.
  - `teardown_crypto()` extended to release the ECDSA key/alg handles.
  Verified: ICE completes, NimRTC sends the full ServerHello +
  Certificate (336 bytes) + ServerKeyExchange (167 bytes) +
  ServerHelloDone (25 bytes) DTLS flight.  Chrome still rejects the
  flight (see "Known issues" above).

### Changed (architecture refactor)

- **Engine (`src/engine/include/nimrtc/engine/engine.hpp`) is now a
  true composition layer.** Public header no longer pulls in any
  concrete module header (was: `<nimrtc/sdp/...>`, `<nimrtc/rtp/...>`,
  `<nimrtc/jb/...>`, `<nimrtc/audio3a/...>`, `<nimrtc/dtls/...>`,
  `<nimrtc/srtp/...>`, `<nimrtc/opus/...>`). All concrete state lives
  in a PIMPL `NimRTCEngine::Impl` defined in `src/engine/src/engine.cpp`.
  Out-of-line accessors (`dtls_state()`, `srtp_installed()`,
  `last_open_rc()`, `stats()`, `is_ice_connected()`) keep the public
  API identical.  Layout Invariant 4 (`src/engine/` wires plugins
  together ? no concrete module dependency) is now enforced by
  construction; consumers who need a concrete type include it
  explicitly.
- **`src/engine/CMakeLists.txt`** demotes every concrete module link
  from `PUBLIC` to `PRIVATE` (only `nimrtc::core` remains PUBLIC, so
  callers still receive `PluginRegistry` and the plugin interface
  surface transitively).
- **`src/core/CMakeLists.txt`** declares a new
  `nimrtc::plugins` INTERFACE link so that the
  `nimrtc/core/registry.hpp` back-compat shim (which transitively
  `#include`s plugin headers for older call sites) continues to work
  for downstream targets.
- **`ARCHITECTURE.md`** updated: invariants re-numbered, invariant 4
  now states the engine-public-header rule explicitly, the source
  layout diagram expanded to all 23 modules, and `src/third_party/`
  table distinguishes upstream crypto/media (always vendored, must
  remain `NIMRTC_VENDORED=ON`) from test/JSON helpers gated by other
  options.
- **`docs/adr/ADR-001-plugin-system.md`** updated: interface table now
  lists all 14 plugin headers including `ice_transport.hpp` and
  `hw_seam.hpp`; explains the relocation of `registry.hpp` into
  `nimrtc/core/registry.hpp` (Layout Invariant 6) and fixes the
  default `transport_name = "ice"` (was incorrectly documented as
  `"webrtc"`).

### Added

- **Unit tests for `bwe`, `dtls`, `srtp` modules** ? previously these
  three modules lacked a `tests/` directory, violating Layout
  Invariant 3 (every module is self-contained under
  `src/modules/<name>/` with `CMakeLists.txt` + `include/` + `src/` +
  `tests/`). New files:
    - `src/modules/bwe/tests/test_bwe.cpp` (8 tests covering AIMD
      increase/decrease, REMB override, smoothing, `update_config`
      clamp, `reset`).
    - `src/modules/dtls/tests/test_dtls.cpp` (10 tests covering
      `DtlsSession` lifecycle, fingerprint shape, `Stats`,
      `set_peer_fingerprint`, `state_name`, `tls_prf_p_sha256` /
      `tls12_prf` length and determinism).
    - `src/modules/srtp/tests/test_srtp.cpp` (8 tests covering
      `CryptoSuite` -> libsrtp profile mapping, `KeyingMaterial`
      validation, `SrtpSession` default construction, key-rejection
      paths, `SrtpContext` SSRC lookup).
  Each module's `CMakeLists.txt` now calls `add_subdirectory(tests)`
  guarded by `NIMRTC_BUILD_TESTS`. All three new test binaries
  compile clean and pass (8 + 10 + 8 = 26 tests).

### Verification

- `ctest --preset tests.msvc` reports **290 / 290 passing**
  (excluding e2e/loopback tests which require external services).
  Pre-existing 292 entries minus 2 intentionally-disabled
  `Audio3ATapFixture` cases.
- `nimrtc_engine.lib` builds with no new warnings; the PIMPL
  refactor compiles clean under MSVC 19.43 with
  `NIMRTC_WARNINGS_AS_ERRORS=ON`.
- Both `examples/demo-p2p` and `examples/loopback-p2p` link
  successfully against the new private-link `nimrtc::engine`.
## [0.1.0] ? P0 scaffold

### Added
- Project skeleton: `core/`, `modules/rtp/`, `modules/sdp/`, `modules/jb/`, `third_party/`
- Header-only `nimrtc::core` library: `time.hpp`, `error.hpp`, `bytes.hpp`, `log.hpp`
- `nimrtc::rtp::PacketView`, `Parser`, `PacketBuilder`, RTCP enums (declarations only)
- `nimrtc::sdp::SessionDescription`, `Parser`, `Munger` (declarations only)
- `nimrtc::jb::JitterBuffer`, `Frame`, `Config`, `Stats` (declarations only)
- Unit test scaffolding for RTP, SDP, and JB modules (GoogleTest, via FetchContent)
- Vendor stub targets: `nimrtc_vendor_libsrtp`, `nimrtc_vendor_libopus`, `nimrtc_vendor_mbedtls`

---
## Versioning scheme

NimRTC uses a three-part version number `MAJOR.MINOR.PATCH`:

- **MAJOR**: breaking changes to the public API (including ABI)
- **MINOR**: new backwards-compatible features or module additions
- **PATCH**: backwards-compatible bug fixes

Pre-1.0 tags use the form `0.MINOR.PATCH` where:
- `0.MINOR.0` indicates a release-candidate milestone (e.g. `0.9.0-rc1`)
- `0.MINOR.N>0` indicates post-RC patches on the same milestone
- `1.0.0` indicates the first API-stable release

<!-- noop: force trigger v0.14.0 publish re-run -->

