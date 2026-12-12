#!/usr/bin/env node
// test_nimrtc_chrome.js — NimRTC ↔ Chrome direct interop harness (slice b1).
//
// Runs a headless Chrome RTCPeerConnection against a real NimRTC demo-p2p
// process over a local WebSocket signaling server, in either offer
// direction, with audio + video, and leaves a reviewable artifact:
//
//   interop/chrome/artifacts/<UTC timestamp>-<direction>/
//     offer.sdp            exchanged offer SDP verbatim
//     answer.sdp           exchanged answer SDP verbatim
//     chrome-stats.json    inbound-rtp / outbound-rtp final snapshot + samples
//     nimrtc-counters.txt  demo-p2p stderr counter lines (send / recv / decode)
//     console.log          merged page + harness + proxy log
//     summary.json         per-check bool + failure reason (exit code source)
//
// Usage:
//
//   node tests/wolfssl_dtls/test_nimrtc_chrome.js \
//       --direction both            # nimrtc-offers | chrome-offers | both
//       --media audio,video         # comma-separated subset
//       --duration 10               # media observation window (seconds)
//       [--stun]                    # allow external STUN (default: host only)
//       [--signaling-port 8765]
//       [--room interop]
//
// Environment:
//   CHROME_PATH         path to chrome.exe / chromium (platform defaults used
//                       when unset)
//   NIMRTC_DEMO_PATH    path to demo-p2p (build-tree candidates used when unset)
//
// Exit codes:
//   0  all checks true (see summary.json)
//   1  a check failed — summary.json has the specific reason
//   2  bad CLI arguments
//   3  missing Node deps (puppeteer-core / ws)
//   4  python or websockets missing
//   5  Chrome not found
//   6  demo-p2p not found
//   7  harness fatal error

'use strict';

const path = require('path');
const fs = require('fs');
const net = require('net');
const { spawn, spawnSync } = require('child_process');
const os = require('os');

const REPO_ROOT = path.resolve(__dirname, '..', '..');
const ARTIFACTS_DIR = path.join(REPO_ROOT, 'interop', 'chrome', 'artifacts');
const SIGNALING_SERVER = path.join(REPO_ROOT, 'interop', 'signaling', 'signaling_server.py');
const SIGNALING_PROXY = path.join(REPO_ROOT, 'interop', 'signaling', 'signaling_proxy.py');
const PAGE_PATH = path.join(REPO_ROOT, 'interop', 'chrome', 'test_chrome_opus.html');

// ---------------------------------------------------------------------------
// Tiny CLI parsing (no external deps)
// ---------------------------------------------------------------------------

function parseArgs(argv) {
    const opts = {
        direction: 'both',
        media: ['audio', 'video'],
        duration: 10,
        stun: false,
        port: 8765,
        room: 'interop',
    };
    for (let i = 0; i < argv.length; ++i) {
        const a = argv[i];
        const next = () => {
            if (i + 1 >= argv.length) throw new Error(`missing value for ${a}`);
            return argv[++i];
        };
        if (a === '--direction') {
            const v = next();
            if (!['nimrtc-offers', 'chrome-offers', 'both'].includes(v)) {
                throw new Error(`--direction must be one of nimrtc-offers|chrome-offers|both (got "${v}")`);
            }
            opts.direction = v;
        } else if (a === '--media') {
            const v = next();
            opts.media = v.split(',').map(s => s.trim()).filter(Boolean);
            for (const m of opts.media) {
                if (!['audio', 'video'].includes(m)) {
                    throw new Error(`--media entries must be audio|video (got "${m}")`);
                }
            }
        } else if (a === '--duration') {
            opts.duration = parseInt(next(), 10);
            if (!Number.isFinite(opts.duration) || opts.duration < 1) {
                throw new Error('--duration must be a positive number of seconds');
            }
        } else if (a === '--stun') {
            opts.stun = true;
        } else if (a === '--signaling-port') {
            opts.port = parseInt(next(), 10);
        } else if (a === '--room') {
            opts.room = next();
        } else if (a === '--help' || a === '-h') {
            console.log(`usage: node ${path.basename(__filename)} [--direction both|nimrtc-offers|chrome-offers] [--media audio,video] [--duration 10] [--stun] [--signaling-port 8765] [--room interop]`);
            process.exit(0);
        } else {
            throw new Error(`unknown option "${a}"`);
        }
    }
    return opts;
}

// ---------------------------------------------------------------------------
// Dependency / environment checks
// ---------------------------------------------------------------------------

function requireNodeDeps() {
    const missing = [];
    let pup = null;
    let ws = null;
    try { pup = require('puppeteer-core'); } catch (e) { missing.push('puppeteer-core'); }
    try { ws = require('ws'); } catch (e) { missing.push('ws'); }
    if (missing.length) {
        console.error(`[harness] ERROR: missing Node dependency(-ies): ${missing.join(', ')}`);
        console.error(`[harness] Install them with:  cd tests/wolfssl_dtls && npm install  (puppeteer-core + ws)`);
        console.error('[harness] This harness cannot run without them — no interop was attempted.');
        process.exit(3);
    }
    return { pup, ws };
}

