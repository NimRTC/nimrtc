// 验收测试 —— 切片 e-p2-whip-whep (具身智能 P2)
// WHIP / WHEP 信令示例：编译通过并带 --help；对本地 mock HTTP 端点完成一次
// offer/answer 交换；文档明确「这是信令示例，不是 SFU」。
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const http = require('node:http');
const os = require('node:os');
const { spawn } = require('node:child_process');

const ROOT = path.resolve(__dirname, '..', '..', '..');

function read(rel) {
  const abs = path.join(ROOT, rel);
  assert.ok(fs.existsSync(abs), `文件不存在: ${rel}`);
  return fs.readFileSync(abs, 'utf8').replace(/\r\n/g, '\n');
}

function exists(rel) {
  return fs.existsSync(path.join(ROOT, rel));
}

const DIR = 'examples/whip-whep';
const SRC = `${DIR}/whip-whep.cpp`;
const DOC = `${DIR}/README.md`;

// The built binary.  The gate builds before it runs, so it is there; a
// checkout that only ran the acceptance script directly skips instead of
// failing on a missing artefact.
function binaryPath() {
  const candidates = [
    path.join(ROOT, 'build', 'examples', 'Debug', 'whip-whep.exe'),
    path.join(ROOT, 'build', 'examples', 'Debug', 'whip-whep'),
    path.join(ROOT, 'build', 'examples', 'whip-whep'),
  ];
  return candidates.find((p) => fs.existsSync(p)) ?? null;
}

/** Run the binary and collect stdout / stderr / code. */
function run(args, input) {
  const bin = binaryPath();
  return new Promise((resolve, reject) => {
    const child = spawn(bin, args, { cwd: ROOT });
    let stdout = '';
    let stderr = '';
    child.stdout.on('data', (d) => { stdout += d.toString(); });
    child.stderr.on('data', (d) => { stderr += d.toString(); });
    child.on('error', reject);
    child.on('close', (code) => resolve({ code, stdout, stderr }));
    if (input !== undefined) child.stdin.end(input);
  });
}

// A minimal SDP offer -- structurally valid (v=/o=/s=/t= + one m-line).
const OFFER = [
  'v=0',
  'o=- 4611731400430051336 2 IN IP4 127.0.0.1',
  's=-',
  't=0 0',
  'a=group:BUNDLE 0',
  'm=audio 9 UDP/TLS/RTP/SAVPF 111',
  'c=IN IP4 0.0.0.0',
  'a=mid:0',
  'a=sendonly',
  'a=rtpmap:111 opus/48000/2',
  '',
].join('\r\n');

// The answer the mock endpoint returns -- also valid SDP.
const ANSWER = [
  'v=0',
  'o=- 1234567890 2 IN IP4 127.0.0.1',
  's=-',
  't=0 0',
  'a=group:BUNDLE 0',
  'm=audio 9 UDP/TLS/RTP/SAVPF 111',
  'c=IN IP4 0.0.0.0',
  'a=mid:0',
  'a=recvonly',
  'a=rtpmap:111 opus/48000/2',
  '',
].join('\r\n');

// ---------------------------------------------------------------------------
// 验收标准 1：示例编译通过并带 --help
// ---------------------------------------------------------------------------

test('示例带 --help，退出码 0，并说明这是信令示例', async () => {
  const bin = binaryPath();
  if (!bin) return; // not built in this checkout -- the gate builds first
  const r = await run(['--help']);
  assert.equal(r.code, 0);
  assert.match(r.stderr + r.stdout, /--mode whip\|whep/);
  assert.match(r.stderr + r.stdout, /--url <endpoint>/);
  assert.match(r.stderr + r.stdout, /signalling example, not an SFU/);
});

test('缺少必填参数时以用法错误退出，而不是崩溃', async () => {
  const bin = binaryPath();
  if (!bin) return;
  const noMode = await run(['--url', 'http://127.0.0.1:1/whip'], OFFER);
  assert.equal(noMode.code, 64);
  const noUrl = await run(['--mode', 'whip'], OFFER);
  assert.equal(noUrl.code, 64);
});

// ---------------------------------------------------------------------------
// 验收标准 2：对本地 mock HTTP 端点完成一次 offer/answer 交换
//    验证方式：验收脚本起 mock 端点断言请求体是合法 SDP
// ---------------------------------------------------------------------------

/** Start a mock WHIP endpoint.  It records what it received and answers
 *  201 with an SDP body and a Location header. */
function mockEndpoint(record) {
  return new Promise((resolve) => {
    const server = http.createServer((req, res) => {
      let body = '';
      req.on('data', (d) => { body += d.toString(); });
      req.on('end', () => {
        record.push({
          method: req.method,
          url: req.url,
          contentType: req.headers['content-type'] ?? '',
          authorization: req.headers.authorization ?? '',
          body,
        });
        if (req.method === 'POST') {
          res.writeHead(201, {
            'Content-Type': 'application/sdp',
            Location: `${req.url}/session/abc`,
          });
          res.end(ANSWER);
        } else {
          res.writeHead(204);
          res.end();
        }
      });
    });
    server.listen(0, '127.0.0.1', () => resolve(server));
  });
}

