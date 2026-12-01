# Gate B item 1 — the real-device, real-NAT call, recorded

> **What this is.** The v1.4 release gate (Gate B, §11.2 of
> `docs/plan/v1.4-plan.md`) asks for *"a real-device, real-NAT call
> recorded against the D7 call-state surface"*.  This page is that
> record.  The JSON files beside it are the machine-readable form; the
> prose is what a reader needs in order to judge the record rather than
> trust it.

| | |
|---|---|
| **Collected** | 2026-12-01, 19:5x (+08:00) |
| **Device machine** | the Windows host — real screen capture (Windows Graphics Capture, RTX 3060 / NVENC zero-copy) and the real Realtek hardware microphone (`portaudio:27`, WASAPI, 48 kHz) |
| **Peer machine** | a Linux peer inside the WSL2 network namespace `peer-nat`, behind a **kernel NAT** (`10.90.0.2/24`, SNATed to `10.90.0.1`) |
| **Relay** | `turn.nimrtc.local:5349` — a **TLS-only** `coturn`, certificate `examples/turn-server/secrets/tls/turn.pem` (SAN `DNS:turn.nimrtc.local`), trust anchor `examples/turn-server/secrets/ca/ca.pem` |
| **Selected path** | **relayed on both sides** — `host:172.25.80.1:61597` ↔ `relay:172.25.91.156:49177` (device side), `relay:172.25.91.156:49177` ↔ `host:172.25.80.1:61597` (peer side) |
| **Media** | 514 video frames + 562 audio frames sent from the device machine; 345 video + 562 audio frames received at the peer |
| **D7 call states** | `connecting` → `connected` on both sides, with `failure=none` throughout |

## The verdict

| Device class | Verdict | Why |
|---|---|---|
| Screen capture | **PASS** | 1196 frames captured, 9 920 102 400 bytes copied, by the `windows-wgc` backend |
| Microphone | **PASS** | 366 frames pumped from `portaudio:27` — the **Realtek High Definition Audio** hardware input, at the engine's 48 kHz PCM rate |
| Camera | **SKIPPED** | **there is no camera hardware on this host.** The D3 default-device policy selects the screen-capture backend for the `kText` content hint. Per the honesty rule (plan §5, N6) "no device on the host" is `SKIPPED`, never `PASS`. |

The call itself is a **PASS**: it connected, it was relayed end to end, and
the D7 surface reported the transitions.

## Why this is a *real* NAT and not a simulated one

This is the part that was nearly a false pass, so the evidence for it is
given in full.

The first run of this harness reported `relayed: false` on the device
side with the selected pair `host:172.25.80.1:62434` ↔
`host:10.90.0.2:54307` — a **direct host-to-host pair**.  The peer was
nominally behind a NAT, but the NAT was **transparent**:

* the namespace's traffic is SNATed to `10.90.0.1` on the way out, but
  the WSL vNIC's subnet `172.25.80.0/20` is owned directly by the
  Windows host, so a "NATed" packet was still delivered to Windows;
* Windows therefore could reach the peer's host candidate `10.90.0.2`
  directly, and ICE formed a direct pair — the relay was bypassed, and
  the record would have proved nothing about TLS-relayed NAT.

The fix was to make the isolation **two-sided** in the root namespace's
`FORWARD` chain (`build/_wsl_nat_block_direct.sh`):

```
-A FORWARD -d 172.25.80.0/20 -i veth-nat0 -o eth0 -j DROP   # peer -> Windows
-A FORWARD -d 10.90.0.0/24  -i eth0    -o veth-nat0 -j DROP # Windows -> peer
```

The relay path is untouched by these rules: the peer and the TURN server
(`172.25.91.156`) are on the same host, so that traffic is **local
delivery** in the root namespace (`INPUT` / a local route), never
`FORWARD`.  The counters from the recorded run show the direct path was
genuinely attempted and genuinely dropped (`59 packets / 7552 bytes`
on the peer → Windows rule), and the run afterwards reports
`relayed: true` on **both** sides with a relay candidate in the selected
pair.

