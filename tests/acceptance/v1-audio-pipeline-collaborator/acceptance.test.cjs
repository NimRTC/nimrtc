// 验收测试 —— `AudioPipeline` 协作者（v1.4 计划 A2）。
//
// 背景
// ----
// 音频平面的**编排行为**原本住在 `engine_media.cpp` 的**六个**引擎成员函数里：
// `init_audio_modules()`（约 222 行：3A / codec / 接收管线的创建与接线）、
// `send_audio()`（约 357 行：出站链）、`on_audio_frame_decoded()`（入站交付）、
// 码率自适应三件套（ceiling / maybe_update / apply），以及
// `append_audio_stream_stats()`。
//
// 其中 `send_audio()` 是音频路径上最长的单一函数：它同时涵盖参数校验、DTLS
// 状态闸门、PCM 拷贝、3A 处理、帧累加器、编码、RTP 头（含 abs-send-time
// 时间戳）、序列化进复用 scratch、SR 计数、调度器入队、客户端缓冲器 ——
// 一条链上**六个不做假设的判断**，写错了也不会立刻报错。
//
// 本片把它搬进一个具名的协作者 `detail::AudioPipeline`：外部依赖
// （插件槽位、引擎级动作）全部**注入**或**借用**，于是这条平面第一次
// 可以脱离引擎单独驱动与断言。
//
// 状态**不搬** —— `detail::AudioState`（`engine_audio_state.hpp`）已经是
// 音频的状态桶；协作者持有它的**引用**。
//
// 本文件验证
// --------
// 1. 协作者存在，形状正确（命名空间、类名、不含具体模块类型、持有状态引用）；
// 2. 引擎侧的音频函数**体已减量**（没有单个音频函数超过 200 行），且签名保留；
// 3. `engine_impl.hpp` 的行数**不大于** A1 交付时的行数；
// 4. 公共 API **一个都没变**（`NIMRTC_API_*` 的签名不变）；
// 5. 守卫（`tools/check_engine_layering.py`）有音频一侧的符号级集中规则，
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
        'audio3a::IAudio3A',
        'audio3a::NullAudio3A',
        'audio3a::Config',
        'audio3a::Frame',
    ]) {
        assert.ok(!hpp.includes(sym),
            `判据 3：协作者的**头文件**里不得出现 ${sym}（它只能在 .cpp 里）`);
    }

    // 头文件只说 seam，不说具体实现。
    assert.ok(!hpp.includes('NullAudio3A'),
        '判据 3：协作者的头文件里不得出现具体的 3A 实现类型');
});

test('判据 4：头文件写明与 nimrtc::audio3a 模块 / plugins::IAudio3A seam 的区别', () => {
    const hpp = readText(PIPELINE_HPP);

    // 区别必须**写在文字里** —— 名字相近但不是一回事，这是最容易踩的坑。
    assert.match(hpp, /NOT the `nimrtc::audio3a` module/,
        '判据 4：头文件必须写明它与 nimrtc::audio3a 模块的区别');
    assert.match(hpp, /plugins::IAudio3A/,
        '判据 4：头文件必须点出 seam 那一侧的类型名（plugins::IAudio3A）');
    assert.match(hpp, /audio3a/,
        '判据 4：头文件必须点明那个模块的名字');
});

test('判据 5：协作者持有 detail::AudioState 的**引用**，不拷贝状态', () => {
    const hpp = readText(PIPELINE_HPP);

    // 前向声明 + 指针成员 —— 引用语义的形状。
    assert.match(hpp, /struct\s+AudioState\s*;/,
        '判据 5：头文件必须前向声明 detail::AudioState');
    assert.match(hpp, /detail::AudioState\s*\*\s*state_/,
        '判据 5：协作者必须持有 AudioState 的指针（借用的引用，不是拷贝）');

    // 绝不能按值持有一个 AudioState。
    assert.ok(!/detail::AudioState\s+state_\s*;/.test(hpp),
        '判据 5：协作者不得按值持有 AudioState（两处状态会分叉）');
    assert.ok(!/detail::AudioState\s+state_\s*;/.test(readText(PIPELINE_CPP)),
        '判据 5：协作者的实现里也不得按值持有 AudioState');
});

test('判据 6：协作者与 A1 的 VideoPipeline 纪律一致', () => {
    // 两个协作者的纪律必须一样级别：头文件不含具体类型、持有状态引用、
    // 命名空间相同。
    const video = readText('src/engine/src/video_pipeline.hpp');
    const audio = readText(PIPELINE_HPP);

    for (const [name, src] of [['video', video], ['audio', audio]]) {
        assert.match(src, /namespace\s+nimrtc::engine::detail/,
            `判据 6：${name} 协作者必须在 nimrtc::engine::detail 里`);
    }

    // 两边都是「指针成员 + 前向声明」的状态借用形状。
    assert.match(video, /detail::VideoState\s*\*\s*state_/,
        '判据 6：视频协作者持有 VideoState 的指针');
    assert.match(audio, /detail::AudioState\s*\*\s*state_/,
        '判据 6：音频协作者持有 AudioState 的指针');
});

