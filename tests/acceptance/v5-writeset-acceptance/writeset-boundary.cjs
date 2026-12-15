// 写集边界判据（共享实现）—— 切片 v5-writeset-acceptance
//
// 四个验收套件（v1-video-processing / v2-ai-decision / v4-ai-teammate /
// v4-voice-agent）的写集边界断言都调用本模块，保证四处共用同一份判据，
// 不会各自实现导致漂移（漂移的方向恰好是「漏掉一条路径」）。
//
// 判据要回答的问题：「本片 agent 改了什么」。答案有三个来源，并起来判：
//
//   1. 工作区未提交差异（`git diff HEAD --name-only`，含暂存区）
//      覆盖 agent 正在干活时、还没提交的那部分改动；
//   2. 本片自己的提交（提交历史里带 `Refs-Slice: <id>` trailer 或
//      `feat(<id>): slice approved` 标题的提交，逐个算
//      `git diff --name-only <commit>^..<commit>`）
//      覆盖切片已提交、签收之前的产物；
//      **只算签收边界之内**的提交 —— 签收之后的事务性提交（误带
//      `Refs-Slice: <id>` trailer 的 `docs(plan): ...` 提交）不再算进
//      本片的工作（ADR-076）；
//   3. 未跟踪文件（`git ls-files --others --exclude-standard`）
//      覆盖 agent 新建还没 add 的文件。
//
// ── 但「产物在不在」用**另一个形态**判 ────────────────────────────
//
// 上面三个来源回答的是「本片改了哪些文件」（**越界检查**用这个）。
// 而「本片该有的产物在不在」用的是**状态**判据：
// `git ls-files` —— 产物在树上就在树上（**产物检查**用这个）。
//
// 为什么产物检查不能也用改动清单：
// 改动清单的来源 2 依赖提交历史 —— 切片被 squash 合并进主干后
// （PR #91 那种），主干历史里没有 `feat(<id>): slice approved` 提交
// → 认不出本片 → 来源 2 为空 → 产物检查**全部落空**
// → **干净已提交树上必红**。
//
// 而本片规格的验收标准 1 要求的恰恰是「干净已提交树上全部通过」——
// 也就是说只用改动清单的实现**做不到规格要求的那一条**
// （实测：v5 worktree 里四个套件的 missing 是 1/3/3/4，ok 全 false）。
//
// 「产物在树上」是状态判据：合并策略（squash / rebase / merge commit）
// 都不影响它 —— 主干上的干净树与 worktree 里的进行中状态**判定一致**
// （规格验收标准 2 要的也是这个）。
//
// 基点（baseCommit）的约定：优先取本片记录里的 `baseCommit`；本片记录不可得
// 时（本仓库没有 M1-M4 的记录），按 `feat(<id>): slice approved` 提交的父提交
// 推导 —— 该提交就是本片签收的产物，其父提交即本片开始时的树。
//
// 基点只影响**越界检查**的改动清单范围；产物检查不依赖基点。
'use strict';

const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const path = require('node:path');
const own = require('./writeset-ownership.cjs');