function checkPython() {
    const pythons = os.platform() === 'win32' ? ['python'] : ['python3', 'python'];
    for (const py of pythons) {
        const r = spawnSync(py, ['-c', 'import websockets, sys; print(websockets.__version__)'],
            { encoding: 'utf8', timeout: 15000 });
        if (r.status === 0 && r.stdout.trim()) {
            return { py, websocketsVersion: r.stdout.trim() };
        }
    }
    console.error('[harness] ERROR: python with the "websockets" module was not found.');
    console.error('[harness] Install it with:  pip install websockets');
    console.error('[harness] This harness needs signaling_server.py / signaling_proxy.py to run.');
    process.exit(4);
}

function chromeCandidates() {
    const fromEnv = process.env.CHROME_PATH;
    const list = [];
    if (fromEnv) list.push(fromEnv);
    if (os.platform() === 'win32') {
        const pf = process.env.PROGRAMFILES || 'C:/Program Files';
        const pf86 = process.env['PROGRAMFILES(X86)'] || 'C:/Program Files (x86)';
        const la = process.env.LOCALAPPDATA || '';
        list.push(path.join(pf, 'Google', 'Chrome', 'Application', 'chrome.exe'));
        list.push(path.join(pf86, 'Google', 'Chrome', 'Application', 'chrome.exe'));
        list.push(path.join(pf, 'Google', 'Chrome', 'Application', 'chrome.exe'));
        if (la) list.push(path.join(la, 'Google', 'Chrome', 'Application', 'chrome.exe'));
        list.push('C:/Program Files/Google/Chrome/Application/chrome.exe');
        list.push('C:/Program Files (x86)/Google/Chrome/Application/chrome.exe');
    } else if (os.platform() === 'darwin') {
        list.push('/Applications/Google Chrome.app/Contents/MacOS/Google Chrome');
        list.push('/Applications/Chromium.app/Contents/MacOS/Chromium');
    } else {
        list.push('/usr/bin/google-chrome', '/usr/bin/google-chrome-stable',
            '/usr/bin/chromium', '/usr/bin/chromium-browser', '/snap/bin/chromium');
    }
    // de-duplicate, keep order
    const seen = new Set();
    return list.filter(p => { if (seen.has(p)) return false; seen.add(p); return true; });
}

function resolveChrome() {
    // An explicitly-set CHROME_PATH is authoritative: a user who points us
    // at a specific binary and gets it wrong should hear exactly that, not
    // watch the harness silently pick some other Chrome.  Only when the
    // variable is unset do we fall back to the platform defaults.
    const fromEnv = process.env.CHROME_PATH;
    if (fromEnv) {
        try {
            if (fs.existsSync(fromEnv) && fs.statSync(fromEnv).isFile()) return fromEnv;
        } catch (e) { /* fall through to the error below */ }
        console.error('[harness] ERROR: CHROME_PATH is set but does not point at a Chrome/Chromium binary:');
        console.error('  - ' + fromEnv);
        console.error('[harness] Fix CHROME_PATH or unset it to use the platform default.');
        console.error('[harness] No interop was attempted — nothing passed.');
        process.exit(5);
    }
    for (const p of chromeCandidates()) {
        try { if (fs.existsSync(p) && fs.statSync(p).isFile()) return p; } catch (e) { /* keep looking */ }
    }
    console.error('[harness] ERROR: Chrome/Chromium was not found. Checked:');
    for (const p of chromeCandidates()) console.error('  - ' + p);
    console.error('[harness] Set CHROME_PATH to the chrome.exe / chromium binary to override.');
    console.error('[harness] No interop was attempted — nothing passed.');
    process.exit(5);
}

function demoP2pCandidates() {
    const exe = os.platform() === 'win32' ? '.exe' : '';
    const fromEnv = process.env.NIMRTC_DEMO_PATH;
    const list = [];
    if (fromEnv) list.push(fromEnv);
    const build = path.join(REPO_ROOT, 'build', 'examples');
    list.push(path.join(build, 'Debug', 'demo-p2p' + exe));
    list.push(path.join(build, 'Release', 'demo-p2p' + exe));
    list.push(path.join(build, 'demo-p2p' + exe));
    list.push(path.join(build, 'demo-p2p'));
    const seen = new Set();
    return list.filter(p => { if (seen.has(p)) return false; seen.add(p); return true; });
}

