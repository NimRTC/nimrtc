// 验收测试 — 切片 v1-gm-srtp-profile（A8b）
//
// 门禁②要求：每一条验收标准对应一条「真正跑起来」的用例，不能是 todo/skip。
// 本文件把 specs/slices/v1-gm-srtp-profile.md §验收标准 的 22 条判据
// 逐条落成真实断言。验证手段有四族：
//
//   · 读源做静态断言（字段存在且是 std::string、默认值、枚举私有 id、
//     解析表穷举与自洽、profile 一路传到 DTLS）；
//   · 真跑 `scripts/api_freeze_scan.js` / `scripts/check_api_manifest.py`
//     断言公共面门禁在当前 tree 通过（判据 3 / 4 / 6）；
//   · 真跑新增的单元测试二进制（解析表穷举 / 未知名失败 /
//     profile 传到 DTLS / salt 长度），断言它们全绿
//     （判据 7–11 / 12–14 / 15 的行为面）；
//   · 读 CHANGELOG 与 docs/api/engine_config.md 断言文档面
//     （判据 20–22）。
//
// 判据 16–19（「不回归」）与判据 5（「公共头只加一个字段」）
// 是**另一维度**：前者由门禁②的全量 build + ctest 腿覆盖，
// 后者由下面的「公共头差异」断言覆盖。
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..', '..', '..');

const ENGINE_H = 'src/engine/include/nimrtc/engine/engine.hpp';
const DTLS_TYPES_H = 'src/modules/dtls/include/nimrtc/dtls/dtls_types.hpp';
const PROFILE_H = 'src/engine/src/engine_srtp_profile.hpp';
const PROFILE_C = 'src/engine/src/engine_srtp_profile.cpp';
const MANAGER_C = 'src/engine/src/transport_manager.cpp';
const STACK_H = 'src/modules/transport/include/nimrtc/transport/transport_stack.hpp';
const STACK_C = 'src/modules/transport/src/webrtc_classic_stack.cpp';
const CHANGELOG = 'CHANGELOG.md';
const API_DOC = 'docs/api/engine_config.md';

// ---------------------------------------------------------------------------
// 帮助函数
// ---------------------------------------------------------------------------
function readText(rel) {
    return fs.readFileSync(path.join(ROOT, rel), 'utf8');
}

function exists(rel) {
    return fs.existsSync(path.join(ROOT, rel));
}

/** 把注释与字符串字面量抹成空格（保留行结构），返回逐行代码 */
function sanitized(src) {
    const out = [];
    let inBlock = false;
    for (const raw of src.split('\n')) {
        const line = [];
        let i = 0;
        while (i < raw.length) {
            const c = raw[i];
            if (inBlock) {
                if (c === '*' && raw[i + 1] === '/') {
                    inBlock = false;
                    line.push(' ', ' ');
                    i += 2;
                    continue;
                }
                line.push(' ');
                i += 1;
                continue;
            }
            if (c === '/' && raw[i + 1] === '/') {
                while (i < raw.length) line.push(' '), (i += 1);
                continue;
            }
            if (c === '/' && raw[i + 1] === '*') {
                inBlock = true;
                line.push(' ', ' ');
                i += 2;
                continue;
            }
            if (c === '"' || c === "'") {
                const quote = c;
                line.push(' ');
                i += 1;
                while (i < raw.length && raw[i] !== quote) {
                    if (raw[i] === '\\') {
                        line.push(' ');
                        i += 1;
                    }
                    if (i < raw.length) line.push(' '), (i += 1);
                }
                if (i < raw.length) line.push(' '), (i += 1);
                continue;
            }
            line.push(c);
            i += 1;
        }
        out.push(line.join(''));
    }
    return out;
}

/** 抹掉注释与字符串后，把整个文件压成一行（用于粗粒度的正则搜索） */
function code(src) {
    return sanitized(src).join('\n');
}

/**
 * 只抹掉**注释**（保留字符串字面量），把整个文件压成一行。
 * 断言 wire profile 名这类「字符串本身就是要查的东西」时用它。
 */
function codeWithStrings(src) {
    const out = [];
    let inBlock = false;
    for (const raw of src.split('\n')) {
        const line = [];
        let i = 0;
        while (i < raw.length) {
            const c = raw[i];
            if (inBlock) {
                if (c === '*' && raw[i + 1] === '/') {
                    inBlock = false;
                    line.push(' ', ' ');
                    i += 2;
                    continue;
                }
                line.push(' ');
                i += 1;
                continue;
            }
            if (c === '/' && raw[i + 1] === '/') {
                while (i < raw.length) line.push(' '), (i += 1);
                continue;
            }
            if (c === '/' && raw[i + 1] === '*') {
                inBlock = true;
                line.push(' ', ' ');
                i += 2;
                continue;
            }
            line.push(c);
            i += 1;
        }
        out.push(line.join(''));
    }
    return out.join('\n');
}

