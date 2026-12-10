# Slice: b1-chrome-direct-interop

## Summary

**让一个 Chrome 的 `RTCPeerConnection` 直接连上 NimRTC —— 音频 + 视频，两个 offer 方向，一条命令，每次跑留证据。**

树里已经有一条 ad hoc 的 Chrome 互通脚本（`tests/wolfssl_dtls/test_nimrtc_chrome.js`
+ `interop/chrome/test_chrome_opus.html`），但它只覆盖 Opus 音频，路径全是硬编码的
Windows 绝对路径，不起信令服务，没有视频，不落 artifact，Chrome 缺了也不明确失败。
本片把它扩成一条**可重复、可复核**的互操作腿，并把「Chrome ↔ NimRTC」从一句口号
变成一份可以翻开看的证据。

对应 `docs/plan/v1.4x-svc-send-and-gm-interop-plan.md` §2 的 **B1**、§4 的 B1 行、
§9 的 **M7**。计划 §5 **B1-1** 已决：本片**只做 Chrome**（Firefox / Safari 是后续）。
这是计划从「NimRTC↔NimRTC」走到「浏览器直连」的**第一步**：
B2（Chrome 的 simulcast 方言）、B3（层选择）、B4（harness 进 CI）都建立在
「先能连上」之上。

## 目标

**Chrome 的 `RTCPeerConnection` 与 NimRTC 直接互通，两个方向都要证明，音频和视频都要走通。**

具体地：

1. **两个 offer 方向都成立**：
   - **NimRTC offers / Chrome answers**（现有脚本的默认方向，`demo-p2p` 是 offerer）。
   - **Chrome offers / NimRTC answers**（现有的 `offerer=1` 页面参数 + `demo-p2p --answerer`）。
2. **音频 + 视频双向流动**：Chrome → NimRTC 与 NimRTC → Chrome 各有非零的
   sent / received 计数，Chrome 侧有解码帧，NimRTC 侧也有解码/收到的帧。
3. **可重复的 harness**：puppeteer-core 驱动 headless Chrome，一条命令跑完，
   不需要手工点击、手工起服务、手工拷 SDP。
4. **每次跑留一份 artifact**：SDP pair、两侧 stats、控制台日志、判定摘要，
   落盘并可入库，事后能复核而不用重跑。

## 背景

### 现状核实（写规格时的树状态）

- **SDP 层已经能读 Chrome 形状的 offer**：只读 `src/modules/sdp/tests/test_sdp.cpp`
  解析含 `a=group:BUNDLE`、`a=setup:actpass`、`a=rtcp-mux`、
  `a=extmap-allow-mixed`、`mid`、`rtpmap` / `fmtp` 的 offer。本片**依赖**这条能力，
  但**不改** `src/modules/sdp/`（那是 **B2** 的方言层）。
- **现有 harness 是 ad hoc 脚本，不是 item**：
  `tests/wolfssl_dtls/test_nimrtc_chrome.js` 用 puppeteer-core 起 headless Chrome，
  打开 `interop/chrome/test_chrome_opus.html`，通过
  `interop/signaling/signaling_server.py`（WebSocket，房间 `interop`）与
  `interop/signaling/signaling_proxy.py`（桥接 `demo-p2p` 的 stdin/stdout）交换 SDP / ICE。
  它已经支持：
  - 音频**双向**：`sendAudio=1` 时页面用假麦克风发 Opus，并轮询 `outbound-rtp`；
  - Chrome **主动 offer**：`offerer=1`；
  - 读取 `window._interopResults` 做判定。
- **它的缺口（本片要补的）**：
  - 只有音频，没有视频（`demo-p2p --video` 的合成 H.264 和 Chrome 的假摄像头都没接）；
  - 路径硬编码（`CHROME_PATH` / `DEMO_PATH` / `HTML_PATH` / `PROXY_LOG` 全是绝对路径）；
  - 不起信令服务（要求人先跑 `signaling_server.py`）；
  - 不落 artifact（只往 stdout 打日志，`build/nimrtc_chrome_proxy.log` 还是根目录卫生规则禁止的位置）；
  - Chrome 不存在时是 puppeteer 的原始异常，不是「说清楚缺了什么」的失败；
  - 判定只看 `iceConnected && sdpOfferSeen && sdpAnswerSent`，不看两侧媒体计数。
