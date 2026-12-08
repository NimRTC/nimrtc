// 验收测试 —— 切片 v1-transport-manager-scaffold
//（A4a：建 TransportManager 骨架 —— 类 + 纪律 + 空实现 + 单测）
//
// 门禁②要求：每一条验收标准对应一条「真正跑起来」的用例，不能是 todo/skip。
// 本文件把 specs/slices/v1-transport-manager-scaffold.md §验收标准 的 14 条
// 逐条落成真实断言。验证手段有三族：
//
//   ① 读源码 / 读 CMake / 读文档做静态断言（类存在、header 纪律、方法都有定义、
//      单测覆盖每个公开方法、CMake 注册、CHANGELOG、规格 §实施发现）；
//   ② 真跑 `tools/check_engine_layering.py` / `scripts/api_freeze_scan.js` /
//      `scripts/check_api_manifest.py`，断言守则与公共头冻结在本 tree 通过
//      （判据 11 / 12）；
//   ③ 用 `git diff` 断言只读文件零改动（判据 9 / 11 的公共头半边）。
//
// 判据 6 / 7 / 10（引擎 target 编译链接、新增单测的 ctest、既有传输测试的 ctest
// 回归）是**另一维度**：本文件断言 CMake 注册与测试源结构，实际执行由门禁②的
// 全量 build + ctest 腿覆盖（与 v1-rtcp-processor-collaborator 的判据 4/6
// 处理方式一致）。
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

// ---------------------------------------------------------------------------
// 一、文件与纪律（判据 1-5）
// ---------------------------------------------------------------------------
//
// These are *concrete* backend type names.  The bare names `DtlsSession`
// and `SrtpContext` are matched as **whole tokens**, not as substrings:
// `class IDtlsSession;` and `class SrtpContext;` are the forward
// declarations of the *interfaces* the collaborator speaks, and the
// A4b contract requires both to be present in the header.  A substring
// match would flag `IDtlsSession` as the concrete `DtlsSession` backend
// and the header would be un-fixable — the interface names are
// mandatory, so the forbidden list has to name the concrete backends
// only.
//
// The concrete DTLS backend is `DtlsSessionWolfSSL`; the concrete SRTP
// backend is libsrtp (`libsrtp`).
//
// A later slice (A4b5, `v1-transport-manager-ice`) widened this header's
// contract: the collaborator now holds the DTLS session and the SRTP
// context, so it forward-declares `nimrtc::dtls::IDtlsSession`,
// `nimrtc::srtp::SrtpContext` and `nimrtc::rtp::PacketView`.  Those three
// are **interfaces / seam types**, not concrete backends, so they are not
// forbidden here either — the check is about *backends*, and a
// forward declaration of an interface is exactly how the header is
// supposed to speak the `plugins::` seam.
const FORBIDDEN_BACKEND_TYPES = [
    'ice::IceTransport', 'DtlsSessionWolfSSL', 'libsrtp',
];

// A whole-token match on a C++ identifier: the character before and
// after must not be an identifier character.
function containsToken(text, token) {
    let from = 0;
    for (;;) {
        const i = text.indexOf(token, from);
        if (i < 0) return false;
        const before = i > 0 ? text[i - 1] : ' ';
        const after = i + token.length < text.length ? text[i + token.length] : ' ';
        const isWord = (c) => /[A-Za-z0-9_]/.test(c);
        if (!isWord(before) && !isWord(after)) return true;
        from = i + 1;
    }
}

// 规格 §设计 钉死的公开方法契约面 —— A4b 会照此签名搬实现。
const PUBLIC_METHODS = [
    'init_bwe_scheduler', 'feed_bwe_from_net_feedback', 'shutdown_bwe_scheduler',
    'init_transport_strategy', 'init_transport_session',
    'init_dtls_handshake',
    'drain_dtls', 'maybe_install_srtp_keys',
    'update_ice_send_gate', 'poll_ice_recovery',
    'on_transport_recv',
];

test('判据 1：transport_manager.hpp 存在，且代码里不含任何具体后端类型名', () => {
    assert.ok(exists('src/engine/src/transport_manager.hpp'),
        'transport_manager.hpp 必须存在');
    const code = sanitized(readText('src/engine/src/transport_manager.hpp'));
    const hit = FORBIDDEN_BACKEND_TYPES.find((s) => containsToken(code, s));
    assert.equal(hit, undefined,
        `transport_manager.hpp 的代码（去注释/字符串后）不得含具体后端类型，发现：${hit}`);
});

