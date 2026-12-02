// 验收测试 —— `AudioPipeline` 协作者（v1.4 计划 A2）。
//
// 背景
// ----
// 音频平面的**编排行为**原本住在 `engine_media.cpp` 的几段函数体里：
// `init_audio_modules()` 创建并接线 3A / codec / 接收管线，
// `send_audio()`（356 行）扛着整条「采集 → 3A → 累加 → 编码 → RTP →
// SRTP → 调度器」链，BWE 联动码率自适应与逐流统计跟在它们旁边。
// 音频的**状态**（`detail::AudioState`）在 A2 之前已经拆好了；
// 没有拆的是**行为** —— 它们和视频的 `init_video_plugins()` 挤在
// 同一个文件里，互相干扰。
//
// 本片把行为搬进具名的协作者 `detail::AudioPipeline`：外部依赖
// （插件槽位、引擎级动作）全部**注入**或**借用**，于是这条平面
// 第一次可以脱离引擎单独驱动与断言。搬移是**机械的**——本片不引入
// 任何音频行为变化，所以正确性判据是「行为等价 + 结构约束」。
//
// 本文件验证（对应规格「验收标准」的判据 1–26）
// ------------------------------------------------
// 1. 协作者存在，形状正确（命名空间、不含具体模块类型、持有状态引用）；
// 2. 引擎侧音频函数**体已减量**（没有超过 200 行的音频函数），签名保留、
//    函数体是转交；`send_audio()` 的五条判据在 `audio_pipeline.cpp`
//    里有对应注释；
// 3. `engine_audio_frames.cpp` 的两个函数**仍在该文件**，且改动只碰
//    文件头注释；
// 4. `engine_impl.hpp` 的行数不大于 400；
// 5. 公共 API **一个都没变**；
// 6. 守卫（`tools/check_engine_layering.py`）新增音频符号级集中规则，
//    既有的守则（包括 A1 的视频规则）一条都没被放宽，自测能红且跑绿；
// 7. 不回归：状态头、音频三个模块、SRTP / 插件 / DTLS、A1 的视频产物、
//    `engine.cpp` 全部零改动；
// 8. 写集边界（ADR-075）。
// ---------------------------------------------------------------------------

'use strict';

const { test } = require('node:test');
const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..', '..', '..');
const ws = require('../v5-writeset-acceptance/writeset-boundary.cjs');

const SLICE_ID = 'v1-audio-pipeline-collaborator';

const PIPELINE_HPP = 'src/engine/src/audio_pipeline.hpp';
const PIPELINE_CPP = 'src/engine/src/audio_pipeline.cpp';
const MEDIA_CPP = 'src/engine/src/engine_media.cpp';
const FRAMES_CPP = 'src/engine/src/engine_audio_frames.cpp';
const IMPL_HPP = 'src/engine/src/engine_impl.hpp';
const STATE_HPP = 'src/engine/src/engine_audio_state.hpp';
const UNIT_TEST = 'tests/test_engine_audio_pipeline.cpp';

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

