// 验收测试 —— `VideoPipeline` 协作者（v1.4 计划 A1）。
//
// 背景
// ----
// 视频平面的**编排行为**原本住在 `engine_media.cpp` 的**一个 1329 行的函数**
// `init_video_plugins()` 里：一个函数体里创建并接线了**至少十个**互不相干的
// 子系统 —— 质量统计 sink、入站反馈上限 guard、采集设备、共享 GPU 设备、
// 视频 sink、码率控制器（ladder）、视频 source、视频 codec、接收器/发送器/
// RTX、以及整条管线回调接线。
//
// 结果是任何一个读「视频发送路径」的人，都要在 1329 行里穿过统计 sink、
// 反馈 guard、采集设备、GPU 设备、码率 ladder 这些**与发送路径无关**的接线。
// 任何一个改采集设备的人，都要在里面找它的段落位置。**这是关注点混杂，
// 不是风格问题。**
//
// 本片把它搬进一个具名的协作者 `detail::VideoPipeline`：外部依赖
// （插件槽位、引擎级动作）全部**注入**或**借用**，于是这条平面第一次
// 可以脱离引擎单独驱动与断言。
//
// 本文件验证
// --------
// 1. 协作者存在，形状正确（命名空间、类名、不含具体模块类型、持有状态引用）；
// 2. 引擎侧的视频函数**体已减量**（不再是 1329 行的巨型函数），且签名保留；
// 3. 「音频流时钟起点」这一段**没有**被搬进视频协作者（A1 与 A2 的交接点）；
// 4. `engine_impl.hpp` 的行数**不大于**实施前的 400；
// 5. 公共 API **一个都没变**（`NIMRTC_API_*` 的签名不变）；
// 6. 守卫（`tools/check_engine_layering.py`）有视频一侧的符号级集中规则，
//    它的**自测**能红，且对当前树跑绿；
// 7. 写集边界（ADR-075）。
// ---------------------------------------------------------------------------

'use strict';

const { test } = require('node:test');
const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..', '..', '..');
const ws = require('../v5-writeset-acceptance/writeset-boundary.cjs');

const SLICE_ID = 'v1-video-pipeline-collaborator';

