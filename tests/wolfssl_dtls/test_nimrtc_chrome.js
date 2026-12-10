#!/usr/bin/env node
/**
 * test_nimrtc_chrome.js — NimRTC ↔ Chrome interop harness driver
 * (B1 opus + B3 chrome-layer-selection).
 *
 * Successor of the ad-hoc Opus-only interop script.  It runs the whole
 * browser-interop rig headless and records an artifact directory per run:
 *
 *     interop/chrome/artifacts/<YYYYMMDD-HHMMSS>-<scenario>/
 *       offer.sdp     the offer SDP
 *       answer.sdp    the answer SDP
 *       stats.json    both-sides getStats (final snapshot)
 *       frames.log    decoded-frame / per-encoding framesSent evidence
 *       run.log       the run's combined log (driver + shim + demo-p2p)
 *       meta.json     Chrome version, timestamp, command, verdict
 *       switch_log.json   (simulcast-recv) trajectory + drive + evidence
 *       RERUN.txt         (simulcast-recv) exact rerun command (DoD)
 *
 * The rig is three pieces:
 *   - the page under test:    interop/chrome/test_chrome_opus.html  (opus)
 *                             interop/chrome/test_chrome_simulcast.html (simulcast-recv)
 *   - the signalling shim:    interop/signaling/signaling_server.py  (relay)
 *                             interop/signaling/signaling_proxy.py    (demo-p2p bridge)
 *   - this driver script
 *
 * The shim and demo-p2p are started locally by this script — no external
 * service is required.  Every run writes the artifact directory, including
 * failing runs, so a broken signal is visible in the artifacts instead of
 * silently green.
 *
 * Scenarios:
 *
 *   opus (default) — B1 backward-compatible: NimRTC offers audio,
 *   Chrome answers (test_chrome_opus.html).  Verdict gates on ICE + audio
 *   received.
 *
 *   simulcast-recv — b3-chrome-layer-selection: Chrome OFFERS simulcast
 *   (multi rid, via test_chrome_simulcast.html) and NimRTC (demo-p2p behind
 *   the proxy) ANSWERS with a recv-direction rid request (`--requested-rid`,
 *   injected into the answer SDP by the proxy).  The driver then drives the
 *   requested layer 0 -> 1 -> 0 exactly through the R4-2 hysteresis rule
 *   (src/engine/src/video_simulcast_negotiation.hpp, replicated below),
 *   applies each request to Chrome via RTCRtpSender.setParameters (the only
 *   non-renegotiation mid-call switch), and observes Chrome's actual sent
 *   layer via per-encoding outbound-rtp framesSent.  No setRemoteDescription
 *   / createOffer may happen during the switch windows (B3 criterion 2), no
 *   gap >= 150 ms in the switched stream (criterion 3, the engine's existing
 *   freeze_threshold_ms), and the requested rid must actually be sent within
 *   the limit (criterion 1).  All evidence is recorded, never assumed —
 *   if Chrome ignores the request, the run is honestly red.
 *
 * Usage:
 *   node test_nimrtc_chrome.js [--scenario opus|simulcast-recv]
 *                              [--duration 25] [--timeout-ms 25000]
 *                              [--port 8765] [--room interop]
 *                              [--chrome <path>] [--demo-p2p <path>]
 *                              [--artifact-dir <dir>] [--no-stun|--stun]
 *                              [--requested-rid q] [--layers q:2;f:1]
 *                              [--fps 30] [--break-signaling] [--keep-alive]
 *
 * Exit codes:
 *   0   PASS — the run met the harness contract (see computeVerdict).
 *   1   FAIL — ICE/SDP/media assertion failed.
 *   2   environmental — Chrome or demo-p2p missing, shim failed to start.
 *   3   fatal error in the driver itself.
 */
'use strict';

const path = require('node:path');
const fs = require('node:fs');
const os = require('node:os');
const net = require('node:net');
const { spawn, spawnSync } = require('node:child_process');

const REPO_ROOT = path.resolve(__dirname, '..', '..');
const OPUS_PAGE = path.join(REPO_ROOT, 'interop', 'chrome', 'test_chrome_opus.html');
const SIMULCAST_PAGE = path.join(REPO_ROOT, 'interop', 'chrome',
    'test_chrome_simulcast.html');
const SIGNALING_SERVER = path.join(REPO_ROOT, 'interop', 'signaling',
    'signaling_server.py');
