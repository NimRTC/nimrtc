# Wasm runtime — feasibility note (C5)

> **Status:** feasibility record for the `1.4.x` Track C item C5
> (`docs/plan/v1.4x-base-capabilities-plan.md` §1).  It decides the wasm32
> backends, records what was checked, and states what is blocking.  It is
> **not** a promise that the wasm build lands in this line.

## Goal (this cut)

The first demo target is **two engines in one page** (owner decision
C5-1's default): an `Emscripten`/`wasm32` module that runs the `transport`
profile twice, looped through the page's own memory, so the demo needs
**no server** and no browser DTLS contract.  Chrome ↔ wasm is a later
question, not this one.

## The two seam decisions

| Concern | Candidate | Why | Verdict |
|---|---|---|---|
| Crypto (DTLS + SRTP) | wolfSSL DTLS + libsrtp | They are the shipped backends; the seam already swaps them (the GM backend plugs in the same way) | **Keep wolfSSL** if it cross-compiles; fall back to a DTLS-less `transport`-lite demo only if it does not |
| ICE | libjuice | The shipped ICE backend; ICE-lite/host candidates need no OS sockets beyond UDP | **Keep libjuice**; the demo binds loopback inside the page |

## What was checked in this tree

Checked on the Windows host, 2026-12-12:

- **No emscripten toolchain is installed** (`emcc` is not on `PATH`), so a
  real spike could not run here.  This is the blocking fact for this cut.
- The engine's platform surface is the usual one: threads
  (`std::thread`), monotonic clocks, UDP sockets, and the vendored crypto
  stack.  Emscripten supports all four (pthreads need
  `-pthread -sPROXY_TO_PTHREAD`; UDP is emulated over WebSockets, so a
  loopback pair is the natural first shape).
- The `transport` profile is the right first target: it links L0 + L1 and
  skips L2 codecs, which is exactly the layer set a browser demo needs
  before it needs media.

## What a spike must answer next

1. Does wolfSSL's DTLS handshake complete under Emscripten with the
   vendored configuration (`-pthread`, `ALLOW_MEMORY_GROWTH`)?
2. Does libjuice's host-candidate path work when both peers are in the
   same wasm instance (loopback emulation)?
3. What is the module's size, and does it fit a page's budget?

## Decision

- **Backends:** wolfSSL DTLS + libsrtp, libjuice ICE (the shipped pair).
- **First demo:** two engines in one page.
- **Blocking fact:** no emscripten toolchain on the host, so the spike
  could not run; this cut records the plan and the questions instead of
  guessing answers.

The hidden `wasm` CMake preset and the toolchain file
(`cmake/toolchains/wasm32-emscripten.cmake`) are deliberately **not**
added yet: a preset that cannot configure anywhere in the repo is a
decoration.  When a host has emcc, the spike adds them together with its
results.