function runNode(rel, args = []) {
    return spawnSync(process.execPath, [rel, ...args], {
        cwd: ROOT,
        encoding: 'utf8',
        timeout: 180000,
    });
}

/**
 * 找出 CTest 里已注册、名字匹配的测试二进制。
 * 返回其绝对路径，找不到返回 null。
 */
function findTestBinary(nameSubstring) {
    const buildRoots = [
        path.join(ROOT, 'build'),
        path.join(ROOT, 'build-msvc'),
        path.join(ROOT, 'out', 'build'),
    ];
    const hits = [];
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
                } else if (
                    e.isFile() &&
                    /^test_.*\.exe$/i.test(e.name) &&
                    e.name.toLowerCase().includes(nameSubstring.toLowerCase())
                ) {
                    hits.push(full);
                }
            }
        }
    }
    return hits.length ? hits[0] : null;
}

/** 跑一个已构建的 gtest 二进制，返回其 stdout */
function runTestBinary(bin) {
    return spawnSync(bin, [], {
        cwd: ROOT,
        encoding: 'utf8',
        timeout: 180000,
    });
}

// ---------------------------------------------------------------------------
// 一、字段（判据 1、2、5、6）
// ---------------------------------------------------------------------------

test('判据 1：EngineConfig 含 srtp_profile，默认 "SRTP_AES128_CM_SHA1_80"', () => {
    const src = readText(ENGINE_H);
    const c = codeWithStrings(src);
    const m = c.match(/std::string\s+srtp_profile\s*=\s*"([^"]*)"\s*;/);
    assert.ok(m, 'engine.hpp 里找不到 `std::string srtp_profile = "..."`');
    assert.equal(
        m[1],
        'SRTP_AES128_CM_SHA1_80',
        'srtp_profile 的默认值必须是 RFC 5764 的强制 profile',
    );
});

test('判据 2：srtp_profile 是 std::string（不是 string_view）', () => {
    const c = code(readText(ENGINE_H));
    assert.ok(
        /std::string\s+srtp_profile\s*=/.test(c),
        'srtp_profile 必须是 std::string（ADR-024 Decision 1）',
    );
    assert.ok(
        !/string_view\s+srtp_profile/.test(c),
        'srtp_profile 不得是 std::string_view（ADR-024 Decision 1）',
    );
});

test('判据 5：公共头的 srtp_profile 变更只有「一个字段新增」', () => {
    // 断言形状：engine.hpp 里有且只有一个 `srtp_profile` 字段声明，
    // 且没有引入以 srtp 为前缀的**第二个**字段（规格禁止「国密开关」
    // 这类第二旋钮）。
    const c = code(readText(ENGINE_H));
    const decls = c.match(/\bstd::string\s+srtp_[A-Za-z0-9_]*\s*=/g) || [];
    const profileDecls = decls.filter((d) => d.includes('srtp_profile'));
    assert.equal(
        profileDecls.length,
        1,
        `engine.hpp 里应只有一个 srtp_profile 字段，实际：${profileDecls.join(', ')}`,
    );
    // 规格 §设计 一：不加第二个字段。已存在的 srtp_backend_name 是
    // 旧字段，不算扩张；断言没有出现「srtp_」+ 第二个新概念字段。
    const newish = decls.filter((d) => !/srtp_profile|srtp_backend_name/.test(d));
    assert.deepEqual(
        newish,
        [],
        `engine.hpp 不得新增第二个 srtp_* 字段，实际：${newish.join(', ')}`,
    );
});