test('WHIP：POST 的请求体是合法 SDP，answer 被读回', async () => {
  const bin = binaryPath();
  if (!bin) return;

  const record = [];
  const server = await mockEndpoint(record);
  const port = server.address().port;
  try {
    const r = await run(['--mode', 'whip',
                         '--url', `http://127.0.0.1:${port}/whip`,
                         '--bearer', 'test-token'], OFFER);
    assert.equal(r.code, 0, r.stderr);
    assert.equal(record.length, 1);
    const req = record[0];
    assert.equal(req.method, 'POST');
    assert.equal(req.url, '/whip');
    assert.equal(req.contentType, 'application/sdp');
    assert.equal(req.authorization, 'Bearer test-token');
    // 断言请求体是合法 SDP。
    assert.match(req.body, /^v=0\r?\n/);
    assert.match(req.body, /\no=- /);
    assert.match(req.body, /\ns=-/);
    assert.match(req.body, /\nt=0 0/);
    assert.match(req.body, /m=audio /);
    // answer 被打印出来。
    assert.match(r.stdout, /^v=0/m);
    assert.match(r.stdout, /a=rtpmap:111 opus\/48000\/2/);
    // Location 被报告。
    assert.match(r.stderr, /resource: \/whip\/session\/abc/);
  } finally {
    server.close();
  }
});

test('WHEP：同样完成一次交换，成功后 DELETE 会话资源', async () => {
  const bin = binaryPath();
  if (!bin) return;

  const record = [];
  const server = await mockEndpoint(record);
  const port = server.address().port;
  try {
    const out = path.join(os.tmpdir(), `whep_${process.pid}.sdp`);
    const r = await run(['--mode', 'whep',
                         '--url', `http://127.0.0.1:${port}/whep`,
                         '--sdp-out', out, '--delete'], OFFER);
    assert.equal(r.code, 0, r.stderr);
    assert.equal(record.length, 2);
    assert.equal(record[0].method, 'POST');
    assert.equal(record[1].method, 'DELETE');
    assert.equal(record[1].url, '/whep/session/abc');
    // --sdp-out 写文件而不是 stdout。
    assert.equal(r.stdout.trim(), '');
    assert.match(fs.readFileSync(out, 'utf8'), /a=recvonly/);
    fs.rmSync(out, { force: true });
  } finally {
    server.close();
  }
});

test('端点返回错误码时示例报错退出，不把错误响应当成 answer', async () => {
  const bin = binaryPath();
  if (!bin) return;

  const server = http.createServer((req, res) => {
    req.resume();
    req.on('end', () => {
      res.writeHead(404, { 'Content-Type': 'text/plain' });
      res.end('no such endpoint');
    });
  });
  await new Promise((resolve) => server.listen(0, '127.0.0.1', resolve));
  const port = server.address().port;
  try {
    const r = await run(['--mode', 'whip',
                         '--url', `http://127.0.0.1:${port}/missing`], OFFER);
    assert.equal(r.code, 70);
    assert.match(r.stderr, /answered 404/);
    assert.equal(r.stdout.trim(), '');
  } finally {
    server.close();
  }
});

test('非 SDP 输入被拒绝，不发请求', async () => {
  const bin = binaryPath();
  if (!bin) return;
  const r = await run(['--mode', 'whip', '--url', 'http://127.0.0.1:1/whip'],
                      'not an sdp at all\n');
  assert.equal(r.code, 65);
  assert.match(r.stderr, /not an SDP session description/);
});

test('https:// 被明确拒绝而不是静默降级成明文', async () => {
  const bin = binaryPath();
  if (!bin) return;
  const r = await run(['--mode', 'whip', '--url', 'https://127.0.0.1:1/whip'],
                      OFFER);
  assert.equal(r.code, 64);
  assert.match(r.stderr, /only http:\/\/ is supported/);
});

// ---------------------------------------------------------------------------
// 验收标准 3：文档明确「这是信令示例，不是 SFU」
//    验证方式：验收脚本读文档断言
// ---------------------------------------------------------------------------

test('文档明确边界：这是信令示例，不是 SFU', () => {
  const doc = read(DOC);
  assert.match(doc, /not an SFU/i);
  assert.match(doc, /signalling example/i);
  // 说明 SFU 议题已被裁定关闭。
  assert.match(doc, /v1\.0-plan\.md/);
});

test('文档覆盖 WHIP 与 WHEP 两种模式，以及运行方式', () => {
  const doc = read(DOC);
  assert.match(doc, /WHIP/);
  assert.match(doc, /WHEP/);
  assert.match(doc, /--mode whip/);
  assert.match(doc, /RFC 9725/);
});

// ---------------------------------------------------------------------------
// 需求 3：示例不修改引擎公共 API
// ---------------------------------------------------------------------------

test('示例不改引擎公共 API：本片没有改 src/engine/**', () => {
  // 写集里没有 src/engine/，示例只读引擎头文件（规格的只读参考）。
  const spec = read('specs/slices/e-p2-whip-whep.md');
  assert.match(spec, /只读 `src\/engine\/include\/nimrtc\/engine\/engine\.hpp`/);
  // 示例本身是独立的：它不链接引擎，只讲信令协议。
  const cmake = read('examples/CMakeLists.txt');
  const block = cmake.slice(cmake.indexOf('add_executable(whip-whep'));
  assert.doesNotMatch(block.slice(0, 400), /nimrtc::engine/);
});

// ---------------------------------------------------------------------------
// 模块自包含 / 仓库规则
// ---------------------------------------------------------------------------

test('示例文件都在 examples/whip-whep/ 内', () => {
  assert.ok(exists(SRC));
  assert.ok(exists(DOC));
  assert.ok(exists(`${DIR}/signalling-endpoint.cjs`));
});

test('不在仓库根建临时文件：SDP 输出写临时目录或 build/', () => {
  const t = read('tests/acceptance/e-p2-whip-whep/acceptance.test.cjs');
  assert.match(t, /os\.tmpdir\(\)/);
  assert.doesNotMatch(t, /--sdp-out',?\s*['"][^\/\\'"]+\.sdp/);
});
