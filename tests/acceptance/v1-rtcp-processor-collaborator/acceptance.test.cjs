// 验收测试 —— 切片 v1-rtcp-processor-collaborator
//（把 RTCP 的全部行为收进具名协作类 RtcpProcessor，行为不变）
//
// 门禁②要求：每一条验收标准对应一条「真正跑起来」的用例，不能是 todo/skip。
// 本文件把 specs/slices/v1-rtcp-processor-collaborator.md §验收标准 的 13 条
// 逐条落成真实断言。验证手段有三族：
//
//   ① 读源码 / 读 CMake / 读文档做静态断言（协作类纪律、行数预算、
//      handle_rtcp 函数体规模、CHANGELOG、规格 §实施发现）；
//   ② 真跑 `tools/check_engine_layering.py`，断言 RTCP 守则在本 tree 通过
//      （判据 7 的核心 —— 不跑就只是「读了代码」）；
//   ③ 真跑 `scripts/api_freeze_scan.js` 与 `scripts/check_api_manifest.py`，
//      断言公共头冻结未被破坏（判据 11）。
//
// 判据 4 / 6（test_engine_timeline / test_engine_video_incremental / 新增
// test_engine_rtcp_processor 的 ctest 回归）是**另一维度**：本文件断言这些
// 用例已被注册进 tests/CMakeLists.txt，实际执行由门禁②的全量 ctest 腿覆盖
// （与 v1-dtls-cert-outside-submodule 的判据 9 处理方式一致）。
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

function exists(rel) {
    return fs.existsSync(path.join(ROOT, rel));
}

function countLines(text) {
    // 与 checker 的 `wc -l` 口径一致：换行符个数。
    return text.split('\n').length - 1;
}

/** 把注释与字符串字面量抹成空格（保留行结构），返回逐行代码。 */
function sanitizedLines(src) {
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
    return out;
}

function sanitized(src) {
    return sanitizedLines(src).join('\n');
}

/** 从源码里数出 `void NimRTCEngine::handle_rtcp(...)` 的
 *  「签名行 → 配对收尾 `}`」之间的行数（含两端）。 */
function handleRtcpBodyLines(engineMedia) {
    const sig = /void\s+NimRTCEngine::handle_rtcp\s*\([^)]*\)\s*noexcept\s*\{/;
    const m = engineMedia.match(sig);
    assert.ok(m, 'engine_media.cpp 必须还有 handle_rtcp 定义（签名应含 noexcept 且单行开括号）');
    const lines = engineMedia.slice(m.index).split('\n');
    let depth = 0;
    let bodyLines = 0;
    let closed = false;
    for (const raw of lines) {
        const line = raw.replace(/\/\/.*$/, '');
        // 忽略字符串/字符字面量里的括号（handle_rtcp 体不应有，但别假设）。
        let code = '';
        let inStr = false, inChr = false;
        for (let i = 0; i < line.length; i++) {
            const c = line[i];
            if (inStr) { if (c === '\\') i++; else if (c === '"') inStr = false; continue; }
            if (inChr) { if (c === '\\') i++; else if (c === "'") inChr = false; continue; }
            if (c === '"') { inStr = true; continue; }
            if (c === "'") { inChr = true; continue; }
            code += c;
        }
        for (const ch of code) {
            if (ch === '{') depth++;
            else if (ch === '}') { depth--; if (depth === 0) { closed = true; break; } }
        }
        bodyLines++;
        if (closed) break;
    }
    assert.ok(closed, 'handle_rtcp 的大括号必须配对');
    return bodyLines;
}

function run(cmd, args) {
    const r = spawnSync(cmd, args, { cwd: ROOT, encoding: 'utf8', timeout: 180_000 });
    return { ok: r.error === undefined && r.status === 0, status: r.status, stdout: r.stdout || '', stderr: r.stderr || '', error: r.error };
}

// ---------------------------------------------------------------------------
// 收口的 17 个具体 RTCP 符号（与 checker 的 CONCENTRATED_SYMBOLS 一致）
// ---------------------------------------------------------------------------
const RTCP_SYMBOLS = [
    'rtp::RrBuilder', 'rtp::demux_rtcp', 'rtp::RtcpBlock', 'rtp::RtcpBlockKind',
    'rtp::ReportBlock', 'rtp::build_xr', 'rtp::XrBlock', 'rtp::XrBlockType',
    'rtp::XrDlrrSubReport', 'rtp::XrStatisticsSummary', 'rtp::XrPacket',
    'rtp::TmmbrEntry', 'rtp::build_tmmbr', 'rtp::build_tmmbn',
    'rtp::parse_tmmbr_message', 'rtp::parse_xr_packet',
    'rtp::ntp64_from_system_clock',
];

function findsAnySymbol(text, symbols) {
    return symbols.find((s) => text.includes(s)) ?? null;
}

