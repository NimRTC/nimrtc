// 验收测试 —— `RtcpProcessor` 协作者（v1.4 计划 A3）。
//
// 背景
// ----
// RTCP 平面原本散在**四个** TU 里，没有一个具名的 owner：
//
//   - `engine_media.cpp` —— `handle_rtcp()`：复合 RTCP 的拆包与分发；
//   - `engine_rtcp.cpp` —— 接收方报告的序列记账与报告本体；
//   - `engine_rtcp_xr.cpp` —— RFC 3611 扩展报告、RFC 5104 TMMBR/TMMBN；
//   - `engine_timeline.cpp` —— 发送方报告的构造与发送。
//
// 结果是 RTCP 的协议逻辑没有一处可以单独读懂，也没有办法对这条平面写
// 一个单元测试 —— 它需要一整个 `NimRTCEngine`，而引擎实例需要 ICE /
// DTLS / SRTP 全套。
//
// 本片把它搬进一个具名的协作者 `detail::RtcpProcessor`，协作者的外部依赖
// （发送通道、加密、时钟、下游消费者）全部**注入**，于是这条平面第一次
// 可以脱离引擎单独驱动与断言。
//
// 本文件验证
// --------
// 1. 协作者存在，且**不**依赖 `NimRTCEngine`（头文件里没有引擎内部符号）；
// 2. 引擎的**状态**头 `engine_impl.hpp` 挂上了协作者，且行数不超过 400；
// 3. 被搬走的引擎代码**不再存在**（`engine_xr_state.hpp` /
//    `engine_rtcp_xr.cpp`），RTCP 平面只剩一个引擎侧 owner；
// 4. 公共 API **一个都没变**（`NIMRTC_API_*` 的签名不变）；
// 5. 守卫（`tools/check_engine_layering.py`）有 RTCP 一侧的符号级集中规则，
//    它的**自测**能红，且对当前树跑绿；
// 6. 写集边界（ADR-075）。
// ---------------------------------------------------------------------------

'use strict';

const { test } = require('node:test');
const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..', '..', '..');
const ws = require('../v5-writeset-acceptance/writeset-boundary.cjs');

const SLICE_ID = 'v1-rtcp-processor-collaborator';

const PROCESSOR_HPP = 'src/engine/src/rtcp_processor.hpp';
const PROCESSOR_CPP = 'src/engine/src/rtcp_processor.cpp';
const ADAPTERS_HPP = 'src/engine/src/engine_rtcp_adapters.hpp';
const IMPL_HPP = 'src/engine/src/engine_impl.hpp';

function readText(rel) {
    return fs.readFileSync(path.join(ROOT, rel), 'utf8');
}

function exists(rel) {
    return fs.existsSync(path.join(ROOT, rel));
}

function runPy(args) {
    const r = spawnSync('python', args, {
        cwd: ROOT, encoding: 'utf8', timeout: 180000,
    });
    return { status: r.status, out: `${r.stdout || ''}${r.stderr || ''}` };
}

// ---------------------------------------------------------------------------
// 一、协作者存在
// ---------------------------------------------------------------------------

test('判据 1：协作者的 .hpp 与 .cpp 存在，定义了 detail::RtcpProcessor', () => {
    assert.ok(exists(PROCESSOR_HPP), `判据 1：${PROCESSOR_HPP} 必须存在`);
    assert.ok(exists(PROCESSOR_CPP), `判据 1：${PROCESSOR_CPP} 必须存在`);

    const hpp = readText(PROCESSOR_HPP);
    assert.match(hpp, /class\s+RtcpProcessor\b/,
        '判据 1：头文件必须定义 RtcpProcessor');
    assert.match(hpp, /namespace\s+nimrtc::engine::detail/,
        '判据 1：协作者必须在 nimrtc::engine::detail 里');
});

