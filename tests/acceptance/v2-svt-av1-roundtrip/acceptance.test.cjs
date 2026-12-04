// 验收测试 —— 切片 v2-svt-av1-roundtrip
//
// 本片的实质是**一个软件 AV1 往返被证明可复现**，加上**文档不再说没有它**。
// 所以验收分四类：
//
//   ① 默认构建：配置成功、svt_av1 编码行缺席注册表（B11 验收：plug-in 是
//      缺席，不是「在但不可用」）、往返用例以显式「option off」跳过记录。
//   ② 选项 ON 的构建：往返用例真实跑起来 —— 通过，或给出明确的硬件/环境
//      跳过理由；绝不报「option off」。
//   ③ 静态断言：README 删掉「没有 bundled AV1 software encoder」、SVT-AV1
//      选项默认 OFF、vendored 表补上 svt-av1；计划 §10 V2 行 CLOSED；
//      CHANGELOG 有 V2 条目；往返用例落盘且编进 CMake。
//   ④ 真实执行：跑 checker（报告 + 自检），V2 行 ok、无 STALE、exit 0。
//
// 判定标准 5（每条断言 pass > 0）由 `node --test` 自身的输出保证，这里再
// 断言一次「本文件没有遗留 test.todo」—— 一个「看起来有、其实没跑」的
// 验收文件不算验收。
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..', '..', '..');
const BUILD = path.join(ROOT, 'build');
const CHECKER = path.join(ROOT, 'tools', 'check_v14x_plan_status.py');
const README = path.join(ROOT, 'README.md');
const PLAN = path.join(ROOT, 'docs', 'plan', 'v1.4x-loss-layers-plan.md');
const CHANGELOG = path.join(ROOT, 'CHANGELOG.md');

// 往返用例在 ctest 里的名字（本片 CMakeLists 的 add_test NAME）。
const RT_CTEST = 'modules_av1_tests_test_svt_av1_roundtrip';
const HW_CTEST = 'modules_av1_tests_test_hw_backends';

// ---------------------------------------------------------------------------
// 帮助函数
// ---------------------------------------------------------------------------
function readSource(relPath) {
  const abs = path.join(ROOT, relPath);
  assert.ok(fs.existsSync(abs), `源文件不存在: ${relPath}`);
  return fs.readFileSync(abs, 'utf8').replace(/\r\n/g, '\n');
}

/** 运行 checker；返回 { status, stdout, stderr }。 */
function runChecker(args) {
  return spawnSync('python', [CHECKER, ...args],
    { cwd: ROOT, encoding: 'utf8', timeout: 180000 });
}

/** 取出报告里属于某个 item 的行。 */
function rowsFor(out, item) {
  return out
    .split('\n')
    .filter((line) => line.includes(` ${item} `) || line.includes(` ${item}   `));
}

/** 取出 markdown 里形如 `| `name` | ... |` 的一整行。 */
function tableRowFor(text, name) {
  const needle = `\`${name}\``;
  const line = text
    .split('\n')
    .find((l) => l.startsWith('|') && l.includes(needle));
  assert.ok(line, `表格里找不到 \`${name}\` 那一行`);
  return line;
}

/** 取出 **选项表** 里的那一行 —— 行首必须是 `| `name` |`，免得散文里的
 *  同名 backtick 引用抢先命中。 */
function optionRowFor(text, name) {
  const prefix = `| \`${name}\` |`;
  const line = text
    .split('\n')
    .find((l) => l.startsWith(prefix));
  assert.ok(line, `选项表里找不到 \`${name}\` 那一行（行首应为 \`${prefix}\`）`);
  return line;
}

/** 把 markdown 表格行切成单元格。 */
function cells(line) {
  return line.replace(/^\||\|$/g, '').split('|').map((s) => s.trim());
}

/** 读一个 CMakeCache 的 option 值：`NIMRTC_...:BOOL=ON` -> "ON"。 */
function cacheBool(cacheText, varName) {
  const m = cacheText.match(new RegExp(`^${varName}:(BOOL|UNINITIALIZED)=(.+)$`, 'm'));
  return m ? m[2] : null;
}

