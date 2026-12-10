#!/usr/bin/env node
/**
 * test_nimrtc_chrome.js — NimRTC ↔ Chrome bidirectional media harness driver
 * (B4 chrome-harness slice).
 *
 * Successor of the ad-hoc Opus-only interop script.  It runs the whole
 * browser-interop rig headless and records an artifact directory per run:
 *
 *     interop/chrome/artifacts/<YYYYMMDD-HHMMSS>-<direction>/
 *       offer.sdp     the offer SDP
 *       answer.sdp    the answer SDP
 *       stats.json    both-sides getStats (final snapshot)
 *       frames.log    decoded-frame evidence (audio/video samples)
 *       run.log       the run's combined log (driver + shim + demo-p2p)
 *       meta.json     Chrome version, timestamp, command, verdict
 *
 * The rig is three pieces:
 *   - the page under test:    interop/chrome/test_chrome_bidirectional.html
 *   - the signalling shim:    interop/signaling/signaling_server.py  (relay)
 *                             interop/signaling/signaling_proxy.py    (demo-p2p bridge)
 *   - this driver script
 *
 * The shim and demo-p2p are started locally by this script — no external
 * service is required.  Every run writes the artifact directory, including
 * failing runs, so a broken signal is visible in the artifacts instead of
 * silently green.
 *
 * Usage:
 *   node test_nimrtc_chrome.js [--mode nimrtc-offers|chrome-offers]
 *                              [--duration 15] [--timeout-ms 10000]
 *                              [--no-video] [--expect-video] [--no-stun]
 *                              [--port 8765] [--room interop]
 *                              [--chrome <path>] [--demo-p2p <path>]
 *                              [--artifact-dir <dir>]
 *                              [--break-signaling] [--keep-alive]
 *
 * The B1 media assertion is bidirectional *audio* (both directions flow);
 * video is measured on every run (rtp packets, decoded frames) and recorded
 * in the artifacts, and becomes a hard PASS gate only with --expect-video —
 * the engine demo's synthetic video source is a stub, so the default run
 * stays green while still recording the exact video evidence observed.
 * Pass --no-video to leave video out of the SDP and the page entirely.
 *
 * Exit codes:
 *   0   PASS — the run met the harness contract (see computeVerdict).
 *   1   FAIL — ICE/SDP/media assertion failed.
 *   2   environmental — Chrome or demo-p2p missing, shim failed to start.
 *   3   fatal error in the driver itself.
 *
 * Chrome missing / no network is a hard FAIL (2) — never a silent green.
 * Pass --break-signaling to prove the failure path: the page is pointed at
 * a port with no shim, the run exits non-zero, and the artifacts are still
 * written.
 */
'use strict';

const path = require('node:path');
const fs = require('node:fs');
const os = require('node:os');
const net = require('node:net');
const { spawn, spawnSync } = require('node:child_process');

const REPO_ROOT = path.resolve(__dirname, '..', '..');
const PAGE_PATH = path.join(REPO_ROOT, 'interop', 'chrome',
    'test_chrome_bidirectional.html');
const SIGNALING_SERVER = path.join(REPO_ROOT, 'interop', 'signaling',
    'signaling_server.py');
const SIGNALING_PROXY = path.join(REPO_ROOT, 'interop', 'signaling',
    'signaling_proxy.py');
const DEFAULT_ARTIFACTS = path.join(REPO_ROOT, 'interop', 'chrome', 'artifacts');

const ARTIFACT_FILES = [
    'offer.sdp', 'answer.sdp', 'stats.json', 'frames.log', 'run.log', 'meta.json',
];

// ---------------------------------------------------------------------------
// CLI
// ---------------------------------------------------------------------------

const args = process.argv.slice(2);
function argValue(name, dflt) {
    const i = args.indexOf(name);
    return i >= 0 && i + 1 < args.length ? args[i + 1] : dflt;
}
function argFlag(name) {
    return args.includes(name);
}

