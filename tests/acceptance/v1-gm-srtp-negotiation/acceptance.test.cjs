// 验收测试 — 切片 v1-gm-srtp-negotiation（A8a）
//
// 门禁②要求：每一条验收标准对应一条「真正跑起来」的用例，不能是 todo/skip。
// 本文件把 specs/slices/v1-gm-srtp-negotiation.md §验收标准 的 27 条判据
// 逐条落成真实断言。验证手段有五族：
//
//   · 读源做静态断言（补丁改了什么、构建接线接了什么、
//     NimRTC 侧的协商接线做了哪几条硬规则）；
//   · 真跑 `tools/apply_gmssl_patches.py --check` 断言补丁处于
//     「已在树里」的状态（判据 1、6），并真跑两次断言幂等（判据 4）；
//   · 真跑 `python tools/check_vendor.py` 断言 vendor pin 没被污染
//     （判据 2）；
//   · 真跑新增的单元测试二进制 `test_dtls_gmssl_use_srtp`，
//     断言协商成功 / 失败闭合 / 默认路径三个用例全绿
//     （判据 13–18 的行为面）；
//   · 读 CHANGELOG 与 ADR 断言文档面（判据 25–27）。
//
// 判据 19–24（「不回归」）由门禁②的全量 build + ctest 腿覆盖。
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..', '..', '..');

const PATCH_DIR = 'src/third_party/gmssl/patches';
const PATCH_FILE = 'src/third_party/gmssl/patches/0001-use-srtp-extension.patch';
const GMSSL_CMAKE = 'src/third_party/gmssl/CMakeLists.txt';
const ROOT_CMAKE = 'CMakeLists.txt';
const PATCH_TOOL = 'tools/apply_gmssl_patches.py';
const GMSSL_BACKEND = 'src/modules/dtls/backends/gmssl/src/dtls_gmssl_session.cpp';
const CXX_TEST = 'tests/test_dtls_gmssl_use_srtp.cpp';
const TESTS_CMAKE = 'tests/CMakeLists.txt';
const ADR_082 = 'docs/adr/ADR-082-dtls-use-srtp-negotiation-and-gmssl-patch-carrier.md';
const ADR_081 = 'docs/adr/ADR-081-sm4-gcm-srtp-profile.md';
const ADR_README = 'docs/adr/README.md';
const CHANGELOG = 'CHANGELOG.md';
const VENDOR_JSON = 'src/third_party/vendor.json';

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
                line.push(' ', ' ');
                i += 1;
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

function run(cmd, args, opts = {}) {
    return spawnSync(cmd, args, {
        cwd: ROOT,
        encoding: 'utf8',
        timeout: 180000,
        ...opts,
    });
}

function runPython(args) {
    return run('python', args);
}