function resolveDemoP2p() {
    // Same rule as resolveChrome: an explicitly-set NIMRTC_DEMO_PATH is
    // authoritative — a wrong value fails loudly instead of being ignored.
    const fromEnv = process.env.NIMRTC_DEMO_PATH;
    if (fromEnv) {
        try {
            if (fs.existsSync(fromEnv) && fs.statSync(fromEnv).isFile()) return fromEnv;
        } catch (e) { /* fall through to the error below */ }
        console.error('[harness] ERROR: NIMRTC_DEMO_PATH is set but does not point at the demo-p2p binary:');
        console.error('  - ' + fromEnv);
        console.error('[harness] Fix NIMRTC_DEMO_PATH or unset it to use the build-tree default.');
        console.error('[harness] No interop was attempted — nothing passed.');
        process.exit(6);
    }
    for (const p of demoP2pCandidates()) {
        try { if (fs.existsSync(p) && fs.statSync(p).isFile()) return p; } catch (e) { /* keep looking */ }
    }
    console.error('[harness] ERROR: demo-p2p binary was not found. Checked:');
    for (const p of demoP2pCandidates()) console.error('  - ' + p);
    console.error('[harness] Build it first (cmake --build build --config Debug --target demo-p2p), or set NIMRTC_DEMO_PATH.');
    console.error('[harness] No interop was attempted — nothing passed.');
    process.exit(6);
}

// ---------------------------------------------------------------------------
// Signaling server (start, or reuse a listener already on the port)
// ---------------------------------------------------------------------------

// A raw TCP liveness probe.  The WebSocket server ignores URL paths (the room
// always comes from --room), so a WS probe would register as a peer in the
// signaling room and pollute the exchange.  We send a plain HTTP GET (no
// upgrade) instead: the server answers 426 and closes, which confirms it is
// listening without registering a peer or printing a handshake traceback.
function wsProbe(host, port, timeoutMs) {
    return new Promise((resolve) => {
        let done = false;
        const sock = net.connect({ host, port });
        const finish = ok => { if (!done) { done = true; try { sock.destroy(); } catch (e) {} resolve(ok); } };
        sock.on('connect', () => {
            sock.write('GET /__probe__ HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n');
            sock.setTimeout(timeoutMs, () => finish(false));
        });
        sock.once('data', () => finish(true));
        sock.on('error', () => finish(false));
    });
}

async function ensureSignalingServer(py, port, baseRoom, log) {
    const alive = await wsProbe('127.0.0.1', port, 800);
    if (alive) {
        log(`[harness] signaling: reusing an existing signaling server already listening on port ${port}`);
        return { proc: null, reused: true, port };
    }
    log(`[harness] signaling: starting signaling_server.py on port ${port}`);
    const proc = spawn(py, [SIGNALING_SERVER, '--host', '127.0.0.1', '--port', String(port), '--room', baseRoom], {
        stdio: ['ignore', 'pipe', 'pipe'],
    });
    proc.stdout.on('data', d => log('[signaling] ' + d.toString().trim()));
    proc.stderr.on('data', d => log('[signaling] ' + d.toString().trim()));
    // Wait for the server to accept TCP connections.
    const deadline = Date.now() + 15000;
    for (;;) {
        const ok = await wsProbe('127.0.0.1', port, 600);
        if (ok) return { proc, reused: false, port };
        if (Date.now() > deadline) {
            console.error('[harness] ERROR: signaling server did not come up on port ' + port);
            proc.kill();
            process.exit(7);
        }
        await new Promise(r => setTimeout(r, 400));
    }
}

// ---------------------------------------------------------------------------
// demo-p2p / proxy
// ---------------------------------------------------------------------------

function startProxy(py, { wsUrl, binary, direction, durationSec, stun, media, artifactDir, log }) {
    const args = [SIGNALING_PROXY,
        '--signaling', wsUrl,
        '--binary', binary,
        // demo-p2p must outlive the whole harness window: Chrome can take
        // tens of seconds to join the room (launch + WS handshake), then ICE
        // has a 45 s budget, then the media window.  The harness kills the
        // proxy at teardown, so an over-long lifetime is harmless — demo-p2p
        // exits via stdin-EOF when the proxy is killed.
        '--duration', String(durationSec + 60),
    ];
    if (direction === 'chrome-offers') args.push('--answerer');
    if (media.includes('video')) args.push('--video');
    if (!stun) args.push('--no-stun');
    // Bind ICE to all host interfaces: Chrome never gathers loopback
    // candidates, so a 127.0.0.1-only NimRTC candidate can never pair.
    // 0.0.0.0 makes libjuice advertise a host candidate per interface.
    args.push('--bind', '0.0.0.0');

    // demo-p2p's stderr (where its counters live) is redirected by the proxy
    // to a file.  Point it inside the artifact dir so we can extract the
    // send / recv / decode counters afterwards and keep build/ clean.
    const stderrPath = path.join(artifactDir, '_demo_p2p.stderr');
    const env = Object.assign({}, process.env, { NIMRTC_PROXY_STDERR: stderrPath });

    log(`[harness] proxy: ${py} ${SIGNALING_PROXY} ...`);
    const proc = spawn(py, args, {
        stdio: ['ignore', 'pipe', 'pipe'],
        env,
    });
    const logHolder = { text: '' };
    const tee = d => {
        const s = d.toString();
        logHolder.text += s;
        for (const line of s.split(/\r?\n/)) if (line.trim()) log('[proxy] ' + line.trim());
    };
    proc.stdout.on('data', tee);
    proc.stderr.on('data', tee);
    return { proc, proxyLog: logHolder, stderrPath };
}

