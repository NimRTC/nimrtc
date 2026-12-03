// 验收测试 — 切片 r5-ladder-split（v1.4 Track R wave 4）
//
// 门禁②要求：每一条验收标准对应一条「真正跑起来」的用例，不能是 todo/skip。
// 本文件把 specs/slices/r5-ladder-split.md §验收标准 的五条判据逐条落成真实断言。
// 验证手段有两族：
//
//   · 真跑新增的单元测试二进制 `test_r5_ladder_split`（按 gtest 用例名逐条
//     对应验收标准：总和、同一条规则、零权重、高→低顺序、分辨率下限，以及
//     引擎级统计接线）；
//   · 读源做静态断言（additive 公共表面：`encoding_split_enabled` /
//     `encoding_resolution_floor` / `allocated_bps` / `ladder_level`，
//     manifest 同步）+ 真跑 `tools/check_engine_layering.py`（引擎分层不回归）。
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
const TESTS_CMAKE = 'tests/CMakeLists.txt';
const MANIFEST = 'docs/api/public_headers.manifest';
const VIDEO_STREAM_SET = 'src/engine/src/video_stream_set.hpp';
const ENGINE_VIDEO_STATE = 'src/engine/src/engine_video_state.hpp';
const ENGINE_VIDEO_STREAMS = 'src/engine/src/engine_video_streams.cpp';
const TEST_SOURCE = 'tests/test_r5_ladder_split.cpp';
const LAYER_TOOL = 'tools/check_engine_layering.py';

const BINARY = 'test_r5_ladder_split.exe';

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

/** 递归扫 build 树，找 basename **精确等于** @p fileName 的测试二进制。 */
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

// ---------------------------------------------------------------------------
// 一、验收标准 1：流的份额按权重用最大余数法分给 encoding，总和不丢比特
// ---------------------------------------------------------------------------

test('验收标准 1：各 encoding 份额之和等于流的份额（不丢比特）', () => {
    const bin = findTestBinary(BINARY);
    assert.ok(bin, `找不到 ${BINARY}（build/ 下必须存在）`);
    runGtest(bin, 'R5LadderSplit.EncodingSharesSumToTheStreamShare');
});

// ---------------------------------------------------------------------------
// 二、验收标准 2：分配用的是既有规则（不是新算法），逐项相同
// ---------------------------------------------------------------------------

test('验收标准 2：与 bandwidth_allocation 同权重同池子逐项相同', () => {
    runGtest(
        findTestBinary(BINARY),
        'R5LadderSplit.IdenticalToTheExistingBandwidthRule'
    );
});

// ---------------------------------------------------------------------------
// 三、验收标准 3：target_share == 0 不参与分配，也不稀释别人
// ---------------------------------------------------------------------------

test('验收标准 3：零权重 encoding 份额为 0，其余份额不变', () => {
    runGtest(
        findTestBinary(BINARY),
        'R5LadderSplit.ZeroWeightTakesNothingAndDilutesNobody'
    );
});

// ---------------------------------------------------------------------------
// 四、验收标准 4：阶梯按高 → 低移动，带宽变紧时最高档先降
// ---------------------------------------------------------------------------

test('验收标准 4：带宽变紧时最高档先降，依次向下，最低档最后', () => {
    runGtest(
        findTestBinary(BINARY),
        'R5LadderSplit.TighteningBandwidthDropsTheHighestRungFirst'
    );
});

// ---------------------------------------------------------------------------
// 五、验收标准 5：分配塌陷时至少一个 encoding 在分辨率下限之上
// ---------------------------------------------------------------------------

test('验收标准 5：极端权重/极小估计下仍有 encoding 守住下限', () => {
    runGtest(
        findTestBinary(BINARY),
        'R5LadderSplit.CollapseKeepsOneEncodingAboveItsFloor'
    );
});

// ---------------------------------------------------------------------------
// 六、引擎接线：统计里能看出第二层拆分跑起来了（allocate_bps 之和 = 流份额）
// ---------------------------------------------------------------------------

test('引擎接线：stats 报出每档 allocated_bps/ladder_level，且和 = 流份额', () => {
    runGtest(
        findTestBinary(BINARY),
        'R5LadderSplitEngine.StatsReportTheSplitShares'
    );
});

// ---------------------------------------------------------------------------
// 七、公共表面全部 additive：配置键 + 统计字段落在已入 manifest 的头里
// ---------------------------------------------------------------------------

