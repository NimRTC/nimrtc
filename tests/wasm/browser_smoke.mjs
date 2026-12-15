// tests/wasm/browser_smoke.mjs -- run the wasm smoke in headless Chrome.
//
// Emscripten's pthreads build needs SharedArrayBuffer, and browsers only
// hand that out in a cross-origin-isolated context -- so the page must be
// served with COOP/COEP headers.  This script therefore:
//
//   1. serves the build directory over a tiny HTTP server that sets them,
//   2. launches Chrome headless against the page,
//   3. waits for the page to POST its output back (the shell posts the
//      captured stdout plus an "EXIT_CODE=<n>" line when the wasm exits),
//   4. exits with that code (and prints the output for the log).
//
// Waiting for the POST -- rather than dumping the DOM -- is what makes the
// run deterministic: the wasm starts from an async script, so a DOM dump
// can happen before the smoke has run a single line.
//
// Usage: node browser_smoke.mjs [page.html]   (from the directory holding
// the build outputs; the page and the JS/wasm/data files are siblings).
//
// Chrome is found via CHROME_EXECUTABLE, or the usual install locations.

import { createServer } from 'node:http';
import { access, readFile } from 'node:fs/promises';
import { spawn } from 'node:child_process';
import { extname, join } from 'node:path';
import process from 'node:process';

// The page to drive (first argument, default shell.html -- the smoke shell).
const page = process.argv[2] ?? 'shell.html';

const MIME = {
  '.html': 'text/html',
  '.js': 'text/javascript',
  '.mjs': 'text/javascript',
  '.wasm': 'application/wasm',
  '.data': 'application/octet-stream',
};

// Resolves with the page output once the shell posts it back.
let resolveResult;
const result = new Promise((resolve) => (resolveResult = resolve));

const server = createServer(async (req, res) => {
  const path = req.url === '/' ? `/${page}` : req.url.split('?')[0];

  if (req.method === 'POST' && path === '/result') {
    let body = '';
    req.on('data', (chunk) => (body += chunk));
    req.on('end', () => {
      res.writeHead(204).end();
      resolveResult(body);
    });
    return;
  }

  try {
    const body = await readFile(join(process.cwd(), decodeURIComponent(path)));
    res.writeHead(200, {
      'Content-Type': MIME[extname(path)] ?? 'application/octet-stream',
      // The headers that make the page cross-origin isolated, which is
      // what SharedArrayBuffer (Emscripten pthreads) requires.
      'Cross-Origin-Opener-Policy': 'same-origin',
      'Cross-Origin-Embedder-Policy': 'require-corp',
    });
    res.end(body);
  } catch {
    // A missing favicon is not interesting; anything else is a clue.
    if (path !== '/favicon.ico') console.error(`browser_smoke: 404 ${path}`);
    res.writeHead(404).end('not found');
  }
});

await new Promise((resolve) => server.listen(0, '127.0.0.1', resolve));
const url = `http://127.0.0.1:${server.address().port}/${page}`;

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
        : [
            '/usr/bin/google-chrome',
            '/usr/bin/google-chrome-stable',
            '/usr/bin/chromium',
            '/usr/bin/chromium-browser',
          ];
  for (const candidate of candidates) {
    try {
      await access(candidate); // exists + executable
      return candidate;
    } catch {
      /* try the next one */
    }
  }
  return null;
}

const chrome = await findChrome();
if (!chrome) {
  console.error('browser_smoke: no Chrome found (set CHROME_EXECUTABLE)');
  server.close();
  process.exit(2);
}

const child = spawn(
  chrome,
  ['--headless=new', '--disable-gpu', '--no-sandbox', url],
  { stdio: 'ignore' },
);

const timeout = new Promise((resolve) => setTimeout(() => resolve(null), 240_000));
const output = await Promise.race([result, timeout]);
child.kill();
server.close();

if (output === null) {
  console.error('browser_smoke: the page never posted a result (timed out)');
  process.exit(1);
}

console.log(output.trim());
const match = /EXIT_CODE=(-?\d+)/.exec(output);
if (!match) {
  console.error('browser_smoke: the page output carries no exit code');
  process.exit(1);
}
process.exit(Number(match[1]));
