# whip-whep -- WHIP / WHEP signalling example

**This is a signalling example, not an SFU.**  It forwards, mixes and
routes no media at all.  NimRTC does not ship an SFU: the question was
decided NO (`docs/plan/v1.0-plan.md` §7), and this example stays strictly
on the signalling side of that line.

## What WHIP and WHEP are

[WHIP](https://www.rfc-editor.org/rfc/rfc9725) (WebRTC-HTTP ingestion
protocol, RFC 9725) and WHEP (the egress twin) are the standard way to get
a WebRTC stream into or out of a media server with plain HTTP:

| Step | Request | Response |
|---|---|---|
| Publish / play | `POST <endpoint>` with `Content-Type: application/sdp`, body = SDP offer | `201` + SDP answer in the body, `Location: <resource>` |
| Trickle ICE | `PATCH <resource>` with a fragment (`application/trickle-ice-sdpfrag`) | `204` |
| Teardown | `DELETE <resource>` | `200` / `204` |

The server is the SFU / media server.  This example is the *client* half
of that exchange, and the mock endpoint below is the *server* half -- both
are stubs that move SDP, never RTP.

## What is here

| File | What it is |
|---|---|
| `whip-whep.cpp` | The client: reads an SDP offer, POSTs it, prints the answer, optionally DELETEte the session. |
| `signalling-endpoint.cjs` | A mock endpoint: answers a POST with an SDP answer and a `Location`, handles PATCH and DELETE. |

## Running it

Build first (`whip-whep` is an `examples/` target):

```bash
cmake --build build --config Debug --target whip-whep
```

Start the mock endpoint (it prints its URL):

```bash
node examples/whip-whep/signalling-endpoint.cjs --port 8080 --path /whip
# -> http://127.0.0.1:8080/whip
```

Produce an offer and exchange it.  Any SDP offer works -- `demo-p2p` in
offer mode prints one:

```bash
./build/examples/Debug/demo-p2p > build/offer.sdp

./build/examples/Debug/whip-whep \
    --mode whip \
    --url http://127.0.0.1:8080/whip \
    --sdp-in build/offer.sdp \
    --sdp-out build/answer.sdp \
    --delete
```

`--mode whep` is the same exchange with the egress semantics; the endpoint
does not care which one it is.  `--bearer <token>` adds an
`Authorization: Bearer` header, which real deployments use for auth.

## The HTTP transport, and its one limit

The client speaks **plain HTTP over TCP** -- a minimal socket, no HTTP or
TLS library.  A real media server is usually behind TLS, so point `--url`
at an `http://` endpoint: a local media server, or a TLS-terminating
forward in front of the remote one.  An `https://` URL is refused with an
explicit message rather than silently downgraded to cleartext.

That is deliberate: the point of the example is the signalling *shape*
(what goes in the POST, what comes back, how the resource URL is used),
not an HTTP stack.

## Where the SDP comes from

The example does not create a peer connection -- it moves an SDP offer that
something else produced.  Two honest sources:

- `demo-p2p` in offer mode (prints an offer to stdout),
- a saved SDP from a real Chrome / Firefox / mobile session.

The client checks that what it is about to POST is structurally an SDP
session description (`v=0` first, then `o=`, `s=`, `t=`); it refuses to send
anything else.  It is not a full SDP parser -- the engine's `sdp` module is.

## Not in scope

- Any media handling: no RTP, no codec, no forwarding.
- An SFU / media server implementation -- the endpoint here is a signalling
  stub, and the real one is somebody else's product.
- TLS and HTTP/2/3.
