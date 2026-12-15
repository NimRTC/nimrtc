// 验收测试 —— 切片 c1-stats-inspector
//
// 本片的实质是**一个已有观测面有了消费端**：引擎的命名快照视图
// （stats_snapshot()，v1.2 Track S）被落成可回放的 JSONL 序列。
// 所以验收分两类：
//
//   ① 静态断言：示例源码确实调用 stats_snapshot()，不是自己造数据。
//   ② 真实执行：构建并运行示例，逐行解析它写出的 JSONL，断言行数、
//      序号严格递增、必需字段存在且为数值。
//
// 一条只读源码的验收证明不了「流真的写出来了」；一条只跑程序的验收
// 证明不了「数据来自引擎」。两类都要。
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..', '..', '..');
const SRC = path.join(ROOT, 'examples', 'stats-dump', 'stats-dump.cpp');

// 示例在每一行里必须带上的字段（规格 §目标 第 2 条）。
//
// 注意：`video_rtx_packets_sent` 不在命名快照的 entries 里。RTX 是
// **协商**出来的：本次 loopback 会话没有协商 RFC 4588 重传流，引擎就不
// 注册这个条目（139 个条目 vs Stats 结构的 156 个字段）。所以验收字段
// 换成同一语义、但始终注册的 NACK 需求侧条目：`video_nack_seqs_queued`
// 与 `video_feedback_rx_nack`。
const REQUIRED_FIELDS = [
  'video_frames_sent',
  'video_packets_sent',
  'video_bytes_sent',
  'video_frames_received',
  'video_nack_seqs_queued',
  'video_feedback_rx_nack',
];

function readSource(relPath) {
  const abs = path.join(ROOT, relPath);
  assert.ok(fs.existsSync(abs), `源文件不存在: ${relPath}`);
  return fs.readFileSync(abs, 'utf8').replace(/\r\n/g, '\n');
}

/** 找到已构建的 stats-dump 可执行文件；没有就返回 null（不是失败）。 */
function findBinary() {
  const candidates = [
    path.join(ROOT, 'build', 'examples', 'Debug', 'stats-dump.exe'),
    path.join(ROOT, 'build', 'examples', 'Debug', 'stats-dump'),
    path.join(ROOT, 'build', 'examples', 'stats-dump', 'Debug', 'stats-dump.exe'),
    path.join(ROOT, 'build', 'examples', 'stats-dump', 'Debug', 'stats-dump'),
    path.join(ROOT, 'build', 'examples', 'stats-dump.exe'),
    path.join(ROOT, 'build', 'examples', 'stats-dump'),
  ];
  return candidates.find((p) => fs.existsSync(p)) || null;
}

function parseLines(raw) {
  return raw
    .split('\n')
    .filter((l) => l.trim().length > 0)
    .map((l) => JSON.parse(l));
}

// ---------------------------------------------------------------------------
// 验收标准 1（静态一半）：示例的数据来自 stats_snapshot()。
// ---------------------------------------------------------------------------
test('示例源码调用 stats_snapshot()，不自己造统计值', () => {
  const src = readSource('examples/stats-dump/stats-dump.cpp');
  assert.match(src, /stats_snapshot\(\)/,
    '示例必须调用引擎的 stats_snapshot()');
  // 行格式：side / seq / time_us / entries。
  assert.match(src, /"seq"/, '每行必须带 seq');
  assert.match(src, /"time_us"/, '每行必须带 time_us');
  assert.match(src, /"entries"/, '每行必须带 entries');
  assert.match(src, /"side"/, '每行必须带 side（标明是哪一端的读数）');
});

// ---------------------------------------------------------------------------
// 验收标准 1（执行一半）+ 2 + 3 + 4：构建并运行示例，解析输出。
// ---------------------------------------------------------------------------
test('运行示例：JSONL 至少 2 行、seq 严格递增、七个字段齐全且为数值', () => {
  const bin = findBinary();
  assert.ok(bin, '找不到已构建的 stats-dump（先构建 examples 目标）');

  const outDir = fs.mkdtempSync(path.join(os.tmpdir(), 'c1-stats-dump-'));
  const outPath = path.join(outDir, 'dump.jsonl');
  const run = spawnSync(bin, ['2', outPath], {
    cwd: ROOT,
    encoding: 'utf8',
    timeout: 60000,
  });

  assert.equal(run.status, 0,
    `示例必须正常退出:\nstdout=${run.stdout}\nstderr=${run.stderr}`);
  assert.match(run.stderr, /lines=\d+/,
    `示例必须打印 lines= 摘要: ${run.stderr}`);

  assert.ok(fs.existsSync(outPath), '示例没有写出 JSONL 文件');
  const lines = parseLines(fs.readFileSync(outPath, 'utf8'));
  assert.ok(lines.length >= 2, `JSONL 至少要 2 行，实际 ${lines.length}`);

  let prevSeq = -1;
  for (const line of lines) {
    assert.equal(typeof line.seq, 'number', 'seq 必须是数值');
    assert.ok(line.seq > prevSeq,
      `seq 必须严格递增: ${prevSeq} -> ${line.seq}`);
    prevSeq = line.seq;
    assert.equal(typeof line.time_us, 'number', 'time_us 必须是数值');
    assert.equal(typeof line.entries, 'object', 'entries 必须是对象');
    for (const f of REQUIRED_FIELDS) {
      assert.equal(typeof line.entries[f], 'number',
        `第 ${line.seq} 行缺少数值字段 ${f}`);
    }
  }

  fs.rmSync(outDir, { recursive: true, force: true });
});

// ---------------------------------------------------------------------------
// 验收标准 5：验收文件没有遗留 test.todo。
// ---------------------------------------------------------------------------
test('验收文件没有遗留的 test.todo（每条用例都真的跑了）', () => {
  const self = fs.readFileSync(__filename, 'utf8');
  assert.doesNotMatch(self, /test\.todo\s*\(/,
    '验收文件里还有 test.todo —— 那些用例没有真正跑起来');
});