/** 跑 ctest 里的某一个具名用例（-V 带输出）。构建目录已配置时先补建目标
 *  （已是最新时是一次快速 no-op；VS 生成器的 exe 可能落在子工程目录）。 */
function runCtest(buildDir, ctestName, exeName) {
  if (fs.existsSync(path.join(buildDir, 'CMakeCache.txt'))) {
    const b = spawnSync('cmake', ['--build', buildDir, '--config', 'Debug',
      '--target', exeName], { cwd: ROOT, encoding: 'utf8', timeout: 600000 });
    assert.equal(b.status, 0,
      `补建 ${exeName} 失败:\n${b.stdout}\n${b.stderr}`);
  }
  return spawnSync('ctest', ['--test-dir', buildDir, '-C', 'Debug',
    '-R', `^${ctestName}$`, '-V', '--output-on-failure'],
    { cwd: ROOT, encoding: 'utf8', timeout: 300000 });
}

/** 根目录下所有 CMakeCache 显示 `NIMRTC_VENDORED_SVT_AV1=ON` 的构建目录。 */
function optionOnBuildDirs() {
  const dirs = [];
  for (const e of fs.readdirSync(ROOT, { withFileTypes: true })) {
    if (!e.isDirectory() || !/^build/.test(e.name) || e.name === 'build') continue;
    const cachePath = path.join(ROOT, e.name, 'CMakeCache.txt');
    if (!fs.existsSync(cachePath)) continue;
    if (cacheBool(fs.readFileSync(cachePath, 'utf8'),
        'NIMRTC_VENDORED_SVT_AV1') === 'ON') dirs.push(e.name);
  }
  return dirs;
}

// ---------------------------------------------------------------------------
// 验收标准 1：默认构建配置成功、svt_av1 编码行缺席注册表。
// 验证方式：读 build/CMakeCache.txt + 跑 test_av1_hw_backends（它在默认
// 构建下断言 svt_av1 行缺席 —— `TheSvtAv1RowIsPresentOnlyWhenTheVendoredBuildIsCompiledIn`）。
// ---------------------------------------------------------------------------
test(
  '默认构建配置成功，svt_av1 编码行缺席注册表（B11：plug-in 缺席而非不可用）',
  () => {
    const cachePath = path.join(BUILD, 'CMakeCache.txt');
    assert.ok(fs.existsSync(cachePath),
      'build/CMakeCache.txt 不存在 —— 默认构建还没有配置（先跑门禁的 '
      + '`cmake --build build --config Debug`）');
    const cache = fs.readFileSync(cachePath, 'utf8');
    assert.equal(cacheBool(cache, 'NIMRTC_VENDORED_SVT_AV1'), 'OFF',
      '默认构建的 NIMRTC_VENDORED_SVT_AV1 必须是 OFF（本片的验收 1）');
    assert.equal(cacheBool(cache, 'NIMRTC_PLUGINS_DAV1D'), 'OFF',
      '默认构建的 NIMRTC_PLUGINS_DAV1D 必须是 OFF（本片的验收 1）');

    const res = runCtest(BUILD, HW_CTEST, 'test_av1_hw_backends');
    assert.equal(res.status, 0,
      `test_av1_hw_backends 必须以 0 退出（注册表缺席断言在用例里）:\n${res.stdout}\n${res.stderr}`);
    assert.match(res.stdout, /100% tests passed/,
      `test_av1_hw_backends 必须全过:\n${res.stdout}`);
  },
);

