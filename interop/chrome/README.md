# Chrome ↔ NimRTC direct interop (slice b1)

让一个 **headless Chrome 的 `RTCPeerConnection` 直接连上 NimRTC 的
`demo-p2p`** —— 音频 + 视频、两个 offer 方向，一条命令跑完，每次跑留一份
可复核的 artifact。这是计划 §2 **B1** 的落地：从「NimRTC↔NimRTC」走到
「浏览器直连」的第一步。

```
node tests/wolfssl_dtls/test_nimrtc_chrome.js \
    --direction both        # nimrtc-offers | chrome-offers | both
    --media audio,video
    --duration 10           # 媒体流动的观察窗口（秒）
```

## 前置条件

1. **Chrome / Chromium**。`CHROME_PATH` 环境变量显式指定，否则按平台默认
   路径找（Windows 的 `Program Files`、macOS 的 `/Applications`、Linux 的
   `/usr/bin/google-chrome` 等）。找不到就**带路径清单报错退出**（exit 5）。
2. **Node 依赖**：`puppeteer-core` + `ws`，已装在
   `tests/wolfssl_dtls/node_modules/`（该目录下有 `package.json`，缺了就跑
   `cd tests/wolfssl_dtls && npm install`）。缺依赖时报错并给安装提示
   （exit 3）。
3. **Python 3 + `websockets` 模块**：信令服务器
   （`interop/signaling/signaling_server.py`）与桥接代理
   （`signaling_proxy.py`）依赖它。`pip install websockets`（exit 4）。
4. **已构建的 `demo-p2p`**：`NIMRTC_DEMO_PATH` 显式指定，否则在
   `build/examples/` 下找。构建命令：
   `cmake --build build --config Debug --target demo-p2p`（exit 6）。
   demo-p2p 的视频方向（`--video`）需要 **OpenH264** 后端，否则 Chrome
   收到的 H.264 是合成假流、`framesDecoded` 恒为 0：
   `cmake -S . -B build -DNIMRTC_PLUGINS_OPENH264=ON`。

## 怎么跑

```bash
# 两个方向（nimrtc-offers + chrome-offers），音频 + 视频，10 秒观察窗口
node tests/wolfssl_dtls/test_nimrtc_chrome.js --direction both --media audio,video --duration 10

# 只跑一个方向
node tests/wolfssl_dtls/test_nimrtc_chrome.js --direction chrome-offers --media audio,video --duration 10

# 只跑音频（回归：旧的纯 Opus 用法）
node tests/wolfssl_dtls/test_nimrtc_chrome.js --direction nimrtc-offers --media audio --duration 5
```

无需手工步骤：harness 自己起信令服务器（端口被占就复用）、起桥接代理、
起 headless Chrome、交换 SDP / ICE、采样 stats、判定、落 artifact、按判定
给退出码。

## artifact 在哪

每次跑落一个目录（**UTC 时间戳-方向**）：

```
interop/chrome/artifacts/<UTC 时间戳>-<方向>/
├── offer.sdp            # 实际交换的 offer 原文（含 DTLS 指纹、ICE 凭据）
├── answer.sdp           # 实际交换的 answer 原文
├── chrome-stats.json    # inbound-rtp / outbound-rtp（audio、video）的最终快照 + 采样序列
├── nimrtc-counters.txt  # demo-p2p stderr 的计数行（发送 / 接收 / 解码）
├── console.log          # 页面与 harness 的合并日志（ICE candidate 取舍也在）
└── summary.json         # 每条判定的 bool + 失败原因；退出码的来源
```

`summary.json` 是**判定**的唯一来源：全部 `ok: true` 时退出码为 0；任何一条
失败，退出码非零且 `failureReasons` 写明具体原因。入库的是每个方向**至少
一份代表**（不是每次跑都提交，避免仓库被日志淹没）。

## 常见失败怎么读

| 现象 | 读哪里 | 常见原因 |
|---|---|---|
| exit 5，`Chrome/Chromium was not found` | stderr 的路径清单 | 没装 Chrome，或 `CHROME_PATH` 指错 |
| exit 6，`demo-p2p binary was not found` | stderr 的路径清单 | 没构建，或 `NIMRTC_DEMO_PATH` 指错 |
| exit 3，`missing Node dependency(-ies)` | stderr 的安装提示 | `tests/wolfssl_dtls/node_modules` 缺失 |
| exit 4，`python with the websockets module was not found` | stderr | `pip install websockets` |
| `summary.json` 里 `ice_connected: false` | `console.log` 的 ICE 行 | host 候选没配对（Chrome 不发 loopback）；确认 `--bind 0.0.0.0` |
| `summary.json` 里 `dtls_established: false` | `offer.sdp` / `answer.sdp` 的 `a=setup` 行 | 角色不互补；SDP 里指纹不一致 |
| `chrome_inbound_video_decoded: false`（`framesDecoded=0`） | `chrome-stats.json` 的 `negotiatedCodecs` | demo-p2p 未用 OpenH264 后端（见前置条件 4）；或 Chrome 缺少对应解码器 |
| `mdnsCandidatesSkipped` 非零 | `chrome-stats.json` | 正常：Chrome 发 mDNS（`*.local`）候选，libjuice 解析不了，harness 跳过并计数 |

## 两个方向

| 方向 | Chrome 角色 | NimRTC 角色 | 页面参数 |
|---|---|---|---|
| `nimrtc-offers` | answerer | offerer | 默认 |
| `chrome-offers` | offerer | answerer | `offerer=1` + 代理加 `--answerer` |

两个方向都要求：ICE connected、DTLS 建立、两侧各有音频与视频的收发计数，
且计数在观察窗口内单调增长（至少两次采样，第二次 > 第一次 > 0）。

## 边界（本片不做）

- 不做 simulcast / rid —— 那是 **B2**；SDP 只记录、不改。
- 不做层选择 —— 那是 **B3**。
- 不做 Firefox / Safari —— 计划 §5 B1-1 已决：Chrome only。
- 不做 CI 接线 —— 那是 **B4**；本片只保证 harness 本地可跑、入口可被 CI 调用。
- 只用默认 SRTP profile，不协商 SM4-GCM（浏览器只认 IANA profile）。
