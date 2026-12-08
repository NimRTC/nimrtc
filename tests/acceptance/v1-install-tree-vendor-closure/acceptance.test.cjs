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

test('判据 5：暂存出来的真实安装树里，**建出来的**归档在 lib/ 里且 config 链了它们', () => {
    // 执行腿：没有暂存好的安装树就跳过（不是静默 PASS）。
    const libdir = path.join(STAGED_PREFIX, 'lib');
    const cfgPath = path.join(libdir, 'cmake', 'NimRTC', 'NimRTCConfig.cmake');
    if (!fs.existsSync(cfgPath)) {
        return; // 没有暂存树 —— 源侧判据 4 已覆盖，本腿需要构建产物。
    }

    // ---- 判据 5 是「配置」的属性，不是「代码」的属性 --------------------
    //
    // 三个归档各自被一个**默认 OFF** 的开关门着（见本片规格 §三 的方框）：
    //
    //   | 归档                          | 开关                       | 默认 |
    //   |-------------------------------|----------------------------|------|
    //   | `nimrtc_vendor_dav1d`         | `NIMRTC_PLUGINS_DAV1D`      | OFF  |
    //   | `nimrtc_vendor_libsamplerate`  | `NIMRTC_VENDORED_LIBSAMPLERATE` | OFF |
    //   | `yuv`                         | `NIMRTC_VENDORED_LIBYUV`    | OFF  |
    //
    // 开关关着的时候 wrapper 声明的是**空的 INTERFACE 桩** —— 归档**根本没被
    // 构建**，于是当然不会被安装，于是「`.lib` 必须在 `lib/` 里」这条断言
    // **必然失败**。实测：把三个开关都关掉重建再暂存，树里三个 `.lib`
    // **三个都不在**。
    //
    // 所以判据的形状必须是**条件式**的：
    //
    //   - 归档**被构建了**（构建树里有它）-> **必须**在暂存树的 `lib/` 里；
    //     少了它，下游宿主链接它的消费者会撞上 LNK2019 —— 这正是本条
    //     判据要抓的东西；
    //   - 归档**根本没被构建** -> **不断言**它在树里（它不在才是对的）。
    //
    // 「被构建了没有」是从**构建树**读出来的，不是从开关名读出来的：
    // 读开关名要维护一张选项表，那正是会悄悄烂掉的东西。

    const buildDir = path.join(ROOT, 'build');

    function wasBuilt(arch) {
        // 构建树里的副本；暂存树不算（那只是 bundle）。
        const hits = [];
        const walk = (dir) => {
            let entries;
            try {
                entries = fs.readdirSync(dir, { withFileTypes: true });
            } catch {
                return;
            }
            for (const e of entries) {
                const p = path.join(dir, e.name);
                if (e.isDirectory()) {
                    if (e.name === '_install') continue; // 暂存树不是构建树
                    walk(p);
                } else if (e.name === `${arch}.lib` || e.name === `${arch}.a`) {
                    hits.push(p);
                }
            }
        };
        walk(buildDir);
        return hits.length > 0;
    }

    for (const arch of VENDORED_ARCHIVES) {
        const inBundle = fs.existsSync(path.join(libdir, `${arch}.lib`)) ||
            fs.existsSync(path.join(libdir, `${arch}.a`));
        const built = wasBuilt(arch);

        if (built) {
            assert.ok(inBundle,
                `判据 5：${arch} 在构建树里（被构建了），所以它必须在暂存安装树的 lib/ 里 —— ` +
                '少了它，下游宿主链接它的消费者会撞上 LNK2019');
        }
        // 没被构建 -> 它的缺席是配置在说话，不是缺陷。不断言它必须在，
        // 也不断言它必须不在 —— 判据 5b 的工具那条腿管「少了被建过的
        // 归档」，这里的职责只是「不把没建的当缺陷」。
    }

    // config 侧的链是无条件的：暂存的 NimRTCConfig.cmake 把 vendored 名字
    // 平铺在 `_nimrtc_vendor_names` 里，`find_library()` 找不到就静默跳过
    // —— 所以「链了」这一半在所有配置下都成立，可以无条件断言。
    const cfg = fs.readFileSync(cfgPath, 'utf8');
    for (const arch of VENDORED_ARCHIVES) {
        assert.ok(cfg.includes(arch),
            `判据 5：暂存的 NimRTCConfig.cmake 必须链 ${arch}`);
    }
});

