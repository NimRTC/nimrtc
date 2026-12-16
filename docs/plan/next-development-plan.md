# NimRTC 下一步开发计划（Next Development Plan）

> **状态**：规划文档，2026-12-14 建立。依据当日树与 GitHub 状态盘点，
> 不是愿望清单——每条都标注证据出处与验证方式。
> **版本线**：继续 `1.4.x`（owner 决策 2026-11-29：没有 `1.5` 线）。
> 下一个切口由 P0 的合并结果决定，见 §2.4。

---

## 0. 一句话结论

> **代码不缺，缺的是合并与验证。** v1.4.1（2026-12-11）之后的所有工作
> ——Track C（C1–C6）、移动端（C7–C12）、OHOS（C11）、Wasm 引擎与浏览器
> WebTransport、HEVC 三条硬件编码器（VA-API / oneVPL / AMF）——都躺在
> `fix/release-cut-date` 分支的 PR #231 里（领先 `origin/main` 63 个提交、
> 212 个文件、+18724/−805），而该 PR 当前 CI 多腿红。
>
> **下一步的第一优先级不是写新功能，是把这批存量关掉：修红、合并、
> 发版，然后才谈新开发。**

---

## 1. 现状盘点（2026-12-14 核实）

### 1.1 已发布

| 版本 | 状态 |
|---|---|
| v1.4.0 | tag 已切（2026-12-09）；GitHub Release 发布流程见 `release-status-v1.4.md`（soak 窗口走 CI 证据，本地记录与 CI 曾不一致，结论以 CI 为准） |
| **v1.4.1** | **已发布（2026-12-11）**，`CMakeLists.txt` `PROJECT_VERSION 1.4.1`。含 Track R（R1–R7 RED/FEC/simulcast/VP9 SVC 接收）、Lane V、S1–S4（VP9 SVC 发送）、G1–G3（SM4-GCM 端到端 + CI 腿）、B1–B4（Chrome 直连互通）——见 `CHANGELOG.md` [1.4.1] 段 |

> ⚠️ **文档漂移（要先修）**：`docs/plan/release-status-v1.4.md` 与
> `docs/plan/production-readiness.md` 仍写「最高已发布 v1.3.1、v1.4.0 未发布」。
> 两份文档的「下次复核」条件都已触发（v1.4.1 发布、main 推进 ≥20 提交），
> 属 P0 的文档收尾项——按项目既有纪律，**计划状态变化必须同步翻转探针断言**，
> 不能让假警报教会人忽略检查器。

### 1.2 在 PR #231 里（`fix/release-cut-date`，未合并）

| 工作包 | 内容 | 本地证据（PR 描述/提交信息） |
|---|---|---|
| Track C | C1 stats JSONL + 查看器（c1/c1b）+ 弱网竞技场（c1c）、C2 `full`/`full.msvc` preset、C3 英文架构深潜、C4 BWE Hystart-lite（opt-in，默认仍 `aimd`）、C5 Wasm 可行性→落地、C6 移动端 owner 决策（Android 先行） | 各片 zelto gate passed/signed；产物在树：`examples/stats-dump/viewer/series.mjs`、`docs/en/architecture.md`、`docs/benchmarks/v1.4x-bwe-depth.md` |
| 移动端 | Android NDK 构建 + AAudio + MediaCodec H.264/H.265 真实后端（真机 Xiaomi 2410DPN6CC 验证）、Prefab AAR（C12，5.5 MB、符号并集校验）；iOS toolchain + AVAudioSession/RemoteIO + XCFramework + SPM/CocoaPods 清单（C9/C10，模拟器 8/8） | CI 腿 `android-arm64`、`ios-arm64` 已进 merge gate |
| OHOS | aarch64 引擎 + GmSSL 后端交叉编译、x86_64 模拟器工具链、OHAudio HAL、CI 跨编译腿（C11） | 模拟器 smoke 8/8；**CI 只编译不运行** |
| Wasm | wasm32 引擎构建 + headless Chrome smoke（DTLS 握手、Opus/SRTP/SDP 往返、模块套件、覆盖率）、浏览器 WebTransport 数据报 + Streams、Chrome↔原生 `demo-wtserver` 端到端 | 本地全 PASS；`wasm_wt_client_e2e` ctest 仅在 `NIMRTC_WT_E2E_SERVER` 指定时注册 |
| HEVC 硬件 | VA-API（Linux）、oneVPL/QSV、AMD AMF（Windows）三条编码器本体；Android MediaCodec HEVC | 均只**编译验证**，硬件往返延期 = **X-9**（`remote-desktop-plan.md` Track X） |