const MODE = argValue('--mode', 'nimrtc-offers');
const DURATION_SEC = parseInt(argValue('--duration', '15'), 10);
const TIMEOUT_MS = parseInt(argValue('--timeout-ms', '10000'), 10);
const PORT = parseInt(argValue('--port', '8765'), 10);
const ROOM = argValue('--room', 'interop');
const CHROME_ARG = argValue('--chrome', '');
const DEMO_P2P_ARG = argValue('--demo-p2p', '');
const ARTIFACT_DIR_ARG = argValue('--artifact-dir', '');
const NO_VIDEO = argFlag('--no-video');
const EXPECT_VIDEO = argFlag('--expect-video');
const NO_STUN = !argFlag('--stun');   // local loopback default — no external service
const BREAK_SIGNALING = argFlag('--break-signaling');
const KEEP_ALIVE = argFlag('--keep-alive');

if (MODE !== 'nimrtc-offers' && MODE !== 'chrome-offers') {
    console.error(`[driver] unknown --mode "${MODE}" (nimrtc-offers | chrome-offers)`);
    process.exit(3);
}

const OFFERER = MODE === 'chrome-offers';   // does Chrome create the offer?

// ---------------------------------------------------------------------------
// Tool discovery — clear errors instead of raw exceptions
// ---------------------------------------------------------------------------

function findChrome() {
    if (CHROME_ARG) {
        if (fs.existsSync(CHROME_ARG)) return CHROME_ARG;
        throw new Error(`--chrome path not found: ${CHROME_ARG}`);
    }
    if (process.env.NIMRTC_CHROME && fs.existsSync(process.env.NIMRTC_CHROME)) {
        return process.env.NIMRTC_CHROME;
    }
    const candidates = [];
    if (os.platform() === 'win32') {
        const base = 'C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe';
        const base86 = 'C:\\Program Files (x86)\\Google\\Chrome\\Application\\chrome.exe';
        const userBase = path.join(process.env.LOCALAPPDATA || '', 'Google',
            'Chrome', 'Application', 'chrome.exe');
        candidates.push(base, base86, userBase);
    } else if (os.platform() === 'darwin') {
        candidates.push('/Applications/Google Chrome.app/Contents/MacOS/Google Chrome');
    } else {
        const which = spawnSync('which', ['google-chrome', 'chromium',
            'chromium-browser'], { shell: true, encoding: 'utf8' });
        if (which.status === 0 && which.stdout.trim()) {
            candidates.push(which.stdout.trim().split('\n')[0]);
        }
    }
    for (const c of candidates) {
        if (c && fs.existsSync(c)) return c;
    }
    throw new Error(
        'Chrome not found.  Set NIMRTC_CHROME or pass --chrome <path>.  ' +
        'A run without Chrome is a hard failure, never a silent green.');
}

function findDemoP2p() {
    const envBin = process.env.NIMRTC_BINARY;
    if (DEMO_P2P_ARG) {
        if (fs.existsSync(DEMO_P2P_ARG)) return path.resolve(DEMO_P2P_ARG);
        throw new Error(`--demo-p2p path not found: ${DEMO_P2P_ARG}`);
    }
    if (envBin && fs.existsSync(envBin)) return envBin;
    const exe = os.platform() === 'win32' ? '.exe' : '';
    const candidates = [
        // MSVC multi-config layout (the gate's default generator).
        path.join(REPO_ROOT, 'build', 'examples', 'Debug', 'demo-p2p' + exe),
        path.join(REPO_ROOT, 'build', 'examples', 'Release', 'demo-p2p' + exe),
        // Single-config (GCC/Clang) layout.
        path.join(REPO_ROOT, 'build', 'examples', 'demo-p2p', 'demo-p2p' + exe),
        path.join(REPO_ROOT, 'build', 'examples', 'demo-p2p', 'demo-p2p'),
    ];
    for (const c of candidates) {
        if (fs.existsSync(c)) return c;
    }
    throw new Error(
        'demo-p2p not found.  Set NIMRTC_BINARY or pass --demo-p2p <path>.  ' +
        'Expected under build/examples/demo-p2p/.');
}

