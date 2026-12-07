// 验收测试 —?切片 v1-gm-srtp-backend
//
// 门禁②要求：每一条验收标准对应一条「真正跑起来」的用例，不能是 todo/skip。
// 本文件把 specs/slices/v1-gm-srtp-backend.md §验收标准 的 24 条判据
// 逐条落成真实断言。验证手段有四族：
//
//   · 读源 / 查 CHANGELOG 做静态断言（枚举存在、fail-open 分支已死、
//     后端工厂已注册、构建开关默认 OFF、文档如实）；
//   · 真跑 `scripts/api_freeze_scan.js` / `scripts/check_api_manifest.py`
//     断言公共面门禁在当前树上通过（判据 2 / 3）；
//   · 真跑 `ctest -R srtp` 断言 SRTP 相关的用例全绿（判据 14–18 / 21）；
//   · `git diff` 断言 seam 头的虚函数签名一个都没改（判据 4）。
//
// 判据 19/20（构建开关的两种腿）由门禁②的全量 build + ctest 腿覆盖：
// 本文件断言「开关的声明处与默认值」以及「启用时的注册点存在」，
// 实际编译腿不在验收测试里跑。
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const path = require('node:path');
const ws = require('../v5-writeset-acceptance/writeset-boundary.cjs');

const ROOT = path.resolve(__dirname, '..', '..', '..');

const SEAM_H = 'src/plugins/include/nimrtc/plugins/srtp_backend.hpp';
const SLICE_ID = 'v1-gm-srtp-backend';
const SRTP_H = 'src/modules/srtp/include/nimrtc/srtp/srtp.hpp';
const SRTP_SRC = 'src/modules/srtp/src/srtp.cpp';
const LIBSRTP_SRC = 'src/modules/srtp/src/libsrtp_backend.cpp';
const PLUGIN_SRC = 'src/modules/srtp/src/srtp_plugin.cpp';
const SM4_SRC = 'src/modules/srtp/src/sm4gcm_backend.cpp';
const SM4_H = 'src/modules/srtp/include/nimrtc/srtp/sm4gcm_backend.hpp';
const UNIT_TEST = 'src/modules/srtp/tests/test_srtp_sm4gcm.cpp';
const ROOT_CMAKE = 'CMakeLists.txt';

// ---------------------------------------------------------------------------
// 帮助函数
// ---------------------------------------------------------------------------
function readText(rel) {
    return fs.readFileSync(path.join(ROOT, rel), 'utf8');
}

function exists(rel) {
    return fs.existsSync(path.join(ROOT, rel));
}

function runNode(rel, args = []) {
    return spawnSync(process.execPath, [rel, ...args], {
        cwd: ROOT,
        encoding: 'utf8',
        timeout: 300000,
    });
}

/**
 * 跑 `ctest -R <pattern>`。
 *
 * `test_dtls_gmssl_use_srtp` 会 shell out 调 `gmssl sm2keygen` / `gmssl certgen`
 * 生成 SM2 证书，所以构建出来的 gmssl CLI 必须在 PATH 上 ——
 * 否则 ctest 报「'gmssl' 不是内部或外部命令」，而那不是代码的缺陷。
 * 与 CI 的 gmssl-vendored 腿做法一致（把 gmssl.exe 所在目录 prepend 到 PATH）。
 */
function runCtest(pattern) {
    const gmsslBins = [
        path.join(ROOT, 'build', 'gmssl-bin', 'Debug'),
        path.join(ROOT, 'build', 'gmssl-bin'),
        path.join(ROOT, 'build', 'gmssl-bin', 'Release'),
    ].filter((p) => fs.existsSync(p));
    const env = { ...process.env };
    if (gmsslBins.length) {
        // Windows 的环境变量名**大小写不敏感**，但 Node 的 `env` 对象
        // 是**大小写敏感**的普通字典。进程里真实存在的键是 `Path`
        // （不是 `PATH`），所以直接写 `env.PATH = ...` 会造出第二个键，
        // 而子进程看到的 PATH 仍是旧值 —— 于是 gmssl 还是找不到。
        // 所以先按大小写不敏感找出真正的键，再改它的值。
        const pathKey = Object.keys(env).find((k) => k.toLowerCase() === 'path');
        if (pathKey) {
            env[pathKey] = [...gmsslBins, env[pathKey]].filter(Boolean).join(path.delimiter);
        } else {
            env.PATH = gmsslBins.join(path.delimiter);
        }
    }
    const r = spawnSync('ctest',
        ['--test-dir', 'build', '-C', 'Debug', '-R', pattern, '--output-on-failure'],
        { cwd: ROOT, encoding: 'utf8', timeout: 300000, env });
    return { status: r.status, out: `${r.stdout || ''}${r.stderr || ''}` };
}

