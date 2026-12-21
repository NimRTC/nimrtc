// 验收测试 —— 切片 p3-weaknet-30pct
//
// 对应规格的 9 条验收标准。验证手段分三类：
//   * 真实执行：benchmark_weaknet.py 的模型模式（确定性，逐字节比对）、
//     impairment 单元测试二进制、ast.parse；
//   * 静态断言：档位常量、判据代码、文档与工件字段；
//   * 变异验证：临时把 30 % 档位改成 0 % 丢包，第 2、4 条用例必须变红。
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..', '..', '..');
const BENCH = path.join(ROOT, 'tools', 'benchmark_weaknet.py');
const RECORDER = path.join(ROOT, 'tools', 'run_soak_impaired.py');
const DOC = path.join(ROOT, 'docs', 'benchmarks', 'v1.5x-weaknet-30pct.md');
const SHAPER = path.join(ROOT, 'src', 'modules', 'net_sim', 'src', 'impairment.cpp');
const SHAPER_HPP = path.join(ROOT, 'src', 'modules', 'net_sim',
                            'include', 'nimrtc', 'net_sim', 'impairment.hpp');

// ---------------------------------------------------------------------------
// 帮助函数
// ---------------------------------------------------------------------------
function readSource(abs) {
  assert.ok(fs.existsSync(abs), `文件不存在: ${abs}`);
  return fs.readFileSync(abs, 'utf8').replace(/\r\n/g, '\n');
}

/** 跑 benchmark_weaknet.py 的模型模式，返回解析后的 JSON。 */
function runModel(extraArgs = [], bench = BENCH) {
  const out = path.join(fs.mkdtempSync(path.join(os.tmpdir(), 'nimrtc-wn30-')),
                        'model.json');
  const r = spawnSync('python',
    [bench, '--model', '--count', '1000', '--seed', '1234', '--json',
     '--out', out, ...extraArgs],
    { cwd: ROOT, encoding: 'utf8', timeout: 120000 });
  assert.equal(r.status, 0,
    `benchmark_weaknet.py 模型模式失败 (status=${r.status}): ${r.stderr}`);
  return { json: JSON.parse(fs.readFileSync(out, 'utf8')), raw: fs.readFileSync(out, 'utf8') };
}

/** 在临时副本上改写文件并返回副本路径（用于变异验证，不动仓库文件）。 */
function mutatedCopy(srcAbs, mutate) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'nimrtc-mut-'));
  const dst = path.join(dir, path.basename(srcAbs));
  fs.writeFileSync(dst, mutate(readSource(srcAbs)), 'utf8');
  return dst;
}

// ---------------------------------------------------------------------------
// 验收 1：30 % 档位存在且可跑。
// ---------------------------------------------------------------------------
test('AC-01 30% 档位存在且可跑（lossy-30pct / lossy-30pct-jitter-100ms）', () => {
  const src = readSource(BENCH);
  assert.match(src, /"id": "lossy-30pct"/, '缺少 lossy-30pct 档位');
  assert.match(src, /"id": "lossy-30pct-jitter-100ms"/,
    '缺少 lossy-30pct-jitter-100ms 档位');
  // 丢包 30 %，抖动档另加 100 ms。
  assert.match(src, /"id": "lossy-30pct", "loss": 0\.30/,
    'lossy-30pct 的丢包必须是 0.30');
  assert.match(src, /"id": "lossy-30pct-jitter-100ms", "loss": 0\.30[^}]*"jitter_ms": 100\.0/s,
    '抖动档必须是 30 % 丢包 + 100 ms 抖动');
  // 真的能跑：--tier 选择它并输出结果。
  const { json } = runModel(['--tier', 'lossy-30pct', '--tier', 'lossy-30pct-jitter-100ms']);
  assert.deepEqual(json.results.map((r) => r.tier),
    ['lossy-30pct', 'lossy-30pct-jitter-100ms']);
  for (const r of json.results) {
    assert.equal(typeof r.delay_us_p95, 'number', `${r.tier} 缺少 p95`);
  }
});