function findPython() {
    const envPy = process.env.NIMRTC_PYTHON;
    if (envPy) return envPy;
    for (const p of ['python', 'python3']) {
        const r = spawnSync(p, ['--version'], { encoding: 'utf8' });
        if (r.status === 0) return p;
    }
    throw new Error('python interpreter not found on PATH (set NIMRTC_PYTHON).');
}

// ---------------------------------------------------------------------------
// Signalling shim lifecycle
// ---------------------------------------------------------------------------

function waitForPort(host, port, timeoutMs) {
    return new Promise((resolve, reject) => {
        const deadline = Date.now() + timeoutMs;
        const attempt = () => {
            const sock = net.connect({ host, port });
            sock.once('connect', () => { sock.destroy(); resolve(); });
            sock.once('error', () => {
                sock.destroy();
                if (Date.now() > deadline) {
                    reject(new Error(`signalling shim did not open port ${port}`));
                } else {
                    setTimeout(attempt, 200);
                }
            });
        };
        attempt();
    });
}

function startSignalingServer(python, port, logSink) {
    const proc = spawn(python, [SIGNALING_SERVER, '--host', '127.0.0.1', '--port', String(port)], {
        cwd: REPO_ROOT,
        stdio: ['ignore', 'pipe', 'pipe'],
    });
    proc.stdout.on('data', d => logSink(`[shim] ${d.toString().trimEnd()}`));
    proc.stderr.on('data', d => logSink(`[shim] ${d.toString().trimEnd()}`));
    return proc;
}

function startProxy(python, opts, logSink) {
    const args = [
        SIGNALING_PROXY,
        '--signaling', `ws://127.0.0.1:${opts.port}/${opts.room}`,
        '--binary', opts.demoP2p,
        '--duration', String(opts.duration),
    ];
    if (opts.answerer) args.push('--answerer');
    if (opts.noStun) args.push('--no-stun');
    if (opts.video) args.push('--video');
    // Chrome interop: the answer SDP needs an a=ssrc line or Chrome's
    // inbound-rtp report stays missing (see signaling_proxy.py).
    if (opts.injectSsrc) args.push('--inject-ssrc', String(opts.injectSsrc));
    if (opts.bind) args.push('--bind', opts.bind);

    const proc = spawn(python, args, {
        cwd: REPO_ROOT,
        stdio: ['ignore', 'pipe', 'pipe'],
        env: { ...process.env, NIMRTC_PROXY_STDERR: opts.stderrPath },
    });
    proc.stdout.on('data', d => logSink(`[proxy] ${d.toString().trimEnd()}`));
    proc.stderr.on('data', d => logSink(`[proxy] ${d.toString().trimEnd()}`));
    proc.on('exit', (code) => logSink(`[proxy] exited rc=${code}`));
    return proc;
}

function killProc(proc, label) {
    return new Promise((resolve) => {
        if (!proc || proc.exitCode !== null) return resolve();
        proc.once('exit', () => resolve());
        proc.kill();
        setTimeout(() => {
            try { proc.kill('SIGKILL'); } catch (_) { /* already gone */ }
            resolve();
        }, 2000);
    });
}

// ---------------------------------------------------------------------------
// Artifacts
// ---------------------------------------------------------------------------

function utcStamp(now = new Date()) {
    const p = (n, w = 2) => String(n).padStart(w, '0');
    return `${now.getUTCFullYear()}${p(now.getUTCMonth() + 1)}${p(now.getUTCDate())}` +
        `-${p(now.getUTCHours())}${p(now.getUTCMinutes())}${p(now.getUTCSeconds())}`;
}