// ---------------------------------------------------------------------------
// 一、协作类存在且纪律正确（判据 1-3）
// ---------------------------------------------------------------------------
test('判据 1：rtcp_processor.hpp 存在，且代码里不含任何 rtp:: 类型名', () => {
    assert.ok(exists('src/engine/src/rtcp_processor.hpp'), 'rtcp_processor.hpp 必须存在');
    const code = sanitized(readText('src/engine/src/rtcp_processor.hpp'));
    const hit = findsAnySymbol(code, RTCP_SYMBOLS);
    assert.equal(hit, null, `rtcp_processor.hpp 的代码（去注释/字符串后）不得含 rtp:: 类型，发现：${hit}`);
    // 判据 1 点名的那几个也必须一个不落。
    for (const s of ['rtp::RrBuilder', 'rtp::demux_rtcp', 'rtp::RtcpBlock', 'rtp::ReportBlock']) {
        assert.equal(code.includes(s), false, `${s} 不得出现在 header 的代码里`);
    }
});

test('判据 2：rtcp_processor.cpp 是唯一命名具体 RTCP 类型的文件（窄豁免外）', () => {
    assert.ok(exists('src/engine/src/rtcp_processor.cpp'), 'rtcp_processor.cpp 必须存在');
    // 处理器文件本身：这些符号确实在它里面（否则就是空壳）。
    const procCode = sanitized(readText('src/engine/src/rtcp_processor.cpp'));
    for (const s of ['rtp::RrBuilder', 'rtp::demux_rtcp', 'rtp::RtcpBlock', 'rtp::ReportBlock',
                     'rtp::build_xr', 'rtp::XrBlock', 'rtp::TmmbrEntry']) {
        assert.equal(procCode.includes(s), true, `${s} 必须被 rtcp_processor.cpp 命名`);
    }
    // 其余引擎文件：一个都不许有。
    for (const rel of [
        'src/engine/src/engine_rtcp.cpp',
        'src/engine/src/engine_rtcp_xr.cpp',
        'src/engine/src/engine_media.cpp',
        'src/engine/src/engine_transport.cpp',
        'src/engine/src/engine_impl.hpp',
    ]) {
        const code = sanitized(readText(rel));
        const hit = findsAnySymbol(code, RTCP_SYMBOLS);
        assert.equal(hit, null, `${rel} 不得命名任何收口的 RTCP 类型，发现：${hit}`);
    }
    // 窄豁免：只读的 engine_scratch.hpp 仅允许 `rtp::RtcpBlock`（rtcp_blocks_scratch 字段），
    // 其余 16 个符号一律不许出现。
    const scratchCode = sanitized(readText('src/engine/src/engine_scratch.hpp'));
    assert.equal(scratchCode.includes('rtp::RtcpBlock'), true,
        'engine_scratch.hpp 的 rtcp_blocks_scratch 字段必须仍声明 rtp::RtcpBlock（窄豁免）');
    const others = RTCP_SYMBOLS.filter((s) => s !== 'rtp::RtcpBlock');
    const hit = findsAnySymbol(scratchCode, others);
    assert.equal(hit, null, `engine_scratch.hpp 的窄豁免不得外溢，发现：${hit}`);
});

test('判据 3：rtcp_processor.hpp 顶部注释含 "no `rtp::` type" 声明', () => {
    const text = readText('src/engine/src/rtcp_processor.hpp');
    assert.match(text, /no `rtp::` type/, '顶部注释必须包含 no `rtp::` type 声明');
});

// ---------------------------------------------------------------------------
// 二、行为不变（回归，判据 4-6）
// ---------------------------------------------------------------------------
test('判据 4/6：已有 RTCP 接收路径回归用例存在且已注册；ctest 回归由门禁②全量腿覆盖', () => {
    for (const rel of [
        'tests/test_engine_timeline.cpp',
        'tests/test_engine_video_incremental.cpp',
        'tests/test_engine_rtcp_processor.cpp',
    ]) {
        assert.ok(exists(rel), `${rel} 必须存在`);
    }
    const cmake = readText('tests/CMakeLists.txt');
    for (const t of ['test_engine_timeline', 'test_engine_video_incremental', 'test_engine_rtcp_processor']) {
        // 两种注册形式都算：直接 `add_test(NAME X ...)`（本片新增的
        // test_engine_rtcp_processor 块），或经 `nimrtc_add_engine_test(X ...)`
        // 帮助函数展开（test_engine_timeline / test_engine_video_incremental 的
        // 既有注册方式——函数体里就是 `add_test(NAME ${name} ...)`）。
        assert.match(cmake,
            new RegExp(`(?:add_test\\(NAME ${t}\\b|nimrtc_add_engine_test\\(${t}\\b)`),
            `${t} 必须注册为 ctest 用例`);
    }
});

