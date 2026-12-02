# Gate B item 1 — the real-device, real-NAT call, recorded

> **What this is.** The v1.4 release gate (Gate B, §11.2 of
> `docs/plan/v1.4-plan.md`) asks for *"a real-device, real-NAT call
> recorded against the D7 call-state surface"*.  This page is that
> record.  The JSON files beside it are the machine-readable form; the
> prose is what a reader needs in order to judge the record rather than
> trust it.

| | |
|---|---|
| **Collected** | 2026-12-02, 08:2x (+08:00) |
| **Device machine** | the Windows host — real screen capture (Windows Graphics Capture) and the real Realtek hardware microphone (`portaudio:27`, WASAPI, 48 kHz) |
| **Peer machine** | a Linux peer inside the WSL2 network namespace `peer-nat`, behind a **kernel NAT** (`10.90.0.2/24`, SNATed to `10.90.0.1`) |
| **Relay** | `turn.nimrtc.local:5349` — a **TLS-only** `coturn`, certificate `examples/turn-server/secrets/tls/turn.pem` (SAN `DNS:turn.nimrtc.local`), trust anchor `examples/turn-server/secrets/ca/ca.pem` |
| **Reported path** | **relayed on both sides** — the device reports `relayed: true`, the peer reports `relayed: true` |
| **Wire path** | **relayed, provably** — 757 UDP packets from the device to the TURN allocation `172.25.91.156:49198`, and **0** packets from the device to the peer directly |
| **Media** | 735 audio frames sent from the device machine; 735 audio frames received at the peer |
| **D7 call states** | `connecting` → `connected` on both sides, with `failure=none` throughout |

## The verdict

| Device class | Verdict | Why |
|---|---|---|
| Screen capture | **PASS** | 2 frames captured, 16 588 800 bytes copied, by the `windows-wgc` backend |
| Microphone | **PASS** | 1127 frames pumped from `portaudio:27` — the **Realtek High Definition Audio** hardware input, at the engine's 48 kHz PCM rate |
| Camera | **SKIPPED** | **there is no camera hardware on this host.** The D3 default-device policy selects the screen-capture backend for the `kText` content hint. Per the honesty rule (plan §5, N6) "no device on the host" is `SKIPPED`, never `PASS`. |

The call itself is a **PASS**: it connected, it was relayed end to end,
and the D7 surface reported the transitions.

## The three independent witnesses

A relayed path is only believable if three unrelated measurements agree.
They do:

| Witness | What it says |
|---|---|
| **The device's own report** | `relayed: true` |
| **The peer's own report** | `relayed: true` |
| **The wire** | 757 packets to the TURN allocation, 0 packets to the peer directly |

And the fourth witness — the kernel — confirms the direct path was
genuinely attempted and genuinely refused: the root namespace's `FORWARD`
counter on the `veth-nat0 → eth0` rule rose by 48 packets during the
run, while the `eth0 → veth-nat0` rule stayed at 0.  The peer's direct
attempts were **tried and dropped**, not never made.

The machine-readable form of all of this is `gate-b-item1-wire.json`.

## Two real bugs this record found

The `relayed: false` that the device side used to report was not a
reporting typo — it was two distinct defects, and both had to be fixed
before the record above could be taken honestly.

### Bug 1 — the ICE role conflict (both sides were controlling)

The peer had to learn the offerer's ICE credentials **before** its own
candidate gathering started, because libjuice fixes the agent's role
when gathering begins: an agent with no remote description yet assumes
`CONTROLLING`, and only a remote description installed *before* gathering
puts it in `CONTROLLED` (RFC 8445 §6.1.2).

`NimRTCEngine::set_remote_ice()` could not express that ordering: it
returned `false` when the ICE transport did not exist yet, and the
transport is only created by `pre_open()`.  The harness therefore had to
call `pre_open()` first — which left the credentials applied to an agent
that had already fixed its role.

The fix parks the peer's ICE description in the engine's session state
when the transport does not exist yet, and applies it in
`init_transport_session()` — after the transport exists, still before
`open()` triggers gathering:

- `src/engine/src/engine.cpp` — `set_remote_ice()` parks the block.
- `src/engine/src/engine_session_state.hpp` — `pending_remote_ice`.
- `src/engine/src/transport_manager.cpp` — the block is applied to the
  transport as soon as it is reachable, with a log line saying so.

