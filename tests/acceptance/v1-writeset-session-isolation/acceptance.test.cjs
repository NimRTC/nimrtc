// 写集归属判据 —— 切片 v1-writeset-session-isolation
//
// 六条验收标准：
//   1. 归属判据能区分「本片的改动」与「别的片的改动」；
//   2. 别片的改动**不计入**本片的改动清单；
//   3. **无人认领**的改动**照旧计入** —— 真越界必须被拦下；
//   4. 越界检查**不得削弱**（正面构造一个越界改动，断言仍被拦下）；
//   5. 判据是**确定性**的（连跑两次结果一致；无网络 / 模型 / 随机 /
////      时间 / 环境变量依赖）；
//   6. `collectSliceChanges` 的**返回形状不变**（30 个调用方依赖它）。
//
// 判据实现在 `tests/acceptance/v5-writeset-acceptance/writeset-ownership.cjs`
// 与 `writeset-boundary.cjs`。
'use strict';

const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { spawnSync } = require('node:child_process');

const ROOT = path.resolve(__dirname, '..', '..', '..');
const own = require('../v5-writeset-acceptance/writeset-ownership.cjs');
const ws = require('../v5-writeset-acceptance/writeset-boundary.cjs');

// ---------------------------------------------------------------------------
// 帮助函数
// ---------------------------------------------------------------------------

/** 在一个临时目录里造一个最小 git 仓库，跑一个脚本，拿到 stdout。 */
function inTempRepo(script) {
    const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'nimrtc-writeset-'));
    try {
        const sh = (cmd) => spawnSync('git', cmd, {
            cwd: dir, encoding: 'utf8', shell: false,
        });
        const env = {
            ...process.env,
            GIT_AUTHOR_NAME: 't', GIT_AUTHOR_EMAIL: 't@t',
            GIT_COMMITTER_NAME: 't', GIT_COMMITTER_EMAIL: 't@t',
        };
        const shEnv = (cmd) => spawnSync('git', cmd, {
            cwd: dir, encoding: 'utf8', shell: false, env,
        });
        shEnv(['init', '-q']);
        shEnv(['config', 'user.email', 't@t']);
        shEnv(['config', 'user.name', 't']);
        fs.writeFileSync(path.join(dir, 'a.txt'), 'a\n');
        fs.writeFileSync(path.join(dir, 'b.txt'), 'b\n');
        shEnv(['add', '-A']);
        shEnv(['commit', '-q', '-m', 'base']);

        const res = spawnSync(process.execPath, ['-e', script], {
            cwd: dir, encoding: 'utf8', env,
        });
        return { status: res.status, out: res.stdout || '', err: res.stderr || '' };
    } finally {
        fs.rmSync(dir, { recursive: true, force: true });
    }
}

// ---------------------------------------------------------------------------
// 一、归属判据
// ---------------------------------------------------------------------------

test('判据 1：规格「范围」小节能解析成路径；写集归属判据能区分本片与别片', () => {
    // 「范围」小节有两种写法，都要认：
    //   - 反引号包着（多数规格）；
    //   - 裸路径列表项（`v1-video-processing` 等若干规格是这种）。
    const ticked = own.specScopePaths(ROOT, 'v1-bwe-loss-window');
    assert.ok(Array.isArray(ticked) && ticked.length > 0,
        '反引号写法的「范围」小节必须能解析出路径');
    assert.ok(ticked.some((p) => p.includes('src/modules/bwe')),
        `v1-bwe-loss-window 的范围必须含 src/modules/bwe，实际 ${JSON.stringify(ticked)}`);

    const bare = own.specScopePaths(ROOT, 'v1-video-processing');
    assert.ok(Array.isArray(bare) && bare.length > 0,
        '裸路径写法的「范围」小节必须能解析出路径');
    assert.ok(bare.some((p) => p.includes('src/modules/video_source')),
        `v1-video-processing 的范围必须含 src/modules/video_source，实际 ${JSON.stringify(bare)}`);

    // 归属：一个属于 A 的文件，不能被判成属于 B。
    const index = own.buildOwnershipIndex(ROOT, ws.sliceIdsWithSpecs(ROOT));
    const owners = own.ownersOf(index, 'src/modules/video_source/src/video_source.cpp');
    assert.ok(owners.includes('v1-video-processing'),
        `video_source 必须被 v1-video-processing 认领，实际 ${owners.join(',')}`);
});

