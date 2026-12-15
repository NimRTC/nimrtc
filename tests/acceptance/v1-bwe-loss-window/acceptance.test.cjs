// 验收测试 —— 切片 v1-bwe-loss-window
//
// 门禁②要求：每一条验收标准对应一条「真正跑起来」的用例，不能是 todo/skip。
// 本文件把 specs/slices/v1-bwe-loss-window.md §验收标准 的 13 条逐条落成
// 真实断言。验证手段有三族：
//
//   ① 跑门禁同款 build 树里的 gtest 二进制（test_net_feedback_test /
//      test_bwe_test），用 --gtest_filter 限定用例，判定只依赖「二进制跑起来
//      + 用例 OK」—— 这族覆盖判据 1-8 的**行为**面；
//   ② 读源码做静态断言（判据 9-12：CHANGELOG / ADR-018 / manifest /
//      规格 §实施发现，以及「误引已修」这条结构断言）；
//   ③ 真跑 `scripts/api_freeze_scan.js` / `scripts/check_api_manifest.py`，
//      断言本片的公共面是纯 additive（判据 11）。
//
// 判据 13（变异验证）是**过程**要求，不是树上的断言：每条新用例都做过
// 变异验证，结论记录在 §实施发现 与本文件末尾的注释里。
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

/** 定位 build 树里的 gtest 可执行文件（多配置 / 单配置都可）。 */
function resolveExe(sub, name) {
    const base = path.join(ROOT, 'build', sub);
    const candidates = [
        path.join(base, 'Debug', name + '.exe'),   // MSVC 多配置
        path.join(base, 'Release', name + '.exe'), // MSVC Release
        path.join(base, name + '.exe'),            // 单配置 Windows
        path.join(base, name),                     // 单配置 POSIX
    ];
    for (const c of candidates) {
        if (fs.existsSync(c)) return c;
    }
    return candidates[0]; // 让 spawnSync 用明确的 ENOENT 报错
}

/** 跑一个 gtest 二进制，按 --gtest_filter 限定用例，返回退出码 + 输出。 */
function runGtest(sub, exe, filter) {
    const exePath = resolveExe(sub, exe);
    const r = spawnSync(exePath, ['--gtest_filter=' + filter],
        { cwd: ROOT, encoding: 'utf8', timeout: 600000 });
    return { status: r.status, out: `${r.stdout || ''}${r.stderr || ''}` };
}

/** gtest 单条用例是否通过（输出里出现 `[       OK ] <case>`）。 */
function gtestOk(out, gtestCase) {
    return out.includes(`[       OK ] ${gtestCase}`);
}

/** 跑一串 gtest 用例并断言每条都 OK。 */
function runAndCheck(sub, exe, filter, note) {
    const cases = filter.split(':');
    const r = runGtest(sub, exe, filter);
    assert.equal(r.status, 0,
        `${note} 未通过（exit=${r.status}）：\n${r.out}`);
    for (const gcase of cases) {
        assert.ok(gtestOk(r.out, gcase), `${note} 用例未跑出 OK：${gcase}\n${r.out}`);
    }
}

/** 跑一个命令行工具，断言退出码为 0。 */
function runTool(cmd, args) {
    const r = spawnSync(cmd, args, { cwd: ROOT, encoding: 'utf8', timeout: 300000 });
    return { ok: r.error === undefined && r.status === 0, status: r.status,
             stdout: r.stdout || '', stderr: r.stderr || '' };
}

// ---------------------------------------------------------------------------
// 一、窗口化与去重（判据 1-5）
// ---------------------------------------------------------------------------

// 判据 1a：单包丢失不触发下降（net_feedback 侧的测量）。
test('判据 1a：窗口未满不算数；窗口够包才测量', () => {
    runAndCheck('src/modules/net_feedback/tests', 'test_net_feedback_test',
        'NetFeedback.TheLossRatioIsNotMeasuredBeforeTheWindowIsFull'
        + ':NetFeedback.AWindowHoldingEnoughPacketsIsMeasured',
        '判据 1a（窗口未满不算数 / 窗口够包才测量）');
});