### 1.3 PR #231 的阻塞点

CI 多腿红（run 49299981648 等）：`android-arm64/ndk`、`ios-arm64`（1s 即失败，
疑配置层）、`ohos-arm64`、`wasm32/emscripten`、`windows/msvc`、`windows/fast`、
`linux-gcc` 两腿、`docs/markdown links`。另：工作树 `src/third_party/gmssl/src`
有未提交改动（`git status` 的 ` m`），合并前必须先交代清楚。

---

## 2. P0 — 关掉存量并发布（最高优先级，先于一切新功能）

**目标**：PR #231 变绿 → 合并 `main` → 切下一个 `1.4.x` 版本 → soak 窗口。

| # | 任务 | 验证方式 |
|---|---|---|
| P0-1 | 逐腿修复 CI 红：先修 1s 即失败的 `ios-arm64`（配置层，多半不是代码），再按腿跑定向 `ctest -R <module>` 而非全量 | 各腿绿；`gh pr checks 231` 全绿或有书面豁免 |
| P0-2 | 公共面门禁：新增公共头（AAudio/OHAudio/AVAudioSession 后端头、`WebTransportConfig::url`、BWE `startup_probe_factor`）须过 `api_freeze_scan.js`（Missing: 0）、`check_api_manifest.py`、公有头基线计数同步 | 脚本退出 0 |
| P0-3 | 全量 `ctest` 只跑一次、抓尾部摘要（AGENTS.md 纪律）；Windows 需 `build/gmssl-bin/Debug` 在 PATH 上，否则 `test_dtls_gmssl_use_srtp` 是环境失败不是代码失败 | `tests passed` 摘要行 |
| P0-4 | 文档同步：更新 `release-status-v1.4.md`、`production-readiness.md` 的已发布版本与 Gate 状态；`CHANGELOG.md` [Unreleased] 已含 HEVC/Wasm/CI 修复条目，合并时核对无遗漏 | `check_v14x_plan_status.py` 等探针无 STALE |
| P0-5 | 清理 `gmssl` 子模块脏状态（提交或还原并写明理由），防止合并带入意外改动 | `git status` 干净 |
| P0-6 | 切版：soak 窗口按 `release-status-v1.4.md` 既有裁决走 CI 证据；版本号 owner 定（`1.4.2` 为默认预期，但含新后端属 MINOR 性质，见 svc 计划 §5 V-1 的诚实注记——是决策不是推导） | signed tag + GitHub Release |

**不做**：P0 期间不新增功能片；CI 红的修复按腿分开提交，保持可回滚。

---

## 3. P1 — 硬件与真机验证关口（树外不可达项的收口）

这些项代码已在树内，缺的是外部条件（硬件/真机）。按「谁能解」排序：

> P1-6 已完成（2026-12-16）：`wasm32` 腿现在配置 `NIMRTC_WT_E2E_SERVER`（指向同一棵树里原生构建的 `demo-wtserver`），
> `wasm_wt_client_e2e` 由 ctest 注册并作为门禁运行。原先的隐患是「测试不存在就不会失败」，现在测试存在且必须通过。

| # | 项 | 需要什么 | 验收 |
|---|---|---|---|
| P1-1 | **X-9**：VA-API / QSV HEVC 硬件往返 | Intel/AMD GPU 的原生 Linux 机（WSL2 无 `/dev/dri`，N 卡无 VA-API 编码入口） | `vainfo` 显示 `VAProfileHEVCMain : VAEntrypointEncSlice` 且 B10a 往返 PASS，记录归档；在此之前**不得宣称已测** |
| P1-2 | AMF HEVC 往返 | AMD VCN GPU（Windows） | 同上，B10a 形状 |
| P1-3 | AMF AV1 编码器本体 | 同上机器；`amf_av1_encoder.cpp` 自述未实现 | 本体落地 + 真机往返；此前保持「桩 + 明说理由」 |
| P1-4 | OHOS 真机运行 | aarch64 真机（模拟器沙箱拒绝建 socket，GmSSL 握手测不了；CI 腿只能跨编译） | `engine_smoke` + `gmssl_smoke` 在真机 8/8 |
| P1-5 | iOS 真机运行 | iPhone 真机（C9 只在 iPhone 14 Pro 模拟器验过） | smoke 8/8 + 音频后端真机收发 |
| P1-6 | Wasm WebTransport 进 CI 门禁 | 把 `wasm_wt_client_e2e` 注册为必过检查（现在只在手动指定 server 时才注册） | CI 腿含原生 `demo-wtserver` + Chrome 客户端全 PASS |
| P1-7 | VideoToolbox HEVC 核实 | macOS 真机；确认 B5 表中 videotoolbox 行的本体状态（远程桌面计划记为「空接缝」） | 要么本体落地、要么在表里写明诚实状态 |

