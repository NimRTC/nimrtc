// 验收测试 — 切片 r6-svc-receive-vp9（v1.4 Track R wave 4）
//
// 门禁②要求：每一条验收标准对应一条「真正跑起来」的用例，不能是 todo/skip。
// 本文件把 specs/slices/r6-svc-receive-vp9.md §验收标准 的四条判据逐条
// 落成真实断言。验证手段有两族：
//
//   · 真跑新增的 gtest 二进制：
//       `test_vp9_svc`           —— 模块级：VP9 payload descriptor + SS
//                                  结构的解析，与依赖闭包（祖先必解、
//                                  更高不解）的纯函数；
//       `test_r6_svc_receive`    —— 引擎级：请求层 1 时层 2 不解、层 0 解；
//       `test_r6_layer_switch`   —— 引擎级：上下切换不冻结（无重置、无
//                                  关键帧请求），统计 `decoded_layer` 跟随请求；
//   · 读源做静态断言（additive 公共表面、引擎不碰 vp9 模块头）+ 真跑
//     `tools/check_engine_layering.py`（引擎分层不回归）。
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

const ENGINE_HEADER = 'src/engine/include/nimrtc/engine/engine.hpp';
// The SVC configuration keys' **owner header** (v1.4x V5 moved them out of
// `engine.hpp`; the flat fields are unchanged, only the declaration's
// location moved — see `specs/slices/v1.4x-parallel-enablement.md`).
// The criterion below is about the *values and the defaults*, so it is
// asserted where the declarations now live.
const SVC_HEADER = 'src/engine/include/nimrtc/engine/svc_config.hpp';
const TESTS_CMAKE = 'tests/CMakeLists.txt';
const VP9_TESTS_CMAKE = 'src/modules/vp9/tests/CMakeLists.txt';
const MANIFEST = 'docs/api/public_headers.manifest';
const SVC_HPP = 'src/modules/vp9/include/nimrtc/vp9/svc.hpp';
const TEST_RECEIVE = 'tests/test_r6_svc_receive.cpp';
const TEST_SWITCH = 'tests/test_r6_layer_switch.cpp';
const LAYER_TOOL = 'tools/check_engine_layering.py';

const BINARY_RECEIVE = 'test_r6_svc_receive.exe';
const BINARY_SWITCH = 'test_r6_layer_switch.exe';
const BINARY_VP9_SVC = 'test_vp9_svc.exe';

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
// 一、验收标准 1：请求层 1 时，层 2 的帧**没有**被解码
// ---------------------------------------------------------------------------

test('验收标准 1：请求层 1 时层 2 不解（解码到请求层为止）', () => {
    const bin = findTestBinary(BINARY_RECEIVE);
    assert.ok(bin, `找不到 ${BINARY_RECEIVE}（build/ 下必须存在，先前门禁失败于 build 缺失）`);

    // 请求层 1：SID 0 与 SID 1 解，SID 2 的帧在解码前被丢弃
    // （decoded_frames_per_spatial_layer[2] == 0，video_frames_received
    // 只计被放行的帧）。
    runGtest(bin, 'R6SvcReceive.RequestLayerOneDecodesAncestorsRejectsHigher');
    // 请求层 0（默认）：SID 1 / SID 2 都不解。
    runGtest(bin, 'R6SvcReceive.RequestBaseDecodesBaseOnly');
});

// ---------------------------------------------------------------------------
// 二、验收标准 2：祖先层必须解（依赖闭包）
// ---------------------------------------------------------------------------

test('验收标准 2：请求层 1 时层 0 被解（祖先闭包）', () => {
    const bin = findTestBinary(BINARY_RECEIVE);
    assert.ok(bin, `找不到 ${BINARY_RECEIVE}`);

    // 请求层 1：层 0 的帧**被**解码（decoded_frames_per_spatial_layer[0] > 0）。
    runGtest(bin, 'R6SvcReceive.RequestLayerOneDecodesAncestorsRejectsHigher');
    // 带 layer-info 的流：请求层 0 时层 0 解、层 1/2 不解。
    runGtest(bin, 'R6SvcReceive.RequestBaseDecodesBaseOnly');
    // 不带 layer-info 的单层流按 base 处理（今天的行为，SVC 统计保持空）。
    runGtest(bin, 'R6SvcReceive.FramesWithoutLayerInfoTreatedAsBase');
});

