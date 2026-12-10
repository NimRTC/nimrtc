'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const ROOT = path.resolve(__dirname, '..', '..', '..');
const read = (p) => fs.readFileSync(path.join(ROOT, p), 'utf8');
const readJson = (p) => JSON.parse(read(p));

test('committed artifacts cover both offer directions with passing checks', () => {
  for (const dir of ['20261210-110736-nimrtc-offers', '20261210-110855-chrome-offers']) {
    const base = `interop/chrome/artifacts/${dir}`;
    const summary = readJson(`${base}/summary.json`);
    assert.equal(summary.direction, dir.endsWith('nimrtc-offers') ? 'nimrtc-offers' : 'chrome-offers');
    assert.deepEqual(summary.media, ['audio', 'video']);
    assert.equal(summary.checks.ice_connected.ok, true);
    assert.equal(summary.checks.dtls_established.ok, true);
    assert.equal(summary.checks.chrome_inbound_audio_packets.ok, true);
    assert.equal(summary.checks.chrome_outbound_audio_packets.ok, true);
    assert.match(read(`${base}/offer.sdp`), /a=dtls|fingerprint/i);
    assert.match(read(`${base}/answer.sdp`), /a=ice-ufrag|a=dtls|fingerprint/i);
  }
});

test('harness docs and driver cover both directions', () => {
  const readme = read('interop/chrome/README.md');
  assert.match(readme, /nimrtc-offers/);
  assert.match(readme, /chrome-offers/);
  const js = read('tests/wolfssl_dtls/test_nimrtc_chrome.js');
  assert.match(js, /direction|nimrtc-offers|chrome-offers/);
});

test('interop page and proxy exist', () => {
  assert.match(read('interop/chrome/test_chrome_opus.html'), /RTCPeerConnection/);
  assert.ok(read('interop/signaling/signaling_proxy.py').length > 1000);
});

test('changelog records B1', () => {
  assert.match(read('CHANGELOG.md'), /B1/);
});