// ---------------------------------------------------------------------------
// 写集定义（来自各片规格的「范围」，与现状验收的允许清单一致）
// ---------------------------------------------------------------------------
const WRITE_SETS = {
    'v1-video-processing': {
        allow: [
            'src/modules/video_source',                 // 视频源模块（hpp/cpp）
            'specs/slices/v1-video-processing.md',      // 本片规格
            'specs/slices/v5-writeset-acceptance.md',   // 本片新规格（共存工件）
            'tests/acceptance',                         // 验收目录（含各片验收）
            'src/third_party/msquic',                   // 会话前已存在的子模块脏状态
        ],
        required: [
            'src/modules/video_source/include/nimrtc/video_source/video_source.hpp',
        ],
    },
    'v2-ai-decision': {
        allow: [
            'examples/CMakeLists.txt',                  // 登记 demo-agent-realtime 子目录
            'examples/demo-agent-realtime',             // fork 出的实时 AI 决策示例
            'specs/slices/v2-ai-decision.md',           // 本片规格
            'specs/slices/v5-writeset-acceptance.md',   // 本片新规格（共存工件）
            'tests/acceptance',
            'src/third_party/msquic',                   // 会话前已存在的子模块脏状态
        ],
        required: [
            'examples/CMakeLists.txt',
            'examples/demo-agent-realtime/ai_decision.hpp',
            'examples/demo-agent-realtime/demo-agent-realtime.cpp',
        ],
    },
    'v4-ai-teammate': {
        allow: [
            'examples/demo-agent-realtime',             // 本地小模型 AI 队友
            'specs/slices/v4-ai-teammate.md',           // 本片规格
            'specs/slices/v5-writeset-acceptance.md',   // 本片新规格（共存工件）
            'tests/acceptance',
        ],
        required: [
            'examples/demo-agent-realtime/CMakeLists.txt',
            'examples/demo-agent-realtime/ai_teammate.hpp',
            'examples/demo-agent-realtime/demo-agent-teammate.cpp',
        ],
    },
    'v4-voice-agent': {
        allow: [
            'examples/demo-agent-realtime',             // 语音 Agent 链路
            'src/modules/opus/include/nimrtc/opus/opus.hpp', // Opus int16 编码路径
            'src/modules/opus/src/opus.cpp',
            'specs/slices/v4-voice-agent.md',           // 本片规格
            'specs/slices/v5-writeset-acceptance.md',   // 本片新规格（共存工件）
            'tests/acceptance',
        ],
        required: [
            'examples/demo-agent-realtime/voice_agent.hpp',
            'examples/demo-agent-realtime/demo-agent-realtime.cpp',
            'src/modules/opus/include/nimrtc/opus/opus.hpp',
            'src/modules/opus/src/opus.cpp',
        ],
    },
    'v5-writeset-acceptance': {
        allow: [
            'tests/acceptance/v1-video-processing/acceptance.test.cjs',
            'tests/acceptance/v2-ai-decision/acceptance.test.cjs',
            'tests/acceptance/v4-ai-teammate/acceptance.test.cjs',
            'tests/acceptance/v4-voice-agent/acceptance.test.cjs',
            'tests/acceptance/v5-writeset-acceptance',  // 本片验收目录（含共享判据）
            'specs/slices/v5-writeset-acceptance.md',   // 本片规格
        ],
        required: [
            'tests/acceptance/v5-writeset-acceptance/acceptance.test.cjs',
            'tests/acceptance/v5-writeset-acceptance/writeset-boundary.cjs',
        ],
    },
};

// ---------------------------------------------------------------------------
// 低层 git 帮助函数
// ---------------------------------------------------------------------------
function runGit(root, args) {
    const r = spawnSync('git', args, { cwd: root, encoding: 'utf8' });
    if (r.status !== 0) {
        const err = (r.stderr || r.stdout || '').trim();
        throw new Error(`git ${args.join(' ')} 失败（exit=${r.status}）：${err}`);
    }
    return (r.stdout || '').split(/\r?\n/).filter(Boolean);
}

function gitLogRecords(root, args) {
    // `git log --format=%H%x00%B%x00%x00`：每条记录输出 hash NUL body NUL NUL 换行。
    const r = spawnSync('git',
        ['log', '--format=%H%x00%B%x00%x00', ...args],
        { cwd: root, encoding: 'utf8' });
    if (r.status !== 0) {
        const err = (r.stderr || r.stdout || '').trim();
        throw new Error(`git log ${args.join(' ')} 失败（exit=${r.status}）：${err}`);
    }
    const parts = r.stdout.split('\x00');
    const records = [];
    for (let i = 0; i + 2 < parts.length; i += 3) {
        const hash = (parts[i] || '').trim();
        if (!hash) continue;
        records.push({ hash, body: parts[i + 1] || '' });
    }
    return records;
}

/**
 * 一条提交带的 `Refs-Slice:` trailer 集合（去重、去空白）。
 *
 * @param {string} body 提交正文
 * @returns {string[]} trailer 里提到的切片 id
 */
function sliceTrailerIds(body) {
    const ids = [];
    for (const m of (body || '').matchAll(/^Refs-Slice:\s*(.+)$/gm)) {
        const id = m[1].trim();
        if (id) ids.push(id);
    }
    return [...new Set(ids)];
}

