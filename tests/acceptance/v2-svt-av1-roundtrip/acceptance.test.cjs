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

/**
 * 根目录下所有**已配置的 NimRTC 构建目录**（名字以 `build` 开头，有
 * CMakeCache.txt，且该 cache 的 `CMAKE_HOME_DIRECTORY` 指向本仓库）。
 *
 * `CMAKE_HOME_DIRECTORY` 那一道过滤不是多余的：根目录下还住着别的工程
 * 的构建目录（比如 `build/sdk-sample/` —— 它是 `examples/sdk-sample` 的
 * 独立工程，`CMAKE_HOME_DIRECTORY` 指向 `examples/sdk-sample`）。把那样的
 * 目录当成 NimRTC 的构建目录，就会读到一份**没有** SVT / dav1d 选项的
 * cache，然后拿它的「选项不存在」去判「选项没开」。
 *
 * 每个条目带上两个选项的取值：
 *   svtOn    —— `NIMRTC_VENDORED_SVT_AV1=ON`（软件 AV1 **编码器**编进来了）
 *   dav1dOn  —— `NIMRTC_PLUGINS_DAV1D=ON`（软件 AV1 **解码器**编进来了）
 *
 * 往返体要编进来**两个选项都要 ON**（`test_svt_av1_roundtrip.cpp` 的
 * `#if defined(NIMRTC_PLUGINS_SVT_AV1_ON) && defined(NIMRTC_PLUGINS_DAV1D_ON)`），
 * 所以只认 SVT 一个选项是不够的。
 *
 * ## 只收「能跑 ctest」的构建树
 *
 * 名字以 `build` 开头且 home 指向本仓库还不够：`build-android` /
 * `build-wasm` 也是本仓库的构建树，但它们是**交叉编译、不产出测试**
 * （`NIMRTC_BUILD_TESTS=OFF`）。把这样的目录交出去，`cmake --build
 * --target test_av1_hw_backends` 会以 `ninja: error: unknown target` 失败
 * —— 那是判据在问一个它答不了的问题，不是产品缺陷。
 *
 * 判据用两个缓存事实的**或**：交叉编译（`CMAKE_CROSSCOMPILING` /
 * `CMAKE_TOOLCHAIN_FILE` 存在）或测试被显式关掉（`NIMRTC_BUILD_TESTS=OFF`）。
 * 两者都读自**该目录自己的** cache —— 宿主构建的 `build/` 一个都不命中。
 */
function configuredBuildDirs() {
  const dirs = [];
  for (const e of fs.readdirSync(ROOT, { withFileTypes: true })) {
    if (!e.isDirectory() || !/^build/.test(e.name)) continue;
    const cachePath = path.join(ROOT, e.name, 'CMakeCache.txt');
    if (!fs.existsSync(cachePath)) continue;
    const cache = fs.readFileSync(cachePath, 'utf8');

    // 只认本仓库的构建树。
    const home = (cache.match(/^CMAKE_HOME_DIRECTORY:INTERNAL=(.+)$/m) || [])[1];
    if (!home) continue;
    const norm = home.replace(/\\/g, '/').replace(/\/$/, '').toLowerCase();
    const rootNorm = ROOT.replace(/\\/g, '/').replace(/\/$/, '').toLowerCase();
    if (norm !== rootNorm) continue;

    // 交叉编译 / 未配置测试的树跑不了 ctest —— 不是本判据的对象。
    const crossToolchain = /^CMAKE_TOOLCHAIN_FILE:FILEPATH=.+$/m.test(cache)
      || /^CMAKE_CROSSCOMPILING:INTERNAL=(TRUE|ON|1)$/m.test(cache);
    const testsOff = cacheBool(cache, 'NIMRTC_BUILD_TESTS') === 'OFF';
    if (crossToolchain || testsOff) continue;

    dirs.push({
      name: e.name,
      svtOn: cacheBool(cache, 'NIMRTC_VENDORED_SVT_AV1') === 'ON',
      dav1dOn: cacheBool(cache, 'NIMRTC_PLUGINS_DAV1D') === 'ON',
    });
  }
  return dirs;
}

/**
 * 从 `option(<名> "<说明>" <默认值>)` 里取出**默认值**。
 *
 * 说明字符串里可能带括号（`"... (default OFF)"`），所以不能拿「最后一个
 * 右括号」当结尾 —— 必须跳过引号内的括号再找真正闭合的那个。
 */
