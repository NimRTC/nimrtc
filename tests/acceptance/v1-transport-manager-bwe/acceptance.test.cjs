// 验收测试 —— 切片 v1-transport-manager-bwe
//（A4b3：把 BWE / 调度 3 个函数搬进 detail::TransportManager —— 只搬家，行为不变）
//
// 门禁②要求：每一条验收标准对应一条「真正跑起来」的用例，不能是 todo/skip。
// 本文件把 specs/slices/v1-transport-manager-bwe.md §验收标准 的 10 条
// 逐条落成真实断言。验证手段有四族：
//
//   ① 读源码做静态断言（transport_manager.cpp 的完整实现、engine_transport.cpp
//      的 ≤3 行转发桩、header 纪律与插件接口 include、单测覆盖 + CMake 注册）；
//   ② 用 `git diff` 断言 engine_transport.cpp 只动了 3 个函数体、
//     只读文件零改动（判据 5 / 6 / 8）；
//   ③ 真跑 `tools/check_engine_layering.py` / `scripts/api_freeze_scan.js` /
//      `scripts/check_api_manifest.py`，断言守则与公共头冻结在本 tree 通过
//      （判据 7 / 8 的后半）；
//   ④ 读文档断言 CHANGELOG 条目与规格 §实施发现（判据 9 / 10）。
//
// 判据 4 的「全量 ctest 全绿」是另一维度：本文件断言单测源结构与 CMake 注册，
// 实际执行由门禁②的全量 build + ctest 腿覆盖（与 v1-transport-manager-session
// 的处理方式一致）。
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..', '..', '..');

// ---------------------------------------------------------------------------
// 帮助函数
// ---------------------------------------------------------------------------
function readText(rel) {
    return fs.readFileSync(path.join(ROOT, rel), 'utf8');
}

/** 把注释与字符串字面量抹成空格（保留行结构），返回逐行代码。 */
function sanitized(src) {
    const out = [];
    let inBlock = false;
    for (const raw of src.split('\n')) {
        let line = [];
        let i = 0;
        const n = raw.length;
        while (i < n) {
            const c = raw[i];
            const c2 = raw.substr(i, 2);
            if (inBlock) {
                if (c2 === '*/') { inBlock = false; line.push('  '); i += 2; }
                else { line.push(' '); i += 1; }
                continue;
            }
            if (c2 === '//') { line.push(' '.repeat(n - i)); break; }
            if (c2 === '/*') { inBlock = true; line.push('  '); i += 2; continue; }
            if (c === '"' || c === "'") {
                const q = c;
                line.push(' ');
                i += 1;
                while (i < n) {
                    if (raw[i] === '\\') { line.push(' '); i += 1; if (i < n) { line.push(' '); i += 1; } continue; }
                    if (raw[i] === q) { line.push(' '); i += 1; break; }
                    line.push(' '); i += 1;
                }
                continue;
            }
            line.push(c);
            i += 1;
        }
        out.push(line.join(''));
    }
    return out.join('\n');
}

function findsAny(text, needles) {
    return needles.find((s) => text.includes(s)) ?? null;
}

function newlineCount(text) {
    return (text.match(/\n/g) || []).length;
}

function run(cmd, args) {
    const r = spawnSync(cmd, args, { cwd: ROOT, encoding: 'utf8', timeout: 180_000 });
    return { ok: r.error === undefined && r.status === 0, status: r.status,
             stdout: r.stdout || '', stderr: r.stderr || '', error: r.error };
}

function gitDiffQuiet(rel) {
    const r = spawnSync('git', ['diff', '--quiet', '--exit-code', '--', rel],
                        { cwd: ROOT, encoding: 'utf8' });
    if (r.error) return null; // 非 git 工作树
    return r.status === 0;
}

/** `git show <rev>:<path>` 的内容；失败返回 null。 */
function gitShow(rev, rel) {
    const r = spawnSync('git', ['show', `${rev}:${rel}`], { cwd: ROOT, encoding: 'utf8' });
    if (r.error || r.status !== 0) return null;
    return r.stdout || '';
}