- **`demo-p2p` 有合成视频源**：`--video` 打开 640x480@15fps 的合成 H.264
  （只读 `demo-p2p.cpp` 用法行、`cfg.video_source_name = "memory"`），这是本片
  NimRTC → Chrome 视频方向的现成输入。
- **计划的态度变了**：浏览器互通在 v1.2 被砍、v1.4 §8 写的是「产品是 NimRTC↔NimRTC」，
  现在 owner 把它放回范围（计划 §0 与 §5 B1-1）。

### 与其它片的边界

- **B2** 拥有 `src/modules/sdp/` 的 Chrome 方言（`a=rid` 参数、`~` 暂停标记、
  answer 的 `recv` 方向）—— 本片**不写** SDP 源码，只**记录**实际交换的 SDP。
- **B3** 拥有层选择 —— 本片只证明「能连、能出媒体」，不请求特定 rid。
- **B4** 拥有 CI 接线（`.github/**`）—— 本片只保证 harness **本地可跑**，
  并留好被 CI 调用的入口。
- **G3 / ADR-081 / ADR-082**：浏览器只接受 IANA 的 SRTP profile，
  本片**永远**使用默认 SRTP profile，**不**协商 SM4-GCM。

## 范围

- interop/chrome/**
  - `interop/chrome/test_chrome_opus.html`（保留 Opus 路径，扩成音频 + 视频）
  - 新增的 harness 辅助脚本 / 页面（如果扩旧脚本会把它弄坏，就另起一个）
  - `interop/chrome/README.md`（怎么跑、前置条件、artifact 在哪）
  - `interop/chrome/artifacts/**`（每次跑的落盘证据；每个方向至少入库一份代表）
- tests/wolfssl_dtls/test_nimrtc_chrome.js（扩；或另起同名目录下的新脚本，旧的保持可跑）
- interop/signaling/**（信令 shim：房间 / 方向参数，如果需要）
- examples/demo-p2p/demo-p2p.cpp（例外授权：仅修复视频发送门控顺序与视频接收 SSRC 绑定两处缺陷）
- CHANGELOG.md
- specs/slices/b1-chrome-direct-interop.md（本文件）

> **只读** `src/modules/sdp/**` —— Chrome 方言是 B2 的活；本片只把真实 SDP 抓下来。
> **只读** `.github/**` —— CI 接线是 B4 的活。
> **只读** `tests/acceptance/**`。
> **只读** `interop/signaling/signaling_server.py`、`signaling_proxy.py`
> 的既有行为 —— 本片只按需要加参数，不改它们的既有语义。
>
> **例外授权（2026-12-10，编排者批准）**：`examples/demo-p2p/demo-p2p.cpp` 可写，
> 仅限修复视频发送门控顺序（`video_fps` 须在 `engine.open()` 成功后赋值）与
> 视频接收 SSRC 绑定两处缺陷；不得改动该文件其它既有语义。`examples/demo-p2p/**`
> 其余文件仍只读。

## 设计

### 一、harness 的形状

一条命令，两个方向可选：

```
node tests/wolfssl_dtls/test_nimrtc_chrome.js \
    --direction both        # nimrtc-offers | chrome-offers | both
    --media audio,video
    --duration 10           # 媒体流动的观察窗口（秒）
```

一次跑内部做的事：

1. 找到 Chrome（`CHROME_PATH` 环境变量 → 平台默认路径），**找不到就带路径报错退出**。
2. 找到 `demo-p2p`（`NIMRTC_DEMO_PATH` → `build/examples/...`），找不到同样报错。
3. 起 `signaling_server.py`（若端口已被占用，就复用并在日志里写明）与
   `signaling_proxy.py`，把 `demo-p2p --signaling-proxy [--answerer] [--video]` 接上。
4. 起 headless Chrome（puppeteer-core），打开页面，按方向决定谁 offer。
5. ICE + DTLS 通了以后，让媒体流动 `--duration` 秒，期间按固定间隔采样两侧 stats。
6. 关掉全部进程，写 artifact，按判定给退出码。

Chrome 的启动参数至少包括：
`--no-sandbox --use-fake-ui-for-media-stream --use-fake-device-for-media-stream
--autoplay-policy=no-user-gesture-required`（headless 里没有用户手势，也没有真设备）。

### 二、两个方向的判定

| 方向 | Chrome 角色 | NimRTC 角色 | 页面参数 |
|---|---|---|---|
| `nimrtc-offers` | answerer | offerer | 默认 |
| `chrome-offers` | offerer | answerer | `offerer=1` + `demo-p2p --answerer` |

两个方向都要求：ICE connected、DTLS 建立、两侧各有音频与视频的收发计数。

### 三、artifact 的形状

每跑一次，落一个目录：

```
interop/chrome/artifacts/<UTC 时间戳>-<方向>/
├── offer.sdp            # 交换出去的 offer 原文（含 DTLS 指纹、ICE 凭据）
├── answer.sdp           # 交换回来的 answer 原文
├── 只读 chrome-stats.json    # inbound-rtp / outbound-rtp（audio、video）的最终快照（harness 生成）
├── 只读 nimrtc-counters.txt  # demo-p2p stderr 的计数行（发送 / 接收 / 解码）（harness 生成）
├── console.log          # 页面与 harness 的合并日志（ICE candidate 的取舍也在这里）
└── 只读 summary.json         # 每一条判定的 bool + 失败原因；退出码的来源（harness 生成）
```

只读 `summary.json` 是**判定**的唯一来源：人看 artifact 就能复核，不用重跑。
入库的是每个方向**至少一份代表**（不是每次跑都提交，避免仓库被日志淹没）。
`build/` 下不再写日志（项目根目录卫生规则）。

### 四、ICE 与 DTLS

- **ICE**：默认只用 host candidate（loopback 场景），**不**依赖外网 STUN
  （现有页面的 `stun.l.google.com` 让证据依赖网络）；`--stun` 可选。
- **候选过滤**：Chrome 会发 mDNS 候选（`*.local`），NimRTC 解析不了 ——
  harness 要**跳过并记录**，而不是默默失败。日志里能看到「跳过 N 个 mDNS 候选」。
- **DTLS**：Chrome 校验 SDP 里的指纹，`a=setup` 的角色必须互补
  （offer `actpass`，answer `active` 或 `passive`）。artifact 里的 SDP pair
  就是这条的原始证据。

### 五、视频的编解码

- **NimRTC → Chrome**：`demo-p2p --video` 的合成 H.264。
- **Chrome → NimRTC**：Chrome 假摄像头，具体编码由 SDP 协商决定。
- harness **记录**协商结果（payload type、`rtpmap` 的名字）到 artifact，
  并**不**假定某个编码器一定被选中。若 Chrome 的 headless 构建不含 H.264 解码，
  协商会退到别的编码器 —— 那是**记录**的事实，不是 harness 的猜测。

## 验收标准

### 一、两个方向与 SDP 证据

1. harness 支持 `--direction nimrtc-offers`、`--direction chrome-offers` 与 `both`；
   `both` 依次跑两个方向。
2. 每个方向都到达 ICE connected（Chrome 的 `iceConnectionState` 为
   `connected` 或 `completed`）。
3. 每个方向都建立 DTLS（Chrome 的 `connectionState` 为 `connected`，
   NimRTC 侧有对应的 DTLS 建立日志）。
4. 每个方向的 artifact 里都有**实际交换的** offer SDP 与 answer SDP 原文。
5. SDP pair 自洽：含 `a=group:BUNDLE`，含至少一条 `m=audio` 与一条 `m=video`，
   且 `a=setup` 角色互补（offer `actpass`，answer `active` 或 `passive`）。
6. 两个方向各至少一份 artifact 入库到 `interop/chrome/artifacts/`。

### 二、双向媒体

7. `nimrtc-offers` 方向：Chrome 的 `inbound-rtp`（audio）`packetsReceived > 0`
   且 `framesDecoded > 0`。
8. `nimrtc-offers` 方向：Chrome 的 `inbound-rtp`（video）`packetsReceived > 0`
   且 `framesDecoded > 0`。
9. `nimrtc-offers` 方向：Chrome 的 `outbound-rtp`（audio）`packetsSent > 0`。
10. `nimrtc-offers` 方向：Chrome 的 `outbound-rtp`（video）`packetsSent > 0`。
11. `nimrtc-offers` 方向：NimRTC 侧计数器显示音频与视频**都**有收到的帧
    （`demo-p2p` stderr）。
12. `nimrtc-offers` 方向：NimRTC 侧计数器显示音频与视频**都**有发出的帧。
13. `chrome-offers` 方向：第 7–12 条同样全部成立（同一组判据，换方向重跑）。
14. 计数不是「一个包就算过」：观察窗口内至少两次采样，且计数**单调增长**
    （第二次 > 第一次 > 0）。

### 三、解码帧

15. Chrome 侧视频 `framesDecoded` 在窗口结束时 ≥ 30（10 秒窗口下约 15fps 的一半）。
16. Chrome 侧音频 `totalSamplesReceived > 0`（或等价的已解码样本计数）。
17. NimRTC 侧有**解码**证据，不只收到 RTP：视频 sink / 解码器计数 > 0，
    音频解码帧计数 > 0。

### 四、可重复性与失败模式

18. 一条命令跑完，**没有**手工步骤（不用先起信令、不用手动点页面、不用拷 SDP）。
19. Chrome 不存在时：退出码非零，消息**点名**找过的路径（含 `CHROME_PATH` 提示），
    **不**打印 PASS。
20. `demo-p2p` 不存在时：退出码非零，消息点名找过的路径。
21. 缺 Node 依赖（`puppeteer-core` / `ws`）时：退出码非零，消息给出安装提示。
22. 超时或某一侧断开时：只读 `summary.json`（harness 生成的）里有**具体**的失败原因，
    不允许「重试到过为止」。
23. 只有全部判定为真时退出码才是 0；只读 `summary.json`（harness 生成的）逐条记录 bool。

### 五、范围与边界

24. harness 用假设备参数启动 Chrome（`--use-fake-device-for-media-stream`
    与 `--use-fake-ui-for-media-stream`），headless 下无需真人。
25. 本片**只**使用默认 SRTP profile；artifact 的 SDP 里不出现 SM4 / GM 套件，
    也没有 `SRTP_SM4_GCM` 配置。
26. 本片**不改** `src/modules/sdp/**`、`.github/**`、`tests/acceptance/**`（静态检查）。
27. 现有的纯 Opus 用法**仍然可跑**（回归：不带视频参数时行为不退化）。
28. 本片的改动全部落在「范围」列出的写集内。
29. harness 不再往项目根目录写日志（写进 artifact 目录）。

### 六、文档

30. `CHANGELOG.md` 有对应条目。
31. `interop/chrome/README.md` 写明：怎么跑、前置条件（Chrome、Node 依赖、
    已构建的 `demo-p2p`）、artifact 在哪、常见失败怎么读。

## DoD

| 条件 | 证据 |
|---|---|
| harness 在本地跑绿 | 两个方向的只读 `summary.json`（harness 生成）全 true |
| Chrome 缺失时**响亮地失败** | 一次故意改坏 `CHROME_PATH` 的运行的输出（贴在实施发现里） |
| 每次跑都留 artifact | `interop/chrome/artifacts/<时间戳>-<方向>/` 六个文件齐全 |
| 每个方向至少一份代表入库 | git 里有 `offer.sdp` / `answer.sdp` / 只读 `chrome-stats.json` / 只读 `summary.json`（harness 生成的） |
| 音频 + 视频双向 | 验收标准 7–17 |
| 没有手工步骤 | 一条命令从零到 artifact |

## 不做的事

- **不做** simulcast / rid（`a=rid`、`a=simulcast` 的 Chrome 方言）—— 那是 **B2**。
- **不做** 层选择 / 层切换 —— 那是 **B3**。
- **不做** Firefox / Safari —— 计划 §5 B1-1 已决：Chrome only。
- **不做** CI 接线（`.github/**`）—— 那是 **B4**；本片只让 harness 能被 CI 调用。
- **不做** 浏览器 + SM4-GCM —— 浏览器只认 IANA profile（ADR-081）。
- **不做** 改 `src/modules/sdp/`、`src/engine/` 或任何 `src/` 下的 C++ 代码。
- **不做** 改 `tests/acceptance/**`。
- **不做** 浏览器 SVC（`scalability_mode`）—— 计划 §6 明确外置。

## 风险

| 风险 | 缓解 |
|---|---|
| **Chrome 的 unified-plan SDP 形状**（单 transport、m-line 顺序、BUNDLE-only、`extmap-allow-mixed`）与 NimRTC 的 munger 不完全对齐 | 本片先抓真实 SDP pair 入库；解析不了的部分**如实记录**在实施发现里。真要改 SDP 方言是 B2 的写集，本片不越界（必要时在结论里点名 B2）。 |
| **ICE 候选过滤**：Chrome 发 mDNS（`*.local`）候选，NimRTC 解析不了；外网 STUN 让证据依赖网络 | 默认只 gossip host 候选、不起 STUN；跳过 mDNS 候选并**计数记录**；`--stun` 才开外网。 |
| **headless 的音视频采集**：没有真设备，autoplay 被拦 | 强制 `--use-fake-device-for-media-stream` / `--use-fake-ui-for-media-stream` / `--autoplay-policy=no-user-gesture-required`；判定看 stats 与解码计数，不看「有没有声音」。 |
| **证书 / DTLS 指纹**：Chrome 校验 SDP 指纹，`a=setup` 角色必须互补 | 两个方向分别验；artifact 保存两侧 SDP 原文作为证据；角色不对时失败原因要指向 setup 行。 |
| **视频编码器在 headless Chrome 里可能不可用**（H.264 是专有编解码） | 不假定编码器：记录协商结果；必要时在 offer 里同时提供多个编码器，让 Chrome 选它能解的。 |
| **计数抖动 / 过早采样**：刚连上时 stats 可能是 0 | 只在 DTLS 建立后采样，窗口至少 10 秒，且要求两次采样单调增长（验收 14）。 |
| **硬编码路径**：现有脚本换机器就跑不起来 | 全部改成「环境变量 → 默认值 → 报错点名路径」。 |
| **把 Opus 路径改坏** | 扩展而不是重写；验收 27 要求旧的纯音频用法仍可跑。 |

## 实施发现

（2026-12-10 落地后补记。）

1. **`demo-p2p --video` 的「合成 H.264」不是 Chrome 能解码的 H.264。**
   写规格时假定 `demo-p2p --video` 是「合成 H.264」、Chrome 能解。实际核实：
   `src/modules/h264` 的编码器是 **stub**（`h264 codec plugin` 的 `encode()` 发射
   SPS/PPS/IDR 三段固定字节 + frame_seq 填充的**假 Annex B**），只有同模块的
   stub 解码器认它。headless Chrome（158）**支持** H.264 解码（
   `MediaSource.isTypeSupported('avc1.42E01E')` 为 true），但收到假流后
   `framesDecoded` 恒为 0。**结论**：本片不能只靠「记录协商结果」——验收 8/15
   要求真实解码。解法是启用 vendored OpenH264 后端：
   `cmake -S . -B build -DNIMRTC_PLUGINS_OPENH264=ON`，`select_encoder_backend`
   在 `kAuto` 下选 priority 50 的 OpenH264（真实 H.264 编码器）而非 priority 0
   的 stub；Chrome 随即解出真实帧（10 秒窗口 132 帧）。这是**构建配置**改动，
   不落在本片写集内——本片只保证 harness 在 OpenH264 启用的构建上跑绿。
   `interop/chrome/README.md` 已写明该前置条件。
2. **`chrome-offers` 方向的死锁曾由 harness 自己造成。** 规格表要求
   `offerer=1` 页面参数 + `demo-p2p --answerer`，但扩写的 harness 起页面时
   忘了传 `offerer=1`——Chrome 等 NimRTC 的 offer，而 `--answerer` 的 NimRTC
   也在等 Chrome 的 offer，ICE 永不连接。已修（`test_nimrtc_chrome.js` 在
   `chrome-offers` 时给页面加 `offerer=1`）。
3. **`demo-p2p` 两处缺陷按编排者例外授权修复**（只动这两处，未改其它语义）：
   - 视频发送门控顺序：`video_fps` 原在 `engine.open()` 前赋值，而合成视频源在
     `open()` 里才创建，导致 `--video` 下 `video_fps=0`、视频根本不发。改为
     `open()` 成功后按 `engine.video_source()` 是否有值再赋值。
   - 视频接收 SSRC 绑定：原把接收 SSRC 写死成本地发送 SSRC
     （`0xCAFEBABE`），Chrome 的实际 SSRC 是对端协商的，收不到。改为 0
     （`VideoReceiverConfig` 契约：0 = 接受任意对端 SSRC）。
   修复后 `nimrtc-offers` 与 `chrome-offers` 两向都出现非零
   `video frames sent=... (rx_nals=...)` 计数。
4. **`CHROME_PATH` / `NIMRTC_DEMO_PATH` 语义定为「显式设置即权威」。**
   原先 env var 只是候选之一，改坏后静默落到平台默认——「故意改坏 CHROME_PATH
   响亮失败」的 DoD 证据在这台装了 Chrome 的机器上永远拿不到。改为：显式设置
   的 env var 指向不存在的文件时，点名该路径、给修复提示、exit 5/6；未设置才
   走平台默认清单。DoD 证据（一次故意改坏 `CHROME_PATH` 的运行）见下：
   ```
   [harness] ERROR: CHROME_PATH is set but does not point at a Chrome/Chromium binary:
     - C:/nonexistent/chrome.exe
   [harness] Fix CHROME_PATH or unset it to use the platform default.
   [harness] No interop was attempted — nothing passed.
   exit=5
   ```
5. **artifact 判定的严格度**：两向各 23 条检查全部为真才 exit 0。观察窗口至少
   4 次采样（`sampleIntervalMs` 把 10 秒窗口切成 3 段 + 窗口后 1 次），每条
   「单调增长」要求 `≥2 个采样且 last > first > 0`（验收 14）。Chrome 侧视频
   解码下限 `framesDecoded ≥ 30 * duration/10`（验收 15）。
6. **SRTP 只走默认 IANA profile**：两向 artifact 的 SDP 都只有 opus + H.264，
   无 SM4/GM 套件（验收 25，ADR-081）。
7. **mDNS 候选**：本机跑的两向都观察到 0 个 mDNS 候选（Chrome 在 host-only
   loopback 场景直接发 host 候选）；skip+计数逻辑在页面 `_mdnsSkipped` 里，
   `chrome-stats.json` 记录最终计数。
8. **跑绿证据**：`--direction both --media audio,video --duration 10` 一次跑出
   两向 artifact，各自 `summary.json` 全 `ok: true`、`allPassed=true`、
   `failureReasons=[]`（`interop/chrome/artifacts/20261210-110736-nimrtc-offers`
   与 `20261210-110855-chrome-offers` 为入库代表，各六个文件齐全）。
9. **全量 ctest 验证**：OpenH264 使能后全量
   `ctest --test-dir build --output-on-failure -C Debug` 共 3005 个用例，
   除 `test_dtls_gmssl_tlcp` / `test_dtls_gmssl_use_srtp` 两个**已知环境性
   失败**外全部通过——这两个用例需要 `gmssl.exe` 在 PATH 上（项目说明文档已注明
   「那是环境问题，不是代码问题」）。本片写集不触碰 DTLS/GmSSL；补建
   `nimrtc_gmssl_cli` 目标（产出 `build/gmssl-bin/Debug/gmssl.exe`）并把该目录
   加进 PATH 后，这两个用例也通过，即全量 3005/3005 可达。

## 归属

**`fix/release-cut-date` / v1.4.x 线**，按计划 §4 的 B1 行单独成切。

**前置**：无（B1 是 M7 的第一步）。

**后续**：B2（Chrome 的 simulcast 方言）建立在「已能连上」之上；
B4（harness 进 CI）复用本片的入口与 artifact 形状。
