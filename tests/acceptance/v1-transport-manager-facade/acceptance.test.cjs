// 验收测试 —— 切片 v1-transport-manager-facade
//（A4b1：给 TransportManager 装上指向引擎传输状态的窄访问器 —— 状态不搬家）
//
// 门禁②要求：每一条验收标准对应一条「真正跑起来」的用例，不能是 todo/skip。
// 本文件把 specs/slices/v1-transport-manager-facade.md §验收标准 的 14 条
// 逐条落成真实断言。验证手段有三族：
//
//   ① 读源码 / 读 CMake / 读文档做静态断言（5 个访问器的声明与实现、header 纪律
//      与前置声明、Impl 五个成员仍在、engine_impl.hpp 行数 ≤ 400、单测覆盖访问器、
//      CMake 注册、CHANGELOG、规格 §实施发现）；
//   ② 真跑 `tools/check_engine_layering.py` / `scripts/api_freeze_scan.js` /
//      `scripts/check_api_manifest.py`，断言守则与公共头冻结在本 tree 通过
//      （判据 11 / 12）；
//   ③ 用 `git diff` 断言只读文件零改动（判据 6 / 7 / 9，以及判据 5 的成员声明半边）。
//
// 判据 8 的「全量 ctest 全绿」是另一维度：本文件断言单测源结构与 CMake 注册，
// 实际执行由门禁②的全量 build + ctest 腿覆盖（与 v1-transport-manager-scaffold
// 判据 6/7 的处理方式一致）。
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

// The A4b1 facade slice's own commit range: the commit that added the
// narrow accessors, and the commit that injected them into the engine
// impl header.
//
// These assertions are about **this slice**, so they are anchored on this
// slice's own commits rather than on the working tree.  The working tree
// is "right now": later slices (A4b2-A4b6, Track R) legitimately changed
// `engine_transport.cpp` and the other transport TUs, so a working-tree
// diff turns red on **their** work — the red is not about this slice's
// behaviour, it is about the passage of time.
const SLICE_RANGE = ['45009dcc', '40cbe6c2'];  // newest, oldest

/** True when `rel` is unchanged across the slice's commit range. */
function gitSliceDiffQuiet(rel) {
    const r = spawnSync('git',
        ['diff', '--quiet', '--exit-code', `${SLICE_RANGE[1]}..${SLICE_RANGE[0]}`, '--', rel],
        { cwd: ROOT, encoding: 'utf8' });
    if (r.error) return null; // 非 git 工作树
    return r.status === 0;
}

/** `git diff` 中被删除的行（去掉 diff 自身的 `---` 标记行）。 */
function gitRemovedLines(rel) {
    const r = spawnSync('git', ['diff', '--', rel], { cwd: ROOT, encoding: 'utf8' });
    if (r.error) return [];
    return (r.stdout || '').split('\n').filter((l) => l.startsWith('-') && !l.startsWith('---'));
}

/** The removed lines across the slice's own commit range. */
function gitSliceRemovedLines(rel) {
    const r = spawnSync('git',
        ['diff', `${SLICE_RANGE[1]}..${SLICE_RANGE[0]}`, '--', rel],
        { cwd: ROOT, encoding: 'utf8' });
    if (r.error) return [];
    return (r.stdout || '').split('\n').filter((l) => l.startsWith('-') && !l.startsWith('---'));
}

// ---------------------------------------------------------------------------
// 一、门面正确（判据 1-4）
// ---------------------------------------------------------------------------
// A4b1：`SrtpContext` / `IDtlsSession` 允许以前置声明形式出现在 header（spec §二），
// 所以不再整名禁止；禁止的是具体后端类型 / libsrtp 实现，以及任何**定义**。
const FORBIDDEN_BACKEND_TYPES = [
    'ice::IceTransport', 'DtlsSessionWolfSSL', 'libsrtp',
];

const ACCESSORS = [
    ['dtls_session',      'std::weak_ptr<nimrtc::dtls::IDtlsSession>&'],
    ['srtp_context',      'std::unique_ptr<nimrtc::srtp::SrtpContext>&'],
    ['transport_session', 'TransportSession&'],
    ['security_state',    'detail::SecurityState&'],
    ['feedback_state',    'detail::FeedbackState&'],
];