/**
 * 列出仓库里**有规格文件**的切片 id —— 归属索引的来源。
 *
 * 规格是「本片改哪些地方」的**权威声明**（写集判据与它同一口径），
 * 所以归属判据从规格的「范围」小节解析，而不是另维护一份清单。
 *
 * ## 切片 id 与验收目录名不一定同名
 *
 * 归属索引要覆盖**所有**有规格的切片，不只是「验收目录名 == 规格名」
 * 的那批。Track R 就是反例：
 *
 *   | 规格 | 验收目录 | 版本计划里的 id |
 *   |---|---|---|
 *   | `r4-simulcast-negotiation.md` | `v1-4x-r4-simulcast/` | `r4-simulcast-negotiation` |
 *   | `r1-redundancy-seam.md` | `v1-4x-r1-redundancy/` | `r1-redundancy-seam` |
 *
 * 只按「目录名 == 规格名」取，Track R 的 9 个切片**一个都进不了索引**
 * —— 而它们的规格里写着 `src/modules/sdp/**`、`src/modules/redundancy/**`
 * 这些写集。于是那些路径成了「无人认领」，照旧计入**每一个**切片。
 *
 * ## 三条来源并起来
 *
 *   1. 验收目录名 == 规格名（绝大多数切片）；
 *   2. `versions/plan-*.json` 里的 slice id（带 `specPath` 的）；
 *   3. 规格正文里**点名了某个验收目录**的那一片 —— 兜底。
 *
 * ## 为什么第 3 条不能扫「所有规格文件」
 *
 * 仓库里有一批 **v0 基线片**（`v0-src-modules` / `v0-tests` / `v0-tools`
 * …），它们的「范围」是**兜底的通配**：
 *
 *   - `v0-src-modules.md` —— 整个 `src/modules` 树
 *   - `v0-tests.md` —— 整个 `tests` 树
 *   - `v0-tools.md` —— 整个 `tools` 树
 *
 * 它们的验收标准只有一句「现有代码不变」，是**基线快照**，不是在做
 * 活的切片。把它们放进索引，它们会认领**整个仓库** —— 于是归属过滤
 * 变成「什么都不算越界」，判据被彻底掏空。
 *
 * 所以第 3 条只在「规格正文点名了某个验收目录」时才收 —— 那说明这片
 * **真的在做**（它在跑验收）。v0 基线片没有验收目录，也不点名任何
 * 目录，自然被排除。
 *
 * 三者都取**并集**：多认一个切片只是多一个认领者，不会把真越界放过
 * （归属过滤只剔「明确属于别片」的文件）。
 *
 * @param {string} root 仓库根目录
 * @returns {string[]} 切片 id（已排序）
 */
function sliceIdsWithSpecs(root) {
    const acceptanceDir = path.join(root, 'tests', 'acceptance');
    const specDir = path.join(root, 'specs', 'slices');
    if (!fs.existsSync(specDir)) return [];

    const out = new Set();

    // 来源 1：验收目录名 == 规格名。
    if (fs.existsSync(acceptanceDir)) {
        for (const name of fs.readdirSync(acceptanceDir)) {
            if (!fs.existsSync(path.join(acceptanceDir, name, 'acceptance.test.cjs'))) continue;
            if (!fs.existsSync(path.join(specDir, `${name}.md`))) continue;
            out.add(name);
        }
    }

    // 来源 2：版本计划里的 slice id（带 specPath 的）。
    const versionsDir = path.join(root, 'versions');
    if (fs.existsSync(versionsDir)) {
        for (const name of fs.readdirSync(versionsDir)) {
            if (!/^plan-.*\.json$/.test(name)) continue;
            let plan;
            try {
                plan = JSON.parse(fs.readFileSync(path.join(versionsDir, name), 'utf8'));
            } catch {
                continue;
            }
            for (const version of plan.versions || []) {
                for (const slice of version.slices || []) {
                    if (!slice || !slice.id) continue;
                    const specPath = slice.specPath || `specs/slices/${slice.id}.md`;
                    if (fs.existsSync(path.join(root, specPath))) out.add(slice.id);
                }
            }
        }
    }

    // 来源 3：规格正文里点名了某个验收目录的那一片 —— 兜底。
    //
    // 只收「点了验收目录」的：v0 基线片（`v0-src-modules` / `v0-tests` /
    // `v0-tools` …）的「范围」是兜底通配（`src/modules/**` / `tests/**` /
    // `tools/**`），收进来等于认领整个仓库，判据就被掏空了。
    for (const name of fs.readdirSync(specDir)) {
        if (!name.endsWith('.md')) continue;
        const specPath = path.join(specDir, name);
        let text;
        try {
            text = fs.readFileSync(specPath, 'utf8');
        } catch {
            continue;
        }
        const id = name.replace(/\.md$/, '');
        // 规格自己的标题（`# Slice: <id>`）—— 标题可能与文件名不同。
        const title = /^#\s*Slice:\s*(\S+)\s*$/m.exec(text);
        const sliceId = title ? title[1] : id;
        // 正文里点名了哪个验收目录？
        const dirs = new Set();
        for (const m of text.matchAll(/tests\/acceptance\/([A-Za-z0-9._-]+)/g)) {
            dirs.add(m[1]);
        }
        for (const d of dirs) {
            if (fs.existsSync(path.join(acceptanceDir, d, 'acceptance.test.cjs'))) {
                out.add(sliceId);
                break;
            }
        }
    }

    // 来源 4：独立规格（无验收目录、未进版本计划）里点名了具体文件的
    // 那一片 —— 兜底。只收 Scope 里含具体文件路径（带后缀、无通配）的：
    // 基线通配型规格（`src/**` / `tools/**` 这类）不收，收进来等于认领
    // 整个目录、判据被掏空；具体文件认领则是规格本意。
    //
    // **v0 基线片整类排除。** 它们的「范围」是**历史快照**：`v0-*` 描述
    // 的是仓库当初长什么样，不是「现在这片在动这些文件」。收进索引的
    // 后果比通配型更隐蔽 —— 它认领的是**具体**文件
    // （`v0-15-0-web-transport-product-route` 认领
    // `src/engine/include/nimrtc/engine/engine.hpp`、`src/web_transport/`
    // 等），那些路径至今仍在演进。于是**任何**活跃切片改这些文件，都被
    // 判成「明确属于 v0-15-0」→ 从改动清单里剔掉 → 真越界被静默放过。
    // 这正是规格 §「但索引不能收所有规格」要防的「判据被掏空」，
    // 只是发生在一个**看起来无害**的单独规格上。
    //
    // 判据用 `v0-` 前缀而不是「标题里有没有 v0」：文档本身就以
    // `# Slice: v0.15.0-...` 自报基线身份，前缀是作者写下的分类，
    // 不是我们从路径形状猜出来的。
    for (const name of fs.readdirSync(specDir)) {
        if (!name.endsWith('.md')) continue;
        const id = name.replace(/\.md$/, '');
        if (/^v0[-.]/i.test(id)) continue;   // 基线快照，不是在做的活切片
        if (out.has(id)) continue;
        let paths = null;
        try { paths = own.specScopePaths(root, id); } catch { paths = null; }
        if (paths && paths.some((p) => !p.includes('*') && /\.[A-Za-z0-9]+$/.test(p))) {
            out.add(id);
        }
    }

    return [...out].sort();
}