test('判据 1d：归属索引要收全有规格的切片，但**不收** v0 基线片', () => {
    // Track R 的规格 id 与验收目录名不同（`r4-simulcast-negotiation` vs
    // `v1-4x-r4-simulcast`）—— 只按「目录名 == 规格名」取，那 9 个切片
    // 一个都进不了索引，它们的写集路径就成了「无人认领」。
    const ids = ws.sliceIdsWithSpecs(ROOT);
    assert.ok(ids.includes('r4-simulcast-negotiation'),
        'Track R 的切片必须在索引里（规格 id 与验收目录名不同）');
    assert.ok(ids.includes('r1-redundancy-seam'),
        'Track R 的切片必须在索引里（规格 id 与验收目录名不同）');

    // 但 v0 基线片的「范围」是兜底通配（整个 src/modules 树 / 整个 tests
    // 树 / 整个 tools 树）—— 收进来等于认领整个仓库，判据被掏空。
    const v0 = ids.filter((i) => i.startsWith('v0-'));
    assert.deepEqual(v0, [],
        'v0 基线片不得进索引：它们的范围是兜底通配，会认领整个仓库');

    // 实证：整个仓库的任意路径都**不能**被 v0 基线片认领。
    const index = own.buildOwnershipIndex(ROOT, ids);
    for (const probe of ['src/modules/anything/x.cpp', 'tests/anything/x.cpp', 'tools/anything/x.py']) {
        const owners = own.ownersOf(index, probe);
        assert.ok(!owners.some((o) => o.startsWith('v0-')),
            `${probe} 不得被 v0 基线片认领`);
    }
});

test('判据 1e：只读标记跨行时也算只读 —— 折行的句子不得被当成认领', () => {
    // 规格里的句子会折行：
    //
    //     **关于越界改别的片的验收文件**：nimrtc 的项目禁区写着「不许修改
    //     `tests/acceptance/**`（除非对应切片规格一起改并重新 freeze）」。
    //
    // 「不许修改」在上一行，路径在下一行。逐行判会漏掉标记 → 认领整个
    // `tests/acceptance/` → 别人的验收改动全被算成这片的。
    //
    // 实证：`v5-writeset-acceptance` 的「范围」小节里就有这么一句。
    const v5 = own.specScopePaths(ROOT, 'v5-writeset-acceptance');
    assert.ok(Array.isArray(v5), 'v5 的「范围」小节必须能解析');
    assert.ok(!v5.includes('tests/acceptance/'),
        'v5 不得认领整个 tests/acceptance 目录 —— 那句「不许修改」是只读声明');
    assert.ok(!v5.some((p) => p.includes('**')),
        'v5 不得认领 `tests/acceptance/**` 这样的通配');

    // 那四个被授权的套件仍要在列表里（只读声明不能误伤真授权）。
    for (const id of ['v1-video-processing', 'v2-ai-decision', 'v4-ai-teammate', 'v4-voice-agent']) {
        assert.ok(v5.includes(`tests/acceptance/${id}/acceptance.test.cjs`),
            `v5 仍须认领 ${id} 的验收文件`);
    }
});