// ---------------------------------------------------------------------------
// 验收标准 2：往返用例的记录。默认构建 = 显式「option off」跳过（这就是
// 验收 2 的「明确的跳过理由」）；选项 ON 的构建 = 真实跑起来（通过或显式
// 硬件/环境跳过），绝不报「option off」。
// 验证方式：跑 roundtrip 的 ctest，看输出里的跳过/通过措辞。
// ---------------------------------------------------------------------------
test(
  '往返用例：选项 OFF 报显式「option off」跳过，选项 ON 真实跑或显式跳过',
  () => {
    const cache = fs.readFileSync(path.join(BUILD, 'CMakeCache.txt'), 'utf8');
    const svtOn = cacheBool(cache, 'NIMRTC_VENDORED_SVT_AV1') === 'ON';
    const dav1dOn = cacheBool(cache, 'NIMRTC_PLUGINS_DAV1D') === 'ON';

    const res = runCtest(BUILD, RT_CTEST, 'test_svt_av1_roundtrip');
    assert.equal(res.status, 0,
      `roundtrip 用例必须以 0 退出:\n${res.stdout}\n${res.stderr}`);

    if (svtOn && dav1dOn) {
      // 选项 ON：往返体被编译进来，绝不能拿「option off」当跳过理由。
      assert.doesNotMatch(res.stdout, /option off/,
        `选项 ON 的构建不得报「option off」跳过:\n${res.stdout}`);
    } else {
      // 默认构建：明确的跳过理由，且该理由点名两个选项。
      assert.match(res.stdout, /option off/,
        `默认构建的 roundtrip 用例必须显式报「option off」跳过（验收 2 的跳过理由）:\n${res.stdout}`);
      assert.match(res.stdout, /NIMRTC_VENDORED_SVT_AV1/,
        `跳过理由必须点名 NIMRTC_VENDORED_SVT_AV1:\n${res.stdout}`);
    }

    // 任何额外的选项 ON 构建（build-*-on 之类的兄弟目录）也必须真实跑。
    for (const dir of optionOnBuildDirs()) {
      const r2 = runCtest(path.join(ROOT, dir), RT_CTEST, 'test_svt_av1_roundtrip');
      assert.equal(r2.status, 0,
        `${dir} 的 roundtrip 用例必须以 0 退出:\n${r2.stdout}\n${r2.stderr}`);
      assert.doesNotMatch(r2.stdout, /option off/,
        `${dir} 是选项 ON 构建，不得报「option off」跳过:\n${r2.stdout}`);
    }
  },
);

// ---------------------------------------------------------------------------
// 验收标准 3：README 不再声称「没有 bundled AV1 software encoder」；
// SVT-AV1 选项行默认 OFF；vendored 表补上 svt-av1。
// 验证方式：读 README 并断言。
// ---------------------------------------------------------------------------
test(
  'README 删除旧断言，SVT-AV1 选项默认 OFF，vendored 表有 svt-av1',
  () => {
    const readme = readSource('README.md');

    // 旧断言必须彻底消失 —— 这是本片验收 3 的核心。
    assert.doesNotMatch(readme, /no bundled AV1 software encoder/i,
      'README 不得再声称「没有 bundled AV1 software encoder」');

    const row = optionRowFor(readme, 'NIMRTC_VENDORED_SVT_AV1');
    const c = cells(row);
    const defaultCell = c[1];
    assert.match(defaultCell, /OFF/,
      `默认值单元格必须写 OFF: ${defaultCell}`);
    assert.match(defaultCell, /default/i,
      `默认值单元格必须写明这是默认值（default）: ${defaultCell}`);
    assert.doesNotMatch(defaultCell, /\bON\b/i,
      `默认值单元格不得出现 ON: ${defaultCell}`);

    // vendored 表（`| \`svt-av1\` | ... |`）里有一行，说它是 encoder。
    const vendoredRow = tableRowFor(readme, 'svt-av1');
    assert.match(vendoredRow, /encoder/i,
      `vendored 表的 svt-av1 行必须点明它是软件 encoder: ${vendoredRow.trim()}`);
  },
);

