// 验收测试 —— 切片 v1-transport-manager-tick
//（A4b6：把 tick() 瘦身成纯委托 + 新增 TransportManager 分层守则 + 补齐回归与验收）
//
// 门禁②要求：每一条验收标准对应一条「真正跑起来」的用例，不能是 todo/skip。
// 本文件把 specs/slices/v1-transport-manager-tick.md §验收标准 的 10 条
// 逐条落成真实断言。验证手段有五族：
//
//   ① 读源码做静态断言（tick() 体的实测行数与委托调用、engine_transport.cpp
//      全文无具体后端类型名、守则表与豁免表、单测覆盖 + CMake 注册、
//      engine_impl.hpp 行数预算）；
//   ② 用 `git diff` 断言公共头 engine.hpp 零改动（判据 8）；
//   ③ 真跑 `tools/check_engine_layering.py`（含 --self-test），断言守则在本
//      tree 通过、且能失败（判据 4 / 5）；
//   ④ 真跑 API 冻结脚本 api_freeze_scan.js / check_api_manifest.py（判据 8）；
//   ⑤ 读文档断言 CHANGELOG 条目与规格 §实施发现（判据 9 / 10）。
//
// 判据 6 的「全量 ctest 全绿」是另一维度：本文件断言单测源结构与 CMake 注册，
// 实际执行由门禁②的全量 build + ctest 腿覆盖（与 v1-transport-manager-pacing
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