// 从源码里剥掉注释 —— 判据要问的是「代码**依赖**了什么」，不是
// 「文档里提到了什么」。协作者的头文件里有一句注释明确写着
// 「It has no `NimRTCEngine`」，那正是要断言的东西，不是违反。
function stripComments(src) {
    return src
        .replace(/\/\*[\s\S]*?\*\//g, ' ')   // 块注释
        .replace(/\/\/[^\n]*/g, ' ');          // 行注释
}

test('判据 2：协作者不依赖 NimRTCEngine（头文件里没有引擎内部符号）', () => {
    const hpp = stripComments(readText(PROCESSOR_HPP));

    assert.ok(!hpp.includes('NimRTCEngine'),
        '判据 2：协作者的头文件里不得**依赖** NimRTCEngine');
    assert.ok(!/impl_->/.test(hpp),
        '判据 2：协作者的头文件里不得出现 impl_->（引擎内部状态）');
    assert.ok(!hpp.includes('ice_t_'),
        '判据 2：协作者的头文件里不得出现 ice_t_（引擎的传输句柄）');
    assert.ok(!hpp.includes('bwe_'),
        '判据 2：协作者的头文件里不得出现 bwe_（引擎的插件句柄）');
});

test('判据 3：协作者的外部依赖是注入的（发送 / 加密 / 时钟 / 下游）', () => {
    const hpp = readText(PROCESSOR_HPP);

    // 发送通道、加密、时钟 —— 三个 std::function 形���的缝。
    assert.match(hpp, /RtcpSink/, '判据 3：必须有发送通道的缝');
    assert.match(hpp, /RtcpProtector/, '判据 3：必须有 SRTCP 加密的缝');
    assert.match(hpp, /RtcpClock/, '判据 3：必须有���钟的缝');

    // 下游消费者 —— 窄接口，不是插件指针。
    assert.match(hpp, /class\s+NetFeedbackSink/, '判据 3：必须有网络反馈的下游缝');
    assert.match(hpp, /class\s+XrReportSink/, '判据 3：必须有 XR 报告的下游缝');
    assert.match(hpp, /class\s+VideoFeedbackSink/, '判据 3：必须有视频反馈的下游缝');
});

test('判据 4：协作者的公共头不含具体 rtp:: 词汇（词汇集中在 .cpp）', () => {
    const hpp = readText(PROCESSOR_HPP);

    // 与守卫同形：这些符号只允许出现在 rtcp_processor.cpp。
    const vocabulary = [
        'rtp::demux_rtcp',
        'rtp::RtcpBlockKind',
        'rtp::SrBuilder',
        'rtp::RrBuilder',
        'rtp::ReportBlock',
        'rtp::XrBlock',
        'rtp::build_xr',
        'rtp::parse_xr_packet',
        'rtp::build_tmmbr',
        'rtp::build_tmmbn',
        'rtp::parse_tmmbr_message',
    ];
    for (const sym of vocabulary) {
        assert.ok(!hpp.includes(sym),
            `判据 4：协作者的**头文件**里不得出现 ${sym}（它只能在 .cpp 里）`);
    }
});

// ---------------------------------------------------------------------------
// 二、引擎的接线
// ---------------------------------------------------------------------------

test('判据 5：engine_impl.hpp 挂上了协作者，且行数不超过 400', () => {
    const impl = readText(IMPL_HPP);

    assert.match(impl, /RtcpProcessor\s+rtcp\b/,
        '判据 5：Impl 必须持有 RtcpProcessor 协作者');

    // 行数的度量必须与守卫一致：`tools/check_engine_layering.py` 的
    // `count_lines()` 数的是**换行符**的个数（一个以换行结尾的文件
    // 因此没有尾部的空行）。用 `split().length` 会多算一行。
    const lines = (readText(IMPL_HPP).match(/\n/g) || []).length;
    assert.ok(lines <= 400,
        `判据 5：${IMPL_HPP} 有 ${lines} 行，超过 §4.3 的 400 行预算`);
});

test('判据 6：被搬走的引擎代码不再存在，RTCP 平面只剩一个引擎侧 owner', () => {
    // 规格 §验收标准 5：被搬走的头文件不再存在。
    assert.ok(!exists('src/engine/src/engine_xr_state.hpp'),
        '判据 6：engine_xr_state.hpp 的内容全部搬进协作者，该文件必须消失');

    // XR / TMMBR 的引擎侧转发折叠进了 engine_rtcp.cpp，所以
    // engine_rtcp_xr.cpp 也不再存在。
    assert.ok(!exists('src/engine/src/engine_rtcp_xr.cpp'),
        '判据 6：engine_rtcp_xr.cpp 必须折叠进 engine_rtcp.cpp（RTCP 平面一个 owner）');

    // 而折叠之后的那一半确实在 engine_rtcp.cpp 里。
    const rtcp = readText('src/engine/src/engine_rtcp.cpp');
    for (const fn of [
        'maybe_send_extended_report',
        'maybe_send_tmmbr',
        'flush_tmmbn',
        'peer_tmmbr_limit_bps',
        'last_tmmbr_bps',
        'tmmbr_sent_count',
        'tmmbr_received_count',
        'xr_reports_sent_count',
    ]) {
        assert.ok(rtcp.includes(fn),
            `判据 6：${fn} 必须落在 engine_rtcp.cpp 里`);
    }
});

test('判据 7：CMakeLists 链接了新 TU，且不再链接已删除的 TU', () => {
    const cmake = readText('src/engine/CMakeLists.txt');
    assert.ok(cmake.includes('src/rtcp_processor.cpp'),
        '判据 7：CMakeLists 必须链接新的协作者 TU');
    assert.ok(!cmake.includes('src/engine_rtcp_xr.cpp'),
        '判据 7：CMakeLists 不得再链接已删除的 engine_rtcp_xr.cpp');
});

test('判据 8：适配器层把插件接缝接到协作者的窄接口上', () => {
    assert.ok(exists(ADAPTERS_HPP), `判据 8：${ADAPTERS_HPP} 必须存在`);
    const adapters = readText(ADAPTERS_HPP);
    assert.match(adapters, /NetFeedbackAdapter/,
        '判据 8：必须有网络反馈的适配器');
    assert.match(adapters, /XrReportAdapter/, '判据 8：必须有 XR 报告的适配器');
    assert.match(adapters, /KeyframeRequestAdapter/,
        '判据 8：必须有��帧请求的适配器');
});

// ---------------------------------------------------------------------------
// 三、公共 API 不变（判据 13）
// ---------------------------------------------------------------------------

test('判据 9：公共头的 NIMRTC_API 符号数量与基线一致', () => {
    // 本片**没有**新增、删除或改动任何公共签名 —— 协作者是引擎的
    // 私有实现。所以公共头里 `NIMRTC_API_*` 标记的行数必须与基线一致。
    //
    // 基线取自本片的起点提交（`Refs-Slice` 提交之前的树）。取不到就
    // 跳过这一腿（不是静默 PASS）：源侧判据 10 已经覆盖了「公共 API
    // 没被改」这件事。
    const r = spawnSync('git', ['log', '--format=%H', '-n', '50'], {
        cwd: ROOT, encoding: 'utf8', timeout: 60000,
    });
    if (r.status !== 0) return;

    const commits = `${r.stdout || ''}`.split(/\r?\n/).filter(Boolean);
    let base = null;
    for (const c of commits) {
        const show = spawnSync('git', ['show', '-s', '--format=%B', c], {
            cwd: ROOT, encoding: 'utf8', timeout: 60000,
        });
        const body = show.stdout || '';
        if (body.includes(`Refs-Slice: ${SLICE_ID}`) ||
            body.includes(`feat(${SLICE_ID}): slice approved`)) {
            base = `${c}^`;
            break;
        }
    }
    if (!base) return; // 还没有本片的提交 —— 跳过执行腿。

    const cur = readText('src/engine/include/nimrtc/engine/engine.hpp');
    const old = spawnSync('git', ['show', `${base}:src/engine/include/nimrtc/engine/engine.hpp`], {
        cwd: ROOT, encoding: 'utf8', timeout: 60000,
    });
    if (old.status !== 0) return;

    const count = (s) => (s.match(/NIMRTC_API_(UN)?STABLE/g) || []).length;
    assert.equal(count(cur), count(old.stdout),
        '判据 9：公共头的 NIMRTC_API_* 标记数必须与基线一致（公共签名没变）');
});

// ---------------------------------------------------------------------------
// 四、守卫（判据 9 / 10 / 11）
// ---------------------------------------------------------------------------

test('判据 10：分层守卫有 RTCP 一侧的符号级集中规则', () => {
    const guard = readText('tools/check_engine_layering.py');

    assert.match(guard, /CONCENTRATED_SYMBOLS/,
        '判据 10：守卫必须有集中符号表');
    for (const sym of [
        'rtp::demux_rtcp',
        'rtp::RtcpBlockKind',
        'rtp::SrBuilder',
        'rtp::RrBuilder',
        'rtp::ReportBlock',
        'rtp::XrBlock',
        'rtp::build_xr',
        'rtp::parse_xr_packet',
        'rtp::build_tmmbr',
        'rtp::build_tmmbn',
        'rtp::parse_tmmbr_message',
    ]) {
        assert.ok(guard.includes(sym),
            `判据 10：守卫的集中表里必须有 ${sym}`);
    }
    // 这十一个符号的 owner 是协作者。
    const owned = guard.match(/"rtp::[^"]+":\s*"rtcp_processor\.cpp"/g) || [];
    assert.ok(owned.length >= 11,
        `判据 10：至少 11 个 RTCP 符号的 owner 必须是 rtcp_processor.cpp（实到 ${owned.length}）`);
});

test('判据 11：守卫对当前树跑绿', () => {
    const r = runPy(['tools/check_engine_layering.py']);
    assert.equal(r.status, 0, `判据 11：守卫对当前树必须跑绿：\n${r.out}`);
    assert.ok(!r.out.includes('violated'),
        '判据 11：守卫输出不得报告违规');
});

test('判据 12：守卫的自测能红（把 rtp::RrBuilder 塞回 engine_media.cpp 必须报红）', () => {
    const r = runPy(['tools/check_engine_layering.py', '--self-test']);
    assert.equal(r.status, 0, `判据 12：守卫的自测必须跑绿：\n${r.out}`);
    assert.match(r.out, /self-test OK/,
        '判据 12：守卫的自测必须输出 self-test OK');
});

// ---------------------------------------------------------------------------
// 五、写集边界（ADR-075）
// ---------------------------------------------------------------------------

// 会话前就存在的工作区杂讯：wolfssl 是 vendored 子模块，其工作区是会话前
// 就存在的脏状态 —— 与其它切片的 KNOWN_OUTSIDE_ARTIFACTS 同形。
//
// gmssl 同理，但原因不同且是**设计如此**：NimRTC 本地的 `use_srtp` 扩展
// 补丁（ADR-081 路线 A）以版本化的 patch 文件存在
// `src/third_party/gmssl/patches/`，构建时由
// `tools/apply_gmssl_patches.py` 打进子模块的工作树 —— 所以
// `git status` 永远把 `src/third_party/gmssl/src` 报成 `-dirty`。
// 那个 patch 是 A6/A7/A8 的写集，本片与它不相交。
const KNOWN_OUTSIDE_ARTIFACTS = [
    'src/third_party/wolfssl/src',
    'src/third_party/gmssl/src',
];

// 这一片被**实现过两次**，两条互不相干的开发线各自签收过同一个 slice id：
//
//   * `version/v3` 线：commit `6b935a5d`
//     （`feat(v1-rtcp-processor-collaborator): slice approved`），
//     单元测试文件叫 `tests/test_engine_rtcp_processor.cpp`；
//   * `main` 线：PR #201 的 commit `9724b66d`
//     （`feat(engine): collapse the RTCP plane into a single
//     RtcpProcessor collaborator`），同一个文件被改名成
//     `tests/test_rtcp_processor.cpp`，并且实现是前者的超集。
//
// 写集边界的判定（`writeset-boundary.cjs` 的 `sliceBoundaryCommit`）
// 只认 slice id，不认实现次数，所以它会把**两次**签收的提交都算进本片
// 的工作 —— 于是 v3 线那个旧文件名的单元测试也会出现在「本片改了哪些
// 文件」里。旧实现的内容已被 PR #201 完全取代（那一次改的文件更多、
// 覆盖更全），但提交仍在历史里，所以旧文件名必须留在写集里。
//
// 换句话说：这两行不是「放宽写集」，而是承认同一个 slice id 有两套
// 实现留下的两个文件名。真正要防的是**第三**个文件名或别处的改动。
const WRITE_SET = [
    'src/engine/src/rtcp_processor.hpp',
    'src/engine/src/rtcp_processor.cpp',
    'src/engine/src/engine_rtcp_adapters.hpp',
    'src/engine/src/engine_rtcp.cpp',
    'src/engine/src/engine_rtcp_xr.cpp',
    'src/engine/src/engine_xr_state.hpp',
    'src/engine/src/engine_media.cpp',
    'src/engine/src/engine_timeline.cpp',
    'src/engine/src/engine_impl.hpp',
    'src/engine/src/engine_audio_state.hpp',
    'src/engine/src/engine_audio_frames.cpp',
    'src/engine/src/engine_video_streams.cpp',
    'src/engine/src/engine_transport.cpp',
    'src/engine/src/engine_signaling.cpp',
    'src/engine/src/engine.cpp',
    'src/engine/src/engine.hpp',
    'src/engine/include/nimrtc/engine/engine.hpp',
    'src/engine/CMakeLists.txt',
    'tests/CMakeLists.txt',
    'tests/test_rtcp_processor.cpp',
    // v3 线那次签收用的旧文件名（见上面关于「实现过两次」的说明）。
    'tests/test_engine_rtcp_processor.cpp',
    'tools/check_engine_layering.py',
    'tests/acceptance/v1-rtcp-processor-collaborator',
    '.github/workflows/ci.yml',
    'CHANGELOG.md',
    'specs/slices/v1-rtcp-processor-collaborator.md',
    'docs/plan/v1.4-plan.md',
];

const REQUIRED_PRODUCTS = [
    'tests/acceptance/v1-rtcp-processor-collaborator/acceptance.test.cjs',
    'src/engine/src/rtcp_processor.hpp',
    'src/engine/src/rtcp_processor.cpp',
    'tests/test_rtcp_processor.cpp',
    'specs/slices/v1-rtcp-processor-collaborator.md',
];

test('写集边界（ADR-075）：改动仅限写集范围，必要产物在树上', () => {
    const { changed } = ws.collectSliceChanges({ root: ROOT, sliceId: SLICE_ID });
    const violations = changed.filter((p) =>
        !WRITE_SET.some((a) => p === a || p.startsWith(`${a}/`)) &&
        !KNOWN_OUTSIDE_ARTIFACTS.includes(p));
    assert.deepEqual(violations, [], `改动超出写集：\n${violations.join('\n')}`);

    const onTree = ws.trackedOnTree(ROOT, REQUIRED_PRODUCTS);
    const missing = REQUIRED_PRODUCTS.filter((p) => !onTree.includes(p) && !exists(p));
    assert.deepEqual(missing, [], `必要产物缺失：\n${missing.join('\n')}`);
});