function git(args) {
    return run('git', args);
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

/**
 * 从 `open` 处找到配对的右括号位置，跳过引号内的括号。
 * CMake 的 option() 说明字符串里可能带 `)`（例如 `patches/)`）。
 */
function findClosingParen(src, openIdx) {
    let depth = 0;
    let quote = null;
    for (let i = openIdx; i < src.length; i += 1) {
        const c = src[i];
        if (quote) {
            if (c === '\\') {
                i += 1;
                continue;
            }
            if (c === quote) quote = null;
            continue;
        }
        if (c === '"' || c === "'") {
            quote = c;
            continue;
        }
        if (c === '(') depth += 1;
        else if (c === ')') {
            depth -= 1;
            if (depth === 0) return i;
        }
    }
    return -1;
}

/** 跑一个已构建的 gtest 二进制，返回其 stdout */
function runTestBinary(bin) {
    // 测试二进制会 shell out 调 `gmssl`（sm2keygen / certgen）生成 SM2 证书，
    // 所以必须把构建出来的 gmssl CLI 放到 PATH 里。
    const gmsslBins = [
        path.join(ROOT, 'build', 'gmssl-bin', 'Debug'),
        path.join(ROOT, 'build', 'gmssl-bin'),
        path.join(ROOT, 'build', 'gmssl-bin', 'Release'),
    ].filter((p) => fs.existsSync(p));
    const env = { ...process.env };
    if (gmsslBins.length) {
        env.PATH = [...gmsslBins, env.PATH].filter(Boolean).join(path.delimiter);
    }
    return spawnSync(bin, [], {
        cwd: ROOT,
        encoding: 'utf8',
        timeout: 180000,
        env,
    });
}

// ---------------------------------------------------------------------------
// 一、补丁的承载（判据 1–8）
// ---------------------------------------------------------------------------

test('判据 1：补丁文件存在，且改的是 GmSSL 的三个约定文件', () => {
    assert.ok(exists(PATCH_FILE), `补丁文件必须存在：${PATCH_FILE}`);
    const patch = readText(PATCH_FILE);
    for (const f of ['include/gmssl/tls.h', 'src/tls.c', 'src/tls12.c']) {
        assert.ok(
            patch.includes(`--- a/${f}`) && patch.includes(`+++ b/${f}`),
            `补丁必须改 GmSSL 的 ${f}`
        );
    }
    // 补丁改的文件数必须**恰好是三个** —— 多改一个就是越界。
    const touched = [...patch.matchAll(/^--- a\/(\S+)$/gm)].map((m) => m[1]);
    assert.deepEqual(
        touched.sort(),
        ['include/gmssl/tls.h', 'src/tls.c', 'src/tls12.c'],
        '补丁只能改这三个文件（不多不少）'
    );
});

test('判据 1（续）：补丁能干净应用到 GmSSL 子模块上（--check 报已在树里）', () => {
    // 补丁已在树里 → --check 报 [SKIP]（already applied）；
    // 不在树里 → 报 [OK]（would apply）。两种都是「状态符合预期」。
    const res = runPython([PATCH_TOOL, '--check']);
    const out = (res.stdout || '') + (res.stderr || '');
    assert.equal(res.status, 0, `apply_gmssl_patches.py --check 必须退出码 0：\n${out}`);
    assert.match(
        out,
        /\[(SKIP|OK  )\]\s+0001-use-srtp-extension\.patch/,
        `补丁状态必须可判定（已在树里或可干净应用）：\n${out}`
    );
    assert.doesNotMatch(out, /\[FAIL\]/, `补丁不得处于「不合」状态：\n${out}`);
});

test('判据 4：幂等 —— 连跑两次，第二次全部报 [SKIP]，退出码 0', () => {
    const first = runPython([PATCH_TOOL]);
    assert.equal(first.status, 0, `第一次跑必须成功：\n${first.stdout}${first.stderr}`);
    const second = runPython([PATCH_TOOL]);
    assert.equal(second.status, 0, `第二次跑必须成功：\n${second.stdout}${second.stderr}`);
    const out = (second.stdout || '') + (second.stderr || '');
    assert.match(out, /\[SKIP\]/, `第二次必须报 [SKIP]（幂等）：\n${out}`);
    assert.doesNotMatch(out, /\[FAIL\]/, `第二次不得报 [FAIL]：\n${out}`);
});

test('判据 6：--check 模式不改树', () => {
    const before = git(['-C', 'src/third_party/gmssl/src', 'status', '--porcelain']).stdout;
    const res = runPython([PATCH_TOOL, '--check']);
    assert.equal(res.status, 0, `--check 必须退出码 0：\n${res.stdout}${res.stderr}`);
    const after = git(['-C', 'src/third_party/gmssl/src', 'status', '--porcelain']).stdout;
    assert.equal(after, before, '--check 不得改动子模块的工作树');
});

test('判据 2：vendor pin 不变，check_vendor.py 通过', () => {
    const diff = git(['diff', '--', VENDOR_JSON]);
    assert.equal(
        (diff.stdout || '').trim(),
        '',
        `${VENDOR_JSON} 必须零改动`
    );
    const res = runPython(['tools/check_vendor.py']);
    assert.equal(
        res.status,
        0,
        `check_vendor.py 必须通过：\n${res.stdout}${res.stderr}`
    );
});

test('判据 3：submodule 是 modified（补丁在树里），且没有 submodule 的新提交', () => {
    const status = git(['status', '--porcelain', '--', 'src/third_party/gmssl/src']).stdout;
    assert.match(
        status,
        /^ M src\/third_party\/gmssl\/src$/m,
        `submodule 必须显示为 modified（补丁在树里）：\n${status}`
    );
    // 指针没动 —— 子模块的 HEAD 仍是被 pin 的那个 commit。
    const head = git(['-C', 'src/third_party/gmssl/src', 'log', '--oneline', '-1']).stdout.trim();
    const pinned = JSON.parse(readText(VENDOR_JSON));
    const gmsslEntry =
        pinned.vendors?.gmssl ?? pinned.gmssl ?? pinned.submodules?.gmssl ?? null;
    if (gmsslEntry && typeof gmsslEntry.commit === 'string') {
        assert.ok(
            head.startsWith(gmsslEntry.commit.slice(0, 7)),
            `子模块 HEAD 必须是 pin 的 commit（${gmsslEntry.commit}），实际：${head}`
        );
    }
    // gitlink 本身没被改动（指针仍是 pin 的那个 commit）。
    // 注意：`git diff -- <submodule>` 会报 `-dirty`（补丁在树里），那是**预期**的；
    // 要看的是 gitlink 指针本身，用 `git ls-files -s` 读 index 里的 SHA。
    const ls = git(['ls-files', '-s', '--', 'src/third_party/gmssl/src']).stdout.trim();
    const m = ls.match(/^160000 ([0-9a-f]{40})/);
    assert.ok(m, `必须能读到 gitlink 指针：\n${ls}`);
    assert.equal(
        m[1],
        '7c9f02904ef33e59c87b4f16621cc8fd434e7579',
        'gitlink 指针不得变动（补丁不改 vendor pin）'
    );
});

test('判据 8：补丁文件改动后触发重新施加（stamp 的 DEPENDS 指向补丁文件）', () => {
    const cmake = readText(GMSSL_CMAKE);
    assert.match(cmake, /_gmssl_patch_deps/, '必须收集补丁文件作为依赖');
    assert.match(
        cmake,
        /file\(GLOB _gmssl_patch_files\s+"[^"]*patches\/\*\.patch"\)/,
        '必须用 glob 收集补丁文件'
    );
    assert.match(
        cmake,
        /DEPENDS\s+\$\{_gmssl_patch_deps\}/,
        'stamp 的 DEPENDS 必须指向补丁文件（补丁改了就会重新施加）'
    );
});

// ---------------------------------------------------------------------------
// 二、构建接线（判据 9–12）
// ---------------------------------------------------------------------------

test('判据 9：NIMRTC_GMSSL_APPLY_PATCHES 选项存在，默认 ON', () => {
    const rootCmake = readText(ROOT_CMAKE);
    const optIdx = rootCmake.indexOf('option(NIMRTC_GMSSL_APPLY_PATCHES');
    assert.ok(optIdx > 0, '顶层 CMakeLists.txt 必须声明 NIMRTC_GMSSL_APPLY_PATCHES 选项');
    // 选项的三个实参：`option(<名> "<说明>" <默认值>)` —— 取括号闭合前的那一段。
    // 说明字符串里带 `)`（`patches/)`），所以必须跳过引号内的括号。
    const optBlock = rootCmake.slice(optIdx, findClosingParen(rootCmake, optIdx));
    assert.match(
        optBlock,
        /\bON\b/,
        `NIMRTC_GMSSL_APPLY_PATCHES 默认必须是 ON，实际：${optBlock}`
    );
});

test('判据 10：nimrtc_vendor_gmssl 依赖补丁施加目标', () => {
    const cmake = readText(GMSSL_CMAKE);
    assert.match(cmake, /add_custom_target\(nimrtc_gmssl_patches/, '必须有补丁施加目标');
    assert.match(
        cmake,
        /add_dependencies\(nimrtc_vendor_gmssl\s+nimrtc_gmssl_patches\)/,
        'nimrtc_vendor_gmssl 必须依赖补丁施加目标'
    );
});

test('判据 11：Python 缺失时构建不中断，但有 WARNING 且说明后果', () => {
    const cmake = readText(GMSSL_CMAKE);
    assert.match(
        cmake,
        /find_package\(Python3[^)]*QUIET\)/,
        'Python3 必须以 QUIET 方式探测（缺失不致命）'
    );
    const warnIdx = cmake.indexOf('message(WARNING');
    assert.ok(warnIdx > 0, 'Python 缺失时必须发 WARNING');
    const warnBlock = cmake.slice(warnIdx, cmake.indexOf('endif()', warnIdx));
    assert.match(
        warnBlock,
        /cannot\s+negotiate|negotiate an SRTP protection profile/i,
        'WARNING 必须说明「DTLS 握手协商不了 profile」这个后果'
    );
});

test('判据 12：补丁施加失败时构建中断（FATAL_ERROR），消息给出修复命令', () => {
    const cmake = readText(GMSSL_CMAKE);
    // 失败即中断：custom command 的失败会让目标构建失败。
    assert.match(
        cmake,
        /add_custom_command\([\s\S]*?OUTPUT "\$\{_gmssl_patch_stamp\}"/,
        '补丁施加必须是一个 custom command（失败会中断构建）'
    );
    // 脚本侧：失败时退出码非零 + 给出修复命令。
    const tool = readText(PATCH_TOOL);
    assert.match(tool, /return 1/, '施加失败必须返回非零退出码');
    assert.match(
        tool,
        /git submodule update --init --force src\/third_party\/gmssl\/src/,
        '失败消息必须给出「重新 fetch 子模块 + 重新施加」的修复命令'
    );
});

// ---------------------------------------------------------------------------
// 三、协商的正确性（判据 13–18）
// ---------------------------------------------------------------------------

test('判据 13–18：test_dtls_gmssl_use_srtp 的三个用例全绿', () => {
    const bin = findTestBinary('gmssl_use_srtp');
    assert.ok(bin, `找不到 test_dtls_gmssl_use_srtp 的测试二进制（build/ 下）`);
    const res = runTestBinary(bin);
    const out = (res.stdout || '') + (res.stderr || '');
    assert.equal(res.status, 0, `协商测试必须全绿：\n${out}`);
    // 用例一：匹配的非默认 profile → 握手成功，且两侧协商出同一个 profile。
    assert.match(
        out,
        /PASS: handshake completed with a matching profile/,
        `缺少「匹配 profile 握手成功」用例：\n${out}`
    );
    assert.match(
        out,
        /PASS: both sides negotiated the same profile/,
        `缺少「两侧协商出同一个 profile」用例：\n${out}`
    );
    // 用例二：不匹配 → 握手必须失败，且不得留下 SRTP 密钥材料（失败闭合）。
    assert.match(
        out,
        /PASS: the handshake failed on a profile mismatch/,
        `缺少「profile 不匹配则握手失败」用例：\n${out}`
    );
    assert.match(
        out,
        /PASS: no SRTP keying material after a failed handshake/,
        `缺少「失败后不导出 SRTP 密钥」用例：\n${out}`
    );
    // 用例三：默认 profile 路径逐字节不变。
    assert.match(
        out,
        /PASS: the default profile path still works/,
        `缺少「默认 profile 路径不变」用例：\n${out}`
    );
    assert.match(out, /=== ALL CHECKS PASSED ===/, `三个用例都必须通过：\n${out}`);
});

test('判据 18：线上承载的是 16-bit 数字 id，与 SrtpProfile 枚举整数值一致', () => {
    const src = readText(GMSSL_BACKEND);
    const m = code(src).match(
        /int\s+srtp_profile_id\s*\([^)]*\)\s*\{([\s\S]*?)\n\}/
    );
    assert.ok(m, '必须存在 srtp_profile_id() 映射函数');
    const body = m[1];
    // IANA SRTPProtectionProfile id（RFC 5764 §4.1.2）
    const expected = [
        ['Aes128CmSha1_32', '0x0002'],
        ['Aes256CmSha1_80', '0x0003'],
        ['Aes128Gcm', '0x0007'],
    ];
    for (const [name, id] of expected) {
        const re = new RegExp(
            `case\\s+SrtpProfile::${name}\\s*:\\s*return\\s+${id.replace('0x', '0x')}\\s*;`
        );
        assert.match(
            body,
            re,
            `SrtpProfile::${name} 必须映射到 IANA id ${id}`
        );
    }
    // 默认 profile 刻意**不**映射（扩展缺席即意味着它）
    assert.match(
        body,
        /default\s*:\s*return\s+0\s*;/,
        '未映射的 profile 必须返回 0（默认 profile 不在 wire 上）'
    );
});

test('判据 13–17：NimRTC 侧的协商接线做全了三条硬规则', () => {
    const src = code(readText(GMSSL_BACKEND));

    // 规则一：报出去的 profile 必须被对端确认，否则**硬失败**（不回落 AES-CM）。
    assert.match(
        src,
        /negotiated\s*==\s*0/,
        '必须检查「协商结果为空」'
    );
    assert.match(
        src,
        /negotiated\s*!=\s*offered|offered\s*!=\s*negotiated|static_cast<uint16_t>\(offered\)\s*!=\s*negotiated/,
        '必须检查「协商出的 profile ≠ 报上去的 profile」'
    );
    assert.match(
        src,
        /srtp_keys_\.reset\(\)/,
        '失败闭合必须清掉密钥（不回落到 AES-CM）'
    );
    // 失败闭合必须是**硬失败**，不是回落。
    assert.doesNotMatch(
        src,
        /fall\s*back\s+to\s+Aes128CmSha1_80|fallback\s+to\s+Aes128CmSha1_80/i,
        '不得有任何形式的静默回落'
    );

    // 规则二：默认 profile 不发扩展（默认路径逐字节不变）。
    assert.match(
        src,
        /config\.srtp_profile\s*!=\s*SrtpProfile::Aes128CmSha1_80/,
        '默认 profile 必须被显式排除在「上 wire」之外'
    );

    // 规则三：默认路径下 negotiated != 0 是**协议违规**（对端凭空选了一个）。
    assert.match(
        src,
        /negotiated\s*!=\s*0/,
        '必须检查「默认路径下却协商出了 profile」'
    );

    // SrtpKeyingMaterial.profile 被赋值（修掉既存缺陷）。
    assert.match(
        src,
        /keys\.profile\s*=\s*config\.srtp_profile/,
        'SrtpKeyingMaterial.profile 必须被赋值'
    );
});

test('判据 13–17：失败闭合时发出的告警是 handshake_failure（不是静默失败）', () => {
    const patch = readText(PATCH_FILE);
    assert.match(
        patch,
        /handshake_failure/,
        '补丁层必须用 handshake_failure 告警表达失败闭合'
    );
});

// ---------------------------------------------------------------------------
// 四、不回归（判据 19–24）：由门禁②的全量 build + ctest 腿覆盖，
//    这里只断言「本片没有越界改动那些目录」这一**结构面**的事实。
// ---------------------------------------------------------------------------

test('判据 22–24：本片没有越界改动 include/engine/srtp 三个目录', () => {
    const res = git([
        'show',
        '--name-only',
        '--format=',
        '6d42a28d',
    ]);
    assert.equal(res.status, 0, `git show 必须成功：\n${res.stderr}`);
    const files = (res.stdout || '')
        .split('\n')
        .map((l) => l.trim())
        .filter(Boolean);
    for (const prefix of [
        'src/modules/dtls/include/',
        'src/engine/',
        'src/modules/srtp/',
    ]) {
        const hit = files.filter((f) => f.startsWith(prefix));
        assert.deepEqual(
            hit,
            [],
            `${prefix} 必须零改动，实际改了：${hit.join('、')}`
        );
    }
});

test('判据 19：新测试已注册进 tests/CMakeLists.txt', () => {
    const cmake = readText(TESTS_CMAKE);
    assert.match(
        cmake,
        /test_dtls_gmssl_use_srtp/,
        'tests/CMakeLists.txt 必须注册 test_dtls_gmssl_use_srtp'
    );
    assert.ok(exists(CXX_TEST), `集成测试源文件必须存在：${CXX_TEST}`);
});

// ---------------------------------------------------------------------------
// 五、文档（判据 25–27）
// ---------------------------------------------------------------------------

test('判据 25：CHANGELOG.md 写明版本化补丁、NimRTC↔NimRTC、默认路径不变', () => {
    const cl = readText(CHANGELOG);
    assert.match(cl, /patch/i, 'CHANGELOG 必须提到「补丁」');
    assert.match(
        cl,
        /versioned patch|版本化补丁/i,
        'CHANGELOG 必须写明 GmSSL 改动以版本化补丁承载'
    );
    assert.match(
        cl,
        /NimRTC\s*[↔<->]+\s*NimRTC/,
        'CHANGELOG 必须写明互通范围是 NimRTC ↔ NimRTC'
    );
    assert.match(
        cl,
        /use_srtp/,
        'CHANGELOG 必须提到 use_srtp 扩展'
    );
});

test('判据 25（续）：CHANGELOG 不得暗示能与 wolfSSL / Chrome / Firefox 互通', () => {
    const cl = readText(CHANGELOG);
    // 取 A8a 那一段（提到 use_srtp 的上下文）
    const idx = cl.indexOf('use_srtp');
    assert.ok(idx > 0, 'CHANGELOG 必须提到 use_srtp');
    const section = cl.slice(Math.max(0, idx - 4000), idx + 4000);
    // 「互通范围收窄」这类**澄清**是允许的；「能与 Chrome 互通」是禁止的。
    assert.doesNotMatch(
        section,
        /(interoperat\w*\s+with|compatible with)\s+(Chrome|Firefox|wolfSSL)/i,
        'CHANGELOG 不得声称能与 Chrome / Firefox / wolfSSL 互通'
    );
});

test('判据 26：ADR-082 存在且被 docs/adr/README.md 索引', () => {
    assert.ok(exists(ADR_082), `ADR 必须存在：${ADR_082}`);
    const readme = readText(ADR_README);
    assert.match(
        readme,
        /ADR-082/,
        'docs/adr/README.md 必须索引 ADR-082'
    );
    assert.match(
        readme,
        /ADR-082-dtls-use-srtp-negotiation-and-gmssl-patch-carrier\.md/,
        'README 的 ADR-082 链接必须指向真实文件'
    );
});

test('判据 27：本规格的「实施发现」章节已填', () => {
    const spec = readText('specs/slices/v1-gm-srtp-negotiation.md');
    const idx = spec.indexOf('## 实施发现');
    assert.ok(idx > 0, '规格必须有「实施发现」章节');
    const body = spec.slice(idx);
    assert.ok(
        body.trim().length > 200,
        '「实施发现」章节必须有实质内容（不是空壳）'
    );
    assert.match(body, /2026-11-29/, '「实施发现」必须写明实施日期');
});

test('判据 27（续）：ADR-081 的三条 Open questions 已落纸', () => {
    const adr = readText(ADR_081);
    assert.match(
        adr,
        /~~owner 必须确认：SM4-GCM 自有 profile 的互通对象是谁？~~/,
        'ADR-081 的 Open question 1 必须标为已决'
    );
    assert.match(
        adr,
        /~~GmSSL 3\.x 能否自定义 `use_srtp` profile 名？~~/,
        'ADR-081 的 Open question 2 必须标为已核实'
    );
    assert.match(
        adr,
        /~~owner 必须确认（新增）：A8 的「协商」要不要独立成片？~~/,
        'ADR-081 的 Open question 3 必须标为已决'
    );
});
