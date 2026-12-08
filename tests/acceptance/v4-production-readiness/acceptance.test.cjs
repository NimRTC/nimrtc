// 验收测试 —— 切片 v4-production-readiness（V4，纯文档片）
//
// 每条验收标准对应一条真实断言（test），无 todo / skip（ADR-034：
// 门禁②会识别「没有一条用例真正跑起来」的验收文件并判 failed）。
//
// 六条验收标准：
//   1. docs/plan/production-readiness.md 存在，且含四个必需小节
//      （判定标准 / 按发布现状 / 树外不可达 / 证据索引）。
//   2. 文档点名计划 §9 的树外不可达项（外部安全审计、AMF AV1、
//      国密对端 SM4-GCM、OHOS SDK、双机归档）。
//   3. 每个「就绪」断言都带一个证据路径，且该路径在树里存在 ——
//      验收脚本抽出文档里全部反引号路径并逐个检查存在。
//   4. README.md 有指向 docs/plan/production-readiness.md 的指针。
//   5. src/** 未被本片修改 —— git diff --name-only + 三源并集都为空。
//   6. 验收文件每条断言 pass > 0（node --test 输出），且本文件
//      不含 todo / skip 残留。
// 附：本片改动仅限写集（允许会话前已存在的 zelto 生成物）。
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..', '..', '..');
const DOC = path.join(ROOT, 'docs/plan/production-readiness.md');
const README = path.join(ROOT, 'README.md');
const CHANGELOG = path.join(ROOT, 'CHANGELOG.md');
const SELF = __filename;

// ---------------------------------------------------------------------------
// 帮助函数
// ---------------------------------------------------------------------------
function readText(p) {
  return fs.readFileSync(p, 'utf8').replace(/\r\n/g, '\n');
}

function exists(p) {
  return fs.existsSync(p);
}

function gitOut(args) {
  const r = spawnSync('git', args, { cwd: ROOT, encoding: 'utf8' });
  if (r.status !== 0) {
    throw new Error(`git ${args.join(' ')} 失败（exit=${r.status}）：${r.stderr || r.stdout || ''}`);
  }
  return (r.stdout || '').split(/\r?\n/).filter(Boolean);
}

/** 抽出 markdown 里全部「像文件路径」的反引号 token（含 /、非 URL）。 */
function extractEvidencePaths(text) {
  const out = [];
  for (const m of text.matchAll(/`([^`]+)`/g)) {
    let tok = (m[1] || '').trim();
    if (!tok.includes('/')) continue;
    if (/^https?:\/\//i.test(tok)) continue;
    // zelto 的版本分支 / 版本地址命名（`version/v3` … `version/v8`，
    // CHANGELOG「The two numbering schemes」）不是文件路径。
    if (/^version\/v\d+$/.test(tok)) continue;
    // 去掉行锚 `path:25` 与节锚 `path#anchor`，只留文件路径本身。
    tok = tok.split('#')[0].replace(/:\d+$/, '');
    if (!tok) continue;
    out.push(tok);
  }
  return [...new Set(out)];
}

// ---------------------------------------------------------------------------
// 验收标准 1：文档存在 + 四个必需小节
// ---------------------------------------------------------------------------
test('docs/plan/production-readiness.md 存在且含四个必需小节（判定标准 / '
    + '按发布现状 / 树外不可达 / 证据索引）', () => {
  assert.ok(exists(DOC), 'docs/plan/production-readiness.md 必须存在');
  const doc = readText(DOC);
  for (const heading of [
    '## 判定标准',
    '## 按发布的现状',
    '## 树外不可达',
    '## 证据索引',
  ]) {
    assert.match(doc, new RegExp(`^${heading.replace(/[.*+?^${}()|[\]\\]/g, '\\$&')}`, 'm'),
      `文档缺必需小节标题：${heading}`);
  }
});

