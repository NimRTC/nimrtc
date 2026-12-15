// tests/wasm/wt_client_smoke.mjs -- run the browser WebTransport client
// against the native demo-wtserver in headless Chrome (Case E, wasm side).
//
// The wasm client is the NimRTC browser backend (nimrtc::web_transport_browser)
// running inside Chrome; the server is demo-wtserver (msquic, native).  This
// script:
//
//   1. starts demo-wtserver on a free UDP port,
//   2. serves the build directory with COOP/COEP headers (Emscripten
//      pthreads need SharedArrayBuffer, i.e. a cross-origin-isolated page),
//   3. launches Chrome headless against the client page, pointed at the
//      server URL,
//   4. waits for the page to POST its output back (the shell posts the
//      captured stdout plus "EXIT_CODE=<n>" when the wasm exits),
//   5. exits with that code.
//
// The server certificate is self-signed; Chrome is told to trust exactly it
// via --ignore-certificate-errors-spki-list, reading build/wtserver_spki.b64
// (written by scripts/generate_wtserver_cert.*).  No machine trust state is
// touched.
//
// Usage: node wt_client_smoke.mjs <client.html> <demo-wtserver[.exe]>
//        [--port 9443]

import { createServer } from 'node:http';
import { access, readFile } from 'node:fs/promises';
import { spawn } from 'node:child_process';
import { extname, join, resolve } from 'node:path';
import net from 'node:net';
import process from 'node:process';

const clientPage = process.argv[2];
const serverBin = process.argv[3];
// ctest passes $<TARGET_FILE:nimrtc_wt_client>, an absolute path; the page is
// served from the directory it lives in, so both an absolute and a relative
// spelling work.
const webRoot = resolve(clientPage, '..');
const pageName = clientPage.split(/[\\/]/).pop();
let port = 9443;
const portIdx = process.argv.indexOf('--port');
if (portIdx !== -1 && process.argv[portIdx + 1]) port = Number(process.argv[portIdx + 1]);

if (!clientPage || !serverBin) {
  console.error('usage: node wt_client_smoke.mjs <client.html> <demo-wtserver> [--port N]');
  process.exit(2);
}

const MIME = {
  '.html': 'text/html',
  '.js': 'text/javascript',
  '.mjs': 'text/javascript',
  '.wasm': 'application/wasm',
  '.data': 'application/octet-stream',
};

function portFree(p) {
  return new Promise((ok) => {
    const s = net.createServer();
    s.once('error', () => ok(false));
    s.once('listening', () => s.close(() => ok(true)));
    s.listen(p, '127.0.0.1');
  });
}

async function pickPort() {
  for (let p = port; p < port + 20; ++p) {
    if (await portFree(p)) return p;
  }
  return port;
}

// ---- 1. Start the native WebTransport echo server --------------------------
const chosenPort = await pickPort();
const serverLog = [];
const wtserver = spawn(serverBin, ['--port', String(chosenPort), '--duration', '120'], {
  stdio: ['ignore', 'pipe', 'pipe'],
});
wtserver.stdout.on('data', (d) => serverLog.push(d.toString()));
wtserver.stderr.on('data', (d) => serverLog.push(d.toString()));

// Wait for the "server started" line before launching Chrome.
const started = await new Promise((ok) => {
  const deadline = setTimeout(() => ok(false), 15_000);
  const check = setInterval(() => {
    if (serverLog.join('').includes('server started on UDP')) {
      clearInterval(check);
      clearTimeout(deadline);
      ok(true);
    }
  }, 100);
});
if (!started) {
  console.error('wt_client_smoke: demo-wtserver did not start\n' + serverLog.join(''));
  wtserver.kill();
  process.exit(2);
}

// ---- 2. Serve the wasm client page -----------------------------------------
let resolveResult;
const result = new Promise((r) => (resolveResult = r));

