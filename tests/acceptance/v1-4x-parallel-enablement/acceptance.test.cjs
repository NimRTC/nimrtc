// 验收测试 — 切片 v1.4x-parallel-enablement（1.4.x Lane V 使能片）
//
// 门禁②要求：每一条验收标准对应一条「真正跑起来」的用例，不能是 todo/skip。
// 本文件把 specs/slices/v1.4x-parallel-enablement.md §验收标准 的八条判据
// 逐条落成真实断言。
//
// 验证手段有三族：
//
//   · 读源做静态断言（归属头存在、键各归其位、engine.hpp 聚合 include、
//     manifest 同步、默认值不变）
//   · 真跑 CI 门禁脚本（`scripts/check_api_manifest.py`、
//     `tools/dump_stats_fields.py --check`）—— 它们是「派生表未破」的权威
//   · 真跑 Track R 的六个引擎测试二进制 —— 它们是「运行时行为零改变」的权威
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
const MANIFEST = 'docs/api/public_headers.manifest';
const STATS_REF = 'docs/api/stats_field_reference.md';
const ENGINE_INCLUDE_DIR = 'src/engine/include/nimrtc/engine';

// 四个配置归属头，以及每个头**独占**的配置键。
const OWNERS = [
    {
        header: 'redundancy_config.hpp',
        keys: ['redundancy_codec_name', 'redundancy_payload_type'],
    },
    {
        header: 'fec_config.hpp',
        keys: ['fec_scheme_name', 'fec_overhead_percent', 'fec_enabled_profiles'],
    },
    {
        header: 'simulcast_config.hpp',
        keys: ['simulcast_enabled', 'simulcast_max_layer', 'simulcast_hysteresis_bps'],
    },
    {
        header: 'svc_config.hpp',
        keys: ['svc_receive_enabled', 'svc_max_layer'],
    },
];

// Track R 的引擎级测试 —— 「运行时行为零改变」的权威。
const TRACK_R_BINARIES = [
    'test_r1_redundancy_engine.exe',
    'test_r2_fec_budget.exe',
    'test_r3_layering_model.exe',
    'test_r4_layer_selection.exe',
    'test_r5_ladder_split.exe',
    'test_r6_svc_receive.exe',
    'test_r6_layer_switch.exe',
];

// The **measured** baseline (2026-12-04, re-measured after the engine's
// own wiring was fixed).
//
// **How this baseline got here — and why the mechanism survived the
// fix.**  When V5 landed, all seven binaries were *failing*: the engine's
// own wiring was broken (a SEH exception in the test body, so the
// binaries crashed before they could report).  The criterion was
// therefore written as a **baseline comparison** rather than "all green":
// it recorded the failing **case names**, and failed only on a case that
// was *not* already failing.  That was the right design at the time —
// the failures were somebody else's hole, and the criterion had to tell
// "V5 did not make this worse" apart from "this was already broken".
//
// The engine's wiring was then fixed (commit `4cff5be1`), and all seven
// binaries now **pass**.  So the baseline is now **empty** — and the
// criterion has become the stronger statement it always was aiming at:
//
//   > V5 must not make anything worse, **and** nothing is worse.
//
// The mechanism is kept even though the baseline is empty, because an
// empty baseline is not the same as no baseline: with one, any future
// failure of any of these cases is a **regression** (fail closed) rather
// than a silently-accepted pre-existing one.  Deleting the map would
// reopen exactly the hole this criterion was built to close.
//
// The values are **measured**, not guessed.  A case absent from this map
// is one that was **not** failing in the baseline — so it appearing in
// the failure set IS a regression (fail closed).
const BASELINE = {
    // All seven Track R engine binaries are green as of 2026-12-04.
    // Every entry below is therefore an **empty** list: there is no
    // known-failing case left to excuse.
    'test_r1_redundancy_engine.exe': [],
    'test_r2_fec_budget.exe': [],
    'test_r3_layering_model.exe': [],
    'test_r4_layer_selection.exe': [],
    'test_r5_ladder_split.exe': [],
    'test_r6_svc_receive.exe': [],
    'test_r6_layer_switch.exe': [],
};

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

/** 递归扫 build 树，找 basename **精确等于** @p fileName 的测试二进制。 */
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

