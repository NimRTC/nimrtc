/**
 * Slice acceptance: r2r5r6r7-plan-status-flip.
 *
 * R2 (FEC), R5 (encoding share), R6 (SVC receive) and R7 (measurement)
 * have all landed in `version/v7`.  The plan-status checker's probe rows
 * for them still asserted `absent`, which made them permanent false
 * alarms -- a row that says "there is no X" after X exists.
 *
 * These criteria check the *checker*, not the tree's contents: they run
 * the checker and assert what it reports.
 */

'use strict';

const { test } = require('node:test');
const assert = require('node:assert');
const { execFileSync } = require('node:child_process');
const fs = require('node:fs');
const path = require('node:path');

const REPO_ROOT = path.resolve(__dirname, '..', '..', '..');
const CHECKER = path.join(REPO_ROOT, 'tools', 'check_v14x_plan_status.py');
const PLAN = path.join(REPO_ROOT, 'docs', 'plan', 'v1.4x-loss-layers-plan.md');

function runChecker(args) {
  return execFileSync('python', [CHECKER, ...args], {
    cwd: REPO_ROOT,
    encoding: 'utf8',
  });
}

/** The checker's per-claim lines: "  ok    R2   there is no ..." */
function claimLines(out) {
  return out
    .split(/\r?\n/)
    .filter((line) => /^\s+(ok|STALE)\s+\S+\s+\S/.test(line))
    .map((line) => {
      const m = line.match(/^\s+(ok|STALE)\s+(\S+)\s+(.*)$/);
      if (!m) return null;
      return { status: m[1], item: m[2], claim: m[3].trim() };
    })
    .filter(Boolean);
}

function claimsFor(out, item) {
  return claimLines(out).filter((c) => c.item === item);
}

test('acceptance criterion 1: the checker reports no stale row', () => {
  const out = runChecker([]);
  assert.ok(
    !out.includes('STALE'),
    `the checker still reports a stale row:\n${out}`,
  );
});

test('acceptance criterion 2: every claim is ok', () => {
  const out = runChecker([]);
  const claims = claimLines(out);
  assert.ok(claims.length > 0, `no claim lines parsed from:\n${out}`);
  for (const c of claims) {
    assert.strictEqual(c.status, 'ok', `the ${c.item} claim is not ok: ${c.claim}`);
  }
});

test('acceptance criterion 3: the flipped items R2, R5, R6, R7 are all ok', () => {
  const out = runChecker([]);
  for (const item of ['R2', 'R5', 'R6', 'R7']) {
    const claims = claimsFor(out, item);
    assert.ok(claims.length > 0, `no claim for ${item} in:\n${out}`);
    for (const c of claims) {
      assert.strictEqual(c.status, 'ok', `the ${c.item} claim is not ok: ${c.claim}`);
    }
  }
});

test('acceptance criterion 4: the checker self-test passes', () => {
  const out = runChecker(['--self-test']);
  assert.ok(out.includes('PASS'), `the self-test did not pass:\n${out}`);
});

test("acceptance criterion 5: the flipped probes name what the slices introduced", () => {
  // A `present` probe whose pattern matches nothing always reports `ok`,
  // so it asserts nothing.  Each of these four must match something real.
  const source = fs.readFileSync(CHECKER, 'utf8');

  const expectations = [
    { probe: '"R2", "the FEC schemes exist", "present"', patterns: ['ulpfec|flexfec'] },
    { probe: '"R5", "the engine splits a share per encoding", "present"', patterns: ['encoding_share|per_encoding_share'] },
    { probe: '"R6", "the SVC spatial-layer receive exists", "present"', patterns: ['spatial_layer|ss_structure|dependency_descriptor'] },
    { probe: '"R7", "the committed loss artifact exists", "present"', patterns: ['rtx_only|fec_recovered'] },
  ];

  for (const e of expectations) {
    assert.ok(source.includes(e.probe), `the probe is not flipped: ${e.probe}`);
    for (const pat of e.patterns) {
      assert.ok(source.includes(pat), `the probe pattern is missing: ${pat}`);
    }
  }
});

test("acceptance criterion 6: R2's SDP row stays absent -- it asserts a property that still holds", () => {
  const source = fs.readFileSync(CHECKER, 'utf8');
  assert.ok(
    source.includes('"R2", "the SDP emits no FEC attributes", "absent"'),
    "R2's SDP row was flipped; it must stay `absent` (R2 writes no FEC attribute)",
  );

  // And the property it asserts must actually hold in the tree.
  const sdpDir = path.join(REPO_ROOT, 'src', 'modules', 'sdp');
  const hits = [];
  const walk = (dir) => {
    for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
      const p = path.join(dir, entry.name);
      if (entry.isDirectory()) walk(p);
      else if (/\.(cpp|hpp|h|cc)$/.test(entry.name)) {
        const text = fs.readFileSync(p, 'utf8');
        if (/ulpfec|flexfec/i.test(text)) hits.push(path.relative(REPO_ROOT, p));
      }
    }
  };
  walk(sdpDir);
  assert.deepStrictEqual(
    hits,
    [],
    `the SDP module now mentions FEC, so the row must be flipped too: ${hits.join(', ')}`,
  );
});

test('acceptance criterion 7: the plan table marks R2, R5, R6, R7 CLOSED', () => {
  const plan = fs.readFileSync(PLAN, 'utf8');
  for (const item of ['R2', 'R5', 'R6', 'R7']) {
    const row = plan.split('\n').find((l) => l.startsWith(`| ${item} |`));
    assert.ok(row, `no table row for ${item} in the plan`);
    assert.ok(
      row.includes('CLOSED'),
      `the ${item} row is not marked CLOSED: ${row.trim()}`,
    );
  }
});
