// 验收测试 —— 切片 v5-writeset-acceptance（写集边界断言改读提交历史）
//
// D-68：四个套件（v1-video-processing / v2-ai-decision / v4-ai-teammate /
// v4-voice-agent）的写集边界断言读 `git diff --name-only`（工作区 vs 暂存区），
// 已提交的干净树上该差异为空，断言必然失败。本片把这些断言改为读提交历史，
// 三源并集判「本片 agent 改了什么」：工作区未提交差异 ∪ 本片提交差异 ∪ 未跟踪文件，
// 四处共用同一份判据实现（writeset-boundary.cjs）。
//
// 每条验收标准对应一条真实断言（`test`），无 todo / skip：
//   1. 已提交干净树 / 未提交工作区两种状态下四个套件都通过（跑四条验收命令，退出码 0）
//   2. 判据的三源并集把「提交历史 ∪ 工作区差异 ∪ 未跟踪文件」都算进本片改动；
//      提交历史只算**签收边界之内**的提交（ADR-076，v6-writeset-slice-boundary）
//   3. 越界检测不削弱：并集里出现写集外路径时判「越界」失败
//   4. 四个套件的写集边界用例共用同一份判据实现（静态检查 require + 调用点）
//   5. 判据确定性：同一仓库状态连跑两次结果一致
//   6. 本片改动仅限验收范围（tests/acceptance/** + 本片规格）
//   7. 判据实现不触网、不调模型（静态检查）
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const ROOT  = path.resolve(__dirname, '..', '..', '..');
const BUILD = path.join(ROOT, 'build');
const SHARED = path.join(__dirname, 'writeset-boundary.cjs');

const ws = require('./writeset-boundary.cjs');
const ownership = require('./writeset-ownership.cjs');

const FOUR_SLICES = [
    'v1-video-processing',
    'v2-ai-decision',
    'v4-ai-teammate',
    'v4-voice-agent',
];

// ---------------------------------------------------------------------------
// 帮助函数
// ---------------------------------------------------------------------------
function readText(p) { return fs.readFileSync(p, 'utf8'); }
function exists(p)   { return fs.existsSync(p); }

/** 在 root 下跑命令，成功时返回去尾换行的 stdout。 */
function run(root, cmd, args) {
    const r = spawnSync(cmd, args, { cwd: root, encoding: 'utf8' });
    if (r.status !== 0) {
        throw new Error(
            `${cmd} ${args.join(' ')} 失败（exit=${r.status}）：${r.stderr || r.stdout || ''}`);
    }
    return (r.stdout || '').trim();
}

/** 造一个临时 git 仓库（test 结束自动删除）。 */
function makeTempRepo(t) {
    const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'v5-writeset-'));
    t.after(() => {
        try { fs.rmSync(dir, { recursive: true, force: true }); } catch { /* noop */ }
    });
    run(dir, 'git', ['init', '-q']);
    run(dir, 'git', ['config', 'user.email', 'v5-test@example.com']);
    run(dir, 'git', ['config', 'user.name', 'V5 Test']);
    return dir;
}