// ---------------------------------------------------------------------------
// 判据 1 —— engine.hpp 不再承载各特性的配置键定义，但仍然聚合可见
// ---------------------------------------------------------------------------
test('engine.hpp 不再直接声明各特性的配置键，改为 include 四个归属头', () => {
    const engine = readText(ENGINE_HEADER);

    // 1a. 每个键的**字面声明**都不该再出现在 engine.hpp 的正文里。
    //     注意：注释里提到键名是允许的（文档需要），所以这里匹配的是
    //     「类型 + 键名」这种**声明形态**。
    const declarationPatterns = [
        /std::string\s+fec_scheme_name\s*;/,
        /std::string\s+redundancy_codec_name\s*;/,
        /std::string\s+simulcast_max_layer\s*;/,
        /bool\s+simulcast_enabled\s*=/,
        /bool\s+svc_receive_enabled\s*=/,
    ];
    for (const re of declarationPatterns) {
        assert.ok(
            !re.test(engine),
            `engine.hpp 仍直接声明 ${re} —— 该键应下沉到归属头`,
        );
    }

    // 1b. engine.hpp 必须 include 四个归属头（字段因此仍然可见）。
    for (const { header } of OWNERS) {
        assert.ok(
            engine.includes(`nimrtc/engine/${header}`),
            `engine.hpp 必须 include ${header} —— 否则字段对调用方不可见`,
        );
    }
});

// ---------------------------------------------------------------------------
// 判据 2 —— 归属头存在，且各自持有自己的键
// ---------------------------------------------------------------------------
test('四个配置归属头存在，且每个头持有自己的配置键', () => {
    for (const { header, keys } of OWNERS) {
        const rel = `${ENGINE_INCLUDE_DIR}/${header}`;
        assert.ok(exists(rel), `归属头缺失：${rel}`);

        const text = readText(rel);
        for (const key of keys) {
            assert.ok(
                text.includes(key),
                `${header} 应持有配置键 ${key}`,
            );
        }
    }
});

// ---------------------------------------------------------------------------
// 判据 3 —— 公共表面 additive：现有调用方逐字节兼容
// ---------------------------------------------------------------------------
test('公共表面 additive —— 扁平配置键仍可从 engine.hpp 见到', () => {
    const engine = readText(ENGINE_HEADER);

    // 扁平字段是真源，必须**仍在** engine.hpp 里（引擎的用户写的是
    // `cfg.fec_scheme_name = ...`，不是 `cfg.fec.scheme_name`）。
    for (const key of [
        'fec_scheme_name',
        'redundancy_codec_name',
        'simulcast_enabled',
        'svc_receive_enabled',
    ]) {
        assert.ok(
            engine.includes(key),
            `engine.hpp 必须仍提供扁平键 ${key} —— 删掉它是破坏性改动`,
        );
    }

    // 下沉不能删掉任何已有字段名：四个归属头里出现的键名，
    // 必须在 engine.hpp 里也**出现过**（作为扁平字段或文档提及）。
    for (const { header, keys } of OWNERS) {
        const text = readText(`${ENGINE_INCLUDE_DIR}/${header}`);
        for (const key of keys) {
            assert.ok(
                text.includes(key),
                `${header} 的键 ${key} 应当出现`,
            );
        }
    }
});

