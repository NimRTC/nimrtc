```markdown
# Slice: v5-n6-conference-sample

## 目的
给 SDK 一份**多方通话**参考实现：N 个进程（mesh，全互联）在同一场「会议」里，
每一方都能看见其它所有人的视频、听见其它所有人的音频、并互相收发控制消息 ——
宿主只写信令与回调，设备 / 编解码 / BWE / 恢复 / 渲染 / AEC 全由引擎承担。
本片不新增引擎能力（引擎是单对端模型：`create_offer()` / `process_remote_sdp()`），
多方由**样例层**用「每个对端一个引擎实例」拼成 mesh。

## 现状核实（写规格时的树状态，version/v4 @ e9d8b71b）

- **已在（单对端样例）**：`examples/sdk-sample/` 的 1 对 1（caller / callee）通话样例，
  信令复用 `examples/remote-desktop/signalling.py`，媒体走 TLS-only TURN 中继；
  详见只读 `examples/sdk-sample/README.md`（它记录该样例只演示一对一）。
- **已在（信令服务）**：`examples/remote-desktop/signalling.py` + `signalling_core.py`
  提供 WebSocket 配对 / 消息路由；**当前是两两配对**，没有「房间 / 成员列表」概念。
- **已在（渲染接缝，D2）**：`EngineConfig::video_sink_name` 的 `"auto"` 解析到平台渲染器
  （Windows `d3d11` / macOS `metal` / Linux `egl`）；无显示器时**自动降级到 `"headless"`**
  并在 `Stats::video_sink_backend_reason` 报告原因，`open()` 不失败
  （`engine.hpp:832-871`）。`"headless"` = 计帧、丢像素；`set_on_video_frame` 照常触发。
- **已在（音频接缝，D1）**：`EngineConfig::audio_sink_name` 的 `"auto"` 经运行时可用性
  解析（`portaudio` 可用则用，否则 `synthetic`），两都没有则降级为「无音频设备」并警告。
- **缺**：`examples/conference/` **不存在**；信令服务没有房间语义；没有多方样例，
  也没有它的验收骨架。`docs/` 里 N6 的能力对应的是 1 对 1 的 `sdk-sample`，不是多方。

## 范围
要改的（这些是 agent 会去改的文件）：
- `examples/conference/**`（本片新建：样例源码、CMakeLists、`examples/conference/README.md`、信令胶水）
- `tests/acceptance/v5-n6-conference-sample/acceptance.test.cjs`（本片新建验收骨架）
- `specs/slices/v5-n6-conference-sample.md`（本规格自身）
- `CHANGELOG.md`

只读参考（**不得修改**，agent 只许读）：
- 只读 `examples/sdk-sample/` —— 1 对 1 样例是「宿主怎么用引擎」的既有范式，多方沿用其风格
- 只读 `examples/remote-desktop/signalling.py` / `signalling_core.py` —— 复用其配对与路由，
  房间语义在**样例层**扩展，不必改这两个文件
- 只读 `src/engine/include/nimrtc/engine/engine.hpp` 的 `video_sink_name` / `audio_sink_name` /
  `set_on_video_frame` / `set_on_call_state` / `set_on_control_message` 契约

## 设计（已由人确认的四个选择）
1. **拓扑 = mesh**：每路 peer 一个 `NimRTCEngine` 实例；N 方全互联，每对之间一条会话。
2. **媒体 = 音频 + 视频 + 控制消息**：与 `sdk-sample` 对齐，但每条流对 N-1 个对端复本。
3. **信令 = 复用 `examples/remote-desktop/signalling.py`**：在其上扩展「房间 / 成员列表 /
   offer-answer 扇出」，不新造信令协议栈。
4. **验收 = 带渲染**：用 `video_sink_name = "auto"` 走真实渲染路径；无显示器环境由引擎
   自动降级 headless 并报告原因 —— 验收断言「渲染路径被选中、帧数递增」，而不是断言像素。

## 需求
1. `examples/conference/` 是一个可独立构建的样例工程（与 `sdk-sample` 同样的「在安装树上编译」方式）；
2. 运行形如 `conference --role host|guest --room R --peers N --signal ws://...`，
   N 个进程加入同一 `--room`，形成一个 N 方 mesh；
3. 每一方对**每个**对端各自 `create_offer`/`process_remote_sdp`（或应答），
   媒体经 TURN 中继（复用 `--turn-*` 参数）；
4. 每一方能收到其它**所有**对端的音频帧与视频帧，并能与任意对端收发控制消息；
5. 视频走 `video_sink_name = "auto"`：有显示器时真实渲染，无显示器时降级 headless 且
   `Stats::video_sink_backend_reason` 能读出来；样例自身不为单对端另起工作线程，
   渲染 / 播放只经由引擎 tick 触发；
6. 结束时每方打一行 `[conference] summary peers=<N> au_rx=<每对端计数> v_rx=... c_rx=... rc=...`，
   验收测试解析它。

## 验收标准
> **两段式（照 `v1-sdk-sample` 的口径）**：静态腿是 agent 必须跑绿的；执行腿依赖
> TURN 中继 / 安装树 / 多进程这些本机不一定具备的环境，用 `{ skip: blockedReason() }`
> 条件跳过并点名缺什么 —— **永不静默 PASS**。

**静态腿（agent 在本次运行内必须产出并跑绿）**
1. 样例形状：`examples/conference/` 含样例源码、`CMakeLists.txt`、`README.md`、信令胶水；
   验证方式：静态断言这四个文件存在，且 `CMakeLists.txt` 用
   `find_package(NimRTC REQUIRED CONFIG)` + `target_link_libraries(conference PRIVATE nimrtc::engine)`、
   MSVC 钉住 `/utf-8` 与 `MultiThreadedDLL`（与 `sdk-sample` 一致）。
2. mesh 结构：每对端各持一个引擎实例、每对之间一条会话；验证方式：静态断言样例源码里
   **对每个 peer 各自**创建 `NimRTCEngine` / 调用 `create_offer`（或应答）与 `process_remote_sdp`
   —— 断言存在「按 peer 循环」的结构，而不是单对端硬编码。
3. 三路媒体 + 控制：验证方式：静态断言样例用到 `send_audio` / `send_video` /
   `set_on_control_message` 与 `set_on_video_frame` / 音频收到钩子；控制消息可**寻址**到指定对端。
4. 渲染走接缝：验证方式：静态断言 `cfg.video_sink_name == "auto"`、`cfg.audio_sink_name == "auto"`，
   且样例**不自带**渲染/播放循环（不得出现 `D3D11` / `VideoRenderer` / `CreateWindow` 等，
   渲染与播放只经由引擎 tick 触发）。
5. 信令复用：验证方式：静态断言房间 / 成员 / offer-answer 扇出逻辑在
   `examples/conference/` 的胶水层实现，**不改** `examples/remote-desktop/signalling*.py`。
6. 自起线程纪律：验证方式：静态断言样例自身不为单个对端另起线程 / 另写渲染循环。
7. 样例能在安装树上编译通过（**若安装树可用**）；验证方式：验收测试按 `sdk-sample` 的方式
   `cmake -S examples/conference -B ... -DCMAKE_PREFIX_PATH=<install>` + build，断言退出码 0；
   安装树不存在时本腿计入执行腿的 `blockedReason()`（见下）。

**执行腿（端到端，条件跳过）**
8. N=3 的 mesh 里每一方都收到另外**两方**的音频 + 视频帧；验证方式：起 1 个 TLS-only TURN
   中继 + 1 个信令桥 + 3 个 `conference` 进程，解析三方 summary，断言 `peers==3` 且每对端
   `au_rx > 0` / `v_rx > 0`。
9. 渲染路径被选中：验证方式：断言 `Stats::video_sink_backend` 非空、`video_sink_frames_rendered`
   随运行递增；无显示器时断言 `video_sink_backend == "headless"` 且 `video_sink_backend_reason` 非空。
10. 控制消息寻址：让 0 号对端向 2 号对端发消息，断言只有 2 号的 `c_rx` 增加。
11. mesh 局部失效：终止 2 号进程后，0 号与 1 号仍互相收发。
> 执行腿（8–11）用 `{ skip: blockedReason() }` 条件跳过；`blockedReason()` 必须点名缺什么
> （TURN 中继接入参数 `NIMRTC_TURN_URI=turns:...?transport=tcp`、或暂存安装树 `build/_install`）。
> 阻塞时永远 SKIPPED、绝不 PASS —— 诚实规则。

## 风险
1. 多方 mesh 的 offer/answer 扇出容易出现 glare（双方同时 offer）；
   应对：信令层钉死一条规则（房间内序号小的一方做 offerer），样例按序号决定角色。
2. 无显示器 CI 上渲染验证无法断言像素；应对：验收只断言「渲染路径被选中 + 帧数递增 +
   降级时报告原因」，不赌具体像素/后端 id。
3. 复用只读 `examples/remote-desktop/signalling.py` 扩展房间语义可能改动超出样例边界；应对：房间语义只在
   `examples/conference/` 内的胶水层实现，`examples/remote-desktop/signalling*.py` 保持只读。
```