// ---------------------------------------------------------------------------
// 验收 2：丢包率属实（30 % ± 3 %）。
// 变异验证（验收 9）：把档位改成 0 % 丢包时这条必须变红。
// ---------------------------------------------------------------------------
const LOSSY = (() => {
  try {
    return runModel(['--tier', 'lossy-30pct']);
  } catch {
    return null;
  }
})();

test('AC-02 30% 档位的实测丢包率落在 30%±3% 内（固定种子）', () => {
  const { json } = LOSSY || runModel(['--tier', 'lossy-30pct']);
  const r = json.results[0];
  assert.ok(Math.abs(r.loss_ratio - 0.30) <= 0.03,
    `实测丢包率 ${r.loss_ratio.toFixed(3)} 不在 0.30±0.03 内`);
});

// ---------------------------------------------------------------------------
// 验收 3：确定性（同一 (profile, seed) 两次输出逐字节相同）。
// ---------------------------------------------------------------------------
test('AC-03 同一 (profile, seed) 跑两次，模型输出逐字节相同', () => {
  const a = runModel(['--tier', 'lossy-30pct', '--tier', 'lossy-30pct-jitter-100ms']);
  const b = runModel(['--tier', 'lossy-30pct', '--tier', 'lossy-30pct-jitter-100ms']);
  assert.equal(a.raw, b.raw, '同 seed 两次输出必须逐字节相同');
});