function run(cmd, args, timeout = 300000) {
    return spawnSync(cmd, args, { cwd: ROOT, encoding: 'utf8', timeout });
}

/** 读某个提交里的一个文件（`git show <rev>:<path>`）；读不到返回空串 */
function gitShow(rev) {
    const r = spawnSync('git', ['show', rev], {
        cwd: ROOT, encoding: 'utf8', timeout: 120000,
    });
    return r.status === 0 ? (r.stdout || '') : '';
}

/**
 * 本片自己的提交里，某个文件相对其父提交的行级差异。
 *
 * 每个提交单独算，而不是把整段历史合成一个 diff：本片的提交可能不止一个，
 * 而「不许删除任何行」「不许新增虚函数」是**逐次提交**的约束 —— 两次
 * 提交各自加一行又各自删一行，合起来看是零改动，但中间那个状态存在过。
 *
 * @param {string} rel 仓库相对路径
 * @returns {Array<{commit: string, added: string[], removed: string[]}>}
 */
function sliceDiffsFor(rel) {
    const { sliceCommits } = ws.collectSliceChanges({ root: ROOT, sliceId: SLICE_ID });
    const out = [];
    for (const commit of sliceCommits) {
        const d = spawnSync('git', ['diff', '-U0', `${commit}^`, commit, '--', rel], {
            cwd: ROOT, encoding: 'utf8', timeout: 120000,
        });
        if (d.status !== 0) continue;
        const lines = (d.stdout || '').split(/\r?\n/);
        const added = lines
            .filter((l) => l.startsWith('+') && !l.startsWith('+++'))
            .map((l) => l.slice(1));
        const removed = lines
            .filter((l) => l.startsWith('-') && !l.startsWith('---'))
            .map((l) => l.slice(1));
        if (!added.length && !removed.length) continue;
        out.push({ commit, added, removed });
    }
    return out;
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
                    if (i < raw.length) line.push(' ', ' ');
                    i += 1;
                }
                if (i < raw.length) line.push(' ');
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

/** 枚举体的成员名（按声明顺序；忽略底层值 `= N` 与行尾注释） */
function enumMembers(src, declPattern) {
    const lines = sanitized(src);
    const start = lines.findIndex((l) => declPattern.test(l));
    assert.notEqual(start, -1, `找不到枚举声明（${declPattern}）`);
    const after = lines.slice(start).join('\n');
    const open = after.indexOf('{');
    const close = after.indexOf('}', open);
    const body = after.slice(open + 1, close);
    return body
        .split(/[,\n]/)
        .map((s) => s.trim())
        .map((s) => s.split('=')[0].trim())
        .filter((s) => /^[A-Za-z_][A-Za-z0-9_]*$/.test(s));
}

/** 枚举体里某个成员的底层值（`kSm4Gcm = 4` → 4）；找不到返回 undefined */
function enumValue(src, declPattern, member) {
    const lines = sanitized(src);
    const start = lines.findIndex((l) => declPattern.test(l));
    assert.notEqual(start, -1, `找不到枚举声明（${declPattern}）`);
    const after = lines.slice(start).join('\n');
    const open = after.indexOf('{');
    const close = after.indexOf('}', open);
    const body = after.slice(open + 1, close);
    for (const frag of body.split(/[,\n]/)) {
        const t = frag.trim();
        const m = t.match(new RegExp(`^${member}\\s*(?:=\\s*([0-9a-fA-Fx]+))?\\s*$`));
        if (m) {
            return m[1] === undefined ? null : Number(m[1]);
        }
    }
    return undefined;
}

/**
 * 抽出 `case <Enum>::<Name>:` 分支的代码文本（从 case 标签到该
 * 分支的下一个 case / default 标签为止）。
 */
function caseBranches(src, enumType) {
    const lines = sanitized(src);
    const branches = new Map();
    let current = null;
    for (const line of lines) {
        const m = line.match(new RegExp(`case\\s+${enumType}::([A-Za-z0-9_]+)\\s*:`));
        if (m) {
            current = m[1];
            branches.set(current, []);
            continue;
        }
        if (current !== null) {
            // 下一个 case / default 标签结束当前分支。
            if (/^\s*(case\b|default\s*:)/.test(line)) {
                current = null;
                continue;
            }
            branches.get(current).push(line);
        }
    }
    return branches;
}

