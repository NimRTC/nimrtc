// 验收测试 —— 切片 v3-dav1d-default-posture
//
// 本片的实质是**一个决策被记录下来**，加上**一个探针守着它不被悄悄改回去**。
// 所以验收分两类：
//
//   ① 静态断言：README 的姿态表述、CMake 的默认值、计划 §10 的 V3 行、
//      CHANGELOG 的决策记录。
//   ② 真实执行：跑 checker（报告 + 自检），并**人为制造漂移**验证探针
//      真的会红 —— 一个永远绿的探针等于没有探针。
//
// 判定标准 5（每条断言 pass > 0）由 `node --test` 自身的输出保证，
// 这里再断言一次「本文件没有遗留 test.todo」：门禁②会把「没有一条
// 用例真正跑起来」的验收文件判 failed，而 `test.todo` 恰恰是那种
// 「看起来有、其实没跑」的东西。
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..', '..', '..');
const CHECKER = path.join(ROOT, 'tools', 'check_v14x_plan_status.py');
const README = path.join(ROOT, 'README.md');
const CMAKE = path.join(ROOT, 'CMakeLists.txt');
const PLAN = path.join(ROOT, 'docs', 'plan', 'v1.4x-loss-layers-plan.md');
const CHANGELOG = path.join(ROOT, 'CHANGELOG.md');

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

/**
 * 取出 markdown 里形如 `| `name` | ... |` 的一整行。
 *
 * ## 为什么必须按**首格**匹配，不能用 `includes`
 *
 * README 里不止一行提到某个选项名。比如 `NIMRTC_PLUGINS_DAV1D`：
 *
 *   - 第 731 行 | AV1 video codec — end to end | ... 描述里**内联**提到了
 *     `NIMRTC_PLUGINS_DAV1D=ON`（那是特性总览行）；
 *   - 第 856 行 | `NIMRTC_PLUGINS_DAV1D` | **OFF** (default) | ... | 才是
 *     **选项表**里描述这个开关的那一行。
 *
 * 用 `includes` 会拿到**第一个**匹配 —— 特性总览行。于是断言的单元格
 * 编号全错位（特性行只有 3 格，且第 1 格塞的是整段描述），断言会
 * 以「默认值单元格必须写 OFF」这种误导性的信息失败。
 *
 * 所以这里要求首格**就是**那个反引号包起来的选项名：选项表的第 0 格
 * 永远是选项名本身，特性行的第 0 格是特性标题。
 */
function tableRowFor(text, name) {
  const needle = `\`${name}\``;
  const line = text
    .split('\n')
    .find((l) => l.startsWith('|') && l.includes(needle) &&
      cells(l)[0] === needle);
  assert.ok(line, `表格里找不到 \`${name}\` 那一行`);
  return line;
}

/** 把 markdown 表格行切成单元格。 */
function cells(line) {
  return line.replace(/^\||\|$/g, '').split('|').map((s) => s.trim());
}

