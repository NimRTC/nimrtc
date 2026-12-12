// 验收测试 — 切片 r4-simulcast-negotiation（v1.4 Track R wave 3）
//
// 门禁②要求：每一条验收标准对应一条「真正跑起来」的用例，不能是 todo/skip。
// 本文件把 specs/slices/r4-simulcast-negotiation.md §验收标准 的六条判据逐条
// 落成真实断言。验证手段有两族：
//
//   · 真跑新增的单元测试二进制 `test_r4_simulcast_negotiation`（offer/answer
//     的 RFC 8853 形状往返）与 `test_r4_layer_selection`（BWE + 迟滞带驱动
//     层切换、不重协商、不冻结、非选中层降码率、统计点名），按 gtest 用例名
//     逐条断言对应验收标准；
//   · 读源做静态断言（additive 公共表面、SDP 模块持有 `a=simulcast` /
//     `a=rid` 的字面量而引擎源码不出现）+ 真跑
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
// The simulcast configuration keys' **owner header** (v1.4x V5 moved them
// out of `engine.hpp`; the flat fields are unchanged, only the
// declaration's location moved — see
// `specs/slices/v1-4x-parallel-enablement.md`).  The criterion below is
// about the *values and the defaults*, so it is asserted where the
// declarations now live.
const SIMULCAST_HEADER = 'src/engine/include/nimrtc/engine/simulcast_config.hpp';
const SDP_HEADER = 'src/modules/sdp/include/nimrtc/sdp/session_description.hpp';
const MUNGER = 'src/modules/sdp/src/munger.cpp';
const TESTS_CMAKE = 'tests/CMakeLists.txt';
const MANIFEST = 'docs/api/public_headers.manifest';
const NEGOTIATION_HPP = 'src/engine/src/video_simulcast_negotiation.hpp';
const TEST_NEGOTIATION = 'tests/test_r4_simulcast_negotiation.cpp';
const TEST_SELECTION = 'tests/test_r4_layer_selection.cpp';
const LAYER_TOOL = 'tools/check_engine_layering.py';

const BINARY_NEGOTIATION = 'test_r4_simulcast_negotiation.exe';
const BINARY_SELECTION = 'test_r4_layer_selection.exe';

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

/**
 * Strip C/C++ comments from @p src, leaving string/char literals intact.
 *
 * The gate below is about **what the engine writes into SDP**, not about
 * what its prose says.  Engine files that explain simulcast quote
 * `a=rid` / `a=simulcast` in comments because that is the clearest way to
 * say it; a raw regex over the whole file cannot tell an explanation from
 * an emission and turns accurate comments into red slices — the gate
 * would then only be satisfiable by deleting the documentation.
 *
 * Comments are dropped, literals kept, newlines preserved (block comments
 * are replaced by the same number of newlines) so failures still point at
 * a line.
 *
 * @param {string} src
 * @returns {string} source with `//` and block comments blanked out
 */
function stripComments(src) {
    let out = '';
    let i = 0;
    const n = src.length;
    while (i < n) {
        const c = src[i];
        const d = i + 1 < n ? src[i + 1] : '';
        if (c === '/' && d === '/') {
            while (i < n && src[i] !== '\n') i++;
            continue;
        }
        if (c === '/' && d === '*') {
            i += 2;
            while (i < n && !(src[i] === '*' && i + 1 < n && src[i + 1] === '/')) {
                if (src[i] === '\n') out += '\n';
                i++;
            }
            i += 2;
            continue;
        }
        if (c === '"' || c === "'") {
            out += c;
            i++;
            while (i < n) {
                if (src[i] === '\\' && i + 1 < n) {
                    out += src[i] + src[i + 1];
                    i += 2;
                    continue;
                }
                out += src[i];
                if (src[i] === c) { i++; break; }
                i++;
            }
            continue;
        }
        out += c;
        i++;
    }
    return out;
}

// ---------------------------------------------------------------------------
// 一、验收标准 1：offer 与 answer 都能写出并解析回来 RFC 8853 形状
// ---------------------------------------------------------------------------

test('验收标准 1：offer/answer 的 a=simulcast / a=rid 形状可往返', () => {
    const bin = findTestBinary(BINARY_NEGOTIATION);
    assert.ok(bin, `找不到 ${BINARY_NEGOTIATION}（build/ 下必须存在，先前门禁失败于 build 缺失）`);

    // offer 侧：一个 rid:send 行 / encoding，simulcast:send 列表按优先级；
    // 写出后解析回来字段逐项相等。
    runGtest(bin, 'R4SimulcastNegotiation.OfferShapeFromTheNegotiationStateRoundTrips');
    // answer 侧：rid:<rid> recv + simulcast:recv <rid>，同样往返。
    runGtest(bin, 'R4SimulcastNegotiation.AnswerShapeFromTheRequestedRidRoundTrips');
});

// ---------------------------------------------------------------------------
// 二、验收标准 2：协商出三个 encoding；answer 含对端请求的 rid；出站有对应 SSRC
// ---------------------------------------------------------------------------

