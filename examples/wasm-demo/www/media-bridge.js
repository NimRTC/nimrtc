/**
 * @file examples/wasm-demo/www/media-bridge.js
 * @brief getUserMedia → WebTransport media bridge for the interactive demo.
 *
 * The page half of slice v1-4-3 (WP-1): it captures the microphone and the
 * camera with `getUserMedia`, pumps audio PCM and video frames into an
 * **existing** browser WebTransport session (RFC 9298 — the same session
 * interface the wasm leg `wasm_wt_client_e2e` connects with, see
 * `tests/wasm/wt_client_shell.html` + `wt_browser_client.cpp`), and renders
 * the echoed media back into `<video>` / `<audio>` / canvas sinks.  No new
 * transport is built here: media rides `WebTransport` datagrams (audio) and
 * a `WebTransport` bidirectional stream (video) to the native
 * `examples/demo-wtserver` echo server.
 *
 * Media format (so the echo leg is self-describing):
 *   - audio datagram : [0x41 'A'] [seq: u32 BE] [pcm: Int16LE, 10 ms]
 *   - video stream   : [len: u32 BE][0x56 'V'][seq: u32 BE][jpeg bytes]
 *
 * Honest legs: when `getUserMedia` is denied / absent (no camera or mic, or
 * headless without `--use-fake-device-for-media-stream`) the demo reports a
 * *skipped* leg with the reason and the counters stay 0; when the WebTransport
 * session cannot be opened (demo-wtserver not running) it reports a skipped
 * leg as well.  Only a connected devices→transport→echo→sink round trip
 * increments the counters, so ">0" always means a real loop.
 *
 * The engine-facing seams named in the slice design ("帧回调喂引擎") are
 * `config.onEngineAudioPcm` / `config.onEngineVideoFrame`: by default they
 * feed the WebTransport session below; plugging them into the wasm engine's
 * own PCM / frame callbacks is the follow-on engine-in-page integration.
 */

'use strict';

