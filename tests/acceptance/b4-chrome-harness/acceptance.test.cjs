'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const ROOT = path.resolve(__dirname, '..', '..', '..');
const read = (p) => fs.readFileSync(path.join(ROOT, p), 'utf8');

test('bidirectional page exists', () => {
  const html = read('interop/chrome/test_chrome_bidirectional.html');
  assert.match(html, /RTCPeerConnection/);
  assert.match(html, /bidirectional|audio|video/i);
});

test('signaling docs describe harness', () => {
  const readme = read('interop/signaling/README.md');
  assert.ok(readme.length > 100);
});

test('artifacts are gitignored', () => {
  const gi = read('interop/chrome/.gitignore');
  assert.match(gi, /artifact/i);
});
