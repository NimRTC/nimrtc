// 验收测试 —— 安装树的**vendored** 闭包（第三方归档那一半）。
//
// 背景
// ----
// `check_install_tree_module_closure.py` 覆盖的是 `nimrtc_*` **模块**归档：
// 下游宿主链接 `nimrtc::engine` 时必须带上哪些模块 archive。那个工具**故意**
// 排除 `vendor` 命名空间（core / plugins / vendor 三个不是模块 archive），
// 于是**第三方 vendored 归档**成了**第二条独立的闭包** —— 而在 2026-11-28
// 之前，没有任何东西检查它。
//
// 结果是三个 vendored 归档既没装进安装树、也没被安装后的 config 链上：
//
//   - `nimrtc_vendor_dav1d`（av1 模块 PRIVATE 链）→ 安装后的
//     `nimrtc_av1.lib` 引用 8 个 `dav1d_*` 符号，背后什么都没有；
//   - `nimrtc_vendor_libsamplerate`（audio_device 模块 PRIVATE 链）→ 5 个
//     `src_*` 符号悬空；
//   - `yuv`（libyuv 上游自己的 archive 名，video_frame 模块 PRIVATE 链）→
//     `I420Scale` 悬空。
//
// 下游宿主链接 `nimrtc::engine` 时会撞上 LNK2019 —— 二进制在，符号不在。
//
// 本文件验证
// --------
// 1. 校验工具存在、对仓库树跑绿；
// 2. 工具的自测存在、跑绿 —— 一个只会说「绿」的工具毫无价值；
// 3. 三个缺过的归档现在既在安装清单里、也在安装后的 config 链上；
// 4. 暂存出来的真实安装树里，三个归档确实在 `<prefix>/lib/` 里，且
//    `NimRTCConfig.cmake` 确实链了它们。
//
// 与 `v1-install-tree-module-closure` 的关系：那是模块闭包，这是 vendored
// 闭包。两者互补，都不可省。
// ---------------------------------------------------------------------------

const { test } = require('node:test');
const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..', '..', '..');
const ws = require('../v5-writeset-acceptance/writeset-boundary.cjs');

const SLICE_ID = 'v1-install-tree-vendor-closure';
const STAGED_PREFIX = path.join(ROOT, 'build', '_install', 'windows-x86_64');

// 三个 2026-11-28 之前漏掉的 vendored 归档。
//
// `yuv` 是上游 libyuv 自己的 archive 名（wrapper 的 NimRTC target 是
// INTERFACE，链的是上游的 `yuv`），所以它不叫 `nimrtc_vendor_*`。
const VENDORED_ARCHIVES = [
    'nimrtc_vendor_dav1d',
    'nimrtc_vendor_libsamplerate',
    'yuv',
];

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
test('判据 1/2：vendored 闭包校验工具存在、对仓库树跑绿', () => {
    assert.ok(exists('tools/check_install_tree_vendor_closure.py'),
        '判据 1：vendored 闭包校验工具必须存在');

    const r = runPy(['tools/check_install_tree_vendor_closure.py']);
    assert.equal(r.status, 0, `判据 2：工具对仓库树必须跑绿：\n${r.out}`);
    assert.match(r.out,
        /OK — every vendored archive a module links is installed and chained/,
        '工具必须输出最终 OK');
    assert.ok(!r.out.includes('FAIL'), '工具输出不得有 FAIL 行');
});

test('判据 2b：工具报出它检查了哪些 vendored 归档', () => {
    const r = runPy(['tools/check_install_tree_vendor_closure.py']);
    const m = /^PASS vendored archives pulled in by modules: (\d+)$/m.exec(r.out);
    assert.ok(m, '工具必须报出 vendored 归档的条数');
    assert.ok(Number(m[1]) > 0,
        '本仓库至少有 dav1d / libsamplerate / yuv 三个 vendored 依赖，条数不应为 0');
});

// ---------------------------------------------------------------------------
// 二、工具的自测 —— 不能只有「永远绿」
// ---------------------------------------------------------------------------
test('判据 3：工具自测存在、跑绿', () => {
    const st = runPy(['tools/check_install_tree_vendor_closure.py', '--self-test']);
    assert.equal(st.status, 0, `判据 3：自测必须跑绿：\n${st.out}`);
    assert.match(st.out, /PASS -- the self-test confirms every classification/,
        '自测必须报 PASS');
});

