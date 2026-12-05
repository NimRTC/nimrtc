// 验收测试 — 切片 r2-fec-ulpfec-flexfec（v1.4 Track R wave 2）
//
// 门禁②要求：每一条验收标准对应一条「真正跑起来」的用例，不能是 todo/skip。
// 本文件把 specs/slices/r2-fec-ulpfec-flexfec.md §验收标准 的六条判据逐条落成
// 真实断言。验证手段有两族：
//
//   · 真跑新增的测试二进制：`test_fec_ulpfec`（RFC 5109 格式 golden）、
//     `test_fec_flexfec`（RFC 8627 格式 golden）、`test_fec_recovery`
//     （缝层恢复：丢包 → 从 FEC 流恢复）、`test_r2_fec_budget`
//     （发送端预算：开销封顶 + pacer 钳制 + 引擎计数），按 gtest 用例名
//     逐条断言对应验收标准；
//   · 读源做静态断言（additive 公共表面、缝常量、引擎只认缝、默认关闭）
//     + 真跑 `tools/check_engine_layering.py`（引擎分层不回归）+ 保持
//     R1 门禁（src/engine 不得出现 ULPFEC/FlexFEC 字面量）。
//
// 「不回归」由门禁②的全量 build + ctest 腿覆盖；本文件只断言本片交付物
// 及其验收标准，不越界。
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..', '..', '..');

const ENGINE_HEADER   = 'src/engine/include/nimrtc/engine/engine.hpp';
// The FEC configuration keys' **owner header** (v1.4x V5 moved them out of
// `engine.hpp`; the flat fields are unchanged, only the declaration's
// location moved — see `specs/slices/v1-4x-parallel-enablement.md`).
// The criteria below are about the *values and the defaults*, so they are
// asserted where the declarations now live.
const FEC_HEADER      = 'src/engine/include/nimrtc/engine/fec_config.hpp';
const ENGINE_TRANSPORT = 'src/engine/src/engine_transport.cpp';
const ENGINE_CMAKE    = 'src/engine/CMakeLists.txt';
const TESTS_CMAKE     = 'tests/CMakeLists.txt';
const SEAM_HPP        = 'src/plugins/include/nimrtc/plugins/redundancy_codec.hpp';
const FEC_HPP         = 'src/modules/fec/include/nimrtc/fec/fec.hpp';
const FEC_CODEC_CPP   = 'src/modules/fec/src/fec_codec.cpp';
const FEC_STATE_HPP   = 'src/engine/src/engine_fec_state.hpp';
const MODULE_DIR      = 'src/modules/fec';
const TEST_BUDGET     = 'tests/test_r2_fec_budget.cpp';
const MANIFEST        = 'docs/api/public_headers.manifest';
const CLASSIFICATION  = 'tests/test_api_classification.cpp';
const LAYER_TOOL      = 'tools/check_engine_layering.py';

const BINARY_ULPFEC   = 'test_fec_ulpfec.exe';
const BINARY_FLEXFEC  = 'test_fec_flexfec.exe';
const BINARY_RECOVERY = 'test_fec_recovery.exe';
const BINARY_BUDGET   = 'test_r2_fec_budget.exe';

// ---------------------------------------------------------------------------
// 帮助函数
// ---------------------------------------------------------------------------
function readText(rel) {
    return fs.readFileSync(path.join(ROOT, rel), 'utf8');
}

function exists(rel) {
    return fs.existsSync(path.join(ROOT, rel));
}

function run(cmd, args, opts = {}) {
    return spawnSync(cmd, args, {
        cwd: ROOT,
        encoding: 'utf8',
        timeout: 180000,
        ...opts,
    });
}

/**
 * 递归扫 build 树，找 basename **精确等于** @p fileName 的测试二进制。
 * 返回其绝对路径；找不到返回 null。
 */
function findTestBinary(fileName) {
    const buildRoots = [
        path.join(ROOT, 'build'),
        path.join(ROOT, 'build-msvc'),
        path.join(ROOT, 'out', 'build'),
    ];
    for (const root of buildRoots) {
        if (!fs.existsSync(root)) continue;
        const stack = [root];
        while (stack.length) {
            const dir = stack.pop();
            let entries;
            try {
                entries = fs.readdirSync(dir, { withFileTypes: true });
            } catch {
                continue;
            }
            for (const e of entries) {
                const full = path.join(dir, e.name);
                if (e.isDirectory()) {
                    stack.push(full);
                } else if (e.isFile() && e.name === fileName) {
                    return full;
                }
            }
        }
    }
    return null;
}

