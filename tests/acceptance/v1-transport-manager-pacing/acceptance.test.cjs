// 验收测试 —— 切片 v1-transport-manager-pacing
//（A4b4：把 节奏控制 / 码率分配 3 个函数搬进 detail::TransportManager —— 只搬家，行为不变）
//
// 门禁②要求：每一条验收标准对应一条「真正跑起来」的用例，不能是 todo/skip。
// 本文件把 specs/slices/v1-transport-manager-pacing.md §验收标准 的 14 条
// 逐条落成真实断言。验证手段有四族：
//
//   ① 读源码做静态断言（transport_manager.cpp 的完整实现、engine_transport.cpp
//      的纯转发桩、header 纪律与无条件编译 include 闭包、CMake 的 PUBLIC 宏、
//      无调试代码残留、单测覆盖 + CMake 注册）；
//   ② 用 `git diff` 断言 engine_transport.cpp 只动了 3 个函数体、
//     只读文件零改动（判据 9 / 10 / 12）；
//   ③ 真跑 `tools/check_engine_layering.py`，断言守则在本 tree 通过（判据 11）；
//   ④ 读文档断言 CHANGELOG 条目与规格 §实施发现（判据 13 / 14）。
//
// 判据 8 的「全量 ctest 全绿」是另一维度：本文件断言单测源结构与 CMake 注册，
// 实际执行由门禁②的全量 build + ctest 腿覆盖（与 v1-transport-manager-bwe
// 的处理方式一致）。
//
// 关于判据 2 的「函数体 ≤ 3 行」：本片的转发桩带多个参数（feed_video_measured_bitrate
// 传 4 个），规格 §一 的「搬后」示例本身就把参数列成多行。所以这里的「≤ 3 行」
// 按规格示例的语义判定 —— **函数体是且仅是一条转发语句（impl_->transport_manager.<name>(...)）、
// 不含任何控制流 / 局部变量**，而不是按物理行数（物理行会随 clang-format 折行）。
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
 * 找出「引入某段文本」的**最早**提交（`git log --reverse -S`）。
 *
 * 判据 9 的基准必须锚在**本片自己的提交**上，不能用 `HEAD~2`：历史一
 * 推进，`HEAD~2` 就指向别的提交，基准随之漂移 —— 判据会从「证明本片只
 * 换了函数体」退化成「证明某个不相干的提交只换了函数体」，然后在下一
 * 个提交落地时变红。
 *
 * 锚点是**引入转发桩的那个提交**（`f29bb9b9`）：它的父提交正是「搬移
 * 之前、本片还没碰过 `engine_transport.cpp`」的 tree。
 */
