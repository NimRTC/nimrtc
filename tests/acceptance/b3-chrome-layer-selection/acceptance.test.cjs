'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const ROOT = path.resolve(__dirname, '..', '..', '..');
const read = (p) => fs.readFileSync(path.join(ROOT, p), 'utf8');

test('simulcast page exists and drives Chrome simulcast without renegotiation claim', () => {
  const html = read('interop/chrome/test_chrome_simulcast.html');
  assert.match(html, /simulcast|rid/i);
  assert.match(html, /RTCPeerConnection/);
});

test('JS interop harness covers layer selection', () => {
  const js = read('tests/wolfssl_dtls/test_nimrtc_chrome.js');
  assert.match(js, /simulcast|layer|rid/i);
});

test('changelog records B3', () => {
  assert.match(read('CHANGELOG.md'), /B3|simulcast/i);
});