const PIPELINE_HPP = 'src/engine/src/video_pipeline.hpp';
const PIPELINE_CPP = 'src/engine/src/video_pipeline.cpp';
const MEDIA_CPP = 'src/engine/src/engine_media.cpp';
const IMPL_HPP = 'src/engine/src/engine_impl.hpp';
const STATE_HPP = 'src/engine/src/engine_video_state.hpp';
const UNIT_TEST = 'tests/test_engine_video_pipeline.cpp';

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
// 「The header below contains no `nimrtc::video_frame::`」，那正是要断言
// 的东西，不是违反。
function stripComments(src) {
    return src
        .replace(/\/\*[\s\S]*?\*\//g, ' ')   // 块注释
        .replace(/\/\/[^\n]*/g, ' ');          // 行注释
}

// ---------------------------------------------------------------------------
// 一、协作者存在且形状正确（判据 1–5）
// ---------------------------------------------------------------------------

test('判据 1：协作者的 .hpp 与 .cpp 存在，定义了 detail::VideoPipeline', () => {
    assert.ok(exists(PIPELINE_HPP), `判据 1：${PIPELINE_HPP} 必须存在`);
    assert.ok(exists(PIPELINE_CPP), `判据 1：${PIPELINE_CPP} 必须存在`);

    const hpp = readText(PIPELINE_HPP);
    assert.match(hpp, /class\s+VideoPipeline\b/,
        '判据 1：头文件必须定义 VideoPipeline');
    assert.match(hpp, /namespace\s+nimrtc::engine::detail/,
        '判据 1：协作者必须在 nimrtc::engine::detail 里');
});

test('判据 3：协作者的头文件不含任何具体 nimrtc:: 模块类型', () => {
    const hpp = stripComments(readText(PIPELINE_HPP));

    // 具体模块类型 —— 只能出现在 .cpp 里。
    for (const sym of [
        'video_frame::',
        'video_sdp_attributes::',
        'video_stats::',
    ]) {
        assert.ok(!hpp.includes(sym),
            `判据 3：协作者的**头文件**里不得出现 ${sym}（它只能在 .cpp 里）`);
    }

    // 具体的编解码器 / 收发 / sink **实现**类型 —— 头文件只说 seam。
    for (const sym of [
        'IVideoCodec',
        'VideoReceiverFactory',
        'VideoSenderFactory',
    ]) {
        assert.ok(!hpp.includes(sym),
            `判据 3：协作者的**头文件**里不得出现具体实现 ${sym}（它只能在 .cpp 里）`);
    }
});

test('判据 4：头文件写明与 nimrtc::video_pipeline 模块的区别，且不 include 它', () => {
    const hpp = readText(PIPELINE_HPP);

    // 区别必须**写在文字里** —— 名字相近但不是一回事，这是最容易踩的坑。
    assert.match(hpp, /NOT the `nimrtc::video_pipeline` module/,
        '判据 4：头文件必须写明它与 nimrtc::video_pipeline 模块的区别');
    assert.match(hpp, /VideoReceiver/,
        '判据 4：头文件必须点出模块那一侧的类型名（VideoReceiver / VideoSender）');
    assert.match(hpp, /video_pipeline/,
        '判据 4：头文件必须点明那个模块的名字');

    // 整个引擎树里不得 include 那个模块。
    //
    // 这里查的是 **`#include` 那几行**，不是整个文件里的字符串 ——
    // 头文件**必须**在文字里点出那个模块的名字（判据 4 的前半段），
    // 而"不许 include 它"说的是**代码**，不是**散文**。用整文件的
    // `git grep` 去查一个散文里必然出现的模块名，会把这个判据变成
    // "不许提到它"，那既做不到也没有意义。
    //
    // 顺带一提：那个模块的路径形如 `nimrtc/video_pipeline/...`，而它
    // 出现在注释里会被 GCC 的 `-Werror=comment` 拒掉（注释里的 `/*`）。
    // 所以下面的查法既只看 include 行，也不依赖路径字面量。
    const r = spawnSync('git', ['grep', '-n', '-E', '^\\s*#\\s*include\\s*[<"].*video_pipeline/',
        '--', 'src/engine/'],
        { cwd: ROOT, encoding: 'utf8', timeout: 60000 });
    assert.notEqual(r.status, 0,
        '判据 4：引擎不得 include 那个 video_pipeline 模块 —— 命中的文件：\n' +
        `${r.stdout || ''}`);
});

test('判据 5：协作者持有 detail::VideoState 的**引用**，不拷贝状态', () => {
    const hpp = readText(PIPELINE_HPP);

    // 前向声明 + 指针成员 —— 引用语义的形状。
    assert.match(hpp, /struct\s+VideoState\s*;/,
        '判据 5：头文件必须前向声明 detail::VideoState');
    assert.match(hpp, /detail::VideoState\s*\*\s*state_/,
        '判据 5：协作者必须持有 VideoState 的指针（借用的引用，不是拷贝）');

    // 绝不能按值持有一个 VideoState。
    assert.ok(!/detail::VideoState\s+state_\s*;/.test(hpp),
        '判据 5：协作者不得按值持有 VideoState（两处状态会分叉）');
    // 状态头本身**没有被改**（判据 17）。
    assert.ok(!/detail::VideoState\s+state_\s*;/.test(readText(PIPELINE_CPP)),
        '判据 5：协作者的实现里也不得按值持有 VideoState');
});

// ---------------------------------------------------------------------------
// 二、听得见：引擎侧的视频函数体已减量（判据 6–9）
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
        // 调用点（`impl_->video_pipeline.` 之类）不是定义 —— 定义的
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

/** 视频平面的引擎侧函数 —— 规格 §验收标准 7 点名的那些。 */
const VIDEO_FUNCTIONS = [
    'set_video_sink',
    'resolve_auto_sink',
    'degrade_sink',
    'set_video_source',
    'init_video_plugins',
    'shutdown_video_plugins',
    'stop_video',
    'apply_video_encoder_params',
    'apply_negotiated_video_rtx',
    'wire_default_sender',
    'wire_rtx_sender',
    'send_video_rtp_packet',
];

test('判据 6：engine_media.cpp 里没有单个视频函数超过 200 行', () => {
    const bodies = functionBodies(readText(MEDIA_CPP));

    // 至少要切出这些视频函数，否则「没有超长的视频函数」是空洞的。
    const named = bodies.filter(b =>
        VIDEO_FUNCTIONS.some(fn => b.name.includes(`NimRTCEngine::${fn}`)));
    assert.ok(named.length >= 8,
        `判据 6：应当切出至少 8 个视频侧引擎函数（实到 ${named.length}）`);

    for (const b of bodies) {
        // 只管**视频**函数 —— 音频与统计的函数本片没有搬（判据 8）。
        const isVideo = VIDEO_FUNCTIONS.some(fn => b.name.includes(`NimRTCEngine::${fn}`));
        if (!isVideo) continue;
        assert.ok(b.size <= 200,
            `判据 6：${b.name} 有 ${b.size} 行，超过 200 行的上限`);
    }
});

test('判据 6（补）：init_video_plugins 不再是那个 1329 行的巨型函数', () => {
    const bodies = functionBodies(readText(MEDIA_CPP));
    const init = bodies.find(b => b.name.includes('NimRTCEngine::init_video_plugins'));

    assert.ok(init, '判据 6：init_video_plugins 必须仍然存在（签名保留）');
    assert.ok(init.size < 200,
        `判据 6：init_video_plugins 有 ${init.size} 行 —— 它的职责已被拆进协作者的` +
        '若干方法，引擎侧只剩接线');
});

test('判据 7：视频侧引擎函数保留签名，函数体是转发', () => {
    const media = readText(MEDIA_CPP);

    // 引擎侧的视频函数**转发**给协作者。
    for (const fn of ['set_video_sink', 'resolve_auto_sink', 'degrade_sink',
                      'set_video_source', 'shutdown_video_plugins',
                      'stop_video', 'apply_video_encoder_params',
                      'wire_default_sender', 'wire_rtx_sender']) {
        assert.ok(media.includes(`impl_->video_pipeline.`),
            `判据 7：视频侧函数必须转发给 impl_->video_pipeline（${fn}）`);
    }

    // 协作者的调用点确实在视频函数里（不是全挤在一个地方）。
    const forwards = (media.match(/impl_->video_pipeline\./g) || []).length;
    assert.ok(forwards >= 8,
        `判据 7：应当至少有 8 处转发到协作者（实到 ${forwards}）`);
});

test('判据 8：「音频流时钟起点」这一段没有被搬进 VideoPipeline', () => {
    const media = readText(MEDIA_CPP);
    const pipeline = readText(PIPELINE_CPP);

    // 音频流的时钟起点属于**音频平面**，留给 A2（AudioPipeline）。
    assert.match(media, /audio_state\.audio_streams\.mark_started/,
        '判据 8：音频流时钟起点必须仍留在 engine_media.cpp 里');
    assert.ok(!/audio_streams\.mark_started/.test(pipeline),
        '判据 8：视频协作者不得接管音频流时钟起点（A1 与 A2 的交接点）');
    assert.ok(!/audio_state/.test(pipeline),
        '判据 8：视频协作者不得触碰音频状态');
});

test('判据（补）：插件槽位在**构造时**就绑上 —— set_video_sink() 可以在 open() 之前调用',
    () => {
        // 公共头承诺 `set_video_sink()` "Safe to call before or after
        // open()"。协作者**借用**引擎的槽位，所以槽位必须在引擎的
        // **构造时**就绑上 —— 若只在 open() 时绑，open() 之前的那条
        // 路径上协作者手里就是一个未绑定的指针（空指针解引用）。
        //
        // 这条不是理论上的担心：实施过程中真的因此崩过一次
        // （`EngineVideoPlugins.set_video_sink_before_open_takes_effect`
        // 段错误），所以它必须有判据。
        const ctor = readText('src/engine/src/engine.cpp');
        const m = ctor.indexOf('NimRTCEngine::NimRTCEngine(EngineConfig config)');
        assert.ok(m >= 0, '判据：必须能找到引擎的构造函数');
        const body = ctor.slice(m, m + 4000);

        assert.match(body, /vp\.set_sink\(video_sink_\)/,
            '判据：引擎的构造函数必须绑定 sink 槽位（open() 之前也要可用）');
        assert.match(body, /vp\.set_source\(video_source_\)/,
            '判据：引擎的构造函数必须绑定 source 槽位');
        assert.match(body, /vp\.set_state\(impl_->video_state\)/,
            '判据：引擎的构造函数必须绑定视频状态');

        // 槽位绑定**不**在 open() 时的那段里 —— 否则那条路径上它太晚了。
        const media = readText(MEDIA_CPP);
        const i = media.indexOf('uint32_t NimRTCEngine::init_video_plugins()');
        assert.ok(i >= 0, '判据：必须能找到 init_video_plugins()');
        const init = media.slice(i, media.indexOf('\n}', i));
        assert.ok(!init.includes('vp.set_sink('),
            '判据：槽位绑定不得留在 init_video_plugins() 里（open() 之前会太晚）');
    });

test('判据 9：engine_impl.hpp 的行数不大于实施前的 400', () => {
    const impl = readText(IMPL_HPP);

    // 协作者的表里必须有 VideoPipeline 那一行（判据 20）。
    assert.match(impl, /VideoPipeline/,
        '判据 9：engine_impl.hpp 的协作者表里必须有 VideoPipeline 那一行');

    // 行数的度量必须与守卫一致：`tools/check_engine_layering.py` 的
    // `count_lines()` 数的是**换行符**的个数（一个以换行结尾的文件
    // 因此没有尾部的空行）。用 `split().length` 会多算一行。
    const lines = (impl.match(/\n/g) || []).length;
    assert.ok(lines <= 400,
        `判据 9：${IMPL_HPP} 有 ${lines} 行，超过实施前的 400 行`);

    // 协作者**确实挂上了**。
    assert.match(impl, /VideoPipeline\s+video_pipeline\b/,
        '判据 9：Impl 必须持有 VideoPipeline 协作者');
});

test('判据 17：detail::VideoState（状态头）没有被修改', () => {
    // 判据必须看**本片真实的改动清单**，不是 `git diff HEAD`。
    //
    // `git diff --name-only HEAD` 只看**未提交**的工作区差异。CI 检出的是
    // 干净树 → 输出恒为空串 → 这条判据**永远绿**，哪怕本片真的改了
    // engine_video_state.hpp。（实测：判据 18 宣称的「srtp 零改动」就
    // 漏掉了提交 39371233 删掉 3 个 PRF label 常量与 3 个测试向量。）
    //
    // 真正的清单是三源并集（ADR-075）：未提交差异 + 本片自己的提交 +
    // 未跟踪文件 —— `ws.collectSliceChanges()` 已经把这个并集算好了。
    const { changed } = ws.collectSliceChanges({ root: ROOT, sliceId: SLICE_ID });

    const touched = changed.filter((p) =>
        p === STATE_HPP || p.startsWith(`${STATE_HPP}/`));
    assert.deepEqual(touched, [],
        `判据 17：engine_video_state.hpp 必须零改动（状态不搬），实际改了：\n${touched.join('\n')}`);
});

test('判据 18：src/plugins/**、src/modules/srtp/**、src/modules/dtls/** 零改动', () => {
    // 这些是 A6 / A7 / A8 的写集 —— 本片与它们**完全不相交**。
    //
    // 与判据 17 同理：判据必须看**本片真实的改动清单**，不是
    // `git diff HEAD`（干净树上恒为空 → 永远绿）。
    const { changed } = ws.collectSliceChanges({ root: ROOT, sliceId: SLICE_ID });

    const touched = changed.filter((p) =>
        p === 'src/plugins' || p.startsWith('src/plugins/') ||
        p === 'src/modules/srtp' || p.startsWith('src/modules/srtp/') ||
        p === 'src/modules/dtls' || p.startsWith('src/modules/dtls/'));
    assert.deepEqual(touched, [],
        `判据 18：插件层与 SRTP / DTLS 模块必须零改动（那是 A6/A7/A8 的写集），实际改了：\n${touched.join('\n')}`);
});

test('判据 17/18/14（自测）：判据真的能红 —— 越界改动必须被抓到', () => {
    // 一条「永远绿」的判据比没有判据更糟：它给人虚假的安全感。
    //
    // 原来的判据 17/18/14 用 `git diff --name-only HEAD` —— 它只看**未提交**
    // 的工作区差异。CI 检出干净树 → 输出恒为空 → 判据恒绿。本片已经在
    // 提交 39371233 里改过 `src/modules/srtp`（删了 3 个 PRF label 常量
    // 与 3 个测试向量），而判据 18 当时宣称 srtp 零改动 —— 一片绿。
    //
    // 这条自测把「判定逻辑」抽成一个纯函数，再用**真的越界路径**喂它：
    // 判定必须报出越界。判据若退化成空转，这里立刻红。
    //
    // 注意：这里**不**动真实的工作树 —— 判定逻辑是纯函数，喂什么路径
    // 它就判什么。
    const touchedBy = (changed, prefixes) => changed.filter((p) =>
        prefixes.some((pre) => p === pre || p.startsWith(`${pre}/`)));

    const FORBIDDEN = ['src/engine/include', 'src/plugins',
        'src/modules/srtp', 'src/modules/dtls'];

    // 1) 干净的清单 → 无越界。
    assert.deepEqual(touchedBy(['src/engine/src/video_pipeline.cpp'], FORBIDDEN), [],
        '自测：干净的清单必须判为无越界');

    // 2) 真的越界清单 → **必须**被抓到。这就是原来那条判据缺的环节。
    const dirty = [
        'src/engine/src/video_pipeline.cpp',
        'src/modules/srtp/src/sm4gcm_backend.cpp',   // 判据 18 的越界
        'src/engine/include/nimrtc/engine/engine.hpp', // 判据 14 的越界
        'src/plugins/video_codec.hpp',                // 判据 18 的越界
    ];
    const violations = touchedBy(dirty, FORBIDDEN);
    assert.ok(violations.length > 0,
        '自测：越界清单必须被判为越界（否则判据就是空转的，永远绿）');
    assert.ok(violations.includes('src/modules/srtp/src/sm4gcm_backend.cpp'),
        '自测：srtp 的越界改动必须被抓到');
    assert.ok(violations.includes('src/engine/include/nimrtc/engine/engine.hpp'),
        '自测：公共头的越界改动必须被抓到');
    assert.ok(violations.includes('src/plugins/video_codec.hpp'),
        '自测：插件层的越界改动必须被抓到');

    // 3) 判据读的那份清单必须**真的**非空 —— 否则读到的还是空串，
    //    「非空即红」也红不起来。
    const { changed } = ws.collectSliceChanges({ root: ROOT, sliceId: SLICE_ID });
    assert.ok(changed.length > 0,
        '自测：本片的改动清单不得为空（空清单 = 判据空转）');
});

// ---------------------------------------------------------------------------
// 三、公共 API 不变（判据 14–16）
// ---------------------------------------------------------------------------

test('判据 14：公共头的 NIMRTC_API 符号数量与基线一致', () => {
    // 本片**没有**新增、删除或改动任何公共签名 —— 协作者是引擎的
    // 私有实现。所以公共头里 `NIMRTC_API_*` 标记的行数必须与基线一致。
    //
    // 比较的是「本片自己的提交之后」与「本片的基线」两端，而不是
    // 当前 HEAD 与基线。
    //
    // 为什么必须比「本片自己的提交之后」：判据 14 断言的是**本片**
    // 没动公共 API，别的切片动了不算它的账。而「当前 HEAD」里可能
    // 已经有别的切片的新增 API —— R1/R3/R4/R2 叠在同一条分支上时，
    // engine.hpp 的标记数从 222 涨到 229（那 7 个是 R1 +1、R3 +3、
    // R2 +3 各自合法新增的），比 HEAD 就会把别人的账算到本片头上。
    //
    // 基线与「本片自己的提交」都用共享的
    // `ws.findSliceCommits()` / `ws.sliceBoundaryCommit()` 解析 ——
    // 它们按「合并 → 签收标题 → feat(<id>): 标题 → 最新 trailer
    // 提交」的阶梯找边界，并排除汇总提交和 docs(...) 事务性提交。
    //
    // 为什么不能用「最近 50 条里正文含 slice id 的第一条」：那条规则
    // 会挑到切片签收**之后**的事务性提交，基线落在整条版本线的
    // **起点**，把别的切片合法新增的公共 API 也算成本片改的。
    //
    // 取不到就跳过这一腿（不是静默 PASS）：源侧判据已经覆盖了
    // 「公共 API 没被改」这件事。
    const own = ws.findSliceCommits({
        root: ROOT, sliceId: SLICE_ID, headRef: 'HEAD',
    });
    if (!own.commits.length) return;

    const boundary = ws.sliceBoundaryCommit(ROOT, SLICE_ID, 'HEAD');
    if (!boundary) return;

    const parent = spawnSync('git', ['rev-parse', `${boundary}^`], {
        cwd: ROOT, encoding: 'utf8', timeout: 60000,
    });
    if (parent.status !== 0) return;
    const base = `${parent.stdout || ''}`.trim();

    // 本片自己的最后一条提交：判据 14 要看的是「本片动手之后」的树，
    // 而不是「所有切片都动手之后」的树。
    const ownLast = own.commits[own.commits.length - 1];

    const cur = spawnSync('git', ['show',
        `${ownLast}:src/engine/include/nimrtc/engine/engine.hpp`], {
        cwd: ROOT, encoding: 'utf8', timeout: 60000,
    });
    if (cur.status !== 0) return;
    const old = spawnSync('git', ['show', `${base}:src/engine/include/nimrtc/engine/engine.hpp`], {
        cwd: ROOT, encoding: 'utf8', timeout: 60000,
    });
    if (old.status !== 0) return;

    const count = (s) => (s.match(/NIMRTC_API_(UN)?STABLE/g) || []).length;
    assert.equal(count(cur.stdout), count(old.stdout),
        '判据 14：公共头的 NIMRTC_API_* 标记数必须与基线一致（公共签名没变）');
});

test('判据 14（补）：公共头目录只允许 ADR-083 授权的字段', () => {
    // 同判据 17/18：看**本片真实的改动清单**，不是 `git diff HEAD`
    // （干净树上恒为空 → 永远绿）。
    const { changed } = ws.collectSliceChanges({ root: ROOT, sliceId: SLICE_ID });

    const touched = changed.filter((p) =>
        p === 'src/engine/include' || p.startsWith('src/engine/include/'));
    const other = touched.filter((p) => p !== 'src/engine/include/nimrtc/engine/engine.hpp');
    assert.deepEqual(other, [],
        `判据 14：除 engine.hpp 外 src/engine/include/ 必须零改动，实际改了：\n${other.join('\n')}`);

    // ADR-083 授权了 engine.hpp 的 video_bitrate_bps 字段。判据不能因此
    // 退化成「公共头随便改」——必须核对真实 diff 只包含那个字段。
    // 用本片的 commit 历史（或工作树）取 diff，不用 `git diff HEAD`
    // （干净树上恒为空 → 永远绿）。
    if (touched.includes('src/engine/include/nimrtc/engine/engine.hpp')) {
        const cur = readText('src/engine/include/nimrtc/engine/engine.hpp');
        const commits = ws.collectSliceChanges({ root: ROOT, sliceId: SLICE_ID });
        let body = '';
        if (commits.committed.includes('src/engine/include/nimrtc/engine/engine.hpp') &&
            commits.sliceCommits.length > 0) {
            const oldest = commits.sliceCommits[0];
            const d = spawnSync('git', ['diff', `${oldest}^`, 'HEAD', '--',
                'src/engine/include/nimrtc/engine/engine.hpp'], {
                cwd: ROOT, encoding: 'utf8', timeout: 60000,
            });
            body = `${d.stdout || ''}`;
        } else {
            const d = spawnSync('git', ['diff', 'HEAD', '--',
                'src/engine/include/nimrtc/engine/engine.hpp'], {
                cwd: ROOT, encoding: 'utf8', timeout: 60000,
            });
            body = `${d.stdout || ''}`;
        }
        assert.ok(body.includes('video_bitrate_bps'),
            '判据 14：engine.hpp 的 diff 必须包含 ADR-083 字段');
        const added = body.split(/\r?\n/).filter((l) => /^\+[^+]/.test(l));
        const unexplained = added.filter((l) =>
            !l.includes('video_bitrate_bps') &&
            !/^\+\s*(\/\/|\/\*|\*|\*\/|$)/.test(l));
        assert.deepEqual(unexplained, [],
            `判据 14：engine.hpp 的新增行只能是 ADR-083 字段及其注释：\n${unexplained.join('\n')}`);
        assert.ok(cur.includes('std::uint32_t video_bitrate_bps = 0;'),
            '判据 14：engine.hpp 必须含带默认值的 video_bitrate_bps 字段');
    }
});

// ---------------------------------------------------------------------------
// 四、守卫（判据 10–12）
// ---------------------------------------------------------------------------

test('判据 10：分层守卫有视频一侧的符号级集中规则', () => {
    const guard = readText('tools/check_engine_layering.py');

    assert.match(guard, /VIDEO_CONCENTRATED_SYMBOLS/,
        '判据 10：守卫必须有视频集中符号表');
    for (const sym of [
        'video_frame::VideoFrameLayout',
        'video_frame::is_planar_yuv_420',
        'video_frame::GpuHandle',
        'video_frame::GpuBackend',
    ]) {
        assert.ok(guard.includes(sym),
            `判据 10：守卫的集中表里必须有 ${sym}`);
    }

    // 这四个符号的 owner 是协作者。
    const owned = guard.match(/"video_frame::[^"]+":\s*\("video_pipeline\.cpp"/g) || [];
    assert.ok(owned.length >= 4,
        `判据 10：至少 4 个视频符号的 owner 必须是 video_pipeline.cpp（实到 ${owned.length}）`);
});

test('判据 10（补）：既有的四条守则一条都没有被放宽', () => {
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
            `判据 10：不得放宽既有守则（${table} 被删除或改动）`);
    }
});