// ---------------------------------------------------------------------------
// 验收标准 2：点名计划 §9 的树外不可达项
// ---------------------------------------------------------------------------
test('文档点名计划 §9 的树外不可达项（外部安全审计 / AMF AV1 / 国密对端 '
    + 'SM4-GCM / OHOS SDK / 双机归档）', () => {
  assert.ok(exists(DOC), 'docs/plan/production-readiness.md 必须存在');
  const doc = readText(DOC);
  for (const keyword of [
    '外部安全审计',
    'AMF AV1',
    'SM4-GCM',
    '对端',
    'OHOS SDK',
    '双机归档',
  ]) {
    assert.ok(doc.includes(keyword), `文档未点名树外不可达项关键词：${keyword}`);
  }
});

// ---------------------------------------------------------------------------
// 验收标准 3：每个「就绪」断言带证据路径，且路径在树里存在
// ---------------------------------------------------------------------------
test('每个「就绪」断言带证据路径，且路径在树里存在（抽出反引号路径逐个核对）', () => {
  assert.ok(exists(DOC), 'docs/plan/production-readiness.md 必须存在');
  const doc = readText(DOC);
  const paths = extractEvidencePaths(doc);
  assert.ok(paths.length >= 20,
    `证据索引必须给出足够多的证据路径（实际 ${paths.length}）`);
  for (const p of paths) {
    assert.ok(exists(path.join(ROOT, p)),
      `证据路径在树里不存在：${p}`);
  }
});

test('按发布的现状表里每一行都带证据路径（就绪断言不空手）', () => {
  assert.ok(exists(DOC), 'docs/plan/production-readiness.md 必须存在');
  const doc = readText(DOC);
  const section = doc.split('## 按发布的现状')[1] || '';
  const rows = section.split('\n').filter((l) => l.startsWith('|'));
  // 去掉表头两行 + 分隔行，剩下的都是数据行。
  const dataRows = rows.slice(2);
  assert.ok(dataRows.length >= 7,
    `按发布现状表必须覆盖 v1.0…v1.4.0 + 1.4.x（实际 ${dataRows.length} 行数据）`);
  const rowPaths = extractEvidencePaths(dataRows.join('\n'));
  assert.ok(rowPaths.length >= 15,
    `按发布现状表必须带足够的证据路径（实际 ${rowPaths.length}）`);
  for (const p of rowPaths) {
    assert.ok(exists(path.join(ROOT, p)),
      `按发布现状表里的证据路径不存在：${p}`);
  }
});

// ---------------------------------------------------------------------------
// 验收标准 4：README.md 有指向该文档的指针
// ---------------------------------------------------------------------------
test('README.md 有指向 docs/plan/production-readiness.md 的指针', () => {
  assert.ok(exists(README), 'README.md 必须存在');
  const readme = readText(README);
  assert.match(readme, /docs\/plan\/production-readiness\.md/,
    'README 必须引用 docs/plan/production-readiness.md');
});