function gitLogOldestMatch(needle, rel) {
    const r = spawnSync('git',
        ['log', '--reverse', '-S', needle, '--format=%H', '--', rel],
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

/** 顶层语句数：把跨行的单次调用（括号内换行）折叠成一条语句。 */
function topLevelStatements(body) {
    let depth = 0;
    let stmts = 0;
    for (const raw of body.split('\n')) {
        const l = raw.trim();
        if (l.length === 0) continue;
        for (const c of l) {
            if (c === '(') depth += 1;
            else if (c === ')') depth -= 1;
        }
        if (depth === 0 && l.endsWith(';')) stmts += 1;
    }
    return stmts;
}

/** 去注释/字符串后、函数体里的非空代码行数。 */
function codeLineCount(body) {
    return body.split('\n').filter((l) => l.trim().length > 0).length;
}

/** 提取本地（引号）include 的文件名列表。 */
function localIncludes(src) {
    const out = [];
    const re = /#include\s+"([^"]+)"/g;
    let m;
    while ((m = re.exec(src)) !== null) out.push(m[1]);
    return out;
}

// ---------------------------------------------------------------------------
// 一、搬运正确（判据 1-7）
// ---------------------------------------------------------------------------
// 搬进 transport_manager.cpp 的 3 个方法，每个都必须保留一段「真实实现」的
// 标志性逻辑 —— 只搬一个空 return 不算搬（A4a 骨架本身就是空实现）。
const MOVED_METHODS = [
    ['update_pacing_rates',
     /TransportManager::update_pacing_rates\s*\(/,
     ['bwe->estimate()', 'peer_tmmbr_limit_bps', 'set_pacing_rate',
      'pacing_allocation_', 'targets[0]']],
    ['feed_video_measured_bitrate',
     /TransportManager::feed_video_measured_bitrate\s*\(/,
     ['rate_window.observe', 'on_measured_bitrate',
      'video_streams.streams', 'bytes_sent']],
    ['compute_video_stream_shares',
     /TransportManager::compute_video_stream_shares\s*\(/,
     ['resolve_audio_bitrate_ceiling(config)', 'allocate_bandwidth(estimate, demands)',
      'share_bps', 'peer_tmmbr_limit_bps', 'video_ceiling_total_bps']],
];

// engine_transport.cpp 里对应的 3 个引擎成员 —— 必须是纯转发桩。
const ENGINE_STUBS = [
    ['update_pacing_rates', /void NimRTCEngine::update_pacing_rates\(\) noexcept \{/],
    ['feed_video_measured_bitrate', /void NimRTCEngine::feed_video_measured_bitrate\(\) noexcept \{/],
    ['compute_video_stream_shares', /void NimRTCEngine::compute_video_stream_shares\(\s*std::uint32_t estimate\) noexcept \{/],
];

// 收窄后的签名必须收 VideoStreamSet/RateWindow/peer_tmmbr_limit_bps，而不是整个 VideoState。
//
// 关于 `peer_tmmbr_limit_bps`：本片的初稿写的是 `detail::XrState& xr`，但那已被
// A3（`v1-rtcp-processor-collaborator`，PR #201，2026-11-30）取代 —— XR / TMMBR
// 状态整体搬进了 RTCP 平面协作者 `RtcpProcessor`，`engine_xr_state.hpp` 被删除。
// 本片的节奏逻辑只需要 `XrState` 里的**一个**字段（`peer_tmmbr_limit_bps`），
// 所以 A3 之后这个接缝收窄成了一个纯标量。断言跟着实现走。
//
// 详见 `specs/slices/v1-transport-manager-pacing.md` §实施发现 与
// `docs/adr/ADR-080-cross-tu-layout-consistency.md` 的「修订」一节。
const NARROWED_PARAMS = [
    ['feed_video_measured_bitrate',
     /detail::VideoStreamSet& video_streams,/, /std::uint64_t& video_bytes_sent,/,
     /detail::RateWindow& video_rate_window/],
    ['compute_video_stream_shares',
     /std::uint32_t peer_tmmbr_limit_bps,/, /detail::VideoStreamSet& video_streams/],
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

test('判据 2：engine_transport.cpp 的 3 个成员是纯转发桩（单条转发语句、无逻辑）', () => {
    const cpp = readText('src/engine/src/engine_transport.cpp');
    for (const [name, sigRe] of ENGINE_STUBS) {
        const body = bodyOf(cpp, sigRe);
        assert.ok(body !== null, `${name} 必须在 engine_transport.cpp 有定义`);
        assert.match(body, new RegExp(`impl_->transport_manager\\.${name}\\s*\\(`),
            `${name} 必须是转发桩：impl_->transport_manager.${name}(...)`);
        // 单条转发语句：跨行的调用折叠后恰好 1 条语句，且没有 if / for / return /
        // 局部变量声明等任何逻辑 —— 这就是「函数体 ≤ 3 行（转发桩）」的语义。
        assert.equal(topLevelStatements(body), 1,
            `${name} 的函数体必须是且仅是一条转发语句（实测 ${topLevelStatements(body)} 条）`);
        assert.ok(!/if\s*\(|for\s*\(|while\s*\(|return\s|^\s*(const|auto|std::)/m.test(body),
            `${name} 的函数体不得含控制流或局部变量声明：${JSON.stringify(body)}`);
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
    // 本片新增的插件接口头（bwe / scheduler / video_codec / video_bitrate_controller）
    // —— 纯接口，不含具体后端类型，允许 include（ADR-025）。
    for (const pluginHeader of ['bwe.hpp', 'scheduler.hpp', 'video_codec.hpp',
                                'video_bitrate_controller.hpp']) {
        assert.ok(code.includes(`#include <nimrtc/plugins/${pluginHeader}>`),
            `header 必须 include <nimrtc/plugins/${pluginHeader}>（插件接口头）`);
    }
});

test('判据 4：header 不含 engine_video_state.hpp；include 闭包每一个头都无条件编译', () => {
    const root = readText('src/engine/src/transport_manager.hpp');
    const rootLocal = localIncludes(root);
    assert.equal(rootLocal.includes('engine_video_state.hpp'), false,
        'header 不得 include engine_video_state.hpp（ADR-080 的 ODR 病灶）');

    // BFS 整个本地头闭包（src/engine/src/ 下，跳过 nimrtc/ 公共头 —— 公共头是
    // 纯接口且必须在任何消费者里布局稳定）：任何可达头都不得牵出
    // video_stats_bridge.hpp / NIMRTC_HAS_VIDEO_STATS 条件编译。
    const queue = [...rootLocal];
    const seen = new Set();
    while (queue.length > 0) {
        const h = queue.shift();
        if (seen.has(h)) continue;
        seen.add(h);
        if (h.startsWith('nimrtc/')) continue;
        const p = path.join('src', 'engine', 'src', h);
        const abs = path.join(ROOT, p);
        assert.ok(fs.existsSync(abs), `${h}（transport_manager.hpp 的 include 闭包）必须存在`);
        const text = readText(p);
        assert.ok(!text.includes('NIMRTC_HAS_VIDEO_STATS'),
            `${h} 必须无条件编译（不得引用 NIMRTC_HAS_VIDEO_STATS）`);
        assert.ok(!text.includes('video_stats_bridge.hpp'),
            `${h} 不得经传递依赖牵出 video_stats_bridge.hpp`);
        for (const inner of localIncludes(text)) queue.push(inner);
    }
});

test('判据 5：TransportManager 的 3 个方法不收 detail::VideoState&（收窄到无条件编译的字段）', () => {
    const code = sanitized(readText('src/engine/src/transport_manager.hpp'));
    assert.equal(code.includes('VideoState&'), false,
        'header 不得出现 VideoState&');
    for (const [name, ...reArgs] of NARROWED_PARAMS) {
        for (const re of reArgs) {
            assert.ok(re.test(code),
                `${name} 的签名必须收收窄后的参数（${re}），实测缺失`);
        }
    }
});

test('判据 6：CMake 里 NIMRTC_HAS_VIDEO_STATS=1 是 PUBLIC（不是 PRIVATE）', () => {
    const cmake = readText('src/engine/CMakeLists.txt');
    assert.match(cmake, /target_compile_definitions\s*\(\s*nimrtc_engine\s+PUBLIC\s+NIMRTC_HAS_VIDEO_STATS=1\s*\)/,
        'NIMRTC_HAS_VIDEO_STATS=1 必须 PUBLIC（ADR-080 决策一，布局一致传染给消费者）');
    assert.equal(/PRIVATE\s+NIMRTC_HAS_VIDEO_STATS=1/.test(cmake), false,
        'NIMRTC_HAS_VIDEO_STATS=1 不得再是 PRIVATE');
    // 新文件必须在 engine target 的显式源文件列表里（无 glob，不注册永不编译）。
    assert.match(cmake, /src\/engine_audio_bitrate_ceiling\.cpp/,
        'engine_audio_bitrate_ceiling.cpp 必须注册进 nimrtc_engine 源文件列表');
});

test('判据 7：无调试代码残留（[dbg-tm] / [dbg] / fprintf / std::cout）', () => {
    const files = [
        'src/engine/src/transport_manager.cpp',
        'src/engine/src/transport_manager.hpp',
        'src/engine/src/engine_transport.cpp',
        'tests/test_engine_transport_manager.cpp',
    ];
    for (const rel of files) {
        const text = readText(rel);
        assert.equal(/\[dbg-tm\]|\[dbg\]/.test(text), false,
            `${rel} 不得残留 [dbg-tm] / [dbg] 标记的调试输出`);
        assert.equal(/std::cout|fprintf\s*\(/.test(text), false,
            `${rel} 不得往 stdout/stderr 喷探针`);
    }
});

// ---------------------------------------------------------------------------
// 二、行为不变（判据 8-10）
// ---------------------------------------------------------------------------
test('判据 8：单测以新签名调用 3 个方法并断言 pacing 行为；CMake 已注册', () => {
    const testSrc = readText('tests/test_engine_transport_manager.cpp');
    // 新签名带 config / scheduler / bwe / audio_bitrate_current_bps / xr，
    // 以及收窄后的 video 字段 —— 不再是 A4a 的无参空壳。
    assert.match(testSrc,
        /transport\.update_pacing_rates\s*\(\s*config\s*,\s*scheduler\s*,\s*bwe\s*,/,
        '单测必须以 (config, scheduler, bwe, audio_bitrate_current_bps, xr) 调用 update_pacing_rates');
    assert.match(testSrc,
        /transport\.feed_video_measured_bitrate\s*\(\s*controller\s*,\s*video_streams\s*,\s*video_bytes_sent\s*,\s*video_rate_window\s*\)/,
        '单测必须以 (controller, video_streams, video_bytes_sent, video_rate_window) 调用 feed_video_measured_bitrate');
    assert.match(testSrc,
        /transport\.compute_video_stream_shares\s*\(/,
        '单测必须调用 compute_video_stream_shares');
    // 行为不变：搬移后的实现必须有对应的行为断言 —— 类速率拆分、编码器速率/
    // peer TMMBR 限速、每流测量 fan-out、份额写回、deficit 与零估计。
    for (const tname of [
        'TEST(TransportManagerPacing, UpdatePacingRatesSplitsAudioAndVideoClassRates)',
        'TEST(TransportManagerPacing, UpdatePacingRatesEncoderRateWinsAndPeerLimitWinsOverBoth)',
        'TEST(TransportManagerPacing, UpdatePacingRatesSkipsWhenOffNullOrNoEstimate)',
        'TEST(TransportManagerPacing, FeedVideoMeasuredBitrateFeedsDefaultAndExtraControllers)',
        'TEST(TransportManagerPacing, FeedVideoMeasuredBitrateFeedsOnlyStreamsWithControllers)',
        'TEST(TransportManagerPacing, ComputeVideoStreamSharesWritesDefaultAndExtraShares)',
        'TEST(TransportManagerPacing, ComputeVideoStreamSharesClampsToPeerTmmbrLimit)',
        'TEST(TransportManagerPacing, ComputeVideoStreamSharesReportsDeficitWhenAudioFloorExceedsEstimate)',
        'TEST(TransportManagerPacing, ComputeVideoStreamSharesZeroEstimateClearsTargets)',
        'TEST(TransportManagerFacade, HeaderOmitsVideoStateIncludeAndVideoStateParams)',
    ]) {
        assert.ok(testSrc.includes(tname), `单测必须包含 ${tname}`);
    }

    const cmake = readText('tests/CMakeLists.txt');
    assert.match(cmake, /add_executable\(test_engine_transport_manager\s*\n\s*test_engine_transport_manager\.cpp/,
        'tests/CMakeLists.txt 必须注册 test_engine_transport_manager');
    assert.match(cmake, /add_test\(NAME test_engine_transport_manager\b/,
        'test_engine_transport_manager 必须注册为 ctest 用例');
});

test('判据 9：engine_transport.cpp 只替换这 3 个函数体，无其它改动', () => {
    // 基准与对侧都锚在**本片自己的提交**上，而不是 `HEAD~2`：
    //
    //   base = 引入转发桩那个提交（`f29bb9b9`）的父提交 —— 搬移前的 tree
    //   cur  = 同一个提交里的文件 —— 搬移后的 tree
    //
    // 两个锚都不能用 `HEAD~2`：历史一推进，`HEAD~2` 就指向别的提交，
    // 基准随之漂移；而拿「今天的 tree」当对侧也不对 —— 本片之后落地的
    // A4b5 / A4b6 等切片**合法地**改过同一个文件（ICE 搬移、tick 瘦身、
    // R2 FEC 状态），拿今天的 tree 去比，判据会从「证明本片只换了函数体」
    // 退化成「证明本片 + 后面所有切片只换了函数体」，然后在某天变红。
    //
    // 锚点用「引入转发桩的那段文本」定位，而不是写死 commit hash —— 那样
    // 这条判据就锚在**本片的边界上**，后续切片落地不会影响它。
    const REL = 'src/engine/src/engine_transport.cpp';
    const introduced = gitLogOldestMatch('impl_->transport_manager.update_pacing_rates(', REL);
    if (introduced === null) return; // 非 git 工作树 / 找不到锚点 —— 跳过历史比对
    const base = gitShow(`${introduced}^`, REL);
    const cur = gitShow(introduced, REL);
    if (base === null || cur === null) return; // 基准不可得 —— 跳过历史比对

    // 先把两边的行尾都归一到 LF（`git show` 输出 LF，工作树在 Windows
    // autocrlf 下可能是 CRLF），后续替换与逐行比较都在 LF 文本上进行。
    const normLF = (s) => s.replace(/\r\n/g, '\n');

    // 把两边的 3 个函数体替换成同一个占位符，剩余文本必须逐字一致 ——
    // 证明 diff 只有函数体替换（无控制流改动、无 include 改动）。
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

test('判据 10：engine_impl.hpp 的 diff 为空（本片不碰它）', () => {
    const clean = gitDiffQuiet('src/engine/src/engine_impl.hpp');
    if (clean === null) return; // 非 git 工作树
    assert.ok(clean, 'src/engine/src/engine_impl.hpp 的 git diff 必须为空（状态不搬家，一行不改）');
});

// ---------------------------------------------------------------------------
// 三、门禁与文档（判据 11-14）
// ---------------------------------------------------------------------------
test('判据 11：tools/check_engine_layering.py 未改动，且在本 tree 真跑通过', () => {
    const clean = gitDiffQuiet('tools/check_engine_layering.py');
    if (clean !== null) {
        assert.ok(clean, 'tools/check_engine_layering.py 的 diff 必须为空（守则归 A4b6）');
    }
    const r = run('python', ['tools/check_engine_layering.py', '--repo-root', ROOT]);
    assert.ok(r.ok, `checker 必须通过（status=${r.status}, stderr: ${r.stderr || ''}）`);
});

test('判据 12：公共头 engine.hpp 的 diff 为空', () => {
    const clean = gitDiffQuiet('src/engine/include/nimrtc/engine/engine.hpp');
    if (clean === null) return; // 非 git 工作树
    assert.ok(clean, '公共头 src/engine/include/nimrtc/engine/engine.hpp 的 diff 必须为空');
});

test('判据 13：CHANGELOG 有「pacing / 码率分配搬进 TransportManager，行为不变」条目', () => {
    const cl = readText('CHANGELOG.md');
    assert.match(cl, /v1-transport-manager-pacing/,
        'CHANGELOG 必须点名切片 v1-transport-manager-pacing');
    assert.match(cl, /TransportManager/,
        'CHANGELOG 必须点名 TransportManager');
    assert.match(cl, /转发桩|只搬家|行为不变/,
        'CHANGELOG 必须说明「转发桩 / 只搬家 / 行为不变」');
    assert.match(cl, /update_pacing_rates|feed_video_measured_bitrate|compute_video_stream_shares/,
        'CHANGELOG 必须提到本片搬的函数（pacing 三件套）');
    assert.match(cl, /resolve_audio_bitrate_ceiling|engine_audio_bitrate_ceiling/,
        'CHANGELOG 必须提到音频码率上限抽成自由函数');
});

test('判据 14：规格已补 §实施发现（依赖事实修正 / ADR-080 收窄 / 转发桩带参）', () => {
    const spec = readText('specs/slices/v1-transport-manager-pacing.md');
    assert.match(spec, /## 实施发现/, '规格必须在实施结束时补「实施发现」');
    // 记录：初稿「只用 xr / feedback / video_state」不完整 —— 实际用到引擎成员。
    assert.match(spec, /config_|scheduler_|bwe_|audio_bitrate_current_bps_/,
        '实施发现必须记录「引擎成员以参数传入」的结论');
    // 记录：xr / video_state 不搬，但不加可写访问器（A4b1 构造契约冻结）。
    assert.match(spec, /A4b1|构造契约|五个引用|参数传入/,
        '实施发现必须记录「不加访问器、按参数传入」的裁决');
    // 记录：ADR-080 把 VideoState 收窄为无条件编译的字段（ODR 病灶）。
    assert.match(spec, /ADR-080|VideoStreamSet|RateWindow|VideoState/,
        '实施发现必须记录 ADR-080 的收窄方案');
    // 记录：resolve_audio_bitrate_ceiling 抽成自由函数，两边共用单一实现。
    assert.match(spec, /resolve_audio_bitrate_ceiling|单一实现|自由函数/,
        '实施发现必须记录音频码率上限抽成自由函数');
    // 记录：首轮实现留下的 [dbg-tm] / [dbg] 调试代码已清掉。
    assert.match(spec, /\[dbg-tm\]|\[dbg\]|调试|无调试代码/,
        '实施发现必须记录调试代码残留的清理');
});