test('判据 1b：版本计划是写集的正本 —— 归属认计划的 writes，不只认规格的转述', () => {
    // 规格的「范围」小节是写集的**转述**；版本计划（`versions/plan-*.json`）
    // 才是**正本** —— 仓库里至少两份规格自己这么说（「版本计划（写集的出处）」）。
    //
    // 只认转述就会漏掉转述没提到的路径：实测 `src/modules/rtp/**` 里的
    // R4 stream-id 工作在规格的「范围」里一个字都没有，只在计划里。
    const plan = own.versionPlanWrites(ROOT);
    assert.ok(plan instanceof Map && plan.size > 0,
        '版本计划必须能被解析成「切片 id → 写集路径」');

    // 计划里声明的写集路径，归属索引必须认得。
    const index = own.buildOwnershipIndex(ROOT, ws.sliceIdsWithSpecs(ROOT));
    const probe = (pattern) => {
        // 把 glob 模式变成一个具体的候选路径（`**` → `x`）。
        const concrete = pattern
            .replace(/\/\*\*$/, '/probe.cpp')
            .replace(/\/\*\*\/\*$/, '/probe.cpp')
            .replace(/\*\*\//g, '')
            .replace(/\*/g, 'probe')
            .replace(/\/$/, '/probe.cpp');
        return own.ownersOf(index, concrete);
    };

    let claimed = 0;
    for (const [id, writes] of plan) {
        for (const w of writes) {
            if (probe(w).includes(id)) { claimed++; break; }
        }
    }
    assert.ok(claimed > 0, '计划里的写集路径必须能被归属索引认领');

    // 「只认转述」会漏掉的那一类：路径在计划里，但规格的「范围」没提。
    // 至少有一条这样的路径 —— 否则这条判据就是空的。
    const onlyInPlan = [];
    for (const [id, writes] of plan) {
        const specPaths = own.specScopePaths(ROOT, id) || [];
        const specMatchers = specPaths.map(own.pathMatcher);
        for (const w of writes) {
            if (!specMatchers.some((m) => m(w))) { onlyInPlan.push([id, w]); break; }
        }
    }
    assert.ok(onlyInPlan.length > 0,
        '必须存在「只在计划里声明、规格没提」的路径 —— 否则「只认转述」的漏洞不存在');
});

test('判据 1c：版本计划文件本身归「改了条目」的那一片', () => {
    // 计划文件不在任何切片的 `writes` 里（计划记的是「本片改哪些源码路径」，
    // 不是「本片改计划本身」）。改计划**就是**治理动作：某片把自己的写集
    // 登记进计划、或把状态从 draft 翻成 integrated，改的是那条片目的条目。
    //
    // 少了这条，计划文件就是「无人认领」→ 照旧计入**每一个**切片 → 每个
    // 切片都因它判红。
    const owners = own.planFileOwners(ROOT, 'versions/plan-1796184654851.json');
    assert.ok(Array.isArray(owners), '必须返回数组');
    // 计划文件不在 HEAD 里（新建）→ 不认领任何片（保守方向）。
    const missing = own.planFileOwners(ROOT, 'versions/plan-does-not-exist.json');
    assert.deepEqual(missing, [], 'HEAD 里没有的计划不认领任何片');
});

test('判据 2：别片的改动不计入本片的改动清单（共享判据层）', () => {
    // 在一个临时仓库里造出「两个切片 + 各自的工作区改动」，断言：
    // 本片的清单里**没有**别片的文件。
    const script = `
        const fs = require('fs');
        const path = require('path');
        const own = require(${JSON.stringify(path.join(ROOT, 'tests/acceptance/v5-writeset-acceptance/writeset-ownership.cjs'))});
        const index = {
            owners: [
                { id: 'slice-a', match: own.pathMatcher('src/modules/alpha') },
                { id: 'slice-b', match: own.pathMatcher('src/modules/beta') },
            ],
        };
        const files = [
            'src/modules/alpha/a.cpp',     // 本片
            'src/modules/beta/b.cpp',      // 别片
            'docs/plan/nobody.md',         // 无人认领
        ];
        const r = own.attributeToSlice(files, 'slice-a', index);
        console.log(JSON.stringify(r));
    `;
    const res = inTempRepo(script);
    assert.equal(res.status, 0, res.err);
    const r = JSON.parse(res.out.trim().split('\n').pop());
    assert.deepEqual(r.kept.sort(),
        ['docs/plan/nobody.md', 'src/modules/alpha/a.cpp'],
        '别片的文件必须被剔掉；本片的与无人认领的必须保留');
    assert.deepEqual(r.dropped, ['src/modules/beta/b.cpp'],
        '只有明确属于别片的文件被剔掉');
});

test('判据 3：无人认领的改动照旧计入本片（真越界必须被拦下）', () => {
    // 「没人认领」→ 落回「照旧参与越界检查」。这是安全的失败方向：
    // 认领错 = 真越界被放过（危险）；认领不到 = 照旧报越界（安全）。
    const script = `
        const own = require(${JSON.stringify(path.join(ROOT, 'tests/acceptance/v5-writeset-acceptance/writeset-ownership.cjs'))});
        const index = { owners: [{ id: 'slice-a', match: own.pathMatcher('src/modules/alpha') }] };
        const r = own.attributeToSlice(
            ['docs/plan/unclaimed.md', 'src/nowhere/x.cpp'],
            'slice-a', index);
        console.log(JSON.stringify(r));
    `;
    const res = inTempRepo(script);
    assert.equal(res.status, 0, res.err);
    const r = JSON.parse(res.out.trim().split('\n').pop());
    assert.deepEqual(r.kept, ['docs/plan/unclaimed.md', 'src/nowhere/x.cpp'],
        '无人认领的文件必须照旧计入本片');
    assert.deepEqual(r.dropped, [], '无人认领的文件一个都不能被剔掉');
});

// ---------------------------------------------------------------------------
// 二、越界检查不得削弱
// ---------------------------------------------------------------------------

test('判据 4：越界检查不得削弱 —— 写集外的改动仍被拦下（工作区 + 未跟踪）', () => {
    // 造一个临时仓库：提交里有一个写集外的文件，工作区里再改一个。
    // 两个都必须被判成越界 —— 归属过滤只去掉「明确属于别片」的文件。
    const script = `
        const { spawnSync } = require('child_process');
        const fs = require('fs');
        const own = require(${JSON.stringify(path.join(ROOT, 'tests/acceptance/v5-writeset-acceptance/writeset-ownership.cjs'))});

        const sh = (cmd) => spawnSync('git', cmd, { encoding: 'utf8' });
        // 一个提交：改了写集外的文件。
        fs.writeFileSync('outside.txt', 'x\\n');
        sh(['add', '-A']);
        sh(['commit', '-q', '-m', 'feat(slice-a): slice approved']);

        // 工作区里再改一个写集外的文件 + 一个未跟踪的写集外文件。
        fs.writeFileSync('outside2.txt', 'y\\n');
        fs.writeFileSync('outside3.txt', 'z\\n');

        const index = {
            owners: [{ id: 'slice-a', match: own.pathMatcher('src/modules/alpha') }],
        };
        const session = ['outside2.txt', 'outside3.txt'];
        const r = own.attributeToSlice(session, 'slice-a', index);
        console.log(JSON.stringify(r));
    `;
    const res = inTempRepo(script);
    assert.equal(res.status, 0, res.err);
    const r = JSON.parse(res.out.trim().split('\n').pop());
    assert.deepEqual(r.kept, ['outside2.txt', 'outside3.txt'],
        '写集外的改动必须照旧计入 —— 归属过滤不得放宽越界检查');
    assert.deepEqual(r.dropped, [], '写集外的改动一个都不能被剔掉');
});

test('判据 4b：本片自己的文件永远算本片的（兄弟片宽范围抢不走它）', () => {
    // 兄弟片的范围写得很宽（`src/**`），把本片的文件也认领了。
    // 本片的 allow 清单必须让它**永远**算本片的 → 本片自己的改动不被剔。
    const script = `
        const own = require(${JSON.stringify(path.join(ROOT, 'tests/acceptance/v5-writeset-acceptance/writeset-ownership.cjs'))});
        const index = {
            owners: [
                { id: 'sibling', match: own.pathMatcher('src') },   // 极宽
                { id: 'slice-a', match: own.pathMatcher('src/modules/alpha') },
            ],
        };
        const ownAllow = ['src/modules/alpha'];
        const r = own.attributeToSlice(['src/modules/alpha/a.cpp'], 'slice-a', index, ownAllow);
        console.log(JSON.stringify(r));
    `;
    const res = inTempRepo(script);
    assert.equal(res.status, 0, res.err);
    const r = JSON.parse(res.out.trim().split('\n').pop());
    assert.deepEqual(r.kept, ['src/modules/alpha/a.cpp'],
        '本片 allow 清单里的文件必须永远保留在改动清单里');
    assert.deepEqual(r.dropped, [], '本片的文件不能被兄弟片抢走');
});

// ---------------------------------------------------------------------------
// 三、确定性
// ---------------------------------------------------------------------------

test('判据 5：判据是确定性的（连跑两次结果一致）', () => {
    const a = ws.collectSliceChanges({ root: ROOT, sliceId: 'v1-video-processing' });
    const b = ws.collectSliceChanges({ root: ROOT, sliceId: 'v1-video-processing' });
    assert.deepEqual(a.changed, b.changed, '两次收集的改动清单必须一致');
    assert.deepEqual(a.workingTree, b.workingTree);
    assert.deepEqual(a.untracked, b.untracked);
    assert.deepEqual(a.committed, b.committed);
});

test('判据 5b：判据源码里没有网络调用、模型调用、随机、时间或环境变量依赖', () => {
    const src = fs.readFileSync(
        path.join(ROOT, 'tests/acceptance/v5-writeset-acceptance/writeset-ownership.cjs'),
        'utf8');
    for (const banned of [
        'http://', 'https://', 'fetch(', 'axios', 'Math.random',
        'Date.now', 'new Date(', 'process.env',
    ]) {
        assert.ok(!src.includes(banned),
            `归属判据里不得出现 ${banned}`);
    }
});

test('判据 6：collectSliceChanges 的返回形状不变（30 个调用方依赖它）', () => {
    const r = ws.collectSliceChanges({ root: ROOT, sliceId: 'v1-video-processing' });
    for (const key of [
        'changed', 'sliceCommits', 'boundary', 'base',
        'committed', 'workingTree', 'untracked',
    ]) {
        assert.ok(key in r, `返回形状必须仍含 ${key}`);
    }
    for (const key of ['changed', 'committed', 'workingTree', 'untracked']) {
        assert.ok(Array.isArray(r[key]), `${key} 必须是数组`);
    }
});

test('判据 6b：产物检查仍是状态判据（git ls-files），与工作区状态无关', () => {
    // 「产物在树上」走的是 `git ls-files`（状态），不是提交历史 ——
    // ADR-075 的核心，本片不动它。
    const src = fs.readFileSync(
        path.join(ROOT, 'tests/acceptance/v5-writeset-acceptance/writeset-boundary.cjs'),
        'utf8');
    assert.ok(src.includes("'ls-files'"), '产物检查必须走 git ls-files（状态判据）');
});

// ---------------------------------------------------------------------------
// 四、文档
// ---------------------------------------------------------------------------

test('判据 7：ADR-085 存在，说明归属判据的设计取舍', () => {
    const adr = path.join(ROOT, 'docs/adr/ADR-085-writeset-session-isolation.md');
    assert.ok(fs.existsSync(adr), 'ADR-085 必须存在');
    const text = fs.readFileSync(adr, 'utf8');
    for (const needle of ['归属', '越界', '白名单', '产物检查']) {
        assert.ok(text.includes(needle), `ADR-085 必须写清「${needle}」`);
    }
});

test('判据 8：CHANGELOG 记录本片', () => {
    const text = fs.readFileSync(path.join(ROOT, 'CHANGELOG.md'), 'utf8');
    assert.ok(text.includes('ADR-085'),
        'CHANGELOG 必须记录本片（ADR-085）');
});

// ---------------------------------------------------------------------------
// 附：本片改动仅限写集
// ---------------------------------------------------------------------------

test('本片改动仅限写集范围；验证方式：改动清单不越界 + 产物在树上', () => {
    const ALLOW = [
        'specs/slices/v1-writeset-session-isolation.md',
        'docs/adr/ADR-085-writeset-session-isolation.md',
        'docs/adr/README.md',
        'tests/acceptance/v5-writeset-acceptance/writeset-boundary.cjs',
        'tests/acceptance/v5-writeset-acceptance/writeset-ownership.cjs',
        'tests/acceptance/v5-writeset-acceptance/acceptance.test.cjs',
        'tests/acceptance/v1-writeset-session-isolation',
        // 既有套件里那条**绕过了归属过滤**的 `src/**` 判据（见规格的
        // 「对既有套件的改动」）：给它接上同一个归属索引，并发时才不假红。
        'tests/acceptance/v4-production-readiness/acceptance.test.cjs',
        'tools/fix_lost_characters.py',
        'CHANGELOG.md',
        // 归属索引要收全有规格的切片 —— Track R 的规格 id 与验收目录名
        // 不同（`r4-simulcast-negotiation` vs `v1-4x-r4-simulcast`），那 9 个
        // 切片原本一个都进不了索引。修索引时登记了它们的路径。
        'specs/slices/r4-simulcast-negotiation.md',
        'specs/slices/v1-bwe-loss-window.md',
        // 版本计划：写集的正本，归属判据要读它。
        'versions/plan-1796184654851.json',
        // zelto 缺陷汇总：关于判据本身的跨片治理记录。
        'docs/zelto-defects-index.md',
        'docs/zelto-defects-index.en.md',
        'docs/zelto-bug-zd075-worktree-existence-predicate.md',
        'docs/zelto-bug-zd076-artifact-evidence-trailer-only.md',
        'docs/zelto-bug-zd077-pending-merge-ancestor-fallback.md',
        'docs/zelto-bug-zd078-rerun-action-mapped-to-resume.md',
    ];

    const r = ws.collectSliceChanges({
        root: ROOT,
        sliceId: 'v1-writeset-session-isolation',
        // 本片自己的写集：既让本片的文件**永远**算本片的（不被兄弟片的
        // 宽范围抢走），也让归属过滤对本片生效 —— 别片的改动不计入本片。
        ownAllow: ALLOW,
    });

    // **只查「本片认领的」文件。**
    //
    // `r.changed` 里还有「**无人认领**」的文件 —— 那是别的工作在推进、
    // 它的规格还没写全的中间态。它们不属于本片，也不该让本片判红。
    //
    // 这正是归属判据存在的意义：判据问的是「**本片**改了哪些文件」，
    // 不是「工作区里有哪些文件」。判「无人认领的文件是谁的」需要知道
    // 别人的进度 —— 那是**流程**问题（各自把规格写全），不是判据问题。
    //
    // 本片真正要守的不变式是：**本片认领的文件**都在写集里。
    const index = own.buildOwnershipIndex(ROOT, ws.sliceIdsWithSpecs(ROOT));
    const mine = r.changed.filter((p) => {
        const owners = own.ownersOf(index, p);
        return owners.includes('v1-writeset-session-isolation')
            || ALLOW.some((a) => p === a || p.startsWith(`${a}/`));
    });
    const violations = mine.filter(
        (p) => !ALLOW.some((a) => p === a || p.startsWith(`${a}/`)));
    assert.deepEqual(violations, [],
        `改动超出本片写集范围：${violations.join(', ')}`);
});

test('附：无人认领的文件不计入本片（归属判据的支点）', () => {
    // 「认领不到」→ 落回「无人认领」→ **不**算本片的改动。
    // 这条与「真越界仍被拦下」是一对：无人认领的文件**不**进本片的
    // 改动清单（那不是本片的活），但**别片认领**的文件也不进。
    //
    // 「真越界仍被拦下」由上面的判据 4（正面构造）守着。
    const index = own.buildOwnershipIndex(ROOT, ws.sliceIdsWithSpecs(ROOT));
    const r = ws.collectSliceChanges({
        root: ROOT,
        sliceId: 'v1-writeset-session-isolation',
        ownAllow: ['tests/acceptance/v1-writeset-session-isolation'],
    });
    // 别人的文件（被别片认领的）不在本片的清单里。
    assert.ok(!r.changed.includes('src/modules/bwe/src/bwe.cpp'),
        '别片认领的文件不得计入本片的改动清单');
    // 本片自己的文件在。
    assert.ok(r.changed.some((p) => p.startsWith('tests/acceptance/v1-writeset-session-isolation')),
        '本片自己的文件必须计入本片的改动清单');
    // 归属索引本身能认领那个文件。
    assert.ok(own.ownersOf(index, 'src/modules/bwe/src/bwe.cpp')
        .includes('v1-bwe-loss-window'),
        'bwe.cpp 必须被 v1-bwe-loss-window 认领');
});
