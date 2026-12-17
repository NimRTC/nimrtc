// 验收测试 —— 切片 e-p2-preempt-rt (具身智能 P2)
// PREEMPT_RT 基线：测量工具在普通内核上也能跑，输出格式合法且不崩溃；
// 文档含可执行的调优命令与风险说明。
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { spawnSync } = require('node:child_process');

const ROOT = path.resolve(__dirname, '..', '..', '..');

function read(rel) {
  const abs = path.join(ROOT, rel);
  assert.ok(fs.existsSync(abs), `文件不存在: ${rel}`);
  return fs.readFileSync(abs, 'utf8').replace(/\r\n/g, '\n');
}

const TOOL = 'tools/measure_rt_latency.py';
const DOC = 'docs/guides/preempt-rt.md';

function havePython() {
  const probe = spawnSync('python', ['--version'], { cwd: ROOT });
  return probe.status === 0;
}

// ---------------------------------------------------------------------------
// 验收标准 1：工具可运行并输出 p50/p99/max 的 JSON
//    验证方式：跑 10 秒短测断言字段
// ---------------------------------------------------------------------------

test('10 秒短测：输出合法 JSON，含 p50/p99/max', () => {
  if (!havePython()) return; // 没有 python 的腿跳过，而不是失败
  const r = spawnSync('python', [TOOL, '--seconds', '10'], {
    cwd: ROOT,
    encoding: 'utf8',
    timeout: 180000,
  });
  assert.equal(r.status, 0, r.stderr);
  const report = JSON.parse(r.stdout);
  assert.equal(typeof report.seconds, 'number');
  assert.ok(report.seconds >= 9, `measured ${report.seconds}s`);
  for (const pathName of ['control', 'media']) {
    const p = report[pathName];
    assert.ok(p, `missing ${pathName}`);
    for (const field of ['p50_us', 'p99_us', 'max_us', 'samples', 'period_ms']) {
      assert.equal(typeof p[field], 'number', `${pathName}.${field}`);
    }
    assert.ok(p.samples > 0, `${pathName} recorded no samples`);
    // 百分位必须单调：p50 <= p99 <= max。
    assert.ok(p.p50_us <= p.p99_us, `${pathName}: p50 > p99`);
    assert.ok(p.p99_us <= p.max_us, `${pathName}: p99 > max`);
  }
  // 控制路 1ms 周期在 10 秒里应远多于媒体路 16.6ms 周期的样本数。
  assert.ok(report.control.samples > report.media.samples);
});

test('--help 可用，参数被校验', () => {
  if (!havePython()) return;
  const help = spawnSync('python', [TOOL, '--help'], { cwd: ROOT, encoding: 'utf8' });
  assert.equal(help.status, 0);
  assert.match(help.stdout, /--realtime/);
  assert.match(help.stdout, /--cpu/);

  const bad = spawnSync('python', [TOOL, '--seconds', '0'], {
    cwd: ROOT, encoding: 'utf8',
  });
  assert.notEqual(bad.status, 0);
});

test('--json-out 把同一份报告写到文件（不落仓库根）', () => {
  if (!havePython()) return;
  const out = path.join(require('node:os').tmpdir(), `rt_latency_${process.pid}.json`);
  const r = spawnSync('python',
    [TOOL, '--seconds', '1', '--json-out', out],
    { cwd: ROOT, encoding: 'utf8', timeout: 60000 });
  assert.equal(r.status, 0, r.stderr);
  const fromFile = JSON.parse(fs.readFileSync(out, 'utf8'));
  assert.equal(typeof fromFile.control.p99_us, 'number');
  fs.rmSync(out, { force: true });
});

// ---------------------------------------------------------------------------
// 验收标准 2：文档含可执行的调优命令与风险说明
//    验证方式：验收脚本读文档断言关键词
// ---------------------------------------------------------------------------

test('文档含三条调优命令：CPU 隔离、SCHED_FIFO、mlockall', () => {
  const doc = read(DOC);
  // CPU 隔离
  assert.match(doc, /isolcpus=/);
  assert.match(doc, /nohz_full=/);
  // SCHED_FIFO
  assert.match(doc, /chrt -f \d+/);
  assert.match(doc, /SCHED_FIFO/);
  assert.match(doc, /sched_setscheduler/);
  // mlockall
  assert.match(doc, /mlockall\(MCL_CURRENT \| MCL_FUTURE\)/);
  assert.match(doc, /ulimit -l/);
});

test('文档说明每个参数防的是什么抖动', () => {
  const doc = read(DOC);
  assert.match(doc, /wakeup latency/);
  // 参数 ↔ 抖动来源的对照表。
  assert.match(doc, /Involuntary preemption/);
  assert.match(doc, /CPU isolation/);
  assert.match(doc, /Page faults/);
  assert.match(doc, /Timer granularity/);
});

test('文档写出风险说明，而不是只给命令', () => {
  const doc = read(DOC);
  assert.match(doc, /\*\*Risk:\*\*/);
  // 关键的几条风险：RT 线程饿死系统、优先级反转、MCL_FUTURE 放大泄漏。
  assert.match(doc, /starve the whole\s+system/);
  assert.match(doc, /priority inversion/i);
  assert.match(doc, /MCL_FUTURE/);
});

test('文档说明数值随机器变化，不把基线当通过阈值', () => {
  const doc = read(DOC);
  assert.match(doc, /do not\s+treat those bands as a pass\/fail threshold/);
  assert.match(doc, /depend on the board/);
});

test('文档引用测量工具并说明如何读结果', () => {
  const doc = read(DOC);
  assert.match(doc, /tools\/measure_rt_latency\.py/);
  assert.match(doc, /--realtime/);
  assert.match(doc, /p99/);
});

// ---------------------------------------------------------------------------
// 验收标准 3：不引入任何全局可变状态（L6）
//    验证方式：评审 + 脚本仅做测量
// ---------------------------------------------------------------------------

test('脚本只做测量：没有全局可变状态，没有写仓库文件', () => {
  const tool = read(TOOL);
  // 模块级的可变容器只允许出现在函数内部（main 里）。
  assert.doesNotMatch(tool, /^[A-Z_]+\s*=\s*\[\]/m); // no module-level list
  assert.doesNotMatch(tool, /^[A-Z_]+\s*=\s*\{\}/m); // no module-level dict
  const mainBody = tool.slice(tool.indexOf('def main('));
  assert.match(mainBody, /control_us: list\[float\] = \[\]/);
  // 唯一的文件写入是显式请求的 --json-out。
  const writes = tool.match(/open\([^)]*['"]w['"]/g) ?? [];
  assert.equal(writes.length, 1);
  assert.match(tool, /if args\.json_out:/);
});

test('脚本不落仓库根：默认只写 stdout', () => {
  const tool = read(TOOL);
  assert.match(tool, /print\(text\)/);
  // --json-out 的默认值是空，不写任何文件。
  assert.match(tool, /--json-out", default=""/);
});

// ---------------------------------------------------------------------------
// 仓库规则与自包含
// ---------------------------------------------------------------------------

test('脚本放在 tools/，不在仓库根（仓库规则）', () => {
  assert.ok(fs.existsSync(path.join(ROOT, TOOL)));
  assert.ok(!fs.existsSync(path.join(ROOT, 'measure_rt_latency.py')));
});

test('文档放在 docs/guides/，与其它指南并列', () => {
  assert.ok(fs.existsSync(path.join(ROOT, DOC)));
  assert.ok(fs.existsSync(path.join(ROOT, 'docs/guides/remote-desktop.md')));
});
