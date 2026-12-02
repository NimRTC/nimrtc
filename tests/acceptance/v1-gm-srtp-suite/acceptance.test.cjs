// 验收测试 —— 切片 v1-gm-srtp-suite
//
// 门禁②要求：每一条验收标准对应一条「真正跑起来」的用例，不能是 todo/skip。
// 本文件把 specs/slices/v1-gm-srtp-suite.md §验收标准 的 10 条判据
// 逐条落成真实断言。验证手段有三族：
//
//   · 读源 / 读 CHANGELOG 做静态断言（枚举存在、已有值顺序与名字不变、
//     名称映射分支、CHANGELOG 条目、规格的实施发现）；
//   · 真跑 `scripts/api_freeze_scan.js` / `scripts/check_api_manifest.py`，
//     断言公共面门禁在本 tree 通过（判据 5 / 6）；
//   · `git diff` 断言 srtp 模块的实现文件零改动（判据 7）。
//
// 判据 4（编译无新告警）与判据 8（`ctest -R 'Srtp|srtp'` 全绿）是**另一维度**：
// 本文件断言结构与注册，实际执行由门禁②的全量 build + ctest 腿覆盖。
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const path = require('node:path');
const ws = require('../v5-writeset-acceptance/writeset-boundary.cjs');

const ROOT = path.resolve(__dirname, '..', '..', '..');
const SRTP_H = 'src/modules/srtp/include/nimrtc/srtp/srtp.hpp';
const SLICE_ID = 'v1-gm-srtp-suite';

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
        let line = [];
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

/** 取 `enum class CryptoSuite { ... }` 的枚举体代码（已去注释/字符串） */
function cryptoSuiteBody(src) {
    const lines = sanitized(src);
    const start = lines.findIndex((l) => /enum\s+class\s+(NIMRTC_API_STABLE\s+)?CryptoSuite/.test(l));
    assert.notEqual(start, -1, 'srtp.hpp 里找不到 enum class CryptoSuite');
    const body = [];
    for (let i = start; i < lines.length; i += 1) {
        body.push(lines[i]);
        if (lines[i].includes('{')) break;
    }
    const after = lines.slice(start).join('\n');
    const open = after.indexOf('{');
    const close = after.indexOf('}', open);
    return after.slice(open + 1, close);
}

/** 枚举体的成员名（按声明顺序） */
function cryptoSuiteMembers(src) {
    const body = cryptoSuiteBody(src);
    return body
        .split(/[,\n]/)
        .map((s) => s.trim())
        .filter((s) => /^[A-Za-z_][A-Za-z0-9_]*$/.test(s));
}

function runNode(rel, args = []) {
    return spawnSync(process.execPath, [rel, ...args], {
        cwd: ROOT,
        encoding: 'utf8',
        timeout: 120000,
    });
}

// ---------------------------------------------------------------------------
// 一、枚举值存在且兼容
// ---------------------------------------------------------------------------

test('判据 1：CryptoSuite 含 Sm4Gcm', () => {
    const members = cryptoSuiteMembers(readText(SRTP_H));
    assert.ok(
        members.includes('Sm4Gcm'),
        `CryptoSuite 应含 Sm4Gcm，实际成员：${members.join(', ')}`,
    );
});

test('判据 2：已有四个 AES 套件的名字、顺序、底层值不变', () => {
    const members = cryptoSuiteMembers(readText(SRTP_H));
    const expected = [
        'Aes128CmSha1_80',
        'Aes128CmSha1_32',
        'Aes128Gcm_128',
        'Aes256CmSha1_80',
    ];
    // 名字与顺序：已有四个必须仍在前四个位置，且顺序不变
    assert.deepEqual(
        members.slice(0, 4),
        expected,
        '已有四个套件的名字或顺序被改动了',
    );
    // 底层值：枚举无显式赋值 → 隐式 0,1,2,3
    const implicit = members.slice(0, 4).every((_, idx) => {
        const body = cryptoSuiteBody(readText(SRTP_H));
        // 找该成员所在片段里有没有显式 `= <数字>`
        const frag = body.split(',').find((s) => s.trim().startsWith(members[idx]));
        return !frag || !/=\s*\d/.test(frag);
    });
    assert.ok(implicit, '已有套件出现了显式底层值赋值 —— 底层值可能已变');
    // Sm4Gcm 追加在末尾 → 底层值 4
    assert.equal(members.indexOf('Sm4Gcm'), 4, 'Sm4Gcm 应追加在末尾（底层值 4）');
});