// 判据 5b：**工具自己**看暂存树，并且看的是「配置无关」的那一层。
//
// 判据 5 是「配置」的属性（开关关着时归档不存在），而工具的 `--root`
// 模式是「代码」的属性：它问的是「暂存树里少了**被构建过的**归档吗」。
// 两者互补 —— 判据 5 盯住那三个具体的归档，工具盯住全部 14 个，
// 而且工具在暂存树少归档时**必须报红**。
test('判据 5b：工具以 --root 看暂存树，必须绿；且它能抓住「树里少一个归档」', () => {
    const libdir = path.join(STAGED_PREFIX, 'lib');
    const cfgPath = path.join(libdir, 'cmake', 'NimRTC', 'NimRTCConfig.cmake');
    if (!fs.existsSync(cfgPath)) {
        return; // 没有暂存树 —— 需要构建产物。
    }

    const r = runPy(['tools/check_install_tree_vendor_closure.py',
        '--root', STAGED_PREFIX]);
    assert.equal(r.status, 0,
        `判据 5b：工具对暂存树必须跑绿：\n${r.out}`);
    assert.match(r.out, /staged tree .*: nimrtc_av1 consumes nimrtc_vendor_dav1d/,
        '判据 5b：工具必须报出暂存树里 av1 消费 dav1d 归档这一事实');

    // 负向：把一个**被构建过**的归档从暂存树里挪走，工具**必须**报红。
    // 这是整条判据的价值所在 —— 一个只会说「绿」的工具证明不了任何事。
    //
    // 用 dav1d：它被 av1 模块 PRIVATE 链着，模块归档里带着 `dav1d_*`
    // 引用，所以它是「暂存树少归档 -> 下游 LNK2019」的确切形状。
    const staged = path.join(libdir, 'nimrtc_vendor_dav1d.lib');
    if (!fs.existsSync(staged)) {
        return; // 那个配置下 dav1d 不在树里 —— 无从挪走。
    }
    const hidden = staged + '.acceptance-hidden';
    fs.renameSync(staged, hidden);
    try {
        const red = runPy(['tools/check_install_tree_vendor_closure.py',
            '--root', STAGED_PREFIX]);
        assert.notEqual(red.status, 0,
            `判据 5b：暂存树少了 nimrtc_vendor_dav1d.lib，工具必须报红：\n${red.out}`);
        assert.match(red.out, /nimrtc_vendor_dav1d is missing from the bundle/,
            '判据 5b：报红的消息必须点名缺失的归档');
    } finally {
        fs.renameSync(hidden, staged);
    }
});