function createArtifactDir() {
    if (ARTIFACT_DIR_ARG) {
        fs.mkdirSync(ARTIFACT_DIR_ARG, { recursive: true });
        return ARTIFACT_DIR_ARG;
    }
    const runId = `${utcStamp()}-${MODE}`;
    const dir = path.join(DEFAULT_ARTIFACTS, runId);
    fs.mkdirSync(dir, { recursive: true });
    return dir;
}

function writeSdpArtifact(file, sdp) {
    const body = (sdp && typeof sdp === 'string' && sdp.trim())
        ? sdp
        : '; no SDP exchanged — signalling or negotiation failed\n';
    fs.writeFileSync(file, body, 'utf8');
}

function writeFramesLog(file, frameLog) {
    const lines = ['# decoded-frame evidence (audio: jitterBufferEmittedCount, ' +
                   'video: framesDecoded)'];
    for (const s of frameLog || []) {
        lines.push(`FRAME ${s.t} kind=${s.kind} decoded=${s.decoded} packets=${s.packets}`);
    }
    fs.writeFileSync(file, lines.join('\n') + '\n', 'utf8');
}

function writeArtifacts(artifactDir, results, ctx) {
    writeSdpArtifact(path.join(artifactDir, 'offer.sdp'), results.offerSdp);
    writeSdpArtifact(path.join(artifactDir, 'answer.sdp'), results.answerSdp);
    fs.writeFileSync(path.join(artifactDir, 'stats.json'),
        JSON.stringify(results.stats || { error: 'no stats captured' }, null, 2) + '\n',
        'utf8');
    writeFramesLog(path.join(artifactDir, 'frames.log'), results.frameLog);
    fs.writeFileSync(path.join(artifactDir, 'run.log'),
        (ctx.runLog || []).join('\n') + '\n', 'utf8');
    fs.writeFileSync(path.join(artifactDir, 'meta.json'),
        JSON.stringify(ctx.meta, null, 2) + '\n', 'utf8');
}

// ---------------------------------------------------------------------------
// Verdict
// ---------------------------------------------------------------------------

function computeVerdict(r) {
    const checks = {
        ws_connected:    r.wsConnected,
        sdp_offer_seen:  r.sdpOfferSeen,
        sdp_answer_sent: r.sdpAnswerSent,
        ice_connected:   r.iceConnected,
        audio_received:  r.audioReceived,
        audio_sent:      r.audioSent,
    };
    if (EXPECT_VIDEO) {
        // With --expect-video the run is red until inbound video actually
        // flows.  Without it video is still measured and recorded (the
        // artifacts carry the exact packet/decoded-frame counts), but does
        // not gate PASS: the engine demo's synthetic H.264 source is a stub
        // that does not emit, so gating it by default would make the
        // harness permanently red rather than a usable measurement bench.
        checks.video_received = r.videoReceived;
    }
    const failed = Object.entries(checks).filter(([, ok]) => !ok);
    return {
        ok: failed.length === 0,
        failed,
        measured: {
            audioReceived: r.audioReceived,
            audioSent: r.audioSent,
            rtpAudioPackets: r.rtpAudioPackets,
            decodedAudioFrames: r.decodedAudioFrames,
            videoReceived: r.videoReceived,
            videoSent: r.videoSent,
            rtpVideoPackets: r.rtpVideoPackets,
            decodedVideoFrames: r.decodedVideoFrames,
        },
        checks,
        exitCode: r.exitCode || 0,
    };
}

// ---------------------------------------------------------------------------
// Main
// ---------------------------------------------------------------------------

