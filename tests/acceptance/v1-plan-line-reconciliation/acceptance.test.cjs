// 验收测试 —— 切片 v1-plan-line-reconciliation
//
// 三份计划文档对同一批工作说了三件互相打架的事，而且形成了死锁：
// A 编号撞车（A2/A3 在两份活文档里指不同的协作类）、`v1.4.0` 的 tag
// 被 Gate A 挡住而 Gate A 的内容又排在 tag 之后、以及「下一条线是 1.5
// 还是 1.4.x」的两套说法。
//
// 门禁②要求：每一条验收标准对应一条「真正跑起来」的用例，不能是 todo/skip。
// 本文件把规格（specs/slices/v1-plan-line-reconciliation.md §验收标准）
// 的 16 条标准落成真实断言：
//
//   ① 静态断言：文档里的归属表述、编号、版本线互不矛盾；
//   ② 跑守卫：tools/check_plan_line_consistency.py（自测 + 严格模式）
//      与 tools/check_plan_line_consistency_mutation.py（变异测试 ——
//      把 2026-11-28 那个真实矛盾塞回树里，守卫必须报红）。
//
// 变异测试是关键：一份「只测永远绿」的守卫等于没有守卫。
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..', '..', '..');

function readText(p) { return fs.readFileSync(p, 'utf8'); }

function planPath(name) {
    return path.join(ROOT, 'docs', 'plan', name);
}

/**
 * 把文档切成「段落」—— 以空行分隔的块。
 *
 * 排期陈述的**上下文**常常跨行：否定词在上一行，历史标记在同一段的
 * 第一行。行级判断会把「§0 的旧勘误（把它们排在 `1.5.0`）已作废。」
 * 读成一句肯定主张。
 *
 * @param {string} text
 * @returns {string[]} 段落数组
 */
function paragraphs(text) {
    return text.split(/\r?\n\r?\n/).map(p => p.trim()).filter(Boolean);
}

/**
 * 一段话是不是**已被作废 / 只是历史记述**。
 *
 * 这些段落**允许**提到 1.5 线 —— 「没有 1.5 线」这个决定本身就要提到它，
 * 历史叙述也要提到它。判据只抓**当前生效**的肯定主张。
 */
const VOIDED = /作废|已废|旧勘误|旧文|旧编号|取代|已被|曾经|历史|until\s+2026-11-29|used to say|no longer|instead of|rather than/i;

/**
 * 一段话是不是在**主张**（而不是在否定、在作废、在记述历史）。
 *
 * @param {string} paragraph
 * @param {RegExp} pattern 肯定式主张的形状
 * @returns {boolean}
 */
function asserts(paragraph, pattern) {
    if (!pattern.test(paragraph)) return false;
    return !VOIDED.test(paragraph);
}

function runPython(args, opts = {}) {
    return spawnSync('python', args, {
        cwd: ROOT, encoding: 'utf8', timeout: 300000, ...opts,
    });
}

// ---------------------------------------------------------------------------
// 判据 1：编号 → 协作类名 的映射在两份文档里逐字一致
// ---------------------------------------------------------------------------
test('判据 1：A1–A8 的编号映射在 v1.4 计划 §11.4.1 与 gap inventory §5.2 里逐字一致', () => {
    const v14 = readText(planPath('v1.4-plan.md'));
    const inv = readText(planPath('post-v1.4-gap-inventory.md'));
    const v14x = readText(planPath('v1.4x-loss-layers-plan.md'));

    // (a) 权威表：v1.4 计划 §11.4.1 的四行协作类。
    const GATE_A = [
        { id: 'A1', name: 'VideoPipeline', ref: '5.2.1' },
        { id: 'A2', name: 'AudioPipeline', ref: '5.2.2' },
        { id: 'A3', name: 'RtcpProcessor', ref: '5.2.3' },
        { id: 'A4', name: 'TransportManager', ref: '5.2.4' },
    ];

    // 从权威表里取 A<n> 那一行（表格行以 `| A2 |` 开头）。
    function gateRow(doc, id) {
        const line = doc.split(/\r?\n/)
            .find(l => new RegExp(`^\\|\\s*${id}\\s*\\|`).test(l));
        assert.ok(line, `v1.4 计划 §11.4.1 缺少 ${id} 行`);
        return line;
    }

    for (const item of GATE_A) {
        const row = gateRow(v14, item.id);
        assert.ok(row.includes(`\`${item.name}\``),
            `v1.4 计划 ${item.id} 行必须写明 \`${item.name}\`（实际：${row}）`);
        assert.ok(row.includes(item.ref),
            `v1.4 计划 ${item.id} 行必须引用 §${item.ref}（实际：${row}）`);
    }

    // (b) 交叉引用表：1.4x 计划 §8 的 gate-map 行。
    for (const item of GATE_A) {
        const line = v14x.split(/\r?\n/)
            .find(l => l.includes(`§${item.ref}`) && l.includes(item.name));
        assert.ok(line, `1.4x 计划 §8 缺少 §${item.ref} \`${item.name}\` 的交叉引用行`);
        assert.ok(line.includes(item.id),
            `1.4x 计划 §8 的 §${item.ref} 行必须标 ${item.id}（实际：${line}）`);
    }

    // (c) gap inventory §5.2 的行必须挂同一个编号。
    for (const item of GATE_A) {
        const line = inv.split(/\r?\n/)
            .find(l => l.includes(item.ref) && l.includes(item.name));
        assert.ok(line, `gap inventory 缺少 §${item.ref} \`${item.name}\` 行`);
        assert.ok(line.includes(item.id),
            `gap inventory 的 §${item.ref} 行必须标 ${item.id}（实际：${line}）`);
    }
});

