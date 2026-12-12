// 验收测试 — 切片 r3-layering-model（v1.4 Track R wave 1）
//
// 门禁②要求：每一条验收标准对应一条「真正跑起来」的用例，不能是 todo/skip。
// 本文件把 specs/slices/r3-layering-model.md §验收标准 的五条判据逐条落成
// 真实断言。验证手段有两族：
//
//   · 真跑新增的单元测试二进制 `test_r3_layering_model`（三合成编码 → 三
//     SSRC、per-encoding 统计互不串味且总和等于流级）与
//     `test_r3_layering_identity`（单编码路径逐字节一致、默认流统计形状
//     不变、golden 冻结），按 gtest 用例名逐条断言对应验收标准；
//   · 读源做静态断言（additive 公共表面、引擎源码不写 `a=simulcast` /
//     `a=rid`）+ 真跑 `tools/check_engine_layering.py`（引擎分层不回归）。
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
const STREAM_SET_HPP = 'src/engine/src/video_stream_set.hpp';
const TESTS_CMAKE = 'tests/CMakeLists.txt';
const MANIFEST = 'docs/api/public_headers.manifest';
const TEST_MODEL = 'tests/test_r3_layering_model.cpp';
const TEST_IDENTITY = 'tests/test_r3_layering_identity.cpp';
const LAYER_TOOL = 'tools/check_engine_layering.py';