/**
 * 一条提交是不是「**汇总提交**」—— 一条提交同时带了**两个以上**不同切片的
 * `Refs-Slice:` trailer。
 *
 * ## 为什么需要这条
 *
 * 一次把整条版本线收敛进主干的提交（squash / 汇总提交）会把**所有**被收敛
 * 切片的 trailer 堆进一条提交里（本仓库的 v1.4 收敛提交带了 22 个不同的
 * `Refs-Slice:` id）。那条提交的正文里还有每个切片的 `feat(<id>): slice
 * approved` 标题（带 `* ` 前缀）。
 *
 * 如果把它当成本片的提交，它的 `git diff --name-only <commit>^..<commit>`
 * 就是**整条版本线的全部改动** —— 本片写集外的文件全被算进来 → 判据报
 * 假越界；而它的正文里的 `feat(<id>): slice approved` 行又会让边界阶梯
 * 落在**这条汇总提交**上，而不是本片真正的签收提交。
 *
 * 判断「汇总」用**trailer 个数**而不是标题形状：标题形状在 squash 时会变
 * （GitHub 生成的标题是 `feat(v1.4): ...`），而 trailer 是每片自己的标记，
 * 一条提交带了两个以上不同切片的 trailer 就说明它是汇总提交。
 *
 * 真正的切片提交只带**一个** trailer —— 本仓库历史上**没有**任何一条提交
 * 带两个以上不同的 `Refs-Slice:` id（实测：除汇总提交外为 0）。
 *
 * @param {string} body 提交正文
 * @returns {boolean} true = 汇总提交（不算任何单一片的工作）
 */
function isAggregateCommit(body) {
    return sliceTrailerIds(body).length > 1;
}

function escapeRegExp(s) {
    return s.replace(/[.*+?^${}()|[\]\\]/g, '\\$&');
}

// ---------------------------------------------------------------------------
// 提交历史标记：本片自己的提交
// ---------------------------------------------------------------------------
/** 一条提交是否是本片的（带 Refs-Slice trailer 或 feat(<id>): slice approved 标题）。 */
function isSliceMarker(body, sliceId) {
    // 汇总提交（一次收敛多条切片的提交）不算任何单一片的工作 ——
    // 它的改动是整条版本线的，不是本片的。见 isAggregateCommit。
    if (isAggregateCommit(body)) return false;
    const subject = (body || '').split('\n', 1)[0].trim();
    if (subject === `feat(${sliceId}): slice approved`) return true;
    const trailerRe = new RegExp(
        `^Refs-Slice:\\s*${escapeRegExp(sliceId)}\\s*$`, 'm');
    return trailerRe.test(body || '');
}

/** 按标题惯例找本片的签收提交 `feat(<id>): slice approved`。 */
function findSliceApprovedCommit(root, sliceId, headRef) {
    const subject = `feat(${sliceId}): slice approved`;
    // --grep 先按主题行窄化，避免全历史逐条输出完整正文。
    const records = gitLogRecords(root,
        [headRef, '--grep', subject, '--fixed-strings']);
    for (const rec of records) {
        const s = (rec.body || '').split('\n', 1)[0].trim();
        if (s === subject) return rec.hash;
    }
    return null;
}