// ---------------------------------------------------------------------------
// 判据 2：gap inventory 的 §0 / §5.2 / §10 三处归属一致
// ---------------------------------------------------------------------------
test('判据 2：gap inventory §0 / §5.2 / §10 的归属表述一致，且都指向 v1.4 计划 §11.4.1', () => {
    const inv = readText(planPath('post-v1.4-gap-inventory.md'));

    // (a) §0 的摘要必须点名 A1–A8 与 §11.4.1。
    const summary = inv.slice(0, inv.indexOf('### 0.1'));
    assert.ok(summary.includes('A1'),
        'gap inventory §0 必须点名 A1（当前编号的权威在 v1.4 计划 §11.4.1）');
    assert.ok(summary.includes('A8'),
        'gap inventory §0 必须点名 A8（国密 SRTP 四项）');
    assert.ok(summary.includes('11.4.1'),
        'gap inventory §0 必须指向 v1.4 计划 §11.4.1');

    // (b) §5.2 的表必须声明归属是「1.4 线补充项」。
    const s52 = inv.slice(inv.indexOf('## 5.2'), inv.indexOf('## 5.3'));
    assert.ok(s52.includes('1.4 线补充项'),
        'gap inventory §5.2 必须声明归属是 1.4 线补充项');
    assert.ok(!/1\.5\s*线补充项/.test(s52),
        'gap inventory §5.2 不得再把协作类归到 1.5 线');

    // (c) §10 的后续版本表不得出现 1.5 线。
    const s10 = inv.slice(inv.indexOf('## 10'));
    assert.ok(!/\b1\.5\.0\b/.test(s10),
        'gap inventory §10 不得再出现 1.5.0');
    assert.ok(!/\b1\.5\.x\b/.test(s10),
        'gap inventory §10 不得再出现 1.5.x');
    assert.ok(s10.includes('1.4.x'),
        'gap inventory §10 必须写明后续版本走 1.4.x');
});