// 规格 §设计 钉死的公开方法契约面 —— A4b 会照此签名搬实现。
const PUBLIC_METHODS = [
    'init_bwe_scheduler', 'feed_bwe_from_net_feedback', 'shutdown_bwe_scheduler',
    'init_transport_strategy', 'init_transport_session',
    'init_dtls_handshake',
    'drain_dtls', 'maybe_install_srtp_keys',
    'update_ice_send_gate', 'poll_ice_recovery',
    'on_transport_recv',
];

test('判据 1：transport_manager.hpp 声明 5 个访问器，返回类型均为可写引用（&）', () => {
    const hpp = readText('src/engine/src/transport_manager.hpp');
    for (const [name, ret] of ACCESSORS) {
        assert.match(hpp, new RegExp(`${ret}\\s+${name}\\s*\\(\\s*\\)\\s*;`),
            `header 必须声明 ${name}()，返回 ${ret}`);
    }
});

test('判据 2：transport_manager.cpp 实现 5 个访问器，返回注入进来的同一对象', () => {
    const cpp = sanitized(readText('src/engine/src/transport_manager.cpp'));
    const member = {
        dtls_session: 'impl_->dtls',
        srtp_context: 'impl_->srtp',
        transport_session: 'impl_->session',
        security_state: 'impl_->security',
        feedback_state: 'impl_->feedback',
    };
    for (const [name, ret] of ACCESSORS) {
        assert.match(cpp, new RegExp(`TransportManager::${name}\\s*\\(\\s*\\)\\s*\\{\\s*return\\s+${member[name]}\\s*;\\s*\\}`),
            `${name}() 必须定义，且返回注入的 ${member[name]}（引用成员，非拷贝）`);
        assert.match(cpp, new RegExp(`\\b${ret.replaceAll('/', '\\/')}\\s+TransportManager::${name}`),
            `${name}() 定义处返回类型必须是 ${ret}`);
    }
});

test('判据 3：header 不含 engine_impl.hpp 内容 / NimRTCEngine::Impl / impl_->', () => {
    const code = sanitized(readText('src/engine/src/transport_manager.hpp'));
    assert.equal(code.includes('#include "engine_impl.hpp"'), false,
        'header 不得 include engine_impl.hpp');
    assert.equal(code.includes('NimRTCEngine::Impl'), false,
        'header 不得命名 NimRTCEngine::Impl');
    assert.equal(code.includes('impl_->'), false,
        'header 不得出现 impl_->');
    assert.equal(code.includes('#include <nimrtc/ice/'), false);
    assert.equal(code.includes('#include <nimrtc/srtp/'), false);
});

test('判据 4：header 只允许 SrtpContext / IDtlsSession 前置声明，不含任何定义或具体后端', () => {
    const code = sanitized(readText('src/engine/src/transport_manager.hpp'));
    // 两个类型都只允许前置声明，不得出现定义。
    for (const fwd of ['class IDtlsSession;', 'class SrtpContext;']) {
        assert.ok(code.includes(fwd), `header 必须前置声明 ${fwd}`);
    }
    assert.equal(code.includes('SrtpContext {'), false,
        'header 不得定义 SrtpContext');
    assert.equal(code.includes('IDtlsSession {'), false,
        'header 不得定义 IDtlsSession');
    // 具体后端类型 / libsrtp 实现，任何形式都不得出现。
    const hit = findsAny(code, FORBIDDEN_BACKEND_TYPES);
    assert.equal(hit, null,
        `header 代码（去注释/字符串后）不得含具体后端类型，发现：${hit}`);
});

// ---------------------------------------------------------------------------
// 二、状态没被搬走（判据 5-7）
// ---------------------------------------------------------------------------
const IMPL_TRANSPORT_MEMBERS = [
    /std::weak_ptr\s*<nimrtc::dtls::IDtlsSession>\s+dtls\s*;/,
    /std::unique_ptr\s*<srtp::SrtpContext>\s+srtp\s*;/,
    /TransportSession\s+session\s*;/,
    /detail::SecurityState\s+security\s*;/,
    /detail::FeedbackState\s+feedback\s*;/,
];