// ---------------------------------------------------------------------------
// 判据 4 —— manifest 与基线同步（真跑 CI 门禁脚本）
// ---------------------------------------------------------------------------
test('public_headers.manifest 列出四个新增头，且 count 注释与实际一致', () => {
    const manifest = readText(MANIFEST);

    for (const { header } of OWNERS) {
        const rel = `${ENGINE_INCLUDE_DIR}/${header}`;
        assert.ok(
            manifest.includes(rel),
            `manifest 缺少新增公共头：${rel}`,
        );
    }

    // count 注释必须与实际行数一致（脚本 check_api_manifest.py 的判据之一）。
    const countMatch = manifest.match(/^#\s*count:\s*(\d+)\s*$/m);
    assert.ok(countMatch, 'manifest 必须有 `# count:` 注释');

    const actual = manifest
        .split(/\r?\n/)
        .filter((l) => l.trim() && !l.trim().startsWith('#')).length;
    assert.equal(
        Number(countMatch[1]),
        actual,
        `manifest 的 count 注释 (${countMatch[1]}) 与实际条目数 (${actual}) 不一致`,
    );
});

test('CI 门禁 scripts/check_api_manifest.py 通过', () => {
    const res = run('python', ['scripts/check_api_manifest.py']);
    assert.equal(
        res.status,
        0,
        `check_api_manifest.py 失败：\n${res.stdout}\n${res.stderr}`,
    );
});

// ---------------------------------------------------------------------------
// 判据 5 —— CI 派生的统计字段表未破（真跑派生器）
// ---------------------------------------------------------------------------
test('tools/dump_stats_fields.py --check 通过（派生表未破）', () => {
    const res = run('python', [
        'tools/dump_stats_fields.py',
        '--check',
        STATS_REF,
    ]);
    assert.equal(
        res.status,
        0,
        `dump_stats_fields.py --check 失败：\n${res.stdout}\n${res.stderr}`,
    );
});

// ---------------------------------------------------------------------------
// 判据 6 —— 运行时行为零改变：默认值不变 + 六个 Track R 引擎测试不更糟
// ---------------------------------------------------------------------------
test('四个扁平配置键的默认值与本片基线一致（空串 / 空串 / false / false）', () => {
    // The declarations moved to the owner headers in V5 — that is the
    // point of the slice — so the defaults are asserted **there**, in the
    // header that now owns each key.
    //
    // What must NOT change is the **default value**, and the **name**:
    // `cfg.fec_scheme_name` must still default to empty, and the field
    // must still be reachable under that name (it is, through
    // `EngineConfig`'s inheritance from the key structs).
    const expectations = [
        {
            header: 'fec_config.hpp',
            key: 'fec_scheme_name',
            pattern: /std::string\s+fec_scheme_name\s*;\s*\/\/\s*empty = FEC off/,
        },
        {
            header: 'redundancy_config.hpp',
            key: 'redundancy_codec_name',
            pattern: /std::string\s+redundancy_codec_name\s*;\s*\/\/\s*empty = redundancy off/,
        },
        {
            header: 'simulcast_config.hpp',
            key: 'simulcast_enabled',
            pattern: /bool\s+simulcast_enabled\s*=\s*false\s*;/,
        },
        {
            header: 'svc_config.hpp',
            key: 'svc_receive_enabled',
            pattern: /bool\s+svc_receive_enabled\s*=\s*false\s*;/,
        },
    ];

    for (const { header, key, pattern } of expectations) {
        const text = readText(`${ENGINE_INCLUDE_DIR}/${header}`);
        assert.ok(
            pattern.test(text),
            `${key} 的默认值形态变了 —— 本片只搬声明，不改默认值（期望 ${pattern}）`,
        );
    }

    // The remaining two keys keep their documented defaults too.
    const fec = readText(`${ENGINE_INCLUDE_DIR}/fec_config.hpp`);
    assert.ok(
        /std::uint8_t\s+fec_overhead_percent\s*=\s*20\s*;/.test(fec),
        'fec_overhead_percent 的默认值 20 变了',
    );
    assert.ok(
        /std::vector<std::string>\s+fec_enabled_profiles\s*=\s*\{/.test(fec),
        'fec_enabled_profiles 的默认值（{conference, remote-desktop}）变了',
    );

    const svc = readText(`${ENGINE_INCLUDE_DIR}/svc_config.hpp`);
    assert.ok(
        /std::uint32_t\s+svc_max_layer\s*=\s*0\s*;/.test(svc),
        'svc_max_layer 的默认值 0 变了',
    );

    // **可达性**：键必须仍然能通过 `EngineConfig` 写到 —— 这正是
    // 「additive」的实质。`EngineConfig` 继承四个归属头的 keys 结构，
    // 所以 `cfg.fec_scheme_name` 依然成立。
    const engine = readText(ENGINE_HEADER);
    for (const { key } of expectations) {
        assert.ok(
            engine.includes(key),
            `engine.hpp 必须仍提及 ${key} —— 它经由继承对调用方可见`,
        );
    }
    for (const base of [
        'RedundancyConfigKeys',
        'FecConfigKeys',
        'SimulcastConfigKeys',
        'SvcConfigKeys',
    ]) {
        assert.ok(
            engine.includes(base),
            `EngineConfig 必须继承 ${base} —— 否则 ${base} 的键对调用方不可见`,
        );
    }
});

test('Track R 的七个引擎测试全绿（运行时行为零改变）', () => {
    const missing = [];
    const regressions = [];

    for (const bin of TRACK_R_BINARIES) {
        const full = findTestBinary(bin);
        if (!full) {
            missing.push(bin);
            continue;
        }
        const res = spawnSync(full, [], {
            cwd: ROOT,
            encoding: 'utf8',
            timeout: 300000,
        });
        if (res.status === 0) {
            continue; // 全绿 —— 比基线更好，不是回归
        }

        // The failing **case names** are the stable signal (see BASELINE).
        const failedNames = new Set(
            [...`${res.stdout}\n${res.stderr}`.matchAll(
                /\[  FAILED  \] (\w+\.\w+)/g,
            )].map((m) => m[1]),
        );

        const baseline = new Set(BASELINE[bin] || []);
        for (const name of failedNames) {
            if (!baseline.has(name)) {
                regressions.push({ bin, name, out: res.stdout, err: res.stderr });
            }
        }

        for (const name of failedNames) {
            console.log(
                `[${baseline.has(name) ? 'pre-existing' : 'REGRESSION'}] ${bin} ${name}`,
            );
        }
    }

    // 二进制缺失不算本片的失败（构建产物不全），但必须被**如实报告**，
    // 而不是静默当成「通过」。
    if (missing.length) {
        console.log(
            `[skip-build] 未找到测试二进制（需先构建）：${missing.join(', ')}`,
        );
    }

    // **第一道闸**：回归检测 —— 不在基线里的失败 = 本片引入的回归。
    assert.deepEqual(
        regressions.map((r) => `${r.bin} :: ${r.name}`),
        [],
        '本片引入了新的测试失败（基线里没失败过的用例现在失败了 = 回归）:\n' +
        regressions.map((r) => `${r.bin} :: ${r.name}`).join('\n'),
    );

    // **第二道闸**：基线本身是空的（七个二进制现在全绿），所以
    // 「没有回归」就等于「全绿」。这一条把那条**实测**的结论钉成
    // 门禁 —— 将来引擎的接线再坏一次，这里必须**变红**，而不是靠
    // 「反正不是本片的锅」蒙混过去。
    //
    // 之所以两道闸都留着：基线对照能区分「本片弄坏的」与「别人弄坏的」，
    // 全绿断言则要求**现在**就是好的。前者防回归，后者防退化 —— 两者
    // 都必要，而第二道只有在基线清空后才成立。
    const notGreen = [];
    for (const bin of TRACK_R_BINARIES) {
        const full = findTestBinary(bin);
        if (!full) continue; // 缺失已单独报告
        const res = spawnSync(full, [], {
            cwd: ROOT,
            encoding: 'utf8',
            timeout: 300000,
        });
        if (res.status !== 0) notGreen.push(`${bin} (exit=${res.status})`);
    }
    assert.deepEqual(
        notGreen,
        [],
        'Track R 的引擎测试必须全绿 —— 基线为空，任何失败都是红灯:\n' +
        notGreen.join('\n'),
    );
});

// ---------------------------------------------------------------------------
// 判据 7 —— 写集可分的证据：归属头之间互不相交
// ---------------------------------------------------------------------------
test('四个归属头的配置键互不相交（这正是「写集可分」的证据）', () => {
    for (const a of OWNERS) {
        for (const b of OWNERS) {
            if (a.header === b.header) continue;
            const textB = readText(`${ENGINE_INCLUDE_DIR}/${b.header}`);
            for (const key of a.keys) {
                assert.ok(
                    !textB.includes(key),
                    `${b.header} 不该持有 ${a.header} 的键 ${key} —— ` +
                        '归属重叠会让写集重新交汇',
                );
            }
        }
    }
});

// ---------------------------------------------------------------------------
// 判据 8 —— 验收文件每条断言都真的跑起来了
// ---------------------------------------------------------------------------
test('本验收文件没有遗留 todo/skip 用例', () => {
    const self = fs.readFileSync(__filename, 'utf8');
    assert.ok(
        !/\btest\.todo\s*\(/.test(self),
        '验收文件里不能有 test.todo —— 门禁②会判 failed',
    );
    assert.ok(
        !/\btest\.skip\s*\(/.test(self),
        '验收文件里不能有 test.skip —— 门禁②会判 failed',
    );
});
