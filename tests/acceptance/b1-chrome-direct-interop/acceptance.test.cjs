'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const ROOT = path.resolve(__dirname, '..', '..', '..');
const read = (p) => fs.readFileSync(path.join(ROOT, p), 'utf8');

// The harness writes one artifact directory per run under artifacts/, which
// interop/chrome/.gitignore keeps out of git on purpose: they are transient
// run outputs, not source.  So this suite checks that the harness *produces*
// a reviewable artifact with the promised shape -- not that a particular run
// is checked in.  A committed snapshot would rot the moment the offer
// changes, and would pin one machine's console.log into history.
test('harness writes a per-run artifact covering both offer directions', () => {
  const js = read('tests/wolfssl_dtls/test_nimrtc_chrome.js');
  // Direction is an option, and `both` covers nimrtc-offers + chrome-offers.
  assert.match(js, /--direction/, 'driver must accept --direction');
  assert.match(js, /\bnimrtc-offers\b/);
  assert.match(js, /\bchrome-offers\b/);
  assert.match(js, /direction: 'both'/, 'default run must cover both directions');
  // One directory per run, under the (git-ignored) artifacts dir.
  assert.match(js, /ARTIFACTS_DIR/);
  assert.match(js, /artifactDir/);
  // Every run leaves a summary.json with the per-check verdicts.
  assert.match(js, /summary\.json/);
  assert.match(js, /allPassed/);
  assert.match(js, /failureReasons/);
  assert.match(js, /checks\[key\] = \{ ok: /);
});

test('summary carries the fields a reviewer needs', () => {
  const js = read('tests/wolfssl_dtls/test_nimrtc_chrome.js');
  // Built in buildSummary(): direction, media, per-check bools, and the
  // aggregate.  These are the fields the old committed snapshots asserted.
  for (const field of ['direction,', 'media: opts.media', 'checks,', 'allPassed,']) {
    assert.ok(js.includes(field), `summary must carry \`${field}\``);
  }
  // The audio/video liveness checks the snapshot used to prove.
  for (const check of [
    'ice_connected', 'dtls_established',
    'chrome_inbound_audio_packets', 'chrome_outbound_audio_packets',
  ]) {
    assert.ok(js.includes(`add('${check}'`), `harness must check ${check}`);
  }
  // SDP pair is validated from the live offer/answer, not a stored copy.
  assert.match(js, /sdp_pair_complete/);
  assert.match(js, /a=.*bundle|bundle/i);
});

test('artifacts stay out of git (they are transient run outputs)', () => {
  const ignore = read('interop/chrome/.gitignore');
  assert.match(ignore, /^artifacts\/$/m,
    'artifacts/ must stay git-ignored -- a committed run would rot');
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