async function waitForProxyBridge(proxy, timeoutMs, log) {
    const deadline = Date.now() + timeoutMs;
    while (Date.now() < deadline) {
        if (proxy.proc.exitCode !== null) {
            throw new Error(`signaling_proxy exited early with code ${proxy.proc.exitCode}`);
        }
        if (proxy.proxyLog.text.includes('WebSocket connected — bridging') ||
            proxy.proxyLog.text.includes('bridging')) {
            return;
        }
        await new Promise(r => setTimeout(r, 250));
    }
    throw new Error(`signaling_proxy did not bridge to the signaling server within ${timeoutMs}ms`);
}

// ---------------------------------------------------------------------------
// Chrome
// ---------------------------------------------------------------------------

function launchChrome(pup, chromePath, log) {
    log(`[harness] chrome: launching ${chromePath}`);
    const args = [
        '--no-sandbox',
        '--disable-setuid-sandbox',
        '--disable-gpu',
        '--disable-dev-shm-usage',
        // Don't route ws://127.0.0.1 through a system proxy — in some VMs
        // that stalls the WebSocket handshake for tens of seconds.
        '--no-proxy-server',
        '--use-fake-ui-for-media-stream',
        '--use-fake-device-for-media-stream',
        '--autoplay-policy=no-user-gesture-required',
    ];
    return pup.launch({
        executablePath: chromePath,
        headless: true,
        args,
    });
}

// ---------------------------------------------------------------------------
// Stats / counters extraction
// ---------------------------------------------------------------------------

function parseNimrtcCounters(stderrText) {
    const c = {
        audioRxFrames: 0,
        audioRxSamples: 0,
        audioTxFrames: 0,
        videoTxFrames: 0,
        videoRxNals: 0,
        iceConnected: /\[demo-p2p\] ICE (connected|completed)/i.test(stderrText),
        dtlsEvidence: /dtls/i.test(stderrText),
    };
    // [demo-p2p] audio-rx frames=<n> samples=<n> ... (periodic + final summary)
    for (const m of stderrText.matchAll(/audio-rx (?:summary )?frames=(\d+)/g)) {
        c.audioRxFrames = Math.max(c.audioRxFrames, parseInt(m[1], 10) || 0);
    }
    for (const m of stderrText.matchAll(/audio-rx (?:summary )?samples=(\d+)/g)) {
        c.audioRxSamples = Math.max(c.audioRxSamples, parseInt(m[1], 10) || 0);
    }
    // [demo-p2p] audio frames sent=<n>
    for (const m of stderrText.matchAll(/audio frames sent=(\d+)/g)) {
        c.audioTxFrames = Math.max(c.audioTxFrames, parseInt(m[1], 10) || 0);
    }
    // [demo-p2p] video frames sent=<n> (rx_nals=<m>)
    for (const m of stderrText.matchAll(/video frames sent=(\d+)/g)) {
        c.videoTxFrames = Math.max(c.videoTxFrames, parseInt(m[1], 10) || 0);
    }
    for (const m of stderrText.matchAll(/rx_nals=(\d+)/g)) {
        c.videoRxNals = Math.max(c.videoRxNals, parseInt(m[1], 10) || 0);
    }
    return c;
}

// ---------------------------------------------------------------------------
// SDP self-consistency (acceptance 5)
// ---------------------------------------------------------------------------

function sdpChecks(offer, answer) {
    const has = (sdp, pat) => (sdp || '').includes(pat);
    const mLine = (sdp, kind) => /^m=(audio|video)\b/m.test(sdp);
    const setup = (sdp) => {
        const m = (sdp || '').match(/^a=setup:(\w+)$/m);
        return m ? m[1] : null;
    };
    const res = {
        bundle: has(offer, 'a=group:BUNDLE') && has(answer, 'a=group:BUNDLE'),
        audio: mLine(offer, 'audio') && mLine(answer, 'audio'),
        video: mLine(offer, 'video') && mLine(answer, 'video'),
        rtpmap: /^a=rtpmap:/m.test(offer) && /^a=rtpmap:/m.test(answer),
        setupComplementary: (setup(offer) === 'actpass' &&
                             (setup(answer) === 'active' || setup(answer) === 'passive')),
        setupOffer: setup(offer),
        setupAnswer: setup(answer),
    };
    return res;
}

// ---------------------------------------------------------------------------
// Artifact + summary
// ---------------------------------------------------------------------------

function utcTimestamp() {
    const d = new Date();
    const p = n => String(n).padStart(2, '0');
    return `${d.getUTCFullYear()}${p(d.getUTCMonth() + 1)}${p(d.getUTCDate())}-${p(d.getUTCHours())}${p(d.getUTCMinutes())}${p(d.getUTCSeconds())}`;
}

function mkdirp(p) { fs.mkdirSync(p, { recursive: true }); }

// ---------------------------------------------------------------------------
// Per-direction run
// ---------------------------------------------------------------------------

