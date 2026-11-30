# conference — 多方（mesh）通话参考样例

给 SDK 一份多方通话参考实现：N 个进程加入同一 `--room`，形成全互联 mesh。
引擎是单对端模型（`create_offer()` / `process_remote_sdp()`），多方由**样例层**
用「每个对端一个 `NimRTCEngine` 实例」拼成（spec v5-n6-conference-sample 设计 1）。
每一方都收得到其它所有人的音频、视频和控制消息；设备 / 编解码 / BWE / 恢复 /
渲染 / AEC 全由引擎承担，宿主只写信令与回调。

## 怎么跑

编译（在安装树上，与 sdk-sample 同法）：

```sh
cmake -S examples/conference -B build/conference \
    -DCMAKE_PREFIX_PATH=<install-root> -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL
cmake --build build/conference --config Debug
```

起信令桥（房间语义只在样例的胶水层里，复用只读的 `remote-desktop/wsproto.py`）：

```sh
python examples/conference/conference_signalling.py --hub --port 9876
```

开 3 个进程（N=3 的 mesh）：

```sh
# 先加入的进程是 host，拿到达顺序里最小的房间序号 0
conference --role host  --room demo --peers 3 --signal ws://127.0.0.1:9876 --duration 25
conference --role guest --room demo --peers 3 --signal ws://127.0.0.1:9876 --duration 25
conference --role guest --room demo --peers 3 --signal ws://127.0.0.1:9876 --duration 25
```

媒体默认走本机 host 候选（所有进程在 127.0.0.1 上直连）。要过 TURN 中继就加
`--turn-*` 参数（复用 sdk-sample 的 TLS-only 中继接入方式）：

```sh
conference --role host --room demo --peers 3 --signal ws://127.0.0.1:9876 \
    --turn-host <relay> --turn-port 5349 --turn-user <u> --turn-pass <p> --turn-no-verify
```

自签证书的中继用 `--turn-no-verify`（显式关闭对端证书校验，只用于测试中继），
或 `--turn-ca <pem>` 挂信任锚。

每个进程跑满 `--duration` 秒后在 stderr 打一行 summary，验收测试解析它：

```
[conference] summary peers=3 au_rx=0:23:19 v_rx=0:45:41 c_rx=0:0:0 rc=2 sink=d3d11 sink_reason= sink_frames=871
```

`au_rx` / `v_rx` / `c_rx` 是按对端序号（0..N-1，自己为 0）冒号分隔的接收计数；
`rc` 是仍存活且收到过音频+视频的对端数；`sink` 是 `video_sink_name="auto"`
实际选中的后端（`d3d11` / `headless` …），无显示器环境自动降级 `headless`，
原因写在 `sink_reason`（spec 验收 3：两种都算通过）。

## 行为约定

- **房间序号**：先加入者拿到序号 0（host），之后按到达顺序递增；序号钉死
  offer/answer 角色 —— 一对里序号小的一方 `create_offer`，另一方应答
  （glare 规避，spec 设计 1 / 风险 1）。
- **信令**：每个进程一条 WebSocket 连到 hub；hub 只做房间与扇出，
  offer/answer/candidate 原样转发（`to`/`from` 按序号寻址）。
- **控制消息**：0 号对端对 N-1 号对端发一条控制消息（连接建立后），
  只有收方的对应 `c_rx` 增加，其它方不变（spec 验收 4）。
- **局部失效**：hub 广播 `peer_left`，存活方把该对端标 dead，停止向它发媒体，
  summary 的 `rc` 只反映存活对端（spec 验收 5）。
- **单线程**：所有引擎在同一个主循环里 `tick()`，媒体产生也在这个循环里；
  样例自身不为单个对端起线程 / 渲染循环（spec 验收 6）。

## 需要什么

- 安装树：`NimRTC` 包（含 h264 视频编解码后端，见 `cmake --install` 产物）。
- Python 3（hub 只用标准库 + 只读的 `examples/remote-desktop/wsproto.py`）。
- TURN 中继可选；缺省用本机 host 候选。