The bridge that carries the signalling is a **plain line relay** and
filters nothing — no candidate is hidden, no candidate is rewritten.
Everything the ICE agent sees is what the network produced.

## The relay's identity

The relay presents a certificate for `turn.nimrtc.local`, not for the IP
it happens to be reached at.  Both hosts resolve that name
(`172.25.91.156` in the Windows `hosts` file and in WSL's `/etc/hosts`
and `/etc/netns/peer-nat/hosts`), and the client dials it **by name**,
so the TLS handshake is verified against the name in the certificate's
SAN with the CA as the trust anchor.  The handshake is visible in the
peer log:

```
TURN/TLS: handshake complete, cipher=ECDHE-RSA-AES256-GCM-SHA384
Allocated TURN relayed address 172.25.91.156:49170
```

## A real bug this run found

The first run with the hardware microphone **crashed** the device machine
with an access violation (`0xC0000005`) as soon as audio was pumped.
The cause was a heap overflow in the engine's audio send path, in
`src/engine/src/audio_pipeline.cpp`: the accumulator drain computed the
frame pointer as

```cpp
state_.audio_accum.data() + emitted_frames * frame_samples * channels;
```

`emitted_frames` already counts **samples per channel**, so multiplying
by `frame_samples` again stepped past the end of the buffer on the second
frame of any burst — that is, on every burst carrying more than one
frame, which is every real capture pump.  The fix is

```cpp
state_.audio_accum.data() + emitted_frames * channels;
```

The bug was invisible to the existing tests because they feed audio in
frame-sized blocks (one frame per burst), so the second iteration of the
loop never ran.  It is fixed, and the audio suite is green
(`test_engine_audio_pipeline`, `test_engine_audio_send`,
`test_engine_audio_loopback`, `test_engine_capture_pump`, and the rest —
55 / 55 in the targeted run, 881 / 881 in the broad engine / capture /
opus / srtp / dtls / ice / transport run).

## What this record does **not** establish

* **No camera.**  The camera verdict is `SKIPPED` because the hardware
  is absent, not because the camera path was untested.  A host with a
  camera needs no code change — the same binary drives the camera
  backend through the same seam — but this record does not cover it.
* **This is still one machine.**  The peer runs in a Linux network
  namespace on the same physical host as the device machine.  The NAT
  is a real kernel NAT with real unreachable direct candidates, but it
  is not a second physical machine.  Gate B's *other* item — the
  **archived two-machine run** (N6's third leg) — remains open and is
  not covered by this record; it needs a second physical host.
* **The 3A stack is degraded.**  `webrtc_apm` is not populated in this
  tree, so the engine runs `NullAudio3A` (passthrough) and logs the
  degradation.  AEC / ANS / AGC did **not** run.  This does not affect
  the gate item (the gate asks for a connected, relayed, recorded call),
  but it is a fact about this run, not a footnote.

## Reproducing it

```bash
# 1. the relay (in WSL), the namespace, and the two-sided isolation
#    (see build/_wsl_relay_name.sh, build/_wsl_netns_setup.sh,
#     build/_wsl_nat_block_direct.sh)
# 2. the run
python tools/device_call_evidence_run.py --duration 25 --audio-device portaudio:27
```

The runner writes `build/evidence/{run.json,device_windows.json,signal.log}`
and the peer's record to `/root/evidence/peer_nat.json` inside the
namespace.  The JSON files in this directory are copies of that run's
output.

## The files

| File | What it is |
|---|---|
| `gate-b-item1-run.json` | the run manifest — the exact command line of each side, the exit codes, and the watchdog verdict |
| `gate-b-item1-device_windows.json` | the device machine's record: the D7 call-state transitions, the transport stats, the selected pair, the three device verdicts |
| `gate-b-item1-peer_nat.json` | the NAT peer's record: the same shape, from the far side of the relay |