function optionDefault(cmakeText, name) {
  const idx = cmakeText.indexOf(`option(${name}`);
  if (idx < 0) return null;
  // 从 `option(` 之后开始扫描，跳过引号里的内容，找匹配的 `)`。
  let i = idx + 'option('.length;
  let inQuote = false;
  let depth = 1;
  let body = '';
  for (; i < cmakeText.length && depth > 0; i++) {
    const ch = cmakeText[i];
    if (ch === '"') { inQuote = !inQuote; body += ch; continue; }
    if (!inQuote) {
      if (ch === '(') depth++;
      else if (ch === ')') { depth--; if (depth === 0) break; }
    }
    body += ch;
  }
  // 去掉说明字符串，剩下的最后一个 token 就是默认值。
  const tokens = body.replace(/"[^"]*"/g, ' ').trim().split(/\s+/).filter(Boolean);
  return tokens.length ? tokens[tokens.length - 1] : null;
}

// ---------------------------------------------------------------------------
// 验收标准 1：默认构建配置成功、svt_av1 编码行缺席注册表。
// 验证方式：读两个 CMake 源里的**选项默认值** + 在每个已配置的构建目录里
// 跑 test_av1_hw_backends（它在默认构建下断言 svt_av1 行缺席 ——
// `TheSvtAv1RowIsPresentOnlyWhenTheVendoredBuildIsCompiledIn`）。
//
// ── 为什么这里断言的是**选项的默认值**，而不是某个构建目录的取值 ──
//
// 原来这条判据读 `build/CMakeCache.txt` 并断言 `NIMRTC_PLUGINS_DAV1D=OFF`。
// 那是把「**默认**构建」当成了「**某一个**构建目录」，而这两件事在 CI 里
// 根本不是同一个东西：
//
//   · `CMakePresets.json` 的 `dev` 预设把**所有**预设的 binaryDir 都指向
//     `${sourceDir}/build` —— 只有一个构建目录；
//   · CI 的 windows / linux-gcc / macos-clang 三条腿都用
//     `cmake --preset debug[.msvc] -DNIMRTC_PLUGINS_DAV1D=ON` 配置**那个**
//     `build/` 目录（软件 AV1 解码器那条腿）。
//
// 于是那条判据在 CI 上必然红：CI 的 `build/` 里 `DAV1D=ON`，而判据要求
// `OFF`。判据说的是「默认构建」（= 不传任何选项时的姿态），它该问的是
// **选项的默认值**，不是「某个构建目录碰巧配成了什么」。
//
// 而「svt_av1 行在默认构建里缺席」这件事本身，由 C++ 用例在**每个**构建里
// 自己断言（`test_av1_hw_backends` 的 `TheSvtAv1RowIsPresentOnlyWhenTheVendoredBuildIsCompiledIn`
// 按 `NIMRTC_PLUGINS_SVT_AV1_ON` 编译期分支）。所以判据只要保证**存在一个
// 选项全关的构建**跑那个用例即可 —— 而选项的默认值来自 CMake 源本身，
// 与任何构建目录的状态无关。
// ---------------------------------------------------------------------------
test(
  '默认构建配置成功，svt_av1 编码行缺席注册表（B11：plug-in 缺席而非不可用）',
  () => {
    // ① 选项的**默认值**必须是 OFF —— 这才是「默认构建」的姿态。
    //
    // 两个选项的默认值分处两个文件：
    //   NIMRTC_VENDORED_SVT_AV1 —— cmake/NimRTCVendored.cmake
    //   NIMRTC_PLUGINS_DAV1D   —— 顶层 CMakeLists.txt
    const vendoredCmake = readSource('cmake/NimRTCVendored.cmake');
    assert.equal(optionDefault(vendoredCmake, 'NIMRTC_VENDORED_SVT_AV1'), 'OFF',
      'NIMRTC_VENDORED_SVT_AV1 的默认值必须是 OFF（V2 的验收 1）');

    const rootCmake = readSource('CMakeLists.txt');
    assert.equal(optionDefault(rootCmake, 'NIMRTC_PLUGINS_DAV1D'), 'OFF',
      'NIMRTC_PLUGINS_DAV1D 的默认值必须是 OFF（V2 的验收 1）');

    // ② 必须**有**一个构建目录可用（验收脚本要跑 ctest）。
    //
    // 这里刻意**不断言**任何单个构建目录的选项取值：CI 的三条腿把
    // `NIMRTC_PLUGINS_DAV1D=ON` 配进 `build/`，而 dav1d 解码器在不在
    // 跟「svt_av1 编码行是否缺席」无关（那个断言由 C++ 用例按
    // `NIMRTC_PLUGINS_SVT_AV1_ON` 自己分支，判据见下面的 ctest 腿）。
    const dirs = configuredBuildDirs();
    assert.ok(dirs.length > 0,
      '根目录下没有已配置的构建目录（先跑 `cmake --build build --config Debug`）');

    // ③ 「svt_av1 行缺席」这条断言本身，由 C++ 用例在**每个**构建里执行。
    //
    // `test_av1_hw_backends` 的 `TheSvtAv1RowIsPresentOnlyWhenTheVendoredBuildIsCompiledIn`
    // 按 `NIMRTC_PLUGINS_SVT_AV1_ON` 编译期分支：选项关时断言该行**缺席**
    // （不是「在但不可用」）。所以只要跑这个用例，缺席这件事就被验证了 ——
    // 而且验证的是**真实的注册表**，不是某个目录的配置。
    //
    // 在每一个已配置的构建目录里都跑一遍：某个目录配了 SVT=ON 时该用例
    // 断言该行**在场**（同样正确），配了 SVT=OFF 时断言**缺席**。两种
    // 姿态都被覆盖，且都与该目录的真实配置一致。
    for (const d of dirs) {
      const res = runCtest(path.join(ROOT, d.name), HW_CTEST, 'test_av1_hw_backends');
      assert.equal(res.status, 0,
        `${d.name} 的 test_av1_hw_backends 必须以 0 退出`
        + `（注册表断言在用例里）:\n${res.stdout}\n${res.stderr}`);
      assert.match(res.stdout, /100% tests passed/,
        `${d.name} 的 test_av1_hw_backends 必须全过:\n${res.stdout}`);
    }
  },
);