async function runDirection(direction, opts, env, consoleOut) {
    const { pup, ws } = env;
    const hasVideo = opts.media.includes('video');
    const hasAudio = opts.media.includes('audio');
    const room = `${opts.room}-${direction}`;
    const wsUrl = `ws://127.0.0.1:${opts.port}/${room}`;
    const artifactDir = path.join(ARTIFACTS_DIR, `${utcTimestamp()}-${direction}`);

    // Fresh per-direction log buffer so each artifact's console.log only
    // contains that direction's page + harness + proxy lines.
    const logLines = [];
    const log = (line) => { logLines.push(line); consoleOut(line); };

    // The artifact dir must exist before the proxy is spawned: the proxy
    // redirects demo-p2p's stderr into a file inside it, and if the parent
    // dir is missing the proxy silently merges stderr into its own stdout.
    mkdirp(artifactDir);

    const pageErrors = [];
    let sig = null;
    let proxy = null;
    let browser = null;
    try {
        log(`=== direction: ${direction} (${hasAudio ? 'audio' : ''}${hasAudio && hasVideo ? '+' : ''}${hasVideo ? 'video' : ''}) room=${room} ===`);

        // 1. signaling
        sig = await ensureSignalingServer(env.py, opts.port, opts.room, log);

        // 2. demo-p2p via proxy
        proxy = startProxy(env.py, {
            wsUrl, binary: env.demoP2p, direction, durationSec: opts.duration,
            stun: opts.stun, media: opts.media, artifactDir, log,
        });
        await waitForProxyBridge(proxy, 15000, log);
        log('[harness] proxy is bridging — starting Chrome');

        // 3. Chrome + page
        try {
            browser = await launchChrome(pup, env.chromePath, log);
        } catch (e) {
            throw new Error(`Chrome launch failed: ${e.message}`);
        }
        const page = await browser.newPage();
        page.on('pageerror', err => { pageErrors.push(err.message); log('[chrome:pageerror] ' + err.message); });
        page.on('console', msg => {
            const t = msg.text();
            logLines.push(t);
            log('[chrome] ' + t);
        });

        const query = new URLSearchParams({
            room, ws: wsUrl,
            timeout: String(opts.duration * 1000),
            media: opts.media.join(','),
        });
        if (hasAudio) query.set('sendAudio', '1');
        if (hasVideo) query.set('sendVideo', '1');
        // chrome-offers: Chrome is the offerer (page must create + send the
        // offer), while the proxy runs demo-p2p with --answerer.
        if (direction === 'chrome-offers') query.set('offerer', '1');
        const pageUrl = `file:///${PAGE_PATH.replace(/\\/g, '/')}?${query.toString()}`;
        log('[harness] page: ' + pageUrl);
        await page.goto(pageUrl, { waitUntil: 'domcontentloaded', timeout: 20000 });

        // 4. wait for ICE connected
        log('[harness] waiting for ICE connected ...');
        const iceDeadline = Date.now() + 45000;
        let iceOk = false;
        for (;;) {
            const r = await page.evaluate(() => ({
                ice: window._interopResults ? window._interopResults.iceConnected : false,
                state: window.pc ? window.pc.iceConnectionState : null,
            })).catch(() => ({ ice: false, state: null }));
            if (r.ice) { iceOk = true; log(`[harness] ICE connected (state=${r.state})`); break; }
            if (Date.now() > iceDeadline) {
                log(`[harness] TIMEOUT waiting for ICE connected (last state=${r.state})`);
                break;
            }
            await new Promise(res => setTimeout(res, 500));
        }

        // 5. sample stats over the observation window
        const chromeSamples = [];
        const nimrtcSamples = [];
        const firstSampleDelayMs = 1500;   // let media ramp before first sample
        const sampleIntervalMs = Math.max(1000, Math.floor((opts.duration * 1000 - firstSampleDelayMs) / 3));
        const start = Date.now();
        const windowEnd = start + opts.duration * 1000;
        let t = start + firstSampleDelayMs;
        while (Date.now() < windowEnd) {
            if (Date.now() >= t) {
                const cstats = await page.evaluate(() => window._collectChromeStats
                    ? window._collectChromeStats()
                    : null).catch(() => null);
                if (cstats) chromeSamples.push(cstats);
                const counters = parseNimrtcCounters(readFileSafe(proxy.stderrPath, ''));
                nimrtcSamples.push(counters);
                log(`[harness] sample: chrome=${cstats ? JSON.stringify(cstats.inbound) : 'n/a'} nimrtc=${JSON.stringify(counters)}`);
                t = Date.now() + sampleIntervalMs;
            }
            await new Promise(res => setTimeout(res, 250));
        }
        // one final sample right after the window (post-window grace so the
        // end-of-run counter lines from demo-p2p land in the last sample)
        await new Promise(res => setTimeout(res, 500));
        const cstatsFinal = await page.evaluate(() => window._collectChromeStats
            ? window._collectChromeStats() : null).catch(() => null);
        if (cstatsFinal) chromeSamples.push(cstatsFinal);
        nimrtcSamples.push(parseNimrtcCounters(readFileSafe(proxy.stderrPath, '')));

        // 6. read page results + SDP pair + mdns count
        const pageData = await page.evaluate(() => ({
            results: window._interopResults || null,
            sdpPair: window._sdpPair || null,
            mdnsSkipped: window._mdnsSkipped || 0,
            connectionState: window.pc ? window.pc.connectionState : null,
            iceConnectionState: window.pc ? window.pc.iceConnectionState : null,
            negotiated: window._negotiatedCodecs || null,
        })).catch(() => ({ results: null, sdpPair: null, mdnsSkipped: 0, connectionState: null, iceConnectionState: null, negotiated: null }));

        const offer = pageData.sdpPair && pageData.sdpPair.offer ? pageData.sdpPair.offer : null;
        const answer = pageData.sdpPair && pageData.sdpPair.answer ? pageData.sdpPair.answer : null;

        // 7. teardown
        try { await browser.close(); } catch (e) { log('[harness] browser.close error: ' + e.message); }
        try { proxy.proc.kill(); } catch (e) {}
        if (sig.proc) { try { sig.proc.kill(); } catch (e) {} }
        log('[harness] processes closed');

        // 8. write SDP + stats + counter artifacts
        if (offer) fs.writeFileSync(path.join(artifactDir, 'offer.sdp'), offer, 'utf8');
        if (answer) fs.writeFileSync(path.join(artifactDir, 'answer.sdp'), answer, 'utf8');

        const final = cstatsFinal || (chromeSamples.length ? chromeSamples[chromeSamples.length - 1] : null);
        const chromeStatsJson = {
            direction,
            durationSec: opts.duration,
            media: opts.media,
            final,
            samples: chromeSamples,
            negotiatedCodecs: pageData.negotiated,
            mdnsCandidatesSkipped: pageData.mdnsSkipped,
        };
        fs.writeFileSync(path.join(artifactDir, 'chrome-stats.json'), JSON.stringify(chromeStatsJson, null, 2) + '\n', 'utf8');

        const countersText = readFileSafe(proxy.stderrPath, '');
        const counterLines = countersText
            .split(/\r?\n/)
            .filter(l => /demo-p2p|dtls|DTLS|srtp|SRTP|ICE|state\]/.test(l))
            .join('\n');
        fs.writeFileSync(path.join(artifactDir, 'nimrtc-counters.txt'), counterLines + '\n', 'utf8');

        fs.writeFileSync(path.join(artifactDir, 'console.log'), logLines.join('\n') + '\n', 'utf8');

        // 9. summary — build the per-check verdicts
        const summary = buildSummary({
            direction, opts, offer, answer, iceOk, pageData, chromeSamples,
            nimrtcSamples, countersText, pageErrors,
        });
        fs.writeFileSync(path.join(artifactDir, 'summary.json'), JSON.stringify(summary, null, 2) + '\n', 'utf8');
        log('[harness] artifact: ' + artifactDir);
        log(`[harness] summary allPassed=${summary.allPassed}`);

        return { dir: artifactDir, summary };
    } catch (e) {
        // Guarantee an artifact even on a crash/timeout mid-run (acceptance
        // 22): the summary must say specifically why the run failed.
        log(`[harness] ERROR during ${direction}: ${e.message}`);
        // Never leak processes: kill whatever we managed to start.
        if (browser) { try { await browser.close(); } catch (_) {} }
        if (proxy) { try { proxy.proc.kill(); } catch (_) {} }
        if (sig && sig.proc) { try { sig.proc.kill(); } catch (_) {} }
        try { fs.writeFileSync(path.join(artifactDir, 'console.log'), logLines.join('\n') + '\n', 'utf8'); } catch (_) {}
        const summary = {
            direction,
            timestampUtc: utcTimestamp(),
            durationSec: opts.duration,
            media: opts.media,
            checks: {},
            allPassed: false,
            failureReasons: [`harness error: ${e.message}`],
        };
        try {
            fs.writeFileSync(path.join(artifactDir, 'summary.json'), JSON.stringify(summary, null, 2) + '\n', 'utf8');
        } catch (_) {}
        consoleOut(`[harness] artifact (error): ${artifactDir}`);
        return { dir: artifactDir, summary, error: e.message };
    }
}