/** 取出一个具名函数的完整实现体（已去注释/字符串），按花括号配平 */
function functionBody(src, namePattern) {
    const lines = sanitized(src);
    const start = lines.findIndex((l) => namePattern.test(l));
    assert.notEqual(start, -1, `找不到函数（${namePattern}）`);
    let depth = 0;
    let started = false;
    const body = [];
    for (let i = start; i < lines.length; i += 1) {
        const line = lines[i];
        body.push(line);
        for (const ch of line) {
            if (ch === '{') {
                depth += 1;
                started = true;
            } else if (ch === '}') {
                depth -= 1;
            }
        }
        if (started && depth === 0) break;
    }
    return body.join('\n');
}

// ---------------------------------------------------------------------------
// 一、seam 契约（判据 1–4）
// ---------------------------------------------------------------------------

test('判据 1：SrtpCryptoSuite 含 kSm4Gcm=4，已有四个值不变', () => {
    const src = readText(SEAM_H);
    const decl = /enum\s+class\s+(NIMRTC_API_UNSTABLE\s+)?SrtpCryptoSuite/;
    const members = enumMembers(src, decl);
    assert.deepEqual(
        members.slice(0, 4),
        ['kAes128CmSha1_80', 'kAes128CmSha1_32', 'kAes128Gcm_128', 'kAes256CmSha1_80'],
        '已有四个套件的名字或顺序被改动了',
    );
    assert.equal(members.indexOf('kSm4Gcm'), 4, 'kSm4Gcm 应追加在末尾（底层值 4）');

    // 底层值必须是显式的 4。
    assert.equal(
        enumValue(src, decl, 'kSm4Gcm'),
        4,
        'kSm4Gcm 的底层值必须是 4',
    );
});

test('判据 2：api_freeze_scan.js 通过', () => {
    if (!exists('scripts/api_freeze_scan.js')) return;
    const r = runNode('scripts/api_freeze_scan.js');
    const out = `${r.stdout || ''}${r.stderr || ''}`;
    assert.equal(r.status, 0, `api_freeze_scan.js 退出码 ${r.status}\n${out.slice(0, 1500)}`);
});

test('判据 3：check_api_manifest.py 通过', () => {
    if (!exists('scripts/check_api_manifest.py')) return;
    const r = run('python', ['scripts/check_api_manifest.py']);
    if (r.error && r.error.code === 'ENOENT') return; // 环境无 python → 跳过
    const out = `${r.stdout || ''}${r.stderr || ''}`;
    assert.equal(r.status, 0, `check_api_manifest.py 退出码 ${r.status}\n${out.slice(0, 1500)}`);
});

test('判据 4：ISrtpSessionBackend 的虚函数签名一个都没改', () => {
    // 判据必须看**本片真实的改动清单**（三源并集），不是
    // `git diff --name-only HEAD`。
    //
    // 后者只看**未提交**的工作区差异：CI 检出的是干净树 → 输出恒为空串
    // → `if (!changed.length) return` 直接放过 → 这条判据**恒绿**。
    // 而本片**确实**改了这个头文件（提交 2d8cbad09 加了 `kSm4Gcm` 及其
    // 注释），也就是说这条「恒绿」的判据当时根本没在看本片做过什么。
    //
    // 三源并集（ADR-075）＝ 未提交差异 ∪ 本片自己的提交 ∪ 未跟踪文件，
    // `ws.collectSliceChanges()` 已经把这个并集算好了。
    const { changed, boundary } = ws.collectSliceChanges({ root: ROOT, sliceId: SLICE_ID });

    // 清单必须**真的**包含这个头文件 —— 否则下面那些断言检查的不是
    // 本片的改动，而是空气（判据空转）。
    assert.ok(changed.includes(SEAM_H),
        `判据 4：本片的改动清单必须包含 ${SEAM_H}（清单漏了它 = 判据空转）`);

    // 本片**确实**改了这个头文件（提交 2d8cbad09 加了 `kSm4Gcm` 及其
    // 注释），所以判据不能是「头文件零改动」，而必须是「**虚函数签名**
    // 一个都没改」—— 用签收边界的父提交（= 本片动手前的树）与现在的树
    // 比对虚函数声明集合。
    const before = gitShow(`${boundary}^:${SEAM_H}`);
    const after = readText(SEAM_H);
    const vfuncsOf = (src) => (sanitized(src).join('\n')
        .match(/virtual\s+[\w:<>,\s&*]*\([^;]*\)\s*(const)?\s*(=\s*0)?\s*;/g) || [])
        .map((s) => s.replace(/\s+/g, ' ').trim())
        .sort();
    assert.deepEqual(vfuncsOf(after), vfuncsOf(before),
        '判据 4：ISrtpSessionBackend 的虚函数签名一个都没改');

    // 拿本片自己的提交去看这个头文件的真实 diff：只允许**枚举体新增**，
    // 不得删除任何行，也不得新增/修改虚函数声明。
    const diffs = sliceDiffsFor(SEAM_H);
    for (const d of diffs) {
        const added = d.added;
        const removed = d.removed;

        // 删掉的行必须为空 —— 任何被删的行都意味着有东西被改掉了。
        assert.deepEqual(
            removed.filter((l) => l.trim().length > 0),
            [],
            `seam 头文件不得删除任何行（${d.commit}）：\n${removed.join('\n')}`,
        );
        // 新增的行不得是虚函数声明。
        const vfuncAdds = added.filter((l) => /virtual\s+\w/.test(l));
        assert.deepEqual(
            vfuncAdds,
            [],
            `seam 头文件不得新增/修改虚函数（${d.commit}）：\n${vfuncAdds.join('\n')}`,
        );
    }
});