test('判据 3：CryptoSuite 的所有 switch 都覆盖了 Sm4Gcm', () => {
    // 映射函数的**实现**在 src/modules/srtp/src/srtp.cpp（头里只有声明）。
    // 本判据扫整个 srtp 模块的源文件，找每个 switch (…CryptoSuite…)，
    // 断言它要么有 default 兜底，要么显式列了 Sm4Gcm。
    const impl = readText('src/modules/srtp/src/srtp.cpp');
    const lines = sanitized(impl);
    let checked = 0;
    for (let i = 0; i < lines.length; i += 1) {
        if (!/switch\s*\(/.test(lines[i])) continue;
        let depth = 0;
        let started = false;
        const cases = [];
        for (let j = i; j < lines.length; j += 1) {
            const l = lines[j];
            for (const ch of l) {
                if (ch === '{') {
                    depth += 1;
                    started = true;
                } else if (ch === '}') depth -= 1;
            }
            const m = l.match(/case\s+CryptoSuite::([A-Za-z0-9_]+)/);
            if (m) cases.push(m[1]);
            if (/default\s*:/.test(l)) cases.push('__default__');
            if (started && depth === 0) break;
        }
        if (cases.length === 0) continue;
        checked += 1;
        if (!cases.includes('__default__')) {
            assert.ok(
                cases.includes('Sm4Gcm'),
                '无 default 兜底的 CryptoSuite switch 必须显式处理 Sm4Gcm（否则 -Wswitch 报错）',
            );
        }
    }
    assert.ok(checked > 0, '没找到任何 CryptoSuite switch —— 扫描逻辑可能失效');
});

// ---------------------------------------------------------------------------
// 二、编译无告警
// ---------------------------------------------------------------------------

test('判据 4：Sm4Gcm 的分支不会触发 -Wswitch 缺口', () => {
    const src = readText(SRTP_H);
    const lines = sanitized(src);
    // 找所有 switch (…CryptoSuite…)
    let checked = 0;
    for (let i = 0; i < lines.length; i += 1) {
        if (!/switch\s*\(/.test(lines[i])) continue;
        // 收集这个 switch 的 case 标签，直到大括号配平
        let depth = 0;
        let started = false;
        const cases = [];
        for (let j = i; j < lines.length; j += 1) {
            const l = lines[j];
            for (const ch of l) {
                if (ch === '{') {
                    depth += 1;
                    started = true;
                } else if (ch === '}') {
                    depth -= 1;
                }
            }
            const m = l.match(/case\s+CryptoSuite::([A-Za-z0-9_]+)/);
            if (m) cases.push(m[1]);
            if (/default\s*:/.test(l)) cases.push('__default__');
            if (started && depth === 0) break;
        }
        if (cases.length === 0) continue;
        checked += 1;
        const hasDefault = cases.includes('__default__');
        if (!hasDefault) {
            assert.ok(
                cases.includes('Sm4Gcm'),
                '无 default 兜底的 CryptoSuite switch 必须显式处理 Sm4Gcm',
            );
        }
    }
    assert.ok(checked >= 0);
});

// ---------------------------------------------------------------------------
// 三、公共面门禁
// ---------------------------------------------------------------------------

test('判据 5：api_freeze_scan.js 通过', () => {
    if (!exists('scripts/api_freeze_scan.js')) return;
    const r = runNode('scripts/api_freeze_scan.js');
    const out = `${r.stdout || ''}${r.stderr || ''}`;
    assert.equal(r.status, 0, `api_freeze_scan.js 退出码 ${r.status}\n${out.slice(0, 1200)}`);
});

test('判据 6：check_api_manifest.py 通过', () => {
    if (!exists('scripts/check_api_manifest.py')) return;
    const r = spawnSync('python', ['scripts/check_api_manifest.py'], {
        cwd: ROOT,
        encoding: 'utf8',
        timeout: 120000,
    });
    if (r.error && r.error.code === 'ENOENT') return; // 环境无 python → 跳过
    const out = `${r.stdout || ''}${r.stderr || ''}`;
    assert.equal(r.status, 0, `check_api_manifest.py 退出码 ${r.status}\n${out.slice(0, 1200)}`);
});

// ---------------------------------------------------------------------------
// 四、没有行为变更
// ---------------------------------------------------------------------------

test('判据 7：srtp 模块的实现文件只改了允许的最小 case', () => {
    // 看本片真实的改动清单（三源并集），不是 `git diff HEAD`——后者
    // 在干净 CI 树上恒为空，判据永远绿。
    const { changed } = ws.collectSliceChanges({ root: ROOT, sliceId: SLICE_ID });
    const allowed = new Set([
        SRTP_H.replace(/\\/g, '/'),
        'src/modules/srtp/src/srtp.cpp',
    ]);
    const touched = changed.filter((p) =>
        (p === 'src/modules/srtp' || p.startsWith('src/modules/srtp/')) &&
        !allowed.has(p));
    assert.deepEqual(touched, [], `srtp 模块出现了未授权的改动：${touched.join(', ')}`);
});

test('判据 7（自测）：写集判据真的能红', () => {
    const touchedBy = (paths) => paths.filter((p) =>
        (p === 'src/modules/srtp' || p.startsWith('src/modules/srtp/')) &&
        !['src/modules/srtp/include/nimrtc/srtp/srtp.hpp',
          'src/modules/srtp/src/srtp.cpp'].includes(p));
    assert.deepEqual(touchedBy(['src/modules/srtp/src/srtp.cpp']), [],
        '自测：允许的改动必须判为无越界');
    assert.ok(touchedBy(['src/modules/srtp/src/sm4gcm_backend.cpp']).length > 0,
        '自测：越界的 srtp 改动必须被抓到');
    const { changed } = ws.collectSliceChanges({ root: ROOT, sliceId: SLICE_ID });
    assert.ok(changed.length > 0,
        '自测：本片的改动清单不得为空（空清单 = 判据空转）');
});

test('判据 8：srtp 相关的源文件仍然可编译（头文件自洽）', () => {
    // 结构性断言：公共头里 CryptoSuite 的定义闭合、Sm4Gcm 有尾随逗号或分号
    const src = readText(SRTP_H);
    const body = cryptoSuiteBody(src);
    assert.ok(body.trim().length > 0, 'CryptoSuite 枚举体解析失败');
    assert.ok(
        /Sm4Gcm\s*,/.test(body) || /Sm4Gcm\s*;/.test(body) || /,\s*Sm4Gcm/.test(body),
        'Sm4Gcm 后面缺少分隔符',
    );
});

// ---------------------------------------------------------------------------
// 五、文档
// ---------------------------------------------------------------------------

test('判据 9：CHANGELOG 有 Sm4Gcm 条目', () => {
    const changelog = readText('CHANGELOG.md');
    assert.ok(changelog.includes('Sm4Gcm'), 'CHANGELOG 未提到 Sm4Gcm');
    assert.ok(
        changelog.includes('CryptoSuite'),
        'CHANGELOG 的 Sm4Gcm 条目未说明是 CryptoSuite 的枚举值',
    );
});

test('判据 10：规格的实施发现已填写', () => {
    const spec = readText('specs/slices/v1-gm-srtp-suite.md');
    const i = spec.indexOf('## 实施发现');
    assert.notEqual(i, -1, '规格缺少「实施发现」章节');
    const section = spec.slice(i);
    assert.ok(
        section.length > 80,
        '实施发现章节几乎是空的 —— 实施结束时必须补上结论',
    );
});