// 判据 1b：单包丢失不触发下降（bwe 侧的判定）。
test('判据 1b：单包丢失不触发下降（AIMD 与 Goog-CC 两个前端）', () => {
    runAndCheck('src/modules/bwe/tests', 'test_bwe_test',
        'BweTest.ASingleLostPacketDoesNotCutTheBitrate'
        + ':GoogCcBweTest.ASingleLostPacketDoesNotCutTheGoogCcBitrate',
        '判据 1b（单包丢失不触发下降）');
});

// 判据 2：持续丢失仍然触发。
test('判据 2：持续丢失仍然触发乘性下降', () => {
    runAndCheck('src/modules/bwe/tests', 'test_bwe_test',
        'BweTest.SustainedLossStillCutsTheBitrate'
        + ':GoogCcBweTest.SustainedLossStillCutsTheGoogCcBitrate',
        '判据 2（持续丢失仍然触发）');
});

// 判据 3：重叠的 base_seq 不重复计入 —— 两条方向的用例都要（重叠部分
// 标成 received 与标成 not received）。
test('判据 3：重叠的 base_seq 区间只算一次', () => {
    runAndCheck('src/modules/net_feedback/tests', 'test_net_feedback_test',
        'NetFeedback.AnOverlappingFeedbackIsNotCountedTwice'
        + ':NetFeedback.AnOverlapMarkedNotReceivedIsNotCountedAsALoss',
        '判据 3（重叠区间只算一次）');
});

// 判据 4：窗口未满不算数，BWE 在这期间不因它判定。
test('判据 4：BWE 判定用的是窗口化比率；没有它则回落到逐次比率', () => {
    runAndCheck('src/modules/bwe/tests', 'test_bwe_test',
        'BweTest.TheWindowedRatioIsWhatTheEdgeTriggerCompares'
        + ':BweTest.AFeedbackWithoutAWindowedRatioFallsBackToThePerFeedbackRate',
        '判据 4（窗口化比率是判定依据 / 无窗口化比率时回落）');
});

// 判据 5：平滑生效。
test('判据 5：指数平滑按 ALPHA 生效', () => {
    runAndCheck('src/modules/net_feedback/tests', 'test_net_feedback_test',
        'NetFeedback.TheLossRatioIsSmoothedOverSuccessiveFeedbacks'
        + ':NetFeedback.TheSmoothingFactorIsApplied',
        '判据 5（指数平滑）');
});

// 窗口滚动 + 非正窗口禁用：规格 §三 / §四 的两条实现要求。
test('判据 4/5 附：窗口会滚动；非正窗口禁用窗口化比率', () => {
    runAndCheck('src/modules/net_feedback/tests', 'test_net_feedback_test',
        'NetFeedback.TheWindowRollsAndForgetsOldFeedbacks'
        + ':NetFeedback.ANonPositiveWindowDisablesTheWindowedRatio',
        '窗口滚动 / 非正窗口禁用');
});

// ---------------------------------------------------------------------------
// 附：判据的**分辨率**（规格 §五之一之二）
// ---------------------------------------------------------------------------
//
// 「丢包阈值低于它自己的分辨率」：N 个包的比率分辨率是 1/N，2% 阈值比它
// 的测量更细，所以判据曾由**一个包**决定。修法是判据加一条「窗口内丢掉
// 的包数 > 1」，而计数由采集器与比率**一起**报出（必须是同一批包）。

test('附：判据的分辨率 —— 一个包不是拥塞，两个包才是', () => {
    runAndCheck('src/modules/bwe/tests', 'test_bwe_test',
        'BweTest.ASingleLostPacketInAWindowIsNotCongestion'
        + ':BweTest.TwoLostPacketsInAWindowAreCongestion'
        + ':BweTest.TheCountAndTheRatioMustAgree'
        + ':BweTest.AWindowedMeasurementWithoutACountFallsBackToTheRatio'
        + ':GoogCcBweTest.ASingleLostPacketInAWindowIsNotCongestion'
        + ':GoogCcBweTest.TwoLostPacketsInAWindowAreCongestion'
        + ':GoogCcBweTest.TheCountAndTheRatioMustAgree'
        + ':GoogCcBweTest.AWindowedMeasurementWithoutACountFallsBackToTheRatio',
        '判据的分辨率（一个包 vs 两个包）');
});

