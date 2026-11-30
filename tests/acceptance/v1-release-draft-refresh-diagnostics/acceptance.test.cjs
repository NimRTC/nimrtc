// 验收测试 —— 发布工作流的 **draft 刷新失败路径必须可读**。
//
// 背景
// ----
// `release.yml` 的 publish job 以三步收尾：
//
//   1. `Draft GitHub Release`      —— softprops/action-gh-release 建 draft、
//                                    挂上 assets；
//   2. `Refresh the draft release body` —— PATCH 把 body 刷到 draft 上；
//   3. `Surface attestation in Step Summary`。
//
// 第 2 步是最别扭的一步。softprops 的行为**永远**是**新建**一个 draft，然后
// 发现同名 tag 已有 draft，**保留旧的**、删掉新的 —— 所以同一个 tag 上可能
// 同时存在**两个不同的对象**，而第 2 步的 PATCH 正是让活下来的那个 draft 的
// body 与本次跑出来的 body 一致。
//
// 第 2 步失败时，失败发生在 **assets 已上传、draft 已存在之后** —— 所以
// 发布**活下来了**，但看红色 run 的人得自己从日志里推出三件事：
//
//   - body 没刷上 —— 那 body 现在到底是什么状态？
//   - 哪个 release 对象是活的 —— 本次建的那个，还是它保留下来的旧的那个？
//   - assets 完整吗 —— 还是失败连 bundles 一起丢了？
//
// 这正是 `v1.3.0` 那次的状态（run `45123680856`）：publish job 在第 12 步
// 以 `no draft release found for v1.3.0` 报红，而发布**带着全部 14 个
// assets** 已经发布出去了。release 记录的 `published_at`
// （2026-11-23T05:56:20Z）比 `created_at`（2026-11-23T06:21:54Z）**更早**
// —— 记录被删掉重建过 —— 而日志里**一个字都没提**。
//
// 本文件验证
// --------
// 1. 校验工具存在、对仓库树跑绿；
// 2. 工具的自测存在、跑绿 —— 一个只会说「绿」的工具毫无价值；
// 3. 刷新步骤的失败路径确实**打印**了三件事（不是只提到它们）；
// 4. 刷新步骤**不** `continue-on-error` —— 失败必须**看得见**，而不是
//    被吞掉；「可诊断」不等于「看不见」；
// 5. 工具源码不得有网络 / 模型 / 随机 / 时间依赖 —— 一个会漂移的检查器
//    不能当门禁。
//
// 边界：本片**只**做「失败路径可读」这一半。A（失败不阻断发布）与
// B（失败阻断并回滚 assets）那个 owner 决策**不在**本片范围内，见
// issue #176。
// ---------------------------------------------------------------------------

const { test } = require('node:test');
const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..', '..', '..');
const ws = require('../v5-writeset-acceptance/writeset-boundary.cjs');

const SLICE_ID = 'v1-release-draft-refresh-diagnostics';

const TOOL = 'tools/check_release_draft_refresh.py';
const WORKFLOW = '.github/workflows/release.yml';
const STEP_NAME = 'Refresh the draft release body';

function readText(rel) {
    return fs.readFileSync(path.join(ROOT, rel), 'utf8');
}

function exists(rel) {
    return fs.existsSync(path.join(ROOT, rel));
}

function runPy(args) {
    const r = spawnSync('python', args, {
        cwd: ROOT, encoding: 'utf8', timeout: 120000,
    });
    return { status: r.status, out: `${r.stdout || ''}${r.stderr || ''}` };
}

// ---------------------------------------------------------------------------
// 一、工具：存在、跑绿、输出最终 OK
// ---------------------------------------------------------------------------
test('判据 1/2：draft 刷新诊断校验工具存在、对仓库树跑绿', () => {
    assert.ok(exists(TOOL), `判据 1：${TOOL} 必须存在`);

    const r = runPy([TOOL]);
    assert.equal(r.status, 0, `判据 2：工具对仓库树必须跑绿：\n${r.out}`);
    assert.match(r.out,
        /OK -- the draft-refresh failure path is diagnosable/,
        '工具必须输出最终 OK');
    assert.ok(!r.out.includes('FAIL'), '工具输出不得有 FAIL 行');
});

// ---------------------------------------------------------------------------
// 二、工具的自测 —— 不能只有「永远绿」
// ---------------------------------------------------------------------------
test('判据 3：工具自测存在、跑绿', () => {
    const st = runPy([TOOL, '--self-test']);
    assert.equal(st.status, 0, `判据 3：自测必须跑绿：\n${st.out}`);
    assert.match(st.out, /PASS -- the self-test confirms every classification/,
        '自测必须报 PASS');
});