---

## 4. P2 — 产品化（把「能跑」变成「能用」）

| # | 项 | 内容 | 验收 |
|---|---|---|---|
| P2-1 | Wasm 交互式 demo | 补 getUserMedia 适配与浏览器音视频轨道（当前 wasm demo 无 socket、无设备；WebTransport 通道已通） | Chrome 页内双向音视频，页两台引擎或 Chrome↔原生 |
| P2-2 | 移动端示例应用 | Android/iOS 各一个消费 AAR/XCFramework 的最小 app（现在只有 smoke 二进制），含签名/分发说明 | 新人按 README 在真机跑通第一帧 |
| P2-3 | 远程桌面 M2 收尾 | AEC 激活在 vendored WebRTC APM 构建上已由 `linux-apm / real 3A` CI 腿每 PR 量测（ERLE 见 `docs/interop/aec-erle-results.md`，计划不再记为 open）；input-to-photon 量测工具（`tools/measure_input_to_photon.py`）与工件（`docs/benchmarks/v1.4.3-input-to-photon.md`）已落地 | 工件已提交、DoD 行关闭 |
| P2-4 | BWE 默认值决策 | Hystart-lite 已 opt-in 且工件结论「不输于」；用弱网竞技场（C1c）在更多 profile 上复测后，再按 C4-1 议程决定是否改默认（`bwe_name` 默认 `aimd`） | 新工件 + 明确的「改/不改」结论，不许含糊 |
| P2-5 | OHOS 音频真机 | OHAudio HAL 在真机上的采集/播放（配合 P1-4 一起验） | 真机收发计数为正 |

---

## 5. P3 — 需 owner 决策后才排期（现在不启动）

| 项 | 决策点 |
|---|---|
| 外部安全审计 | 预算与团队（`production-readiness.md` 树外清单第一项） |
| 国密 SRTP 第三方互通 | 已裁决 NimRTC↔NimRTC（ADR-081）；除非重开，否则只维护自洽证据 |
| Firefox/Safari 互通 | B1–B4 只覆盖 Chrome；各浏览器方言独立立项 |
| AV1 SVC | 需 vendored libaom 的许可证/体积决策；SVT-AV1 做不了空间分层 |
| 软件 HEVC 解码 | 许可证策略（x265 GPL-2.0）——维持则永久不做，改了要重新审计 |
| `cloudgame` 官方 profile、SFU | 产品决策（SFU 已裁决 NO） |
| dav1d/SVT-AV1 默认 ON | ADR-021/V3-1 已选「预设变体」路线（C2 已落地）；翻转默认是重开决策 |

---

## 6. 执行纪律（沿用 AGENTS.md 与既有教训）

1. **验证分级**：先定向 `ctest -R <module>`，全量只在改全局文件/切版前跑一次，
   且用 `Select-String` 抓尾部摘要行，不要 `-Last 25` 切掉摘要再重跑。
2. **探针同步**：任何计划项状态翻转时同步更新对应的
   `tools/check_*_plan_status.py` 断言；假警报会训练人忽略检查器。
3. **诚实跳过**：无硬件/无 SDK 时结果是 SKIPPED 并写明原因，永不记 PASS
   （Gate B 的既有纪律）。X-9 在验证前保持「延期」措辞。
4. **分层守卫**：新工作仍受 L1–L7 与 ADR-025 约束；`rtp::PacketBuilder` 只许
   在 `rtp_packetizer.cpp` 被命名，`tools/check_engine_layering.py` 强制。
5. **提交规范**：Conventional Commits + DCO 签名；根目录不留临时文件，
   输出一律写 `build/`。

## 7. 时间建议（相对顺序，非日期承诺）

| 阶段 | 内容 | 前置 |
|---|---|---|
| 第一批 | P0 全部（修 CI → 合并 → 切版） | 无 |
| 第二批 | P1-4/P1-5/P1-6（真机与 CI 门禁，等待型）与 P2 并行 | P0 |
| 第三批 | P1-1~P1-3、P1-7（硬件到位时插队） | 硬件 |
| 第四批 | P2 剩余；P3 等 owner 决策 | 决策 |

---

**文档版本**：2026-12-14 初稿。
**下次复核**：PR #231 合并时，或 CI 腿状态变化时。