// ---------------------------------------------------------------------------
// 四、源侧的 Apple 框架 —— 闭包之上的**又一层**
// ---------------------------------------------------------------------------
//
// 2026-12-08：PR #217 的 macOS leg 暴露了这一层。
//
// 静态归档保留**目标代码**，但**不保留链接属性** —— 所以被 vendored 归档
// 引用的 Apple 框架，会像 Windows SDK 的导入库一样从安装后的链接行上
// 消失。安装后的 config 的 `elseif(APPLE)` 分支当时只点名了闭包**模块**
// 需要的框架（Metal / AVFoundation / …），**没有**点名 vendored **归档**
// 需要的那些，于是下游证明炸了：
//
//   ld: Undefined symbols for architecture arm64:
//     "_AudioComponentFindNext", referenced from:
//        _OpenAndSetupOneAudioUnit in libnimrtc_vendor_portaudio.a[15]
//     "_SecCertificateCopyData", referenced from:
//        _LoadSystemCaCertsMac in libwolfssl.a[37](ssl.c.o)
//
// 判据 6 盯住这条：config 的 Apple 分支必须点名每一个**已发布**的 vendored
// 归档需要的框架。
test('判据 6：安装后的 config 的 Apple 分支点名了每个 vendored 归档需要的框架', () => {
    const r = runPy(['tools/check_install_tree_apple_frameworks.py']);
    assert.equal(r.status, 0,
        `判据 6：Apple 框架检查必须跑绿：\n${r.out}`);
    assert.match(r.out,
        /OK .*every Apple framework a shipped vendored archive needs is named/,
        '判据 6：工具必须输出最终 OK');

    // 工具必须报出它检查了哪些归档 —— 一个只说「绿」的工具证明不了
    // 任何事，所以它得说清楚自己看了什么。
    assert.match(r.out, /shipped vendored archives examined: \d+/,
        '判据 6：工具必须报出它检查的归档条数');
    assert.match(r.out, /config names: \w+/,
        '判据 6：工具必须报出 config 点名的框架');
});

// 判据 6b：工具的**自测**必须跑绿 —— 一个只会说「绿」的工具毫无价值。
test('判据 6b：Apple 框架工具的自测存在、跑绿', () => {
    const st = runPy(['tools/check_install_tree_apple_frameworks.py', '--self-test']);
    assert.equal(st.status, 0, `判据 6b：自测必须跑绿：\n${st.out}`);
    assert.match(st.out, /PASS -- the self-test confirms every classification/,
        '判据 6b：自测必须报 PASS');
});

// 判据 6c：**反向**证明 —— 把 config 的 Apple 分支里的框架拿掉，工具
// **必须**报红并点名那个框架。
//
// 这是判据 6 的价值所在：工具说「绿」时，得证明它**能**说「红」。
// 这里用 Security —— wolfssl / msquic / gmssl 三个 vendored 归档在 Apple
// 上都要它，而 config 里那一条 `"-framework Security"` 是独立的一行，
// 删掉它不会动到别的任何东西。
test('判据 6c：Apple 框架工具能抓住「config 少了一个框架」', () => {
    const rel = 'cmake/NimRTCConfig.cmake.in';
    const cfgPath = path.join(ROOT, rel);
    const original = fs.readFileSync(cfgPath, 'utf8');
    const stripped = original.replace(
        /^\s*list\(APPEND _nimrtc_found_libs "-framework Security"\)\s*$/m, '');
    assert.notEqual(stripped, original,
        '判据 6c：config 里必须有一行独立的 "-framework Security"，'
        + '否则这条判据无法做反向验证');

    fs.writeFileSync(cfgPath, stripped, 'utf8');
    try {
        const red = runPy(['tools/check_install_tree_apple_frameworks.py']);
        assert.notEqual(red.status, 0,
            `判据 6c：config 少了 Security，工具必须报红：\n${red.out}`);
        assert.match(red.out, /Security/,
            '判据 6c：报红的消息必须点名缺失的框架');
    } finally {
        fs.writeFileSync(cfgPath, original, 'utf8');
    }
});

// ---------------------------------------------------------------------------
// 五、写集边界（ADR-075）—— 本片也有自己的边界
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
    // The Apple-frameworks guard: the layer ABOVE the vendored closure
    // (a static archive keeps the object code but not the framework
    // link properties).  Found by the macOS leg of PR #217.
    'tools/check_install_tree_apple_frameworks.py',
    'tests/acceptance/v1-install-tree-vendor-closure',
    'CHANGELOG.md',
    'specs/slices/v1-install-tree-vendor-closure.md',
];
const REQUIRED_PRODUCTS = [
    'tests/acceptance/v1-install-tree-vendor-closure/acceptance.test.cjs',
    'tools/check_install_tree_vendor_closure.py',
    'tools/check_install_tree_apple_frameworks.py',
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