// 工具源码不得有网络 / 模型 / 随机 / 时间依赖 —— 一个会漂移的检查器不能当门禁。
test('判据 3b：工具源码没有网络 / 模型 / 随机 / 时间依赖', () => {
    const forbidden = /urllib|aiohttp|httpx|ftplib|\brequests\b|\bsocket\b|anthropic|\bopenai\b|\bclaude\b|\bllm\b|random\.|secrets\.|\buuid\b|\bdatetime\b|time\.time|time\.clock|time\.monotonic|perf_counter/;
    assert.doesNotMatch(readText(TOOL), forbidden,
        `判据 3b：${TOOL} 不得有网络/模型/随机/时间依赖`);
});

// ---------------------------------------------------------------------------
// 三、源侧：刷新步骤的失败路径确实打印了三件事
// ---------------------------------------------------------------------------
//
// 这里**不是**简单地断言工作流里出现过某些字样 —— 那样一个「提到但不
// 打印」的步骤也能过。判据是：那些字样必须出现在 **`echo` 语句**里。
// `gh api` 的 URL 里带 `release_id` 那是脚本**在用**它，不是脚本**在报告**
// 它；而看日志的人只有一个窗口 —— 步骤打印出来的东西。
test('判据 4：刷新步骤的失败路径打印了三件事', () => {
    const wf = readText(WORKFLOW);

    // 取出该步骤的 `run:` 脚本。
    const lines = wf.split(/\r?\n/);
    const anchor = lines.findIndex((l) =>
        /^\s*-\s*name:\s*Refresh the draft release body\s*$/.test(l));
    assert.ok(anchor >= 0,
        `判据 4：${WORKFLOW} 必须有一步名为 ${STEP_NAME}`);

    const body = [];
    for (const line of lines.slice(anchor + 1)) {
        if (/^\s*-\s*(name|uses|run):/.test(line)) break;
        if (/^\S/.test(line)) break;
        body.push(line);
    }
    const script = body.join('\n');

    // 只看 `echo` —— 步骤**报告**的东西。
    const echoes = script.split(/\r?\n/)
        .map((l) => l.trim())
        .filter((l) => l.startsWith('echo '));
    assert.ok(echoes.length > 0,
        '判据 4：刷新步骤必须至少打印一行（否则日志里什么都没有）');

    const required = [
        ['::error::', '失败必须以 workflow 错误注解的形式出现（那是红色 run 里最先被看到的一行）'],
        ['release', '必须报告哪个 release 对象是活的'],
        ['asset', '必须报告 assets 完整与否'],
    ];
    for (const [token, why] of required) {
        assert.ok(echoes.some((l) => l.toLowerCase().includes(token.toLowerCase())),
            `判据 4：刷新步骤必须打印「${why}」（在某个 echo 语句里）`);
    }
});

test('判据 5：刷新步骤不 continue-on-error（失败必须看得见）', () => {
    const wf = readText(WORKFLOW);
    const lines = wf.split(/\r?\n/);
    const anchor = lines.findIndex((l) =>
        /^\s*-\s*name:\s*Refresh the draft release body\s*$/.test(l));
    assert.ok(anchor >= 0, `判据 5：${WORKFLOW} 必须有一步名为 ${STEP_NAME}`);

    const window = lines.slice(anchor, anchor + 12).join('\n');
    assert.ok(!/continue-on-error:\s*true/.test(window),
        '判据 5：刷新步骤不得 continue-on-error —— 失败要么看得见、要么就等于没发生');
});

// ---------------------------------------------------------------------------
// 四、写集边界（ADR-075）
// ---------------------------------------------------------------------------
const WRITE_SET = [
    '.github/workflows/release.yml',
    '.github/workflows/ci.yml',
    'tools/check_release_draft_refresh.py',
    'tests/acceptance/v1-release-draft-refresh-diagnostics',
    'CHANGELOG.md',
];
const REQUIRED_PRODUCTS = [
    'tests/acceptance/v1-release-draft-refresh-diagnostics/acceptance.test.cjs',
    'tools/check_release_draft_refresh.py',
];

// 会话前就存在的工作区杂讯：wolfssl 是 vendored 子模块，其工作区是会话前就
// 存在的脏状态 —— 与其它闭包那片的 KNOWN_OUTSIDE_ARTIFACTS 同形。
const KNOWN_OUTSIDE_ARTIFACTS = [
    'src/third_party/wolfssl/src',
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