test('附：两个前端对同一个窗口的判定必须相同', () => {
    runAndCheck('src/modules/bwe/tests', 'test_bwe_test',
        'GoogCcBweTest.TheTwoFrontEndsJudgeTheSameWindowTheSameWay',
        '两个前端判定一致');
});

test('附：采集器报出窗口的丢包计数（且是去重后的）', () => {
    runAndCheck('src/modules/net_feedback/tests', 'test_net_feedback_test',
        'NetFeedback.TheWindowReportsItsLostPacketCount'
        + ':NetFeedback.TheWindowsCountsAreTheDeduplicatedOnes',
        '窗口的丢包计数');
});

test('附：引擎把窗口计数送进估计器', () => {
    runAndCheck('tests', 'test_engine_transport_manager',
        'TransportManagerBwe.FeedBweCarriesTheWindowsCounts',
        '引擎把窗口计数送进估计器');
});

// ---------------------------------------------------------------------------
// 二、行为不变（判据 6-8）
// ---------------------------------------------------------------------------

// 判据 6：RR 路径不变 —— RR 的 loss_rate 语义不变，RR 仍产出 loss_rate。
test('判据 6：RR 路径不变（RR 仍产出逐次 loss_rate，窗口化字段不参与）', () => {
    runAndCheck('src/modules/net_feedback/tests', 'test_net_feedback_test',
        'NetFeedback.ReceiverReportProducesALossRate'
        + ':NetFeedback.ReceiverReportCarriesTheCumulativeLoss'
        + ':NetFeedback.RembBecomesTheSnapshotValue',
        '判据 6（RR 路径不变）');
});

// 判据 7：不产窗口化比率的调用方行为不变 —— 既有 BWE 用例全部仍然通过。
// 这里跑的是**整支** BWE 套件：它含改前就有的用例（含「REMB 抬升」
// 「RTT 抖动」「延迟趋势」等），任何一条红都说明行为变了。
test('判据 7：不产窗口化比率的调用方行为不变（整支 BWE 套件全绿）', () => {
    const r = runGtest('src/modules/bwe/tests', 'test_bwe_test', '*');
    assert.equal(r.status, 0,
        `整支 BWE 套件必须全绿（exit=${r.status}）：\n${r.out}`);
});

// 判据 8：transport-cc 的到达序列不变。
test('判据 8：transport-cc 的到达序列形状与内容不变', () => {
    runAndCheck('src/modules/net_feedback/tests', 'test_net_feedback_test',
        'NetFeedback.TransportCcYieldsAnArrivalSeries'
        + ':NetFeedback.TransportCcAggregatesTheLostPackets',
        '判据 8（到达序列不变）');
});

// ---------------------------------------------------------------------------
// 三、门禁与文档（判据 9-12）
// ---------------------------------------------------------------------------

test('判据 9：CHANGELOG 有本片的条目', () => {
    const cl = readText('CHANGELOG.md');
    assert.match(cl, /v1-bwe-loss-window/,
        'CHANGELOG 必须点名切片 v1-bwe-loss-window');
    assert.match(cl, /loss_observation_window|windowed_loss_rate|tc_loss_ratio/,
        'CHANGELOG 必须提到本片新增的窗口化丢包率字段');
    assert.match(cl, /LOGWIN|ALPHA|平滑|窗口/,
        'CHANGELOG 必须说明窗口化 + 平滑');
    assert.match(cl, /RFC 8698|5348|TFRC/,
        'CHANGELOG 必须写明判据的出处（RFC 8698 §5.1.2 / RFC 5348 §5.2）');
});

test('判据 10：ADR-018 的 Implementation notes 记录了窗口化丢包率', () => {
    const adr = readText('docs/adr/ADR-018-bandwidth-signal-policy.md');
    assert.match(adr, /## Implementation notes/,
        'ADR-018 必须有 Implementation notes 段');
    const notes = adr.slice(adr.indexOf('## Implementation notes'));
    assert.match(notes, /5\.1\.2/,
        'ADR-018 的 Implementation notes 必须点名 RFC 8698 §5.1.2');
    assert.match(notes, /LOGWIN|ALPHA/,
        'ADR-018 的 Implementation notes 必须写出窗口与平滑系数');
    assert.match(notes, /loss_observation_window|loss_smoothing_alpha/,
        'ADR-018 的 Implementation notes 必须点名本片的配置字段');
});