// 规格 §验收标准 二 列出的 8 个只读文件 + engine_transport.cpp。
const READONLY_TRANSPORT_TUS = [
    'src/engine/src/engine_media.cpp',
    'src/engine/src/engine_video_streams.cpp',
    'src/engine/src/engine_control.cpp',
    'src/engine/src/engine_signaling.cpp',
    'src/engine/src/engine_dtmf.cpp',
    'src/engine/src/engine_rtcp_xr.cpp',
    'src/engine/src/engine_timeline.cpp',
    'src/engine/src/engine_transport_stats.cpp',
    'src/engine/src/engine_transport.cpp',
];

test('判据 5：engine_impl.hpp 里 5 个传输成员仍在，声明未被 diff 删除', () => {
    const impl = readText('src/engine/src/engine_impl.hpp');
    for (const re of IMPL_TRANSPORT_MEMBERS) {
        assert.match(impl, re, `Impl 里必须仍声明该成员（${re}）`);
    }
    // 声明一行都没被删（允许的只是压缩注释）。
    const removed = gitSliceRemovedLines('src/engine/src/engine_impl.hpp');
    for (const re of IMPL_TRANSPORT_MEMBERS) {
        const hit = removed.find((l) => re.test(l));
        assert.equal(hit, undefined,
            `engine_impl.hpp 的 diff 不得删除成员声明（${re}），删了：${hit}`);
    }
});

test('判据 6/7：8 个只读传输 TU + engine_transport.cpp 的 diff 全部为空', () => {
    for (const rel of READONLY_TRANSPORT_TUS) {
        const clean = gitSliceDiffQuiet(rel);
        if (clean === null) continue; // 非 git 工作树
        assert.ok(clean,
            `${rel} 在本片（A4b1）的提交区间内 diff 必须为空（状态不搬家，一行不改）`);
    }
});