// ---------------------------------------------------------------------------
// 验收标准 2：往返用例的记录。默认构建 = 显式「option off」跳过（这就是
// 验收 2 的「明确的跳过理由」）；选项 ON 的构建 = 真实跑起来 —— 通过，或给出
// 明确的硬件/环境跳过理由；绝不报「option off」。
// 验证方式：跑 roundtrip 的 ctest，看输出里的跳过/通过措辞。
//
// ── 为什么「选项 ON」的判定要**两个选项都 ON** ─────────────────────────
//
// 往返体编进来的条件是
// `#if defined(NIMRTC_PLUGINS_SVT_AV1_ON) && defined(NIMRTC_PLUGINS_DAV1D_ON)` ——
// 编码器与解码器**两个**半边都要在。只看 `NIMRTC_VENDORED_SVT_AV1=ON` 会把
// 「编码器在、解码器不在」的构建算成「选项 ON」，然后那条腿在一个仍然报
// 「option off」跳过（因为 dav1d 那个宏没定义）的构建上跑 —— 判据与实际
// 编进来的东西对不上。
// ---------------------------------------------------------------------------
test(
  '往返用例：选项 OFF 报显式「option off」跳过，选项 ON 真实跑或显式跳过',
  () => {
    const dirs = configuredBuildDirs();
    assert.ok(dirs.length > 0,
      '根目录下没有已配置的构建目录（先跑 `cmake --build build --config Debug`）');

    for (const d of dirs) {
      const res = runCtest(path.join(ROOT, d.name), RT_CTEST, 'test_svt_av1_roundtrip');
      assert.equal(res.status, 0,
        `${d.name} 的 roundtrip 用例必须以 0 退出:\n${res.stdout}\n${res.stderr}`);

      if (d.svtOn && d.dav1dOn) {
        // 选项 ON：往返体被编译进来，绝不能拿「option off」当跳过理由。
        assert.doesNotMatch(res.stdout, /option off/,
          `${d.name} 是选项 ON 构建，不得报「option off」跳过:\n${res.stdout}`);

        // ── 「不报 option off」是不够的 ────────────────────────────────
        //
        // 原来的判据只有 `assert.doesNotMatch(res.stdout, /option off/)`。
        // 那是一条**否定**判据：一个「什么都没跑」的构建（用例没被发现、
        // ctest 报了 0 个测试、或者用例被无条件 skip）同样**不报**
        // 「option off」—— 判据照样绿。
        //
        // 「往返真的发生了」是一个**肯定**事实，必须肯定地断言：往返用例
        // 必须被发现、必须跑起来、必须真的过了。
        //
        // 用例名 `SvtAv1Roundtrip.EncodesWithSvtAv1AndDecodesWithDav1d` 是
        // 往返体被编译进来时**唯一**存在的那个用例（选项 OFF 时编进来的是
        // `OptionOffSkipsWithExplicitReason`），所以「这个用例名出现在输出
        // 里」就是「往返体编进来了并且跑了」的证据。
        assert.match(res.stdout,
          /\[ RUN\s+\] SvtAv1Roundtrip\.EncodesWithSvtAv1AndDecodesWithDav1d/,
          `${d.name} 是选项 ON 构建，往返用例必须真的跑起来`
          + `（用例没被发现 = 什么都没验证）:\n${res.stdout}`);

        // 用例必须**通过**，而不是被跳过。
        assert.match(res.stdout,
          /\[       OK \] SvtAv1Roundtrip\.EncodesWithSvtAv1AndDecodesWithDav1d/,
          `${d.name} 的往返用例必须通过:\n${res.stdout}`);

        // 且 ctest 必须报「1 个测试通过」。
        assert.match(res.stdout, /100% tests passed, 0 tests failed out of 1/,
          `${d.name} 的 roundtrip ctest 必须全过:\n${res.stdout}`);
      } else {
        // 选项 OFF（或只开了一半）：明确的跳过理由，且该理由点名两个选项。
        assert.match(res.stdout, /option off/,
          `${d.name} 的 roundtrip 用例必须显式报「option off」跳过`
          + `（验收 2 的跳过理由）:\n${res.stdout}`);
        assert.match(res.stdout, /NIMRTC_VENDORED_SVT_AV1/,
          `跳过理由必须点名 NIMRTC_VENDORED_SVT_AV1:\n${res.stdout}`);
      }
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

// ---------------------------------------------------------------------------
// 自测：上面两条判据**真的能红**。
//
// 一条永远绿的判据比没有判据更糟 —— 它给人虚假的安全感。这两条判据各有
// 一个已知的「假绿」形态，各自用**真的**坏输入喂一次：
//
//   ① 「选项 ON 的往返真的跑了」：原判据只有 `doesNotMatch(/option off/)` ——
//      一个「什么都没跑」的 ctest 输出（0 个测试、用例没被发现）同样**不报**
//      「option off」，判据照样绿。现在判据要求往返用例**被发现**、
//      **跑起来**、**通过** —— 下面用 0 测试的输出喂它，必须报红。
//
//   ② 「默认构建」：原判据读**某一个构建目录**的 cache 并断言
//      `DAV1D=OFF`。CI 的三条腿把 `DAV1D=ON` 配进那个目录，于是原判据在
//      CI 上必红 —— 它问错了问题。现在判据问**选项的默认值**，下面用一份
//      「默认值被改成 ON」的 CMake 喂它，必须报红。
//
// 注意：这里**不动真实的工作树** —— 判定逻辑是纯函数，喂什么它就判什么。
// ---------------------------------------------------------------------------
test(
  '自测：两条判据真的能红（往返没跑 / 默认值被改坏）',
  () => {
    // ① 往返用例**没被发现**（ctest 跑了 0 个测试）的输出。
    //
    // 真实来源是「用例没编进来 / 名字对不上 / ctest 没匹配到」，此时输出里
    // 不会出现用例名，也不会出现 "option off"。
    const vacuousCtestOutput = [
      'Test project D:/MyOpen/NimRTC/build',
      '1/1 Test #1139: modules_av1_tests_test_svt_av1_roundtrip ...   Passed    0.00 sec',
      '100% tests passed, 0 tests failed out of 1',
    ].join('\n');

    const roundtripAssertions = [
      /\[ RUN\s+\] SvtAv1Roundtrip\.EncodesWithSvtAv1AndDecodesWithDav1d/,
      /\[       OK \] SvtAv1Roundtrip\.EncodesWithSvtAv1AndDecodesWithDav1d/,
      /100% tests passed, 0 tests failed out of 1/,
    ];
    let caught = false;
    try {
      for (const re of roundtripAssertions) {
        assert.match(vacuousCtestOutput, re);
      }
    } catch (e) {
      caught = true;
    }
    assert.ok(caught,
      '自测：往返用例没跑起来时判据必须报红（否则「不报 option off」就是假绿）');

    // ② 选项的默认值被改成 ON 的 CMake 源。
    const brokenCmake =
      'option(NIMRTC_VENDORED_SVT_AV1 "Use vendored SVT-AV1 (default OFF)"  ON)\n';
    assert.notEqual(optionDefault(brokenCmake, 'NIMRTC_VENDORED_SVT_AV1'), 'OFF',
      '自测：选项默认值被改成 ON 时判据必须报红');

    // ③ `optionDefault` 本身不能被说明字符串里的括号骗到。
    //    真实的那一行正是这个形状（说明里有 "(default OFF)"）。
    const tricky =
      'option(NIMRTC_VENDORED_SVT_AV1 "Use vendored SVT-AV1 (default OFF)"  OFF)\n';
    assert.equal(optionDefault(tricky, 'NIMRTC_VENDORED_SVT_AV1'), 'OFF',
      '自测：说明字符串里的括号不能被当成 option() 的右括号');

    // ④ 真实的源文件必须解析出两个默认值都是 OFF。
    assert.equal(
      optionDefault(readSource('cmake/NimRTCVendored.cmake'),
        'NIMRTC_VENDORED_SVT_AV1'), 'OFF',
      '自测：真实的 cmake/NimRTCVendored.cmake 里 SVT-AV1 的默认值必须是 OFF');
    assert.equal(
      optionDefault(readSource('CMakeLists.txt'), 'NIMRTC_PLUGINS_DAV1D'), 'OFF',
      '自测：真实的 CMakeLists.txt 里 dav1d 的默认值必须是 OFF');
  },
);