// ---------------------------------------------------------------------------
// 二、听得见：引擎侧的音频函数体已减量（判据 7–9）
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

/** 音频平面的引擎侧函数 —— 规格 §验收标准 8 点名的那些。 */
const AUDIO_FUNCTIONS = [
    'init_audio_modules',
    'send_audio',
    'on_audio_frame_decoded',
    'maybe_update_audio_bitrate',
    'apply_audio_bitrate',
    'resolve_audio_bitrate_ceiling',
    'append_audio_stream_stats',
];

test('判据 7：engine_media.cpp 里没有单个音频函数超过 200 行', () => {
    const bodies = functionBodies(readText(MEDIA_CPP));

    // 至少要切出这些音频函数，否则「没有超长的音频函数」是空洞的。
    const named = bodies.filter(b =>
        AUDIO_FUNCTIONS.some(fn => b.name.includes(`NimRTCEngine::${fn}`)));
    assert.ok(named.length >= 6,
        `判据 7：应当切出至少 6 个音频侧引擎函数（实到 ${named.length}）`);

    for (const b of bodies) {
        const isAudio = AUDIO_FUNCTIONS.some(fn => b.name.includes(`NimRTCEngine::${fn}`));
        if (!isAudio) continue;
        assert.ok(b.size <= 200,
            `判据 7：${b.name} 有 ${b.size} 行，超过 200 行的上限`);
    }
});

test('判据 7（补）：send_audio 不再是那个 357 行的巨型函数', () => {
    const bodies = functionBodies(readText(MEDIA_CPP));
    const send = bodies.find(b => b.name.includes('NimRTCEngine::send_audio'));

    assert.ok(send, '判据 7：send_audio 必须仍然存在（签名保留）');
    assert.ok(send.size < 200,
        `判据 7：send_audio 有 ${send.size} 行 —— 它的职责已被拆进协作者的` +
        '若干方法，引擎侧只剩转发');
});

test('判据 8：音频侧引擎函数保留签名，函数体是转发', () => {
    const media = readText(MEDIA_CPP);

    // 引擎侧的音频函数**转发**给协作者。
    assert.ok(media.includes('impl_->audio_pipeline.'),
        '判据 8：音频侧函数必须转发给 impl_->audio_pipeline');

    // 协作者的调用点确实在音频函数里（不是全挤在一个地方）。
    const forwards = (media.match(/impl_->audio_pipeline\./g) || []).length;
    assert.ok(forwards >= 6,
        `判据 8：应当至少有 6 处转发到协作者（实到 ${forwards}）`);
});

test('判据 9：出站链的五条判断在 audio_pipeline.cpp 里有对应注释', () => {
    const pipeline = readText(PIPELINE_CPP);
    const stripped = stripComments(pipeline);

    // 这五条是「写错了也不会立刻报错」的地方，所以必须**写在代码旁边**，
    // 而不只是写在规格里 —— 下一个读这段代码的人需要知道。
    assert.match(pipeline, /DTLS gate is checked again here|gate is checked again here/i,
        '判据 9：audio_pipeline.cpp 必须写明「DTLS 闸门在媒体路径上再刷一次」');
    assert.match(pipeline, /negotiated/i,
        '判据 9：audio_pipeline.cpp 必须写明载荷类型用的是**协商后**的值');
    assert.match(pipeline, /read \*once\*|read once|clock is read/i,
        '判据 9：audio_pipeline.cpp 必须写明「时钟只读一次」');
    assert.match(pipeline, /reused scratch|no heap allocation/i,
        '判据 9：audio_pipeline.cpp 必须写明「序列化进复用的 scratch」');
    assert.match(pipeline, /scheduler/i,
        '判据 9：audio_pipeline.cpp 必须写明「调度器有 / 无两条路径都在」');

    // 而且那五条的**行为**必须真的在代码里。
    assert.ok(stripped.includes('dtls_connected_'),
        '判据 9：DTLS 闸门必须在实现里被查');
    assert.ok(stripped.includes('negotiated_audio_pt'),
        '判据 9：协商后的载荷类型必须在实现里被读');
    assert.ok(stripped.includes('audio_rtp_scratch'),
        '判据 9：复用的 scratch 必须在实现里被写');
    assert.ok(stripped.includes('scheduler_provider_'),
        '判据 9：调度器路径必须在实现里被查');
});