(function (global) {
  const PCM_TAG = 0x41;          // 'A'
  const VFRM_TAG = 0x56;         // 'V'
  const CHUNK_FRAMES = 480;      // 10 ms @ 48 kHz
  const VIDEO_INTERVAL_MS = 100; // ~10 fps for the demo canvas sampler
  const VIDEO_W = 320;
  const VIDEO_H = 240;
  const MAX_AUDIO_INFLIGHT = 12;
  const MAX_VIDEO_INFLIGHT = 4;
  const MAX_VIDEO_FRAME = 1 << 20; // sanity bound for the stream frame length

  // In-script AudioWorklet pump: the slice design converges the
  // AudioWorklet/ScriptProcessor choice into one script (no separate module
  // file), so the processor is shipped as a Blob-URL module.
  const WORKLET_SOURCE =
    "'use strict';\n" +
    'class NimRtcPcmPump extends AudioWorkletProcessor {\n' +
    '  constructor() { super(); this.acc = []; this.accLen = 0; }\n' +
    '  process(inputs) {\n' +
    '    const ch = inputs[0] && inputs[0][0];\n' +
    '    if (ch) {\n' +
    '      for (let i = 0; i < ch.length; i++) {\n' +
    '        let s = ch[i]; if (s > 1) s = 1; else if (s < -1) s = -1;\n' +
    '        this.acc.push(s < 0 ? s * 0x8000 : s * 0x7fff);\n' +
    '        this.accLen++;\n' +
    '      }\n' +
    '    }\n' +
    '    while (this.accLen >= ' + CHUNK_FRAMES + ') {\n' +
    '      const out = new Int16Array(' + CHUNK_FRAMES + ');\n' +
    '      for (let i = 0; i < ' + CHUNK_FRAMES + '; i++) out[i] = this.acc[i];\n' +
    '      this.acc.splice(0, ' + CHUNK_FRAMES + ');\n' +
    '      this.accLen -= ' + CHUNK_FRAMES + ';\n' +
    '      this.port.postMessage({ pcm: out.buffer }, [out.buffer]);\n' +
    '    }\n' +
    '    return true;\n' +
    '  }\n' +
    '}\n' +
    "registerProcessor('nimrtc-pcm-pump', NimRtcPcmPump);\n";

  // ---- State -----------------------------------------------------------------

  const state = {
    running: false,
    skipped: false,
    leg: 'idle',                 // 'idle' | 'devices' | 'no-devices'
    wtUrl: 'https://localhost:9443/webtransport',
    stream: null,
    wt: null,
    wtWritable: null,            // datagram writer
    streamWriter: null,          // bidi-stream writer (video)
    streamReadable: null,        // bidi-stream reader (echoed video)
    audioCtx: null,
    audioWorkletNode: null,
    audioSinkNext: 0,
    previewVideo: null,
    echoCanvas: null,
    echoCtx: null,
    videoCanvas: null,           // offscreen sampler canvas
    videoCtx: null,
    audioInFlight: 0,
    videoInFlight: 0,
    lastVideoSend: 0,
    audioSeq: 0,
    videoSeq: 0,
    counts: {
      audioFramesSent: 0,
      videoFramesSent: 0,
      datagramsRecv: 0,
      audioFramesRecv: 0,
      videoFramesRecv: 0,
      framesDropped: 0,
    },
    els: {},
    onEngineAudioPcm: null,      // engine seam (see header comment)
    onEngineVideoFrame: null,
    rafId: 0,
  };

  // ---- DOM helpers -----------------------------------------------------------

  function resolveElements(config) {
    const els = {};
    els.status = document.getElementById('wt-status');
    els.video = config.videoEl || document.getElementById('wt-local-video');
    els.audio = config.audioEl || document.getElementById('wt-local-audio');
    els.echoCanvas = config.echoCanvas || document.getElementById('wt-video-echo');
    els.startBtn = config.startBtn || document.getElementById('wt-start');
    els.stopBtn = config.stopBtn || document.getElementById('wt-stop');
    els.counts = {
      sentAudio: document.getElementById('wt-sent-audio'),
      sentVideo: document.getElementById('wt-sent-video'),
      recvAudio: document.getElementById('wt-recv-audio'),
      recvVideo: document.getElementById('wt-recv-video'),
      drops: document.getElementById('wt-drops'),
      audioState: document.getElementById('wt-audio-state'),
      videoState: document.getElementById('wt-video-state'),
    };
    return els;
  }

  function setStatus(text) {
    if (state.els.status) state.els.status.textContent = text;
  }

  function setCount(name, value) {
    const el = state.els.counts[name];
    if (el) el.textContent = String(value);
  }

  function render() {
    const c = state.counts;
    setCount('sentAudio', c.audioFramesSent);
    setCount('sentVideo', c.videoFramesSent);
    setCount('recvAudio', c.audioFramesRecv);
    setCount('recvVideo', c.videoFramesRecv);
    setCount('drops', c.framesDropped);
    if (state.stream) {
      const a = state.stream.getAudioTracks()[0];
      const v = state.stream.getVideoTracks()[0];
      setCount('audioState', a ? a.readyState + (a.muted ? ' (muted)' : '') : 'none');
      setCount('videoState', v ? v.readyState + (v.muted ? ' (muted)' : '') : 'none');
    }
  }

  // ---- Send path (default engine seam → WebTransport session) ---------------

  function frameAudio(pcm, seq) {
    const buf = new Uint8Array(1 + 4 + pcm.length * 2);
    buf[0] = PCM_TAG;
    buf[1] = (seq >>> 24) & 0xff;
    buf[2] = (seq >>> 16) & 0xff;
    buf[3] = (seq >>> 8) & 0xff;
    buf[4] = seq & 0xff;
    for (let i = 0; i < pcm.length; i++) {
      const v = pcm[i] & 0xffff;
      buf[5 + i * 2] = v & 0xff;
      buf[6 + i * 2] = (v >>> 8) & 0xff;
    }
    return buf;
  }

  async function sendAudioPcm(pcm) {
    if (!state.wtWritable || !state.running) return;
    if (state.audioInFlight >= MAX_AUDIO_INFLIGHT) {
      state.counts.framesDropped++;
      render();
      return;
    }
    if (state.onEngineAudioPcm) {
      state.onEngineAudioPcm(pcm); // engine seam (custom sink)
      return;
    }
    const seq = state.audioSeq++;
    state.audioInFlight++;
    try {
      await state.wtWritable.write(frameAudio(pcm, seq));
      state.counts.audioFramesSent++;
    } catch (_) {
      state.counts.framesDropped++;
    } finally {
      state.audioInFlight--;
      render();
    }
  }

  async function sendVideoFrame(blob) {
    if (!state.streamWriter || !state.running) return;
    if (state.videoInFlight >= MAX_VIDEO_INFLIGHT) {
      state.counts.framesDropped++;
      render();
      return;
    }
    const bytes = new Uint8Array(await blob.arrayBuffer());
    if (state.onEngineVideoFrame) {
      state.onEngineVideoFrame(bytes); // engine seam (custom sink)
      return;
    }
    const seq = state.videoSeq++;
    const len = 1 + 4 + bytes.length;
    const frame = new Uint8Array(4 + len);
    frame[0] = (len >>> 24) & 0xff;
    frame[1] = (len >>> 16) & 0xff;
    frame[2] = (len >>> 8) & 0xff;
    frame[3] = len & 0xff;
    frame[4] = VFRM_TAG;
    frame[5] = (seq >>> 24) & 0xff;
    frame[6] = (seq >>> 16) & 0xff;
    frame[7] = (seq >>> 8) & 0xff;
    frame[8] = seq & 0xff;
    frame.set(bytes, 9);
    state.videoInFlight++;
    try {
      await state.streamWriter.write(frame);
      state.counts.videoFramesSent++;
    } catch (_) {
      state.counts.framesDropped++;
    } finally {
      state.videoInFlight--;
      render();
    }
  }

  // ---- Receive path (echoed media → audio/video sinks) ----------------------

  function playPcm(pcm) {
    if (!state.audioCtx || !pcm.length) return;
    const ctx = state.audioCtx;
    const now = ctx.currentTime;
    if (state.audioSinkNext < now + 0.05) state.audioSinkNext = now + 0.05;
    const ab = ctx.createBuffer(1, pcm.length, ctx.sampleRate);
    const data = ab.getChannelData(0);
    for (let i = 0; i < pcm.length; i++) data[i] = pcm[i] / 32768;
    const src = ctx.createBufferSource();
    src.buffer = ab;
    src.connect(ctx.destination);
    src.start(state.audioSinkNext);
    state.audioSinkNext += pcm.length / ctx.sampleRate;
  }

  async function drawJpeg(bytes) {
    if (!state.echoCtx || !bytes.length) return;
    try {
      const bitmap = await createImageBitmap(
        new Blob([bytes], { type: 'image/jpeg' }));
      state.echoCtx.drawImage(bitmap, 0, 0,
        state.echoCanvas.width, state.echoCanvas.height);
      bitmap.close();
      state.counts.videoFramesRecv++;
    } catch (_) {
      state.counts.framesDropped++;
    }
    render();
  }

  async function recvDatagrams() {
    const reader = state.wt.datagrams.readable.getReader();
    let errs = 0;
    while (state.running) {
      let value, done;
      try {
        ({ value, done } = await reader.read());
      } catch (err) {
        // A transient read error must not silently kill the receive path:
        // back off briefly and retry, unless the run is over.
        if (!state.running) break;
        if (++errs > 3) break;
        await new Promise(function (r) { setTimeout(r, 100); });
        continue;
      }
      if (done) break;
      if (!value) continue;
      if (value.length < 5 || value[0] !== PCM_TAG) continue;
      state.counts.datagramsRecv++;
      const n = (value.byteLength - 5) >> 1;
      if (n <= 0) continue;
      // The PCM payload starts at byte 5 — an odd offset, which Int16Array
      // cannot view directly.  Copy the payload into an aligned buffer.
      const pcmBytes = value.slice(5, 5 + n * 2);
      const pcm = new Int16Array(pcmBytes.buffer, 0, n);
      state.counts.audioFramesRecv++;
      playPcm(pcm);
      render();
    }
  }

  async function recvStream() {
    const reader = state.streamReadable.getReader();
    let acc = new Uint8Array(0);
    let errs = 0;
    while (state.running) {
      let value, done;
      try {
        ({ value, done } = await reader.read());
      } catch (err) {
        if (!state.running) break;
        if (++errs > 3) break;
        await new Promise(function (r) { setTimeout(r, 100); });
        continue;
      }
      if (done) break;
      if (!value || !value.length) continue;
      const next = new Uint8Array(acc.length + value.length);
      next.set(acc, 0);
      next.set(value, acc.length);
      acc = next;
      // Parse length-prefixed video frames.  The stream may also carry
      // small non-frame chunks (the echo leg is verbatim), so resync by
      // scanning for a valid [len][VFRM_TAG] frame instead of trusting the
      // first four bytes unconditionally.
      while (acc.length >= 5) {
        const len = (acc[0] << 24) | (acc[1] << 16) | (acc[2] << 8) | acc[3];
        if (len >= 5 && len <= MAX_VIDEO_FRAME &&
            acc.length >= 4 + len && acc[4] === VFRM_TAG) {
          const frame = acc.subarray(4, 4 + len);
          drawJpeg(frame.subarray(5)); // fire-and-forget sink
          acc = acc.subarray(4 + len);
        } else {
          acc = acc.subarray(1); // resync: drop one byte
        }
      }
    }
  }

  // ---- Capture loops ----------------------------------------------------------

  function videoLoop() {
    if (!state.running) return;
    const now = performance.now();
    if (now - state.lastVideoSend >= VIDEO_INTERVAL_MS) {
      state.lastVideoSend = now;
      const w = state.videoCanvas.width;
      const h = state.videoCanvas.height;
      try {
        state.videoCtx.drawImage(state.previewVideo, 0, 0, w, h);
        state.videoCanvas.toBlob(function (blob) {
          if (blob && state.running) sendVideoFrame(blob);
        }, 'image/jpeg', 0.55);
      } catch (_) {
        /* frame skipped */
      }
    }
    state.rafId = requestAnimationFrame(videoLoop);
  }

  // ---- Lifecycle ---------------------------------------------------------------

  function describeError(err) {
    if (!err) return 'getUserMedia rejected';
    const name = err.name || 'Error';
    if (name === 'NotFoundError' || name === 'OverconstrainedError') {
      return 'no capture device (' + name + ')';
    }
    if (name === 'NotAllowedError' || name === 'PermissionDeniedError') {
      return 'permission denied (' + name + ')';
    }
    if (name === 'NotReadableError') {
      return 'capture device busy (' + name + ')';
    }
    return name + (err.message ? ': ' + err.message : '');
  }

  function stopTracks() {
    if (state.stream) {
      state.stream.getTracks().forEach(function (t) { t.stop(); });
      state.stream = null;
    }
    if (state.previewVideo) state.previewVideo.srcObject = null;
    if (state.els.audio) state.els.audio.srcObject = null;
  }

  function closeTransport() {
    if (state.wt) {
      try { state.wt.close(); } catch (_) { /* already closed */ }
      state.wt = null;
      state.wtWritable = null;
      state.streamWriter = null;
      state.streamReadable = null;
    }
  }

  async function start(config) {
    if (state.running) return;
    const opts = config || {};
    state.els = resolveElements(opts);
    state.wtUrl = opts.wtUrl || state.wtUrl;
    state.onEngineAudioPcm = opts.onEngineAudioPcm || null;
    state.onEngineVideoFrame = opts.onEngineVideoFrame || null;
    state.running = true;
    state.skipped = false;
    state.leg = 'idle';
    state.audioSinkNext = 0;
    state.counts = {
      audioFramesSent: 0, videoFramesSent: 0, datagramsRecv: 0,
      audioFramesRecv: 0, videoFramesRecv: 0, framesDropped: 0,
    };
    if (state.els.startBtn) state.els.startBtn.disabled = true;
    if (state.els.stopBtn) state.els.stopBtn.disabled = false;

    if (!window.isSecureContext) {
      return fail('skipped — page is not in a secure context ' +
        '(getUserMedia + WebTransport need https or localhost)');
    }
    if (!navigator.mediaDevices || !navigator.mediaDevices.getUserMedia) {
      return fail('skipped — this browser has no mediaDevices.getUserMedia');
    }
    if (typeof WebTransport === 'undefined') {
      return fail('skipped — this browser has no WebTransport session API');
    }

    // Unlock the AudioContext in the click gesture, before any await: Chrome's
    // autoplay policy otherwise silences the echo sink.
    try {
      const ctx = new AudioContext();
      state.audioCtx = ctx;
      await ctx.resume();
    } catch (err) {
      return fail('skipped — AudioContext unavailable: ' + describeError(err));
    }

    // Leg 1: capture.  getUserMedia missing/denied → the honest no-devices leg.
    setStatus('requesting getUserMedia({ audio, video }) …');
    let stream;
    try {
      stream = await navigator.mediaDevices.getUserMedia({
        audio: true, video: true });
    } catch (err) {
      state.leg = 'no-devices';
      return fail('skipped — ' + describeError(err) +
        ' (leg without devices: counters stay 0)');
    }
    if (!state.running) {        // user hit Stop during the permission prompt
      stream.getTracks().forEach(function (t) { t.stop(); });
      return;
    }
    state.stream = stream;
    state.leg = 'devices';

    // Local preview sinks: the echoed media mirrors these.
    if (state.els.video) {
      state.els.video.srcObject = stream;
      state.els.video.muted = true;
      state.els.video.playsInline = true;
    }
    if (state.els.audio) {
      state.els.audio.srcObject = stream;
      state.els.audio.muted = true;
    }

    // Offscreen sampler canvas + echo canvas context.
    state.videoCanvas = document.createElement('canvas');
    state.videoCanvas.width = VIDEO_W;
    state.videoCanvas.height = VIDEO_H;
    state.videoCtx = state.videoCanvas.getContext('2d');
    state.previewVideo = state.els.video;
    if (state.els.echoCanvas) {
      state.echoCanvas = state.els.echoCanvas;
      if (!state.echoCanvas.width) state.echoCanvas.width = VIDEO_W;
      if (!state.echoCanvas.height) state.echoCanvas.height = VIDEO_H;
      state.echoCtx = state.echoCanvas.getContext('2d');
    }

    // Audio pump: the unlocked AudioContext + in-script AudioWorklet → PCM
    // datagrams.  Re-resume: a context with no nodes may have idle-suspended
    // while the permission prompt was up.
    try {
      const ctx = state.audioCtx;
      await ctx.resume();
      await ctx.audioWorklet.addModule(
        URL.createObjectURL(
          new Blob([WORKLET_SOURCE], { type: 'application/javascript' })));
      const node = new AudioWorkletNode(ctx, 'nimrtc-pcm-pump');
      node.port.onmessage = function (e) {
        sendAudioPcm(new Int16Array(e.data.pcm));
      };
      const mic = ctx.createMediaStreamSource(stream);
      mic.connect(node);
      // Keep the graph live without routing the mic to the speakers: the
      // worklet is a sink, so tie it to the destination through a 0-gain.
      const zero = ctx.createGain();
      zero.gain.value = 0;
      node.connect(zero);
      zero.connect(ctx.destination);
      state.audioWorkletNode = node;
    } catch (err) {
      return fail('skipped — audio pump failed: ' + describeError(err));
    }

    // Leg 2: transport.  No session → the honest no-session skipped leg.
    setStatus('connecting WebTransport session → ' + state.wtUrl + ' …');
    try {
      const wt = new WebTransport(state.wtUrl);
      state.wt = wt;
      await wt.ready;
      if (!state.running) {      // user hit Stop while the session connected
        try { wt.close(); } catch (_) { /* noop */ }
        return;
      }
      state.wtWritable = wt.datagrams.writable.getWriter();
      const stream_ = await wt.createBidirectionalStream();
      state.streamWriter = stream_.writable.getWriter();
      state.streamReadable = stream_.readable;
    } catch (err) {
      if (!state.running) return; // user stopped during connect
      return fail('skipped — WebTransport session failed: ' +
        describeError(err) + ' (is demo-wtserver running?)');
    }

    setStatus('running — media round trip over WebTransport ' +
      '(audio datagrams + video stream), echo rendered back');
    recvDatagrams();
    recvStream();
    state.lastVideoSend = performance.now();
    state.rafId = requestAnimationFrame(videoLoop);
    render();
  }

  function fail(status) {
    state.running = false;
    state.skipped = true;
    if (state.els.status) state.els.status.textContent = status;
    stopTracks();
    closeTransport();
    if (state.audioCtx) {
      try { state.audioCtx.close(); } catch (_) { /* noop */ }
      state.audioCtx = null;
    }
    if (state.els.startBtn) state.els.startBtn.disabled = false;
    if (state.els.stopBtn) state.els.stopBtn.disabled = true;
    render();
  }

  function stop() {
    if (!state.running && !state.skipped) return;
    state.running = false;
    cancelAnimationFrame(state.rafId);
    stopTracks();
    closeTransport();
    if (state.audioCtx) {
      try { state.audioCtx.close(); } catch (_) { /* noop */ }
      state.audioCtx = null;
    }
    state.audioWorkletNode = null;
    if (state.els.startBtn) state.els.startBtn.disabled = false;
    if (state.els.stopBtn) state.els.stopBtn.disabled = true;
    setStatus('stopped');
    render();
  }

  function getCounts() {
    return Object.assign({ leg: state.leg, skipped: state.skipped,
      running: state.running }, state.counts);
  }

  global.NimRTCMediaBridge = { start: start, stop: stop, getCounts: getCounts };
})(window);