test('判据 2：header 不含 engine_impl.hpp 内容 / NimRTCEngine::Impl / impl_->', () => {
    const code = sanitized(readText('src/engine/src/transport_manager.hpp'));
    assert.equal(code.includes('#include "engine_impl.hpp"'), false,
        'header 不得 include 只读 engine_impl.hpp');
    assert.equal(code.includes('NimRTCEngine::Impl'), false,
        'header 不得命名 NimRTCEngine::Impl');
    assert.equal(code.includes('impl_->'), false,
        'header 不得出现 impl_->');
    // 纪律的另一半：不得 include 任何具体模块头（ice / dtls / srtp）。
    assert.equal(code.includes('#include <nimrtc/ice/'), false);
    assert.equal(code.includes('#include <nimrtc/dtls/'), false);
    assert.equal(code.includes('#include <nimrtc/srtp/'), false);
});

test('判据 3：header 顶部注释含 "no concrete backend type" 声明', () => {
    const text = readText('src/engine/src/transport_manager.hpp');
    // 草案里的原话是 "Contains **no** concrete backend type"——粗体记号在 no 两侧，
    // 所以容许 0~2 个星号。
    assert.match(text, /no\*{0,2} concrete backend type/,
        '顶部注释必须包含 no concrete backend type 声明');
});

test('判据 4：transport_manager.cpp 存在，每个声明的方法都有定义', () => {
    assert.ok(exists('src/engine/src/transport_manager.cpp'),
        'transport_manager.cpp 必须存在');
    const cpp = sanitized(readText('src/engine/src/transport_manager.cpp'));
    for (const m of PUBLIC_METHODS) {
        assert.match(cpp, new RegExp(`TransportManager::${m}\\s*\\(`),
            `${m} 必须有定义（TransportManager::${m}(...)）`);
    }
});