const SIGNALING_PROXY = path.join(REPO_ROOT, 'interop', 'signaling',
    'signaling_proxy.py');
const DEFAULT_ARTIFACTS = path.join(REPO_ROOT, 'interop', 'chrome', 'artifacts');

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

const SCENARIO = argValue('--scenario', 'opus');
const DURATION_SEC = parseInt(argValue('--duration',
    SCENARIO === 'simulcast-recv' ? '25' : '15'), 10);
const TIMEOUT_MS = parseInt(argValue('--timeout-ms',
    SCENARIO === 'simulcast-recv' ? '25000' : '10000'), 10);
const PORT = parseInt(argValue('--port', '8765'), 10);
const ROOM = argValue('--room', 'interop');
const CHROME_ARG = argValue('--chrome', '');
const DEMO_P2P_ARG = argValue('--demo-p2p', '');
const ARTIFACT_DIR_ARG = argValue('--artifact-dir', '');
const NO_STUN = !argFlag('--stun');   // local loopback default — no external service
const BREAK_SIGNALING = argFlag('--break-signaling');
const KEEP_ALIVE = argFlag('--keep-alive');
// simulcast-recv specific.
const REQUESTED_RID = argValue('--requested-rid', 'q');
const LAYERS = argValue('--layers', 'q:2;f:1');
const FPS = parseInt(argValue('--fps', '30'), 10);
// Every send layer, comma-separated for the proxy's `--recv-rids`.  The
// answer's recv list must carry ALL layers (not only the requested rid):
// Chrome deactivates — and drops from RTCRtpSender.getParameters() — any
// encoding absent from the answer's recv simulcast list, so a later
// setParameters switch back to it would be impossible.
const RECV_RIDS = LAYERS.split(';').map(seg => seg.split(':')[0])
    .filter(Boolean).join(',');
const EFFECT_LIMIT_MS = parseInt(argValue('--effect-limit-ms', '3000'), 10);
const HOLD_MS = parseInt(argValue('--hold-ms', '1500'), 10);

if (SCENARIO !== 'opus' && SCENARIO !== 'simulcast-recv') {
    console.error(`[driver] unknown --scenario "${SCENARIO}" (opus | simulcast-recv)`);
    process.exit(3);
}
const SIMULCAST = SCENARIO === 'simulcast-recv';
const OFFERER = SIMULCAST;   // in simulcast-recv Chrome offers; in opus NimRTC offers

const ARTIFACT_FILES = SIMULCAST
    ? ['offer.sdp', 'answer.sdp', 'stats.json', 'frames.log', 'run.log',
       'meta.json', 'switch_log.json', 'RERUN.txt']
    : ['offer.sdp', 'answer.sdp', 'stats.json', 'frames.log', 'run.log',
       'meta.json'];

// ---------------------------------------------------------------------------
// R4-2 layer-selection rule — replicated verbatim from
// src/engine/src/video_simulcast_negotiation.hpp so the drive goes through
// the engine's EXISTING hysteresis rule (the slice forbids bypassing it).
// ---------------------------------------------------------------------------

function simulcastNominalBps(width, height, fps) {
    // simulcast_nominal_bps: (width*height/10u)*fps  (0.1 bpp pixel model)
    return Math.floor((width * height) / 10) * fps;
}

function deriveSimulcastBands(layers, fps) {
    // derive_simulcast_bands: bands ordered by nominal ascending; boundary
    // at (prev_nominal + cur_nominal)/2; lowest lower=0, highest upper=MAX.
    const sorted = layers
        .map(l => ({ rid: l.rid, nominal: simulcastNominalBps(l.width, l.height, fps) }))
        .sort((a, b) => a.nominal - b.nominal);
    return sorted.map((o, i) => ({
        rid: o.rid,
        nominal: o.nominal,
        lower: i > 0 ? Math.floor((sorted[i - 1].nominal + o.nominal) / 2) : 0,
        upper: i + 1 < sorted.length
            ? Math.floor((o.nominal + sorted[i + 1].nominal) / 2)
            : 0xFFFFFFFF,
    }));
}

function decideSimulcastSwitch(bands, current, estimateBps, hysteresisBps) {
    // decide_simulcast_switch: estimate+hys < lower -> drop one;
    // estimate > upper+hys -> rise one; else stay.
    const b = bands[current];
    if (estimateBps + hysteresisBps < b.lower) {
        return current > 0 ? current - 1 : current;
    }
    if (estimateBps > b.upper + hysteresisBps) {
        return current + 1 < bands.length ? current + 1 : current;
    }
    return current;
}