// ---------------------------------------------------------------------------
// 三、验收标准 3：上下切换不冻结（无重置、无关键帧请求）
// ---------------------------------------------------------------------------

test('验收标准 3：切换不冻结（无重置、无关键帧请求）', () => {
    const bin = findTestBinary(BINARY_SWITCH);
    assert.ok(bin, `找不到 ${BINARY_SWITCH}`);

    // 0 → 2 → 0 整轮切换：解码计数跨切换单调累加（没有重置），
    // PLI / 关键帧队列保持零（没有关键帧请求）。
    runGtest(bin, 'R6LayerSwitch.SwitchUpDownWithoutFreezeAndReportsLayer');
    // 上来再下去、再上来：同一个解码状态持续工作，计数不重置。
    runGtest(bin, 'R6LayerSwitch.RepeatedSwitchIsMonotonic');
});

// ---------------------------------------------------------------------------
// 四、验收标准 4：统计里的 decoded_layer 跟随请求层变化
// ---------------------------------------------------------------------------

test('验收标准 4：decoded_layer 跟随请求层变化', () => {
    const bin = findTestBinary(BINARY_SWITCH);
    assert.ok(bin, `找不到 ${BINARY_SWITCH}`);

    // 请求 0 → "sp0"，请求 2 → "sp2"，再请求 0 → "sp0"（同一个测试用例
    // 断言三个阶段，与 R4 active_rid 同一形状）。
    runGtest(bin, 'R6LayerSwitch.SwitchUpDownWithoutFreezeAndReportsLayer');
});

// ---------------------------------------------------------------------------
// 五、模块级：VP9 descriptor + SS 解析与依赖闭包（本片的权威 wire 解析）
// ---------------------------------------------------------------------------

test('模块解析：VP9 payload descriptor + SS 结构 + 依赖闭包全绿', () => {
    const bin = findTestBinary(BINARY_VP9_SVC);
    assert.ok(bin, `找不到 ${BINARY_VP9_SVC}`);

    // 全部用例真跑：descriptor 各字段、SS 结构、闭包纯函数、截断健壮性。
    runGtest(bin);
});

// ---------------------------------------------------------------------------
// 六、公共表面全部 additive：配置键 + 统计字段 + 运行时旋钮
// ---------------------------------------------------------------------------