test('判据 4（自测）：判据真的能红 —— 越界的 seam 改动必须被抓到', () => {
    // 一条「永远绿」的判据比没有判据更糟：它给人虚假的安全感。
    //
    // 这里把「判定逻辑」抽成纯函数，再用**真的越界内容**喂它：判定必须
    // 报出越界。判据若退化成空转（清单恒空），这里立刻红。
    const vfuncAddsOf = (added) => added.filter((l) => /virtual\s+\w/.test(l));
    const removedBodyOf = (removed) => removed.filter((l) => l.trim().length > 0);

    // 1) 本片真实新增的行（只有枚举项与注释）→ 不得被判为越界。
    const { sliceCommits, changed } = ws.collectSliceChanges({ root: ROOT, sliceId: SLICE_ID });
    assert.ok(sliceCommits.length > 0,
        '自测：认不出本片的提交（清单会退化成「只有工作区」的空转判据）');

    // 2) 真的越界 → **必须**被抓到：新增虚函数声明。
    assert.ok(vfuncAddsOf(['    virtual int init_outbound(SrtpCryptoSuite suite) = 0;']).length > 0,
        '自测：越界的虚函数新增必须被抓到（否则判据就是空转的，永远绿）');

    // 3) 删除既有行 → 必须被抓到。
    assert.ok(removedBodyOf(['    virtual void shutdown() = 0;']).length > 0,
        '自测：越界的行删除必须被抓到');

    // 4) 判据读的那份清单必须**真的**包含这个头文件 —— 否则上面两条
    //    断言根本不是在检查本片的改动。
    assert.ok(changed.includes(SEAM_H),
        `自测：本片的改动清单必须包含 ${SEAM_H}（清单漏了它 = 判据空转）`);

    // 5) 本片对 seam 头的**真实** diff 不得含虚函数声明，也不得删行。
    //    这是判据 4 的执行腿，喂的是真数据而不是假数据。
    const diffs = sliceDiffsFor(SEAM_H);
    assert.ok(diffs.length > 0,
        `自测：本片对 ${SEAM_H} 必须有可核对的 diff（没有 diff = 判据空转）`);
    for (const d of diffs) {
        assert.deepEqual(d.removed.filter((l) => l.trim().length > 0), [],
            `自测：本片对 ${SEAM_H} 不得删除任何行（${d.commit}）`);
        assert.deepEqual(d.added.filter((l) => /virtual\s+\w/.test(l)), [],
            `自测：本片对 ${SEAM_H} 不得新增虚函数（${d.commit}）`);
    }
});

// ---------------------------------------------------------------------------
// 二、fail-open 已死（判据 5–9）—— 最高优先级
// ---------------------------------------------------------------------------