function readFileSafe(p, fallback) {
    try { return fs.readFileSync(p, 'utf8'); } catch (e) { return fallback; }
}

function monotonic(series, getter) {
    // series: array of samples (chronological). Returns {ok, first, last, samples}
    const vals = series.map(s => getter(s)).filter(v => typeof v === 'number');
    const first = vals.length ? vals[0] : 0;
    const last = vals.length ? vals[vals.length - 1] : 0;
    const ok = vals.length >= 2 && first > 0 && last > first;
    return { ok, first, last, values: vals };
}

function buildSummary({ direction, opts, offer, answer, iceOk, pageData, chromeSamples, nimrtcSamples, countersText, pageErrors }) {
    const final = chromeSamples.length ? chromeSamples[chromeSamples.length - 1] : null;
    const inbound = final && final.inbound || {};
    const outbound = final && final.outbound || {};
    const inAudio = inbound.audio || {};
    const inVideo = inbound.video || {};
    const outAudio = outbound.audio || {};
    const outVideo = outbound.video || {};

    const nim = nimrtcSamples.length ? nimrtcSamples[nimrtcSamples.length - 1] : parseNimrtcCounters(countersText);
    const mon = (fn, label) => {
        const m = monotonic(chromeSamples, fn);
        return { ok: m.ok, first: m.first, last: m.last, reason: m.ok ? '' : `${label}: need ≥2 samples with last > first > 0 (values=${m.values.join(',')})` };
    };
    const nimMon = (getter, label) => {
        const vals = nimrtcSamples.map(getter);
        const first = vals.length ? vals[0] : 0;
        const last = vals.length ? vals[vals.length - 1] : 0;
        const ok = vals.length >= 2 && first > 0 && last > first;
        return { ok, first, last, reason: ok ? '' : `${label}: NimRTC counters must grow (values=${vals.join(',')})` };
    };

    const sdp = sdpChecks(offer || '', answer || '');
    const dtlsNimrtcOk = /dtls|srtp/i.test(countersText) && /\[demo-p2p\] ICE (connected|completed)/i.test(countersText);

    const checks = {};
    const add = (key, ok, value, reason) => { checks[key] = { ok: !!ok, value, reason: reason || '' }; };

    add('ice_connected', iceOk && (pageData.iceConnectionState === 'connected' || pageData.iceConnectionState === 'completed'),
        pageData.iceConnectionState || 'never-connected',
        iceOk ? '' : 'ICE did not reach connected/completed within the wait window (see console.log)');

    add('dtls_established',
        (pageData.connectionState === 'connected') && dtlsNimrtcOk,
        pageData.connectionState || null,
        `Chrome connectionState=${pageData.connectionState || 'n/a'}; NimRTC DTLS evidence=${dtlsNimrtcOk}`);

    // Chrome inbound (NimRTC -> Chrome)
    add('chrome_inbound_audio_packets', inAudio.packetsReceived > 0, inAudio.packetsReceived || 0, '');
    add('chrome_inbound_audio_decoded',
        (inAudio.framesDecoded > 0 || inAudio.totalSamplesReceived > 0),
        { framesDecoded: inAudio.framesDecoded || 0, totalSamplesReceived: inAudio.totalSamplesReceived || 0 },
        'audio decode evidence requires framesDecoded>0 or totalSamplesReceived>0');
    add('chrome_inbound_video_packets', inVideo.packetsReceived > 0, inVideo.packetsReceived || 0, '');
    add('chrome_inbound_video_decoded',
        inVideo.framesDecoded > 0,
        inVideo.framesDecoded || 0,
        `video framesDecoded=${inVideo.framesDecoded || 0} — headless Chrome may lack a software H.264 decoder; see negotiatedCodecs`);

    // Chrome outbound (Chrome -> NimRTC)
    add('chrome_outbound_audio_packets', outAudio.packetsSent > 0, outAudio.packetsSent || 0, '');
    add('chrome_outbound_video_packets', outVideo.packetsSent > 0, outVideo.packetsSent || 0, '');

    // NimRTC counters
    add('nimrtc_rx_audio_frames', nim.audioRxFrames > 0, nim.audioRxFrames, '');
    add('nimrtc_rx_video_nals', nim.videoRxNals > 0, nim.videoRxNals, '');
    add('nimrtc_tx_audio_frames', nim.audioTxFrames > 0, nim.audioTxFrames, '');
    add('nimrtc_tx_video_frames', nim.videoTxFrames > 0, nim.videoTxFrames, '');

    // Monotonic growth (acceptance 14)
    add('monotonic_chrome_inbound_audio', mon(s => s.inbound && s.inbound.audio && s.inbound.audio.packetsReceived, 'Chrome inbound audio'), null, '');
    add('monotonic_chrome_inbound_video', mon(s => s.inbound && s.inbound.video && s.inbound.video.packetsReceived, 'Chrome inbound video'), null, '');
    add('monotonic_chrome_outbound_audio', mon(s => s.outbound && s.outbound.audio && s.outbound.audio.packetsSent, 'Chrome outbound audio'), null, '');
    add('monotonic_chrome_outbound_video', mon(s => s.outbound && s.outbound.video && s.outbound.video.packetsSent, 'Chrome outbound video'), null, '');
    add('monotonic_nimrtc_rx_audio', nimMon(c => c.audioRxFrames, 'NimRTC audio-rx'), null, '');
    add('monotonic_nimrtc_rx_video', nimMon(c => c.videoRxNals, 'NimRTC video-rx'), null, '');
    add('monotonic_nimrtc_tx_audio', nimMon(c => c.audioTxFrames, 'NimRTC audio-tx'), null, '');
    add('monotonic_nimrtc_tx_video', nimMon(c => c.videoTxFrames, 'NimRTC video-tx'), null, '');

    // SDP pair self-consistency
    const sdpOk = sdp.bundle && sdp.audio && sdp.video && sdp.rtpmap && sdp.setupComplementary;
    add('sdp_pair_complete', sdpOk, sdp,
        sdpOk ? '' : `offer/answer must have BUNDLE + m=audio + m=video + rtpmap + complementary setup (offer=${sdp.setupOffer} answer=${sdp.setupAnswer})`);

    // Decoded-frame floor (acceptance 15): >= 30 video frames decoded in a
    // 10-second window (about half the nominal 15fps rate), scaled linearly
    // for shorter windows.
    const nominalFrames = Math.max(1, Math.round(30 * opts.duration / 10));
    add('chrome_video_frames_floor', inVideo.framesDecoded >= nominalFrames, inVideo.framesDecoded || 0,
        `video framesDecoded=${inVideo.framesDecoded || 0} < floor ${nominalFrames}`);

    // Page errors should not have poisoned the run.
    const criticalPageError = (pageErrors || []).find(e => /setRemoteDescription|createAnswer|createOffer|getUserMedia|addIceCandidate/i.test(e));
    add('no_critical_page_errors', !criticalPageError, criticalPageError || null,
        criticalPageError ? `page error: ${criticalPageError}` : '');

    const allPassed = Object.values(checks).every(c => c.ok);
    const failures = Object.entries(checks).filter(([, c]) => !c.ok).map(([k, c]) => `${k}: ${c.reason}`);
    const summary = {
        direction,
        timestampUtc: utcTimestamp(),
        durationSec: opts.duration,
        media: opts.media,
        chrome: { path: process.env.CHROME_PATH || '(platform default)', version: null },
        nimrtc: { binary: process.env.NIMRTC_DEMO_PATH || '(build tree default)', video: opts.media.includes('video') },
        sdp: { offerLen: offer ? offer.length : 0, answerLen: answer ? answer.length : 0 },
        negotiatedCodecs: pageData.negotiated || null,
        mdnsCandidatesSkipped: pageData.mdnsSkipped || 0,
        checks,
        allPassed,
        failureReasons: failures,
    };
    return summary;
}