// ---------------------------------------------------------------------------
// 验收标准 4：四个套件共用同一份判据实现
// ---------------------------------------------------------------------------
test('四个套件的写集边界用例共用同一份判据实现（标准 4）', () => {
    for (const id of FOUR_SLICES) {
        const src = readText(path.join(ROOT, 'tests/acceptance', id, 'acceptance.test.cjs'));
        assert.match(src,
            /require\('\.\.\/v5-writeset-acceptance\/writeset-boundary\.cjs'\)/,
            `${id} 未 require 共用判据实现（writeset-boundary.cjs）`);
        assert.match(src,
            /evaluateSliceWriteSet\(\{ root: ROOT, sliceId: 'v\d+[^']*' \}\)/,
            `${id} 未调用 evaluateSliceWriteSet（判据未共用）`);
        assert.ok(!src.includes('git diff --name-only') && !src.includes('git status'),
            `${id} 仍残留「读工作区差异」的本地判据（判据漂移）`);
    }
});

// ---------------------------------------------------------------------------
// 验收标准 1 落点：真实仓库里四片产物「在树上」，且改动全部落在写集内
// ---------------------------------------------------------------------------
test('真实仓库：四片产物在树上且改动全部落在写集内（标准 1 落点）', () => {
    for (const id of FOUR_SLICES) {
        const v = ws.evaluateSliceWriteSet({ root: ROOT, sliceId: id });
        // 产物检查用**状态判据**（`git ls-files`）—— 与提交历史无关，
        // 所以 squash 合并进主干后照样成立（ADR-075）。
        assert.deepEqual(v.missing, [],
            `${id} 写集内必要产物不在树上：${v.missing.join(', ')}`);
        assert.ok(v.onTree.length >= 1,
            `${id} 产物必须在树上（已追踪文件）：${v.required.join(', ')}`);
        assert.deepEqual(v.violations, [],
            `${id} 改动超出写集：${v.violations.join(', ')}`);
    }
});

// ---------------------------------------------------------------------------
// 验收标准 2（机制）：三源并集把提交历史 ∪ 工作区差异 ∪ 未跟踪文件都算进来
// （签收边界内的提交；边界之后的事务性提交被过滤，ADR-076）
// ---------------------------------------------------------------------------
test('判据三源并集：提交历史 ∪ 工作区差异 ∪ 未跟踪文件（标准 2 机制）', (t) => {
    const dir = makeTempRepo(t);

    // 基线提交（本片开始时的树）。
    fs.writeFileSync(path.join(dir, 'base.txt'), 'base');
    run(dir, 'git', ['add', '-A']);
    run(dir, 'git', ['commit', '-qm', 'base commit']);
    const baseHash = run(dir, 'git', ['rev-parse', 'HEAD']);

    // 本片签收提交（feat(<id>): slice approved 标题）。
    fs.writeFileSync(path.join(dir, 'mod.txt'), 'one');
    run(dir, 'git', ['add', '-A']);
    run(dir, 'git', ['commit', '-qm', 'feat(v1-fake): slice approved']);

    // 本片后续提交（带 Refs-Slice trailer）。
    fs.writeFileSync(path.join(dir, 'trailer.txt'), 'two');
    run(dir, 'git', ['add', '-A']);
    run(dir, 'git', ['commit', '-qm', 'follow-up\n\nRefs-Slice: v1-fake']);

    // 本片合并提交（签收边界 —— 边界（含）及其祖先才算本片的工作）。
    fs.writeFileSync(path.join(dir, 'merge.txt'), 'merged');
    run(dir, 'git', ['add', '-A']);
    run(dir, 'git', ['commit', '-qm', 'Merge slice v1-fake']);
    const mergeHash = run(dir, 'git', ['rev-parse', 'HEAD']);

    // 签收边界之后的事务性提交（误带 Refs-Slice trailer 的 docs(plan): ... 提交）
    // —— 不是本片的工作，必须被边界过滤。
    fs.writeFileSync(path.join(dir, 'plan.txt'), 'plan');
    run(dir, 'git', ['add', '-A']);
    run(dir, 'git', ['commit', '-qm', 'docs(plan): v1-fake is signed\n\nRefs-Slice: v1-fake']);

    // 工作区未提交改动 + 未跟踪文件。
    fs.writeFileSync(path.join(dir, 'mod.txt'), 'changed');
    fs.writeFileSync(path.join(dir, 'new-untracked.txt'), 'untracked');

    const r = ws.collectSliceChanges({ root: dir, sliceId: 'v1-fake' });
    assert.equal(r.base, baseHash, '基点应为 feat(<id>): slice approved 提交的父提交');
    assert.equal(r.boundary, mergeHash, '边界应为 Merge slice v1-fake 提交（阶梯 1）');
    assert.equal(r.sliceCommits.length, 2, '标题惯例与 trailer 两种 marker 都该识别（边界内）');
    assert.deepEqual(r.committed, ['mod.txt', 'trailer.txt'], '提交历史来源应包含两片提交的差异');
    assert.deepEqual(r.workingTree, ['mod.txt'], '工作区差异来源应包含未提交改动');
    assert.deepEqual(r.untracked, ['new-untracked.txt'], '未跟踪文件来源应包含新建文件');
    assert.deepEqual(r.changed, ['mod.txt', 'new-untracked.txt', 'trailer.txt'],
        '三源并集应覆盖提交历史 ∪ 工作区差异 ∪ 未跟踪文件；签收之后的事务性提交被过滤');

    // 未提交状态下（工作区 + 未跟踪也在并集里）判写集：写集内改动通过。
    const dirty = ws.evaluateChanged({
        changed: r.changed,
        allow: ['mod.txt', 'trailer.txt', 'new-untracked.txt'],
        required: ['mod.txt'],
    });
    assert.deepEqual(dirty, { ok: true, violations: [], missing: [] },
        '未提交状态写集内改动应通过（标准 2）');

    // 把全部改动提交后：干净树状态下提交历史来源仍非空，写集内改动仍通过。
    run(dir, 'git', ['add', '-A']);
    run(dir, 'git', ['commit', '-qm', 'commit everything']);
    const clean = ws.collectSliceChanges({ root: dir, sliceId: 'v1-fake' });
    assert.deepEqual(clean.workingTree, [], '干净树上工作区差异应为空');
    assert.deepEqual(clean.untracked, [], '干净树上未跟踪文件应为空');
    assert.deepEqual(clean.changed, ['mod.txt', 'trailer.txt'],
        '干净树状态下提交历史来源必须非空（D-68 的核心修复）；事务性提交被边界过滤');
    const cleanCheck = ws.evaluateChanged({
        changed: clean.changed,
        allow: ['mod.txt', 'trailer.txt'],
        required: ['mod.txt'],
    });
    assert.deepEqual(cleanCheck, { ok: true, violations: [], missing: [] },
        '已提交干净树状态写集内改动应通过（标准 1）');
});

// ---------------------------------------------------------------------------
// 验收标准 3：越界检测不削弱（签收之前的越界仍被拦；签收之后的不是本片的越界）
// ---------------------------------------------------------------------------
test('越界检测不削弱：签收之前的越界改动仍判越界；签收之后的被边界过滤（标准 3/13-15）', (t) => {
    const dir = makeTempRepo(t);

    fs.writeFileSync(path.join(dir, 'base.txt'), 'base');
    run(dir, 'git', ['add', '-A']);
    run(dir, 'git', ['commit', '-qm', 'base commit']);

    // 本片提交：写集内文件（签收提交）。
    fs.mkdirSync(path.join(dir, 'examples', 'demo-agent-realtime'), { recursive: true });
    fs.writeFileSync(path.join(dir, 'examples/demo-agent-realtime/ai_decision.hpp'), 'ok');
    run(dir, 'git', ['add', '-A']);
    run(dir, 'git', ['commit', '-qm', 'feat(v2-fake): slice approved']);

    // 本片提交：写集外文件（模拟**签收之前**的越界改动混进本片提交历史）。
    fs.mkdirSync(path.join(dir, 'src', 'engine'), { recursive: true });
    fs.writeFileSync(path.join(dir, 'src/engine/engine_impl.hpp'), 'oops');
    run(dir, 'git', ['add', '-A']);
    run(dir, 'git', ['commit', '-qm', 'oops\n\nRefs-Slice: v2-fake']);

    // 本片合并提交（签收边界）：边界之内的提交都算本片，越界必须被拦。
    run(dir, 'git', ['commit', '--allow-empty', '-qm', 'Merge slice v2-fake']);

    // 签收边界**之后**的越界提交（误带 Refs-Slice trailer）：不是本片的越界，
    // 必须被边界过滤（标准 14）。
    fs.writeFileSync(path.join(dir, 'src/engine/engine_impl.hpp'), 'oops-after');
    run(dir, 'git', ['add', '-A']);
    run(dir, 'git', ['commit', '-qm', 'oops-after\n\nRefs-Slice: v2-fake']);

    const r = ws.collectSliceChanges({ root: dir, sliceId: 'v2-fake' });
    assert.equal(r.sliceCommits.length, 2,
        '边界内的两片提交（approved + oops）都算本片；边界后的 oops-after 被过滤');
    const verdict = ws.evaluateChanged({
        changed: r.changed,
        allow: ['examples/demo-agent-realtime'],
        required: ['examples/demo-agent-realtime/ai_decision.hpp'],
    });
    assert.equal(verdict.ok, false, '签收之前写集外路径出现时必须判失败（越界强度不变）');
    assert.deepEqual(verdict.violations, ['src/engine/engine_impl.hpp'],
        '签收之前的越界路径必须被如实列出（oops-after 被过滤，不算本片）');
    assert.deepEqual(verdict.missing, [], '写集内必要产物仍在时应视为不缺');
});

// ---------------------------------------------------------------------------
// 验收标准 1（补）：签收边界 —— 合并提交 > 签收提交 > 最早的 feat，没有 → null
// ---------------------------------------------------------------------------
test('签收边界：合并提交 > 签收提交 > 最早的 feat；三步都没有 → null 退回当前行为（ADR-076）', (t) => {
    const dir = makeTempRepo(t);

    // 阶梯 3：没有合并、没有签收提交 → 最早的 feat(<id>): ... 提交。
    fs.writeFileSync(path.join(dir, 'a.txt'), 'a');
    run(dir, 'git', ['add', '-A']);
    run(dir, 'git', ['commit', '-qm', 'feat(v3-fake): first slice work']);
    const firstFeat = run(dir, 'git', ['rev-parse', 'HEAD']);
    fs.writeFileSync(path.join(dir, 'b.txt'), 'b');
    run(dir, 'git', ['add', '-A']);
    run(dir, 'git', ['commit', '-qm', 'feat(v3-fake): more slice work']);
    assert.equal(ws.sliceBoundaryCommit(dir, 'v3-fake'), firstFeat,
        '阶梯 3 应取最早的 feat(<id>): ... 提交（边界包含全部工作，不切在途中）');

    // 阶梯 2：有签收提交 → 取签收提交（压过阶梯 3）。
    fs.writeFileSync(path.join(dir, 'c.txt'), 'c');
    run(dir, 'git', ['add', '-A']);
    run(dir, 'git', ['commit', '-qm', 'feat(v3-fake): slice approved']);
    const approved = run(dir, 'git', ['rev-parse', 'HEAD']);
    assert.equal(ws.sliceBoundaryCommit(dir, 'v3-fake'), approved,
        '阶梯 2 应取 feat(<id>): slice approved 提交');

    // 阶梯 1：有合并提交 → 取合并提交（压过阶梯 2）。
    run(dir, 'git', ['commit', '--allow-empty', '-qm', 'Merge slice v3-fake']);
    const merge = run(dir, 'git', ['rev-parse', 'HEAD']);
    assert.equal(ws.sliceBoundaryCommit(dir, 'v3-fake'), merge,
        '阶梯 1 应取 Merge slice <id> 提交');

    // 没有边界 → null，不抛异常；collectSliceChanges 退回当前行为（不过滤，不判红）。
    assert.equal(ws.sliceBoundaryCommit(dir, 'v9-does-not-exist'), null,
        '找不到边界必须返回 null，不抛异常');
    const r = ws.collectSliceChanges({ root: dir, sliceId: 'v9-does-not-exist' });
    assert.deepEqual(r.changed, [], '未知切片的改动清单为空（不判红）');
});

// ---------------------------------------------------------------------------
// 验收标准 3（补）：产物缺失检测必须真的会报警
//
// 为什么要补这条：变异测试发现 —— 原有断言全部是
//   assert.deepEqual(v.missing, [], ...)
// 即「产物都在树上时 missing 为空」。**从来没有一条断言检查
// 「产物不在树上时 missing 非空」**。
// 于是把 `const missing = required.filter(...)` 改成 `const missing = [].filter(...)`
// （产物缺失检测彻底失效）时，本套件仍然全绿 —— 这条路径从未被负向测过。
//
// 这条测试把「缺失检测」钉成负向断言：故意让产物不在树上，
// 必须判出 missing 非空、ok=false。
// ---------------------------------------------------------------------------
test('产物缺失检测会报警：required 不在树上时 missing 非空且 ok=false（标准 3 补）', () => {
    // 纯函数层：产物一个都不在树上 → 必须如实报出 missing。
    const r = ws.evaluateChanged({
        changed: ['mod.txt'],
        allow: ['mod.txt'],
        required: ['missing-product.hpp', 'another-missing.hpp'],
        present: [],              // 产物一个都不在树上
    });
    assert.equal(r.ok, false, '产物缺失时必须判失败');
    assert.deepEqual(r.missing,
        ['missing-product.hpp', 'another-missing.hpp'],
        '产物缺失必须被如实列出（不能恒为空）');

    // 对照：产物都在树上 → missing 为空、ok=true。
    const ok = ws.evaluateChanged({
        changed: ['mod.txt'],
        allow: ['mod.txt'],
        required: ['mod.txt'],
        present: ['mod.txt'],
    });
    assert.equal(ok.ok, true, '产物齐全时不应判失败');
    assert.deepEqual(ok.missing, [], '产物齐全时 missing 应为空');
});

// ---------------------------------------------------------------------------
// 验收标准 5：判据确定性
// ---------------------------------------------------------------------------
test('判据确定性：同一仓库状态连跑两次结果一致（标准 5）', () => {
    const first = ws.evaluateSliceWriteSet({ root: ROOT, sliceId: 'v1-video-processing' });
    const second = ws.evaluateSliceWriteSet({ root: ROOT, sliceId: 'v1-video-processing' });
    assert.deepEqual(second, first, '同状态连跑两次必须逐字段一致（changed/提交集/越界/缺失）');
});

// ---------------------------------------------------------------------------
// 验收标准 7：判据实现不触网、不调模型
// ---------------------------------------------------------------------------
test('判据实现不触网、不调模型（标准 7）', () => {
    const src = readText(SHARED);
    for (const token of [
        'http://', 'https://',
        'fetch(', 'XMLHttpRequest', 'WebSocket',
        'require("http")', "require('http')",
        'require("https")', "require('https')",
        'require("net")', "require('net')",
        'child_process.exec(', 'child_process.execSync(',
        'process.env',
    ]) {
        assert.ok(!src.includes(token),
            `共用判据实现含网络/环境痕迹：${token}`);
    }
});

// ---------------------------------------------------------------------------
// 验收标准 6：本片改动仅限验收范围
// ---------------------------------------------------------------------------
test('本片改动仅限验收范围（tests/acceptance/** 与本片规格）（标准 6）', () => {
    const v = ws.evaluateSliceWriteSet({ root: ROOT, sliceId: 'v5-writeset-acceptance' });
    assert.deepEqual(v.violations, [],
        `本片改动超出验收范围：${v.violations.join(', ')}`);
    assert.deepEqual(v.missing, [],
        `本片必要产物缺失：${v.missing.join(', ')}`);
    assert.ok(v.onTree.length >= 1,
        `本片产物必须在树上（已追踪文件）：${v.required.join(', ')}`);
});

// ---------------------------------------------------------------------------
// A5 解耦：归属只来自独立索引，被判者不能用自带 allow 扩大认领
// ---------------------------------------------------------------------------
test('归属解耦：attributeToSlice 忽略 ownAllow（被判者不能自证认领）', () => {
    const index = { owners: [
        { id: 'other-slice', match: (f) => f === 'src/other/file.cpp' },
        { id: 'my-slice', match: (f) => f === 'src/mine/file.cpp' },
    ]};
    // 即使被判者声称 ownAllow 覆盖了 other-slice 的文件，也必须被剔除。
    const r = ownership.attributeToSlice(
        ['src/other/file.cpp', 'src/mine/file.cpp', 'src/unclaimed/file.cpp'],
        'my-slice', index, ['src/**']);
    assert.deepEqual(r.dropped, ['src/other/file.cpp'],
        'ownAllow 不得把兄弟片文件认领为本片');
    assert.deepEqual(r.kept, ['src/mine/file.cpp', 'src/unclaimed/file.cpp']);
});

// ---------------------------------------------------------------------------
// 验收标准 1 & 2（验证方式）：四种状态各跑一条验收命令，退出码均为 0
// ---------------------------------------------------------------------------
test('四个套件在未提交工作区/已提交干净树两种状态下都通过（标准 1/2 验证方式）', { timeout: 1800000 }, () => {
    assert.ok(exists(path.join(BUILD, 'CMakeCache.txt')),
        '门禁应先在 build 树构建（四个套件的 ctest 用例依赖构建产物）');
    // 门禁跑本套件时 node 测试运行器会给子进程设 NODE_TEST_CONTEXT=child-v8，
    // 嵌套 `node --test` 会被递归守卫直接跳过（不跑任何用例）——剥离它再派生。
    const env = { ...process.env };
    delete env.NODE_TEST_CONTEXT;
    for (const id of FOUR_SLICES) {
        const file = path.join(ROOT, 'tests/acceptance', id, 'acceptance.test.cjs');
        const r = spawnSync(process.execPath, ['--test', file],
            { cwd: ROOT, encoding: 'utf8', timeout: 1800000, env });
        assert.equal(r.status, 0,
            `${id} 套件未通过（exit=${r.status}）：\n${r.stdout}\n${r.stderr}`);
    }
});