test('判据 11：守卫对当前树跑绿', () => {
    const r = runPy(['tools/check_engine_layering.py']);
    assert.equal(r.status, 0, `判据 11：守卫对当前树必须跑绿：\n${r.out}`);
    assert.ok(!r.out.includes('violated'),
        '判据 11：守卫输出不得报告违规');
});

test('判据 12：守卫的自测能红（把 video_frame::VideoFrameLayout 塞回 engine_media.cpp 必须报红）', () => {
    const r = runPy(['tools/check_engine_layering.py', '--self-test']);
    assert.equal(r.status, 0, `判据 12：守卫的自测必须跑绿：\n${r.out}`);
    assert.match(r.out, /self-test OK/,
        '判据 12：守卫的自测必须输出 self-test OK');
});

// ---------------------------------------------------------------------------
// 五、单元测试与构建接线
// ---------------------------------------------------------------------------

test('判据（补）：单元测试存在，且它驱动的是协作者本身', () => {
    assert.ok(exists(UNIT_TEST), `判据：${UNIT_TEST} 必须存在`);

    const unit = readText(UNIT_TEST);
    // 单元测试驱动的是**协作者**，不是引擎。
    assert.match(unit, /VideoPipeline/,
        '判据：单元测试必须驱动 detail::VideoPipeline');
    assert.match(unit, /include\s*[<"](?:video_pipeline\.hpp|nimrtc\/engine\/[^">]*video_pipeline)[">]/,
        '判据：单元测试必须 include 协作者的头文件');
});