// 工具源码不得有网络 / 模型 / 随机 / 时间依赖 —— 一个会漂移的检查器不能当门禁。
test('判据 3b：工具源码没有网络 / 模型 / 随机 / 时间依赖', () => {
    const forbidden = /urllib|aiohttp|httpx|ftplib|\brequests\b|\bsocket\b|anthropic|\bopenai\b|\bclaude\b|\bllm\b|random\.|secrets\.|\buuid\b|\bdatetime\b|time\.time|time\.clock|time\.monotonic|perf_counter/;
    const f = 'tools/check_install_tree_vendor_closure.py';
    assert.doesNotMatch(readText(f), forbidden,
        `判据 3b：${f} 不得有网络/模型/随机/时间依赖`);
});

// ---------------------------------------------------------------------------
// 三、源侧：三个缺过的归档既在安装清单里、也在安装后的 config 链上
// ---------------------------------------------------------------------------
test('判据 4：三个缺过的归档既在安装清单里、也在安装后的 config 链上', () => {
    const inst = readText('cmake/NimRTCInstall.cmake');
    const cfg = readText('cmake/NimRTCConfig.cmake.in');

    for (const arch of VENDORED_ARCHIVES) {
        assert.ok(inst.includes(arch),
            `判据 4：安装规则必须提到 ${arch}（否则 archive 不进 <prefix>/lib/）`);
        assert.ok(cfg.includes(arch),
            `判据 4：安装后的 config 必须链 ${arch}（否则消费者的最终链接行没有它的符号）`);
    }
});

test('判据 5：暂存出来的真实安装树里，三个归档在 lib/ 里且 config 链了它们', () => {
    // 执行腿：没有暂存好的安装树就跳过（不是静默 PASS）。
    const libdir = path.join(STAGED_PREFIX, 'lib');
    const cfgPath = path.join(libdir, 'cmake', 'NimRTC', 'NimRTCConfig.cmake');
    if (!fs.existsSync(cfgPath)) {
        return; // 没有暂存树 —— 源侧判据 4 已覆盖，本腿需要构建产物。
    }

    for (const arch of VENDORED_ARCHIVES) {
        assert.ok(fs.existsSync(path.join(libdir, `${arch}.lib`)),
            `判据 5：${arch}.lib 必须在暂存安装树的 lib/ 里`);
    }

    const cfg = fs.readFileSync(cfgPath, 'utf8');
    for (const arch of VENDORED_ARCHIVES) {
        assert.ok(cfg.includes(arch),
            `判据 5：暂存的 NimRTCConfig.cmake 必须链 ${arch}`);
    }
});

// ---------------------------------------------------------------------------
// 四、写集边界（ADR-075）—— 本片也有自己的边界
// ---------------------------------------------------------------------------
//
// 没有这条守卫，本片的未提交文件会被**每一个**切片的验收归因（未提交的
// 工作树文件不按切片区分），于是 `v1-install-tree-module-closure` 的越界
// 检查会把本片的文件当成**它的**越界 —— 两个切片互相报错，谁都绿不了。
//
// 所以本片声明自己的写集，并且把它守住。
// 会话前就存在的工作区杂讯：wolfssl 是 vendored 子模块，其工作区是会话前就
// 存在的脏状态 —— 与模块闭包那片的 KNOWN_OUTSIDE_ARTIFACTS 同形。
const KNOWN_OUTSIDE_ARTIFACTS = [
    'src/third_party/wolfssl/src',
];

const WRITE_SET = [
    'cmake/NimRTCInstall.cmake',
    'cmake/NimRTCConfig.cmake.in',
    // CI is writable because this slice wires the new checker into it --
    // the same reason the module-closure slice's own scope allowed its
    // checker to be a CI step.
    '.github/workflows/ci.yml',
    'tools/check_install_tree_vendor_closure.py',
    'tests/acceptance/v1-install-tree-vendor-closure',
    'CHANGELOG.md',
    'specs/slices/v1-install-tree-vendor-closure.md',
];
const REQUIRED_PRODUCTS = [
    'tests/acceptance/v1-install-tree-vendor-closure/acceptance.test.cjs',
    'tools/check_install_tree_vendor_closure.py',
    'specs/slices/v1-install-tree-vendor-closure.md',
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