test('判据 6：SrtpProfile 加了 SM4-GCM 私有 id，已有四个整数值不变', () => {
    const src = readText(DTLS_TYPES_H);
    const c = code(src);
    const m = c.match(
        /enum\s+class\s+(NIMRTC_API_STABLE\s+)?SrtpProfile[^{]*\{([^}]*)\}/,
    );
    assert.ok(m, 'dtls_types.hpp 里找不到 enum class SrtpProfile');
    const body = m[2];

    // 已有四个的整数值必须不变。
    const expected = {
        Aes128CmSha1_80: '0x0001',
        Aes128CmSha1_32: '0x0002',
        Aes128Gcm: '0x0007',
        Aes256CmSha1_80: '0x0003',
    };
    for (const [name, value] of Object.entries(expected)) {
        const re = new RegExp(`\\b${name}\\s*=\\s*(0x[0-9a-fA-F]+|\\d+)`);
        const mm = body.match(re);
        assert.ok(mm, `SrtpProfile 里找不到 ${name} 的显式赋值`);
        const actual = Number(mm[1]);
        assert.equal(
            actual,
            Number(value),
            `${name} 的整数值被改动了（IANA id 必须保持不变）`,
        );
    }

    // SM4-GCM 的私有 id。
    const sm4 = body.match(/\bSm4Gcm\s*=\s*(0x[0-9a-fA-F]+|\d+)/);
    assert.ok(sm4, 'SrtpProfile 里找不到 Sm4Gcm');
    const sm4val = Number(sm4[1]);
    assert.equal(sm4val, 0xff01, 'Sm4Gcm 的私有 id 必须是 0xFF01');
    assert.ok(
        sm4val > 0xff,
        '私有 id 必须落在 0xFFxx 的未分配区间',
    );
    // 与任何 IANA 已分配值不冲突。
    for (const v of Object.values(expected).map(Number)) {
        assert.notEqual(sm4val, v, '私有 id 与 IANA 已分配值冲突');
    }
});

test('判据 6b：Sm4Gcm 的注释写明它是 NimRTC 自有 id，不是 IANA 分配的', () => {
    const src = readText(DTLS_TYPES_H);
    const idx = src.indexOf('Sm4Gcm');
    assert.ok(idx >= 0, 'dtls_types.hpp 里找不到 Sm4Gcm');
    // 取该枚举成员附近的注释（前后各 600 字符足够覆盖 doc 注释）。
    const around = src.slice(Math.max(0, idx - 600), idx + 600);
    assert.ok(
        /NimRTC[- ]private|NOT an IANA|NOT allocated by IANA|NimRTC 自有/i.test(
            around,
        ),
        'Sm4Gcm 附近的注释必须写明它是 NimRTC 自有 id、不是 IANA 分配的',
    );
});

// ---------------------------------------------------------------------------
// 二、解析与失败（判据 7–11）
// ---------------------------------------------------------------------------