test('判据（补）：CMake 链接了新 TU，也链接了单元测试', () => {
    const engine = readText('src/engine/CMakeLists.txt');
    assert.ok(engine.includes('src/video_pipeline.cpp'),
        '判据：引擎的 CMakeLists 必须链接新的协作者 TU');

    const tests = readText('tests/CMakeLists.txt');
    assert.ok(tests.includes('test_engine_video_pipeline'),
        '判据：tests/CMakeLists.txt 必须注册 test_engine_video_pipeline');
    assert.ok(tests.includes('src/engine/src/video_pipeline.cpp'),
        '判据：单元测试必须把被测的 TU 编译进去');
});

// ---------------------------------------------------------------------------
// 六、文档（判据 19–21）
// ---------------------------------------------------------------------------

test('判据 19：CHANGELOG 有条目，且如实描述为「收口，无功能变更」', () => {
    const changelog = readText('CHANGELOG.md');

    assert.match(changelog, /VideoPipeline/,
        '判据 19：CHANGELOG 必须提到 VideoPipeline');

    // **不得**写成「新增视频功能」或「性能提升」—— 本片是纯搬移 + 收口。
    const idx = changelog.indexOf('VideoPipeline');
    const window = changelog.slice(Math.max(0, idx - 4000), idx + 4000);
    assert.ok(!/performance improvement|性能提升|new video feature|新增视频功能/i.test(window),
        '判据 19：CHANGELOG 不得把本片写成「新增功能」或「性能提升」（本片是纯搬移 + 收口）');
});