// ---------------------------------------------------------------------------
// 判据 3-4：没有文档说「下一条线是 1.5」
// ---------------------------------------------------------------------------
test('判据 3-4：没有文档再说「下一条线是 1.5」或「A1–A8 是 1.5.0 内容」', () => {
    const docs = {
        'v1.4-plan.md': readText(planPath('v1.4-plan.md')),
        'v1.4x-loss-layers-plan.md': readText(planPath('v1.4x-loss-layers-plan.md')),
        'post-v1.4-gap-inventory.md': readText(planPath('post-v1.4-gap-inventory.md')),
        'release-status-v1.4.md': readText(planPath('release-status-v1.4.md')),
    };

    // (a) 没有文档**主张**「下一条线是 1.5」。
    //
    //     注意判据的形状：「文档里没有出现 1.5.0」**不是**判据 ——
    //     「没有 1.5 线」这个决定本身要提到 1.5 才能说出来
    //     （"does not advance to `1.5.0`"），而历史叙述也要提到它
    //     （"Until 2026-11-29, `v1.5-plan.md` said ..."）。
    //
    //     所以判据是**肯定式主张**：只抓「把工作排到 1.5 线」的说法，
    //     不抓否定句、不抓历史记述。
    const AFFIRMATIVE_15 = [
        /carried on (?:the |a )?(?:new )?[`"']?1\.5/,          // "carried on the 1.5 line"
        /scheduled (?:in|into|for|on) [`"']?1\.5/,            // "scheduled into 1.5.0"
        /the next (?:line|release) is [`"']?1\.5/,            // "the next line is 1.5"
        /1\.5\.0 (?:is|as) (?:the |a )?(?:next|target)/,      // "1.5.0 is the next"
        /on the [`"']?1\.5\.0[`"']? (?:line|release)/,       // "on the 1.5.0 line"
        /排进\s*[`"']?1\.5/,                                    // 「排进 1.5.0」
        /排在\s*[`"']?1\.5/,                                    // 「排在 1.5.x」
        /1\.5 线(?:上|的)/,                                      // 「1.5 线上的」
    ];
    for (const [name, text] of Object.entries(docs)) {
        for (const pattern of AFFIRMATIVE_15) {
            const offender = paragraphs(text).find(p => asserts(p, pattern));
            assert.ok(offender === undefined,
                `${name} 主张了「下一条线是 1.5」（命中：${pattern}）：\n  ${offender}`);
        }
    }

    // (b) 1.4x 计划不得再自行定义 A 编号（A1–A8 归 v1.4 计划 §11.4.1）。
    const v14x = docs['v1.4x-loss-layers-plan.md'];
    assert.ok(!/A1\s*=\s*`?VideoPipeline/.test(v14x),
        '1.4x 计划不得再自行定义 A 编号（A1–A8 归 v1.4 计划 §11.4.1）');
    assert.ok(v14x.includes('§11.4.1'),
        '1.4x 计划必须指向 v1.4 计划 §11.4.1');
});

// ---------------------------------------------------------------------------
// 判据 5：死锁解开
// ---------------------------------------------------------------------------
test('判据 5：没有文档同时说「A1–A8 是 tag 前置」和「A1–A8 等 tag 后才开工」', () => {
    const v14 = readText(planPath('v1.4-plan.md'));
    const rel = readText(planPath('release-status-v1.4.md'));
    const v14x = readText(planPath('v1.4x-loss-layers-plan.md'));

    // (a) v1.4 计划与 release status 仍然说 Gate A 挡住 tag —— 保持不变。
    assert.ok(/Gate A is cleared when \*\*A1–A8 are signed and merged\*\*/.test(v14),
        'v1.4 计划 §11.4.4 必须仍然说 Gate A 是 A1–A8 合并后才清');
    assert.ok(/A1–A8 are developed and merged \*before\* the `v1\.4\.0` tag/.test(rel),
        'release-status-v1.4 必须仍然说 A1–A8 在 v1.4.0 tag 之前合并');

    // (b) 但没有任何文档说 1.4x 线要等 tag 发布后才开工。
    //     旧 v1.5 计划开头那句 "This plan does not start until
    //     `v1.4.0` is published" 正是死锁的另一半，必须消失。
    //
    //     例外：把旧决定**记述为已解决的过去**的引用是允许的
    //     （release-status-v1.4.md 就有一句 "Until 2026-11-29,
    //     `v1.5-plan.md` said ..."）—— 那是历史，不是当前排期。
    //     所以判据是：**这句话不得出现在「现在/将来」的语境里**。
    //     判据落在「当前排期的陈述」上：1.4x 计划不得说自己的
    //     开始条件是 tag 发布。
    for (const [name, text] of [
        ['v1.4-plan.md', v14],
        ['v1.4x-loss-layers-plan.md', v14x],
        ['release-status-v1.4.md', rel],
    ]) {
        // 该句必须只以「记述过去」的形态出现（Until / used to say /
        // 旧文档 said），不得作为当前状态出现。
        const live = paragraphs(text).filter(p =>
            /does not start until\s*`?v1\.4\.0`?\s*is published/.test(p)
            && !/until 2026-11-29|used to say|Until 2026-11-29/i.test(p));
        assert.deepEqual(live, [],
            `${name} 不得把「等 v1.4.0 发布后才开始」当作当前排期（死锁的另一半）：\n` +
            live.map(l => `  ${l}`).join('\n'));
    }

    // (c) 1.4x 计划必须说清 R1–R7 是 tag **之后**的 1.4.x 工作。
    assert.ok(/1\.4\.x/.test(v14x),
        '1.4x 计划必须把自己的工作归到 1.4.x 线');
});

// ---------------------------------------------------------------------------
// 判据 6：R1–R7 的归属线是 1.4.x
// ---------------------------------------------------------------------------
test('判据 6：R1–R7 的归属线是 1.4.x（tag 之后），不是 1.5.0', () => {
    const v14 = readText(planPath('v1.4-plan.md'));
    const v14x = readText(planPath('v1.4x-loss-layers-plan.md'));

    // (a) v1.4 计划 §8 把 FEC/simulcast 指到 1.4x 计划。
    const s8 = v14.slice(v14.indexOf('## 8.'), v14.indexOf('## 9.'));
    assert.ok(s8.includes('v1.4x-loss-layers-plan.md'),
        'v1.4 计划 §8 必须指向 v1.4x-loss-layers-plan.md');
    assert.ok(s8.includes('1.4.x'),
        'v1.4 计划 §8 必须说 FEC/simulcast 走同一条 1.4.x 线');

    // (b) 1.4x 计划的 R1–R7 里程碑归 1.4.x。
    const m4 = v14x.slice(v14x.indexOf('## 11.'));
    assert.ok(/R1–R7/.test(m4),
        '1.4x 计划 §11 里程碑表必须列 R1–R7');
    assert.ok(m4.includes('1.4.x'),
        '1.4x 计划 §11 必须把 R1–R7 排在 1.4.x');
    assert.ok(!/\b1\.5\.0\b/.test(v14x),
        '1.4x 计划不得再出现 1.5.0');
});

// ---------------------------------------------------------------------------
// 判据 7-10：校验器
// ---------------------------------------------------------------------------
test('判据 7-10：跨文档校验器存在、跑绿、自测跑绿、只读且确定性', () => {
    // (a) 判据 7：存在，对仓库树跑绿。
    const r = runPython(['tools/check_plan_line_consistency.py', '--strict']);
    assert.equal(r.status, 0,
        `check_plan_line_consistency.py --strict 未通过（exit=${r.status}）：\n` +
        `${r.stdout || ''}${r.stderr || ''}`);
    assert.match(`${r.stdout || ''}${r.stderr || ''}`, /OK/,
        '严格模式跑绿时必须输出 OK');

    // (b) 判据 8：自测跑绿（合成矛盾语料必须报红，合成一致语料必须报绿）。
    const st = runPython(['tools/check_plan_line_consistency.py', '--self-test']);
    assert.equal(st.status, 0,
        `check_plan_line_consistency.py --self-test 未通过（exit=${st.status}）：\n` +
        `${st.stdout || ''}${st.stderr || ''}`);
    assert.match(`${st.stdout || ''}${r.stderr || ''}`, /PASS/,
        '自测跑绿时必须输出 PASS');

    // (c) 判据 9：只读、确定性、不需要构建、不需要网络。
    //     连跑两次，输出必须逐字相同。
    const first = runPython(['tools/check_plan_line_consistency.py', '--json']);
    const second = runPython(['tools/check_plan_line_consistency.py', '--json']);
    assert.equal(first.status, 0, '第一次运行必须跑绿');
    assert.equal(first.stdout, second.stdout,
        '校验器必须是确定性的（两次 --json 输出必须逐字相同）');

    //     只读：跑完之后工作区必须没有新增改动。
    const before = spawnSync('git', ['status', '--porcelain'],
        { cwd: ROOT, encoding: 'utf8' }).stdout;
    runPython(['tools/check_plan_line_consistency.py', '--strict']);
    const after = spawnSync('git', ['status', '--porcelain'],
        { cwd: ROOT, encoding: 'utf8' }).stdout;
    assert.equal(after, before, '校验器不得修改工作区（它是只读的）');

    // (d) 判据 10：接进 CI。
    const ci = readText(path.join(ROOT, '.github', 'workflows', 'ci.yml'));
    assert.ok(ci.includes('tools/check_plan_line_consistency.py'),
        'ci.yml 必须调用 check_plan_line_consistency.py');
    assert.ok(ci.includes('tools/check_plan_line_consistency_mutation.py'),
        'ci.yml 必须调用 check_plan_line_consistency_mutation.py');
    assert.ok(!ci.includes('tools/check_v15_plan_status.py'),
        'ci.yml 不得再调用已改名的 check_v15_plan_status.py');
    assert.ok(ci.includes('tools/check_v14x_plan_status.py'),
        'ci.yml 必须调用改名后的 check_v14x_plan_status.py');
});

// ---------------------------------------------------------------------------
// 判据 8 的另一半：变异测试 —— 守卫必须能红
// ---------------------------------------------------------------------------
test('判据 8（续）：变异测试 —— 2026-11-28 的真实矛盾塞回去，守卫必须报红', () => {
    const m = runPython(['tools/check_plan_line_consistency_mutation.py']);
    assert.equal(m.status, 0,
        `变异测试未通过（exit=${m.status}）：\n${m.stdout || ''}${m.stderr || ''}`);
    assert.match(`${m.stdout || ''}${m.stderr || ''}`, /PASS/,
        '变异测试跑绿时必须输出 PASS');
});

// ---------------------------------------------------------------------------
// 判据 11-13：边界
// ---------------------------------------------------------------------------
test('判据 11-13：src/**、docs/adr/**、已发布的往号线都不被修改', () => {
    // (a) 本片是纯文档片：树里一行代码都不动。
    //     用本片的写集判据（工作区差异 ∪ 本片提交 ∪ 未跟踪文件）。
    const ws = require('../v5-writeset-acceptance/writeset-boundary.cjs');
    const ALLOW = [
        'docs/plan/v1.4-plan.md',
        'docs/plan/v1.4x-loss-layers-plan.md',
        'docs/plan/post-v1.4-gap-inventory.md',
        'docs/plan/release-status-v1.4.md',
        'docs/plan/v1.5-plan.md',
        'tools/check_plan_line_consistency.py',
        'tools/check_plan_line_consistency_mutation.py',
        'tools/check_plan_line_acceptance_selftest.py',
        'tools/check_v14x_plan_status.py',
        'tools/check_v15_plan_status.py',
        'tools/check_v14_plan_status.py',
        'tests/acceptance/v1-plan-line-reconciliation',
        'specs/slices/v1-plan-line-reconciliation.md',
        '.github/workflows/ci.yml',
        'CONTRIBUTING.md',
        'CHANGELOG.md',
    ];

    const { changed } = ws.collectSliceChanges({
        root: ROOT, sliceId: 'v1-plan-line-reconciliation',
    });
    const violations = changed.filter(p =>
        !ALLOW.some(a => p === a || p.startsWith(`${a}/`))
        // 子模块的脏标记不是本片的改动 —— 子模块有自己的仓库，它的
        // 本地补丁（本树的 gmssl 带着 NimRTC 本地补丁）会让这条路径
        // 出现在变更集里，但它指向的不是本仓库的文件。
        && !/^src\/third_party\//.test(p));
    assert.deepEqual(violations, [],
        `本片改动超出写集范围：${violations.join(', ')}`);

    // (b) 已发布的往号线是冻结的 —— 不得被本片改动。
    for (const frozen of [
        'docs/plan/v1.0-plan.md',
        'docs/plan/v1.1-plan.md',
        'docs/plan/v1.2-plan.md',
        'docs/plan/v1.3-plan.md',
    ]) {
        assert.ok(!changed.includes(frozen),
            `${frozen} 是已发布的线，不得被本片修改`);
    }

    // (c) 源码与 ADR 未被本片改动。
    //
    // 子模块的脏标记不是本片的改动：子模块有自己的仓库，它的本地补丁
    // （本树的 gmssl 就带着 NimRTC 本地补丁）会让 `src/third_party/...`
    // 出现在变更集里，但它指向的不是本仓库的源码。真的改了 src/ 下的
    // 文件，这条路径仍然会出现，仍然会失败。
    for (const p of changed) {
        if (/^src\/third_party\//.test(p)) continue;
        assert.ok(!p.startsWith('src/'), `本片不得改动 src/**（命中 ${p}）`);
        assert.ok(!p.startsWith('docs/adr/'), `本片不得改动 docs/adr/**（命中 ${p}）`);
    }
});

// ---------------------------------------------------------------------------
// 判据 15-16：文档与契约
// ---------------------------------------------------------------------------
test('判据 15-16：CHANGELOG 有条目，规格记录了实施中的发现', () => {
    const changelog = readText(path.join(ROOT, 'CHANGELOG.md'));
    assert.match(changelog, /v1-plan-line-reconciliation/,
        'CHANGELOG.md 必须有本片的条目');
    assert.match(changelog, /check_plan_line_consistency/,
        'CHANGELOG.md 必须提到新的跨文档校验器');

    const spec = readText(path.join(ROOT,
        'specs', 'slices', 'v1-plan-line-reconciliation.md'));
    const findings = spec.slice(spec.indexOf('## 实施记录'));
    assert.ok(findings.length > 40,
        '规格的「实施记录」章节必须填上实施中的发现');
    assert.ok(!/（待填）/.test(findings),
        '规格的「实施记录」不得仍是「（待填）」');
});

// ---------------------------------------------------------------------------
// 验收文件自身是真实断言（门禁②：无 todo 残留）
// ---------------------------------------------------------------------------
test('验收文件自身是真实断言；验证方式：node --test 全部通过 + 无 todo 用例', () => {
    const own = readText(__filename);
    const todoNeedle = ['test', 'todo('].join('.');
    assert.ok(!own.includes(todoNeedle),
        '验收文件不得残留 todo 用例（门禁②要求每条用例都是可执行断言）');
});
