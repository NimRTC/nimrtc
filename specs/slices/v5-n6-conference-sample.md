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
1. 样例能在安装树上编译通过；验证方式：验收测试按 `sdk-sample` 的方式 `cmake --install` +
   `cmake -S examples/conference -B ... -DCMAKE_PREFIX_PATH=...` + build，断言退出码 0。
2. N=3 的 mesh 里每一方都收到另外**两方**的音频帧，且计数各自 > 0；
   验证方式：起 1 个 TLS-only TURN 中继 + 1 个信令桥 + 3 个 `conference` 进程，
   解析三方 summary，断言 `peers==3` 且每方的每对端音频接收计数 > 0。
3. 同一 mesh 里每一方都收到另外两方的**视频帧**，渲染路径被选中；
   验证方式：断言每对端 `v_rx > 0`，且 `Stats::video_sink_backend` 非空、
   `Stats::video_sink_frames_rendered` 随运行递增；无显示器时断言 `video_sink_backend == "headless"`
   且 `video_sink_backend_reason` 非空 —— 真实渲染与降级两种都算通过。
4. 控制消息可发往**指定**对端并被其收到；验证方式：让 0 号对端向 2 号对端发一条消息，
   断言只有 2 号的 `c_rx` 增加、其它方不变。
5. 一条对端断开不影响其余对端继续通信（mesh 局部失效）；
   验证方式：终止 2 号进程，断言 0 号与 1 号仍互相收发、summary 里 `rc` 只反映存活对端。
6. 样例自身不额外起引擎工作线程（多路对端的消息泵都在同一条 tick 循环里驱动）；
   验证方式：静态断言样例源码里没有为单个对端另起线程 / 另写渲染循环 —— 渲染与播放
   只经由引擎 tick 触发（引擎契约，D2/D1：`video_sink_name` / `audio_sink_name`）。

## 风险
1. 多方 mesh 的 offer/answer 扇出容易出现 glare（双方同时 offer）；
   应对：信令层钉死一条规则（房间内序号小的一方做 offerer），样例按序号决定角色。
2. 无显示器 CI 上渲染验证无法断言像素；应对：验收只断言「渲染路径被选中 + 帧数递增 +
   降级时报告原因」，不赌具体像素/后端 id。
3. 复用只读 `examples/remote-desktop/signalling.py` 扩展房间语义可能改动超出样例边界；应对：房间语义只在
   `examples/conference/` 内的胶水层实现，`examples/remote-desktop/signalling*.py` 保持只读。
```