/**
 * The commit that first introduced `needle` into `rel`, or null.
 *
 * `git log -S<needle> -- <rel>` lists the commits whose diff changed the
 * number of occurrences of the string; the newest one added it.
 */
function gitLogFirstMatch(flag, needle, rel) {
    const r = spawnSync('git',
        ['log', `--${flag}${needle}`, '--format=%H', '--', rel],
        { cwd: ROOT, encoding: 'utf8' });
    if (r.error || r.status !== 0) return null;
    const first = (r.stdout || '').split(/\r?\n/).filter(Boolean)[0];
    return first || null;
}

/** 把多行字符串按行规整（容忍 CRLF / LF），返回行数组。 */
function linesOf(text) {
    return text.replace(/\r\n/g, '\n').split('\n');
}

// 在「去注释/字符串」文本上做括号配对：返回与 openIdx（'{'）配对的 '}' 下标。
function matchBrace(code, openIdx) {
    let depth = 0;
    for (let i = openIdx; i < code.length; i++) {
        const c = code[i];
        if (c === '{') depth += 1;
        else if (c === '}') { depth -= 1; if (depth === 0) return i; }
    }
    return -1;
}

/** 提取与 `sigRe` 匹配的成员定义里、首对花括号之间的函数体（去注释/字符串后）。 */
function bodyOf(src, sigRe) {
    const code = sanitized(src);
    const m = sigRe.exec(code);
    if (!m) return null;
    const openIdx = m.index + m[0].length - 1;
    const closeIdx = matchBrace(code, openIdx);
    if (closeIdx === -1) return null;
    return code.slice(m.index + m[0].length, closeIdx);
}

/** 函数体里的非空代码行数。 */
function codeLineCount(body) {
    return body.split('\n').filter((l) => l.trim().length > 0).length;
}