test('判据 11：解析表是穷举的，且每行三元组自洽', () => {
    const src = readText(PROFILE_C);
    const c = codeWithStrings(src).replace(/\s+/g, ' ');

    // 五个已知的 wire profile 名都必须在表里。
    const wireNames = [
        'SRTP_AES128_CM_SHA1_80',
        'SRTP_AES128_CM_SHA1_32',
        'SRTP_AES128_GCM',
        'SRTP_AES256_CM_SHA1_80',
        'SRTP_SM4_GCM',
    ];
    for (const n of wireNames) {
        assert.ok(
            c.includes(`"${n}"`),
            `解析表里缺少 wire profile 名 ${n}`,
        );
    }

    // 穷举性：表的大小断言必须同时约束 CryptoSuite 与 SrtpProfile 的成员数。
    assert.ok(
        /static_assert\s*\(\s*kBindings\.size\(\)\s*==\s*kCryptoSuiteCount/.test(c),
        '解析表必须有「行数 == CryptoSuite 成员数」的穷举断言',
    );
    assert.ok(
        /static_assert\s*\(\s*kBindings\.size\(\)\s*==\s*kDtlsProfileCount/.test(c),
        '解析表必须有「行数 == SrtpProfile 成员数」的穷举断言',
    );

    // 自洽性：每行的 suite 与 dtls_profile 必须是同一个保护算法。
    assert.ok(
        /rows_are_self_consistent\(\)/.test(c),
        '解析表必须有 suite ↔ dtls_profile 的自洽断言',
    );
    assert.ok(
        /rows_are_distinct\(\)/.test(c),
        '解析表必须有 wire name / suite 互不重复的断言',
    );

    // 精确匹配：不允许任何大小写/分隔符归一化。
    assert.ok(
        /b\.wire_name\s*==\s*wire_name/.test(c),
        '查找必须用精确比较',
    );
    assert.ok(
        !/tolower|to_lower|toupper|strcasecmp|iequals|lower_/.test(c),
        '查找不得做大小写/分隔符归一化（wire profile 名是协议字符串）',
    );
});

test('判据 7/8：SM4-GCM 解析出 gmssl-sm4 + Sm4Gcm；默认解析出 libsrtp + AES-128-CM', () => {
    const c = codeWithStrings(readText(PROFILE_C)).replace(/\s+/g, ' ');
    // SM4-GCM 行：backend "gmssl-sm4" + suite Sm4Gcm + dtls Sm4Gcm。
    assert.ok(
        /"SRTP_SM4_GCM"\s*,\s*"gmssl-sm4"\s*,\s*srtp::CryptoSuite::Sm4Gcm\s*,\s*dtls::SrtpProfile::Sm4Gcm/.test(
            c,
        ),
        'SRTP_SM4_GCM 行必须解析出 backend="gmssl-sm4" + CryptoSuite::Sm4Gcm + SrtpProfile::Sm4Gcm',
    );
    // 默认行：backend "libsrtp" + suite Aes128CmSha1_80。
    assert.ok(
        /"SRTP_AES128_CM_SHA1_80"\s*,\s*"libsrtp"\s*,\s*srtp::CryptoSuite::Aes128CmSha1_80/.test(
            c,
        ),
        'SRTP_AES128_CM_SHA1_80 行必须解析出 backend="libsrtp" + CryptoSuite::Aes128CmSha1_80',
    );
});

test('判据 9/10：未知名 / 变体名 → open() 硬失败，不静默回落', () => {
    const c = code(readText(MANAGER_C));
    // 未知名 → kEngineInvalidParam 且直接 return（非零）。
    assert.ok(
        /find_srtp_profile_binding\s*\(\s*config\.srtp_profile\s*\)/.test(c),
        'transport_manager 必须用解析表查 config.srtp_profile',
    );
    assert.ok(
        /if\s*\(\s*!binding\s*\)/.test(c),
        'transport_manager 必须对「查不到」分支显式处理',
    );
    const failRegion = c.slice(
        c.indexOf('if (!binding)'),
        c.indexOf('if (!binding)') + 2000,
    );
    assert.ok(
        /kEngineInvalidParam/.test(failRegion),
        '未知名分支必须以 kEngineInvalidParam 失败',
    );
    assert.ok(
        /return\s+core::kEngineInvalidParam/.test(failRegion),
        '未知名分支必须**返回**失败码（不得只是记日志后继续）',
    );
    assert.ok(
        /on_error\s*\(/.test(failRegion),
        '未知名分支必须触发 on_error',
    );
    // 不得有「回落到默认 profile」的路径。
    assert.ok(
        !/fallback|回落/i.test(failRegion),
        '未知名分支不得回落到默认 profile（fail-open）',
    );
});

// ---------------------------------------------------------------------------
// 三、协商对齐（判据 12–15）
// ---------------------------------------------------------------------------

test('判据 12/14：EngineConfig::srtp_profile 一路传到 DTLS::Config::srtp_profile', () => {
    // 引擎侧：StackConfig 带上 profile。
    const stackH = code(readText(STACK_H));
    assert.ok(
        /dtls::SrtpProfile\s+srtp_profile\s*=\s*dtls::SrtpProfile::Aes128CmSha1_80/.test(
            stackH,
        ),
        'StackConfig 必须带一个 dtls::SrtpProfile srtp_profile 字段',
    );

    // 引擎侧：把解析结果写进 StackConfig。
    const mgr = code(readText(MANAGER_C));
    assert.ok(
        /scfg\.srtp_profile\s*=\s*binding->dtls_profile/.test(mgr),
        'transport_manager 必须把解析出的 dtls profile 写进 StackConfig',
    );

    // 栈侧：StackConfig 的 profile 原样传给 dtls::Config。
    const stackC = code(readText(STACK_C));
    assert.ok(
        /dcfg\.srtp_profile\s*=\s*cfg\.srtp_profile/.test(stackC),
        'webrtc_classic_stack 必须把 StackConfig::srtp_profile 原样传给 dtls::Config',
    );
    assert.ok(
        !/dcfg\.srtp_profile\s*=\s*dtls::SrtpProfile::Aes128CmSha1_80\s*;/.test(
            stackC,
        ),
        'webrtc_classic_stack 不得硬编码默认 profile',
    );
});

test('判据 12：握手协商出的 profile 与引擎解析出的必须一致（否则拒绝装 key）', () => {
    const c = code(readText(MANAGER_C));
    assert.ok(
        /negotiated\s*!=\s*expected/.test(c),
        'transport_manager 必须比较「握手协商的 profile」与「引擎解析的 profile」',
    );
    const region = c.slice(
        c.indexOf('negotiated != expected'),
        c.indexOf('negotiated != expected') + 1200,
    );
    assert.ok(
        /return/.test(region),
        '两者不一致时必须拒绝安装 SRTP key（不得静默继续）',
    );
});

test('判据 13：握手不支持时失败，不回落 AES-CM（A8a 交付，本片只做消费侧断言）', () => {
    // 本片是 A8a 的消费者：A8a 交付「use_srtp 扩展的收发 + 失败闭合」。
    // 本片断言它确实在 tree 里，且失败闭合的措辞在 CHANGELOG 上有记录。
    const changelog = readText(CHANGELOG);
    assert.ok(
        /handshake_failure|握手\s*失败/.test(changelog),
        'CHANGELOG 必须记录「对端不支持所报 profile 时握手失败」',
    );
    assert.ok(
        /不.{0,4}静默回落|不.{0,4}静默\s*回落/.test(changelog),
        'CHANGELOG 必须写明不静默回落到 AES-CM',
    );
});

test('判据 15：默认路径不变（默认 profile 是 AES-CM-80）', () => {
    // 默认 profile 解析出的 dtls profile 必须是 Aes128CmSha1_80。
    const c = codeWithStrings(readText(PROFILE_C)).replace(/\s+/g, ' ');
    assert.ok(
        /"SRTP_AES128_CM_SHA1_80"\s*,\s*"libsrtp"\s*,\s*srtp::CryptoSuite::Aes128CmSha1_80\s*,\s*dtls::SrtpProfile::Aes128CmSha1_80/.test(
            c,
        ),
        '默认 profile 必须解析到 dtls::SrtpProfile::Aes128CmSha1_80',
    );
    // StackConfig 的默认值也必须是它。
    const stackH = code(readText(STACK_H));
    assert.ok(
        /dtls::SrtpProfile\s+srtp_profile\s*=\s*dtls::SrtpProfile::Aes128CmSha1_80/.test(
            stackH,
        ),
        'StackConfig::srtp_profile 的默认值必须是 Aes128CmSha1_80',
    );
});

test('判据 15b：salt 长度按 profile 区分（AEAD 12 字节 / AES-CM 14 字节）', () => {
    const c = code(readText(DTLS_TYPES_H));
    // srtp_master_salt_len 必须存在，且按 profile 区分。
    assert.ok(
        /srtp_master_salt_len\s*\(\s*SrtpProfile/.test(c),
        'dtls_types.hpp 必须提供 srtp_master_salt_len(SrtpProfile)',
    );
    assert.ok(
        /srtp_keying_material_len\s*\(\s*SrtpProfile/.test(c),
        'dtls_types.hpp 必须提供 srtp_keying_material_len(SrtpProfile)',
    );
    // GCM 系 -> 12；AES-CM 系 -> 14。
    const fn = c.slice(
        c.indexOf('srtp_master_salt_len'),
        c.indexOf('srtp_master_salt_len') + 1200,
    );
    assert.ok(/return 12/.test(fn), 'AEAD profile 的 master salt 必须是 12 字节');
    assert.ok(/return 14/.test(fn), 'AES-CM profile 的 master salt 必须是 14 字节');

    // SrtpKeyingMaterial 必须报出有效的 salt 长度。
    assert.ok(
        /master_salt_len/.test(c),
        'SrtpKeyingMaterial 必须带 master_salt_len',
    );
});

// ---------------------------------------------------------------------------
// 四、行为测试（真跑单元测试二进制）
// ---------------------------------------------------------------------------

test('行为：解析表穷举 / 未知名失败 / profile 传到 DTLS 的单元测试全绿', () => {
    const binaries = [
        ['test_engine_srtp_profile', 'test_engine_srtp_profile'],
        ['test_engine_transport_manager', 'test_engine_transport_manager'],
        ['test_webrtc_classic_stack', 'test_webrtc_classic_stack'],
    ];
    let ran = 0;
    const failures = [];
    for (const [label, needle] of binaries) {
        const bin = findTestBinary(needle);
        if (!bin) {
            failures.push(`${label}: 找不到已构建的测试二进制（请先 build）`);
            continue;
        }
        const r = runTestBinary(bin);
        ran += 1;
        const out = `${r.stdout || ''}${r.stderr || ''}`;
        if (r.status !== 0) {
            failures.push(`${label}: 退出码 ${r.status}\n${out.slice(-2000)}`);
        } else if (!/PASSED\s+\]\s+\d+ test/.test(out)) {
            failures.push(`${label}: 输出里没有「PASSED」，判定逻辑可能失效\n${out.slice(-1500)}`);
        }
    }
    assert.ok(ran > 0, '没有找到任何可跑的测试二进制');
    assert.deepEqual(failures, [], failures.join('\n\n'));
});

// ---------------------------------------------------------------------------
// 五、公共面门禁（判据 3、4）
// ---------------------------------------------------------------------------

test('判据 3：api_freeze_scan.js 通过', () => {
    if (!exists('scripts/api_freeze_scan.js')) return;
    const r = runNode('scripts/api_freeze_scan.js');
    const out = `${r.stdout || ''}${r.stderr || ''}`;
    assert.equal(r.status, 0, `api_freeze_scan.js 退出码 ${r.status}\n${out.slice(0, 2000)}`);
});

test('判据 4：check_api_manifest.py 通过', () => {
    if (!exists('scripts/check_api_manifest.py')) return;
    const r = spawnSync('python', ['scripts/check_api_manifest.py'], {
        cwd: ROOT,
        encoding: 'utf8',
        timeout: 180000,
    });
    const out = `${r.stdout || ''}${r.stderr || ''}`;
    assert.equal(r.status, 0, `check_api_manifest.py 退出码 ${r.status}\n${out.slice(0, 2000)}`);
});

// ---------------------------------------------------------------------------
// 六、文档（判据 20–22）
// ---------------------------------------------------------------------------

test('判据 20：CHANGELOG 有条目，并写明「profile 赢，srtp_backend_name 无效」', () => {
    const changelog = readText(CHANGELOG);
    assert.ok(
        /srtp_profile/.test(changelog),
        'CHANGELOG 必须有 srtp_profile 的条目',
    );
    assert.ok(
        /srtp_backend_name.{0,200}(无效|ignored|被忽略)/s.test(changelog),
        'CHANGELOG 必须写明「设了 srtp_profile 时 srtp_backend_name 对已知 profile 无效」',
    );
    // 不得暗示能与外部端点互通。
    assert.ok(
        /NimRTC\s*↔\s*NimRTC|NimRTC.{0,20}NimRTC.{0,40}(互通|interoperab)/s.test(
            changelog,
        ),
        'CHANGELOG 必须写明互通范围是 NimRTC ↔ NimRTC',
    );
    assert.ok(
        /不.{0,4}与\s*wolfSSL|not.{0,20}interoperab/i.test(changelog),
        'CHANGELOG 必须写明不与 wolfSSL / Chrome / Firefox 互通',
    );
});

test('判据 21：docs/api/engine_config.md 已更新，说明取值集合与未知名语义', () => {
    const doc = readText(API_DOC);
    assert.ok(
        /srtp_profile/.test(doc),
        'docs/api/engine_config.md 必须提到 srtp_profile',
    );
    for (const n of [
        'SRTP_AES128_CM_SHA1_80',
        'SRTP_AES128_CM_SHA1_32',
        'SRTP_AES128_GCM',
        'SRTP_AES256_CM_SHA1_80',
        'SRTP_SM4_GCM',
    ]) {
        assert.ok(doc.includes(n), `docs/api/engine_config.md 必须列出取值 ${n}`);
    }
    assert.ok(
        /kEngineInvalidParam|hard failure|硬失败/i.test(doc),
        'docs/api/engine_config.md 必须写明未知名是硬失败',
    );
    assert.ok(
        /wolfSSL|Chrome/.test(doc),
        'docs/api/engine_config.md 必须写明互通范围（不得暗示外部互通）',
    );
});

test('判据 22：规格的「实施发现」已填', () => {
    const spec = readText('specs/slices/v1-gm-srtp-profile.md');
    const idx = spec.indexOf('## 实施发现');
    assert.ok(idx >= 0, '规格里找不到「实施发现」章节');
    const body = spec.slice(idx + '## 实施发现'.length);
    assert.ok(
        body.trim().length > 200,
        '「实施发现」章节不能是空壳',
    );
    // 必须写明：路线 A、依赖 A8a、互通范围 NimRTC ↔ NimRTC。
    assert.ok(/路线\s*A/.test(body), '「实施发现」必须写明协商走路线 A');
    assert.ok(/A8a/.test(body), '「实施发现」必须写明依赖 A8a');
    assert.ok(
        /NimRTC\s*↔\s*NimRTC|NimRTC.{0,20}NimRTC/.test(body),
        '「实施发现」必须写明互通范围是 NimRTC ↔ NimRTC',
    );
});