/** 找本片自己的提交：范围 <base>..<head> 里带 marker 的提交。 */
function findSliceCommits({ root, sliceId, baseCommit, headRef }) {
    let base = baseCommit || null;
    if (!base) {
        const feat = findSliceApprovedCommit(root, sliceId, headRef);
        if (feat) {
            const parent = runGit(root, ['rev-parse', `${feat}^`]);
            if (parent[0]) base = parent[0];
        }
    }
    const rangeArgs = base ? [`${base}..${headRef}`] : [headRef];
    // --grep 按「签收标题 或 Refs-Slice trailer」两个字面量窄化，再精确复核。
    const grepArgs = [
        '--grep', `feat(${sliceId}): slice approved`, '--fixed-strings',
        '--grep', `Refs-Slice: ${sliceId}`, '--fixed-strings',
    ];
    return {
        base,
        commits: gitLogRecords(root, [...rangeArgs, ...grepArgs])
            .filter(rec => isSliceMarker(rec.body, sliceId))
            .map(rec => rec.hash),
    };
}

// ---------------------------------------------------------------------------
// 签收边界：本片的提交算到哪儿为止（ADR-076）
// ---------------------------------------------------------------------------
/**
 * 算本片的「签收边界」提交。边界（含）及其全部祖先算本片的工作；边界**之后**
 * 的提交（签收之后的事务性提交，如 `docs(plan): X is signed`）不算。
 *
 * fallback 阶梯（一步找不到就落下一步；四步都找不到 → null，退回当前行为，
 * 不判红）：
 *   1. `Merge slice <id>` 合并提交（最常见：切片以 merge commit 进主干）；
 *   2. `feat(<id>): slice approved` 签收提交；
 *   3. 最早的 `feat(<id>): ...` 提交（迭代开发的起点锚点 —— 边界应包含
 *      全部工作，不该切在途中）；
 *   4. **最新的**带 `Refs-Slice: <id>` trailer 的**工作**提交（阶梯 3 找不到时）。
 *
 * 阶梯 4 为什么存在 —— 阶梯 1-3 都要求提交**标题**里有 slice id。
 * 但有一类提交只把 slice id 放在 `Refs-Slice:` trailer 里，标题写的是
 * 模块名：`feat(engine): move the video plane into a single VideoPipeline
 * collaborator`（A1）、`feat(srtp): SM4-GCM SRTP 后端`（A6+A7）、
 * `fix(dtls): ...`（A8a）。这类提交的标题是 `feat(<模块>): ...`，
 * **不是** `feat(<slice id>): ...` —— 阶梯 3 的 `startsWith` 匹配不上，
 * 于是边界为 null，ADR-076 的边界过滤被整条绕过：签收**之后**的事务性
 * 提交（`docs(plan): ... is signed`）于是被算成本片的工作 → 假越界。
 *
 * 阶梯 4 的两个限制（缺一不可）：
 *   - 排除**汇总提交**（`isAggregateCommit`）—— 那是整条版本线的收敛提交，
 *     不是单一片的工作；
 *   - 排除 `docs(...)` 标题的事务性提交 —— 那些正是「签收之后的事务」，
 *     把它们当边界等于没过滤。
 * 剩下的最新一条带 trailer 的提交，就是本片签收前最后一次动手 —— 它的
 * 祖先集合恰好覆盖本片的全部工作，且不包含签收之后的事务性提交。
 *
 * 为什么取**最新**而不是「最早」：阶梯 3 取最早是因为 `feat(<id>):` 提交
 * 是迭代开发的**一串**，最早的才是起点锚点。阶梯 4 面对的是另一类 ——
 * 一串带同一个 trailer 的提交里，**最新的**那条才是「工作结束、签收开始」
 * 的位置；取最早会把后续的收口提交（`fix(engine): ...`）也算成本片的工作。
 *
 * 为什么不用「具体路径白名单」：白名单要维护「哪些文件是事务性文档」，
 * 新来一个事务性提交照样误伤。边界只看提交时序与标题约定，不需要知道
 * 任何具体路径。
 *
 * @param {string} root      仓库根目录
 * @param {string} sliceId   切片 id，如 'v1-sdk-sample'
 * @param {string} headRef   搜索终点 ref，默认 HEAD（只认 headRef 可达的提交）
 * @returns {string|null} 边界 commit 的 hash；找不到 → null
 */