const BINARY_MODEL = 'test_r3_layering_model.exe';
const BINARY_IDENTITY = 'test_r3_layering_identity.exe';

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
 * what its prose says.  Every engine file that explains simulcast quotes
 * `a=rid` / `a=simulcast` in a comment ("the layers named in `a=rid`…"),
 * because that is the clearest way to say it.  A raw regex over the file
 * cannot tell an explanation from an emission and turns accurate comments
 * into red slices — the gate would then be satisfied only by deleting the
 * documentation, which is the opposite of what it is for.
 *
 * So: scan code, not prose.  Comments are dropped, literals are kept, and
 * line numbers are preserved (block comments are replaced by the same
 * number of newlines) so a future failure can still point at a line.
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
            // Line comment: consume to end of line, keep the newline.
            while (i < n && src[i] !== '\n') i++;
            continue;
        }
        if (c === '/' && d === '*') {
            // Block comment: keep every newline so line numbers stay valid.
            i += 2;
            while (i < n && !(src[i] === '*' && i + 1 < n && src[i + 1] === '/')) {
                if (src[i] === '\n') out += '\n';
                i++;
            }
            i += 2;
            continue;
        }
        if (c === '"' || c === "'") {
            // String / char literal: copy verbatim, honouring escapes.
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
// 一、验收标准 1：三个合成 encoding → 三个不同 SSRC，且都出现在出站序列
// ---------------------------------------------------------------------------

test('验收标准 1：一个流三个合成 encoding 产生三个不同 SSRC，且都在出站包序列里', () => {
    const bin = findTestBinary(BINARY_MODEL);
    assert.ok(bin, `找不到 ${BINARY_MODEL}（build/ 下必须存在，先前门禁失败于 build 缺失）`);

    // 用例对 config 加两个额外 encoding（low/high），经
    // send_video_encoding("cam", "high" / "default" / "low") 各推一帧，
    // 断言三个 encoding 的统计 SSRC 互不相同、且出站包序列里能观测到
    // 这三个 SSRC（三个包）。
    runGtest(bin, 'R3LayeringModel.ThreeEncodingsProduceThreeDistinctSsrcs');
    // 用例专门断言「wire 上的 SSRC == 统计上报的 encoding SSRC 集合」。
    runGtest(bin, 'R3LayeringModel.TheWireSsrcsMatchTheReportedEncodingSsrcs');
});

// ---------------------------------------------------------------------------
// 二、验收标准 2：单编码路径与今天逐字节一致
// ---------------------------------------------------------------------------

test('验收标准 2：单编码路径逐字节一致（默认流、主 encoding、golden）', () => {
    const bin = findTestBinary(BINARY_IDENTITY);
    assert.ok(bin, `找不到 ${BINARY_IDENTITY}`);

    // 默认流：send_video(frame) 与 send_video("default", frame) 字节一致。
    runGtest(
        bin,
        'R3LayeringIdentity.TheStreamIdDefaultOverloadIsTheLegacySend'
    );
    // 主 encoding 就是单编码路径：send_video("cam", frame) 与
    // send_video_encoding("cam", "default", frame) 字节一致。
    runGtest(
        bin,
        'R3LayeringIdentity.ThePrimaryEncodingIsTheSingleEncodingPath'
    );
    // golden 冻结 R3 拥有的出站路径（额外流单编码），任何缓冲 / 打包 /
    // 头字段漂移都会打破它。
    runGtest(
        bin,
        'R3LayeringIdentity.TheSingleEncodingPathMatchesTheGoldenSequence'
    );
});

// ---------------------------------------------------------------------------
// 三、验收标准 3：per-encoding 统计互不串味，总和等于流级
// ---------------------------------------------------------------------------

test('验收标准 3：per-encoding 统计互不串味，且总和等于流级计数', () => {
    const bin = findTestBinary(BINARY_MODEL);
    assert.ok(bin, `找不到 ${BINARY_MODEL}`);

    // 用例推 6 帧 default + 3 帧 high + 3 帧 low，断言每个 encoding 的
    // frames/packets/bytes/keyframes 是自己的值（互不串味），且
    // frames_sent 3/6/3、流级计数 == 各 encoding 之和。
    runGtest(
        bin,
        'R3LayeringModel.PerEncodingStatsDoNotMixAndSumToTheStreamLevel'
    );
});

// ---------------------------------------------------------------------------
// 四、验收标准 4：公共表面全部 additive，旧的调用点与旧字段语义不变
// ---------------------------------------------------------------------------

test('验收标准 4：additive 公共表面 + 旧字段语义不变（统计形状无 encoding 列表）', () => {
    const identity = findTestBinary(BINARY_IDENTITY);
    assert.ok(identity, `找不到 ${BINARY_IDENTITY}`);

    // 默认流统计不带 encoding 列表（空 = 今天的行为）……
    runGtest(
        identity,
        'R3LayeringIdentity.TheDefaultStreamStatsCarryNoEncodingList'
    );
    // ……额外单编码流也一样，且上报的 SSRC 与 wire 一致。
    runGtest(
        identity,
        'R3LayeringIdentity.AnExtraSingleEncodingStreamKeepsTheTodayShape'
    );

    // 静态断言：四个新增符号都在 engine.hpp（本片不新增公共头，manifest
    // 与分类基线无变化）。
    const header = readText(ENGINE_HEADER);
    assert.match(
        header,
        /struct\s+NIMRTC_API_STABLE\s+VideoEncodingConfig\s*\{[\s\S]*?std::string\s+stream_id;[\s\S]*?std::string\s+encoding_id;[\s\S]*?std::string\s+rid;[\s\S]*?std::uint32_t\s+width\s*=\s*0;[\s\S]*?std::uint32_t\s+height\s*=\s*0;[\s\S]*?std::uint32_t\s+target_share\s*=\s*0;[\s\S]*?\}/,
        'VideoEncodingConfig 必须含 stream_id / encoding_id / rid / 分辨率 / target_share'
    );
    assert.match(
        header,
        /std::vector<VideoEncodingConfig>\s+video_encodings;/,
        'EngineConfig 必须新增 video_encodings 键（默认空）'
    );
    assert.match(
        header,
        /struct\s+NIMRTC_API_STABLE\s+VideoEncodingStats\s*\{/,
        '必须新增公共结构 VideoEncodingStats'
    );
    assert.match(
        header,
        /std::vector<VideoEncodingStats>\s+encodings;/,
        'VideoStreamStats 必须新增 encodings 列表（空 = 今天的行为）'
    );
    assert.match(
        header,
        /plugins::Status\s+send_video_encoding\(/,
        '必须新增公开入口 send_video_encoding(stream_id, encoding_id, frame)'
    );

    // 本片不新增公共头：manifest 的 engine.hpp 行保持原样（新符号都落在
    // 这个已有头里），不需要为新头补条目。
    assert.match(
        readText(MANIFEST),
        /^src\/engine\/include\/nimrtc\/engine\/engine\.hpp$/m,
        'manifest 必须仍列出 engine.hpp（新符号的宿主头）'
    );
});

// ---------------------------------------------------------------------------
// 五、验收标准 5：引擎源码不出现 a=simulcast / a=rid 的 SDP 写出（R4 的事）
// ---------------------------------------------------------------------------

test('验收标准 5：引擎源码不写 a=simulcast / a=rid（只存 rid 模型字段）', () => {
    // 符号级门禁：引擎分层检查必须全过（R3 改了 engine_video_streams.cpp
    // 与 video_stream_set.hpp，不能带进分层回归）。
    const layering = run('python', [LAYER_TOOL]);
    assert.equal(
        layering.status,
        0,
        `check_engine_layering.py 必须退出码 0：\n${layering.stdout}${layering.stderr}`
    );

    // 只读引用检查：`src/engine/**` 的**代码**里不得出现 `a=simulcast` /
    // `a=rid` 的字面量（SDP 写出是 R4；本片只在模型里存 rid 字段）。
    // 注释不计入：这些文件正是用这两个属性名来解释 simulcast 语义的，
    // 拿裸正则扫全文会把**正确的注释**判成违规，等于要求删掉文档。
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
        '引擎源码不得出现 a=simulcast / a=rid（SDP 写出是 R4）'
    );

    // 模型里存 rid：VideoEncoding 有 rid 字段，但只在私有模型头里。
    const streamSet = readText(STREAM_SET_HPP);
    assert.match(
        streamSet,
        /struct\s+VideoEncoding\s*\{[\s\S]*?std::string\s+rid;/,
        'VideoEncoding 模型必须存 rid 字段'
    );
});

// ---------------------------------------------------------------------------
// 六、构建接线与产物在树上
// ---------------------------------------------------------------------------

test('构建接线：两个测试已注册，模型与测试文件在树上', () => {
    const testsCmake = readText(TESTS_CMAKE);
    assert.match(
        testsCmake,
        /nimrtc_add_engine_test\(test_r3_layering_model\s+test_r3_layering_model\.cpp\)/,
        'tests/CMakeLists.txt 必须注册 test_r3_layering_model'
    );
    assert.match(
        testsCmake,
        /nimrtc_add_engine_test\(test_r3_layering_identity\s+test_r3_layering_identity\.cpp\)/,
        'tests/CMakeLists.txt 必须注册 test_r3_layering_identity'
    );

    for (const f of [TEST_MODEL, TEST_IDENTITY]) {
        assert.ok(exists(f), `切片测试必须存在：${f}`);
    }
    // 模型在私有头（L4：引擎内部实现文件专用，不属于公共面）。
    assert.ok(exists(STREAM_SET_HPP), `私有模型头必须存在：${STREAM_SET_HPP}`);
    assert.ok(findTestBinary(BINARY_MODEL), `${BINARY_MODEL} 必须构建出来`);
    assert.ok(findTestBinary(BINARY_IDENTITY), `${BINARY_IDENTITY} 必须构建出来`);
});