function computeTrajectory(bands) {
    // Pick estimates that deterministically walk 0 -> 1 -> 0 through the
    // rule.  boundary = the shared band edge (upper[0] == lower[1]).
    const boundary = bands[0].upper;
    const hysteresisBps = Math.floor(boundary / 4);
    const lowEst = Math.floor(boundary / 4);
    const highEst = Math.floor(boundary * 2);
    // Rule check (2 layers, boundary B, hys=B/4):
    //   rise: highEst=2B > upper[0]+hys=1.25B        -> 0 -> 1
    //   drop: lowEst+hys=0.5B < lower[1]=B           -> 1 -> 0
    const estimates = [lowEst, highEst, lowEst];
    let cur = 0;
    const indices = [];
    for (const est of estimates) {
        cur = decideSimulcastSwitch(bands, cur, est, hysteresisBps);
        indices.push(cur);
    }
    return {
        bands,
        indices,
        rids: indices.map(i => bands[i].rid),
        estimateBps: estimates,
        hysteresisBps,
    };
}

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

function sleep(ms) { return new Promise(r => setTimeout(r, ms)); }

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
    if (opts.recvRids) args.push('--recv-rids', opts.recvRids);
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
    const runId = `${utcStamp()}-${SCENARIO}`;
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
    const lines = ['# frames evidence (per-encoding outbound framesSent / decoded)'];
    for (const s of frameLog || []) {
        lines.push(`FRAME ${s.t} rid=${s.rid} framesSent=${s.framesSent} ` +
                   `framesEncoded=${s.framesEncoded} packets=${s.packets}`);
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
    if (SIMULCAST) {
        if (ctx.switchLog) {
            fs.writeFileSync(path.join(artifactDir, 'switch_log.json'),
                JSON.stringify(ctx.switchLog, null, 2) + '\n', 'utf8');
        }
        const rerun = [
            '# b3-chrome-layer-selection — rerun command (DoD: artifact re-runnable)',
            '# Run from the repo root:',
            `cd ${REPO_ROOT}`,
            `node tests/wolfssl_dtls/test_nimrtc_chrome.js --scenario simulcast-recv ` +
            `--artifact-dir ${artifactDir}`,
            '',
        ].join('\n');
        fs.writeFileSync(path.join(artifactDir, 'RERUN.txt'), rerun, 'utf8');
    }
}

// ---------------------------------------------------------------------------
// Simulcast evidence post-processing
// ---------------------------------------------------------------------------

function deltaInWindow(series, rid, t0, t1) {
    const inWin = (series || [])
        .filter(s => s.rid === rid && s.t >= t0 && s.t <= t1)
        .sort((a, b) => a.t - b.t);
    if (inWin.length < 2) return null;
    return inWin[inWin.length - 1].framesSent - inWin[0].framesSent;
}

function computeSwitchObserved(drive, perRidStats) {
    for (const step of drive) {
        if (!step.changed) { step.switchObserved = null; continue; }
        const t0 = step.appliedAtWall;
        // Window extends to the effective switch (or 1.5 s) so a slower
        // encoder hand-off is still counted — the old layer must stop
        // advancing once the new one is confirmed.
        const t1 = step.effectiveAtWall !== null
            ? Math.max(step.effectiveAtWall, step.appliedAtWall + 1500)
            : step.appliedAtWall + 1500;
        const targetDelta = deltaInWindow(perRidStats, step.rid, t0, t1);
        const prevDelta = deltaInWindow(perRidStats, step.prevRid, t0, t1);
        step.switchObserved = (targetDelta || 0) >= 1 && (prevDelta || 0) === 0;
    }
}

function computeSwitchWindows(drive, renegotiationCalls) {
    return drive.map(s => {
        const to = s.effectiveAtWall !== null
            ? s.effectiveAtWall
            : (s.appliedAtWall + EFFECT_LIMIT_MS);
        const calls = (renegotiationCalls || []).filter(c =>
            c.t >= s.appliedAtWall && c.t <= to);
        return {
            rid: s.rid,
            fromWall: s.appliedAtWall,
            toWall: to,
            count: calls.length,
            calls,
        };
    });
}