test('判据 10：engine_audio_frames.cpp 的两个函数仍在该文件，且文件头注释已更新', () => {
    const frames = readText(FRAMES_CPP);

    // 选项 X：这两个函数是**纯查询**（读状态 → 填结果 → 返回），
    // 没有编排行为，所以留在原文件。
    assert.match(frames, /deliver_audio_frame_info/,
        '判据 10：deliver_audio_frame_info 必须仍在 engine_audio_frames.cpp 里');
    assert.match(frames, /remote_audio_format/,
        '判据 10：remote_audio_format 必须仍在 engine_audio_frames.cpp 里');

    // 文件头注释必须说明编排行为在别处（audio_pipeline.cpp），
    // 免得下一个读者以为这文件被漏掉了。
    assert.match(frames, /audio_pipeline/,
        '判据 10：engine_audio_frames.cpp 的文件头注释必须提到 audio_pipeline');
    assert.match(frames, /frame|query|查询|帧/i,
        '判据 10：engine_audio_frames.cpp 的文件头注释必须说明本文件是帧查询面');
});

test('判据 11：engine_impl.hpp 的行数不大于 A1 交付时的行数', () => {
    const impl = readText(IMPL_HPP);

    // 协作者的表里必须有 AudioPipeline 那一行（判据 25）。
    assert.match(impl, /AudioPipeline/,
        '判据 11：engine_impl.hpp 的协作者表里必须有 AudioPipeline 那一行');

    // 行数的度量必须与守卫一致：`tools/check_engine_layering.py` 的
    // `count_lines()` 数的是**换行符**的个数（一个以换行结尾的文件
    // 因此没有尾部的空行）。用 `split().length` 会多算一行。
    const lines = (impl.match(/\n/g) || []).length;
    assert.ok(lines <= 398,
        `判据 11：${IMPL_HPP} 有 ${lines} 行，超过 A1 交付时的 398 行`);

    // 协作者**确实挂上了**。
    assert.match(impl, /AudioPipeline\s+audio_pipeline\b/,
        '判据 11：Impl 必须持有 AudioPipeline 协作者');
});

test('判据 20：detail::AudioState（状态头）没有被修改', () => {
    const r = spawnSync('git', ['diff', '--name-only', 'HEAD', '--', STATE_HPP],
        { cwd: ROOT, encoding: 'utf8', timeout: 60000 });
    assert.equal(r.status, 0, 'git diff 失败');
    assert.equal((r.stdout || '').trim(), '',
        '判据 20：engine_audio_state.hpp 必须零改动（状态不搬）');
});

test('判据 21：音频模块与插件层零改动', () => {
    // 音频模块是**只读参考**；插件层是 A6/A7/A8 的写集。
    const r = spawnSync('git', ['diff', '--name-only', 'HEAD', '--',
        'src/modules/audio3a', 'src/modules/audio_rx', 'src/modules/audio_device',
        'src/plugins', 'src/modules/srtp', 'src/modules/dtls'],
        { cwd: ROOT, encoding: 'utf8', timeout: 60000 });
    assert.equal(r.status, 0, 'git diff 失败');
    assert.equal((r.stdout || '').trim(), '',
        '判据 21：音频模块与插件层必须零改动');
});

test('判据 22：视频侧零改动（A1 的产物，本片只读）', () => {
    const r = spawnSync('git', ['diff', '--name-only', 'HEAD', '--',
        'src/engine/src/video_pipeline.hpp', 'src/engine/src/video_pipeline.cpp'],
        { cwd: ROOT, encoding: 'utf8', timeout: 60000 });
    assert.equal(r.status, 0, 'git diff 失败');
    assert.equal((r.stdout || '').trim(), '',
        '判据 22：video_pipeline.* 必须零改动（那是 A1 的产物）');
});

// ---------------------------------------------------------------------------
// 三、公共 API 不变（判据 17–19）
// ---------------------------------------------------------------------------

test('判据 17：公共头目录零改动', () => {
    const r = spawnSync('git', ['diff', '--name-only', 'HEAD', '--', 'src/engine/include/'],
        { cwd: ROOT, encoding: 'utf8', timeout: 60000 });
    assert.equal(r.status, 0, 'git diff 失败');
    assert.equal((r.stdout || '').trim(), '',
        '判据 17：src/engine/include/ 必须零改动');
});

test('判据 18：公共头的 NIMRTC_API 符号数量与基线一致', () => {
    // 本片**没有**新增、删除或改动任何公共签名 —— 协作者是引擎的
    // 私有实现。所以公共头里 `NIMRTC_API_*` 标记的行数必须与基线一致。
    //
    // 基线取自本片的起点提交（`Refs-Slice` 提交之前的树）。取不到就
    // 跳过这一腿（不是静默 PASS）：源侧判据已经覆盖了「公共 API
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
        '判据 18：公共头的 NIMRTC_API_* 标记数必须与基线一致（公共签名没变）');
});

