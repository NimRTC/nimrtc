#!/usr/bin/env node
// A mock WHIP / WHEP signalling endpoint.
//
// It is the smallest server that speaks the protocol's shape: a POST of an
// SDP offer with `Content-Type: application/sdp` is answered with 201, an
// SDP answer body and a `Location` header naming the session resource; a
// PATCH (trickle ICE) is answered with 204; a DELETE tears the session
// down.  It forwards no media -- it is a signalling stub, exactly like the
// client example is.
//
// Usage:
//   node signalling-endpoint.cjs [--port 8080] [--path /whip]
//
// It prints the endpoint URL on stdout so a shell script can pick it up.

'use strict';
const http = require('node:http');

const args = process.argv.slice(2);
function arg(name, fallback) {
  const i = args.indexOf(name);
  return i >= 0 && i + 1 < args.length ? args[i + 1] : fallback;
}

const port = Number(arg('--port', '8080'));
const endpointPath = arg('--path', '/whip');

// The answer the mock returns.  It is a structurally valid SDP session
// description -- the client example refuses anything else, which is the
// point: the mock has to be honest for the exchange to prove anything.
const ANSWER = [
  'v=0',
  'o=- 1234567890 2 IN IP4 127.0.0.1',
  's=-',
  't=0 0',
  'a=group:BUNDLE 0',
  'm=audio 9 UDP/TLS/RTP/SAVPF 111',
  'c=IN IP4 0.0.0.0',
  'a=mid:0',
  'a=recvonly',
  'a=rtpmap:111 opus/48000/2',
  '',
].join('\r\n');

let nextSession = 1;

const server = http.createServer((req, res) => {
  let body = '';
  req.on('data', (d) => { body += d.toString(); });
  req.on('end', () => {
    const isSdp = (req.headers['content-type'] ?? '').startsWith('application/sdp');

    if (req.method === 'POST' && req.url === endpointPath) {
      if (!isSdp) {
        res.writeHead(415, { 'Content-Type': 'text/plain' });
        res.end('expected application/sdp');
        return;
      }
      const session = `${endpointPath}/session/${nextSession++}`;
      console.error(`[endpoint] POST ${req.url} <- ${body.split('\r\n')[0]}` +
                    ` (${body.length}B)`);
      res.writeHead(201, {
        'Content-Type': 'application/sdp',
        Location: session,
      });
      res.end(ANSWER);
      return;
    }

    if (req.method === 'PATCH' && req.url.startsWith(`${endpointPath}/session/`)) {
      res.writeHead(204);
      res.end();
      return;
    }

    if (req.method === 'DELETE' && req.url.startsWith(`${endpointPath}/session/`)) {
      console.error(`[endpoint] DELETE ${req.url}`);
      res.writeHead(204);
      res.end();
      return;
    }

    res.writeHead(404, { 'Content-Type': 'text/plain' });
    res.end('no such endpoint');
  });
});

server.listen(port, '127.0.0.1', () => {
  console.log(`http://127.0.0.1:${server.address().port}${endpointPath}`);
});

process.on('SIGTERM', () => server.close(() => process.exit(0)));