function parseRxNals(stderrPath) {
    let text = '';
    try { text = fs.readFileSync(stderrPath, 'utf8'); } catch (_) { /* absent */ }
    const series = [];
    const re = /rx_nals=(\d+)/g;
    let m;
    while ((m = re.exec(text)) !== null) {
        series.push(parseInt(m[1], 10));
    }
    let monotonic = series.length >= 2;
    for (let i = 1; i < series.length; i++) {
        if (series[i] < series[i - 1]) { monotonic = false; break; }
    }
    const grew = series.length >= 2 && series[series.length - 1] > series[0];
    return { series, monotonic: monotonic && grew, samples: series.length,
             first: series.length ? series[0] : 0,
             last: series.length ? series[series.length - 1] : 0 };
}

// ---------------------------------------------------------------------------
// Verdict
// ---------------------------------------------------------------------------

function computeOpusVerdict(r) {
    const checks = {
        ws_connected:    r.wsConnected,
        sdp_offer_seen:  r.sdpOfferSeen,
        sdp_answer_sent: r.sdpAnswerSent,
        ice_connected:   r.iceConnected,
        audio_received:  r.audioReceived,
    };
    const failed = Object.entries(checks).filter(([, ok]) => !ok);
    return {
        ok: failed.length === 0,
        failed,
        measured: {
            rtpPackets: r.rtpPackets,
            rtpPayloadType: r.rtpPayloadType,
            lastSeqNum: r.lastSeqNum,
        },
        checks,
        exitCode: r.exitCode || 0,
    };
}

function computeSimulcastVerdict(r, ctx) {
    const answerSdp = r.answerSdp || '';
    const checks = {
        ws_connected:                    r.wsConnected,
        sdp_offer_seen:                  r.sdpOfferSeen,
        sdp_answer_seen:                 r.sdpAnswerSeen,
        ice_connected:                   r.iceConnected,
        answer_carries_recv_rid:         ctx.answerRequestedRid === ctx.requestedRid &&
                                         /a=simulcast:recv/.test(answerSdp) &&
                                         new RegExp(`a=rid:${ctx.requestedRid} recv`).test(answerSdp),
        trajectory_0_1_0:                ctx.trajectory.indices.join(',') === '0,1,0',
        requests_applied:                ctx.drive.length >= 3 &&
                                         ctx.drive.every(s => s.appliedOk),
        effect_observed:                 ctx.drive.length >= 3 &&
                                         ctx.drive.every(s => s.effective),
        switch_observed:                 ctx.drive.filter(s => s.changed).length >= 2 &&
                                         ctx.drive.filter(s => s.changed).every(s => s.switchObserved),
        no_renegotiation_during_switches: ctx.switchWindows.every(w => w.count === 0),
        no_freeze:                       ctx.freezeEvents.length === 0 &&
                                         ctx.rxNals.monotonic,
    };
    const failed = Object.entries(checks).filter(([, ok]) => !ok);
    return {
        ok: failed.length === 0,
        failed,
        measured: {
            answerRequestedRid: ctx.answerRequestedRid,
            requestedRid: ctx.requestedRid,
            trajectoryRids: ctx.trajectory.rids.join('>'),
            driveSteps: ctx.drive.length,
            freezeEvents: ctx.freezeEvents.length,
            renegotiationCalls: r.renegotiationCalls ? r.renegotiationCalls.length : 0,
            rxNalsSamples: ctx.rxNals.samples,
            rxNalsMonotonic: ctx.rxNals.monotonic,
        },
        checks,
        exitCode: r.exitCode || 0,
    };
}

// ---------------------------------------------------------------------------
// Simulcast drive
// ---------------------------------------------------------------------------