/** 词界匹配：`\bDtlsSession\b` 不命中 `IDtlsSession` / `FakeDtlsSession`。 */
function findsAnyRe(text, regexes) {
    return regexes.find((re) => re.test(text)) ?? null;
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
 * number of occurrences of the string; the newest one is the commit that
 * added it.  This is the anchor for "the rule was ADDED, not rewritten":
 * it names the commit that introduced the rule rather than a fixed
 * distance from HEAD, which would drift every time anything else is
 * committed.
 */
function gitLogFirstMatch(flag, needle, rel) {
    const r = spawnSync('git',
        ['log', `--${flag}${needle}`, '--format=%H', '--', rel],
        { cwd: ROOT, encoding: 'utf8' });
    if (r.error || r.status !== 0) return null;
    const first = (r.stdout || '').split(/\r?\n/).filter(Boolean)[0];
    return first || null;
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

/**
 * 函数体的「物理行数」：从签名行（含 '{'）到配对的 '}' 行，闭区间行数。
 * 与 §实施发现记录的起点/终点口径一致（起点 232-637 = 406 行）。
 */
function rawBodySpan(src, sigRe) {
    const m = sigRe.exec(src);
    if (!m) return null;
    const openIdx = m.index + m[0].length - 1;
    const closeIdx = matchBrace(src, openIdx);
    if (closeIdx === -1) return null;
    const startLine = src.slice(0, openIdx).split('\n').length - 1;   // 0 基 -> 1 基
    const endLine = src.slice(0, closeIdx).split('\n').length - 1;
    return endLine - startLine + 1;
}

// ---------------------------------------------------------------------------
// 一、tick() 收口（判据 1-3）
// ---------------------------------------------------------------------------

// 词界匹配的具体后端类型名（`\b` 排除 IDtlsSession / FakeDtlsSession 等接口/测试替身）。
const BACKEND_RE = [
    /\bice::IceTransport\b/,
    /\bDtlsSessionWolfSSL\b/,
    /\bDtlsSession\b/,
    /\bSrtpContext\b/,
];

const TICK_SIG = /int NimRTCEngine::tick\(\) noexcept \{/;

test('判据 1：tick() 体显著低于起点（实测 406 → 254 行）', () => {
    const cpp = readText('src/engine/src/engine_transport.cpp');
    const span = rawBodySpan(cpp, TICK_SIG);
    assert.ok(span !== null, 'tick() 必须在 engine_transport.cpp 有定义');
    // 「显著低于起点」的硬上限：406 行的 3/4 ≈ 305，这里取 300。
    assert.ok(span <= 300,
        `tick() 体必须显著低于起点（≤ 300 行，实测 ${span}）`);

    // 与规格 §实施发现记录的实测值交叉验证：终点必须显著小于起点。
    const spec = readText('specs/slices/v1-transport-manager-tick.md');
    const startMatch = /起点实测\s*(\d+)/.exec(spec);
    const endMatch = /终点实测\s*(\d+)/.exec(spec);
    if (startMatch && endMatch) {
        const start = Number(startMatch[1]);
        const end = Number(endMatch[1]);
        assert.ok(end <= 300, `规格记录的终点必须显著低于起点（终点 ${end}）`);
        assert.ok(start > end, `规格记录的起点（${start}）必须大于终点（${end}）`);
        // 实测行数不得明显超过规格记录的终点（容忍 clang-format 折行漂移）。
        assert.ok(span <= end + 5,
            `实测体（${span}）不得明显超过规格记录的终点（${end}）`);
    }
});

test('判据 2：tick() 体内（去注释/字符串）不再有具体 ICE/DTLS/SRTP 后端类型名', () => {
    const cpp = readText('src/engine/src/engine_transport.cpp');
    const body = bodyOf(cpp, TICK_SIG);
    assert.ok(body !== null, 'tick() 必须存在');
    const hit = findsAnyRe(body, BACKEND_RE);
    assert.equal(hit, null, `tick() 体不得含具体后端类型名，发现：${hit}`);
});

test('判据 3：engine_transport.cpp 全文（去注释/字符串）不再有具体后端类型名', () => {
    const code = sanitized(readText('src/engine/src/engine_transport.cpp'));
    const hit = findsAnyRe(code, BACKEND_RE);
    assert.equal(hit, null,
        `engine_transport.cpp 不得含具体 ICE/DTLS/SRTP 后端类型名，发现：${hit}`);
});

// ---------------------------------------------------------------------------
// 二、守则（判据 4-5）
// ---------------------------------------------------------------------------
test('判据 4：check_engine_layering.py 新增 TransportManager 守则，并在本 tree 真跑通过', () => {
    const tool = readText('tools/check_engine_layering.py');
    // 守则的三件套：符号表 + 豁免表 + 检查/报告函数。
    assert.match(tool, /TRANSPORT_CONCENTRATED_SYMBOLS/,
        '守则必须定义 TRANSPORT_CONCENTRATED_SYMBOLS');
    assert.match(tool, /TRANSPORT_CONCENTRATION_EXEMPTIONS/,
        '守则必须定义 TRANSPORT_CONCENTRATION_EXEMPTIONS');
    assert.match(tool, /def check_transport_concentration/, '守则必须实现 check_transport_concentration');
    assert.match(tool, /def report_transport_concentration/, '守则必须实现 report_transport_concentration');
    // 4 个具体后端符号必须都在表里，且 owner 是 transport_manager.cpp。
    for (const sym of ['ice::IceTransport', 'DtlsSessionWolfSSL', 'DtlsSession', 'SrtpContext']) {
        assert.match(tool,
            new RegExp(`"${sym}":\\s*"transport_manager\\.cpp"`),
            `守则表必须包含 ${sym} -> transport_manager.cpp`);
    }
    // 唯一豁免：engine_transport_stats.cpp 可命名 DtlsSession（state_name）。
    assert.match(tool,
        /\("engine_transport_stats\.cpp", "DtlsSession"\)/,
        '豁免表必须允许 engine_transport_stats.cpp 命名 DtlsSession');
    // 守则只扫 .cpp（spec §二：.hpp 前置声明豁免）。
    assert.match(tool, /path\.suffix\s*!=\s*"\.cpp"/,
        '守则必须显式只扫 .cpp 文件（.hpp 前置声明豁免）');

    // 真跑通过：本 tree 上守则必须无残留。
    const r = run('python', ['tools/check_engine_layering.py', '--repo-root', ROOT, '--verbose']);
    assert.ok(r.ok,
        `守则必须在本 tree 通过（status=${r.status}, stderr: ${r.stderr || ''}）`);
    assert.match(r.stdout + r.stderr, /TransportManager concentration: OK/,
        'verbose 输出必须报告 TransportManager 守则 OK');
    // 自测也通过：一个不能失败的守则是装饰品。
    const st = run('python', ['tools/check_engine_layering.py', '--self-test']);
    assert.ok(st.ok,
        `守则自测必须通过（status=${st.status}, stderr: ${st.stderr || ''}）`);
});

test('判据 5：守则只新增，不改动已有规则', () => {
    const tool = readText('tools/check_engine_layering.py');
    // 既有三条规则原样仍在：模块豁免表、Decision 4 集中、§4.3 行数预算。
    assert.match(tool, /ALWAYS_ALLOWED\s*=\s*frozenset\(\{"core", "plugins", "engine"\}\)/,
        'ALWAYS_ALLOWED 不得改动');
    assert.match(tool, /"rtp::PacketBuilder":\s*"rtp_packetizer\.cpp"/,
        'rtp::PacketBuilder 仍集中在 rtp_packetizer.cpp（Decision 4 未动）');
    assert.match(tool, /"rtp::demux_rtcp":\s*"rtcp_processor\.cpp"/,
        'RTCP 符号仍集中在 rtcp_processor.cpp（Decision 4 未动）');
    assert.match(tool, /STATE_HEADER_MAX_LINES\s*=\s*400/,
        'engine_impl.hpp 行数预算不得改动');
    // 与搬移前比较：守则表不在其中。
    //
    // 这里的锚点是**引入守则的那次提交**，不是「HEAD~3」。`HEAD~3` 是个
    // 固定距离的窗口：守则落地之后每多一次提交，这个窗口就往回多退一格，
    // 于是任何不相关的提交（哪怕只是补一份 spec 的实施发现）都会让
    // 「守则不在里面」变成假，验收就红了 —— 红的不是行为，是历史距离。
    //
    // 判据 5 的本意是「守则是**新增**的，不是改写已有规则」，那就直接对着
    // 守则的引入点问：它的父提交里还没有这张表。锚点用 `git log -S` 找，
    // 找不到（守则还没落地）就跳过这一半 —— 那种情况下守则本身的存在性
    // 断言已经在上面失败了。
    const introduced = gitLogFirstMatch('-S', 'TRANSPORT_CONCENTRATED_SYMBOLS',
        'tools/check_engine_layering.py');
    if (introduced !== null) {
        const base = gitShow(`${introduced}^`, 'tools/check_engine_layering.py');
        if (base !== null) {
            assert.equal(base.includes('TRANSPORT_CONCENTRATED_SYMBOLS'), false,
                '守则引入前的守则工具不得包含 TransportManager 守则（只新增）');
        }
    }
});

// ---------------------------------------------------------------------------
// 三、行为不变（判据 6-8）
// ---------------------------------------------------------------------------
test('判据 6：单测覆盖 3 个新委托方法 + CMake 注册（全量 ctest 由门禁覆盖）', () => {
    const testSrc = readText('tests/test_engine_transport_manager.cpp');
    // 三个新方法都被直接调用（参数传入模式，A4b2）。
    assert.match(testSrc, /transport\.push_bwe_estimate_to_scheduler\s*\(/,
        '单测必须调用 push_bwe_estimate_to_scheduler');
    assert.match(testSrc, /transport\.compute_video_stream_shares_from_bwe\s*\(/,
        '单测必须调用 compute_video_stream_shares_from_bwe');
    assert.match(testSrc, /transport\.drain_scheduler\s*\(/,
        '单测必须调用 drain_scheduler');
    // 行为不变：8 个新用例覆盖 TMMBR 限速 / 零估计跳过 / 拆分写回 / Q5 闸。
    for (const tname of [
        'TEST(TransportManagerTick, PushBweEstimateToSchedulerPushesUnclampedEstimate)',
        'TEST(TransportManagerTick, PushBweEstimateToSchedulerClampsToPeerTmmbrLimit)',
        'TEST(TransportManagerTick, PushBweEstimateToSchedulerSkipsZeroOrNull)',
        'TEST(TransportManagerTick, ComputeVideoStreamSharesFromBweSplitsLikeTheDirectCall)',
        'TEST(TransportManagerTick, ComputeVideoStreamSharesFromBweClampsBudgetToPeerLimit)',
        'TEST(TransportManagerTick, ComputeVideoStreamSharesFromBweSkipsZeroEstimateAndNullBwe)',
        'TEST(TransportManagerTick, DrainSchedulerSendsDrainedPacketsOverIce)',
        'TEST(TransportManagerTick, DrainSchedulerSkipsWhenSendBlockedOrNull)',
    ]) {
        assert.ok(testSrc.includes(tname), `单测必须包含 ${tname}`);
    }

    const cmake = readText('tests/CMakeLists.txt');
    assert.match(cmake, /add_executable\(test_engine_transport_manager\s*\n\s*test_engine_transport_manager\.cpp/,
        'tests/CMakeLists.txt 必须注册 test_engine_transport_manager');
    assert.match(cmake, /add_test\(NAME test_engine_transport_manager\b/,
        'test_engine_transport_manager 必须注册为 ctest 用例');
});

test('判据 7：engine_impl.hpp 行数 ≤ 400', () => {
    const text = readText('src/engine/src/engine_impl.hpp');
    const newlines = (text.match(/\n/g) || []).length;
    assert.ok(newlines <= 400,
        `engine_impl.hpp 必须 ≤ 400 行（wc -l 实测 ${newlines}）`);
});

test('判据 8：公共头 engine.hpp 零 diff；API 冻结脚本通过', () => {
    const clean = gitDiffQuiet('src/engine/include/nimrtc/engine/engine.hpp');
    if (clean !== null) {
        assert.ok(clean, '公共头 src/engine/include/nimrtc/engine/engine.hpp 的 diff 必须为空');
    }
    const freeze = run('node', ['scripts/api_freeze_scan.js']);
    assert.ok(freeze.ok,
        `api_freeze_scan.js 必须通过（status=${freeze.status}, stderr: ${freeze.stderr || ''}）`);
    const manifest = run('python', ['scripts/check_api_manifest.py']);
    assert.ok(manifest.ok,
        `check_api_manifest.py 必须通过（status=${manifest.status}, stderr: ${manifest.stderr || ''}）`);
});

// ---------------------------------------------------------------------------
// 四、文档（判据 9-10）
// ---------------------------------------------------------------------------
test('判据 9：CHANGELOG 有「ICE / DTLS / SRTP 编排收进 TransportManager 协作类，行为不变」条目', () => {
    const cl = readText('CHANGELOG.md');
    assert.match(cl, /v1-transport-manager-tick/,
        'CHANGELOG 必须点名切片 v1-transport-manager-tick');
    assert.match(cl, /TransportManager/,
        'CHANGELOG 必须点名 TransportManager');
    assert.match(cl, /转发桩|只搬家|行为不变/,
        'CHANGELOG 必须说明「转发桩 / 只搬家 / 行为不变」');
    assert.match(cl, /tick\(\)/,
        'CHANGELOG 必须提到 tick() 瘦身');
    assert.match(cl, /守则|分层|check_engine_layering/,
        'CHANGELOG 必须提到 TransportManager 分层守则');
});

test('判据 10：规格已补 §实施发现（tick 起终点 / 委托清单 / 守则豁免）', () => {
    const spec = readText('specs/slices/v1-transport-manager-tick.md');
    assert.match(spec, /## 实施发现/, '规格必须在实施结束时补「实施发现」');
    // tick() 起点与终点行数（实测值）。
    assert.match(spec, /起点实测\s*\d+/, '实施发现必须记录 tick() 起点行数');
    assert.match(spec, /终点实测\s*\d+/, '实施发现必须记录 tick() 终点行数');
    // 拆出的委托方法清单（三个）。
    assert.match(spec, /push_bwe_estimate_to_scheduler/, '实施发现必须列出委托方法 push_bwe_estimate_to_scheduler');
    assert.match(spec, /compute_video_stream_shares_from_bwe/, '实施发现必须列出委托方法 compute_video_stream_shares_from_bwe');
    assert.match(spec, /drain_scheduler/, '实施发现必须列出委托方法 drain_scheduler');
    // 守则的豁免写法：只扫 .cpp、owner 文件、engine_transport_stats.cpp 豁免。
    assert.match(spec, /transport_manager\.cpp/, '实施发现必须记录守则的 owner 文件');
    assert.match(spec, /engine_transport_stats\.cpp/, '实施发现必须记录守则的豁免文件');
    assert.match(spec, /DtlsSession/, '实施发现必须记录守则的豁免符号');
    assert.match(spec, /\.cpp|只扫|仅扫/, '实施发现必须记录守则只扫 .cpp（.hpp 前置声明豁免）');
});
