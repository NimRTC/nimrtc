// 验收测试 — 切片 r1-redundancy-seam（v1.4 Track R wave 1）
//
// 门禁②要求：每一条验收标准对应一条「真正跑起来」的用例，不能是 todo/skip。
// 本文件把 specs/slices/r1-redundancy-seam.md §验收标准 的五条判据逐条落成
// 真实断言。验证手段有两族：
//
//   · 真跑新增的单元测试二进制 `test_r1_redundancy`（模块格式 + 缝 + SDP
//     golden）与 `test_r1_redundancy_engine`（引擎 round-trip + 负对照 +
//     默认关闭），按 gtest 用例名逐条断言对应验收标准；
//   · 读源做静态断言（引擎默认关闭的 additive 键、offer 路径不写 RED、
//     引擎只认缝、无 ULPFEC/FlexFEC scheme 名）+ 真跑
//     `tools/check_engine_layering.py`（验收标准 5 的符号级门禁）。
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

const ENGINE_HEADER  = 'src/engine/include/nimrtc/engine/engine.hpp';
// The RED configuration keys' **owner header** (v1.4x V5 moved them out of
// `engine.hpp`; the flat fields are unchanged, only the declaration's
// location moved — see `specs/slices/v1.4x-parallel-enablement.md`).
// The criterion below is about the *value and the default*, so it is
// asserted where the declaration now lives.
const REDUNDANCY_HEADER = 'src/engine/include/nimrtc/engine/redundancy_config.hpp';
const ENGINE_TRANSPORT = 'src/engine/src/engine_transport.cpp';
const ENGINE_SIGNALING = 'src/engine/src/engine_signaling.cpp';
const ENGINE_CMAKE   = 'src/engine/CMakeLists.txt';
const TESTS_CMAKE    = 'tests/CMakeLists.txt';
const SEAM_HPP       = 'src/plugins/include/nimrtc/plugins/redundancy_codec.hpp';
const SDP_HPP        = 'src/modules/sdp/include/nimrtc/sdp/redundancy.hpp';
const SDP_CPP        = 'src/modules/sdp/src/redundancy.cpp';
const MODULE_DIR     = 'src/modules/redundancy';
const TEST_FORMAT    = 'tests/test_r1_redundancy.cpp';
const TEST_ENGINE    = 'tests/test_r1_redundancy_engine.cpp';
const LAYER_TOOL     = 'tools/check_engine_layering.py';

const BINARY_FORMAT  = 'test_r1_redundancy.exe';
const BINARY_ENGINE  = 'test_r1_redundancy_engine.exe';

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
// 一、验收标准 1：SDP offer 的 RED 两行同时出现
// ---------------------------------------------------------------------------