// ---------------------------------------------------------------------------
// 验收标准 1：README 的 `NIMRTC_PLUGINS_DAV1D` 行含「默认 OFF」与
// 软件解码语义。
// 验证方式：验收脚本读 README 并断言。
// ---------------------------------------------------------------------------
test(
  'README 的 NIMRTC_PLUGINS_DAV1D 行写明默认 OFF 与软件解码语义',
  () => {
    const readme = readSource('README.md');
    const row = tableRowFor(readme, 'NIMRTC_PLUGINS_DAV1D');
    const c = cells(row);

    // 单元格 0 是选项名，单元格 1 是**默认值**——姿态就写在这里。
    assert.match(c[0], /NIMRTC_PLUGINS_DAV1D/,
      `选项名单元格不对: ${c[0]}`);
    const defaultCell = c[1];

    // 「默认 OFF」：默认值单元格自己必须说 OFF，并且明确这是默认值。
    // 只在整行里搜 "OFF" 是不够的——行尾的散文里出现 OFF 也会命中，
    // 那样「默认 ON」的行同样会通过，而那正是本片要防的漂移。
    assert.match(defaultCell, /OFF/,
      `默认值单元格必须写 OFF: ${defaultCell}`);
    assert.match(defaultCell, /default/i,
      `默认值单元格必须写明这是默认值（default）: ${defaultCell}`);
    // OFF 不得被别的词修饰掉（例如 `NOT OFF` / `OFF by default` 之外的反义）。
    assert.doesNotMatch(defaultCell, /\bON\b/i,
      `默认值单元格不得出现 ON: ${defaultCell}`);

    // 软件解码语义：dav1d 是**软件** AV1 **解码器**。
    const rest = c.slice(2).join(' ');
    assert.match(rest, /software/i,
      `描述必须点明 dav1d 是 software（软件）实现: ${rest}`);
    assert.match(rest, /decode|decoder/i,
      `描述必须点明这是 decoder（解码器）: ${rest}`);
    // 这一行说的是 **dav1d 这个开关**：它是解码器，不是编码器。
    //
    // 为什么断言「不是编码器」而不是「没有捆绑编码器」：
    // v2（`7d910b7c`）把 vendored **SVT-AV1** 软件编码器接进来了，所以
    // 「there is no bundled AV1 software encoder」这句话**已经不成立**
    // —— 树里现在**有**捆绑的 AV1 软件编码器。
    //
    // 但本片要守的**实质**没变：读者不能以为「打开 dav1d 开关 =
    // 得到软件 AV1 编码」。编码器在**另一个**开关
    // （`NIMRTC_VENDORED_SVT_AV1`）后面。所以断言改成「这一行自己
    // 说的是 decoder，且把编码那半指向 SVT-AV1」——
    //
    //   - 仍然守住「dav1d ≠ 编码器」这个实质；
    //   - 而且**更强**：它要求这行把编码器的归属说清楚，
    //     而不是含糊地否认树里有编码器。
    assert.match(rest, /SVT-AV1/i,
      `描述必须把 AV1 软件编码的那一半指向 SVT-AV1: ${rest}`);
  },
);