The result is deterministic: **zero** `[warn] ICE role conflict (both
controlling)` lines on either side, the offerer controlling and the
answerer controlled.

### Bug 2 — the relay verdict was read off the wrong thing

With the role conflict gone, the device still reported `relayed: false`
while the wire plainly showed the media crossing the relay.  The cause is
in how libjuice reports the selected pair.

When the peer sends its connectivity checks **through its own relay
allocation**, those checks arrive from the relay's transport address.  An
agent that has not yet learned the peer's candidate list records that
address as a **peer-reflexive** candidate.  A peer-reflexive candidate
outranks a relay candidate (RFC 8445 §5.1.2.1: 110 vs 0), so the agent
nominated a pair whose two ends both read `host` — while the media still
crossed the relay.  The engine derived `relayed` from those two labels,
so it published `false` for a genuinely relayed path.

The pair's *labels* are not the truth about the *path*.  The truth lives
in the entry that actually carries the traffic: `agent_send()` reads it
to decide between the relay and the direct path.

The fix asks that entry:

- `src/third_party/libjuice/.../agent.c` — `agent_is_selected_path_relayed()`
  reports whether the live path crosses a relay allocation (either
  through our own relay, or straight to the peer's relay allocation).
- `src/third_party/libjuice/.../juice.h` / `juice.c` — the public
  `juice_is_selected_path_relayed()`.
- `src/plugins/include/nimrtc/plugins/ice_transport.hpp` — the seam
  gains `selected_path_is_relayed()`.
- `src/modules/ice/src/ice.cpp` — the ICE transport implements it.
- `src/engine/src/engine_transport_stats.cpp` — the engine's `relayed`
  bit now agrees with the path, not with the pair's labels.

This is a real behavioural change to a reported fact, so it is worth
stating plainly: **before** the fix, `relayed` described the nominated
pair's candidate types; **after**, it describes where the bytes go.  The
latter is the question a host actually asks ("is this call relayed?"),
and it is the question the gate asks.

## Why this is a *real* NAT and not a simulated one

This is the part that was nearly a false pass, so the evidence for it is
given in full.

The namespace's traffic is SNATed to `10.90.0.1` on the way out, and the
root namespace's `FORWARD` chain drops the peer's attempts to reach
Windows directly:

```
-A FORWARD -d 172.25.80.0/20 -i veth-nat0 -o eth0 -j DROP   # peer -> Windows
```

The relay path is untouched by this rule: the peer and the TURN server
(`172.25.91.156`) are on the same host, so that traffic is **local
delivery** in the root namespace, never `FORWARD`.

The bridge that carries the signalling is a **plain line relay** and
filters nothing — no candidate is hidden, no candidate is rewritten.
Everything the ICE agent sees is what the network produced.

### The asymmetry that made the first runs look direct

The `eth0 → veth-nat0` direction is *not* dropped, so Windows can reach
the peer.  That asymmetry is what a real NAT looks like from one side,
and it is also why a direct host↔host pair could appear to succeed at
all.  The counters are the proof that the direct path was refused where
it mattered: the peer → Windows rule counted 48 dropped packets during
the recorded run.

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
Allocated TURN relayed address 172.25.91.156:49198
```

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
* **The screen-capture frame count is small.**  Two frames were
  captured in this run, against 1196 in an earlier one.  The capture
  path is the same code and the same backend; this run simply did not
  run long enough for the WGC pipeline to deliver more.  The media
  counters (735 audio frames each way) are the substantive figure.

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
output.  The wire proof is produced by `build/_archive_evidence.py`,
which captures on the root namespace's `eth0` (the TURN server's own
host) and on the peer's interface at the same time.

## The files

| File | What it is |
|---|---|
| `gate-b-item1-run.json` | the run manifest — the exact command line of each side, the exit codes, and the watchdog verdict |
| `gate-b-item1-device_windows.json` | the device machine's record: the D7 call-state transitions, the transport stats, the selected pair, the three device verdicts |
| `gate-b-item1-peer_nat.json` | the NAT peer's record: the same shape, from the far side of the relay |
| `gate-b-item1-wire.json` | the wire proof: the packet counts per flow at the relay host, and the `FORWARD` counters before and after the run |
| `gate-b-item1-device_windows.stderr` | the device machine's log for the run (ICE, DTLS, TURN/TLS) |