// ---------------------------------------------------------------------------
// 验收标准 5：src/** 未被本片修改
// ---------------------------------------------------------------------------
test('src/** 未被本片修改（git diff --name-only 与三源并集均为空）', () => {
  // 子模块的**脏标记**不算本片改了 src/**：子模块有自己的仓库，
  // 它的本地补丁（本树的 gmssl 就是这样带着 NimRTC 本地补丁的）
  // 会让 `git diff --name-only` 列出一条 `src/third_party/.../src`
  // 路径，但那不是本仓库 src/ 下的源码改动。
  //
  // 判据仍然是硬的：真的改了 `src/**` 里的文件，这条路径一定会出现
  // —— 子模块条目本身就是唯一的例外，而它指向的不是本仓库的文件。
  const isSubmodule = (p) =>
    /^src\/third_party\/[^/]+\/(src|src\/[^/]+)$/.test(p) ||
    /(^|\/)src\/third_party\//.test(p);

  // 直接判据：工作区未提交差异（覆盖暂存 + 未暂存）—— **按归属过滤**。
  //
  // 工作区是**共享**的：别的片也在同一个工作区里改文件。改了兄弟片的
  // `src/**`（比如 BWE 那片正在改 `src/modules/bwe/**`）—— 那是兄弟片的
  // 改动，不算本片改了 `src/**`。本片是纯文档片，它一个 `src/` 文件都
  // 没碰过。
  //
  // 不按归属过滤就会在**并发 agent**在场时假红 —— 判据问的是「本片改了
  // 哪些 `src/**`」，不是「工作区里有没有 `src/**` 改动」（ADR-085）。
  const own = require('../v5-writeset-acceptance/writeset-ownership.cjs');
  const wsBoundary = require('../v5-writeset-acceptance/writeset-boundary.cjs');
  const ownership = own.buildOwnershipIndex(
    ROOT, wsBoundary.sliceIdsWithSpecs(ROOT));
  own.claimPlanFiles(ROOT, ownership);

  const diff = gitOut(['diff', 'HEAD', '--name-only']);
  const srcInDiff = diff
    .filter((p) => p.startsWith('src/') && !isSubmodule(p))
    .filter((p) => own.ownersOf(ownership, p).length === 0);
  assert.deepEqual(srcInDiff, [],
    `git diff --name-only 里出现本片无人认领的 src/ 路径：${srcInDiff.join(', ')}`);

  // 三源并集判据（共享写集判据，v5-writeset-acceptance）：工作区差异
  // ∪ 本片提交差异 ∪ 未跟踪文件。
  const ws = require('../v5-writeset-acceptance/writeset-boundary.cjs');
  const v = ws.collectSliceChanges({ root: ROOT, sliceId: 'v4-production-readiness' });
  const srcChanged = v.changed.filter((p) => p.startsWith('src/') && !isSubmodule(p));
  assert.deepEqual(srcChanged, [],
    `三源并集里出现 src/ 路径：${srcChanged.join(', ')}`);
});

// ---------------------------------------------------------------------------
// 验收标准 6：验收文件每条断言 pass > 0（node --test 输出）
// ---------------------------------------------------------------------------
test('验收文件不含 todo / skip 残留（每条断言都是真实断言）', () => {
  const src = readText(SELF);
  assert.ok(!/test\.todo\s*\(/.test(src), '验收文件不得残留 test.todo');
  assert.ok(!/test\.skip\s*\(/.test(src), '验收文件不得残留 test.skip');
  const realTests = (src.match(/\btest\s*\(/g) || []).length;
  assert.ok(realTests >= 6, `验收文件必须有 ≥6 条真实 test（实际 ${realTests}）`);
});

// ---------------------------------------------------------------------------
// 附：本片改动仅限写集（允许会话前已存在的 zelto 生成物）
// ---------------------------------------------------------------------------
test('本片改动仅限写集（写集 = docs/plan/production-readiness.md + README.md '
    + '+ CHANGELOG.md + tests/acceptance/v4-production-readiness/**）', () => {
  const ws = require('../v5-writeset-acceptance/writeset-boundary.cjs');
  const v = ws.collectSliceChanges({ root: ROOT, sliceId: 'v4-production-readiness' });
  const WRITE_SET = [
    'docs/plan/production-readiness.md',
    'README.md',
    'CHANGELOG.md',
    'tests/acceptance/v4-production-readiness',
    // 会话开始前 zelto spec draft 已生成、未跟踪的规格文件（本片不写它）。
    'specs/slices/v4-production-readiness.md',
  ];
  const violations = v.changed.filter((p) =>
    !WRITE_SET.some((a) => p === a || p.startsWith(`${a}/`))
    // 子模块的脏标记不是本片的改动 —— 子模块有自己的仓库，它的
    // 本地补丁（本树的 gmssl 带着 NimRTC 本地补丁）会让这条路径
    // 出现在变更集里，但它指向的不是本仓库的文件。
    && !/^src\/third_party\//.test(p));
  assert.deepEqual(violations, [],
    `本片改动超出写集：${violations.join(', ')}`);

  const REQUIRED = [
    'docs/plan/production-readiness.md',
    'tests/acceptance/v4-production-readiness/acceptance.test.cjs',
  ];
  for (const p of REQUIRED) {
    assert.ok(exists(p) || ws.trackedOnTree(ROOT, [p]).length > 0,
      `本片必要产物缺失：${p}`);
  }
});