// ---------------------------------------------------------------------------
// 三、行为不变（判据 8-9）
// ---------------------------------------------------------------------------
test('判据 8：单测注入 5 个状态对象、覆盖全部公开方法 + 5 个访问器；CMake 已注册', () => {
    const testSrc = readText('tests/test_engine_transport_manager.cpp');
    assert.match(testSrc,
        /TransportManager\s+transport\s*\(\s*dtls\s*,\s*srtp\s*,\s*session\s*,\s*security\s*,\s*feedback\s*\)\s*;/,
        '单测必须用 5 个状态对象的引用构造 TransportManager');
    assert.match(testSrc, /SessionState\s+state\s*;/, '单测必须构造 SessionState');
    for (const m of PUBLIC_METHODS) {
        assert.match(testSrc, new RegExp(`transport\\.${m}\\s*\\(`),
            `单测必须调用 ${m}（transport.${m}(...)）`);
    }
    for (const [name] of ACCESSORS) {
        assert.match(testSrc, new RegExp(`transport\\.${name}\\s*\\(`),
            `单测必须调用 ${name}（transport.${name}()）`);
    }
    assert.match(testSrc, /EXPECT_EQ\s*\(\s*&transport\.dtls_session\s*\(\s*\)\s*,\s*&dtls\s*\)\s*;/,
        '单测必须断言访问器返回注入对象（地址相等）');
    assert.match(testSrc, /srtp_installed\s*=\s*true\s*;/,
        '单测必须通过 security_state() 写穿到注入的 SecurityState');
    const cmake = readText('tests/CMakeLists.txt');
    assert.match(cmake, /add_executable\(test_engine_transport_manager\s*\n\s*test_engine_transport_manager\.cpp/,
        'tests/CMakeLists.txt 必须注册 test_engine_transport_manager');
    assert.match(cmake, /add_test\(NAME test_engine_transport_manager\b/,
        'test_engine_transport_manager 必须注册为 ctest 用例');
    assert.match(cmake, /src\/modules\/srtp\/include/,
        'tests/CMakeLists.txt 必须为 test_engine_transport_manager 加 srtp include 目录');
    assert.match(cmake, /src\/modules\/transport\/include/,
        'tests/CMakeLists.txt 必须为 test_engine_transport_manager 加 transport include 目录');
});

test('判据 9：src/engine/src/engine.cpp 的 diff 为空（本片未改它）', () => {
    const clean = gitSliceDiffQuiet('src/engine/src/engine.cpp');
    if (clean === null) return; // 非 git 工作树
    assert.ok(clean,
        'src/engine/src/engine.cpp 在本片（A4b1）的提交区间内 diff 必须为空');
});

// ---------------------------------------------------------------------------
// 四、预算与门禁（判据 10-12）
// ---------------------------------------------------------------------------
test('判据 10：engine_impl.hpp 换行符数 ≤ 400（守则同款口径）', () => {
    const n = newlineCount(readText('src/engine/src/engine_impl.hpp'));
    assert.ok(n <= 400, `engine_impl.hpp 换行符数必须 ≤ 400，实测 ${n}`);
});

test('判据 11：tools/check_engine_layering.py 未改动，且在本 tree 真跑通过', () => {
    const clean = gitDiffQuiet('tools/check_engine_layering.py');
    if (clean !== null) {
        assert.ok(clean, 'tools/check_engine_layering.py 的 diff 必须为空（守则归 A4b6）');
    }
    const r = run('python', ['tools/check_engine_layering.py', '--repo-root', ROOT]);
    assert.ok(r.ok, `checker 必须通过（status=${r.status}, stderr: ${r.stderr || ''}）`);
});

test('判据 12：公共头 diff 为空；api_freeze_scan.js / check_api_manifest.py 真跑通过', () => {
    const clean = gitDiffQuiet('src/engine/include/nimrtc/engine/engine.hpp');
    if (clean !== null) {
        assert.ok(clean, '公共头 src/engine/include/nimrtc/engine/engine.hpp 的 diff 必须为空');
    }
    // 用当前解释器跑 node 脚本，避免 PATH 里混入别的 node。
    const node = run(process.execPath, ['scripts/api_freeze_scan.js', '--no-md']);
    assert.ok(node.ok, `api_freeze_scan.js 必须通过（status=${node.status}, stderr: ${node.stderr || ''}）`);
    const py = run('python', ['scripts/check_api_manifest.py']);
    assert.ok(py.ok, `check_api_manifest.py 必须通过（status=${py.status}, stderr: ${py.stderr || ''}）`);
});

// ---------------------------------------------------------------------------
// 五、文档（判据 13-14）
// ---------------------------------------------------------------------------
test('判据 13：CHANGELOG 有「TransportManager 获得窄访问器，状态不搬家，行为不变」条目', () => {
    const cl = readText('CHANGELOG.md');
    assert.match(cl, /窄访问器/, 'CHANGELOG 必须提到「窄访问器」');
    assert.match(cl, /状态不搬家/, 'CHANGELOG 必须提到「状态不搬家」');
    assert.match(cl, /行为不变/, 'CHANGELOG 必须提到「行为不变」');
    assert.match(cl, /v1-transport-manager-facade/);
});

test('判据 14：规格已补 §实施发现（访问器形态 + 行数 + 注入写法）', () => {
    const spec = readText('specs/slices/v1-transport-manager-facade.md');
    assert.match(spec, /## 实施发现/, '规格必须在实施结束时补「实施发现」');
    for (const [name] of ACCESSORS) {
        assert.match(spec, new RegExp(`\\b${name}\\s*\\(\\s*\\)`),
            `实施发现必须记录访问器 ${name}() 的最终形态`);
    }
    const lineNo = spec.match(/最终换行符数\s*[:：]?\s*(\d+)/);
    assert.ok(lineNo, '实施发现必须记录 engine_impl.hpp 的最终换行符数');
    assert.ok(Number(lineNo[1]) <= 400, `记录的换行符数 ${lineNo[1]} 必须 ≤ 400`);
    assert.match(spec, /成员默认值初始化|默认构造|绑定/, '实施发现必须记录 Impl 的注入写法');
});