async function driveRidSequence(page, trajectory, opts, logSink) {
    const drive = [];
    let prevRid = null;
    for (const rid of trajectory.rids) {
        const requestedAtWall = Date.now();
        const before = await page.evaluate(r =>
            window._simulcastFramesSent(r), rid);
        const applied = await page.evaluate(r =>
            window._applyRidRequest(r), rid);
        const appliedAtWall = Date.now();
        logSink(`[driver] apply rid=${rid} ok=${applied.ok} ` +
                `error=${applied.error || '-'}`);

        let effective = false;
        const deadline = appliedAtWall + opts.effectLimitMs;
        while (Date.now() < deadline) {
            await sleep(250);
            const now = await page.evaluate(r =>
                window._simulcastFramesSent(r), rid);
            if (now > before) { effective = true; break; }
        }
        const effectiveAtWall = effective ? Date.now() : null;
        const step = {
            rid,
            prevRid,
            changed: prevRid !== null && prevRid !== rid,
            appliedOk: applied.ok,
            appliedError: applied.error || null,
            requestedAtWall,
            appliedAtWall,
            effective,
            effectiveAtWall,
            latencyMs: effective ? effectiveAtWall - appliedAtWall : null,
            framesSentBefore: before,
        };
        drive.push(step);
        logSink(`[driver] rid=${rid} effective=${effective} ` +
                `latencyMs=${step.latencyMs === null ? 'null' : step.latencyMs}`);
        prevRid = rid;
        await sleep(opts.holdMs);
    }
    return drive;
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
    const pagePath = SIMULCAST ? SIMULCAST_PAGE : OPUS_PAGE;
    logSink(`[driver] scenario=${SCENARIO} page=${path.relative(REPO_ROOT, pagePath)}`);

    // Tool discovery (hard failure if missing — never silent green).
    let chromePath, demoP2p, python;
    try {
        chromePath = findChrome();
        demoP2p = findDemoP2p();
        python = findPython();
    } catch (e) {
        logSink(`[driver] ${e.message}`);
        console.error(`[driver] ${e.message}`);
        try {
            const artifactDir = createArtifactDir();
            writeArtifacts(artifactDir, {}, {
                runLog,
                meta: {
                    chromeVersion: null,
                    browserVersion: null,
                    timestampUtc: new Date().toISOString(),
                    command: process.argv.join(' '),
                    scenario: SCENARIO,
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
                video: SIMULCAST,
                injectSsrc: SIMULCAST ? 123456789 : 0,
                recvRids: SIMULCAST ? RECV_RIDS : '',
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
                '--disable-background-timer-throttling',
            ],
        });
        const page = await browser.newPage();
        page.on('console', msg => logSink(`[chrome:console] ${msg.text()}`));
        page.on('pageerror', err => logSink(`[chrome:pageerror] ${err.message}`));

        const browserVersion = await browser.version();
        logSink(`[driver] chrome browser.version()=${browserVersion}`);

        const pageUrl = `file:///${pagePath.replace(/\\/g, '/')}` +
            `?room=${ROOM}` +
            `&ws=${BREAK_SIGNALING ? `ws://127.0.0.1:${PORT + 1}/${ROOM}` : shimUrl}` +
            `&noStun=${NO_STUN ? '1' : '0'}` +
            `&timeout=${TIMEOUT_MS}`;
        if (SIMULCAST) {
            const url = pageUrl +
                `&requestedRid=${REQUESTED_RID}` +
                `&layers=${LAYERS}` +
                `&fps=${FPS}`;
            logSink(`[driver] loading ${url}`);
            await page.goto(url, { waitUntil: 'domcontentloaded', timeout: 20000 });

            // 4. Wait for the negotiation to settle, then drive 0 -> 1 -> 0.
            const deadline = Date.now() + (DURATION_SEC + 30) * 1000;
            let ready = false;
            while (Date.now() < deadline) {
                await sleep(500);
                ready = await page.evaluate(() =>
                    window._interopResults &&
                    window._interopResults.iceConnected &&
                    window._interopResults.sdpAnswerSeen &&
                    Object.keys(window._interopResults.encoderResolutions).length > 0)
                    .catch(() => false);
                if (ready) break;
            }
            if (!ready) {
                const r = await page.evaluate(() => window._interopResults || null).catch(() => null);
                if (r && r.errors && r.errors.length) {
                    logSink(`[driver] page errors: ${JSON.stringify(r.errors)}`);
                }
                throw new Error('page never reached ICE-connected + answer seen');
            }
            const iceDetectedAt = Date.now();

            const resolutions = await page.evaluate(() => {
                const r = window._interopResults.encoderResolutions;
                return Object.entries(r).map(([rid, v]) => ({ rid, ...v }));
            });
            logSink(`[driver] encoderResolutions=${JSON.stringify(resolutions)}`);

            const bands = deriveSimulcastBands(resolutions, FPS);
            logSink(`[driver] R4-2 bands=${JSON.stringify(bands.map(b =>
                ({ rid: b.rid, nominal: b.nominal, lower: b.lower, upper: b.upper })))}`);
            const trajectory = computeTrajectory(bands);
            logSink(`[driver] R4-2 trajectory indices=[${trajectory.indices}] ` +
                    `rids=[${trajectory.rids}] est=[${trajectory.estimateBps}] ` +
                    `hys=${trajectory.hysteresisBps}`);
            if (trajectory.indices.join(',') !== '0,1,0') {
                throw new Error(`R4-2 replication produced ${trajectory.indices} ` +
                                '— expected 0,1,0');
            }
            if (REQUESTED_RID !== trajectory.bands[0].rid) {
                logSink(`[driver] note: --requested-rid=${REQUESTED_RID} is not the ` +
                        `lowest layer (${trajectory.bands[0].rid}); the answer asks ` +
                        'for a non-low layer');
            }

            await sleep(2000);   // baseline: let the answer's rid (low layer) flow

            const drive = await driveRidSequence(page, trajectory, {
                effectLimitMs: EFFECT_LIMIT_MS,
                holdMs: HOLD_MS,
            }, logSink);

            // Wait out the page's own end-check so stats/frames settle.
            const untilEnd = iceDetectedAt + TIMEOUT_MS + 2000;
            const remain = untilEnd - Date.now();
            if (remain > 0) await sleep(remain);

            const results = await page.evaluate(() => window._interopResults || null);
            if (!results) throw new Error('page never exposed _interopResults');

            // Post-process the evidence.
            computeSwitchObserved(drive, results.perRidStats);
            const switchWindows = computeSwitchWindows(drive,
                results.renegotiationCalls);
            const rxNals = parseRxNals(path.join(artifactDir, '_demo_p2p.stderr'));
            const answerRequestedRid = results.answerRequestedRid;

            const ctx = {
                requestedRid: REQUESTED_RID,
                answerRequestedRid,
                trajectory,
                drive,
                switchWindows,
                freezeEvents: results.freezeEvents || [],
                rxNals,
            };
            const v = computeSimulcastVerdict(results, ctx);
            exitCode = v.ok ? 0 : 1;
            if (BREAK_SIGNALING) exitCode = 1;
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
                scenario: SCENARIO,
                durationSec: DURATION_SEC,
                timeoutMs: TIMEOUT_MS,
                requestedRid: REQUESTED_RID,
                layers: LAYERS,
                fps: FPS,
                exitCode,
                verdict,
                checks: v.checks,
                trajectory: {
                    rids: trajectory.rids,
                    indices: trajectory.indices,
                    estimateBps: trajectory.estimateBps,
                    hysteresisBps: trajectory.hysteresisBps,
                    bands: trajectory.bands,
                },
                drive,
                switchWindows,
                freezeEvents: results.freezeEvents || [],
                rxNals: { monotonic: rxNals.monotonic, samples: rxNals.samples,
                          first: rxNals.first, last: rxNals.last },
                media: v.measured,
                artifacts: ARTIFACT_FILES,
                artifactDir,
            };
            const switchLog = {
                trajectory: meta.trajectory,
                requestedRid: REQUESTED_RID,
                answerRequestedRid,
                drive,
                switchWindows,
                freezeEvents: results.freezeEvents || [],
                perRidStats: results.perRidStats || [],
                inboundDecodeGaps: results.inboundDecodeGaps || [],
                rxNals,
                checks: v.checks,
                verdict,
            };
            writeArtifacts(artifactDir, results, { runLog, meta, switchLog });
            logSink(`[driver] artifacts written to ${artifactDir}`);

            if (!v.ok) {
                logSink('[driver] note: run FAILED — see switch_log.json and ' +
                        'meta.json for the recorded evidence');
            }
        } else {
            // opus scenario — B1 backward-compatible flow.
            const url = pageUrl +
                `&sendAudio=1` +
                `&sendVideo=0`;
            logSink(`[driver] loading ${url}`);
            await page.goto(url, { waitUntil: 'domcontentloaded', timeout: 20000 });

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
            if (!results) throw new Error('page never exposed _interopResults');

            await new Promise(r => setTimeout(r, TIMEOUT_MS + 2000));
            results = await page.evaluate(() => window._interopResults || null);

            const v = computeOpusVerdict(results);
            exitCode = v.ok ? 0 : 1;
            if (BREAK_SIGNALING) exitCode = 1;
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
                scenario: SCENARIO,
                durationSec: DURATION_SEC,
                timeoutMs: TIMEOUT_MS,
                exitCode,
                verdict,
                checks: v.checks,
                media: v.measured,
                artifacts: ARTIFACT_FILES,
                artifactDir,
            };
            writeArtifacts(artifactDir, results, { runLog, meta });
            logSink(`[driver] artifacts written to ${artifactDir}`);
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
            scenario: SCENARIO,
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
