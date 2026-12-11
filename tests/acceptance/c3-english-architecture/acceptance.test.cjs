// 验收测试 —— 切片 c3-english-architecture
//
// 本片的实质是**一份英文深潜文档存在且不冒充真相源**：层级模型、插件接缝、
// 数据路径三部分齐备，指向中文权威文档，README 指向它。
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..', '..', '..');
const DOC = path.join(ROOT, 'docs', 'en', 'architecture.md');

function read(abs) {
  assert.ok(fs.existsSync(abs), `文件不存在: ${abs}`);
  return fs.readFileSync(abs, 'utf8').replace(/\r\n/g, '\n');
}

// ---------------------------------------------------------------------------
// 验收标准 1：英文文档存在，且声明中文为权威（ADR-012）。
// ---------------------------------------------------------------------------
test('docs/en/architecture.md 存在并声明中文文档是权威', () => {
  const doc = read(DOC);
  assert.match(doc, /docs\/zh\/architecture\.md/,
    '英文文档必须指向中文权威文档');
  assert.match(doc, /canonical/i,
    '必须明说中文文档是 canonical（ADR-012）');
  assert.match(doc, /ADR-012/,
    '必须引用 ADR-012 说明双语布局决策');
});

// ---------------------------------------------------------------------------
// 验收标准 2：三块核心内容齐备（层级模型 / 插件接缝 / 数据路径）。
// ---------------------------------------------------------------------------
test('英文文档覆盖层级模型、插件接缝与数据路径', () => {
  const doc = read(DOC);
  assert.match(doc, /^## The rules/m, '缺少分层规则一节');
  assert.match(doc, /^## The plugin seam/m, '缺少插件接缝一节');
  assert.match(doc, /^## The data path/m, '缺少数据路径一节');
  for (const layer of ['L3', 'L2', 'L1', 'L0']) {
    assert.ok(doc.includes(layer), `层级模型缺少 ${layer}`);
  }
  assert.match(doc, /stats_snapshot\(\)/,
    '数据路径必须提到 stats_snapshot()（观测面是数据路径的一部分）');
});

// ---------------------------------------------------------------------------
// 验收标准 3：README 指向英文文档。
// ---------------------------------------------------------------------------
test('README 链接到 docs/en/architecture.md', () => {
  const readme = read(path.join(ROOT, 'README.md'));
  assert.match(readme, /docs\/en\/architecture\.md/,
    'README 必须链接英文深潜文档');
});

// ---------------------------------------------------------------------------
// 验收标准 4：英文文档不得宣称已实现能力清单（它只做导航，不复制全部内容）。
// ---------------------------------------------------------------------------
test('英文文档保持导航性篇幅，不复制中文全文', () => {
  const doc = read(DOC);
  const lines = doc.split('\n').length;
  assert.ok(lines < 200,
    `英文文档应保持导航性篇幅（< 200 行），实际 ${lines} 行 —— 全文翻译不是本片目标`);
});

// ---------------------------------------------------------------------------
// 验收标准 5：没有遗留 test.todo。
// ---------------------------------------------------------------------------
test('验收文件没有遗留的 test.todo', () => {
  const self = fs.readFileSync(__filename, 'utf8');
  assert.doesNotMatch(self, /test\.todo\s*\(/);
});