async function main() {
    const runLog = [];
    const logSink = (line) => {
        runLog.push(line);
        process.stdout.write(line + '\n');
    };
    logSink(`[driver] mode=${MODE} page=${path.relative(REPO_ROOT, PAGE_PATH)}`);

    // Tool discovery (hard failure if missing — never silent green).
    let chromePath, demoP2p, python;
    try {
        chromePath = findChrome();
        demoP2p = findDemoP2p();
        python = findPython();
    } catch (e) {
        logSink(`[driver] ${e.message}`);
        console.error(`[driver] ${e.message}`);
        // Still write an artifact directory recording the environmental failure.
        try {
            const artifactDir = createArtifactDir();
            writeArtifacts(artifactDir, {}, {
                runLog,
                meta: {
                    chromeVersion: null,
                    browserVersion: null,
                    timestampUtc: new Date().toISOString(),
                    command: process.argv.join(' '),
                    direction: MODE,
                    durationSec: DURATION_SEC,
                    exitCode: 2,
                    verdict: 'ENV_FAIL',
                    reason: e.message,
                    artifacts: ARTIFACT_FILES,
                },
            });
            logSink(`[driver] artifacts written to ${artifactDir}`);
        } catch (_) { /* best-effort */ }
        process.exit(2);
    }
    logSink(`[driver] chrome=${chromePath}`);
    logSink(`[driver] demo-p2p=${demoP2p}`);
    logSink(`[driver] python=${python}`);

    const artifactDir = createArtifactDir();
    logSink(`[driver] artifact dir=${artifactDir}`);

    const shimUrl = `ws://127.0.0.1:${PORT}/${ROOM}`;
    let shim = null;
    let proxy = null;
    let browser = null;
    let exitCode = 0;
    let verdict = 'FAIL';

    try {
        // 1. Start the signalling shim (local, no external service).
        if (!BREAK_SIGNALING) {
            shim = startSignalingServer(python, PORT, logSink);
            await waitForPort('127.0.0.1', PORT, 15000);
            logSink(`[driver] signalling shim ready at ${shimUrl}`);
        } else {
            logSink('[driver] --break-signaling: page pointed at a dead port, ' +
                    'no shim will be listening');
        }

        // 2. Start demo-p2p behind the proxy.
        if (!BREAK_SIGNALING) {
            proxy = startProxy(python, {
                port: PORT,
                room: ROOM,
                demoP2p,
                duration: DURATION_SEC + 10,
                answerer: OFFERER,
                bind: '0.0.0.0',   // loopback rig — demo-p2p host candidate on the LAN
                noStun: NO_STUN,
                video: !NO_VIDEO,
                injectSsrc: 123456789,
                stderrPath: path.join(artifactDir, '_demo_p2p.stderr'),
            }, logSink);
            await new Promise(r => setTimeout(r, 2500));   // demo-p2p joins the room
        }

        // 3. Launch headless Chrome and load the page.
        const pup = require('puppeteer-core');
        browser = await pup.launch({
            executablePath: chromePath,
            headless: true,
            args: [
                '--no-sandbox',
                '--disable-setuid-sandbox',
                '--disable-gpu',
                '--use-fake-ui-for-media-stream',
                '--use-fake-device-for-media-stream',
                '--disable-dev-shm-usage',
                '--autoplay-policy=no-user-gesture-required',
            ],
        });
        const page = await browser.newPage();
        page.on('console', msg => logSink(`[chrome:console] ${msg.text()}`));
        page.on('pageerror', err => logSink(`[chrome:pageerror] ${err.message}`));

        const browserVersion = await browser.version();
        logSink(`[driver] chrome browser.version()=${browserVersion}`);

        const pageUrl = `file:///${PAGE_PATH.replace(/\\/g, '/')}` +
            `?room=${ROOM}` +
            `&ws=${BREAK_SIGNALING ? `ws://127.0.0.1:${PORT + 1}/${ROOM}` : shimUrl}` +
            `&offerer=${OFFERER ? '1' : '0'}` +
            `&sendAudio=1` +
            `&sendVideo=${NO_VIDEO ? '0' : '1'}` +
            `&timeout=${TIMEOUT_MS}` +
            `&noStun=${NO_STUN ? '1' : '0'}`;
        logSink(`[driver] loading ${pageUrl}`);
        await page.goto(pageUrl, { waitUntil: 'domcontentloaded', timeout: 20000 });

        // 4. Wait for the page to publish results.
        const deadline = Date.now() + (DURATION_SEC + 30) * 1000;
        let results = null;
        while (Date.now() < deadline) {
            await new Promise(r => setTimeout(r, 1000));
            results = await page.evaluate(() => window._interopResults || null).catch(() => null);
            if (results && results.iceConnected) break;
            if (BREAK_SIGNALING && results && results.wsConnected === false &&
                results.errors.length > 0) break;
        }
        if (!results) {
            results = await page.evaluate(() => window._interopResults || null).catch(() => null);
        }
        if (!results) {
            throw new Error('page never exposed _interopResults');
        }

        // Wait out the page's own end-check so stats/frames settle.
        await new Promise(r => setTimeout(r, TIMEOUT_MS + 2000));

        // Re-read after the page's end check.
        results = await page.evaluate(() => window._interopResults || null);

        // 5. Verdict + artifacts.
        const v = computeVerdict(results);
        exitCode = v.ok ? 0 : 1;
        if (BREAK_SIGNALING) exitCode = 1;   // a broken signal must be red
        verdict = v.ok ? 'PASS' : 'FAIL';
        if (BREAK_SIGNALING && !v.ok) verdict = 'FAIL_EXPECTED';

        for (const [name, ok] of Object.entries(v.checks)) {
            logSink(`[driver] check ${name}=${ok ? 'PASS' : 'FAIL'}`);
        }
        logSink(`[driver] verdict=${verdict} exitCode=${exitCode}`);

        const meta = {
            chromeVersion: parseChromeVersion(results.chromeVersion),
            userAgent: results.chromeVersion || null,
            browserVersion,
            timestampUtc: new Date().toISOString(),
            command: process.argv.join(' '),
            direction: MODE,
            durationSec: DURATION_SEC,
            timeoutMs: TIMEOUT_MS,
            exitCode,
            verdict,
            checks: v.checks,
            expectVideo: EXPECT_VIDEO,
            media: v.measured,
            artifacts: ARTIFACT_FILES,
            artifactDir,
        };
        writeArtifacts(artifactDir, results, { runLog, meta });
        logSink(`[driver] artifacts written to ${artifactDir}`);

        if (v.ok && !EXPECT_VIDEO && !NO_VIDEO && !results.videoReceived) {
            logSink('[driver] note: video did not flow (see media.* in meta.json) — '
                    + 'not gating PASS without --expect-video');
        }

        if (!KEEP_ALIVE) {
            await browser.close();
            browser = null;
        }
    } catch (e) {
        exitCode = 3;
        verdict = 'DRIVER_ERROR';
        logSink(`[driver] fatal: ${e.stack || e.message}`);
        const meta = {
            chromeVersion: null,
            timestampUtc: new Date().toISOString(),
            command: process.argv.join(' '),
            direction: MODE,
            exitCode,
            verdict,
            reason: e.message,
            artifacts: ARTIFACT_FILES,
            artifactDir,
        };
        writeArtifacts(artifactDir, {}, { runLog, meta });
    } finally {
        if (browser) await browser.close().catch(() => {});
        await killProc(proxy, 'proxy');
        await killProc(shim, 'shim');
    }

    logSink(`[driver] exit=${exitCode}`);
    process.exit(exitCode);
}

function parseChromeVersion(ua) {
    if (!ua) return null;
    const m = /Chrome\/(\d+\.\d+\.\d+\.\d+)/.exec(ua);
    return m ? m[1] : ua;
}

main().catch((e) => {
    console.error(`[driver] unhandled: ${e.stack || e.message}`);
    process.exit(3);
});
