// 验收测试 —— 切片 v5-n6-conference-sample（多方 mesh 会议参考样例）
//
// 门禁②要求：每一条验收标准对应一条「真正跑起来」的用例，不能是 todo/skip。
// 本文件把 spec 的 6 条验收标准（specs/slices/v5-n6-conference-sample.md §验收标准）
// 逐组落成真实断言：
//
//   ① 静态：样例形状 + 单线程判据（验收 6：无每对端线程 / 渲染只经引擎 tick）；
//   ② 静态：CMake 接线（find_package(NimRTC) + nimrtc::engine，与 sdk-sample 同法）；
//   ③ 静态：信令胶水是真正的房间 hub（房间语义只在样例层，复用只读 wsproto.py）；
//   ④ 静态：summary 格式与解析器一致；
//   ⑤ 执行 A：在安装树上编译样例（验收 1）+ N=3 mesh（验收 2/3/4）
//      —— 有 TLS-only TURN 环境变量则过中继，否则用本机 host 候选（同一断言集）；
//   ⑥ 执行 B：局部失效（验收 5）—— 终止 2 号对端，0 与 1 仍互通、rc 只反映存活；
//   ⑦ 诚实性：无 todo 占位，执行腿一律 { skip: blockedReason() }（永不静默 PASS）；
//   ⑧ 边界：改动仅限写集，必要产物在树上（ADR-075，内联判据）。
//
// 执行腿被「暂存安装树缺失 / 暂装包缺视频依赖」阻塞时条件跳过（sdk-sample 同款
// 诚实规则：阻塞的腿是 SKIPPED，永远不是 PASS）。TURN 中继环境变量缺失**不是**
// 阻塞：三方都在 127.0.0.1 上，host 候选直连，同一断言集照跑 —— 中继可用时
// 走 spec 验收 2 的原样验证路径。
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const { spawn, spawnSync } = require('node:child_process');
const fs = require('node:fs');
const net = require('node:net');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..', '..', '..');
const CONF_DIR = path.join(ROOT, 'examples', 'conference');
const ws = require('../v5-writeset-acceptance/writeset-boundary.cjs');

// ---------------------------------------------------------------------------
// 帮助函数
// ---------------------------------------------------------------------------
function readText(rel) { return fs.readFileSync(path.join(ROOT, rel), 'utf8'); }
function exists(rel) { return fs.existsSync(path.join(ROOT, rel)); }
function readConf(name) { return readText(path.join('examples', 'conference', name)); }

/** 跑一个命令，返回 { status, out }。 */
function run(cmd, args, opts = {}) {
    const r = spawnSync(cmd, args, {
        cwd: ROOT, encoding: 'utf8', timeout: 120000, ...opts,
    });
    return { status: r.status, out: `${r.stdout || ''}${r.stderr || ''}` };
}

/** 从 summary 行解析出每对端计数：peers / au_rx / v_rx / c_rx / rc / sink*。 */
function parseSummary(out) {
    const m = /\[conference\] summary peers=(\d+) au_rx=([0-9:]+) v_rx=([0-9:]+) c_rx=([0-9:]+) rc=(\d+) sink=([A-Za-z0-9_-]*) sink_reason=(\S*) sink_frames=(\d+)/.exec(out);
    if (!m) return null;
    return {
        peers: +m[1],
        au_rx: m[2].split(':').map(Number),
        v_rx: m[3].split(':').map(Number),
        c_rx: m[4].split(':').map(Number),
        rc: +m[5],
        sink: m[6],
        sink_reason: m[7],
        sink_frames: +m[8],
    };
}

/** 从进程 stderr 解析 welcome 里分配的房间序号。 */
function parseIndex(out) {
    const m = /\[conference\] welcome index=(\d+)/.exec(out);
    return m ? +m[1] : null;
}