const http = createServer(async (req, res) => {
  const path = req.url === '/' ? `/${pageName}` : req.url.split('?')[0];
  if (req.method === 'POST' && path === '/result') {
    let body = '';
    req.on('data', (c) => (body += c));
    req.on('end', () => { res.writeHead(204).end(); resolveResult(body); });
    return;
  }
  try {
    const body = await readFile(join(webRoot, decodeURIComponent(path)));
    res.writeHead(200, {
      'Content-Type': MIME[extname(path)] ?? 'application/octet-stream',
      'Cross-Origin-Opener-Policy': 'same-origin',
      'Cross-Origin-Embedder-Policy': 'require-corp',
    });
    res.end(body);
  } catch {
    res.writeHead(404).end('not found');
  }
});
await new Promise((r) => http.listen(0, '127.0.0.1', r));
const pageUrl =
  `http://127.0.0.1:${http.address().port}/${pageName}` +
    `?url=${encodeURIComponent(`https://localhost:${chosenPort}/webtransport`)}`;

// ---- 3. Launch Chrome -------------------------------------------------------
async function findChrome() {
  if (process.env.CHROME_EXECUTABLE) return process.env.CHROME_EXECUTABLE;
  const candidates =
    process.platform === 'win32'
      ? [
          'C:/Program Files/Google/Chrome/Application/chrome.exe',
          'C:/Program Files (x86)/Google/Chrome/Application/chrome.exe',
          `${process.env.LOCALAPPDATA}/Google/Chrome/Application/chrome.exe`,
        ]
      : process.platform === 'darwin'
        ? ['/Applications/Google Chrome.app/Contents/MacOS/Google Chrome']
        : ['/usr/bin/google-chrome', '/usr/bin/google-chrome-stable',
           '/usr/bin/chromium', '/usr/bin/chromium-browser'];
  for (const c of candidates) {
    try { await access(c); return c; } catch { /* next */ }
  }
  return null;
}

const chrome = await findChrome();
if (!chrome) {
  console.error('wt_client_smoke: no Chrome found (set CHROME_EXECUTABLE)');
  wtserver.kill();
  http.close();
  process.exit(2);
}

// The SPKI allowlist: wtserver_spki.b64 sits in the build root.  Try the
// wasm build root (from the client page path) and the native build root
// (from the server binary path) -- the server and its cert usually live in
// the native tree while the client lives in the wasm tree.
let spki = '';
for (const root of [
  // The wasm build root (the page lives in <build>/tests/wasm), then the
  // native build root (the server binary lives in <build>/examples/<config>).
  resolve(webRoot, '..', '..'),
  resolve(serverBin, '..', '..', '..'),
]) {
  try {
    spki = (await readFile(join(root, 'wtserver_spki.b64'), 'utf8')).trim();
    if (spki) break;
  } catch { /* try the next root */ }
}
if (!spki) {
  console.error('wt_client_smoke: wtserver_spki.b64 not found -- run '
    + 'scripts/generate_wtserver_cert.ps1; Chrome will reject the certificate');
}

const args = [
  '--headless=new', '--disable-gpu', '--no-sandbox',
  '--webtransport-developer-mode',
  '--ignore-certificate-errors',
];
if (spki) args.push(`--ignore-certificate-errors-spki-list=${spki}`);
args.push(pageUrl);

const chromeProc = spawn(chrome, args, { stdio: ['ignore', 'ignore', 'pipe'] });
const chromeLog = [];
chromeProc.stderr.on('data', (d) => chromeLog.push(d.toString()));

const timeout = new Promise((r) => setTimeout(() => r(null), 150_000));
const output = await Promise.race([result, timeout]);
chromeProc.kill();
wtserver.kill();
http.close();

if (output === null) {
  console.error('wt_client_smoke: the page never posted a result (timed out)');
  console.error('--- demo-wtserver log ---\n' + serverLog.join(''));
  process.exit(1);
}

console.log(output.trim());
console.log('--- demo-wtserver log ---\n' + serverLog.join('').trim());
const chromeErrors = chromeLog.join('').split('\n')
  .filter((l) => /WT-DIAG|WebTransport|QUIC|handshake|certificate|CONSOLE|ERROR/i.test(l))
  .slice(-30);
if (chromeErrors.length) console.log('--- chrome log (filtered) ---\n' + chromeErrors.join('\n'));
const match = /EXIT_CODE=(-?\d+)/.exec(output);
if (!match) {
  console.error('wt_client_smoke: the page output carries no exit code');
  process.exit(1);
}
process.exit(Number(match[1]));