test('验收标准 1：SDP golden —— a=rtpmap:<pt> red/... 与 a=fmtp:<pt> ... 两行同时存在', () => {
    const bin = findTestBinary(BINARY_FORMAT);
    assert.ok(bin, `找不到 ${BINARY_FORMAT}（build/ 下必须存在，先前门禁失败于 build 缺失）`);
    // 用例 the_offer_golden_lines_are_emitted_together 对序列化后的 offer
    // 文本断言 `a=rtpmap:96 red/48000/2` 与 `a=fmtp:96 111/111` 同时出现。
    runGtest(bin, 'redundancy_slice.the_offer_golden_lines_are_emitted_together');
    runGtest(bin, 'redundancy_slice.the_sdp_write_helpers_produce_the_rfc_values');
    // 写出侧由 sdp 模块提供 helper（引擎侧不写 RED SDP —— 见验收标准 4）。
    const hpp = readText(SDP_HPP);
    assert.match(hpp, /red_rtpmap\(/, 'sdp::red_rtpmap 必须存在');
    assert.match(hpp, /red_fmtp_body\(/, 'sdp::red_fmtp_body 必须存在');
});

// ---------------------------------------------------------------------------
// 二、验收标准 2：接收端把 RED 还原成原始 PT 并交给媒体路径
// ---------------------------------------------------------------------------

test('验收标准 2：模块格式 + 引擎 round-trip 还原出原始 PT 与载荷', () => {
    const format = findTestBinary(BINARY_FORMAT);
    const engine = findTestBinary(BINARY_ENGINE);
    assert.ok(format, `找不到 ${BINARY_FORMAT}`);
    assert.ok(engine, `找不到 ${BINARY_ENGINE}`);

    // 模块层：build_payload / parse_payload 还原主块。
    runGtest(format, 'redundancy_slice.the_module_round_trip_restores_the_primary');
    // 缝层：IRedundancyCodec::encode / decode 走注册表实例还原。
    runGtest(format, 'redundancy_slice.the_seam_round_trips_a_primary_and_redundant_blocks');
    // 引擎层：入站 RED 包被解复用，主块（真实 Opus 帧）到达媒体路径。
    runGtest(
        engine,
        'RedundancyEngineTest.AnInboundRedPacketIsUnwrappedAndItsPrimaryReachesTheMediaPath'
    );
    // 引擎侧还原走的必须是缝（decode 后按原 PT 转发媒体路径）。
    const transport = readText(ENGINE_TRANSPORT);
    assert.match(
        transport,
        /->decode\(/,
        'engine_transport.cpp 必须经 IRedundancyCodec::decode 还原'
    );
});

// ---------------------------------------------------------------------------
// 三、验收标准 3：负对照——损坏的冗余块只丢一个包
// ---------------------------------------------------------------------------

test('验收标准 3：损坏冗余块只丢一个包，不产生幽灵媒体包', () => {
    const format = findTestBinary(BINARY_FORMAT);
    const engine = findTestBinary(BINARY_ENGINE);
    assert.ok(format, `找不到 ${BINARY_FORMAT}`);
    assert.ok(engine, `找不到 ${BINARY_ENGINE}`);

    // 模块层：整包被拒，完好的主块不泄漏。
    runGtest(format, 'redundancy_slice.a_corrupt_redundant_block_drops_the_whole_payload');
    // 引擎层：恰好一次丢包（redundancy_drops() == 1），主块不成为第二个媒体包。
    runGtest(
        engine,
        'RedundancyEngineTest.ACorruptRedundantBlockDropsExactlyOnePacket'
    );

    const transport = readText(ENGINE_TRANSPORT);
    assert.match(transport, /\+\+redundancy_drops_/, '丢包必须计到 redundancy_drops 计数器');
    // 丢包路径必须 return，不再把主块交给媒体路径。
    assert.match(
        transport,
        /\+\+redundancy_drops_[\s\S]{0,400}?return;/,
        '计数后必须直接 return（完好的主块不得泄漏成第二个媒体包）'
    );
});

// ---------------------------------------------------------------------------
// 四、验收标准 4：RED 默认关闭，SDP 与出站流与今天逐字节一致
// ---------------------------------------------------------------------------

test('验收标准 4：默认关闭 —— 入站 demux 惰性，SDP 与出站流不变', () => {
    const engine = findTestBinary(BINARY_ENGINE);
    assert.ok(engine, `找不到 ${BINARY_ENGINE}`);

    // 引擎层：未配置 RED 时，PT 96 的包不归因于 RED（demux 惰性）。
    runGtest(engine, 'RedundancyEngineTest.AnUnconfiguredRedPacketTakesTheOrdinaryPath');

    // 配置键是 additive 的，默认关闭：空 codec 名 + PT 0。
    // 声明自 v1.4x V5 起住在归属头 `redundancy_config.hpp` 里（`engine.hpp`
    // 通过继承 + include 仍然可见同样的扁平字段，调用方写法逐字节不变）。
    const header = readText(REDUNDANCY_HEADER);
    assert.match(
        header,
        /std::string\s+redundancy_codec_name;[^\n]*empty = redundancy off/,
        'redundancy_codec_name 必须默认空（关闭）'
    );
    assert.match(
        header,
        /std::uint8_t\s+redundancy_payload_type\s*=\s*0;/,
        'redundancy_payload_type 必须默认 0（关闭）'
    );
    // 公共表面仍然可见这两个键：`EngineConfig` 继承归属头的 keys 结构。
    const engineHeader = readText(ENGINE_HEADER);
    assert.match(
        engineHeader,
        /public\s+RedundancyConfigKeys/,
        'EngineConfig 必须继承 RedundancyConfigKeys（配置键仍从 engine.hpp 可见）'
    );

    // SDP 侧：offer 生成路径（engine_signaling.cpp）不写 RED —— 引擎侧没有
    // RED 开关接线，默认 offer 与今天逐字节一致；RED 写出只存在于 sdp 模块
    // 的 helper，供宿主显式使用。
    const signaling = readText(ENGINE_SIGNALING);
    assert.doesNotMatch(
        signaling,
        /red_rtpmap|red_fmtp|redundancy_payload_type|redundancy_codec_name/,
        'offer/answer 生成路径不得引用 RED 写出或 RED 配置键'
    );

    // 出站流侧：引擎只有入站 demux（decode），没有出站 RED 打包（encode）。
    const transport = readText(ENGINE_TRANSPORT);
    assert.doesNotMatch(
        transport,
        /->encode\(/,
        'engine_transport.cpp 不得有出站 RED 打包路径（RED 默认关闭不出站）'
    );
});

// ---------------------------------------------------------------------------
// 五、验收标准 5：引擎只认缝，源码不出现具体 scheme 名（ULPFEC/FlexFEC）
// ---------------------------------------------------------------------------

test('验收标准 5：引擎源码无 ULPFEC/FlexFEC，只经 plugins::IRedundancyCodec', () => {
    // 符号级门禁：check_engine_layering.py 的规则 1/2 必须全过。
    const layering = run('python', [LAYER_TOOL]);
    assert.equal(
        layering.status,
        0,
        `check_engine_layering.py 必须退出码 0：\n${layering.stdout}${layering.stderr}`
    );

    // 只读引用检查：src/engine/** 里不得出现具体 FEC scheme 名。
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
        '引擎源码不得出现 ULPFEC/FlexFEC（FEC 是 R2，引擎不认具体 scheme 名）'
    );

    // 引擎只 include 缝头，不 include 模块实现头。
    const transport = readText(ENGINE_TRANSPORT);
    assert.match(
        transport,
        /#include\s*<nimrtc\/plugins\/redundancy_codec\.hpp>/,
        'engine_transport.cpp 必须 include 缝头 nimrtc/plugins/redundancy_codec.hpp'
    );
    for (const f of engineFiles) {
        const src = readText(f);
        assert.doesNotMatch(
            src,
            /#include\s*<nimrtc\/redundancy\//,
            `引擎不得 include 模块实现头 nimrtc/redundancy/（L4）：${f}`
        );
    }
    // 缝注册 id 为 "red"（Q1-a）。
    assert.match(
        readText(SEAM_HPP),
        /resolve_redundancy_codec\(/,
        '缝头必须提供 resolve_redundancy_codec'
    );
    assert.match(
        readText('src/modules/redundancy/src/redundancy.cpp'),
        /NIMRTC_REGISTER_CODEC\(\s*red\s*,/,
        '模块必须以 id "red" 注册（Q1-a）'
    );
});

// ---------------------------------------------------------------------------
// 六、构建接线与产物在树上
// ---------------------------------------------------------------------------

test('构建接线：两个测试已注册，模块被引擎 PRIVATE 链接，模块自包含', () => {
    const testsCmake = readText(TESTS_CMAKE);
    assert.match(testsCmake, /test_r1_redundancy\b/, 'tests/CMakeLists.txt 必须注册 test_r1_redundancy');
    assert.match(testsCmake, /test_r1_redundancy_engine/, 'tests/CMakeLists.txt 必须注册 test_r1_redundancy_engine');
    assert.match(
        testsCmake,
        /target_link_libraries\(test_r1_redundancy[\s\S]*?nimrtc::redundancy/,
        'test_r1_redundancy 必须链接 nimrtc::redundancy（拉入注册表登记）'
    );

    const engineCmake = readText(ENGINE_CMAKE);
    assert.match(
        engineCmake,
        /add_subdirectory\(\s*\.\.\/modules\/redundancy/,
        'engine/CMakeLists.txt 必须添加 redundancy 模块（Q2-a）'
    );
    assert.match(
        engineCmake,
        /nimrtc::redundancy/,
        'engine 必须 PRIVATE 链接 nimrtc::redundancy'
    );

    // 模块自包含（L3）：CMakeLists.txt + include/ + src/ + tests/。
    for (const sub of ['CMakeLists.txt', 'include', 'src', 'tests']) {
        assert.ok(
            exists(path.join(MODULE_DIR, sub)),
            `${MODULE_DIR}/${sub} 必须存在（L3 自包含）`
        );
    }
    assert.ok(exists(TEST_FORMAT), `切片格式测试必须存在：${TEST_FORMAT}`);
    assert.ok(exists(TEST_ENGINE), `切片引擎测试必须存在：${TEST_ENGINE}`);
    assert.ok(exists(SDP_CPP), `sdp 实现必须存在：${SDP_CPP}`);
});