test('验收标准（§公共表面）：additive 配置键 + 统计字段 + 运行时旋钮', () => {
    const header = readText(ENGINE_HEADER);
    // EngineConfig 新增两个配置键（默认值 = 今天的行为）。
    // 声明自 v1.4x V5 起住在归属头 `svc_config.hpp` 里（`engine.hpp` 通过
    // 继承 + include 仍然可见同样的扁平字段，调用方写法逐字节不变）。
    const keys = readText(SVC_HEADER);
    assert.match(
        keys,
        /bool\s+svc_receive_enabled\s*=\s*false;/,
        'EngineConfig 必须新增 svc_receive_enabled（默认 false = 今天的行为）'
    );
    assert.match(
        keys,
        /std::uint32_t\s+svc_max_layer\s*=\s*0;/,
        'EngineConfig 必须新增 svc_max_layer（默认 0 = 只解 base）'
    );
    // 公共表面仍然可见这些键：`EngineConfig` 继承归属头的 keys 结构。
    assert.match(
        header,
        /public\s+SvcConfigKeys/,
        'EngineConfig 必须继承 SvcConfigKeys（配置键仍从 engine.hpp 可见）'
    );
    // VideoStreamStats 新增实际解码层的报告（与 active_rid 同一形状）。
    assert.match(
        header,
        /std::string\s+decoded_layer;/,
        'VideoStreamStats 必须新增 decoded_layer（"" = 无 SVC 接收）'
    );
    assert.match(
        header,
        /std::vector<std::uint64_t>\s+decoded_frames_per_spatial_layer;/,
        'VideoStreamStats 必须新增 decoded_frames_per_spatial_layer'
    );
    // 运行时旋钮：set_video_receive_max_layer 是切换测试驱动的臂点。
    assert.match(
        header,
        /plugins::Status\s+set_video_receive_max_layer\(\s*std::string_view\s+stream_id,/,
        '引擎必须暴露 set_video_receive_max_layer 运行时旋钮'
    );
});

// ---------------------------------------------------------------------------
// 七、分层守则：引擎不碰 vp9 模块头；check_engine_layering.py 退出码 0
// ---------------------------------------------------------------------------

test('分层：引擎源码不 include vp9 模块头；check_engine_layering.py 退出码 0', () => {
    // 符号级门禁：R6 改了 engine_video_streams.cpp / engine_video_state.hpp，
    // 不能带进分层回归。 引擎的接收闸用内联 SID 解析（引擎私有头），
    // 权威 wire 解析在 vp9 模块 —— 引擎源码不得出现 vp9 模块头。
    const layering = run('python', [LAYER_TOOL]);
    assert.equal(
        layering.status,
        0,
        `check_engine_layering.py 必须退出码 0：\n${layering.stdout}${layering.stderr}`
    );

    const engineFiles = collectFiles('src/engine');
    assert.ok(engineFiles.length > 0, 'src/engine/ 必须存在且可扫描');
    const offenders = [];
    for (const f of engineFiles) {
        const src = readText(f);
        // 只禁 `#include`（依赖），不禁注释里的路径引用 ——
        // engine_video_state.hpp 的注释会说明权威解析在
        // `nimrtc/vp9/svc.hpp`（ADR-025 边界本身，不是依赖）。
        if (/#\s*include\s*["<]nimrtc\/vp9\//m.test(src)) offenders.push(f);
    }
    assert.deepEqual(
        offenders,
        [],
        '引擎源码不得 include nimrtc/vp9/ 头（分层闸用引擎私有头的内联解析）'
    );

    // 权威解析属于 vp9 模块：svc.hpp 是模块公共头。
    assert.ok(exists(SVC_HPP), `模块公共头必须存在：${SVC_HPP}`);
});

// ---------------------------------------------------------------------------
// 八、构建接线与产物在树上
// ---------------------------------------------------------------------------

test('构建接线：三个测试已注册，公共头进 manifest，二进制构建出来', () => {
    const testsCmake = readText(TESTS_CMAKE);
    assert.match(
        testsCmake,
        /nimrtc_add_engine_test\(test_r6_svc_receive\s+test_r6_svc_receive\.cpp\)/,
        'tests/CMakeLists.txt 必须注册 test_r6_svc_receive'
    );
    assert.match(
        testsCmake,
        /nimrtc_add_engine_test\(test_r6_layer_switch\s+test_r6_layer_switch\.cpp\)/,
        'tests/CMakeLists.txt 必须注册 test_r6_layer_switch'
    );
    const vp9TestsCmake = readText(VP9_TESTS_CMAKE);
    assert.match(
        vp9TestsCmake,
        /add_executable\(test_vp9_svc\s+test_vp9_svc\.cpp\)/,
        'vp9 模块必须注册 test_vp9_svc'
    );

    for (const f of [TEST_RECEIVE, TEST_SWITCH, SVC_HPP]) {
        assert.ok(exists(f), `切片交付物必须存在：${f}`);
    }

    // 新公共头进 manifest（ADR-015：公共头清单同步）。
    const manifest = readText(MANIFEST);
    assert.match(
        manifest,
        /^src\/modules\/vp9\/include\/nimrtc\/vp9\/svc\.hpp$/m,
        'manifest 必须列出 svc.hpp（新增公共头）'
    );
    assert.match(
        manifest,
        /^src\/engine\/include\/nimrtc\/engine\/engine\.hpp$/m,
        'manifest 必须仍列出 engine.hpp（配置键与统计字段的宿主头）'
    );

    assert.ok(findTestBinary(BINARY_RECEIVE), `${BINARY_RECEIVE} 必须构建出来`);
    assert.ok(findTestBinary(BINARY_SWITCH), `${BINARY_SWITCH} 必须构建出来`);
    assert.ok(findTestBinary(BINARY_VP9_SVC), `${BINARY_VP9_SVC} 必须构建出来`);
});
