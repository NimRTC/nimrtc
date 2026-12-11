# interop/signaling/

Minimal WebSocket signaling shim for SDP/ICE exchange between NimRTC and
Chrome.  The shim completes the offer/answer exchange **locally** — the B4
chrome-harness driver starts it itself, so no external service is required.

## What it does

```
NimRTC (demo-p2p)  <---WS--->  signaling shim  <---WS--->  Chrome (test page)
     |                              |
     |--- offer SDP ---------------->|
     |<-- answer SDP ----------------|
     |                              |
     |<--- ICE candidates ----------->|
```

The shim does **not** process media — it only relays JSON messages between
the two peers in a room.

Two pieces live here:

- **`signaling_server.py`** — the relay.  Each room holds two peers; a
  message from either peer is forwarded verbatim to the other.  The first
  client is the offerer, the second the answerer.  Messages for a peer that
  has not joined yet are buffered and replayed on arrival.
- **`signaling_proxy.py`** — the NimRTC bridge.  `demo-p2p` is a
  dependency-free C++ binary with a stdin/stdout JSON protocol; the proxy
  connects that to the relay's WebSocket.  It also performs the two Chrome
  interop workarounds the engine cannot do itself: appending an `a=ssrc:`
  line to forwarded answer SDPs (without it Chrome's `inbound-rtp` report
  stays missing) and capturing the DTLS fingerprint.

## Message format (WebSocket text frames)

Chrome ↔ NimRTC, forwarded as-is:

```json
{"type": "offer",    "sdp": "v=0\r\no=- ..."}
{"type": "answer",   "sdp": "v=0\r\no=- ..."}
{"type": "candidate", "candidate": "candidate:1 1 UDP ..."}
```

## Usage — standalone

```bash
pip install websockets  # or: pip install -r ../requirements.txt
python signaling_server.py [--host 0.0.0.0] [--port 8765] [--room interop]
```

## Usage — inside the B4 harness (recommended)

Do **not** start anything by hand.  The harness driver
(`tests/wolfssl_dtls/test_nimrtc_chrome.js`) spawns the relay, the proxy and
`demo-p2p` locally, drives headless Chrome against
`interop/chrome/test_chrome_bidirectional.html`, and writes an artifact
directory per run under `interop/chrome/artifacts/`:

```bash
node tests/wolfssl_dtls/test_nimrtc_chrome.js --mode nimrtc-offers
node tests/wolfssl_dtls/test_nimrtc_chrome.js --mode chrome-offers
```

Each run's directory contains the offer/answer SDP, both-sides `getStats`,
decoded-frame evidence, the run log and `meta.json` (Chrome version, time,
command).  Video is measured and recorded on every run (RTP packets, decoded
frames in `meta.json` → `media.*`); it gates PASS only with `--expect-video`,
since the demo's synthetic H.264 source is a stub that does not emit — the
default run passes on the full SDP exchange, ICE and bidirectional audio.
A run with broken signaling exits non-zero and still writes the
artifact directory — failure is visible, never a silent green.