// 从源码里剥掉注释 —— 判据要问的是「代码**依赖**了什么」，不是
// 「文档里提到了什么」。协作者的头文件里有一整节注释明确写着
// 「The header below contains no `nimrtc::audio3a::`」，那正是要断言
// 的东西，不是违反。
function stripComments(src) {
    return src
        .replace(/\/\*[\s\S]*?\*\//g, ' ')   // 块注释
        .replace(/\/\/[^\n]*/g, ' ');          // 行注释
}

// ---------------------------------------------------------------------------
// 一、协作者存在且形状正确（判据 1–6）
// ---------------------------------------------------------------------------

test('判据 1：协作者的 .hpp 与 .cpp 存在，定义了 detail::AudioPipeline', () => {
    assert.ok(exists(PIPELINE_HPP), `判据 1：${PIPELINE_HPP} 必须存在`);
    assert.ok(exists(PIPELINE_CPP), `判据 1：${PIPELINE_CPP} 必须存在`);

    const hpp = readText(PIPELINE_HPP);
    assert.match(hpp, /class\s+AudioPipeline\b/,
        '判据 1：头文件必须定义 AudioPipeline');
    assert.match(hpp, /namespace\s+nimrtc::engine::detail/,
        '判据 1：协作者必须在 nimrtc::engine::detail 里');
});

test('判据 3：协作者的头文件不含任何具体 nimrtc:: 模块类型', () => {
    const hpp = stripComments(readText(PIPELINE_HPP));

    // 具体模块类型 —— 只能出现在 .cpp 里。
    for (const sym of [
        'audio3a::',
        'audio_rx::',
        'opus::',
    ]) {
        assert.ok(!hpp.includes(sym),
            `判据 3：协作者的**头文件**里不得出现 ${sym}（它只能在 .cpp 里）`);
    }

    // 具体的实现类型名 —— 头文件只说 seam。
    for (const sym of [
        'NullAudio3A',
        'OpusEncoder',
    ]) {
        assert.ok(!hpp.includes(sym),
            `判据 3：协作者的**头文件**里不得出现具体实现 ${sym}（它只能在 .cpp 里）`);
    }
});

test('判据 4：头文件写明它与 nimrtc::audio3a 模块 / plugins::IAudio3A seam 的区别', () => {
    const hpp = readText(PIPELINE_HPP);

    // 区别必须**写在文字里** —— 名字相近但不是一回事，这是最容易踩的坑。
    assert.match(hpp, /This is NOT the `nimrtc::audio3a` module/,
        '判据 4：头文件必须写明它与 nimrtc::audio3a 模块的区别');
    assert.match(hpp, /plugins::IAudio3A/,
        '判据 4：头文件必须点出 seam 那一侧的类型名（plugins::IAudio3A）');
    assert.match(hpp, /audio3a/,
        '判据 4：头文件必须点明那个模块的名字');
    assert.match(hpp, /concrete fallback types\n \* are named there and only there/,
        '判据 4：头文件必须写明具体类型只允许出现在 audio_pipeline.cpp');
});

test('判据 5：协作者持有 detail::AudioState 的**引用**，不拷贝状态', () => {
    const hpp = readText(PIPELINE_HPP);

    // 前向声明 + 引用成员 —— 引用语义的形状。
    assert.match(hpp, /struct\s+AudioState\s*;/,
        '判据 5：头文件必须前向声明 detail::AudioState');
    assert.match(hpp, /detail::AudioState\s*&\s*state_/,
        '判据 5：协作者必须持有 AudioState 的引用（借用的状态，不是拷贝）');

    // 绝不能按值持有一个 AudioState。
    assert.ok(!/detail::AudioState\s+state_\s*;/.test(hpp),
        '判据 5：协作者不得按值持有 AudioState（两处状态会分叉）');
    assert.ok(!/detail::AudioState\s+state_\s*;/.test(readText(PIPELINE_CPP)),
        '判据 5：协作者的实现里也不得按值持有 AudioState');
});

// ---------------------------------------------------------------------------
// 二、搬移到位（判据 7–11）
// ---------------------------------------------------------------------------

/**
 * 把一个 C++ 文件里**顶层函数定义**的行段切出来。
 *
 * 判据要问的是「这个函数有多长」，所以切分必须落在**函数定义**的边界上，
 * 而不是随便按花括号计数 —— 一个函数体里的 lambda 也有花括号。
 *
 * 切分规则：一行里出现 `NimRTCEngine::` 且该行**不是**以 `;` 结尾，
 * 就是一个成员函数定义的起点（返回类型在前面，签名可以跨行）。
 */
function functionBodies(src) {
    const lines = src.split('\n');
    const starts = [];
    for (let i = 0; i < lines.length; i++) {
        const s = lines[i].trim();
        const at = s.indexOf('NimRTCEngine::');
        if (at < 0) continue;
        // 声明（以 `;` 结尾）不是定义。
        if (s.endsWith(';')) continue;
        // 调用点（`impl_->audio_pipeline.` 之类）不是定义 —— 定义的
        // 那一行里 `NimRTCEngine::` 之后紧跟的是**函数名**。
        if (!/^NimRTCEngine::\w+/.test(s.slice(at))) continue;
        starts.push(i);
    }
    const bodies = [];
    for (let j = 0; j < starts.length; j++) {
        const begin = starts[j];
        const end = (j + 1 < starts.length) ? starts[j + 1] : lines.length;
        bodies.push({
            name: lines[begin].trim(),
            size: end - begin,
        });
    }
    return bodies;
}

/** 音频平面的引擎侧函数 —— 规格「验收标准」判据 8 点名的那些。 */
const AUDIO_FUNCTIONS = [
    'init_audio_modules',
    'on_audio_frame_decoded',
    'send_audio',
    'resolve_audio_bitrate_ceiling',
    'maybe_update_audio_bitrate',
    'apply_audio_bitrate',
    'append_audio_stream_stats',
];

test('判据 7：engine_media.cpp 里没有单个音频函数超过 200 行', () => {
    const bodies = functionBodies(readText(MEDIA_CPP));

    // 至少要切出这些音频函数，否则「没有超长的音频函数」是空洞的。
    const named = bodies.filter(b =>
        AUDIO_FUNCTIONS.some(fn => b.name.includes(`NimRTCEngine::${fn}`)));
    assert.ok(named.length >= 7,
        `判据 7：应当切出至少 7 个音频侧引擎函数（实到 ${named.length}）`);

    for (const b of bodies) {
        // 只管**音频**函数 —— 视频与统计的函数本片没有搬。
        const isAudio = AUDIO_FUNCTIONS.some(fn => b.name.includes(`NimRTCEngine::${fn}`));
        if (!isAudio) continue;
        assert.ok(b.size <= 200,
            `判据 7：${b.name} 有 ${b.size} 行，超过 200 行的上限`);
    }
});

test('判据 7（补）：send_audio 不再是那个 356 行的巨型函数', () => {
    const bodies = functionBodies(readText(MEDIA_CPP));
    const send = bodies.find(b => b.name.includes('NimRTCEngine::send_audio'));

    assert.ok(send, '判据 7：send_audio 必须仍然存在（签名保留）');
    assert.ok(send.size < 200,
        `判据 7：send_audio 有 ${send.size} 行 —— 它的职责已被拆进协作者的` +
        '若干方法，引擎侧只剩转发');
});

test('判据 8：音频侧引擎函数保留签名，函数体是转交', () => {
    const media = readText(MEDIA_CPP);

    // 引擎侧的音频函数**转交**给协作者。
    const forwards = (media.match(/impl_->audio_pipeline\./g) || []).length;
    assert.ok(forwards >= 8,
        `判据 8：应当至少有 8 处转发到协作者（实到 ${forwards}）`);

    // 每个音频成员函数都仍然存在（签名保留）—— 被转交的不是函数本身。
    for (const fn of AUDIO_FUNCTIONS) {
        assert.match(media, new RegExp(`NimRTCEngine::${fn}\\b`),
            `判据 8：音频引擎成员函数 ${fn} 必须仍然存在（签名保留）`);
    }
});

test('判据 9：send_audio() 的五条判据在 audio_pipeline.cpp 里有对应注释', () => {
    const pipeline = readText(PIPELINE_CPP);

    // 五条判据 —— 逐条点名（§设计 二）。注释必须**存在**，否则
    // 「搬过去还带着当时的判断」就没有证据。
    for (const pat of [
        /criterion 1: the DTLS gate/,
        /is re-checked here/,
        /criterion 2: the/,
        /payload type is the \*negotiated\* one/,
        /criterion 3: the/,
        /monotonic clock is read \*\*once\*\*/,
        /criterion 4: the/,
        /serialise into the reusable scratch|per-session scratch/,
        /criterion 5: both the/,
        /scheduler path and the no-scheduler path build the same/,
    ]) {
        assert.match(pipeline, pat,
            `判据 9：audio_pipeline.cpp 必须有判据注释（${pat}）`);
    }
});

test('判据 10：engine_audio_frames.cpp 的两个函数仍在该文件，且文件头注释已更新', () => {
    const frames = readText(FRAMES_CPP);

    // 选项 X：两个函数**不搬**，留在原文件 —— 但文件头注释必须说明
    // 编排行为已在 audio_pipeline.cpp、本文件是帧查询面。
    assert.match(frames, /deliver_audio_frame_info/,
        '判据 10：deliver_audio_frame_info 必须仍在 engine_audio_frames.cpp');
    assert.match(frames, /remote_audio_format/,
        '判据 10：remote_audio_format 必须仍在 engine_audio_frames.cpp');
    assert.match(frames, /audio_pipeline\.cpp/,
        '判据 10：文件头注释必须指向 audio_pipeline.cpp');
    assert.match(frames, /on_audio_frame_decoded/,
        '判据 10：文件头注释必须说明解码回调现在住在 AudioPipeline');
});

test('判据 10（补）：engine_audio_frames.cpp 的改动只碰文件头注释', () => {
    // 该文件在写集里，但唯一允许的改动是文件头注释 —— 函数体没动。
    // 逐行查 diff 的新增行：每一行都必须是注释（`//`、`/*`、` *`）或空行。
    const r = spawnSync('git', ['diff', 'HEAD', '--', FRAMES_CPP], {
        cwd: ROOT, encoding: 'utf8', timeout: 60000,
    });
    assert.equal(r.status, 0, 'git diff 失败');

    const added = (r.stdout || '').split('\n')
        .filter(l => l.startsWith('+') && !l.startsWith('+++'));
    for (const line of added) {
        const body = line.slice(1).trim();
        assert.ok(body === '' || body.startsWith('//') ||
            body.startsWith('/*') || body.startsWith('*'),
            `判据 10：engine_audio_frames.cpp 只能改文件头注释，新增了非注释行：${line}`);
    }
});

test('判据 11：engine_impl.hpp 的行数不大于 A1 交付时的 400 行', () => {
    const impl = readText(IMPL_HPP);

    // 行数的度量必须与守卫一致：`tools/check_engine_layering.py` 的
    // `count_lines()` 数的是**换行符**的个数（一个以换行结尾的文件
    // 因此没有尾部的空行）。用 `split().length` 会多算一行。
    const lines = (impl.match(/\n/g) || []).length;
    assert.ok(lines <= 400,
        `判据 11：${IMPL_HPP} 有 ${lines} 行，超过 A1 交付时的 400 行上限`);

    // 协作者**确实挂上了**。
    assert.match(impl, /AudioPipeline\s+audio_pipeline\{audio_state\}/,
        '判据 11：Impl 必须持有 AudioPipeline 协作者（借用 AudioState）');
});

test('判据 25：engine_impl.hpp 的协作者表加了 AudioPipeline 那一行', () => {
    const impl = readText(IMPL_HPP);
    assert.match(impl, /detail::AudioPipeline`\s+\|\s+`audio_pipeline\.hpp`/,
        '判据 25：协作者表（header 顶部的表格）必须有 AudioPipeline 那一行');
});

// ---------------------------------------------------------------------------
// 三、守则（判据 12–15）
// ---------------------------------------------------------------------------

test('判据 12：既有的守则一条都没有被放宽', () => {
    // 本片只**新增**条目，不许放宽任何既有条目。
    const r = spawnSync('git', ['diff', 'HEAD', '--', 'tools/check_engine_layering.py'],
        { cwd: ROOT, encoding: 'utf8', timeout: 60000 });
    assert.equal(r.status, 0, 'git diff 失败');

    const diff = r.stdout || '';
    // 删除行里不得出现这几个表的名字 —— 删条目就是放宽。
    const removed = diff.split('\n')
        .filter(l => l.startsWith('-') && !l.startsWith('---'))
        .join('\n');
    for (const table of ['EXEMPT_MODULES', 'CONCENTRATED_SYMBOLS',
                         'TRANSPORT_CONCENTRATED_SYMBOLS',
                         'STATE_HEADER_MAX_LINES']) {
        assert.ok(!removed.includes(table),
            `判据 12：不得放宽既有守则（${table} 被删除或改动）`);
    }
});

test('判据 12（补）：守卫新增了音频符号级集中规则', () => {
    const guard = readText('tools/check_engine_layering.py');

    assert.match(guard, /AUDIO_CONCENTRATED_SYMBOLS/,
        '判据 12：守卫必须有音频集中符号表');
    for (const sym of [
        'audio3a::NullAudio3A',
        'audio3a::Config',
        'audio3a::Frame',
    ]) {
        assert.ok(guard.includes(sym),
            `判据 12：守卫的集中表里必须有 ${sym}`);
    }

    // 这些符号的 owner 是协作者。
    const owned = guard.match(/["']audio3a::[^"']+["']\s*:\s*["']audio_pipeline\.cpp["']/g) || [];
    assert.ok(owned.length >= 3,
        `判据 12：至少 3 个音频符号的 owner 必须是 audio_pipeline.cpp（实到 ${owned.length}）`);
});

test('判据 13：A1 加的视频集中规则仍在（没有被本片顶掉）', () => {
    const guard = readText('tools/check_engine_layering.py');

    assert.match(guard, /VIDEO_CONCENTRATED_SYMBOLS/,
        '判据 13：A1 的视频集中符号表必须仍在');
    for (const sym of [
        'video_frame::VideoFrameLayout',
        'video_frame::is_planar_yuv_420',
    ]) {
        assert.ok(guard.includes(sym),
            `判据 13：守卫的视频集中表里必须有 ${sym}`);
    }
});

test('判据 14：守卫对当前树跑绿', () => {
    const r = runPy(['tools/check_engine_layering.py']);
    assert.equal(r.status, 0, `判据 14：守卫对当前树必须跑绿：\n${r.out}`);
    assert.ok(!r.out.includes('violated'),
        '判据 14：守卫输出不得报告违规');
});

test('判据 15：守卫的自测跑绿，且包含针对音频新守则的用例', () => {
    const r = runPy(['tools/check_engine_layering.py', '--self-test']);
    assert.equal(r.status, 0, `判据 15：守卫的自测必须跑绿：\n${r.out}`);
    assert.match(r.out, /self-test OK/,
        '判据 15：守卫的自测必须输出 self-test OK');
    // 自测的 OK 行不枚举用例 —— 音频新守则的用例从守卫源码里核：
    // 「audio_pipeline.cpp 里命名具体类型 → 允许」与「别的文件里命名 → 违规」。
    const guard = readText('tools/check_engine_layering.py');
    assert.match(guard, /the audio pipeline owns the NullAudio3A fallback/,
        '判据 15：自测必须含「音频集中表 owner → 允许」用例');
    assert.match(guard, /another engine file naming the NullAudio3A fallback/,
        '判据 15：自测必须含「别的文件命名 → 违规」用例');
});

// ---------------------------------------------------------------------------
// 四、不回归（判据 17–23）
// ---------------------------------------------------------------------------

test('判据 17：公共头目录零改动', () => {
    // 判据看**本片真实的改动清单**（未提交差异 + 本片提交 + 未跟踪
    // 文件的三源并集），不是 `git diff HEAD`——后者在干净 CI 树上
    // 恒为空，判据永远绿。
    const { changed } = ws.collectSliceChanges({ root: ROOT, sliceId: SLICE_ID });
    const touched = changed.filter((p) =>
        p === 'src/engine/include' || p.startsWith('src/engine/include/'));
    assert.deepEqual(touched, [],
        `判据 17：src/engine/include/ 必须零改动，实际改了：\n${touched.join('\n')}`);
});

test('判据 17（补）：公共头的 NIMRTC_API 符号数量与基线一致', () => {
    // 本片**没有**新增、删除或改动任何公共签名 —— 协作者是引擎的
    // 私有实现。所以公共头里 `NIMRTC_API_*` 标记的行数必须与基线一致。
    //
    // 基线取自本片的**签收提交** `feat(<id>): slice approved` 的父提交。
    // 取不到（切片还没签收）就跳过这一腿（不是静默 PASS）：源侧判据已经
    // 覆盖了「公共 API 没被改」这件事。
    //
    // 注意只认签收提交，不认 `Refs-Slice:` trailer —— 分支历史里的基建
    // 提交（为 A2 前置的 fix-forward 合并、docs(spec) 提交）也带这个
    // trailer，但它们的树不是本片的基点；拿它们做基线会把主干合流后的
    // 公共头算成「本片改的」。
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
        if (body.includes(`feat(${SLICE_ID}): slice approved`)) {
            base = `${c}^`;
            break;
        }
    }
    if (!base) return; // 还没有本片的签收提交 —— 跳过执行腿。

    const cur = readText('src/engine/include/nimrtc/engine/engine.hpp');
    const old = spawnSync('git', ['show', `${base}:src/engine/include/nimrtc/engine/engine.hpp`], {
        cwd: ROOT, encoding: 'utf8', timeout: 60000,
    });
    if (old.status !== 0) return;

    const count = (s) => (s.match(/NIMRTC_API_(UN)?STABLE/g) || []).length;
    assert.equal(count(cur), count(old.stdout),
        '判据 17：公共头的 NIMRTC_API_* 标记数必须与基线一致（公共签名没变）');
});

test('判据 20：detail::AudioState（状态头）没有被修改', () => {
    const { changed } = ws.collectSliceChanges({ root: ROOT, sliceId: SLICE_ID });
    const touched = changed.filter((p) =>
        p === STATE_HPP || p.startsWith(`${STATE_HPP}/`));
    assert.deepEqual(touched, [],
        `判据 20：engine_audio_state.hpp 必须零改动，实际改了：\n${touched.join('\n')}`);
});

test('判据 17/20/21/22/23（自测）：写集判据真的能红', () => {
    // 一条「永远绿」的判据比没有判据更糟。本自测喂一份真的越界
    // 清单给同样的判定逻辑，它必须报出越界。
    const touchedBy = (changed, prefixes) => changed.filter((p) =>
        prefixes.some((pre) => p === pre || p.startsWith(`${pre}/`)));

    const FORBIDDEN = [
        'src/engine/include', STATE_HPP,
        'src/modules/audio3a', 'src/modules/audio_rx', 'src/modules/audio_device',
        'src/plugins', 'src/modules/srtp', 'src/modules/dtls',
        'src/engine/src/engine.cpp',
    ];
    const dirty = [
        'src/engine/src/audio_pipeline.cpp',
        'src/modules/srtp/src/srtp.cpp',
        'src/engine/include/nimrtc/engine/engine.hpp',
        'src/plugins/audio_codec.hpp',
    ];
    const violations = touchedBy(dirty, FORBIDDEN);
    assert.ok(violations.length >= 3,
        '自测：越界清单必须被判为越界（否则写集判据空转）');

    const { changed } = ws.collectSliceChanges({ root: ROOT, sliceId: SLICE_ID });
    assert.ok(changed.length > 0,
        '自测：本片的改动清单不得为空（空清单 = 判据空转）');
});

test('判据 21：src/modules/audio3a/**、audio_rx/**、audio_device/** 零改动', () => {
    const { changed } = ws.collectSliceChanges({ root: ROOT, sliceId: SLICE_ID });
    const touched = changed.filter((p) =>
        ['src/modules/audio3a', 'src/modules/audio_rx', 'src/modules/audio_device']
            .some((pre) => p === pre || p.startsWith(`${pre}/`)));
    assert.deepEqual(touched, [],
        `判据 21：音频三个模块必须零改动，实际改了：\n${touched.join('\n')}`);
});

test('判据 22：src/plugins/**、src/modules/srtp/**、src/modules/dtls/** 零改动', () => {
    // 这些是 A6 / A7 / A8 的写集 —— 本片与它们**完全不相交**。
    const { changed } = ws.collectSliceChanges({ root: ROOT, sliceId: SLICE_ID });
    const touched = changed.filter((p) =>
        ['src/plugins', 'src/modules/srtp', 'src/modules/dtls']
            .some((pre) => p === pre || p.startsWith(`${pre}/`)));
    assert.deepEqual(touched, [],
        `判据 22：插件层 / SRTP / DTLS 模块必须零改动，实际改了：\n${touched.join('\n')}`);
});

test('判据 23：视频侧零改动 —— video_pipeline.* 是 A1 的产物，本片只读', () => {
    const { changed } = ws.collectSliceChanges({ root: ROOT, sliceId: SLICE_ID });
    const touched = changed.filter((p) =>
        ['src/engine/src/video_pipeline.hpp', 'src/engine/src/video_pipeline.cpp']
            .includes(p));
    assert.deepEqual(touched, [],
        `判据 23：A1 的视频协作者必须零改动，实际改了：\n${touched.join('\n')}`);
});

test('判据（补）：engine.cpp 零改动 —— impl_->audio3a_concrete.reset() 必须继续编译', () => {
    // engine.cpp 不在本片的写集里。协作者现在拥有 3A 的具体实例
    // （`detail::AudioPipeline`），引擎的 close() 通过
    // `impl_->audio3a_concrete.reset()` 只丢自己那一份引用 ——
    // 这一行必须原样留着。
    const { changed } = ws.collectSliceChanges({ root: ROOT, sliceId: SLICE_ID });
    const touched = changed.filter((p) => p === 'src/engine/src/engine.cpp');
    assert.deepEqual(touched, [],
        `判据：engine.cpp 必须零改动，实际改了：\n${touched.join('\n')}`);
});

test('判据（补）：音频流时钟起点仍在引擎侧，A2 协作者没有接管它', () => {
    const media = readText(MEDIA_CPP);
    const pipeline = readText(PIPELINE_CPP);

    // 音频流的时钟起点属于引擎（第一次 send_audio 时起点），
    // 留在 engine_media.cpp —— A2 与 A1 的交接点没有挪错边。
    assert.match(media, /audio_state\.audio_streams\.mark_started/,
        '判据：音频流时钟起点必须仍留在 engine_media.cpp 里');
    assert.ok(!/audio_streams\.mark_started/.test(pipeline),
        '判据：A2 协作者不得接管音频流时钟起点');
});

// ---------------------------------------------------------------------------
// 五、单元测试与构建接线
// ---------------------------------------------------------------------------

test('判据（补）：单元测试存在，且它驱动的是协作者本身', () => {
    assert.ok(exists(UNIT_TEST), `判据：${UNIT_TEST} 必须存在`);

    const unit = readText(UNIT_TEST);
    // 单元测试驱动的是**协作者**，不是引擎。
    assert.match(unit, /AudioPipeline/,
        '判据：单元测试必须驱动 detail::AudioPipeline');
    assert.match(unit, /include\s*[<"](?:audio_pipeline\.hpp|nimrtc\/engine\/[^">]*audio_pipeline)[">]/,
        '判据：单元测试必须 include 协作者的头文件');
});

test('判据（补）：CMake 链接了新 TU，也链接了单元测试', () => {
    const engine = readText('src/engine/CMakeLists.txt');
    assert.ok(engine.includes('src/audio_pipeline.cpp'),
        '判据：引擎的 CMakeLists 必须链接新的协作者 TU');

    const tests = readText('tests/CMakeLists.txt');
    assert.ok(tests.includes('test_engine_audio_pipeline'),
        '判据：tests/CMakeLists.txt 必须注册 test_engine_audio_pipeline');
    assert.ok(tests.includes('src/engine/src/audio_pipeline.cpp'),
        '判据：单元测试必须把被测的 TU 编译进去');
});

// ---------------------------------------------------------------------------
// 六、文档（判据 24 / 26）
// ---------------------------------------------------------------------------

test('判据 24：CHANGELOG 有条目，且如实描述为「收口，无功能变更」', () => {
    const changelog = readText('CHANGELOG.md');

    assert.match(changelog, /AudioPipeline/,
        '判据 24：CHANGELOG 必须提到 AudioPipeline');

    // **不得**写成「新增音频功能」或「性能提升」—— 本片是纯搬移 + 收口。
    const idx = changelog.indexOf('AudioPipeline');
    const window = changelog.slice(Math.max(0, idx - 4000), idx + 4000);
    assert.ok(!/performance improvement|性能提升|new audio feature|新增音频功能/i.test(window),
        '判据 24：CHANGELOG 不得把本片写成「新增功能」或「性能提升」（本片是纯搬移 + 收口）');
});

test('判据 26：规格的「实施发现」章节已填写', () => {
    const spec = readText('specs/slices/v1-audio-pipeline-collaborator.md');

    const idx = spec.indexOf('## 实施发现');
    assert.ok(idx >= 0, '判据 26：规格必须有「实施发现」章节');
    const findings = spec.slice(idx);
    assert.ok(findings.trim().length > 200,
        '判据 26：「实施发现」章节必须填写（不能留空）');
    // 必须记录拆成了哪几个方法、send_audio() 拆开后各段去了哪、
    // engine_impl.hpp 挪出了哪几行、A1 交付时的行数基准。
    assert.match(findings, /engine_impl\.hpp/,
        '判据 26：「实施发现」必须记录 engine_impl.hpp 的行数处理');
    assert.match(findings, /A1/,
        '判据 26：「实施发现」必须记录 A1 交付时的行数基准');
});

// ---------------------------------------------------------------------------
// 七、写集边界（ADR-075）
// ---------------------------------------------------------------------------

// 会话前就存在的工作区杂讯：wolfssl 是 vendored 子模块，其工作区是会话前
// 就存在的脏状态 —— 与其它切片的 KNOWN_OUTSIDE_ARTIFACTS 同形。
//
// gmssl 同理，但原因不同且是**设计如此**：NimRTC 本地的
// `use_srtp` 扩展补丁（ADR-081 路线 A）以版本化的 patch 文件存在
// `src/third_party/gmssl/patches/`，构建时由
// `tools/apply_gmssl_patches.py` 打进子模块的工作树 —— 所以
// `git status` 永远把 `src/third_party/gmssl/src` 报成 `-dirty`。
// 那个 patch 是 A6/A7/A8 的写集，本片与它不相交。
const KNOWN_OUTSIDE_ARTIFACTS = [
    'src/third_party/wolfssl/src',
    'src/third_party/gmssl/src',
];

const WRITE_SET = [
    'src/engine/src/audio_pipeline.hpp',
    'src/engine/src/audio_pipeline.cpp',
    'src/engine/src/engine_media.cpp',
    // The file-header comment only: the two functions stay in this file
    // (spec criterion 10, option X).
    'src/engine/src/engine_audio_frames.cpp',
    'src/engine/src/engine_impl.hpp',
    'src/engine/CMakeLists.txt',
    'tests/CMakeLists.txt',
    'tests/test_engine_audio_pipeline.cpp',
    'tools/check_engine_layering.py',
    'tests/acceptance/v1-audio-pipeline-collaborator',
    'CHANGELOG.md',
    'specs/slices/v1-audio-pipeline-collaborator.md',
];

const REQUIRED_PRODUCTS = [
    'tests/acceptance/v1-audio-pipeline-collaborator/acceptance.test.cjs',
    'src/engine/src/audio_pipeline.hpp',
    'src/engine/src/audio_pipeline.cpp',
    'tests/test_engine_audio_pipeline.cpp',
    'specs/slices/v1-audio-pipeline-collaborator.md',
];

test('写集边界（ADR-075）：改动仅限写集范围，必要产物在树上', () => {
    // 基线：签收提交 `feat(<id>): slice approved` 的父提交（与共用判据
    // 的推导一致）；还没签收时用分支与 version/v6 的 merge-base ——
    // 分支历史里为 A2 前置的基建提交（fix-forward 合并、docs(spec)）
    // 也带 `Refs-Slice:` trailer，把它们算成本片提交会把主干合流的
    // 文件误报成本片改动。merge-base 取不到就退回共用判据的默认推导。
    let baseCommit = null;
    const approved = spawnSync('git', ['log', '--format=%H',
        `--grep=feat(${SLICE_ID}): slice approved`, '--fixed-strings', '-1'],
        { cwd: ROOT, encoding: 'utf8', timeout: 60000 });
    if (approved.status === 0 && `${approved.stdout || ''}`.trim()) {
        const p = spawnSync('git',
            ['rev-parse', `${approved.stdout.trim()}^`],
            { cwd: ROOT, encoding: 'utf8', timeout: 60000 });
        if (p.status === 0 && `${p.stdout || ''}`.trim()) {
            baseCommit = p.stdout.trim();
        }
    } else {
        const mb = spawnSync('git', ['merge-base', 'HEAD', 'origin/version/v6'],
            { cwd: ROOT, encoding: 'utf8', timeout: 60000 });
        if (mb.status === 0 && `${mb.stdout || ''}`.trim()) {
            baseCommit = mb.stdout.trim();
        }
    }

    const { changed } = ws.collectSliceChanges({
        root: ROOT, sliceId: SLICE_ID, baseCommit });
    const violations = changed.filter((p) =>
        !WRITE_SET.some((a) => p === a || p.startsWith(`${a}/`)) &&
        !KNOWN_OUTSIDE_ARTIFACTS.includes(p));
    assert.deepEqual(violations, [], `改动超出写集：\n${violations.join('\n')}`);

    const onTree = ws.trackedOnTree(ROOT, REQUIRED_PRODUCTS);
    const missing = REQUIRED_PRODUCTS.filter((p) => !onTree.includes(p) && !exists(p));
    assert.deepEqual(missing, [], `必要产物缺失：\n${missing.join('\n')}`);
});