function sliceBoundaryCommit(root, sliceId, headRef = 'HEAD') {
    // 阶梯 1：合并提交（`git log` 新→旧，`-1` 取最近的匹配）。
    const merge = gitLogRecords(root, [headRef, '--grep', `Merge slice ${sliceId}`,
        '--fixed-strings', '-1']);
    if (merge.length) return merge[0].hash;
    // 阶梯 2：签收提交。
    //
    // `--grep` 匹配的是**整条正文**，所以一条汇总提交（一次收敛多条切片的
    // 提交，正文里堆了每个切片的 `feat(<id>): slice approved` 行）也会被
    // 命中 —— 但那条提交**不是**本片的签收提交，它的改动是整条版本线的。
    // 所以阶梯 2/3 都要求**标题行**就是本片的签收标题，且排除汇总提交。
    const approved = gitLogRecords(root, [headRef, '--grep',
        `feat(${sliceId}): slice approved`, '--fixed-strings', '-1']);
    for (const rec of approved) {
        const s = (rec.body || '').split('\n', 1)[0].trim();
        if (s !== `feat(${sliceId}): slice approved`) continue;
        if (isAggregateCommit(rec.body)) continue;
        return rec.hash;
    }
    // 阶梯 3：最早的 feat(<id>): ... 提交（git log 是新→旧，最后一条最早）。
    const feats = gitLogRecords(root, [headRef, '--grep', `feat(${sliceId}):`,
        '--fixed-strings']);
    const own = feats.filter(rec => {
        if (isAggregateCommit(rec.body)) return false;
        const s = (rec.body || '').split('\n', 1)[0].trim();
        return s.startsWith(`feat(${sliceId}):`);
    });
    if (own.length) return own[own.length - 1].hash;
    // 阶梯 4：最新的带 trailer 的**工作**提交。
    //
    // 阶梯 1-3 都在**标题**里找 slice id；有一类提交只把 slice id 放进
    // `Refs-Slice:` trailer，标题写的是模块名（`feat(engine): ...`、
    // `feat(srtp): ...`、`fix(dtls): ...`）。阶梯 3 的标题匹配认不出它们，
    // 边界于是为 null，ADR-076 的过滤被整条绕过 —— 签收之后的事务性提交
    // 被算成本片的工作 → 假越界（A1 在 CI 上就是这么红的）。
    //
    // 两个限制缺一不可：
    //   - 排除汇总提交（整条版本线的收敛提交，不是单一片的工作）；
    //   - 排除 `docs(...)` 标题的事务性提交（那正是要被过滤掉的东西）。
    const trailer = gitLogRecords(root, [headRef, '--grep',
        `Refs-Slice: ${sliceId}`, '--fixed-strings']);
    for (const rec of trailer) {
        if (isAggregateCommit(rec.body)) continue;
        const s = (rec.body || '').split('\n', 1)[0].trim();
        if (/^docs\(/i.test(s)) continue;
        return rec.hash;
    }
    return null;
}

/**
 * 边界提交的祖先集合（**含边界本身**）。
 *
 * `git rev-list <commit>` 一次 git 进程返回 commit 可达的全部提交 ——
 * 与「逐提交走父链」（`git log -1 --format=%P`）的集合相同（同一个 commit
 * graph），但只需一次进程启动：父链遍历在**一次** git log 之后就是纯内存
 * 集合判定（ADR-076）。
 *
 * @param {string} root    仓库根目录
 * @param {string} commit  边界 commit 的 hash
 * @returns {Set<string>} 祖先 hash 集合（含边界本身）
 */
function sliceAncestors(root, commit) {
    return new Set(runGit(root, ['rev-list', commit]));
}

// ---------------------------------------------------------------------------
// 三源并集：本片 agent 改了什么
// ---------------------------------------------------------------------------
/**
 * 收集「本片 agent 改了什么」的文件清单，三个来源并集：
 *   工作区未提交差异 ∪ 本片自己的提交差异 ∪ 未跟踪文件。
 *
 * 来源 2 只算**签收边界之内**的提交（ADR-076）：签收之后的事务性提交
 * （误带 `Refs-Slice: <id>` trailer 的 `docs(plan): ...` 提交）不再算进
 * 本片的工作。边界找不到 → 退回当前行为（不过滤，不更差）。
 *
 * 来源 1（工作区差异）与来源 3（未跟踪文件）天然是「当前会话」的，
 * 不属于任何历史提交，不受边界过滤。
 *
 * @param {object} opts
 * @param {string} opts.root      仓库根目录
 * @param {string} opts.sliceId   切片 id，如 'v1-video-processing'
 * @param {string|null} opts.baseCommit 基点 commit（本片记录的 baseCommit；缺省按
 *                                    feat(<id>): slice approved 提交的父提交推导）
 * @param {string}   opts.headRef 终点 ref，默认 HEAD
 * @param {string[]} [opts.ownAllow] 本片自己的 allow 清单。给了它，本片的
 *        文件就**永远**算本片的（不被兄弟片抢走）—— 归属过滤因此
 *        **不放宽**本片自己的越界检查。
 * @returns {{ changed: string[], sliceCommits: string[], boundary: string|null,
 *             base: string|null, committed: string[], workingTree: string[],
 *             untracked: string[] }}
 */
function collectSliceChanges({ root, sliceId, baseCommit = null, headRef = 'HEAD', ownAllow = null }) {
    // 来源 2：本片自己的提交 → 先按签收边界过滤，再逐提交算差异。
    const { base, commits } = findSliceCommits({ root, sliceId, baseCommit, headRef });
    const boundary = sliceBoundaryCommit(root, sliceId, headRef);
    const ancestors = boundary ? sliceAncestors(root, boundary) : null;
    const ownCommits = ancestors ? commits.filter((c) => ancestors.has(c)) : commits;

    const committed = new Set();
    for (const c of ownCommits) {
        for (const p of runGit(root, ['diff', '--name-only', `${c}^`, c])) {
            committed.add(p);
        }
    }

    // 来源 1：工作区未提交差异（`git diff HEAD` 覆盖暂存 + 未暂存）。
    const workingTree = new Set(runGit(root, ['diff', 'HEAD', '--name-only']));

    // 来源 3：未跟踪文件。
    const untracked = new Set(
        runGit(root, ['ls-files', '--others', '--exclude-standard']));

    // **子模块的脏标记不是本仓库的改动。**
    //
    // 一个子模块在索引里是一条 gitlink（mode 160000），指向另一个仓库的
    // commit。本树的 gmssl 子模块带着 NimRTC 本地补丁
    // （`src/third_party/gmssl/patches/`，由 `tools/apply_gmssl_patches.py`
    // 在配置期打进子模块的工作区），所以 `git diff HEAD` 会把它报成脏，
    // 路径 `src/third_party/gmssl/src` 就落进了变更集。
    //
    // 但它指向的不是本仓库的源码：那三个文件在子模块自己的仓库里。把它
    // 当成本片的改动，等于让**每一个**切片都因为一件与它无关的事而红。
    //
    // 豁免的判据是「这条路径在索引里是不是 gitlink」，不是「它在不在
    // src/third_party/ 下面」：后者太宽，会把真正落在
    // `src/third_party/` 下的本仓库源码改动一起放过去；而前者只放过
    // 真正的子模块指针。真的改了本仓库 `src/third_party/` 下的文件，
    // 它不是 gitlink，路径照旧出现在变更集里，照旧会失败。
    const submodulePaths = new Set(runGit(root,
        ['ls-files', '--stage', '--', 'src/third_party/'])
        .map((line) => {
            // `ls-files --stage` 的行形如
            // `160000 <sha> 0\t<path>`。
            const tab = line.indexOf('\t');
            if (tab < 0) return null;
            const meta = line.slice(0, tab).split(/\s+/);
            return meta[0] === '160000' ? line.slice(tab + 1) : null;
        })
        .filter(Boolean));

    const isSubmoduleLink = (p) => submodulePaths.has(p);

    // ── 归属过滤：别片的改动不是本片的改动 ─────────────────────────
    //
    // 来源 1（工作区差异）与来源 3（未跟踪文件）读的是**整个仓库的工作区**。
    // 第二个 agent 在同一个工作区里干活时，它未提交的文件会落进**每一个**
    // 切片的改动清单 → 落在写集外 → **越界** → 假红。
    //
    // 归属判据把「明确属于别的片」的文件从本片的清单里剔掉。**只有**明确
    // 属于别的片、且本片没认领的文件才剔；没人认领的文件**照旧计入**
    // —— 真越界必须继续被拦下（越界检查的强度不变）。
    //
    // 详见 `writeset-ownership.cjs` 的注释。
    const ownership = own.buildOwnershipIndex(root, sliceIdsWithSpecs(root));
    // 版本计划文件不在任何切片的 `writes` 里 —— 单独认领（按「哪一片的
    // 条目变了」判）。少了这一步，计划文件就是「无人认领」→ 照旧计入
    // **每一个**切片 → 每个切片都因它判红。
    own.claimPlanFiles(root, ownership);
    const sessionFiles = [...new Set([...workingTree, ...untracked])]
        .filter((p) => !isSubmoduleLink(p));
    const attributed = own.attributeToSlice(sessionFiles, sliceId, ownership, ownAllow);

    const changed = [...new Set([...committed, ...attributed.kept])]
        .filter((p) => !isSubmoduleLink(p))
        .sort();
    return {
        changed,
        sliceCommits: [...ownCommits],
        boundary,
        base,
        committed: [...committed].filter((p) => !isSubmoduleLink(p)).sort(),
        workingTree: attributed.kept.filter((p) => workingTree.has(p)).sort(),
        untracked: attributed.kept.filter((p) => untracked.has(p)).sort(),
    };
}

// ---------------------------------------------------------------------------
// 写集边界判定
// ---------------------------------------------------------------------------
function isAllowed(p, allow) {
    return allow.some(a => p === a || p.startsWith(`${a}/`));
}

/**
 * 纯写集检查（不碰 git）：changed 里的路径必须都在 allow 内（越界 → violations），
 * required 里的路径必须出现在 changed 里（缺 → missing）。
 *
 * @param {string[]} required 本片必须有的产物
 * @param {string[]} [present] 已知「在树上」的路径（状态判据，ADR-075）。
 *   给了它 → required 判成「present 里有」（与提交历史无关）。
 *   不给 → 回退到「changed 里有」（历史判据，仅供纯函数单测用）。
 * @returns {{ ok: boolean, violations: string[], missing: string[] }}
 */
function evaluateChanged({ changed, allow, required = [], present = null }) {
    const violations = changed.filter(p => !isAllowed(p, allow));
    const presentSet = present === null ? null : new Set(present);
    const missing = required.filter(p =>
        presentSet === null ? !changed.includes(p) : !presentSet.has(p),
    );
    return {
        ok: violations.length === 0 && missing.length === 0,
        violations,
        missing,
    };
}

/**
 * 「产物在树上」—— 状态判据，不依赖提交历史（ADR-075）。
 *
 * 判据：`git ls-files -- <path>` 能列出该路径 → 它是**已追踪**的文件，
 * 也就是「产物确实在树上」。
 *
 * ── 为什么不能从「本片的改动清单」里找 required ──────────────────
 *
 * 原来的实现把 required 判成「required 出现在 changed 里」。
 * changed 的三个来源里，**两个依赖提交历史**（本片的提交、基点推导）。
 * 于是：
 *
 *   切片被 squash 合并进主干（PR #91 那种）→ 提交历史里没有
 *   `feat(<id>): slice approved` 提交 → 认不出本片的提交
 *   → changed 的来源 2 是空的 → required 全部落空
 *   → **干净已提交树上必红**。
 *
 * 而本片规格的验收标准 1 要求的恰恰是「**干净已提交树上全部通过**」。
 * 也就是说原来的实现**做不到规格要求的那一条**（实测：v5 worktree 里
 * 四个套件的 missing 分别为 1 / 3 / 3 / 4，ok 全是 false）。
 *
 * 「产物在树上」是**状态**判据：合并策略（squash / rebase / merge commit）
 * 都不影响它 —— 文件在树上就在树上。这是 ADR-075 的形态。
 *
 * 顺带解决的另一个问题：required 判成「在树上」之后，
 * 判据就**不再依赖基点**，也就不会因为基点算错而误报。
 *
 * @param {string} root 仓库根目录
 * @param {string[]} paths 要查的路径
 * @returns {string[]} 已在树上的路径
 */
function trackedOnTree(root, paths) {
    if (!paths.length) return [];
    const out = runGit(root, ['ls-files', '--', ...paths]);
    const set = new Set(out);
    return paths.filter(p => set.has(p));
}

/**
 * 判写集边界：所有收集到的改动必须在写集内（越界 → violations），
 * 且写集内的必要产物必须**在树上**（缺 → missing）。
 *
 * 第 2 条是状态判据（ADR-075）：`git ls-files` 认得出就是「在树上」。
 * 它与提交历史无关 —— 合并策略（squash / rebase / merge commit）
 * 都不影响判定，主干上的干净树与 worktree 里的进行中状态**判定一致**。
 *
 * @returns {{ ok: boolean, changed: string[], sliceCommits: string[],
 *             violations: string[], missing: string[], required: string[],
 *             onTree: string[] }}
 */
function evaluateSliceWriteSet({ root, sliceId, baseCommit = null, headRef = 'HEAD' }) {
    const spec = WRITE_SETS[sliceId];
    if (!spec) throw new Error(`evaluateSliceWriteSet: unknown sliceId '${sliceId}'`);
    // A5 decoupling: the slice's own allow list is NOT fed into
    // attribution. Ownership comes only from the independent index
    // (specs + version plans) built inside collectSliceChanges, so
    // the judged party cannot widen its own attribution with the
    // same list it is judged against.
    const { changed, sliceCommits } = collectSliceChanges({
        root, sliceId, baseCommit, headRef,
    });

    // 第 1 条：越界检查（改动是否落在写集内）
    // 第 2 条：产物检查 —— 状态判据（`git ls-files`），与提交历史无关
    const onTree = trackedOnTree(root, spec.required);
    const { ok, violations, missing } = evaluateChanged({
        changed,
        allow: spec.allow,
        required: spec.required,
        present: onTree,
    });

    return {
        ok,
        changed,
        sliceCommits,
        violations,
        missing,
        required: [...spec.required],
        onTree,
    };
}

module.exports = {
    WRITE_SETS,
    collectSliceChanges,
    evaluateChanged,
    evaluateSliceWriteSet,
    trackedOnTree,
    findSliceApprovedCommit,
    findSliceCommits,
    sliceBoundaryCommit,
    sliceAncestors,
    isAllowed,
    isSliceMarker,
    isAggregateCommit,
    sliceTrailerIds,
    sliceIdsWithSpecs,
};