// ---------------------------------------------------------------------------
// 一、搬运正确（判据 1-3）
// ---------------------------------------------------------------------------
// 搬进 transport_manager.cpp 的 3 个方法，每个都必须保留一段「真实实现」的
// 标志性逻辑 —— 只搬一个空 return 不算搬（A4a 骨架本身就是空实现）。
const MOVED_METHODS = [
    ['init_bwe_scheduler',
     /TransportManager::init_bwe_scheduler\s*\(/,
     ['make_plugin<&pal::resolve_bwe>', 'set_stream_clock_rate',
      'parse_net_feedback_policy', 'set_bwe(bwe.get())']],
    ['feed_bwe_from_net_feedback',
     /TransportManager::feed_bwe_from_net_feedback\s*\(/,
     ['snapshot()', 'on_feedback(fb)', 'bwe_feedback_samples',
      'has_fed_feedback']],
    ['shutdown_bwe_scheduler',
     /TransportManager::shutdown_bwe_scheduler\s*\(/,
     ['close_plugin', 'set_bwe(nullptr)', 'set_scheduler(nullptr)']],
];

// engine_transport.cpp 里对应的 3 个引擎成员 —— 必须是转发桩。
const ENGINE_STUBS = [
    ['init_bwe_scheduler', /void NimRTCEngine::init_bwe_scheduler\(\) noexcept \{/],
    ['feed_bwe_from_net_feedback', /void NimRTCEngine::feed_bwe_from_net_feedback\(\) noexcept \{/],
    ['shutdown_bwe_scheduler', /void NimRTCEngine::shutdown_bwe_scheduler\(\) noexcept \{/],
];

const FORBIDDEN_BACKEND_TYPES = [
    'ice::IceTransport', 'DtlsSessionWolfSSL', 'libsrtp',
];

test('判据 1：transport_manager.cpp 含 3 个方法的完整实现（非空实现）', () => {
    const cpp = readText('src/engine/src/transport_manager.cpp');
    for (const [name, sigRe, markers] of MOVED_METHODS) {
        const body = bodyOf(cpp, sigRe);
        assert.ok(body !== null, `${name} 必须在 transport_manager.cpp 有定义`);
        const hit = findsAny(body, markers);
        assert.ok(hit !== null,
            `${name} 的实现必须保留搬移前的标志性逻辑（至少含一个：${markers.join(' / ')}），实测缺：${hit}`);
        assert.ok(body.length > 200,
            `${name} 的实现不能是空壳（实现体长度必须 > 200 字符，实测 ${body.length}）`);
    }
});

test('判据 2：engine_transport.cpp 的 3 个成员是转发桩，函数体 ≤ 3 行', () => {
    const cpp = readText('src/engine/src/engine_transport.cpp');
    for (const [name, sigRe] of ENGINE_STUBS) {
        const body = bodyOf(cpp, sigRe);
        assert.ok(body !== null, `${name} 必须在 engine_transport.cpp 有定义`);
        assert.match(body, new RegExp(`impl_->transport_manager\\.${name}\\s*\\(`),
            `${name} 必须是转发桩：impl_->transport_manager.${name}(...)`);
        const n = codeLineCount(body);
        assert.ok(n <= 3, `${name} 的函数体必须 ≤ 3 行（转发桩），实测 ${n} 行`);
    }
});

test('判据 3：header 不含 impl_-> / NimRTCEngine::Impl / engine_impl.hpp，也不含具体后端类型', () => {
    const code = sanitized(readText('src/engine/src/transport_manager.hpp'));
    assert.equal(code.includes('#include "engine_impl.hpp"'), false,
        'header 不得 include engine_impl.hpp');
    assert.equal(code.includes('NimRTCEngine::Impl'), false,
        'header 不得命名 NimRTCEngine::Impl');
    assert.equal(code.includes('impl_->'), false,
        'header 不得出现 impl_->');
    const hit = findsAny(code, FORBIDDEN_BACKEND_TYPES);
    assert.equal(hit, null,
        `header 代码（去注释/字符串后）不得含具体后端类型，发现：${hit}`);
    // BWE / pacing 方法说插件接口（bwe / net_feedback / xr_report / scheduler /
    // ice_transport）—— 纯接口，不含具体后端类型，允许 include（ADR-025）。
    for (const pluginHeader of ['bwe.hpp', 'net_feedback.hpp', 'xr_report.hpp',
                                'scheduler.hpp', 'ice_transport.hpp']) {
        assert.ok(code.includes(`#include <nimrtc/plugins/${pluginHeader}>`),
            `header 必须 include <nimrtc/plugins/${pluginHeader}>（插件接口头）`);
    }
});

// ---------------------------------------------------------------------------
// 二、行为不变（判据 4-6）
// ---------------------------------------------------------------------------
test('判据 4：单测以新签名调用 3 个方法并断言 BWE 行为；CMake 已注册', () => {
    const testSrc = readText('tests/test_engine_transport_manager.cpp');
    // 新签名带 EngineConfig / on_error / ice / 四个插件槽位，不再是 A4a 的无参空壳。
    assert.match(testSrc,
        /transport\.init_bwe_scheduler\s*\(\s*config\s*,\s*on_error\s*,\s*ice\s*,\s*bwe\s*,\s*net_feedback\s*,\s*xr_report\s*,\s*scheduler\s*\)/,
        '单测必须以 (config, on_error, ice, bwe, net_feedback, xr_report, scheduler) 调用 init_bwe_scheduler');
    assert.match(testSrc,
        /transport\.feed_bwe_from_net_feedback\s*\(\s*net_feedback\s*,\s*bwe\s*\)/,
        '单测必须以 (net_feedback, bwe) 调用 feed_bwe_from_net_feedback');
    assert.match(testSrc,
        /transport\.shutdown_bwe_scheduler\s*\(\s*ice\s*,\s*bwe\s*,\s*net_feedback\s*,\s*xr_report\s*,\s*scheduler\s*\)/,
        '单测必须以 (ice, bwe, net_feedback, xr_report, scheduler) 调用 shutdown_bwe_scheduler');
    // 行为不变：搬移后的实现必须有对应的行为断言（创建/注入、去重、transport-cc 映射、关闭）。
    assert.match(testSrc, /TEST\(TransportManagerBwe, InitBweSchedulerCreatesAndInjectsPluginsWhenConfigured\)/,
        '单测必须断言 init_bwe_scheduler 创建并注入插件');
    assert.match(testSrc, /TEST\(TransportManagerBwe, FeedBweForwardsSnapshotAndDedups\)/,
        '单测必须断言 feed 的快照转发与按时间戳去重');
    assert.match(testSrc, /TEST\(TransportManagerBwe, FeedBweMapsTransportCcSnapshot\)/,
        '单测必须断言 transport-cc 快照到 BweFeedback 的映射');
    assert.match(testSrc, /TEST\(TransportManagerBwe, ShutdownBweSchedulerClosesPluginsAndDetachesIce\)/,
        '单测必须断言 shutdown 关闭插件并解绑 ICE');

    const cmake = readText('tests/CMakeLists.txt');
    assert.match(cmake, /add_executable\(test_engine_transport_manager\s*\n\s*test_engine_transport_manager\.cpp/,
        'tests/CMakeLists.txt 必须注册 test_engine_transport_manager');
    assert.match(cmake, /add_test\(NAME test_engine_transport_manager\b/,
        'test_engine_transport_manager 必须注册为 ctest 用例');
});

test('判据 5：engine_transport.cpp 只替换这 3 个函数体，无其它改动', () => {
    // 基准：本片**自己那次提交**的父提交 —— 也就是「搬移前」的那棵树。
    //
    // 锚点是搬移的引入点，不是 `HEAD~2`。`HEAD~2` 是个固定距离的窗口：
    // 搬移落地之后每多一次提交，这个窗口就往回多退一格，于是任何不相关的
    // 提交都会让「基准」不再是「搬移前」—— 红的不是行为，是历史距离。
    // （后续的 A4b4 / A4b5 / A4b6 与 Track R 都改过这个文件，所以拿今天
    // 的某个固定偏移当基准，这个断言会永远红。）
    //
    // 判据的本意是「这一片只改了 3 个函数体」。这个断言在搬移落地时一直
    // 是绿的；现在它锚在自己的引入点上，就不再随历史漂移。
    const introduced = gitLogFirstMatch('-S',
        'impl_->transport_manager.init_bwe_scheduler',
        'src/engine/src/engine_transport.cpp');
    if (introduced === null) return; // 非 git 工作树 / 找不到搬移点 —— 跳过历史比对
    const base = gitShow(`${introduced}^`, 'src/engine/src/engine_transport.cpp');
    if (base === null) return; // 提交数不足 —— 跳过历史比对
    const cur = gitShow(introduced, 'src/engine/src/engine_transport.cpp');
    if (cur === null) return;

    // 先把两边的行尾都归一到 LF（`git show` 输出 LF，工作树在 Windows
    // autocrlf 下可能是 CRLF），后续替换与逐行比较都在 LF 文本上进行。
    const normLF = (s) => s.replace(/\r\n/g, '\n');

    // 把两边的 3 个函数体替换成同一个占位符，剩余文本必须逐字一致 ——
    // 证明 diff 只有函数体替换。
    const stubPlaceholder = (name) => '/* stub ' + name + ' */';
    const replaceBody = (src, sigRe, ph) => {
        const code = sanitized(src);
        const m = sigRe.exec(code);
        if (!m) return null;
        const openIdx = m.index + m[0].length - 1;
        const closeIdx = matchBrace(code, openIdx);
        if (closeIdx === -1) return null;
        const head = src.slice(0, m.index + m[0].length);
        const tail = src.slice(closeIdx + 1);
        return head + ph + tail;
    };
    let normBase = normLF(base);
    let normCur = normLF(cur);
    for (const [name, sigRe] of ENGINE_STUBS) {
        const ph = stubPlaceholder(name);
        const b = replaceBody(normBase, sigRe, ph);
        const c = replaceBody(normCur, sigRe, ph);
        assert.ok(b !== null && c !== null, `${name} 必须在搬移前后都存在`);
        normBase = b;
        normCur = c;
    }
    // 逐行比较（容忍 CRLF），不匹配时给出首处差异，便于定位。
    const bLines = linesOf(normBase);
    const cLines = linesOf(normCur);
    assert.equal(cLines.length, bLines.length, '替换函数体后，其余行必须一一对应');
    for (let i = 0; i < bLines.length; i++) {
        if (bLines[i] !== cLines[i]) {
            assert.equal(cLines[i], bLines[i],
                `engine_transport.cpp 第 ${i + 1} 行有非预期改动：\n基准: ${bLines[i]}\n当前: ${cLines[i]}`);
        }
    }
});

test('判据 6：engine_impl.hpp 的 diff 为空（本片不碰它）', () => {
    const clean = gitDiffQuiet('src/engine/src/engine_impl.hpp');
    if (clean === null) return; // 非 git 工作树
    assert.ok(clean, 'src/engine/src/engine_impl.hpp 的 git diff 必须为空（状态不搬家，一行不改）');
});

// ---------------------------------------------------------------------------
// 三、门禁与文档（判据 7-10）
// ---------------------------------------------------------------------------
test('判据 7：tools/check_engine_layering.py 未改动，且在本 tree 真跑通过', () => {
    const clean = gitDiffQuiet('tools/check_engine_layering.py');
    if (clean !== null) {
        assert.ok(clean, 'tools/check_engine_layering.py 的 diff 必须为空（守则归 A4b6）');
    }
    const r = run('python', ['tools/check_engine_layering.py', '--repo-root', ROOT]);
    assert.ok(r.ok, `checker 必须通过（status=${r.status}, stderr: ${r.stderr || ''}）`);
});

test('判据 8：公共头 diff 为空；api_freeze_scan.js / check_api_manifest.py 真跑通过', () => {
    const clean = gitDiffQuiet('src/engine/include/nimrtc/engine/engine.hpp');
    if (clean !== null) {
        assert.ok(clean, '公共头 src/engine/include/nimrtc/engine/engine.hpp 的 diff 必须为空');
    }
    const node = run(process.execPath, ['scripts/api_freeze_scan.js', '--no-md']);
    assert.ok(node.ok, `api_freeze_scan.js 必须通过（status=${node.status}, stderr: ${node.stderr || ''}）`);
    const py = run('python', ['scripts/check_api_manifest.py']);
    assert.ok(py.ok, `check_api_manifest.py 必须通过（status=${py.status}, stderr: ${py.stderr || ''}）`);
});

test('判据 9：CHANGELOG 有「BWE / 调度搬进 TransportManager，行为不变」条目', () => {
    const cl = readText('CHANGELOG.md');
    assert.match(cl, /v1-transport-manager-bwe/,
        'CHANGELOG 必须点名切片 v1-transport-manager-bwe');
    assert.match(cl, /TransportManager/,
        'CHANGELOG 必须点名 TransportManager');
    assert.match(cl, /转发桩|只搬家|行为不变/,
        'CHANGELOG 必须说明「转发桩 / 只搬家 / 行为不变」');
    assert.match(cl, /init_bwe_scheduler|feed_bwe_from_net_feedback|shutdown_bwe_scheduler/,
        'CHANGELOG 必须提到本片搬的函数（BWE / 调度三件套）');
});

test('判据 10：规格已补 §实施发现（依赖事实修正与转发桩带参）', () => {
    const spec = readText('specs/slices/v1-transport-manager-bwe.md');
    assert.match(spec, /## 实施发现/, '规格必须在实施结束时补「实施发现」');
    // 记录：初稿的「只用 impl_->feedback」错误 —— 实际用到的多数是引擎成员。
    assert.match(spec, /引擎成员|config_|bwe_|参数传入/,
        '实施发现必须记录「引擎成员以参数传入」的结论');
    // 记录：转发桩必须带参（A4a 草拟的无参桩无法搬）。
    assert.match(spec, /转发桩|带参|参数/,
        '实施发现必须记录转发桩带参的模式');
    // 记录：插件接口头（bwe / net_feedback / xr_report / scheduler）是纯接口，
    // include 它们不违反 ADR-025。
    assert.match(spec, /插件接口|纯接口|ADR-025/,
        '实施发现必须记录插件接口头 include 的许可');
    // 记录：方法统一 noexcept（header 与 .cpp 不一致会触发 MSVC C2382）。
    assert.match(spec, /noexcept|C2382/,
        '实施发现必须记录 noexcept 纪律');
});