/** 跑一个 gtest 二进制（可选 gtest 过滤），断言退出码 0 且没有 SKIP。 */
function runGtest(bin, filter) {
    const args = filter ? [`--gtest_filter=${filter}`] : [];
    const res = spawnSync(bin, args, {
        cwd: ROOT,
        encoding: 'utf8',
        timeout: 180000,
    });
    const out = (res.stdout || '') + (res.stderr || '');
    assert.equal(res.status, 0, `测试二进制必须全绿：\n${out}`);
    assert.doesNotMatch(
        out,
        /\[  SKIPPED  \]/,
        `验收标准对应的用例必须真跑，不能 SKIP：\n${out}`
    );
    assert.match(out, /\[  PASSED  \]|\[       OK \]/, `测试二进制必须报通过：\n${out}`);
    return out;
}

/** 递归收集一个目录下所有文件（相对路径）。 */
function collectFiles(dir) {
    const out = [];
    const stack = [dir];
    while (stack.length) {
        const cur = stack.pop();
        let entries;
        try {
            entries = fs.readdirSync(cur, { withFileTypes: true });
        } catch {
            continue;
        }
        for (const e of entries) {
            const full = path.join(cur, e.name);
            if (e.isDirectory()) {
                stack.push(full);
            } else {
                out.push(full);
            }
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// 一、验收标准 1：ULPFEC 格式逐字节符合 RFC 5109
// ---------------------------------------------------------------------------

test('验收标准 1：ULPFEC golden —— 固定输入的 FEC 包逐字节符合 RFC 5109', () => {
    const bin = findTestBinary(BINARY_ULPFEC);
    assert.ok(bin, `找不到 ${BINARY_ULPFEC}（build/ 下必须存在，先前门禁失败于 build 缺失）`);
    // 用例 RepairPacketMatchesRfc5109Golden 对固定输入逐字节比对 RFC 5109
    // 的 FEC 头 + level-0 头 + XOR 载荷。
    runGtest(bin, 'UlpfecFormat.RepairPacketMatchesRfc5109Golden');
    // 同二进制的恢复 golden 也一并跑（验收标准 3 的模块层腿）。
    runGtest(bin, 'UlpfecFormat.RecoveryRestoresTheMissingMember');

    // wire-format 常量在公共头里（ADR-015）。
    const hpp = readText(FEC_HPP);
    assert.match(hpp, /kUlpfecHeaderSize\s*=\s*10;/, 'RFC 5109 FEC 头必须为 10 字节');
    assert.match(hpp, /kUlpfecPayloadPrefixSize/, 'ULPFEC 前缀（FEC 头 + level-0 头）常量必须存在');
});

// ---------------------------------------------------------------------------
// 二、验收标准 2：FlexFEC 格式逐字节符合 RFC 8627
// ---------------------------------------------------------------------------

test('验收标准 2：FlexFEC golden —— 固定输入的 FEC 包逐字节符合 RFC 8627', () => {
    const bin = findTestBinary(BINARY_FLEXFEC);
    assert.ok(bin, `找不到 ${BINARY_FLEXFEC}`);
    runGtest(bin, 'FlexfecFormat.RepairPacketMatchesRfc8627Golden');
    runGtest(bin, 'FlexfecFormat.RecoveryRestoresTheMissingMember');

    const hpp = readText(FEC_HPP);
    assert.match(hpp, /kFlexfecHeaderSize\s*=\s*13;/, 'RFC 8627 FEC 头必须为 13 字节');
    assert.match(hpp, /kFlexfecMaxGroupSize\s*=\s*15;/, 'FlexFEC 掩码宽 15');
});

// ---------------------------------------------------------------------------
// 三、验收标准 3：接收端从 FEC 流恢复一个丢失的媒体包
// ---------------------------------------------------------------------------

test('验收标准 3：丢一个媒体包 → 从 FEC 流恢复（缝层 + 引擎层）', () => {
    const recovery = findTestBinary(BINARY_RECOVERY);
    const budget   = findTestBinary(BINARY_BUDGET);
    assert.ok(recovery, `找不到 ${BINARY_RECOVERY}`);
    assert.ok(budget, `找不到 ${BINARY_BUDGET}`);

    // 缝层：两个 scheme 各自的 IRedundancyCodec 经
    // encode_fec_repair / decode_fec_repair 恢复被丢的成员（参数化用例）。
    runGtest(
        recovery,
        'FecRecoveryTest/Schemes.ADroppedMemberIsRecoveredFromTheFecStream'
    );
    // 引擎层：入站媒体 + 修复包 → 恢复的包进入媒体路径。
    runGtest(
        budget,
        'FecEngineTest.AMediaPacketDroppedOnTheWireIsRecoveredFromTheFecStream'
    );
    // 引擎的接收端按 (ssrc, group) 缓存受保护媒体包（engine_fec_state.hpp）。
    assert.match(
        readText(FEC_STATE_HPP),
        /rx_rings_/,
        'FecState 必须按 SSRC 缓存接收到的媒体包'
    );
});

// ---------------------------------------------------------------------------
// 四、验收标准 4：恢复计入 fec_recovered，不进入 RTX 重传
// ---------------------------------------------------------------------------

test('验收标准 4：恢复计数在 fec_recovered，RTX 计数不受影响', () => {
    const budget = findTestBinary(BINARY_BUDGET);
    assert.ok(budget, `找不到 ${BINARY_BUDGET}`);

    // 引擎用例断言 fec_recovered() == 1：恢复归 FEC 流，不是 RTX 重传。
    const out = runGtest(
        budget,
        'FecEngineTest.AMediaPacketDroppedOnTheWireIsRecoveredFromTheFecStream'
    );
    assert.match(out, /\[  PASSED  \]/, '恢复用例必须全绿');

    // 计数发生在 FEC 状态里（++fec_recovered_），且 FEC 包本身不进媒体路径
    // —— 修复包在 route_inbound_rtp 里经 FEC demux 后直接 return。
    const state = readText(FEC_STATE_HPP);
    assert.match(
        state,
        /\+\+fec_recovered_;/,
        '恢复必须计入 fec_recovered 计数器'
    );
    const transport = readText(ENGINE_TRANSPORT);
    assert.match(
        transport,
        /fec_->on_repair_packet/,
        '修复包必须交给 FecState::on_repair_packet 恢复'
    );
    assert.match(
        transport,
        /the repair packet itself never enters the media path/,
        'FEC 包本身不得进入媒体路径'
    );
});

// ---------------------------------------------------------------------------
// 五、验收标准 5：发送端预算 —— 开销封顶 + pacer 钳制
// ---------------------------------------------------------------------------

test('验收标准 5：预算 —— 保护包不超过上限，链路紧张时受 pacer 钳制', () => {
    const budget = findTestBinary(BINARY_BUDGET);
    assert.ok(budget, `找不到 ${BINARY_BUDGET}`);

    // 封顶：一个组一旦让累计修复字节超过 fec_overhead_percent 的媒体字节，
    // 宁可不发（maybe_take_repair 拒绝，fec_sent 不涨）。
    runGtest(
        budget,
        'FecBudgetUnitTest.TheCumulativeCapNeverExceedsTheConfiguredOverhead'
    );
    // pacer 钳制：媒体已填满调度窗口时保护包暂停，窗口无修复时实际开销归零；
    // 无 pacer（速率 0）则钳制关闭。
    runGtest(
        budget,
        'FecBudgetUnitTest.ThePacerClampSuspendsRepairsWhenTheLinkIsTight'
    );

    // 引擎读 plugins::IPacer 的速率，不实现 pacer（Layout 约束）。
    const transport = readText(ENGINE_TRANSPORT);
    assert.match(
        transport,
        /scheduler_->pacing_rate\(plugins::PacedClass::kVideo\)/,
        '引擎必须读 scheduler 的 pacer 视频速率来钳制保护包'
    );
    // 预算策略在引擎的 FEC 状态里体现「宁可不发也不超预算」。
    assert.match(
        readText(FEC_STATE_HPP),
        /宁可不发|over the budget|prefer[^.]*no repair/,
        '预算策略必须体现「宁可不发也不超预算」'
    );
});

// ---------------------------------------------------------------------------
// 六、验收标准 6：FEC 默认关，profile 白名单里才开
// ---------------------------------------------------------------------------

test('验收标准 6：默认关闭 —— 空 scheme + 非白名单 profile 无 FEC', () => {
    const budget = findTestBinary(BINARY_BUDGET);
    assert.ok(budget, `找不到 ${BINARY_BUDGET}`);

    // 引擎层：默认配置（scheme 空、profile "auto"）下，入站修复包不归因于
    // FEC，fec_sent / fec_recovered 保持 0。
    runGtest(
        budget,
        'FecEngineTest.FecIsOffByDefaultAndARepairPacketIsNotRecovered'
    );

    // additive 配置键，默认关闭（空 scheme + 20 % + 白名单默认两档）。
    // 声明自 v1.4x V5 起住在归属头 `fec_config.hpp` 里（`engine.hpp` 通过
    // 继承 + include 仍然可见同样的扁平字段，调用方写法逐字节不变）。
    const header = readText(FEC_HEADER);
    assert.match(
        header,
        /std::string\s+fec_scheme_name;[^\n]*empty = FEC off/,
        'fec_scheme_name 必须默认空（FEC 关）'
    );
    assert.match(
        header,
        /std::uint8_t\s+fec_overhead_percent\s*=\s*20;/,
        'fec_overhead_percent 必须默认 20（R2-2）'
    );
    assert.match(
        header,
        /fec_enabled_profiles\s*=\s*\{?"conference"/,
        '白名单默认必须含 conference（R2-2）'
    );
    // 公共表面仍然可见这些键：`EngineConfig` 继承归属头的 keys 结构。
    const engineHeader = readText(ENGINE_HEADER);
    assert.match(
        engineHeader,
        /public\s+FecConfigKeys/,
        'EngineConfig 必须继承 FecConfigKeys（配置键仍从 engine.hpp 可见）'
    );
    // 统计计数器仍在公共面（Stats 在 engine.hpp —— V5 不下沉统计字段）。
    assert.match(
        engineHeader,
        /fec_sent\(\)/,
        '公共表面必须暴露 fec_sent 计数'
    );
    assert.match(
        engineHeader,
        /fec_recovered\(\)/,
        '公共表面必须暴露 fec_recovered 计数'
    );
    assert.match(
        engineHeader,
        /fec_overhead_bps\(\)/,
        '公共表面必须暴露 fec_overhead_bps 计数'
    );
});

// ---------------------------------------------------------------------------
// 七、引擎只认缝：无具体 scheme 名、无 fec 模块头（含 R1 门禁不回归）
// ---------------------------------------------------------------------------

test('验收标准（§设计 R2-1）：引擎只经缝驱动 FEC，源码不出现 scheme 名', () => {
    // 符号级门禁：check_engine_layering.py 必须全过。
    const layering = run('python', [LAYER_TOOL]);
    assert.equal(
        layering.status,
        0,
        `check_engine_layering.py 必须退出码 0：\n${layering.stdout}${layering.stderr}`
    );

    // R1 门禁保持：src/engine/** 不得出现 ULPFEC/FlexFEC 字面量（引擎只经
    // 缝的常量匹配方案，不认具体 scheme 名）。
    const engineFiles = collectFiles('src/engine');
    assert.ok(engineFiles.length > 0, 'src/engine/ 必须存在且可扫描');
    const offenders = [];
    for (const f of engineFiles) {
        const src = readText(f);
        if (/ULPFEC|FlexFEC/i.test(src)) offenders.push(f);
    }
    assert.deepEqual(
        offenders,
        [],
        '引擎源码不得出现 ULPFEC/FlexFEC 字面量（R1 门禁 + R2 约束）'
    );

    // 引擎只 include 缝头，不 include 模块实现头（Layout Invariant 4）。
    const transport = readText(ENGINE_TRANSPORT);
    assert.match(
        transport,
        /#include\s*<nimrtc\/plugins\/redundancy_codec\.hpp>/,
        'engine_transport.cpp 必须 include 缝头（FEC 骑 R1 的缝）'
    );
    assert.match(
        transport,
        /#include\s*"engine_fec_state\.hpp"/,
        '引擎的 FEC 状态在 engine/src/ 的私有头里'
    );
    for (const f of engineFiles) {
        const src = readText(f);
        assert.doesNotMatch(
            src,
            /#include\s*<nimrtc\/fec\//,
            `引擎不得 include 模块实现头 nimrtc/fec/（L4）：${f}`
        );
    }

    // 缝提供两个 scheme-id 常量与默认方案解析（ULPFEC 先、FlexFEC 后）。
    const seam = readText(SEAM_HPP);
    assert.match(
        seam,
        /kXorMaskFecSchemeId\s*=\s*"ulpfec"/,
        '缝头必须定义 XOR-mask（ULPFEC）scheme id 常量'
    );
    assert.match(
        seam,
        /kFlexibleMaskFecSchemeId\s*=\s*"flexfec"/,
        '缝头必须定义 flexible-mask（FlexFEC）scheme id 常量'
    );
    assert.match(
        seam,
        /resolve_default_fec_codec\(\)/,
        '缝头必须提供默认方案解析（ULPFEC 优先）'
    );
    // 模块以两个 id 注册（Q1-a）。
    assert.match(
        readText(FEC_CODEC_CPP),
        /NIMRTC_REGISTER_CODEC\(\s*ulpfec\s*,/,
        'fec 模块必须以 id "ulpfec" 注册'
    );
    assert.match(
        readText(FEC_CODEC_CPP),
        /NIMRTC_REGISTER_CODEC\(\s*flexfec\s*,/,
        'fec 模块必须以 id "flexfec" 注册'
    );
});

// ---------------------------------------------------------------------------
// 八、构建接线 + ADR-015 同步
// ---------------------------------------------------------------------------

test('构建接线：测试已注册，模块被引擎 PRIVATE 链接，模块自包含，manifest 同步', () => {
    const testsCmake = readText(TESTS_CMAKE);
    assert.match(testsCmake, /test_r2_fec_budget/, 'tests/CMakeLists.txt 必须注册 test_r2_fec_budget');
    assert.match(
        testsCmake,
        /target_link_libraries\(test_r2_fec_budget[\s\S]*?nimrtc::fec/,
        'test_r2_fec_budget 必须链接 nimrtc::fec（Q1-a 拉入注册表登记）'
    );
    assert.match(
        testsCmake,
        /test_r2_fec_budget[\s\S]{0,400}?src\/engine\/src/,
        'test_r2_fec_budget 必须把 engine/src 放在 include 路径上（驱动 FecState）'
    );

    const engineCmake = readText(ENGINE_CMAKE);
    assert.match(
        engineCmake,
        /add_subdirectory\(\s*\.\.\/modules\/fec/,
        'engine/CMakeLists.txt 必须添加 fec 模块（Q2-a）'
    );
    assert.match(
        engineCmake,
        /nimrtc::fec/,
        'engine 必须 PRIVATE 链接 nimrtc::fec'
    );

    // 模块自包含（L3）：CMakeLists.txt + include/ + src/ + tests/。
    for (const sub of ['CMakeLists.txt', 'include', 'src', 'tests']) {
        assert.ok(
            exists(path.join(MODULE_DIR, sub)),
            `${MODULE_DIR}/${sub} 必须存在（L3 自包含）`
        );
    }
    assert.ok(exists(TEST_BUDGET), `预算测试必须存在：${TEST_BUDGET}`);

    // ADR-015：公共头清单与分类基线同步。
    //
    // 判据是「清单与基线一致」，不是一个具体数字：基线会随后续切片新增
    // 公共头而变（V5 的四个归属头把它从 205 推到 209），把数字钉死会让
    // 一条**仍然成立**的判据在别的片落地后报红 —— 那正是「数字漂移」的
    // 失败模式。所以这里断言的是**关系**：分类基线 == 清单声明的 count。
    assert.match(
        readText(MANIFEST),
        /src\/modules\/fec\/include\/nimrtc\/fec\/fec\.hpp/,
        'manifest 必须登记 fec 模块公共头'
    );
    const manifestCount = readText(MANIFEST).match(/^#\s*count:\s*(\d+)\s*$/m);
    assert.ok(manifestCount, 'manifest 必须声明 # count: N');
    assert.match(
        readText(CLASSIFICATION),
        new RegExp(`kBaselineHeaderCount\\s*=\\s*${manifestCount[1]};`),
        `公共头分类基线必须与 manifest 的 count（${manifestCount[1]}）一致`
    );
});