test('验收标准 2：三个 encoding 协商 + answer 点名请求的 rid + 出站三 SSRC', () => {
    // answer 里给出对端请求的 rid（且该 rid 属于被提供的层）。
    runGtest(
        findTestBinary(BINARY_NEGOTIATION),
        'R4SimulcastNegotiation.AnswerRidListIsTheRequestedRid'
    );

    // 引擎级：请求的层的 SSRC 出现在出站序列，且三个 encoding 的 SSRC
    // 都还在 wire 上（降码率而非停发）。
    runGtest(
        findTestBinary(BINARY_SELECTION),
        'R4LayerSelection.TheRequestedRidsSsrcIsOnTheWire'
    );
});

// ---------------------------------------------------------------------------
// 三、验收标准 3：BWE 变化驱动切层；不重协商（SDP 与 SSRC 集合不变）、不冻结
// ---------------------------------------------------------------------------

test('验收标准 3：BWE 切层一次一步，不重协商、不冻结', () => {
    const selection = findTestBinary(BINARY_SELECTION);
    assert.ok(selection, `找不到 ${BINARY_SELECTION}`);

    // 估计跌破下带 → 降一层；升过上带 → 升一层。
    runGtest(selection, 'R4LayerSelection.AChangingEstimateMovesTheSelectionOneStep');
    // 切换前后 SDP 协商内容不变（o= 会话 id 每次调用都新生成，不算协商
    // 内容）、SSRC 集合不变、切后媒体照常出包（不冻结）。
    runGtest(selection, 'R4LayerSelection.TheSwitchDoesNotRenegotiateAndDoesNotFreeze');
});

// ---------------------------------------------------------------------------
// 四、验收标准 4：迟滞带 —— 带内抖动不切换，越界才切
// ---------------------------------------------------------------------------

test('验收标准 4：估计值在带内抖动不切换；越界才切', () => {
    runGtest(
        findTestBinary(BINARY_SELECTION),
        'R4LayerSelection.InBandJitterDoesNotFlipTheSelection'
    );
});

// ---------------------------------------------------------------------------
// 五、验收标准 5：未请求的层不以满码率发送
// ---------------------------------------------------------------------------

test('验收标准 5：非选中层降码率（不送满帧率），不是停发', () => {
    runGtest(
        findTestBinary(BINARY_SELECTION),
        'R4LayerSelection.AnUnrequestedLayerIsNotSentAtFullRate'
    );
});

// ---------------------------------------------------------------------------
// 六、验收标准 6：被选中的层在统计里点名
// ---------------------------------------------------------------------------

test('验收标准 6：统计点名 active_rid / is_active / send_rate_percent', () => {
    // 统计里能看出当前选中哪个 encoding（active_rid 与 is_active 一致）。
    runGtest(
        findTestBinary(BINARY_SELECTION),
        'R4LayerSelection.TheSelectedLayerIsNamedInTheStats'
    );
});

// ---------------------------------------------------------------------------
// 七、公共表面全部 additive：新符号落在已入 manifest 的头里，计数不变
// ---------------------------------------------------------------------------

test('验收标准（§公共表面）：additive 配置键 + 统计字段 + SDP 模型字段', () => {
    // 三个新配置键（声明自 v1.4x V5 起住在归属头 `simulcast_config.hpp`
    // 里；`engine.hpp` 通过继承 + include 仍然可见同样的扁平字段，
    // 调用方写法逐字节不变）。
    const header = readText(SIMULCAST_HEADER);
    assert.match(
        header,
        /bool\s+simulcast_enabled\s*=\s*false;/,
        'EngineConfig 必须新增 simulcast_enabled（默认 false = 今天的行为）'
    );
    assert.match(
        header,
        /std::string\s+simulcast_max_layer;/,
        'EngineConfig 必须新增 simulcast_max_layer（空 = 最高层）'
    );
    assert.match(
        header,
        /std::uint32_t\s+simulcast_hysteresis_bps\s*=\s*0;/,
        'EngineConfig 必须新增 simulcast_hysteresis_bps（默认 0 = 不迟滞）'
    );
    // 公共表面仍然可见这些键：`EngineConfig` 继承归属头的 keys 结构。
    const engineHeader = readText(ENGINE_HEADER);
    assert.match(
        engineHeader,
        /public\s+SimulcastConfigKeys/,
        'EngineConfig 必须继承 SimulcastConfigKeys（配置键仍从 engine.hpp 可见）'
    );
    // VideoStreamStats 点名选中的层（Stats 留在 engine.hpp —— V5 不下沉统计字段）。
    assert.match(
        engineHeader,
        /std::string\s+active_rid;/,
        'VideoStreamStats 必须新增 active_rid（"" = 单编码路径）'
    );
    assert.match(
        engineHeader,
        /std::string\s+active_encoding_id;/,
        'VideoStreamStats 必须新增 active_encoding_id'
    );
    // VideoEncodingStats 点名每个 encoding 的状态。
    assert.match(
        engineHeader,
        /bool\s+is_active\s*=\s*false;/,
        'VideoEncodingStats 必须新增 is_active'
    );
    assert.match(
        engineHeader,
        /std::uint32_t\s+send_rate_percent\s*=\s*100;/,
        'VideoEncodingStats 必须新增 send_rate_percent（默认 100）'
    );

    // SDP 模型新增 rids（RtpRestriction）与 simulcast（Simulcast）。
    const sdp = readText(SDP_HEADER);
    assert.match(
        sdp,
        /struct\s+RtpRestriction\s*\{[\s\S]*?std::string\s+id;[\s\S]*?std::string\s+direction;[\s\S]*?\};/,
        'MediaDescription 必须新增 RtpRestriction 模型'
    );
    assert.match(
        sdp,
        /std::vector<RtpRestriction>\s+rids;/,
        'MediaDescription 必须新增 rids 列表'
    );
    assert.match(
        sdp,
        /struct\s+Simulcast\s*\{[\s\S]*?std::vector<std::string>\s+send_rids;[\s\S]*?std::vector<std::string>\s+recv_rids;[\s\S]*?\};/,
        'MediaDescription 必须新增 Simulcast 模型'
    );
    assert.match(
        sdp,
        /std::optional<Simulcast>\s+simulcast;/,
        'MediaDescription 必须新增 simulcast 字段'
    );

    // 本片不新增公共头：manifest 计数不变（203），session_description.hpp
    // 与 engine.hpp 都在清单里（新符号落在已有头）。
    const manifest = readText(MANIFEST);
    assert.match(
        manifest,
        /^src\/engine\/include\/nimrtc\/engine\/engine\.hpp$/m,
        'manifest 必须仍列出 engine.hpp'
    );
    assert.match(
        manifest,
        /^src\/modules\/sdp\/include\/nimrtc\/sdp\/session_description\.hpp$/m,
        'manifest 必须仍列出 session_description.hpp（R4 SDP 字段的宿主头）'
    );
});