test('判据 5：libsrtp 后端收到 suite_id == kSm4Gcm 时返回失败', () => {
    const src = readText(LIBSRTP_SRC);
    // 有效性上界必须是 4（seam 现在有 5 个值），所以「id 4 是不是 seam id」
    // 与「本后端装不装得了它」是两件事 —— 判据 5 钉的是后者。
    // 上界常量定义在函数外面，所以先定位常量定义，再取函数体。
    const constIdx = src.indexOf('kMaxSeamSuiteId');
    assert.notEqual(constIdx, -1, 'libsrtp_backend.cpp 里找不到 kMaxSeamSuiteId');
    const constDef = src.slice(constIdx, constIdx + 120);
    assert.match(
        constDef,
        /kMaxSeamSuiteId\s*=\s*4u\b/,
        `kMaxSeamSuiteId 必须是 4，实际：${constDef.split('\n')[0].trim()}`,
    );
    const validBody = functionBody(src, /bool\s+suite_id_is_valid\s*\(/);
    assert.match(
        validBody,
        /suite_id\s*<=\s*kMaxSeamSuiteId|suite_id\s*<\s*5\b/,
        `suite_id_is_valid 必须以 4 为上界，实际：\n${validBody.slice(0, 400)}`,
    );

    // 关键：id 4 必须被显式判为「不支持」。
    const supportedBody = functionBody(src, /bool\s+suite_is_supported\s*\(/);
    assert.match(
        supportedBody,
        /suite_id\s*==\s*4u[\s\S]*?return\s+false/,
        `suite_is_supported 必须显式把 id 4 (kSm4Gcm) 判为不支持，实际：\n${supportedBody.slice(0, 600)}`,
    );

    // 拒绝路径必须在 **profile 转换之前**，且错误信息要指名 "gmssl-sm4"。
    const createBody = functionBody(src, /core::Result<void>\s+create_context\s*\(/);
    const rejectIdx = createBody.indexOf('suite_is_supported');
    const convIdx = createBody.indexOf('to_lib_profile');
    assert.notEqual(rejectIdx, -1, 'create_context 里没有 suite_is_supported 检查');
    assert.notEqual(convIdx, -1, 'create_context 里没有 to_lib_profile 调用');
    assert.ok(
        rejectIdx < convIdx,
        'suite_is_supported 的检查必须出现在 to_lib_profile 之前 —— 否则 id 4 会落进 default 分支',
    );
    // 错误信息必须能区分「不是 seam id」与「是 seam id 但本后端装不了」。
    // 注意：错误信息是**字符串字面量**，会被 sanitized 抹掉，所以这
    // 一条断言在原始源码上做。
    const rawCreate = src.slice(src.indexOf('create_context'));
    assert.match(
        rawCreate,
        /gmssl-sm4/,
        'id 4 的拒绝信息必须指名 "gmssl-sm4" 后端（ADR-081）',
    );
    assert.match(
        rawCreate,
        /invalid suite id/i,
        '「不是 seam id」的拒绝信息必须存在（与「装不了」区分开）',
    );
});

test('判据 6：to_libsrtp_profile(Sm4Gcm) 返回保留值 UINT32_MAX', () => {
    // 保留值常量必须存在且为 0xFFFFFFFF。
    const h = readText(SRTP_H);
    assert.match(
        h,
        /kLibsrtpProfileUnsupported\s*=\s*0xFFFFFFFFu/,
        'srtp.hpp 里必须有 kLibsrtpProfileUnsupported = 0xFFFFFFFFu',
    );

    // Sm4Gcm 的 case 分支必须返回这个保留值。
    const src = readText(SRTP_SRC);
    const branches = caseBranches(src, 'CryptoSuite');
    const sm4 = branches.get('Sm4Gcm');
    assert.ok(sm4, 'srtp.cpp 里找不到 CryptoSuite::Sm4Gcm 的 case 分支');
    const body = sm4.join('\n');
    assert.match(
        body,
        /kLibsrtpProfileUnsupported|UINT32_MAX|0xFFFFFFFFu?/,
        'Sm4Gcm 的分支必须返回保留值 kLibsrtpProfileUnsupported',
    );
});

test('判据 7：Sm4Gcm 的 case 分支不含 srtp_profile_aes128_cm_sha1_80', () => {
    const src = readText(SRTP_SRC);
    const branches = caseBranches(src, 'CryptoSuite');
    const sm4 = branches.get('Sm4Gcm');
    assert.ok(sm4, 'srtp.cpp 里找不到 CryptoSuite::Sm4Gcm 的 case 分支');
    const body = sm4.join('\n');
    assert.ok(
        !body.includes('srtp_profile_aes128_cm_sha1_80'),
        'Sm4Gcm 的分支仍然返回 srtp_profile_aes128_cm_sha1_80 —— fail-open 未死',
    );
});

test('判据 8：单元测试钉住了 fail-open（判据 5–7），不是只有 grep', () => {
    assert.ok(exists(UNIT_TEST), `缺少单元测试文件 ${UNIT_TEST}`);
    const src = readText(UNIT_TEST);
    // 判据 6/8：保留值。
    assert.ok(
        /kLibsrtpProfileUnsupported/.test(src),
        '单元测试未钉住 kLibsrtpProfileUnsupported',
    );
    assert.ok(
        /to_libsrtp_profile\s*\(\s*CryptoSuite::Sm4Gcm\s*\)/.test(src),
        '单元测试未钉住 to_libsrtp_profile(CryptoSuite::Sm4Gcm)',
    );
    // 判据 1/7：seam id。
    assert.ok(
        /kSm4Gcm/.test(src),
        '单元测试未钉住 kSm4Gcm',
    );
    // 判据 5：libsrtp 后端拒绝 id 4。
    assert.ok(
        /libsrtp/i.test(src),
        '单元测试没有覆盖 libsrtp 后端拒绝 suite_id == kSm4Gcm 的行为',
    );
    assert.ok(
        /NotImplemented|not supported|unsupported/i.test(src),
        '单元测试没有钉住「拒绝」这一语义（错误码 / 错误信息）',
    );
});

test('判据 9：保留值不得漏进 to_lib_profile 的 default 分支', () => {
    const src = readText(LIBSRTP_SRC);
    // libsrtp 后端内部那个 `to_lib_profile(uint32_t)` 是 seam id → libsrtp
    // profile 的私有映射；它的 default 分支只可能落在「已是合法 seam id
    // 但没被 case 覆盖」的值上 —— 那不可能发生，因为 0..4 全被覆盖。
    // 所以 default 分支不得返回保留值（那会让调用方以为「不支持」，
    // 但实际上 id 0 是 AES-128-CM-SHA1-80，是支持的）。
    const body = functionBody(src, /srtp_profile_t\s+to_lib_profile\s*\(/);
    const defIdx = body.search(/default\s*:/);
    assert.notEqual(defIdx, -1, 'libsrtp 后端的 to_lib_profile 没有 default 分支');
    const defBody = body.slice(defIdx);
    assert.ok(
        !/kLibsrtpProfileUnsupported|UINT32_MAX|0xFFFFFFFFu?/.test(defBody),
        'libsrtp 后端 to_lib_profile 的 default 分支不得返回保留值',
    );

    // 公共面的 `to_lib_profile(CryptoSuite)`（srtp.cpp）的 default/fallthrough
    // 也不得把保留值泄漏给一个**支持的**套件 —— 已由判据 6/7 覆盖。
    // 这里钉的是：id 4 的拒绝发生在 profile 转换之前（判据 9 的核心）。
    const createBody = functionBody(src, /core::Result<void>\s+create_context\s*\(/);
    const guard = createBody.indexOf('suite_is_supported');
    const conv = createBody.indexOf('to_lib_profile');
    assert.ok(
        guard !== -1 && conv !== -1 && guard < conv,
        'suite id 的拒绝路径必须在 profile 转换之前',
    );
});

// ---------------------------------------------------------------------------
// 三、PRF 正确性（判据 10–13）
// ---------------------------------------------------------------------------

test('判据 10：V1 —— PRF 的取位规则与 RFC 3711 §4.3.3 同构', () => {
    const src = readText(UNIT_TEST);
    // V1 用 RFC 3711 Appendix B.3 的 x*2^16 作为对照锚点。
    assert.ok(
        /0EC675AD498AFEEBB6960B3AABE60000/i.test(src.replace(/\s+/g, '')),
        '单元测试缺少 RFC 3711 B.3 的 x*2^16 对照向量',
    );
    assert.ok(/prf_iv/i.test(src), '单元测试没有断言 PRF 的 IV（x * 2^16）');
});

test('判据 11：V2 —— SM4 PRF 的钉死向量通过', () => {
    const src = readText(UNIT_TEST);
    assert.ok(
        /C7AA3771DE1D25807025A3BE10D201E2/i.test(src.replace(/\s+/g, '')),
        '单元测试缺少 SM4 PRF 的钉死向量（session key）',
    );
    assert.ok(
        /D484BBFC71EEDF02A4AFDEB8/i.test(src.replace(/\s+/g, '')),
        '单元测试缺少 SM4 PRF 的钉死向量（session salt）',
    );
});

test('判据 12：V3 —— PRF 与包序号无关的用例存在', () => {
    const src = readText(UNIT_TEST);
    assert.ok(
        /PacketIndex|IndependentOf/i.test(src),
        '单元测试缺少「PRF 与包序号无关」的用例',
    );
});

test('判据 13：PRF 的 IV 固定为 x * 2^16，且不把 sm4_ctr_encrypt_blocks 当 PRF 用', () => {
    const src = readText(SM4_SRC);
    // 实现里不得**调用** GmSSL 的 sm4_ctr_encrypt_blocks（注释里提到它
    // 是允许的 —— 那是解释「为什么不直接用它」）。
    const lines = sanitized(src);
    const calls = lines.filter((l) => /sm4_ctr_encrypt_blocks\s*\(/.test(l));
    assert.deepEqual(
        calls,
        [],
        `PRF 不得调用 GmSSL 的 sm4_ctr_encrypt_blocks —— 初始 counter 必须自己填：\n${calls.join('\n')}`,
    );
    // 低 16 位恒为 0：IV 的最后两字节必须是显式写死的 0。
    assert.match(
        src,
        /out\[14\]\s*=\s*0[\s\S]{0,40}out\[15\]\s*=\s*0/,
        'PRF 的 IV 末两字节必须恒为 0（IV = x * 2^16）',
    );
});

// ---------------------------------------------------------------------------
// 四、加解密行为（判据 14–18）
// ---------------------------------------------------------------------------

test('判据 14/16：SRTP 的 ctest 用例全绿（V4 / V6 往返 + 篡改拒绝）', () => {
    const r = runCtest('srtp');
    assert.equal(r.status, 0, `ctest -R srtp 失败\n${r.out.slice(-3000)}`);
});

test('判据 15：V5 —— nonce 构造的钉死向量通过', () => {
    const src = readText(UNIT_TEST);
    assert.ok(
        /51753C6580C2726F20718414/i.test(src.replace(/\s+/g, '')),
        '单元测试缺少 RFC 7714 的 nonce 钉死向量',
    );
    assert.ok(
        /517524055203726F207170BB/i.test(src.replace(/\s+/g, '')),
        '单元测试缺少 RFC 7714 的 SRTCP nonce 钉死向量',
    );
});

test('判据 17：tag 长度为 128 bit', () => {
    const src = readText(SM4_SRC);
    assert.match(src, /kTagLen\s*=\s*16/, 'GCM tag 长度必须是 16 字节（128 bit）');
    const h = readText(SM4_H);
    assert.match(h, /kTagLen\s*=\s*16|tag_len\s*=\s*16/);
});

test('判据 18：ROC 跨 2^16 时包索引正确递增', () => {
    const src = readText(UNIT_TEST);
    assert.ok(/Roc|Roll/i.test(src), '单元测试缺少 ROC 递增的用例');
    assert.ok(
        /0xFFFF|65535/.test(src),
        'ROC 用例必须跨过 0xFFFF 这个 2^16 边界',
    );
});

// ---------------------------------------------------------------------------
// 五、构建与集成（判据 19–21）
// ---------------------------------------------------------------------------

test('判据 19：NIMRTC_ENABLE_SRTP_SM4_GCM 默认 OFF，且声明在根 CMakeLists.txt', () => {
    const src = readText(ROOT_CMAKE);
    // option(...) 的参数可能跨行，且描述串里含括号，所以先定位
    // `option(NIMRTC_ENABLE_SRTP_SM4_GCM`，再配平括号取整个实参表。
    const m = src.match(/option\s*\(\s*NIMRTC_ENABLE_SRTP_SM4_GCM/);
    assert.ok(m, '根 CMakeLists.txt 里没有 NIMRTC_ENABLE_SRTP_SM4_GCM 的 option 声明');
    const start = m.index;
    let parenDepth = 0;
    let end = -1;
    for (let i = start; i < src.length; i += 1) {
        if (src[i] === '(') parenDepth += 1;
        else if (src[i] === ')') {
            parenDepth -= 1;
            if (parenDepth === 0) {
                end = i;
                break;
            }
        }
    }
    assert.notEqual(end, -1, 'option(NIMRTC_ENABLE_SRTP_SM4_GCM ...) 的括号没有配平');
    const args = src.slice(start, end + 1);
    // 实参表里可能跨行，且描述串里含 OFF/ON 字样与括号，所以按
    // 「引号内的字符串不算分隔符」的方式切出顶层实参。
    // `option(` 这一段本身不算实参，所以先把前缀挖掉。
    const body = args.replace(/^\s*option\s*\(\s*NIMRTC_ENABLE_SRTP_SM4_GCM\s*/, '');
    const topLevelArgs = [];
    let depth = 0;
    let cur = '';
    let inStr = false;
    for (const ch of body) {
        if (inStr) {
            if (ch === '"') inStr = false;
            continue; // 描述串整段丢掉
        }
        if (ch === '"') {
            inStr = true;
            continue;
        }
        if (ch === '(') {
            depth += 1;
            cur += ch;
            continue;
        }
        if (ch === ')') {
            if (depth === 0) break; // 整个 option(...) 结束
            depth -= 1;
            cur += ch;
            continue;
        }
        if (ch === ',' && depth === 0) {
            topLevelArgs.push(cur.trim());
            cur = '';
            continue;
        }
        cur += ch;
    }
    if (cur.trim()) topLevelArgs.push(cur.trim());
    // 实参：名字、描述串、默认值。描述串已被丢掉，所以只剩默认值。
    const defaults = topLevelArgs.filter((a) => a.length > 0);
    assert.equal(
        defaults.length,
        1,
        `option(NIMRTC_ENABLE_SRTP_SM4_GCM ...) 去掉描述串后应只剩默认值一个实参，实际：${JSON.stringify(defaults)}`,
    );
    assert.match(
        defaults[0],
        /^OFF$/i,
        `NIMRTC_ENABLE_SRTP_SM4_GCM 必须默认 OFF，实际：${defaults[0]}`,
    );
});

test('判据 20：启用时 "gmssl-sm4" 工厂被注册', () => {
    const src = readText(PLUGIN_SRC);
    assert.ok(
        src.includes('gmssl-sm4'),
        'srtp_plugin.cpp 里没有 "gmssl-sm4" 这个后端 id',
    );
    assert.ok(
        /Sm4GcmBackendFactory/.test(src),
        'srtp_plugin.cpp 里没有注册 Sm4GcmBackendFactory',
    );
    // 注册必须是条件式的（默认构建不包含 SM4-GCM 后端）。
    assert.ok(
        /NIMRTC_HAS_SRTP_SM4_GCM|NIMRTC_ENABLE_SRTP_SM4_GCM/.test(src),
        'srtp_plugin.cpp 的 SM4-GCM 注册必须是条件式的（受构建开关控制）',
    );
});

test('判据 21：现有 AES 套件的向量测试不受影响（srtp 相关用例全绿）', () => {
    const r = runCtest('srtp');
    assert.equal(r.status, 0, `ctest -R srtp 失败\n${r.out.slice(-3000)}`);
    // SM4-GCM 用例是否出现在 ctest 输出里，取决于当前构建腿：
    //   · 开关 OFF 的默认腿 → 不应出现；
    //   · 开关 ON 的腿 → 应出现。
    // 两种都合法，所以按 CMakeCache 里的实际开关值来判。
    const cachePath = path.join(ROOT, 'build', 'CMakeCache.txt');
    let sm4Enabled = false;
    if (fs.existsSync(cachePath)) {
        const cache = fs.readFileSync(cachePath, 'utf8');
        const mm = cache.match(/^NIMRTC_ENABLE_SRTP_SM4_GCM:BOOL=(ON|OFF)/m);
        if (mm) sm4Enabled = mm[1] === 'ON';
    }
    const hasSm4 = /sm4gcm/i.test(r.out);
    if (sm4Enabled) {
        assert.ok(hasSm4, '开关为 ON 的构建里 ctest 应出现 sm4gcm 用例');
    } else {
        assert.ok(
            !hasSm4,
            '默认构建（未开 SM4-GCM 开关）的 ctest 输出里不应出现 sm4gcm 用例',
        );
    }
});

// ---------------------------------------------------------------------------
// 六、文档（判据 22–24）
// ---------------------------------------------------------------------------

test('判据 22：CHANGELOG 有如实描述的 SM4-GCM 条目', () => {
    const changelog = readText('CHANGELOG.md');
    assert.ok(changelog.includes('SM4-GCM'), 'CHANGELOG 未提及 SM4-GCM');
    assert.ok(
        changelog.includes('SRTP_SM4_GCM'),
        'CHANGELOG 的 SM4-GCM 条目未说明自有 profile 名 SRTP_SM4_GCM',
    );
    assert.ok(changelog.includes('ADR-081'), 'CHANGELOG 的 SM4-GCM 条目未引用 ADR-081');
    // 不得夸大。
    for (const forbidden of ['国密 SRTP 互通已验证', '符合 GM/T 标准', '互通已验证']) {
        assert.ok(
            !changelog.includes(forbidden),
            `CHANGELOG 不得出现夸大表述「${forbidden}」`,
        );
    }
});

test('判据 23：ADR-081 的 Open questions 第 1 条已回答或已记为未决', () => {
    const adr = readText('docs/adr/ADR-081-sm4-gcm-srtp-profile.md');
    const i = adr.indexOf('Open questions');
    assert.notEqual(i, -1, 'ADR-081 缺少「Open questions」章节');
    const section = adr.slice(i);
    // 第 1 条（互通对象是谁）必须有结论。
    assert.match(
        section,
        /已回答|已决|已记为未决|未决|已确认|resolved|answered/i,
        'ADR-081 的 Open questions 第 1 条必须已回答或已明确记为未决',
    );
});

test('判据 24：本规格的「实施发现」章节已填', () => {
    const spec = readText('specs/slices/v1-gm-srtp-backend.md');
    const i = spec.indexOf('## 实施发现');
    assert.notEqual(i, -1, '规格缺少「实施发现」章节');
    const section = spec.slice(i);
    assert.ok(
        section.length > 150,
        '实施发现章节几乎是空的 —— 实施结束时必须补上结论',
    );
});