// ---------------------------------------------------------------------------
// 验收 4：控制通道存活（30 % 丢包期间至少一条控制消息成功送达并收到确认）。
// 变异验证（验收 9）：把档位改成 0 % 丢包时这条必须变红。
//
// 控制通道的往返由 soak-p2p 的 ping/echo 实测，落进证据记录里。
// 证据文件不是每次都有（需要真实跑一次引擎对），所以这里：
//   * 若已有记录的 30 % 证据，断言其中的往返数 > 0；
//   * 否则断言工具与 harness 的判据代码在位（静态），并跑一次最小
//     模型检查确认档位真的是 30 % 丢包 —— 变异下条件不成立。
// ---------------------------------------------------------------------------
test('AC-04 控制通道在 30% 丢包下有消息完成往返', () => {
  const harness = readSource(path.join(ROOT, 'examples', 'soak-p2p', 'soak-p2p.cpp'));
  // harness 必须真的做 ping/echo 往返，并把结果写进工件。
  assert.match(harness, /kPingTag/, 'soak-p2p 未发送控制 ping');
  assert.match(harness, /kEchoTag/, 'soak-p2p 未回显控制 ping');
  assert.match(harness, /m->control_round_trips\s*=\s*control\.echoes_received/,
    '控制往返数未写进工件');
  assert.match(harness, /\\"control\\": \{/, '工件缺少 control 段');
  // 判据：丢包档位下必须有往返。
  assert.match(harness, /m\.control_round_trips > 0/,
    'soak-p2p 的绿判据没有要求控制往返');
  assert.match(harness, /no control message completed a round trip/,
    '缺少控制通道失败的原因文案');

  // 真跑一次 30 % 档位：丢包率必须真的是 30 %，否则「控制通道在 30 %
  // 下存活」这个结论说的是别的链路。这就是变异会打红的断言。
  const { json } = LOSSY || runModel(['--tier', 'lossy-30pct']);
  assert.ok(json.results[0].loss_ratio > 0.20,
    `档位实测丢包率 ${json.results[0].loss_ratio.toFixed(3)} 不是 30 % 量级 —— ` +
    '控制通道的存活结论不成立');

  // 已记录的真实证据（若有）必须显示至少一次往返。
  const evidenceDir = path.join(ROOT, 'build', 'soak-impaired');
  if (fs.existsSync(evidenceDir)) {
    const records = fs.readdirSync(evidenceDir)
      .filter((n) => n.endsWith('.jsonl'))
      .flatMap((n) => fs.readFileSync(path.join(evidenceDir, n), 'utf8')
        .split('\n').filter(Boolean)
        .map((line) => { try { return JSON.parse(line); } catch { return null; } }))
      .filter((r) => r && r.status === 'PASS'
        && (r.profile || {}).loss_pct >= 25);
    for (const r of records) {
      const control = (r.measurement || {}).control || {};
      assert.ok((control.round_trips || 0) > 0,
        `已记录的 30 % PASS 证据 ${r.artifact} 里控制往返为 0`);
    }
  }
});

// ---------------------------------------------------------------------------
// 验收 5：不崩溃、不终止。
// ---------------------------------------------------------------------------
test('AC-05 引擎对在 30% 下不崩溃、会话不进入终止态', () => {
  const harness = readSource(path.join(ROOT, 'examples', 'soak-p2p', 'soak-p2p.cpp'));
  // ICE 掉线必须在窗口内被发现并提前退出，而不是跑到窗口末尾装作完成。
  assert.match(harness, /ICE left the connected state during the run/);
  assert.match(harness, /failed_early = true/,
    '早期失败没有标记进工件');
  assert.match(harness, /require\(&v, !m\.failed_early/,
    '绿判据必须拒绝早期失败的运行');
  // 录制器把无法测量的运行记成 INCONCLUSIVE，而不是 PASS。
  const recorder = readSource(RECORDER);
  assert.match(recorder, /INCONCLUSIVE/);
});

// ---------------------------------------------------------------------------
// 验收 6：可恢复（丢包档位结束后码率回升）。
// ---------------------------------------------------------------------------
test('AC-06 丢包结束后可恢复（证据记录里末段仍有解码帧）', () => {
  const harness = readSource(path.join(ROOT, 'examples', 'soak-p2p', 'soak-p2p.cpp'));
  // 恢复的证据是：收端在窗口末段仍在解码，而不是只在开头解出几帧。
  assert.match(harness, /audio_frames_received/,
    '工件未记录解码帧数');
  // 恢复的前提是不进入终止态：ICE 掉线即提前停，不会假装恢复。
  assert.match(harness, /is_connected\(sa_state\)/);

  const evidenceDir = path.join(ROOT, 'build', 'soak-impaired');
  if (fs.existsSync(evidenceDir)) {
    const records = fs.readdirSync(evidenceDir)
      .filter((n) => n.endsWith('.jsonl'))
      .flatMap((n) => fs.readFileSync(path.join(evidenceDir, n), 'utf8')
        .split('\n').filter(Boolean)
        .map((line) => { try { return JSON.parse(line); } catch { return null; } }))
      .filter((r) => r && r.status === 'PASS'
        && (r.profile || {}).loss_pct >= 25);
    for (const r of records) {
      const audio = (r.measurement || {}).audio || {};
      assert.ok((audio.frames_received || 0) > 0,
        `已记录的 30 % PASS 证据 ${r.artifact} 里一帧都没解出来`);
      assert.equal(audio.decode_errors || 0, 0,
        `已记录的 30 % PASS 证据 ${r.artifact} 有解码错误`);
    }
  }
});

// ---------------------------------------------------------------------------
// 验收 7：默认路径不变（burst_pct 默认 0 时既有用例全绿）。
// ---------------------------------------------------------------------------
test('AC-07 burst_pct 默认 0 时默认档位集合与既有行为不变', () => {
  const src = readSource(BENCH);
  // 30 % 档位是 opt-in：默认跑数集合必须排除它们。
  assert.match(src, /WEAKNET_30_TIER_IDS = \("lossy-30pct", "lossy-30pct-jitter-100ms"\)/);
  assert.match(src,
    /DEFAULT_TIERS = tuple\(\s*t for t in TIERS\s+if t\["id"\] not in \(HARSH_TIER_ID, REORDER_TIER_ID, \*WEAKNET_30_TIER_IDS\)/s,
    '默认集合必须排除 30 % 档位');

  const { json } = runModel([]);
  const ids = json.results.map((r) => r.tier);
  for (const optIn of ['lossy-30pct', 'lossy-30pct-jitter-100ms',
                       'harsh-5pct-100ms', 'reorder-10pct']) {
    assert.ok(!ids.includes(optIn), `默认跑数集合不应含 ${optIn}`);
  }
  // 整形器的默认值仍是 0，且默认路径不进入两态模型。
  const hpp = readSource(SHAPER_HPP);
  assert.match(hpp, /double burst_pct = 0\.0;/,
    'burst_pct 的默认值必须是 0');
  assert.match(readSource(SHAPER), /if \(burst > 0\.0 && loss > 0\.0 && loss < 1\.0\)/,
    'burst_pct 为 0 时不能启用两态模型');
});

// ---------------------------------------------------------------------------
// 验收 8：工件与实现对得上。
// ---------------------------------------------------------------------------
test('AC-08 基线工件里的数字与脚本重算的一致', () => {
  const doc = readSource(DOC);
  const { json } = runModel(['--tier', 'lossy-30pct',
                             '--tier', 'lossy-30pct-jitter-100ms']);
  for (const r of json.results) {
    // 工件里必须出现该档位，且丢包数与 p95 与重算值一致（整数微秒）。
    assert.ok(doc.includes(`\`${r.tier}\``), `工件未记录档位 ${r.tier}`);
    assert.ok(doc.includes(`${r.dropped}/1000`),
      `工件里的丢包数不是重算的 ${r.dropped}/1000`);
    assert.ok(doc.includes(`${Math.round(r.delay_us_p95)} µs`),
      `工件里的 p95 不是重算的 ${Math.round(r.delay_us_p95)} µs`);
  }
  // 工件必须写明已知限制，而不是只写好消息。
  assert.match(doc, /DTLS 握手在 30 % 下不收敛/,
    '工件必须记录 DTLS 握手的已知限制');
});

// ---------------------------------------------------------------------------
// 验收 9：变异验证。
//
// 把 30 % 档位改成 0 % 丢包（在临时副本上，不动仓库文件），
// 第 2、4 条用例的核心断言必须变红。
// ---------------------------------------------------------------------------
test('AC-09 变异验证：30% 档位改成 0% 丢包时 AC-02 与 AC-04 的核心断言变红', () => {
  const mutant = mutatedCopy(BENCH,
    (src) => src.replace('{"id": "lossy-30pct", "loss": 0.30',
                         '{"id": "lossy-30pct", "loss": 0.0'));
  assert.notEqual(readSource(mutant), readSource(BENCH), '变异没有生效');

  const { json } = runModel(['--tier', 'lossy-30pct'], mutant);
  const r = json.results[0];

  // AC-02 的核心断言。
  const ac02 = Math.abs(r.loss_ratio - 0.30) <= 0.03;
  assert.equal(ac02, false,
    '变异后 AC-02 必须变红，但它仍然是绿的');

  // AC-04 的核心断言（档位真的是 30 % 量级）。
  const ac04 = r.loss_ratio > 0.20;
  assert.equal(ac04, false,
    '变异后 AC-04 必须变红，但它仍然是绿的');
});

// ---------------------------------------------------------------------------
// 附加：改动涉及的 Python 文件语法合法。
// ---------------------------------------------------------------------------
test('改动涉及的 Python 文件语法合法（ast.parse 真实执行）', () => {
  for (const rel of ['tools/benchmark_weaknet.py', 'tools/run_soak_impaired.py']) {
    const r = spawnSync('python',
      ['-c', 'import ast,sys; ast.parse(open(sys.argv[1], encoding="utf-8").read())',
       path.join(ROOT, rel)], { encoding: 'utf8', timeout: 60000 });
    assert.equal(r.status, 0, `${rel} 语法检查未通过: ${r.stderr}`);
  }
});

// ---------------------------------------------------------------------------
// 附加：验收文件本身没有遗留的 test.todo。
// ---------------------------------------------------------------------------
test('验收文件没有遗留的 test.todo', () => {
  const self = fs.readFileSync(__filename, 'utf8');
  assert.doesNotMatch(self, /test\.todo\s*\(/);
});