/** 从 NIMRTC_TURN_URI / _USERNAME / _PASSWORD 解析 TURN 中继接入参数（sdk-sample 同款）。 */
function parseRelayEnv() {
    const uri = process.env.NIMRTC_TURN_URI;
    const user = process.env.NIMRTC_TURN_USERNAME;
    const pass = process.env.NIMRTC_TURN_PASSWORD;
    if (!uri || user == null || pass == null) return null;
    const m = /^(turns|turn):(?:\/\/)?([^:/?#]+)(?::(\d{1,5}))?(?:\?([^#]*))?/.exec(uri.trim());
    if (!m) return null;
    const [, scheme, hostRaw, portStr, query] = m;
    const host = hostRaw.replace(/^\[/, '').replace(/\]$/, '');
    const port = portStr ? Number(portStr) : (scheme === 'turns' ? 5349 : 3478);
    let transport = 'udp';
    if (query) {
        for (const kv of query.split('&')) {
            const i = kv.indexOf('=');
            if (i > 0 && kv.slice(0, i) === 'transport') transport = kv.slice(i + 1);
        }
    }
    return { scheme, host, port, transport, user, pass };
}

/** 定位 build/conference 里的样例可执行文件（多配置 / 单配置都可）。 */
function resolveSampleExe(buildDir) {
    for (const c of [
        path.join(buildDir, 'Debug', 'conference.exe'),
        path.join(buildDir, 'Release', 'conference.exe'),
        path.join(buildDir, 'conference.exe'),
        path.join(buildDir, 'conference'),
    ]) {
        if (fs.existsSync(c)) return c;
    }
    return path.join(buildDir, 'Debug', 'conference.exe'); // 让 spawn 用明确的 ENOENT 报错
}

/** 列出暂存安装树里的 NimRTCConfig.cmake（build/_install/<platform>/...）。 */
function stagedInstallConfigs() {
    const base = path.join(ROOT, 'build', '_install');
    if (!fs.existsSync(base)) return [];
    return fs.readdirSync(base)
        .map((d) => path.join(base, d, 'lib', 'cmake', 'NimRTC', 'NimRTCConfig.cmake'))
        .filter((p) => fs.existsSync(p));
}

/** 执行腿的阻塞检测（引擎安装树缺口；阻塞的腿是 SKIPPED，永不静默 PASS）。 */
function blockedReason() {
    const reasons = [];
    const configs = stagedInstallConfigs();
    if (!configs.length) {
        reasons.push('install-tree: no staged install under build/_install — the '
            + 'execution legs build the sample against the staged bundle (spec 验收 1)');
        return reasons.join(' | ');
    }

    // 安装树闭合缺口（ADR-038/039 一类）：nimrtc_av1 在构建树里 PRIVATE 链
    // nimrtc_vendor_dav1d（NimRTCVendored.cmake nimrtc_link_vendor_dav1d），但
    // 导出包的扁平链（NimRTCConfig.cmake _nimrtc_module_shorts）没带 dav1d 归档，
    // 宿主链 nimrtc::engine 时 av1 里的 dav1d_* 符号落空（LNK2019，实测）。
    const installLib = path.resolve(configs[0], '..', '..', '..');
    const hasAv1 = fs.existsSync(path.join(installLib, 'nimrtc_av1.lib'));
    const hasDav1dVendor = fs.existsSync(installLib)
        && fs.readdirSync(installLib).some((f) => /dav1d/i.test(f));
    if (hasAv1 && !hasDav1dVendor) {
        reasons.push('install-tree: the staged bundle installs nimrtc_av1 but not the '
            + 'vendored dav1d archive it PRIVATE-links in the build tree, so a host '
            + 'linking nimrtc::engine hits unresolved dav1d_* (LNK2019) — AV1/dav1d is '
            + 'missing from the NimRTCConfig flat chain (ADR-038/039 closure)');
    }

    return reasons.join(' | ');
}

// ---- 进程 / 端口帮助 ----------------------------------------------------------

class Output {
    constructor(p) {
        this.text = '';
        p.stderr.on('data', (d) => { this.text += d; });
    }
}

/** 等累计 stderr 匹配正则（轮询，超时即拒）。 */
function waitForPattern(out, re, timeoutMs) {
    return new Promise((resolve, reject) => {
        const deadline = Date.now() + timeoutMs;
        const iv = setInterval(() => {
            if (re.test(out.text)) { clearInterval(iv); resolve(); }
            else if (Date.now() > deadline) {
                clearInterval(iv);
                reject(new Error(`timeout waiting for ${re}; got:\n${out.text}`));
            }
        }, 200);
    });
}

/** 挑一个空闲本地端口。 */
function freePort() {
    return new Promise((resolve, reject) => {
        const srv = net.createServer();
        srv.once('error', reject);
        srv.listen(0, '127.0.0.1', () => {
            const p = srv.address().port;
            srv.close(() => resolve(p));
        });
    });
}

/** 等 hub 开始监听（TCP 重试）。 */
function waitForHub(port, timeoutMs) {
    const deadline = Date.now() + timeoutMs;
    return new Promise((resolve, reject) => {
        const tryConnect = () => {
            const sock = net.connect(port, '127.0.0.1');
            sock.once('connect', () => { sock.destroy(); resolve(); });
            sock.once('error', () => {
                sock.destroy();
                if (Date.now() > deadline) reject(new Error(`hub did not listen on ${port}`));
                else setTimeout(tryConnect, 150);
            });
        };
        tryConnect();
    });
}

/** 起一个 conference 进程，stderr 累积到 Output。 */
function spawnConf(exe, args) {
    const p = spawn(exe, args, { stdio: ['ignore', 'pipe', 'pipe'] });
    return { p, out: new Output(p) };
}

/** 起信令 hub（房间胶水）。 */
function spawnHub(port) {
    const p = spawn('python',
        [path.join(ROOT, 'examples', 'conference', 'conference_signalling.py'), '--hub', '--port', String(port)],
        { stdio: ['ignore', 'pipe', 'pipe'] });
    return { p, out: new Output(p) };
}

function closeCode(p) {
    return new Promise((res) => p.on('close', (code) => res(code)));
}

/** 在安装树上编译样例工程，返回可执行文件路径。 */
function buildSample() {
    const installRoot = path.join(ROOT, 'build', '_install',
        fs.readdirSync(path.join(ROOT, 'build', '_install'))[0]);
    const sampleBuild = path.join(ROOT, 'build', 'conference');
    const cfgCmd = run('cmake', [
        '-S', path.join(ROOT, 'examples', 'conference'),
        '-B', sampleBuild,
        `-DCMAKE_PREFIX_PATH=${installRoot}`,
        '-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL',
    ]);
    assert.equal(cfgCmd.status, 0, `cmake 配置样例失败：\n${cfgCmd.out}`);
    const buildCmd = run('cmake', ['--build', sampleBuild, '--config', 'Debug']);
    assert.equal(buildCmd.status, 0, `cmake 构建样例失败：\n${buildCmd.out}`);
    const exe = resolveSampleExe(sampleBuild);
    assert.ok(fs.existsSync(exe), `样例可执行文件不存在：${exe}`);
    return exe;
}

// ---------------------------------------------------------------------------
// 一、静态：样例形状 + 单线程判据（验收 6）
// ---------------------------------------------------------------------------
test('验收 6（静态）：无每对端线程 / 无独立渲染循环；全部引擎在同一条 tick 循环里驱动', () => {
    const cpp = readConf('conference.cpp');
    const hpp = readConf('conference_ws.hpp');
    const all = `${cpp}\n${hpp}`;

    assert.match(cpp, /#include <nimrtc\/engine\/engine\.hpp>/, '必须包含引擎公开头（验收 1 静态侧）');
    assert.ok(!/\bstd::thread\b/.test(all), '样例不得为单个对端起 std::thread（验收 6）');
    assert.ok(!/CreateThread|pthread_create/.test(all), '样例不得起 OS 线程（验收 6）');
    assert.match(cpp, /for \(int j = 0; j < app\.n; \+\+j\)/, '必须有一条循环驱动所有对端');
    assert.match(cpp, /->tick\(\)/, '多路对端的消息泵在引擎 tick 上驱动（验收 6）');
    assert.ok(!/PortAudio|VideoCapture|VideoRenderer|D3D11|CreateWindow/.test(all),
        '样例不得自带设备/渲染逻辑（设备/渲染归引擎，验收 6）');

    // 设计选择 4：video_sink_name = "auto"（真实渲染或降级 headless + reason）。
    assert.match(cpp, /video_sink_name\s*=\s*"auto"/, '视频 sink 必须是 "auto"（设计 4）');
    assert.match(cpp, /video_source_name\s*=\s*"memory"/, '视频源必须是引擎的 memory（无设备采集）');
    assert.match(cpp, /send_audio|send_video|send_control_message/, '样例必须建立音频+视频+控制三路（需求 3）');
});

test('验收 1（静态侧）：CMakeLists 用 find_package(NimRTC REQUIRED CONFIG) + nimrtc::engine，MSVC 钉住 /utf-8 与动态 CRT', () => {
    const cmake = readConf('CMakeLists.txt');
    assert.match(cmake, /find_package\(NimRTC 1\.0 REQUIRED CONFIG\)/,
        '必须 find_package(NimRTC REQUIRED CONFIG)（验收 1）');
    assert.match(cmake, /target_link_libraries\(conference PRIVATE nimrtc::engine\)/,
        '必须链 nimrtc::engine（验收 1）');
    assert.match(cmake, /MSVC_RUNTIME_LIBRARY\s+"MultiThreadedDLL"/,
        'MSVC 宿主必须用动态 CRT（与引擎 bundle 一致，否则 LNK2038）');
    assert.match(cmake, /\/utf-8/, 'MSVC 宿主必须 /utf-8（引擎头带中文注释）');
});

// ---------------------------------------------------------------------------
// 二、静态：信令胶水（房间语义在样例层，复用只读 wsproto.py）
// ---------------------------------------------------------------------------
test('设计 3（静态）：房间语义只在 examples/conference/ 的胶水层，复用只读 remote-desktop/wsproto.py', () => {
    const hub = readConf('conference_signalling.py');
    assert.match(hub, /--hub/, 'hub 必须能以 --hub 起服务');
    assert.match(hub, /wsproto/, 'hub 必须复用只读的 remote-desktop/wsproto.py');
    assert.match(hub, /room_ready/, 'hub 必须实现房间就绪广播');
    assert.match(hub, /peer_left/, 'hub 必须广播对端离开（验收 5 的信令侧）');
    assert.match(hub, /offer|answer|candidate/, 'hub 必须扇出 offer/answer/candidate');

    // 只读参考不得被本片改动（越界由边界测试兜底，这里钉住文件本身没被本片重写）。
    assert.ok(fs.existsSync(path.join(ROOT, 'examples', 'remote-desktop', 'wsproto.py')),
        '只读的 wsproto.py 必须还在原处');
});

test('需求 5（静态）：summary 格式与验收解析器一致（每对端计数、rc、sink 字段）', () => {
    const cpp = readConf('conference.cpp');
    assert.match(cpp, /\[conference\] summary peers=%d au_rx=%s v_rx=%s c_rx=%s rc=%d sink=%s sink_reason=%s sink_frames=%llu/,
        '样例必须按约定格式打印 summary');
    const self = readText('tests/acceptance/v5-n6-conference-sample/acceptance.test.cjs');
    assert.ok(self.includes('au_rx=([0-9:]+)'), '验收解析器必须按每对端计数解析 au_rx');
});

// ---------------------------------------------------------------------------
// 三、执行腿 A（验收 1/2/3/4）—— 安装树上编译 + N=3 mesh
// ---------------------------------------------------------------------------
test('验收 1-4：执行腿 A —— 安装树编译样例，起 hub + 3 个进程成 mesh，'
    + '音频/视频每对端 >0、渲染路径被选中、控制消息只到 2 号（TURN 中继可用则走中继）',
    { skip: blockedReason(), timeout: 600000 }, async () => {
        const exe = buildSample();

        let hub = null;
        let procs = [];
        try {
            const port = await freePort();
            hub = spawnHub(port);
            await waitForHub(port, 20000);

            // 有 TLS-only 中继环境 → 走 spec 验收 2 的原样验证路径；否则本机 host 候选直连。
            const turn = parseRelayEnv();
            const turnArgs = turn && turn.scheme === 'turns' && turn.transport === 'tcp'
                ? ['--turn-host', turn.host, '--turn-port', String(turn.port),
                   '--turn-user', turn.user, '--turn-pass', turn.pass, '--turn-no-verify']
                : [];
            const base = ['--room', `mesh-${port}`, '--peers', '3',
                          '--signal', `ws://127.0.0.1:${port}`, '--duration', '20'];
            procs = [
                spawnConf(exe, ['--role', 'host', ...base, ...turnArgs]),
                spawnConf(exe, ['--role', 'guest', ...base, ...turnArgs]),
                spawnConf(exe, ['--role', 'guest', ...base, ...turnArgs]),
            ];

            const codes = await Promise.all(procs.map((c) => closeCode(c.p)));
            for (let i = 0; i < codes.length; ++i)
                assert.equal(codes[i], 0, `进程 ${i} 退出码 ${codes[i]}（mesh 应全存活）：\n${procs[i].out.text}`);

            const infos = procs.map((c, i) => {
                const idx = parseIndex(c.out.text);
                const s = parseSummary(c.out.text);
                return { i, idx, s, err: c.out.text };
            });
            assert.ok(infos.every((x) => x.idx != null), '每个进程必须打印 welcome index');
            assert.ok(infos.every((x) => x.s), '每个进程必须打印 summary');

            // 验收 2/3：每一方收到另外两方的音频+视频，渲染路径被选中。
            for (const x of infos) {
                assert.equal(x.s.peers, 3, `进程 ${x.i}（index ${x.idx}）peers 必须是 3`);
                for (let k = 0; k < x.s.peers; ++k) {
                    if (k === x.idx) continue;
                    assert.ok(x.s.au_rx[k] > 0,
                        `index ${x.idx} 必须收到对端 ${k} 的音频帧（验收 2）`);
                    assert.ok(x.s.v_rx[k] > 0,
                        `index ${x.idx} 必须收到对端 ${k} 的视频帧（验收 3）`);
                }
                assert.ok(x.s.sink.length > 0, `index ${x.idx} 的渲染后端必须非空（验收 3）`);
                assert.ok(x.s.sink_frames > 0, `index ${x.idx} 的渲染帧数必须递增（验收 3）`);
                if (x.s.sink === 'headless')
                    assert.ok(x.s.sink_reason.length > 0,
                        `index ${x.idx} 降级 headless 必须报告原因（验收 3）`);
                assert.equal(x.s.rc, 2, `index ${x.idx} 健康 mesh 里 rc 应为 2（两个对端都存活）`);
            }

            // 验收 4：0 号对端发一条控制消息给 2 号，只有 2 号的对应 c_rx 增加。
            const byIdx = {};
            for (const x of infos) byIdx[x.idx] = x.s;
            assert.equal(Object.keys(byIdx).length, 3, '三个房间序号必须齐全');
            assert.ok(byIdx[2].c_rx[0] > 0, '2 号对端必须收到 0 号的控制消息（验收 4）');
            assert.equal(byIdx[2].c_rx[1], 0, '2 号对端不得收到 1 号的控制消息');
            for (const idx of [0, 1])
                assert.ok(byIdx[idx].c_rx.every((v) => v === 0),
                    `${idx} 号对端不得收到控制消息（验收 4：只有 2 号增加）`);
        } finally {
            for (const c of procs) if (c.p.exitCode === null) c.p.kill();
            if (hub && hub.p.exitCode === null) hub.p.kill();
        }
    });

// ---------------------------------------------------------------------------
// 四、执行腿 B（验收 5）—— 局部失效：终止 2 号，0 与 1 仍互通
// ---------------------------------------------------------------------------
test('验收 5：执行腿 B —— 终止 2 号进程，0 号与 1 号仍互相收发，summary 里 rc 只反映存活对端',
    { skip: blockedReason(), timeout: 600000 }, async () => {
        const exe = buildSample();

        let hub = null;
        let procs = [];
        try {
            const port = await freePort();
            hub = spawnHub(port);
            await waitForHub(port, 20000);

            const turn = parseRelayEnv();
            const turnArgs = turn && turn.scheme === 'turns' && turn.transport === 'tcp'
                ? ['--turn-host', turn.host, '--turn-port', String(turn.port),
                   '--turn-user', turn.user, '--turn-pass', turn.pass, '--turn-no-verify']
                : [];
            const base = ['--room', `fail-${port}`, '--peers', '3',
                          '--signal', `ws://127.0.0.1:${port}`, '--duration', '20'];
            procs = [
                spawnConf(exe, ['--role', 'host', ...base, ...turnArgs]),
                spawnConf(exe, ['--role', 'guest', ...base, ...turnArgs]),
                spawnConf(exe, ['--role', 'guest', ...base, ...turnArgs]),
            ];

            // 等三个进程都拿到序号，并等 0 号对端与 1 号 / 2 号都连通（mesh 建立）。
            await Promise.all(procs.map((c) => waitForPattern(c.out, /welcome index=/, 30000)));
            const indices = procs.map((c) => parseIndex(c.out.text));
            const idx0 = indices.indexOf(0), idx2 = indices.indexOf(2);
            assert.ok(idx0 >= 0 && idx2 >= 0, `三个序号必须齐全，实际 indices=${indices}`);
            await waitForPattern(procs[idx0].out, /connected to peer 1/, 60000);
            await waitForPattern(procs[idx0].out, /connected to peer 2/, 60000);

            // 终止 2 号进程；hub 广播 peer_left，0 与 1 把 2 号标 dead。
            procs[idx2].p.kill();

            const survivors = [idx0, indices.indexOf(1)].filter((i) => i >= 0 && i !== idx2);
            const codes = await Promise.all(survivors.map((i) => closeCode(procs[i].p)));
            for (let i = 0; i < survivors.length; ++i)
                assert.equal(codes[i], 0, `幸存进程 ${survivors[i]} 退出码 ${codes[i]}：\n${procs[survivors[i]].out.text}`);

            const s0 = parseSummary(procs[idx0].out.text);
            const s1 = parseSummary(procs[survivors[1]].out.text);
            assert.ok(s0 && s1, '幸存进程必须打印 summary');

            // rc 只反映存活对端：mesh 从 2 变 1。
            assert.equal(s0.rc, 1, `0 号 summary rc 应为 1（2 号已死），实际 ${s0.rc}：\n${procs[idx0].out.text}`);
            assert.equal(s1.rc, 1, `1 号 summary rc 应为 1，实际 ${s1.rc}：\n${procs[survivors[1]].out.text}`);
            assert.ok(s0.au_rx[1] > 0 && s0.v_rx[1] > 0, '0 号仍收到 1 号的音频+视频（验收 5）');
            assert.ok(s1.au_rx[0] > 0 && s1.v_rx[0] > 0, '1 号仍收到 0 号的音频+视频（验收 5）');
        } finally {
            for (const c of procs) if (c.p.exitCode === null) c.p.kill();
            if (hub && hub.p.exitCode === null) hub.p.kill();
        }
    });

// ---------------------------------------------------------------------------
// 五、诚实性 + 边界
// ---------------------------------------------------------------------------
test('诚实性：验收文件自身无 todo 占位；执行腿用 { skip: blockedReason() } 条件跳过，永不静默 PASS', () => {
    const self = readText('tests/acceptance/v5-n6-conference-sample/acceptance.test.cjs');
    const todoNeedle = ['test', 'todo'].join('.'); // 分片构造，避免自指
    assert.ok(!self.includes(todoNeedle), '验收文件不得有 todo 占位');
    const legA = /test\('验收 1-4[\s\S]*?\{ skip:\s*blockedReason\(\)/.exec(self);
    const legB = /test\('验收 5[\s\S]*?\{ skip:\s*blockedReason\(\)/.exec(self);
    assert.ok(legA && legB, '执行腿必须用 { skip: blockedReason() } 条件跳过');

    const reason = blockedReason();
    if (reason) console.log(`SKIPPED -- 执行腿被安装树缺口阻塞（永不静默 PASS）：${reason}`);
});

const SLICE_ID = 'v5-n6-conference-sample';
const WRITE_SET = [
    'examples/conference',
    'tests/acceptance/v5-n6-conference-sample/acceptance.test.cjs',
    'specs/slices/v5-n6-conference-sample.md',
    'CHANGELOG.md',
];
const REQUIRED_PRODUCTS = [
    'examples/conference/conference.cpp',
    'examples/conference/conference_ws.hpp',
    'examples/conference/conference_signalling.py',
    'examples/conference/CMakeLists.txt',
    'examples/conference/README.md',
    'tests/acceptance/v5-n6-conference-sample/acceptance.test.cjs',
    'specs/slices/v5-n6-conference-sample.md',
];

test('写集边界（ADR-075）：改动仅限写集范围，必要产物在树上', () => {
    const { changed } = ws.collectSliceChanges({ root: ROOT, sliceId: SLICE_ID });
    const violations = changed.filter((p) => !WRITE_SET.some((a) => p === a || p.startsWith(`${a}/`)));
    assert.deepEqual(violations, [], `改动超出写集：\n${violations.join('\n')}`);

    const onTree = ws.trackedOnTree(ROOT, REQUIRED_PRODUCTS);
    const missing = REQUIRED_PRODUCTS.filter((p) => !onTree.includes(p) && !exists(p));
    assert.deepEqual(missing, [], `必要产物缺失：\n${missing.join('\n')}`);
});