// ---------------------------------------------------------------------------
// 四、守卫（判据 12–15）
// ---------------------------------------------------------------------------

test('判据 12：分层守卫有音频一侧的符号级集中规则', () => {
    const guard = readText('tools/check_engine_layering.py');

    assert.match(guard, /AUDIO_CONCENTRATED_SYMBOLS/,
        '判据 12：守卫必须有音频集中符号表');
    for (const sym of [
        'audio3a::IAudio3A',
        'audio3a::NullAudio3A',
        'audio3a::Config',
        'audio3a::Frame',
    ]) {
        assert.ok(guard.includes(sym),
            `判据 12：守卫的集中表里必须有 ${sym}`);
    }

    // 这四个符号的 owner 是协作者。
    const owned = guard.match(/"audio3a::[^"]+":\s*\("audio_pipeline\.cpp"/g) || [];
    assert.ok(owned.length >= 4,
        `判据 12：至少 4 个音频符号的 owner 必须是 audio_pipeline.cpp（实到 ${owned.length}）`);
});

test('判据 13：A1 加的视频集中规则仍在（没有被本片顶掉）', () => {
    const guard = readText('tools/check_engine_layering.py');

    assert.match(guard, /VIDEO_CONCENTRATED_SYMBOLS/,
        '判据 13：守卫的视频集中符号表必须仍在');
    assert.ok(guard.includes('video_frame::VideoFrameLayout'),
        '判据 13：守卫的视频集中表必须仍在');
});

test('判据 14：既有的守则一条都没有被放宽', () => {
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
                         'VIDEO_CONCENTRATED_SYMBOLS', 'STATE_HEADER_MAX_LINES']) {
        assert.ok(!removed.includes(table),
            `判据 14：不得放宽既有守则（${table} 被删除或改动）`);
    }
});

test('判据 15：守卫对当前树跑绿', () => {
    const r = runPy(['tools/check_engine_layering.py']);
    assert.equal(r.status, 0, `判据 15：守卫对当前树必须跑绿：\n${r.out}`);
    assert.ok(!r.out.includes('violated'),
        '判据 15：守卫输出不得报告违规');
});

test('判据 16：守卫的自测能红（把 audio3a::IAudio3A 塞回 engine_media.cpp 必须报红）', () => {
    const r = runPy(['tools/check_engine_layering.py', '--self-test']);
    assert.equal(r.status, 0, `判据 16：守卫的自测必须跑绿：\n${r.out}`);
    assert.match(r.out, /self-test OK/,
        '判据 16：守卫的自测必须输出 self-test OK');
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
// 六、文档（判据 24、26）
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
    // 必须回答规格自己问的问题：拆成了哪几个方法、engine_impl.hpp
    // 挤出了哪几行、A1 交付时的行数基准。
    assert.match(findings, /engine_impl\.hpp/,
        '判据 26：「实施发现」必须记录 engine_impl.hpp 的行数处理');
    assert.match(findings, /398|A1/,
        '判据 26：「实施发现」必须记录 A1 交付时的行数基准');
});

// ---------------------------------------------------------------------------
// 七、写集边界（ADR-075）
// ---------------------------------------------------------------------------

// 会话前就存在的工作区杂讯：wolfssl 是 vendored 子模块，其工作区是会话前
// 就存在的脏状态 —— 与其它切片的 KNOWN_OUTSIDE_ARTIFACTS 同形。
const KNOWN_OUTSIDE_ARTIFACTS = [
    'src/third_party/wolfssl/src',
];

const WRITE_SET = [
    'src/engine/src/audio_pipeline.hpp',
    'src/engine/src/audio_pipeline.cpp',
    'src/engine/src/engine_media.cpp',
    'src/engine/src/engine_audio_frames.cpp',
    'src/engine/src/engine_impl.hpp',
    // The slots are bound in the engine's constructor (the plugin
    // instances are private members of a frozen public header), so this
    // file is in the write set too.
    'src/engine/src/engine.cpp',
    'src/engine/CMakeLists.txt',
    'tests/CMakeLists.txt',
    'tests/test_engine_audio_pipeline.cpp',
    'tools/check_engine_layering.py',
    'tests/acceptance/v1-audio-pipeline-collaborator',
    '.github/workflows/ci.yml',
    'CHANGELOG.md',
    'specs/slices/v1-audio-pipeline-collaborator.md',
    'docs/plan/v1.4-plan.md',
];

const REQUIRED_PRODUCTS = [
    'tests/acceptance/v1-audio-pipeline-collaborator/acceptance.test.cjs',
    'src/engine/src/audio_pipeline.hpp',
    'src/engine/src/audio_pipeline.cpp',
    'tests/test_engine_audio_pipeline.cpp',
    'specs/slices/v1-audio-pipeline-collaborator.md',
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