test('判据 5：新增 test_engine_rtcp_processor.cpp 覆盖 ≥5 个序列 / jitter 场景，且已注册', () => {
    const testSrc = readText('tests/test_engine_rtcp_processor.cpp');
    // 五个必测场景：单调、回绕、乱序/重复、流重启、jitter 收敛。
    assert.match(testSrc, /MonotonicSequenceExpected/);
    assert.match(testSrc, /WrapSixteenBitCycle/);
    assert.match(testSrc, /ReorderDuplicateWrapBumpsExtendedMaximum/);
    assert.match(testSrc, /RestartResetsCounters/);
    assert.match(testSrc, /BurstRaisesJitterThenDecays/);
    assert.ok(
        (testSrc.match(/TEST\(/g) || []).length >= 7,
        '至少 7 个 TEST（5 个序列/jitter 场景 + 2 个报告场景）',
    );

    const cmake = readText('tests/CMakeLists.txt');
    assert.match(cmake, /add_executable\(test_engine_rtcp_processor\s*\n\s*test_engine_rtcp_processor\.cpp/);
    assert.match(cmake, /src\/engine\/src\/rtcp_processor\.cpp/);
    assert.match(cmake, /src\/engine\/src\/engine_feedback_guard\.cpp/);
    assert.match(cmake, /nimrtc::core\n\s*nimrtc::rtp\n\s*GTest::gtest_main/);
});

// ---------------------------------------------------------------------------
// 三、守则（判据 7-9）
// ---------------------------------------------------------------------------
test('判据 7：checker 新增 RTCP 守则（含窄豁免），并在本 tree 上真跑通过', () => {
    const checker = readText('tools/check_engine_layering.py');
    // 守则本体：17 个符号映射到 rtcp_processor.cpp。
    for (const s of ['rtp::RrBuilder', 'rtp::demux_rtcp', 'rtp::RtcpBlock', 'rtp::build_xr',
                     'rtp::TmmbrEntry', 'rtp::parse_xr_packet']) {
        assert.match(checker, new RegExp(`"${s.replace('::', '::')}"\\s*:\\s*"rtcp_processor\\.cpp"`),
            `checker 必须把 ${s} 收口到 rtcp_processor.cpp`);
    }
    // 窄豁免表：engine_scratch.hpp × rtp::RtcpBlock。
    assert.match(checker, /engine_scratch\.hpp.*rtp::RtcpBlock/s);
    // 真跑：守则在本 tree 通过（含行数预算、include 豁免、收口三条）。
    const r = run('python', ['tools/check_engine_layering.py', '--repo-root', ROOT]);
    assert.ok(r.ok, `checker 必须通过（status=${r.status}, stderr: ${r.stderr || ''}）`);
});

test('判据 8：engine_impl.hpp 行数 ≤ 400', () => {
    const lines = countLines(readText('src/engine/src/engine_impl.hpp'));
    assert.ok(lines <= 400, `engine_impl.hpp 必须 ≤ 400 行，实际 ${lines}`);
});

test('判据 9：engine_media.cpp 的 handle_rtcp() 函数体 ≤ 60 行', () => {
    const bodyLines = handleRtcpBodyLines(readText('src/engine/src/engine_media.cpp'));
    assert.ok(bodyLines <= 60, `handle_rtcp() 函数体必须 ≤ 60 行（含签名行），实际 ${bodyLines}`);
});

// ---------------------------------------------------------------------------
// 四、公共头未动（判据 10-11）
// ---------------------------------------------------------------------------
test('判据 10：公共头 src/engine/include/nimrtc/engine/engine.hpp 的 diff 为空', () => {
    const r = run('git', ['diff', '--quiet', '--exit-code', '--',
                          'src/engine/include/nimrtc/engine/engine.hpp']);
    if (r.error) {
        assert.ok(true, '非 git 工作树，跳过 git diff 断言');
        return;
    }
    assert.equal(r.status, 0, '公共头不得有未提交改动（git diff --quiet 必须为 0）');
});

test('判据 11：api_freeze_scan.js 与 check_api_manifest.py 真跑通过', () => {
    const node = run('node', ['scripts/api_freeze_scan.js', '--no-md']);
    assert.ok(node.ok, `api_freeze_scan.js 必须通过（status=${node.status}, stderr: ${node.stderr || ''}）`);
    const py = run('python', ['scripts/check_api_manifest.py']);
    assert.ok(py.ok, `check_api_manifest.py 必须通过（status=${py.status}, stderr: ${py.stderr || ''}）`);
});

// ---------------------------------------------------------------------------
// 五、文档（判据 12-13）
// ---------------------------------------------------------------------------
test('判据 12：CHANGELOG 有「RTCP 行为收进 RtcpProcessor 协作类，行为不变」条目', () => {
    const cl = readText('CHANGELOG.md');
    assert.match(cl, /RTCP 行为收进 `?RtcpProcessor`? 协作类，行为不变/);
});

test('判据 13：规格已补 §实施发现', () => {
    const spec = readText('specs/slices/v1-rtcp-processor-collaborator.md');
    assert.match(spec, /## 实施发现/, '规格必须在实施结束时补「实施发现」');
});
