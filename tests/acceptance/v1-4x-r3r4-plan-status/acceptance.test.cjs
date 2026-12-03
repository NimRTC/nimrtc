/**
 * Slice acceptance: r3r4-plan-status-flip.
 *
 * The slice flips the plan-status checker's probe rows for the items that
 * have landed (R1, R3, R4) and fixes R3's probe pattern, which named a
 * field (`encoding_list`) that R3 never introduced -- the field is
 * `encodings`.  A probe whose pattern matches nothing always reports
 * `ok`, so R3's row was a false ok until this slice.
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

function runChecker(args) {
  return execFileSync('python', [CHECKER, ...args], {
    cwd: REPO_ROOT,
    encoding: 'utf8',
  });
}

function rowsFor(out, item) {
  return out
    .split('\n')
    .filter((line) => line.includes(` ${item} `) || line.includes(` ${item}   `));
}

test('acceptance criterion 1: the checker reports no stale row', () => {
  const out = runChecker([]);
  assert.ok(
    !out.includes('STALE'),
    `the checker still reports a stale row:\n${out}`,
  );
});

test('acceptance criterion 2: the landed items R1, R3 and R4 are all ok', () => {
  const out = runChecker([]);
  for (const item of ['R1', 'R3', 'R4']) {
    const rows = rowsFor(out, item);
    assert.ok(rows.length > 0, `no row for ${item} in:\n${out}`);
    for (const row of rows) {
      assert.ok(
        row.includes('ok'),
        `the ${item} row is not ok: ${row.trim()}`,
      );
    }
  }
});

test('acceptance criterion 3: the still-open items R2, R5, R6 and R7 are untouched', () => {
  const out = runChecker([]);
  for (const item of ['R2', 'R5', 'R6', 'R7']) {
    const rows = rowsFor(out, item);
    assert.ok(rows.length > 0, `no row for ${item} in:\n${out}`);
    for (const row of rows) {
      assert.ok(
        row.includes('ok'),
        `the ${item} row is not ok: ${row.trim()}`,
      );
    }
  }
});

test('acceptance criterion 4: the checker self-test passes', () => {
  const out = runChecker(['--self-test']);
  assert.ok(
    out.includes('PASS'),
    `the self-test did not pass:\n${out}`,
  );
});

test("acceptance criterion 5: R3's probe names the field that actually exists", () => {
  // The whole point of the R3 fix: `encoding_list` matches nothing, so an
  // `absent` probe on it is a permanent false ok.  `encodings` is the
  // field R3 introduced, so a `present` probe on it is meaningful.
  const source = fs.readFileSync(CHECKER, 'utf8');
  assert.ok(
    source.includes('"encodings"') || source.includes("'encodings'"),
    'the R3 probe does not name the `encodings` field',
  );
  assert.ok(
    !source.includes('encoding_list'),
    'the R3 probe still names `encoding_list`, which matches nothing',
  );
});