// ---------------------------------------------------------------------------
// 验收标准 4：checker 报告无 STALE、V2 行 ok、`--self-test` exit 0。
// 验证方式：跑两个命令并断言输出。
// ---------------------------------------------------------------------------
test(
  'checker 报告无 STALE、V2 行 ok、--self-test exit 0',
  () => {
    const report = runChecker([]);
    assert.equal(report.status, 0,
      `checker 报告应以 0 退出:\n${report.stdout}\n${report.stderr}`);
    assert.doesNotMatch(report.stdout, /STALE/,
      `checker 报告里有 STALE 行:\n${report.stdout}`);

    const v2Rows = rowsFor(report.stdout, 'V2');
    assert.ok(v2Rows.length > 0,
      `报告里没有 V2 行:\n${report.stdout}`);
    for (const row of v2Rows) {
      assert.match(row, /\bok\b/,
        `V2 行不是 ok: ${row.trim()}`);
    }

    const st = runChecker(['--self-test']);
    assert.equal(st.status, 0,
      `--self-test 未通过:\n${st.stdout}\n${st.stderr}`);
    assert.match(st.stdout, /PASS/,
      `--self-test 必须明确输出 PASS:\n${st.stdout}`);
  },
);

// ---------------------------------------------------------------------------
// 验收标准 5：往返用例落盘且编进 CMake；计划 §10 V2 标 CLOSED；
// CHANGELOG 有 V2 条目。
// 验证方式：grep 三个文件。
// ---------------------------------------------------------------------------
test(
  '往返用例落盘并编进 CMake，计划 §10 V2 标 CLOSED，CHANGELOG 有 V2 条目',
  () => {
    const src = readSource('src/modules/av1/tests/test_svt_av1_roundtrip.cpp');
    assert.match(src, /SvtAv1Roundtrip/,
      '往返用例文件里必须有 SvtAv1Roundtrip 测试');
    assert.match(src, /GTEST_SKIP/,
      '往返用例必须带 GTEST_SKIP（选项 OFF 时给出明确跳过理由）');
    assert.match(src, /make_svt_av1_encoder|svt_av1_encoder_backend/,
      '往返用例必须指向 SVT-AV1 编码后端');

    const cmake = readSource('src/modules/av1/tests/CMakeLists.txt');
    assert.match(cmake, /add_executable\(test_svt_av1_roundtrip/,
      'CMakeLists 必须把 test_svt_av1_roundtrip 编进构建');

    const plan = readSource('docs/plan/v1.4x-loss-layers-plan.md');
    const v2Row = plan.split('\n').find((l) => /^\|\s*V2\s*\|/.test(l));
    assert.ok(v2Row,
      '计划 §10 的验证表里没有 V2 行');
    assert.match(v2Row, /CLOSED/,
      `计划 §10 的 V2 行必须标 CLOSED: ${v2Row.trim()}`);

    const changelog = readSource('CHANGELOG.md');
    const entry = changelog
      .split('\n\n')
      .find((p) => p.includes('v2-svt-av1-roundtrip')
        && p.includes('NIMRTC_VENDORED_SVT_AV1'));
    assert.ok(entry,
      'CHANGELOG 的 Unreleased 段里没有 v2-svt-av1-roundtrip 的条目');
    assert.match(entry, /OFF/,
      'CHANGELOG 的 V2 条目必须写明默认 OFF');
    assert.match(entry, /dav1d/,
      'CHANGELOG 的 V2 条目必须点名 dav1d（往返的另一半）');
  },
);

// ---------------------------------------------------------------------------
// 判定标准 5：每条断言 `pass > 0`。
// 验证方式：`node --test` 输出。
// ---------------------------------------------------------------------------
test(
  '验收文件没有遗留的 test.todo（每条用例都真的跑了）',
  () => {
    const self = fs.readFileSync(__filename, 'utf8');
    assert.doesNotMatch(self, /test\.todo\s*\(/,
      '验收文件里还有 test.todo —— 那些用例没有真正跑起来');
    const declared = (self.match(/^test\(\s*$/gm) || []).length
      + (self.match(/^test\(/gm) || []).length;
    assert.ok(declared >= 6,
      `验收文件登记的用例数（${declared}）少于预期的 6 条`);
  },
);
