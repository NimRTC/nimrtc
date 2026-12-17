# Slice: e-p2-recording-sink

## 目的
新增一个把音视频落到文件的 sink（MP4 容器，H.264/H.265 + Opus），
用于机器人事故取证与回归回放。

## 现状核实（写规格时的树状态，main @ db4f5ae）

- **已在**：`video_sink` 有 `headless` / `pinned` 等渲染 sink；
  `assembly` 负责把音视频组装进引擎。
- **缺**：文件录制 sink 与容器封装。

## 范围
要改的：
- `src/modules/video_sink/**`（新增录制 sink 实现）

只读参考：
- 只读 `src/modules/CMakeLists.txt`（本片不新增子模块，无需守卫改动）
- 只读 `src/modules/assembly/`
- 只读 `src/modules/video_sink/include/nimrtc/video_sink/`

## 需求
1. 新增 sink：id `mp4-recorder`，接收已编码的 H.264/H.265 帧与 Opus 包；
2. 文件可正常播放（至少可由本项目的解析器读回帧数与时间戳）；
3. 磁盘满/写失败 → 停止录制并上报错误，不崩溃；
4. 默认不启用；由宿主显式选择。

## 验收标准
1. 写入 N 帧后读回 N 帧，时间戳单调；验证方式：单测。
2. 模拟写失败 → 引擎收到错误且不崩溃；验证方式：单测用只读目录或满盘 stub。
3. 不启用时零开销；验证方式：回归单测。

## 风险
1. 容器实现的兼容性（播放器各异）；应对：先用本项目解析器验收，播放器互操作列文档。
2. 不许在 root 建临时文件（仓库规则）；录制输出写到 `build/` 或测试临时目录。