// ---------------------------------------------------------------------------
// 二、可编译、可测（判据 6-8；6/7 的实际执行由门禁 build + ctest 腿覆盖）
// ---------------------------------------------------------------------------
test('判据 5/6：transport_manager.cpp 已注册进 engine target，单测已注册为 ctest 用例', () => {
    const engineCmake = readText('src/engine/CMakeLists.txt');
    assert.match(engineCmake, /add_library\(nimrtc_engine[\s\S]*src\/transport_manager\.cpp/,
        'engine target 必须追加 transport_manager.cpp');
    const testsCmake = readText('tests/CMakeLists.txt');
    assert.match(testsCmake,
        /add_executable\(test_engine_transport_manager\s*\n\s*test_engine_transport_manager\.cpp/,
        'tests/CMakeLists.txt 必须注册 test_engine_transport_manager');
    assert.match(testsCmake, /add_test\(NAME test_engine_transport_manager\b/,
        'test_engine_transport_manager 必须注册为 ctest 用例');
});

test('判据 7：单测至少验证「能构造并调用每个公开方法不崩」', () => {
    const testSrc = readText('tests/test_engine_transport_manager.cpp');
    // The collaborator is `detail::TransportManager` and the test file
    // lives inside `namespace nimrtc::engine::detail`, so the bare name
    // `TransportManager` is the qualified one.  It may be declared with
    // either initialiser syntax:
    //     TransportManager transport(...);
    //     TransportManager transport{...};
    assert.match(testSrc,
        /TransportManager\s+transport\s*[;{]/,
        '单测必须构造 detail::TransportManager');
    assert.match(testSrc, /SessionState\s+state\s*;/, '单测必须构造 SessionState');
    for (const m of PUBLIC_METHODS) {
        assert.match(testSrc, new RegExp(`transport\\.${m}\\s*\\(`),
            `单测必须调用 ${m}（transport.${m}(...)）`);
    }
});

// ---------------------------------------------------------------------------
// 三、零行为变更（判据 9-10；10 的实际执行由门禁全量 ctest 腿覆盖）
// ---------------------------------------------------------------------------
test('判据 9：src/engine/src/ 的只读文件 diff 为空，engine CMakeLists 只增不删', () => {
    // 判据的本意是「**本片**没碰这些只读文件」。
    //
    // 锚点是**本片自己的提交区间**，不是工作树。工作树是当下这一刻的
    // 状态：任何切片（后来的 A4b2–A4b6、Track R……）合法地改了
    // `engine_transport.cpp` 之后，这个断言就红了 —— 红的不是本片的
    // 行为，是「别的切片在本片之后合法地动了这个文件」。
    //
    // 本片的区间是它自己的四个提交：骨架 header、空实现、单测、
    // 验收与文档。区间内这些只读文件一个字节都没变。
    const SLICE_RANGE = ['6b88cbb7', '094dd5ba'];  // newest, oldest
    for (const rel of [
        'src/engine/src/engine_transport.cpp',
        'src/engine/src/engine_impl.hpp',
        'src/engine/src/engine.cpp',
        'src/engine/src/engine_session_state.hpp',
    ]) {
        const r = spawnSync('git',
            ['diff', '--quiet', '--exit-code', `${SLICE_RANGE[1]}..${SLICE_RANGE[0]}`, '--', rel],
            { cwd: ROOT, encoding: 'utf8' });
        if (r.error) continue; // 非 git 工作树
        assert.equal(r.status, 0,
            `${rel} 在本片的提交区间内必须零改动（本片不许碰只读文件）`);
    }
    // engine CMakeLists 只允许追加 transport_manager.cpp，不许有删除行。
    const r = spawnSync('git',
        ['diff', `${SLICE_RANGE[1]}..${SLICE_RANGE[0]}`, '--', 'src/engine/CMakeLists.txt'],
        { cwd: ROOT, encoding: 'utf8' });
    if (r.error) return;
    const removed = (r.stdout || '').split('\n').filter((l) => l.startsWith('-') && !l.startsWith('---'));
    assert.equal(removed.length, 0,
        `src/engine/CMakeLists.txt 只能追加，不得删除既有行：${removed.join('')}`);
});

test('判据 10：既有传输相关单测源存在且已注册（ctest 回归由门禁②全量腿覆盖）', () => {
    for (const rel of [
        'tests/test_dtls_over_udp_loopback.cpp',
        'tests/test_dtls_over_arq_udp.cpp',
        'tests/test_srtp_over_dtls_over_arq_udp.cpp',
        'tests/test_rtp_srtp_arq_e2e.cpp',
        'src/engine/tests/test_engine_ice_recovery.cpp',
    ]) {
        assert.ok(exists(rel), `${rel} 必须存在`);
    }
    const cmake = readText('tests/CMakeLists.txt');
    for (const t of ['test_dtls_over_udp_loopback', 'test_dtls_over_arq_udp',
                     'test_srtp_over_dtls_over_arq_udp', 'test_rtp_srtp_arq_e2e']) {
        assert.match(cmake, new RegExp(`add_arq_e2e_test\\(${t}\\b`),
            `${t} 必须注册为 ctest 用例`);
    }
});

// ---------------------------------------------------------------------------
// 四、公共头与门禁（判据 11-12）
// ---------------------------------------------------------------------------
test('判据 11：公共头 diff 为空；api_freeze_scan.js / check_api_manifest.py 真跑通过', () => {
    const clean = gitDiffQuiet('src/engine/include/nimrtc/engine/engine.hpp');
    if (clean !== null) {
        assert.ok(clean, '公共头 src/engine/include/nimrtc/engine/engine.hpp 的 diff 必须为空');
    }
    const node = run('node', ['scripts/api_freeze_scan.js', '--no-md']);
    assert.ok(node.ok, `api_freeze_scan.js 必须通过（status=${node.status}, stderr: ${node.stderr || ''}）`);
    const py = run('python', ['scripts/check_api_manifest.py']);
    assert.ok(py.ok, `check_api_manifest.py 必须通过（status=${py.status}, stderr: ${py.stderr || ''}）`);
});

test('判据 12：tools/check_engine_layering.py 未改动，且在本 tree 真跑通过', () => {
    const clean = gitDiffQuiet('tools/check_engine_layering.py');
    if (clean !== null) {
        assert.ok(clean, 'tools/check_engine_layering.py 的 diff 必须为空（守则归 A4b）');
    }
    const r = run('python', ['tools/check_engine_layering.py', '--repo-root', ROOT]);
    assert.ok(r.ok, `checker 必须通过（status=${r.status}, stderr: ${r.stderr || ''}）`);
});

// ---------------------------------------------------------------------------
// 五、文档（判据 13-14）
// ---------------------------------------------------------------------------
test('判据 13：CHANGELOG 有「新增 detail::TransportManager 协作类骨架」条目', () => {
    const cl = readText('CHANGELOG.md');
    assert.match(cl, /新增 `?detail::TransportManager`? 协作类骨架/);
    assert.match(cl, /v1-transport-manager-wireup/);
});

test('判据 14：规格已补 §实施发现', () => {
    const spec = readText('specs/slices/v1-transport-manager-scaffold.md');
    assert.match(spec, /## 实施发现/, '规格必须在实施结束时补「实施发现」');
});