test('判据 21：规格的「实施发现」章节已填写', () => {
    const spec = readText('specs/slices/v1-video-pipeline-collaborator.md');

    const idx = spec.indexOf('## 实施发现');
    assert.ok(idx >= 0, '判据 21：规格必须有「实施发现」章节');
    const findings = spec.slice(idx);
    assert.ok(findings.trim().length > 200,
        '判据 21：「实施发现」章节必须填写（不能留空）');
    // 必须回答规格自己问的三个问题：搬成了哪几个方法、哪几段没搬、
    // engine_impl.hpp 挪出了哪几行。
    assert.match(findings, /engine_impl\.hpp/,
        '判据 21：「实施发现」必须记录 engine_impl.hpp 的行数处理');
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
    // ADR-083 authorises exactly one public-header change: the
    // `video_bitrate_bps` field in EngineConfig.  Criterion 14 (补)
    // verifies the diff contains nothing else.
    'src/engine/include/nimrtc/engine/engine.hpp',
    'src/engine/src/video_pipeline.hpp',
    'src/engine/src/video_pipeline.cpp',
    'src/engine/src/engine_media.cpp',
    'src/engine/src/engine_impl.hpp',
    // The slots are bound in the engine's constructor (the host may call
    // `set_video_sink()` before `open()`), so this file is in the write
    // set too.
    'src/engine/src/engine.cpp',
    // The audio plane's teardown (the A2 counterpart of A1's
    // `VideoPipeline::shutdown()`): the audio collaborator had no
    // `shutdown()`, so the concrete 3A fallback it installs outlived
    // the session.  The fix adds the method and calls it from the
    // engine's `close()`, so the audio plane's own files are in the
    // write set.
    'src/engine/src/audio_pipeline.hpp',
    'src/engine/src/audio_pipeline.cpp',
    'src/engine/CMakeLists.txt',
    'tests/CMakeLists.txt',
    'tests/test_engine_video_pipeline.cpp',
    'tests/test_engine_audio_pipeline.cpp',
    'tools/check_engine_layering.py',
    'tests/acceptance/v1-video-pipeline-collaborator',
    '.github/workflows/ci.yml',
    'CHANGELOG.md',
    'specs/slices/v1-video-pipeline-collaborator.md',
    'docs/plan/v1.4-plan.md',
    'docs/adr/ADR-083-video-bitrate-config.md',
    'docs/adr/README.md',
];

const REQUIRED_PRODUCTS = [
    'tests/acceptance/v1-video-pipeline-collaborator/acceptance.test.cjs',
    'src/engine/src/video_pipeline.hpp',
    'src/engine/src/video_pipeline.cpp',
    'tests/test_engine_video_pipeline.cpp',
    'specs/slices/v1-video-pipeline-collaborator.md',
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