test('验收标准（§公共表面）：additive 配置键 + 统计字段', () => {
    const header = readText(ENGINE_HEADER);
    assert.match(
        header,
        /bool\s+encoding_split_enabled\s*=\s*false;/,
        'EngineConfig 必须新增 encoding_split_enabled（默认 false = 今天的行为）'
    );
    assert.match(
        header,
        /std::uint32_t\s+encoding_resolution_floor\s*=\s*0;/,
        'VideoEncodingConfig 必须新增 encoding_resolution_floor（默认 0 = 不设下限）'
    );
    assert.match(
        header,
        /std::uint32_t\s+allocated_bps\s*=\s*0;/,
        'VideoEncodingStats 必须新增 allocated_bps（分到的份额）'
    );
    assert.match(
        header,
        /std::uint32_t\s+ladder_level\s*=\s*0;/,
        'VideoEncodingStats 必须新增 ladder_level（阶梯档位）'
    );

    // 本片不新增公共头：manifest 仍列出 engine.hpp（新符号落在已有头）。
    const manifest = readText(MANIFEST);
    assert.match(
        manifest,
        /^src\/engine\/include\/nimrtc\/engine\/engine\.hpp$/m,
        'manifest 必须仍列出 engine.hpp（R5 公共表面的宿主头）'
    );

    // 私有头的份额字段：VideoEncoding 带着 resolution_floor / allocated_bps /
    // ladder_level 三件套（spec §范围 点名 video_stream_set.hpp）。
    const vss = readText(VIDEO_STREAM_SET);
    assert.match(
        vss,
        /std::uint32_t\s+resolution_floor\s*=\s*0;/,
        'VideoEncoding 必须新增 resolution_floor'
    );
    assert.match(
        vss,
        /std::uint32_t\s+allocated_bps\s*=\s*0;/,
        'VideoEncoding 必须新增 allocated_bps'
    );
    assert.match(
        vss,
        /std::uint32_t\s+ladder_level\s*=\s*0;/,
        'VideoEncoding 必须新增 ladder_level'
    );
});

// ---------------------------------------------------------------------------
// 八、一条规则不是两条：拆分直接喂 allocate_bandwidth（读既有规则，不新写算法）
// ---------------------------------------------------------------------------

test('一条规则：allocate_encoding_shares 只调 allocate_bandwidth，不自己写分配', () => {
    const state = readText(ENGINE_VIDEO_STATE);
    assert.match(
        state,
        /allocate_bandwidth\s*\(\s*stream_share_bps\s*,\s*demands\s*\)/,
        '第二层拆分必须调用既有的 allocate_bandwidth（同一条规则跑两遍）'
    );
    assert.match(
        state,
        /d\.weight\s*=\s*enc\.target_share;/,
        '弹性需求的 weight 必须是 target_share（0 = 不参与）'
    );
});

// ---------------------------------------------------------------------------
// 九、分层守则：引擎分层检查全过
// ---------------------------------------------------------------------------

test('分层：check_engine_layering.py 退出码 0', () => {
    const layering = run('python', [LAYER_TOOL]);
    assert.equal(
        layering.status,
        0,
        `check_engine_layering.py 必须退出码 0：\n${layering.stdout}${layering.stderr}`
    );
});

// ---------------------------------------------------------------------------
// 十、构建接线与产物在树上
// ---------------------------------------------------------------------------

test('构建接线：测试已注册，测试与私有头在树上，二进制构建出来', () => {
    const testsCmake = readText(TESTS_CMAKE);
    assert.match(
        testsCmake,
        /nimrtc_add_engine_test\(test_r5_ladder_split\s+test_r5_ladder_split\.cpp\)/,
        'tests/CMakeLists.txt 必须注册 test_r5_ladder_split'
    );
    assert.match(
        testsCmake,
        /target_include_directories\(test_r5_ladder_split PRIVATE[\s\S]*?src\/engine\/src/,
        'tests/CMakeLists.txt 必须给测试加 src/engine/src include 路径（私有头）'
    );

    for (const f of [TEST_SOURCE, VIDEO_STREAM_SET, ENGINE_VIDEO_STATE]) {
        assert.ok(exists(f), `切片文件必须存在：${f}`);
    }
    assert.ok(findTestBinary(BINARY), `${BINARY} 必须构建出来`);
});
