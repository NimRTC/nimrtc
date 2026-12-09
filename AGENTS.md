# AGENTS.md — nimrtc-zelto

## 项目是什么

NimRTC 是一个 **原生 C++20 WebRTC 替代实现**，面向 AI Agent 和嵌入式场景。
不是 libwebrtc 的 fork——从头实现的模块化引擎，支持可插拔后端（DTLS、RTP、3A 编解码器）。

## 硬约束（改任何代码前先读，改完自查）

**L1** `src/core/` 是唯一的 INTERFACE 库，只暴露稳定类型，保持 header-only
**L2** `src/plugins/` 只包含抽象接口和工厂接口，不包含任何实现
**L3** 每个模块自包含于 `src/modules/<name>/`，有独立的 CMakeLists.txt + include/ + src/ + tests/
**L4** `src/engine/` 只做插件编排，不直接包含任何具体模块头文件
> **L4 的唯一例外清单（ADR-025）**：`src/engine/` 的**内部实现文件**
> （`engine_impl.hpp` 与 `engine_*.cpp`）可以 include 以下具体模块的头文件，
> 并以 PRIVATE 方式链接它们：
>
> `sdp` / `rtp` / `ice` / `dtls` / `srtp` / `audio3a` / `transport` / `web_transport`
>
> 其中 `sdp::` 与 `rtp::` **不可替换**——SDP 是所有组件共同依赖的契约文档，
> RTP 打包器位于 Phase 3 §3.5 确立的零分配热路径上。
> 详见 `docs/adr/ADR-025-sdp-rtp-not-pluggable.md`。
>
> **清单之外的任何具体模块**（编解码器 `h264`/`h265`/`av1`、`video_pipeline`、
> 抖动缓冲、BWE、pacing、scheduler …）仍然必须通过 `plugins::I*` 接缝访问，
> 不得 include 其头文件。
>
> `rtp::` 的**出站打包**用法已集中到 `src/engine/src/rtp_packetizer.cpp` 一个文件
> （`detail::RtpPacketizer` 协作者，2026-11-15 落地，ADR-025 Decision 4）。
> `tools/check_engine_layering.py` 的第二条规则（符号级）强制这一点：
> `rtp::PacketBuilder` 只能在那个文件里被命名。
> D1 引擎拆分的**状态**部分已落地（`engine_impl.hpp` < 400 行，状态按关注点
> 分入具名协作者）；**行为**部分的四项（`VideoPipeline` / `AudioPipeline` /
> `RtcpProcessor` / `TransportManager`）也已落地，对应实现位于
> `src/engine/src/{video_pipeline,audio_pipeline,rtcp_processor,transport_manager}.cpp`。
> Gate A 已关闭，交付证据见 `docs/plan/release-status-v1.4.md`。
**L5** `src/third_party/` 是 vendor 代码的唯一存放位置，`NIMRTC_VENDORED` 必须保持 ON
**L6** 任何模块不得导出全局可变状态——单例（Logger、PluginRegistry）只能存在于 `nimrtc::core::`
**L7** 保护域不可被策略规则覆盖：`policy/`、`.zelto/`、`AGENTS.md`

## 技术栈

- C++20，CMake ≥ 3.20
- 构建：Visual Studio 2022 (Windows) / GCC (Linux/macOS)
- 测试：Google Test（vendored under `src/third_party/googletest/`）
- 格式化：`.clang-format`（LLVM style, 100-col limit）
- 三方依赖全部 vendored（mbedTLS, libsrtp, libopus, libjuice, nlohmann_json）

## 目录

```
nimrtc-zelto/
├── src/
│   ├── core/          header-only 基础类型
│   ├── plugins/       header-only 插件接口
│   ├── modules/       具体实现（rtp/sdp/jb/dtls/srtp/ice/opus/…）
│   ├── engine/        引擎编排
│   ├── log/           日志实现
│   └── third_party/   vendored 依赖
├── tests/             跨模块/集成测试
├── cmake/             CMake 辅助
├── specs/slices/      zelto 切片规格
├── policy/            策略规则
└── .zelto/            zelto 运行时状态
```

## 提交规范

- Conventional Commits（feat/fix/docs/perf/chore/refactor/test）
- DCO 签名（`Signed-off-by:`）
- 提交信息用英文

## 验证成本分级

全量 `ctest` 是 2647 个用例、约 11 分钟。别在每次改动后都跑它 ——
按改动的影响面选验证范围。

**先跑定向用例**，覆盖真实影响面即可：

```bash
ctest --test-dir build -C Debug -R srtp --output-on-failure
```

**只在这些情况跑全量 `ctest`**：改了 `CMakeLists.txt` / `cmake/*.cmake` /
`docs/api/public_headers.manifest` 这类全局文件；或切片门禁明确要求；
或提交信息里要写「N/N 全绿」这个数字。

**只跑一次，把摘要行抓全**：

```bash
ctest --test-dir build -C Debug 2>&1 | Select-String "tests passed|tests failed|Total Test time"
```

摘要行在 ctest 输出的**尾部**。用 `-Last 25` 之类的尾部截取会把
「100% tests passed, 0 tests failed out of 2647」那几行切掉 ——
那就得为了拿摘要再跑一遍同样的全量，白白多花 11 分钟。
要摘要就用 `Select-String`，要细节再单独过滤。

**Windows 上有些测试需要 `gmssl.exe` 在 PATH 上**（例如
`test_dtls_gmssl_use_srtp`），否则会以「不是内部或外部命令」失败 ——
那是环境问题，不是代码问题：

```powershell
$env:PATH = "$PWD\build\gmssl-bin\Debug;$env:PATH"
```

## 禁区

- 不许改 `src/core/` 为非 header-only
- 不许在 `src/plugins/` 中添加实现代码
- 不许绕过 vendored 依赖使用系统安装的 crypto/DTLS/SRTP 库
- 不许修改 `tests/acceptance/**`（除非对应切片规格一起改）
- 不许引入全局可变状态

## 遇到不确定时

停下来问，不要自己选。规格里没写的行为 → 问。
