// 验收测试 —— 切片 r7-loss-measurement
//
// 五条验收标准全部对应规格的五条验收标准：
//   1. 三个配置在**同一** hostile profile 上跑出**并排**的数字：
//      产物里有三列数字，且 profile 定义**只出现一次**。
//   2. 产物报告**全部五项**指标（冻结、p95 延迟、NACK 率、FEC 恢复、层切换）：
//      五项都在，且每项都有三个配置的数值。
//   3. 头条是「后两者在每一项上都不输」，且**容差写明**：
//      产物里有一条明确的判据句 + 容差数值。
//   4. 产物**可重新推导**：
//      产物里给出跑它的命令 + commit + 环境；
//      并**真实重跑**一遍，把新生成的结果表与已提交产物逐格比对
//      （确定性种子，同一命令同一数字）。
//   5. 测量脚本有**自检**，且合成数据上判据**两个方向**都正确：
//      `python tools/test_measure_loss_layers.py` 绿（真实执行）。
//
// 另加两条清单项：产物含 `rtx_only` / `fec_recovered` 标记（plan §10 的 R7
// 探针），两个改动脚本语法合法（ast.parse 真实执行）。
//
// 验证手段：静态断言 + 真实执行（重跑测量脚本 / 跑自检 / ast.parse）。
// 所有断言确定性可复跑，不修改任何在途文件（重跑写临时目录）。
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..', '..', '..');
const ARTIFACT = readSource('docs/benchmarks/v1.4x-loss-layers.md');
const measureSrc = readSource('tools/measure_loss_layers.py');
const selftestSrc = readSource('tools/test_measure_loss_layers.py');

// ---------------------------------------------------------------------------
// 帮助函数
// ---------------------------------------------------------------------------
function readSource(relPath) {
  const abs = path.join(ROOT, relPath);
  assert.ok(fs.existsSync(abs), `源文件不存在: ${relPath}`);
  return fs.readFileSync(abs, 'utf8').replace(/\r\n/g, '\n');
}

/** 用 python ast.parse 验证一段 Python 语法合法（不执行、不落盘）。 */
function pythonSyntaxOk(relPath) {
  const script =
    'import ast,sys; ast.parse(open(sys.argv[1], encoding="utf-8").read())';
  const r = spawnSync('python', ['-c', script, path.join(ROOT, relPath)],
    { encoding: 'utf8', timeout: 60000 });
  return r.status === 0;
}

/** 运行 python 工具；返回 { status, stdout, stderr }。 */
function runPython(args, opts = {}) {
  return spawnSync('python', args,
    { encoding: 'utf8', timeout: 120000, ...opts });
}