// ---------------------------------------------------------------------------
// 八、分层守则：引擎源码不出现 a=simulcast / a=rid 字面量；分层检查全过
// ---------------------------------------------------------------------------

test('分层：引擎源码不写 a=simulcast / a=rid；check_engine_layering.py 退出码 0', () => {
    // 符号级门禁：R4 改了 engine_rtcp.cpp / engine_video_streams.cpp /
    // engine_transport.cpp / engine_video_state.hpp，不能带进分层回归。
    const layering = run('python', [LAYER_TOOL]);
    assert.equal(
        layering.status,
        0,
        `check_engine_layering.py 必须退出码 0：\n${layering.stdout}${layering.stderr}`
    );

    // R3 验收标准 5 的门禁在本片依然成立：`a=simulcast` / `a=rid` 的 SDP
    // 字面量由 SDP 模块（munger）持有，引擎**代码**不得出现 —— R4 的
    // 引擎侧只经协商状态字段与纯函数，不碰 SDP 字符串。注释不计入：
    // 引擎文件正是用这两个属性名解释 simulcast 语义，把注释判成违规
    // 等于要求删掉文档（R3 套件的同一处已按此口径修正）。
    const engineFiles = collectFiles('src/engine');
    assert.ok(engineFiles.length > 0, 'src/engine/ 必须存在且可扫描');
    const offenders = [];
    for (const f of engineFiles) {
        const src = stripComments(readText(f));
        if (/a=simulcast|a=rid/.test(src)) offenders.push(f);
    }
    assert.deepEqual(
        offenders,
        [],
        '引擎源码不得出现 a=simulcast / a=rid（SDP 写出由 munger 承担）'
    );

    // 字面量在 SDP 模块里：munger 写出这两组属性。
    const munger = readText(MUNGER);
    assert.match(munger, /a=simulcast/, 'munger 必须写出 a=simulcast');
    assert.match(munger, /a=rid/, 'munger 必须写出 a=rid');
});

// ---------------------------------------------------------------------------
// 九、构建接线与产物在树上
// ---------------------------------------------------------------------------

test('构建接线：两个测试已注册，测试与私有头在树上，二进制构建出来', () => {
    const testsCmake = readText(TESTS_CMAKE);
    assert.match(
        testsCmake,
        /nimrtc_add_engine_test\(test_r4_simulcast_negotiation\s+test_r4_simulcast_negotiation\.cpp\)/,
        'tests/CMakeLists.txt 必须注册 test_r4_simulcast_negotiation'
    );
    assert.match(
        testsCmake,
        /nimrtc_add_engine_test\(test_r4_layer_selection\s+test_r4_layer_selection\.cpp\)/,
        'tests/CMakeLists.txt 必须注册 test_r4_layer_selection'
    );

    for (const f of [TEST_NEGOTIATION, TEST_SELECTION]) {
        assert.ok(exists(f), `切片测试必须存在：${f}`);
    }
    // 协商状态在私有头（计划 §2 R4 点名；不属于公共面）。
    assert.ok(exists(NEGOTIATION_HPP), `私有协商状态头必须存在：${NEGOTIATION_HPP}`);
    assert.ok(findTestBinary(BINARY_NEGOTIATION), `${BINARY_NEGOTIATION} 必须构建出来`);
    assert.ok(findTestBinary(BINARY_SELECTION), `${BINARY_SELECTION} 必须构建出来`);
});