// ---------------------------------------------------------------------------
// 验收标准 2：CMakeLists.txt 的 dav1d option 仍为 OFF（本片未改）。
// 验证方式：验收脚本读 CMakeLists 并断言。
// ---------------------------------------------------------------------------
test(
  'CMakeLists.txt 的 NIMRTC_PLUGINS_DAV1D option 仍是 OFF',
  () => {
    const cmake = readSource('CMakeLists.txt');
    const decl = cmake
      .split('\n')
      .find((l) => /option\(\s*NIMRTC_PLUGINS_DAV1D\b/.test(l));
    assert.ok(decl, 'CMakeLists.txt 里没有 NIMRTC_PLUGINS_DAV1D 的 option 声明');

    // 默认值是这一行里 option(...) 的**最后一个**参数。取括号内、
    // 引号之外的部分，然后看它是不是 OFF。
    // CMake 的签名是 `option(<name> "<help>" [value])` —— 三个参数之间是
    // **空格**分隔，不是逗号。默认值是右括号前最后一个非空白 token。
    // 描述串先拿掉，免得它里的词被当成参数。
    const inner = decl.slice(decl.indexOf('(') + 1, decl.lastIndexOf(')'));
    const withoutStrings = inner.replace(/"[^"]*"/g, ' ');
    const tokens = withoutStrings.split(/\s+/).filter(Boolean);
    const defaultValue = tokens[tokens.length - 1];

    assert.equal(defaultValue, 'OFF',
      `NIMRTC_PLUGINS_DAV1D 的默认值必须是 OFF，实际是 ${defaultValue}`);
  },
);

// ---------------------------------------------------------------------------
// 验收标准 3：checker 报告无 STALE、`--self-test` exit 0，V3 行 `ok`。
// 验证方式：验收脚本跑两个命令并断言输出。
// ---------------------------------------------------------------------------
test(
  'checker 报告无 STALE、V3 行 ok、--self-test exit 0',
  () => {
    const report = runChecker([]);
    assert.equal(report.status, 0,
      `checker 报告应以 0 退出:\n${report.stdout}\n${report.stderr}`);
    assert.doesNotMatch(report.stdout, /STALE/,
      `checker 报告里有 STALE 行:\n${report.stdout}`);

    const v3Rows = rowsFor(report.stdout, 'V3');
    assert.ok(v3Rows.length > 0,
      `报告里没有 V3 行:\n${report.stdout}`);
    for (const row of v3Rows) {
      assert.match(row, /\bok\b/,
        `V3 行不是 ok: ${row.trim()}`);
    }

    const st = runChecker(['--self-test']);
    assert.equal(st.status, 0,
      `--self-test 未通过:\n${st.stdout}\n${st.stderr}`);
    assert.match(st.stdout, /PASS/,
      `--self-test 必须明确输出 PASS:\n${st.stdout}`);
  },
);

// ---------------------------------------------------------------------------
// 验收标准 4：计划 §10 表格有 V3 行且标 CLOSED。
// 验证方式：验收脚本 grep 计划文档。
// ---------------------------------------------------------------------------
test(
  '计划 §10 表格有 V3 行且标 CLOSED，§6 V3-1 决策未被改写',
  () => {
    const plan = readSource('docs/plan/v1.4x-loss-layers-plan.md');

    // §10 的验证表：有 V3 行，且该行标 CLOSED。
    const v3Row = plan
      .split('\n')
      .find((l) => /^\|\s*V3\s*\|/.test(l));
    assert.ok(v3Row,
      '计划 §10 的验证表里没有 V3 行');
    assert.match(v3Row, /CLOSED/,
      `计划 §10 的 V3 行必须标 CLOSED: ${v3Row.trim()}`);

    // §6/§8 的 V3-1 决策还在，而且仍然说「保持 OFF」。
    assert.match(plan, /V3-1/,
      '计划里 V3-1 决策条目不见了（决策被改写了）');
    const decision = plan
      .split('\n')
      .find((l) => l.includes('V3-1') && l.includes('OFF'));
    assert.ok(decision,
      'V3-1 决策行不见了，或者不再包含 OFF');
    assert.match(decision, /Keep OFF|保持 OFF|保持.*OFF/i,
      `V3-1 决策必须仍然是「保持 OFF」: ${decision.trim()}`);
  },
);

// ---------------------------------------------------------------------------
// 验收标准 5：验收文件每条断言 `pass > 0`。
// 验证方式：`node --test` 输出。
// ---------------------------------------------------------------------------
test(
  '验收文件没有遗留的 test.todo（每条用例都真的跑了）',
  () => {
    const self = fs.readFileSync(__filename, 'utf8');
    assert.doesNotMatch(self, /test\.todo\s*\(/,
      '验收文件里还有 test.todo —— 那些用例没有真正跑起来');
    // 每条用例都必须真的被登记了。
    const declared = (self.match(/^test\(\s*$/gm) || []).length
      + (self.match(/^test\(/gm) || []).length;
    assert.ok(declared >= 7,
      `验收文件登记的用例数（${declared}）少于预期的 7 条`);
  },
);

// ---------------------------------------------------------------------------
// 附加 1：CHANGELOG 记录了决策与两个理由。
// 附加 2：探针**真的**会在漂移时变红（本片的核心价值）。
// ---------------------------------------------------------------------------
test(
  'CHANGELOG 记录了 V3 决策、默认 OFF、以及两个理由',
  () => {
    const changelog = readSource('CHANGELOG.md');
    const entry = changelog
      .split('\n\n')
      .find((p) => p.includes('dav1d') && /default posture|默认/.test(p)
        && p.includes('NIMRTC_PLUGINS_DAV1D'));
    assert.ok(entry,
      'CHANGELOG 的 Unreleased 段里没有 dav1d 默认姿态的决策条目');

    // 决策本身：默认 OFF，且作为「已决定的变体」而非「还没定」。
    assert.match(entry, /OFF/,
      '决策条目必须写明默认 OFF');
    assert.match(entry, /opt-in|variant/i,
      '决策条目必须把它说成一个 opt-in variant（已决定的变体）');

    // 两个理由都必须写出来：binary size 与 CI software path。
    assert.match(entry, /binary size/i,
      '决策条目必须写明理由一：binary size');
    assert.match(entry, /CI/,
      '决策条目必须写明理由二：CI 已经证明了软件路径');
  },
);

test(
  '探针在 README 漂移时变红，在 CMake 漂移时也变红（合取真的合取）',
  () => {
    // 把两个文件各改坏一次，确认 V3 行都会变 STALE，然后还原。
    //
    // 这一条是本片的**实质**。一个只断言「现在绿」的探针证明不了
    // 它守得住：它可能在两个方向上都是红的，只是今天恰好没触发。
    // 只有「改坏 → 变红 → 还原 → 变绿」这条链走通了，探针才守得住。

    const readmeOrig = fs.readFileSync(README, 'utf8');
    const cmakeOrig = fs.readFileSync(CMAKE, 'utf8');

    try {
      // --- README 漂移：默认值单元格改成 ON ---
      const driftedReadme = readmeOrig.replace(
        /(\| `NIMRTC_PLUGINS_DAV1D` \| \*{0,2}OFF\*{0,2} \(default\) \|)/,
        '| `NIMRTC_PLUGINS_DAV1D` | **ON** (default) |');
      assert.notEqual(driftedReadme, readmeOrig,
        '没能构造出 README 漂移（默认 OFF 的那一行没匹配上）');
      fs.writeFileSync(README, driftedReadme);

      const r1 = runChecker([]);
      const v1 = rowsFor(r1.stdout, 'V3');
      assert.ok(v1.length > 0, 'README 漂移后报告里没有 V3 行');
      assert.match(v1[0], /STALE/,
        `README 漂移后 V3 行必须变 STALE，实际是: ${v1[0].trim()}`);
      // 只漂了 README，所以 CMake 那一半**不该**跟着红——
      // 合取的红必须指得出是哪一半坏了。
      assert.doesNotMatch(v1[0], /CMakeLists\.txt/,
        `只漂 README 时，坏掉的应当只有 README 那一半: ${v1[0].trim()}`);

      // 还原
      fs.writeFileSync(README, readmeOrig);

      // --- CMake 漂移：option 默认值改成 ON ---
      const driftedCMake = cmakeOrig.replace(
        /(option\(\s*NIMRTC_PLUGINS_DAV1D\b[^\n]*?)\bOFF\b/,
        '$1ON');
      assert.notEqual(driftedCMake, cmakeOrig,
        '没能构造出 CMake 漂移（option 声明没匹配上）');
      fs.writeFileSync(CMAKE, driftedCMake);

      const r2 = runChecker([]);
      const v2 = rowsFor(r2.stdout, 'V3');
      assert.ok(v2.length > 0, 'CMake 漂移后报告里没有 V3 行');
      assert.match(v2[0], /STALE/,
        `CMake 漂移后 V3 行必须变 STALE，实际是: ${v2[0].trim()}`);
      assert.match(v2[0], /CMakeLists\.txt/,
        `只漂 CMake 时，坏掉的应当是 CMake 那一半: ${v2[0].trim()}`);
    } finally {
      // 还原两个文件的**内容**——无论断言成不成都必须还原。
      //
      // 这里**绝不能** unlink 这两个文件：它们是仓库里被追踪的文件，
      // unlink 会把它们从工作区删掉（实测：CMakeLists.txt 被删成了
      // ` D CMakeLists.txt`）。写回原内容才是正确的还原。
      fs.writeFileSync(README, readmeOrig);
      fs.writeFileSync(CMAKE, cmakeOrig);
    }

    // 还原之后必须重新变绿。
    const r3 = runChecker([]);
    assert.doesNotMatch(r3.stdout, /STALE/,
      `还原之后必须重新全绿:\n${r3.stdout}`);
    const v3 = rowsFor(r3.stdout, 'V3');
    assert.match(v3[0], /\bok\b/,
      `还原之后 V3 行必须重新是 ok: ${v3[0].trim()}`);
  },
);