/** 解析 markdown 里 `| Field | Value |` 两列表。 */
function parseFieldTable(text, section) {
  const rows = {};
  let inSection = false;
  for (const raw of text.split('\n')) {
    const line = raw.trim();
    if (line.startsWith(`## ${section}`)) { inSection = true; continue; }
    if (inSection && /^##\s/.test(line)) break;
    if (!inSection) continue;
    if (!line.startsWith('|')) continue;
    const cells = line.replace(/^\||\|$/g, '').split('|')
      .map((s) => s.trim());
    if (cells.length === 2 && cells[0] && cells[1]) {
      rows[cells[0]] = cells[1];
    }
  }
  return rows;
}

/** 解析 markdown 里 `| Metric | cfg1 | cfg2 | cfg3 |` 三列表。 */
function parseResultsTable(text) {
  const rows = {};
  let inSection = false;
  let headers = null;
  for (const raw of text.split('\n')) {
    const line = raw.trim();
    if (line.startsWith('## Results')) { inSection = true; continue; }
    if (inSection && /^##\s/.test(line)) break;
    if (!inSection) continue;
    if (!line.startsWith('|')) continue;
    const cells = line.replace(/^\||\|$/g, '').split('|')
      .map((s) => s.trim());
    if (/^\| Metric \|/.test(line)) {
      headers = cells.slice(1);
      continue;
    }
    if (!headers || cells.length !== headers.length + 1) continue;
    if (/^[-:]+$/.test(cells[0])) continue; // 分隔行
    const metric = cells[0];
    rows[metric] = {};
    for (let i = 0; i < headers.length; i++) {
      rows[metric][headers[i]] = Number(cells[i + 1]);
    }
  }
  return rows;
}

function countOccurrences(text, re) {
  return (text.match(re) || []).length;
}

const CFG_HEADER = '| Metric | rtx_only | rtx_fec | rtx_fec_simulcast |';
const FIVE_METRICS = ['freeze_count', 'p95_latency_ms', 'nack_rate',
                      'fec_recovered', 'layer_switches'];

// ---------------------------------------------------------------------------
// 验收标准 1：三个配置在同一 hostile profile 上跑出并排的数字。
// 验证方式：产物里有三列数字，且 profile 定义只出现一次。
// ---------------------------------------------------------------------------
test(
  '三个配置在同一 hostile profile 上跑出并排的数字（三列 + profile 只出现一次）',
  () => {
    // 结果表：三列配置数字。
    assert.match(ARTIFACT, /^## Results$/m, '缺少 Results 段');
    assert.match(ARTIFACT, /^\| Metric \| rtx_only \| rtx_fec \| rtx_fec_simulcast \|$/m,
      '结果表表头必须是 rtx_only / rtx_fec / rtx_fec_simulcast 三列');
    const table = parseResultsTable(ARTIFACT);
    for (const cfg of ['rtx_only', 'rtx_fec', 'rtx_fec_simulcast']) {
      for (const m of FIVE_METRICS) {
        assert.ok(typeof table[m][cfg] === 'number',
          `${m} 的 ${cfg} 列必须是数字（并排表格必须三列俱全）`);
      }
    }
    // profile 定义只出现一次：Profile 段恰有一处，且每个 profile 字段行各出现一次。
    assert.equal(countOccurrences(ARTIFACT, /^## Profile$/gm), 1,
      'profile 定义必须只出现一次');
    const profile = parseFieldTable(ARTIFACT, 'Profile');
    for (const field of ['packet loss', 'base delay', 'jitter', 'reorder',
                         'duration', 'source', 'freeze threshold',
                         'rounds', 'seed']) {
      assert.equal(countOccurrences(ARTIFACT,
        new RegExp(`^\\| ${field} \\|`, 'm')), 1,
        `profile 字段「${field}」必须只出现一次`);
    }
    // 就是 v1.3 的 Q5 hostile profile（5% / 80ms / 40ms / 10%）。
    assert.equal(profile['profile id'], 'hostile');
    assert.equal(profile['packet loss'], '5.0 %');
    assert.equal(profile['base delay'], '80 ms');
    assert.equal(profile['jitter'], '40 ms (uniform)');
    assert.equal(profile['reorder'], '10.0 % held 25 ms later');
  },
);

// ---------------------------------------------------------------------------
// 验收标准 2：产物报告全部五项指标。
// 验证方式：五项都在，且每项都有三个配置的数值。
// ---------------------------------------------------------------------------
test(
  '产物报告全部五项指标，每项都有三个配置的数值',
  () => {
    const table = parseResultsTable(ARTIFACT);
    for (const m of FIVE_METRICS) {
      assert.ok(m in table, `产物缺少指标 ${m}`);
      const v = table[m];
      assert.deepEqual(Object.keys(v), ['rtx_only', 'rtx_fec', 'rtx_fec_simulcast'],
        `${m} 必须有三个配置的数值`);
    }
  },
);

// ---------------------------------------------------------------------------
// 验收标准 3：头条是「后两者在每一项上都不输」，且容差写明。
// 验证方式：产物里有一条明确的判据句 + 容差数值。
// ---------------------------------------------------------------------------
test(
  '头条是「后两者在每一项上都不输」，且容差写明',
  () => {
    const verdictSection = ARTIFACT.split('## Verdict')[1] || '';
    // 明确的判据句。
    assert.match(verdictSection, /do not lose to the\s+first/,
      '头条判据句缺失（"do not lose to the first"）');
    // 判据句有具体结论（PASS / FAIL），不是只给数字。
    assert.match(verdictSection,
      /\*\*(PASS|FAIL): `rtx_fec` and `rtx_fec_simulcast`/,
      '缺头条结论句（PASS/FAIL）');
    // 容差写明：p95 允许 +2 % 回归（x 1.02），其余「不高于基线」。
    assert.match(verdictSection, /baseline x 1\.02/,
      'p95 容差（x 1.02）未写明');
    assert.match(verdictSection, /\+2 % regression/,
      'p95 容差的文字说明（+2 %）未写明');
    assert.match(verdictSection, /not higher\*\* than the RTX-only baseline/,
      'freeze_count / nack_rate 的「不高于基线」判据未写明');
    assert.match(verdictSection, /fec_recovered/,
      'fec_recovered 行在判据里被点名（基线为 0，必然不输）');
    assert.match(verdictSection, /layer_switches/,
      'layer_switches 行在判据里被点名（> 0 是预期）');
  },
);

// ---------------------------------------------------------------------------
// 验收标准 4：产物可重新推导。
// 验证方式：产物里给出跑它的命令 + commit + 环境；并真实重跑一遍比对。
// ---------------------------------------------------------------------------
test(
  '产物可重新推导：命令 + commit + 环境都在，且真实重跑数字一致',
  () => {
    // 重跑命令、commit、环境。
    assert.match(ARTIFACT, /python tools\/measure_loss_layers\.py/,
      '产物缺重跑命令（python tools/measure_loss_layers.py）');
    assert.match(ARTIFACT, /^\* command: `python tools\/measure_loss_layers\.py`$/m,
      'Re-derivation 段缺 command 行');
    assert.match(ARTIFACT, /^\* commit: /m, 'Re-derivation 段缺 commit 行');
    assert.match(ARTIFACT, /^\* environment: /m, 'Re-derivation 段缺 environment 行');
    assert.match(ARTIFACT, /deterministic, seeded model/,
      '产物应说明测量是确定性种子模型（同一命令同一数字）');

    // 真实重跑：写临时文件，逐格比对结果表与已提交产物。
    const tmp = path.join(os.tmpdir(),
      `r7-${process.pid}-${Date.now()}-measure.md`);
    try {
      const r = runPython(['tools/measure_loss_layers.py', '--out', tmp],
        { cwd: ROOT });
      assert.equal(r.status, 0,
        `重跑测量脚本失败:\n${r.stderr}`);
      const fresh = fs.readFileSync(tmp, 'utf8').replace(/\r\n/g, '\n');
      assert.deepEqual(parseResultsTable(fresh), parseResultsTable(ARTIFACT),
        '重跑得到的结果表必须与已提交产物逐格一致（确定性种子）');
      // profile 也一致（同一定义，只出现一次）。
      assert.deepEqual(parseFieldTable(fresh, 'Profile'),
        parseFieldTable(ARTIFACT, 'Profile'),
        '重跑的 profile 定义必须与产物一致');
    } finally {
      try { fs.unlinkSync(tmp); } catch { /* 忽略清理失败 */ }
    }
  },
);

// ---------------------------------------------------------------------------
// 验收标准 5：测量脚本有自检，且合成数据上判据两个方向都正确。
// 验证方式：`python tools/test_measure_loss_layers.py` 绿（真实执行）。
// ---------------------------------------------------------------------------
test(
  '测量脚本自检绿（合成数据上判据两个方向都正确）',
  () => {
    const r = runPython(['tools/test_measure_loss_layers.py'], { cwd: ROOT });
    assert.equal(r.status, 0,
      `python tools/test_measure_loss_layers.py 未通过:\n${r.stdout}\n${r.stderr}`);
    assert.match(r.stdout, /PASS/,
      '自检输出必须明确 PASS（不是静默退出）');
    assert.match(r.stdout, /both directions/,
      '自检输出必须点名两个方向（holds 与 fails）都验证过');
  },
);

// ---------------------------------------------------------------------------
// 附加 1：产物含 `rtx_only` / `fec_recovered` 标记（plan §10 的 R7 探针）。
// ---------------------------------------------------------------------------
test(
  '产物含 rtx_only / fec_recovered 标记（plan §10 的 R7 探针）',
  () => {
    assert.match(ARTIFACT, /rtx_only/, '产物缺标记 rtx_only');
    assert.match(ARTIFACT, /fec_recovered/, '产物缺标记 fec_recovered');
  },
);

// ---------------------------------------------------------------------------
// 附加 2：改动涉及的 Python 文件语法合法（ast.parse 真实执行）。
// ---------------------------------------------------------------------------
test(
  '改动涉及的 Python 文件语法合法（ast.parse 真实执行）',
  () => {
    for (const rel of ['tools/measure_loss_layers.py',
                       'tools/test_measure_loss_layers.py']) {
      assert.ok(pythonSyntaxOk(rel), `${rel} 语法检查未通过（python ast.parse）`);
    }
  },
);