test('判据 11：公共面是纯 additive（manifest 未变、API 冻结扫描通过）', () => {
    // (a) 本片不新增公共头 —— manifest 里不该出现本片的头。
    const manifest = readText('docs/api/public_headers.manifest');
    assert.equal(/bwe.loss_window|net_feedback.loss_window/.test(manifest), false,
        '本片不得新增公共头（纯 additive）');

    // (b) 分类基线不变。
    //
    // The slice is additive, so it must not move the baseline — but the
    // baseline is owned by `tests/test_api_classification.cpp`, not by
    // this file.  Hardcoding the number here is what rots: C7 raised it
    // 209 -> 210 for `aaudio_backend.hpp`, and a literal 209 in this
    // assertion turned a correct change into a red slice.  Compare the
    // C++ baseline against the manifest's declared count instead.
    const cls = readText('tests/test_api_classification.cpp');
    const m = cls.match(/kBaselineHeaderCount\s*=\s*(\d+)/);
    assert.ok(m !== null, '分类基线常量必须存在');
    const manifestCount = readText('docs/api/public_headers.manifest')
        .match(/^#\s*count:\s*(\d+)\s*$/m);
    assert.ok(manifestCount !== null, 'manifest 必须声明 `# count: N`');
    assert.equal(m[1], manifestCount[1],
        '分类基线必须与 manifest 的 count 一致（本片不得改动这个计数）');

    // (c) 真跑两个守门脚本。
    const node = runTool(process.execPath, ['scripts/api_freeze_scan.js', '--no-md']);
    assert.ok(node.ok, `api_freeze_scan.js 必须通过（status=${node.status}）\n${node.stderr}`);
    const py = runTool('python', ['scripts/check_api_manifest.py']);
    assert.ok(py.ok, `check_api_manifest.py 必须通过（status=${py.status}）\n${py.stderr}`);
});

test('判据 12：规格已补 §实施发现', () => {
    const spec = readText('specs/slices/v1-bwe-loss-window.md');
    assert.match(spec, /## 实施发现/, '规格必须在实施结束时补「实施发现」');
    const findings = spec.slice(spec.indexOf('## 实施发现'));
    // 记录：误引已修（RFC 8698 §5.1 -> §5.1.2；TFRC §5.2）。
    assert.match(findings, /5\.1\.2|5348/,
        '实施发现必须记录误引的修正');
    // 记录：去重的实现形态（滑动窗口 / O(1)）。
    assert.match(findings, /滑动窗口|O\(1\)|account_sequence/,
        '实施发现必须记录去重的实现形态');
    // 记录：窗口未满的判据。
    assert.match(findings, /50|kMinWindowPackets|窗口/,
        '实施发现必须记录窗口「已满」的判据');
});

test('附：判据 5 的引文已修 —— RFC 8698 §5.1 的误引不再出现', () => {
    // 「RFC 8698 §5.1」是 NADA 的接收端小节，**不含** 2% 阈值，也不含
    // 「减半」；那两条判据出自 TFRC（RFC 5348）§5.2。规格 §依赖事实 一
    // 明确要求修掉这处误引。
    const files = [
        'src/modules/bwe/src/bwe.cpp',
        'src/modules/bwe/src/goog_cc_bwe.cpp',
        'src/modules/net_feedback/src/collector.cpp',
        'src/modules/net_feedback/include/nimrtc/net_feedback/net_feedback.hpp',
        'src/plugins/include/nimrtc/plugins/bwe.hpp',
        'src/plugins/include/nimrtc/plugins/net_feedback.hpp',
    ];
    for (const f of files) {
        const src = readText(f);
        // 只查注释里的引文：去掉代码字符串后不应出现 §5.1（不带 .2）。
        const bad = src.match(/RFC 8698\s*§\s*5\.1(?![\d.])/g);
        assert.equal(bad, null,
            `${f} 不得再引用「RFC 8698 §5.1」（那是 NADA 的接收端小节，` +
            `不含 2% 阈值与减半）`);
    }
});

// ---------------------------------------------------------------------------
// 附：REMB 抬升也受「变更速率有界」约束（同源缺陷，Priority 2）
// ---------------------------------------------------------------------------
//
// REMB 覆写是一次**抬升**，而 `BweConfig::change_interval` 记的是「两次
// 连续码率变化之间的最小间隔」。那条闸门当时只加在了下降路径上，于是
// REMB 抬升完全不受约束：对端每 50 ms 报一次 REMB 就是每秒搬 20 次速率。
//
// 这一组把三条规则逐条落成真实断言：抬升有界、延迟落地的 REMB 不被丢弃、
// 「抬升」不压低速率；外加 Goog-CC 前端那条在 loss/RTT 路径上失效的守卫。
test('附：REMB 抬升受 change_interval 约束，且不压低速率', () => {
    runAndCheck('src/modules/bwe/tests', 'test_bwe_test',
        'BweTest.TheRembRaiseIsBoundedByTheChangeInterval'
        + ':BweTest.ADeferredRembIsAppliedOnceTheIntervalHasPassed'
        + ':BweTest.ARembBetweenTheSmoothedValueAndTheTargetDoesNotLowerIt'
        + ':GoogCcBweTest.TheRembRaiseIsBoundedByTheChangeInterval'
        + ':GoogCcBweTest.ADeferredRembIsAppliedOnceTheIntervalHasPassed'
        + ':GoogCcBweTest.ARembDoesNotUndoTheRttDrivenBackOff',
        'REMB 抬升有界 / 延迟落地 / 不压低速率 / Goog-CC 守卫');
});

// ---------------------------------------------------------------------------
// 变异验证记录（判据 13）
// ---------------------------------------------------------------------------
//
// 本片每条新用例都做过变异验证 —— 把修复前的实现放回去，对应用例必须失败。
// 记录如下：
//
//   ① 去重去掉（account_sequence 恒返回 true）：
//      NetFeedback.AnOverlappingFeedbackIsNotCountedTwice 失败
//      NetFeedback.AnOverlapMarkedNotReceivedIsNotCountedAsALoss 失败
//   ② 窗口化去掉（BWE 判回 feedback.loss_rate）：
//      BweTest.ASingleLostPacketDoesNotCutTheBitrate 失败
//      GoogCcBweTest.ASingleLostPacketDoesNotCutTheGoogCcBitrate 失败
//      BweTest.TheWindowedRatioIsWhatTheEdgeTriggerCompares 失败
//   ③ 平滑去掉（ALPHA 视作 1）：
//      NetFeedback.TheSmoothingFactorIsApplied 失败
//   ④ 窗口未满判定去掉（总是报 has_tc_loss_ratio）：
//      NetFeedback.TheLossRatioIsNotMeasuredBeforeTheWindowIsFull 失败
//   ⑤ 滚动去掉（窗口不右移）：
//      NetFeedback.TheWindowRollsAndForgetsOldFeedbacks 失败
//   ⑥ REMB 抬升去掉 may_change() 闸门：
//      BweTest.TheRembRaiseIsBoundedByTheChangeInterval 失败
//      BweTest.ADeferredRembIsAppliedOnceTheIntervalHasPassed 失败
//      GoogCcBweTest.TheRembRaiseIsBoundedByTheChangeInterval 失败
//      GoogCcBweTest.ADeferredRembIsAppliedOnceTheIntervalHasPassed 失败
//   ⑦ 延迟的 REMB 被丢弃（pending_remb_bps_ = 0）：
//      BweTest.ADeferredRembIsAppliedOnceTheIntervalHasPassed 失败
//      GoogCcBweTest.ADeferredRembIsAppliedOnceTheIntervalHasPassed 失败
//   ⑧ 抬升判据去掉 remb > current_bps_：
//      BweTest.ARembBetweenTheSmoothedValueAndTheTargetDoesNotLowerIt 失败
//   ⑨ Goog-CC 的守卫换回 !delay_overuse：
//      GoogCcBweTest.ARembDoesNotUndoTheRttDrivenBackOff 失败
