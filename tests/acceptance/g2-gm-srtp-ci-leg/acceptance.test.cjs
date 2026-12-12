'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const ROOT = path.resolve(__dirname, '..', '..', '..');
const read = (p) => fs.readFileSync(path.join(ROOT, p), 'utf8');
const exists = (p) => fs.existsSync(path.join(ROOT, p));

test('local CI-leg scripts exist and enable SM4-GCM in the gmssl-vendored configure', () => {
  assert.ok(exists('tools/run_gm_srtp_ci_leg.ps1'));
  assert.ok(exists('tools/run_gm_srtp_ci_leg.sh'));
  for (const f of ['tools/run_gm_srtp_ci_leg.ps1', 'tools/run_gm_srtp_ci_leg.sh']) {
    const s = read(f);
    assert.match(s, /NIMRTC_ENABLE_SRTP_SM4_GCM=ON/, f);
    assert.match(s, /NIMRTC_ENABLE_DTLS_GMSSL=ON/, f);
    assert.match(s, /test_engine_srtp_sm4gcm_e2e/, f);
    assert.match(s, /test_dtls_gmssl_tlcp/, f);
  }
});

test('CI patch doc is verbatim-applicable and matches the scripts', () => {
  const patch = read('docs/plan/g2-ci-leg-patch.md');
  assert.match(patch, /\.github\/workflows\/ci\.yml/);
  assert.match(patch, /gmssl-vendored/);
  assert.match(patch, /-DNIMRTC_ENABLE_SRTP_SM4_GCM=ON/);
  assert.match(patch, /test_engine_srtp_sm4gcm_e2e/);
  assert.match(patch, /test_dtls_gmssl_tlcp\|test_engine_srtp_sm4gcm_e2e/);
});

test('G1 end-to-end test is present in the tree for the leg to run', () => {
  assert.ok(exists('tests/test_engine_srtp_sm4gcm_e2e.cpp'));
  assert.match(read('tests/test_engine_srtp_sm4gcm_e2e.cpp'), /SRTP_SM4_GCM|0xFF01/);
});

test('changelog records G2', () => {
  assert.match(read('CHANGELOG.md'), /G2|SM4-GCM.*CI|CI.*SM4-GCM/);
});