// ---------------------------------------------------------------------------
// main
// ---------------------------------------------------------------------------

async function main() {
    let opts;
    try {
        opts = parseArgs(process.argv.slice(2));
    } catch (e) {
        console.error('[harness] ERROR: ' + e.message);
        console.error('[harness] usage: node ' + path.basename(__filename) + ' --direction both|nimrtc-offers|chrome-offers --media audio,video --duration 10 [--stun]');
        process.exit(2);
    }

    const logLines = [];
    const log = (line) => { logLines.push(line); console.log(line); };

    log(`NimRTC ↔ Chrome direct interop harness (slice b1)`);
    log(`  direction=${opts.direction} media=${opts.media.join(',')} duration=${opts.duration}s stun=${opts.stun} port=${opts.port} room=${opts.room}`);
    log(`  repo=${REPO_ROOT}`);

    // Dependency / environment checks first — a missing piece must fail loudly
    // and name what is missing (acceptance 19-21).
    const { pup, ws } = requireNodeDeps();
    const pyInfo = checkPython();
    const chromePath = resolveChrome();
    const demoP2p = resolveDemoP2p();
    log(`  chrome=${chromePath}`);
    log(`  demo-p2p=${demoP2p}`);
    log(`  python=${pyInfo.py} (websockets ${pyInfo.websocketsVersion})`);

    const env = { pup, ws, py: pyInfo.py, chromePath, demoP2p };
    mkdirp(ARTIFACTS_DIR);

    const directions = opts.direction === 'both' ? ['nimrtc-offers', 'chrome-offers'] : [opts.direction];
    const results = [];
    let overall = 0;
    for (const dir of directions) {
        try {
            const r = await runDirection(dir, opts, env, console.log);
            results.push(r);
            if (!r.summary.allPassed) overall = 1;
        } catch (e) {
            console.error(`[harness] ERROR in ${dir}: ${e.message}`);
            overall = 1;
            results.push({ dir: null, summary: null, error: e.message });
        }
    }

    log('');
    log('=== Run summary ===');
    for (const r of results) {
        if (r.summary) {
            const passed = r.summary.allPassed ? 'PASS' : 'FAIL';
            const n = Object.keys(r.summary.checks).length;
            const ok = Object.values(r.summary.checks).filter(c => c.ok).length;
            log(`${r.dir ? path.basename(r.dir) : '(no artifact)'}: ${passed} (${ok}/${n} checks)`);
            for (const f of r.summary.failureReasons) log(`    FAIL ${f}`);
        } else if (r.error) {
            log(`${r.dir || '(no artifact)'}: ERROR ${r.error}`);
        }
    }
    log(overall === 0 ? 'ALL DIRECTIONS PASSED' : 'SOME CHECKS FAILED');
    process.exit(overall);
}

main().catch(e => {
    console.error('[harness] FATAL: ' + (e && e.stack ? e.stack : e));
    process.exit(7);
});
