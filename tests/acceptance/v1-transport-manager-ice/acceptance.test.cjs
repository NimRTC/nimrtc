// 验收测试 —— 切片 v1-transport-manager-ice
//（A4b5：把 ICE 恢复 / 通话状态 / ICE 发送闸 / 入站 demux / SRTP 的 16 个函数
//  搬进 detail::TransportManager —— 只搬家，行为不变）
//
// 门禁②要求：每一条验收标准对应一条「真正跑起来」的用例，不能是 todo/skip。
// 本文件把 specs/slices/v1-transport-manager-ice.md §验收标准 的 10 条
// 逐条落成真实断言。验证手段有四族：
//
//   ① 读源码做静态断言（transport_manager.cpp 的 16 个完整实现、
//      engine_transport.cpp 的 12 个纯转发桩 + 4 个引擎侧回调入口、
//      header 纪律、无调试代码残留、单测覆盖 + CMake 注册）；
//   ② 用 `git diff` 断言 engine_transport.cpp 只替换了这 16 个函数体、
//      只读文件零改动（判据 5 / 6 / 8）；
//   ③ 真跑 `tools/check_engine_layering.py`，断言守则在本 tree 通过（判据 7）；
//   ④ 读文档断言 CHANGELOG 条目与规格 §实施发现（判据 9 / 10）。
//
// 判据 4 的「全量 ctest 全绿」是另一维度：本文件断言单测源结构与 CMake 注册，
// 实际执行由门禁②的全量 build + ctest 腿覆盖（与 v1-transport-manager-bwe
// 的处理方式一致）。
//
// 关于判据 2 的「函数体 ≤ 3 行」：本片 16 个函数里有 4 个
// （fire_ice_recovery_report / report_ice_recovery_terminal / fail_call_state /
// fire_call_state）是**引擎侧回调入口** —— 按 A3 的戒律（"处理器编排，引擎
// 动作/回调"）它们留在 engine_transport.cpp，只把判定逻辑下沉到 4 个新 helper
// （build_ice_recovery_report / begin_terminal_episode / try_fail_call_state /
// attach_call_state_context）。所以本片对「转发桩」的判定按规格 §一 的语义：
// **12 个纯搬家成员是且仅是一条转发语句（impl_->transport_manager.<name>(...)）、
// 不含任何顶层控制流 / 局部变量声明**（返回值的 3 个允许 `return` 前缀）；另外
// 4 个回调入口保留引擎动作（A3），但必须经由 4 个 TM helper 走判定逻辑 ——
// 两条都分别断言。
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
 * 判据 5 的基准必须锚在**本片自己的提交**上，不能用 `HEAD~2`：历史一
 * 推进，`HEAD~2` 就指向别的提交，基准随之漂移 —— 判据会从「证明本片只
 * 换了函数体」退化成「证明某个不相干的提交只换了函数体」，然后在下一
 * 个提交落地时变红。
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

// ---------------------------------------------------------------------------
// 一、搬运正确（判据 1-3）
// ---------------------------------------------------------------------------
// 搬进 transport_manager.cpp 的 16 个方法（12 个搬来的实现 + 4 个判定逻辑
// helper），每个都必须保留一段「真实实现」的标志性逻辑 —— 只搬一个空 return
// 不算搬（A4a 骨架本身就是空实现）。标记串全部取**代码符号**（不是字符串
// 字面量），因为 sanitized() 会把字符串字面量抹成空格。
const MOVED_METHODS = [
    ['poll_ice_flap_for_rehandshake',
     /TransportManager::poll_ice_flap_for_rehandshake\s*\(/,
     ['ice_rehandshake_armed', 'rehandshake()', 'dtls_session().lock()']],
    ['poll_ice_recovery',
     /TransportManager::poll_ice_recovery\s*\(/,
     ['ice_recovery_policy', 'steady_now_us()', 'note_up(now_us)', 'grace_expired']],
    ['execute_ice_recovery_restart',
     /TransportManager::execute_ice_recovery_restart\s*\(/,
     ['note_restart_attempted', 'refresh_turn_credentials()', 'enter_reconnecting()']],
    ['build_ice_recovery_report',
     /TransportManager::build_ice_recovery_report\s*\(/,
     ['PathChangeTracker::classify', 'last_path_change_reason', 'report.remaining_budget']],
    ['begin_terminal_episode',
     /TransportManager::begin_terminal_episode\s*\(/,
     ['ice_recovery_terminal_reported', 'Logger::instance().warn']],
    ['ice_recovery_active',
     /TransportManager::ice_recovery_active\s*\(/,
     ['kGrace', 'kBackoff']],
    ['poll_call_state',
     /TransportManager::poll_call_state\s*\(/,
     ['cs.observe(cur)', 'CallFailure::kIceFailed', 'current_ice_failure_reason()']],
    ['try_fail_call_state',
     /TransportManager::try_fail_call_state\s*\(/,
     ['cs.fail(failure, reason)', 'CallState::kFailed']],
    ['attach_call_state_context',
     /TransportManager::attach_call_state_context\s*\(/,
     ['report.restart_count', 'report.remaining_budget', 'path_change_reason']],
    ['update_ice_send_gate',
     /TransportManager::update_ice_send_gate\s*\(/,
     ['ice_ever_connected', 'ice_send_blocked.exchange', 'ice_send_blocked_events']],
    ['on_transport_recv',
     /TransportManager::on_transport_recv\s*\(/,
     ['looks_like_dtls', 'feed_inbound(bytes, from)', 'kDtlsChangeCipherSpec', 'unprotect_rtp']],
    ['dispatch_media_inbound',
     /TransportManager::dispatch_media_inbound\s*\(/,
     ['pt2 >= 192', 'rtp::Parser', 'handle_rtcp(view)']],
    ['feed_media_inbound',
     /TransportManager::feed_media_inbound\s*\(/,
     ['dispatch_media_inbound(plugins::BufferView(pkt, len)', 'is_open()']],
    ['drain_dtls',
     /TransportManager::drain_dtls\s*\(/,
     ['d->tick()', 'take_outbound()', 'take_app_data()', 'maybe_install_srtp_keys(', 'kDtlsFailed']],
    ['maybe_install_srtp_keys',
     /TransportManager::maybe_install_srtp_keys\s*\(/,
     ['derive_keys_for_remote', 'derive_keys_for_local', 'Aes128CmSha1_80', 'force_keyframe()']],
    ['feed_srtp_inbound',
     /TransportManager::feed_srtp_inbound\s*\(/,
     ['kEngineInvalidParam', 'unprotect_rtp', 'get_session(0,']],
];

// engine_transport.cpp 里对应的 12 个引擎成员 —— 必须是纯转发桩（单条转发
// 语句，顶层无控制流 / 局部变量；返回值语义原样保留，允许 `return` 前缀）。
const ENGINE_STUBS = [
    ['poll_ice_flap_for_rehandshake', /void NimRTCEngine::poll_ice_flap_for_rehandshake\(\) noexcept \{/],
    ['poll_ice_recovery', /void NimRTCEngine::poll_ice_recovery\(\) noexcept \{/],
    ['execute_ice_recovery_restart', /void NimRTCEngine::execute_ice_recovery_restart\(\s*std::int64_t now_us\) noexcept \{/],
    ['ice_recovery_active', /bool NimRTCEngine::ice_recovery_active\(\) const noexcept \{/],
    ['poll_call_state', /void NimRTCEngine::poll_call_state\(\) noexcept \{/],
    ['update_ice_send_gate', /void NimRTCEngine::update_ice_send_gate\(\) noexcept \{/],
    ['on_transport_recv', /void NimRTCEngine::on_transport_recv\(const plugins::BufferView& pkt\) noexcept \{/],
    ['dispatch_media_inbound', /void NimRTCEngine::dispatch_media_inbound\(plugins::BufferView view,\s*bool tried_srtp\) noexcept \{/],
    ['feed_media_inbound', /void NimRTCEngine::feed_media_inbound\(const std::uint8_t\* pkt,\s*std::size_t len\) noexcept \{/],
    ['drain_dtls', /int NimRTCEngine::drain_dtls\(\) noexcept \{/],
    ['maybe_install_srtp_keys', /void NimRTCEngine::maybe_install_srtp_keys\(\) noexcept \{/],
    ['feed_srtp_inbound', /uint32_t NimRTCEngine::feed_srtp_inbound\(const std::uint8_t\* srtp_packet,\s*std::size_t len\) noexcept \{/],
];

// 4 个引擎侧回调入口（A3：留在 engine_transport.cpp 作为引擎动作，只把判定
// 逻辑下沉到 TM helper）—— 断言它们各自经由对应的 TM helper 走判定逻辑，
// 并保留对外发报告的引擎动作。
const ENGINE_CALLBACK_ENTRIES = [
    ['fire_ice_recovery_report', /void NimRTCEngine::fire_ice_recovery_report\(\s*std::string_view reason, bool terminal,\s*std::string_view terminal_reason\) noexcept \{/,
     ['impl_->transport_manager.build_ice_recovery_report(', 'if (on_ice_recovery_) on_ice_recovery_(report);']],
    ['report_ice_recovery_terminal', /void NimRTCEngine::report_ice_recovery_terminal\(\s*std::string_view reason,\s*std::string_view terminal_reason\) noexcept \{/,
     ['impl_->transport_manager.begin_terminal_episode(', 'if (on_error_)', 'fail_call_state(CallFailure::kIceFailed,']],
    ['fail_call_state', /void NimRTCEngine::fail_call_state\(CallFailure failure,\s*std::string_view reason\) noexcept \{/,
     ['impl_->transport_manager.try_fail_call_state(', 'fire_call_state(std::move(report))']],
    ['fire_call_state', /void NimRTCEngine::fire_call_state\(CallStateReport report\) noexcept \{/,
     ['impl_->transport_manager.attach_call_state_context(', 'if (on_call_state_) on_call_state_(report);']],
];

const FORBIDDEN_BACKEND_TYPES = [
    'ice::IceTransport', 'DtlsSessionWolfSSL', 'libsrtp',
];

test('判据 1：transport_manager.cpp 含 16 个方法的完整实现（非空实现）', () => {
    const cpp = readText('src/engine/src/transport_manager.cpp');
    assert.equal(MOVED_METHODS.length, 16, '本片搬 16 个方法（12 个搬来 + 4 个判定 helper）');
    for (const [name, sigRe, markers] of MOVED_METHODS) {
        const body = bodyOf(cpp, sigRe);
        assert.ok(body !== null, `${name} 必须在 transport_manager.cpp 有定义`);
        const hit = findsAny(body, markers);
        assert.ok(hit !== null,
            `${name} 的实现必须保留搬移前的标志性逻辑（至少含一个：${markers.join(' / ')}）`);
        assert.ok(codeLineCount(body) >= 4,
            `${name} 的实现不能是空壳（函数体非空代码行数必须 ≥ 4，实测 ${codeLineCount(body)}）`);
    }
});

test('判据 2a：engine_transport.cpp 的 12 个搬走成员是纯转发桩（单条转发语句、无逻辑）', () => {
    const cpp = readText('src/engine/src/engine_transport.cpp');
    assert.equal(ENGINE_STUBS.length, 12, '12 个成员是纯搬家转发桩');
    for (const [name, sigRe] of ENGINE_STUBS) {
        const body = bodyOf(cpp, sigRe);
        assert.ok(body !== null, `${name} 必须在 engine_transport.cpp 有定义`);
        assert.match(body, new RegExp(`^\\s*(return\\s+)?impl_->transport_manager\\.${name}\\s*\\(`),
            `${name} 必须是转发桩：impl_->transport_manager.${name}(...)`);
        // 单条转发语句：跨行的调用折叠后恰好 1 条语句，且顶层没有 if / for /
        // while / switch 控制流 —— 这就是「函数体 ≤ 3 行（转发桩）」的语义。
        // （钩子 lambda 内的 return 是 A4b2「参数传入」模式的正常内容，不算
        // 引擎逻辑；顶层只有一个转发调用语句。）
        assert.equal(topLevelStatements(body), 1,
            `${name} 的函数体必须是且仅是一条转发语句（实测 ${topLevelStatements(body)} 条）`);
        assert.ok(!/^\s*(if|for|while|switch)\s*\(/m.test(body),
            `${name} 的函数体不得含顶层控制流：${JSON.stringify(body)}`);
    }
});

test('判据 2b：4 个回调入口留在引擎侧（A3），判定逻辑经由 TM helper', () => {
    const cpp = readText('src/engine/src/engine_transport.cpp');
    assert.equal(ENGINE_CALLBACK_ENTRIES.length, 4,
        '4 个回调入口留在 engine_transport.cpp（不是转发桩，是引擎动作）');
    for (const [name, sigRe, markers] of ENGINE_CALLBACK_ENTRIES) {
        const body = bodyOf(cpp, sigRe);
        assert.ok(body !== null, `${name} 必须在 engine_transport.cpp 有定义`);
        for (const marker of markers) {
            assert.ok(body.includes(marker),
                `${name} 必须保留引擎动作并经 TM helper 走判定逻辑（缺：${marker}）`);
        }
    }
    // 4 个判定 helper 必须在 transport_manager.cpp 里有完整实现。
    const cppTm = readText('src/engine/src/transport_manager.cpp');
    for (const name of ['build_ice_recovery_report', 'begin_terminal_episode',
                        'try_fail_call_state', 'attach_call_state_context']) {
        const body = bodyOf(cppTm, new RegExp(`TransportManager::${name}\\s*\\(`));
        assert.ok(body !== null, `${name} 必须在 transport_manager.cpp 有定义`);
        assert.ok(codeLineCount(body) >= 4,
            `${name} 的实现不能是空壳（非空代码行数必须 ≥ 4）`);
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
    // 本片新增的接口（DTLS / SRTP / 接收侧 RTP parser）只允许前置声明。
    assert.match(code, /class IDtlsSession;/, 'header 必须前置声明 nimrtc::dtls::IDtlsSession');
    assert.match(code, /class SrtpContext;/, 'header 必须前置声明 nimrtc::srtp::SrtpContext');
    assert.match(code, /struct PacketView;/, 'header 必须前置声明 nimrtc::rtp::PacketView');
});

// ---------------------------------------------------------------------------
// 二、行为不变（判据 4-6）
// ---------------------------------------------------------------------------
test('判据 4：单测以新签名调用 16 个方法并断言行为；CMake 已注册', () => {
    const testSrc = readText('tests/test_engine_transport_manager.cpp');
    // 新签名带 SessionState& / IICETransport* / std::function 钩子 —— 不再是
    // A4a 的无参空壳。逐方法断言测试源码以新签名调用。
    const newSigCalls = [
        ['update_ice_send_gate', /h\.transport\.update_ice_send_gate\(state, &ice\)/],
        ['poll_ice_flap_for_rehandshake', /h\.transport\.poll_ice_flap_for_rehandshake\(state, &ice\)/],
        ['poll_ice_recovery', /h\.transport\.poll_ice_recovery\(\s*state, &ice,/],
        ['execute_ice_recovery_restart', /h\.transport\.execute_ice_recovery_restart\(\s*state, &ice,/],
        ['ice_recovery_active', /h\.transport\.ice_recovery_active\(state\)/],
        ['poll_call_state', /h\.transport\.poll_call_state\(\s*state,/],
        ['build_ice_recovery_report', /h\.transport\.build_ice_recovery_report\(\s*state,/],
        ['begin_terminal_episode', /h\.transport\.begin_terminal_episode\(state,/],
        ['try_fail_call_state', /h\.transport\.try_fail_call_state\(\s*state,/],
        ['attach_call_state_context', /h\.transport\.attach_call_state_context\(state, report\)/],
        ['on_transport_recv', /h\.transport\.on_transport_recv\(\s*state, &ice,/],
        ['dispatch_media_inbound', /h\.transport\.dispatch_media_inbound\(/],
        ['feed_media_inbound', /h\.transport\.feed_media_inbound\(\s*pkt, len,/],
        ['drain_dtls', /h\.transport\.drain_dtls\(\s*state,/],
        ['maybe_install_srtp_keys', /h\.transport\.maybe_install_srtp_keys\(state, video_codec,/],
        ['feed_srtp_inbound', /h\.transport\.feed_srtp_inbound\(pkt\.data\(\), pkt\.size\(\)\)/],
    ];
    for (const [name, re] of newSigCalls) {
        assert.match(testSrc, re, `单测必须以新签名调用 ${name}（${re}）`);
    }
    // 16 个方法的行为断言全覆盖（TransportManagerIce 26 个 + TransportManagerDtlsSrtp 8 个）。
    for (const tname of [
        'TEST(TransportManagerIce, UpdateIceSendGateIgnoresPreConnectionOutages)',
        'TEST(TransportManagerIce, UpdateIceSendGateLatchesOncePerOutageAndResumesOnRecovery)',
        'TEST(TransportManagerIce, PollIceFlapArmsAndTriggersRehandshakeOnSecondReconnect)',
        'TEST(TransportManagerIce, PollIceFlapSkipsRehandshakeWithoutConnectedDtls)',
        'TEST(TransportManagerIce, PollIceRecoveryOffPolicyDoesNothing)',
        'TEST(TransportManagerIce, PollIceRecoveryFeedsMachineOnTransitions)',
        'TEST(TransportManagerIce, PollIceRecoveryIgnoresNullIce)',
        'TEST(TransportManagerIce, ExecuteIceRecoveryRestartRestartsIceAndFiresReports)',
        'TEST(TransportManagerIce, ExecuteIceRecoveryRestartReportsTerminalWhenBudgetSpent)',
        'TEST(TransportManagerIce, IceRecoveryActiveTracksGraceAndBackoff)',
        'TEST(TransportManagerIce, PollCallStateIgnoresNullIce)',
        'TEST(TransportManagerIce, PollCallStateFirstObservationReportsConnecting)',
        'TEST(TransportManagerIce, PollCallStateReportsConnectedThenFailedOnce)',
        'TEST(TransportManagerIce, PollCallStateAbsorbsIceDownDuringRecovery)',
        'TEST(TransportManagerIce, BuildIceRecoveryReportFillsFieldsAndPathContext)',
        'TEST(TransportManagerIce, BuildIceRecoveryReportRefinesReasonToRelayFallback)',
        'TEST(TransportManagerIce, BeginTerminalEpisodeFiresOncePerEpisode)',
        'TEST(TransportManagerIce, TryFailCallStateFailsOnceThenAbsorbs)',
        'TEST(TransportManagerIce, AttachCallStateContextCarriesN3AndN8Details)',
        'TEST(TransportManagerIce, OnTransportRecvDropsWhenClosed)',
        'TEST(TransportManagerIce, OnTransportRecvDemuxesRtcpAndRtp)',
        'TEST(TransportManagerIce, OnTransportRecvDropsDtlsWhenSessionExpired)',
        'TEST(TransportManagerIce, OnTransportRecvFeedsDtlsAndDrainsWhenConnected)',
        'TEST(TransportManagerIce, OnTransportRecvProcessesChangeCipherSpec)',
        'TEST(TransportManagerIce, DispatchMediaInboundRoutesRtcpRtpAndIgnoresGarbage)',
        'TEST(TransportManagerIce, FeedMediaInboundRoutesAndGuards)',
        'TEST(TransportManagerDtlsSrtp, DrainDtlsReturnsZeroWithoutSession)',
        'TEST(TransportManagerDtlsSrtp, DrainDtlsSendsOutboundRecordsAndAppData)',
        'TEST(TransportManagerDtlsSrtp, DrainDtlsReportsFailureWhenDtlsFails)',
        'TEST(TransportManagerDtlsSrtp, MaybeInstallSrtpKeysSkipsWithoutSessionOrKeys)',
        'TEST(TransportManagerDtlsSrtp, MaybeInstallSrtpKeysInstallsKeysWhenConnected)',
        'TEST(TransportManagerDtlsSrtp, FeedSrtpInboundRejectsInvalidArgs)',
        'TEST(TransportManagerDtlsSrtp, FeedSrtpInboundReturnsZeroWithoutInboundSession)',
        'TEST(TransportManagerDtlsSrtp, FeedSrtpInboundReportsDecryptionFailure)',
    ]) {
        assert.ok(testSrc.includes(tname), `单测必须包含 ${tname}`);
    }
    // 真实 SrtpContext 用例用窄注册 srtp::register_default_plugins()（不拉
    // 全量 datachannel 等模块的闭包 —— 测试 target 不链它们）。
    assert.match(testSrc, /nimrtc::srtp::register_default_plugins\(\);/,
        '真实 SRTP 用例必须用 srtp::register_default_plugins() 窄注册');

    const cmake = readText('tests/CMakeLists.txt');
    assert.match(cmake, /add_executable\(test_engine_transport_manager\s*\n\s*test_engine_transport_manager\.cpp/,
        'tests/CMakeLists.txt 必须注册 test_engine_transport_manager');
    assert.match(cmake, /add_test\(NAME test_engine_transport_manager\b/,
        'test_engine_transport_manager 必须注册为 ctest 用例');
});

test('判据 5：engine_transport.cpp 只替换这 16 个函数体，无其它改动', () => {
    // 基准与对侧都锚在**本片自己的提交**上，而不是 `HEAD~2`：
    //
    //   base = 引入转发桩那个提交（`1150b7e9`）的父提交 —— 搬移前的 tree
    //   cur  = 同一个提交里的文件 —— 搬移后的 tree
    //
    // 两个锚都不能用 `HEAD~2`：历史一推进，`HEAD~2` 就指向别的提交，
    // 基准随之漂移；而拿「今天的 tree」当对侧也不对 —— 本片之后落地的
    // A4b6（tick 瘦身）与 R2（FEC 状态）**合法地**改过同一个文件，
    // 拿今天的 tree 去比，判据会从「证明本片只换了函数体」退化成
    // 「证明本片 + 后面所有切片只换了函数体」，然后在某天变红。
    //
    // 锚点用「引入转发桩的那段文本」定位，而不是写死 commit hash —— 那样
    // 这条判据就锚在**本片的边界上**，后续切片落地不会影响它。
    const REL = 'src/engine/src/engine_transport.cpp';
    const introduced = gitLogOldestMatch('impl_->transport_manager.poll_ice_recovery(', REL);
    if (introduced === null) return; // 非 git 工作树 / 找不到锚点 —— 跳过历史比对
    const base = gitShow(`${introduced}^`, REL);
    const cur = gitShow(introduced, REL);
    if (base === null || cur === null) return; // 基准不可得 —— 跳过历史比对

    // 先把两边的行尾都归一到 LF（`git show` 输出 LF，工作树在 Windows
    // autocrlf 下可能是 CRLF），后续替换与逐行比较都在 LF 文本上进行。
    const normLF = (s) => s.replace(/\r\n/g, '\n');

    // 把两边的 16 个函数体替换成同一个占位符，剩余文本必须逐字一致 ——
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
    const allSignatures = [
        ...ENGINE_STUBS.map(([name, sigRe]) => [name, sigRe]),
        ...ENGINE_CALLBACK_ENTRIES.map(([name, sigRe]) => [name, sigRe]),
    ];
    assert.equal(allSignatures.length, 16, '占位替换必须覆盖全部 16 个函数体');
    let normBase = normLF(base);
    let normCur = normLF(cur);
    for (const [name, sigRe] of allSignatures) {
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

test('判据 8：公共头 engine.hpp 的 diff 为空', () => {
    const clean = gitDiffQuiet('src/engine/include/nimrtc/engine/engine.hpp');
    if (clean === null) return; // 非 git 工作树
    assert.ok(clean, '公共头 src/engine/include/nimrtc/engine/engine.hpp 的 diff 必须为空');
});

test('判据 9：CHANGELOG 有「ICE/通话状态/SRTP 搬进 TransportManager，行为不变」条目', () => {
    const cl = readText('CHANGELOG.md');
    assert.match(cl, /v1-transport-manager-ice/,
        'CHANGELOG 必须点名切片 v1-transport-manager-ice');
    assert.match(cl, /TransportManager/,
        'CHANGELOG 必须点名 TransportManager');
    assert.match(cl, /转发桩|只搬家|行为不变/,
        'CHANGELOG 必须说明「转发桩 / 只搬家 / 行为不变」');
    assert.match(cl, /poll_ice_recovery|update_ice_send_gate|drain_dtls|feed_srtp_inbound/,
        'CHANGELOG 必须提到本片搬的函数（ICE/通话状态/SRTP 四件套至少一个）');
    assert.match(cl, /build_ice_recovery_report|begin_terminal_episode|try_fail_call_state|attach_call_state_context/,
        'CHANGELOG 必须提到 4 个判定逻辑 helper');
    assert.match(cl, /engine_impl\.hpp/,
        'CHANGELOG 必须说明 engine_impl.hpp 零改动');
});

test('判据 10：规格已补 §实施发现（A3 回调入口 / A4b2 钩子 / 窄注册修正）', () => {
    const spec = readText('specs/slices/v1-transport-manager-ice.md');
    assert.match(spec, /## 实施发现/, '规格必须在实施结束时补「实施发现」');
    // 记录：4 个对外发报告的成员按 A3 留在引擎侧作回调入口，判定逻辑下沉。
    assert.match(spec, /A3|回调入口|引擎动作/,
        '实施发现必须记录「4 个回调入口留在引擎侧（A3）」的裁决');
    // 记录：判定逻辑沉到 4 个 TM helper。
    assert.match(spec, /build_ice_recovery_report|begin_terminal_episode|try_fail_call_state|attach_call_state_context/,
        '实施发现必须记录 4 个判定逻辑 helper');
    // 记录：A4b2「参数传入」模式 —— std::function 钩子传引擎方法。
    assert.match(spec, /参数传入|std::function|钩子/,
        '实施发现必须记录「参数传入 / std::function 钩子」模式');
    // 记录：真实 SrtpContext 单测用窄注册 srtp::register_default_plugins()
    //（不是全量 register_all_default_plugins —— 测试 target 不链 datachannel）。
    assert.match(spec, /register_default_plugins|register_all_default_plugins|窄注册/,
        '实施发现必须记录 SRTP 窄注册的修正');
    // 记录：engine_impl.hpp 与公共头零改动。
    assert.match(spec, /engine_impl\.hpp|engine\.hpp/,
        '实施发现必须记录只读文件零改动');
});
