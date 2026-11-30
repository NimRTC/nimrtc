# ADR-079: 架构设计补齐 `src/modules/*` 全部模块 —— 护栏从「假阴性」回到「可判定」

| | |
|---|---|
| Number | 079 |
| Status | **Accepted** |
| Date | 2026-11-27 |
| Phase | v1.4（治理对齐） |
| Bound to | v1.4.x |
| Supersedes | 无（补齐 ADR-078 引入的 A5 切片所暴露的设计遗漏，不改设计意图） |
| Related | `ADR-078`（v5 定位扩展）、`ADR-025`（引擎协作类目标形态）、`ADR-073`（架构护栏）、`ADR-027`（policy 的 arch 段）、`docs/plan/v1.4-plan.md` §11.4 |

---

## 1. 背景

A5（`v1-gm-srtp-suite`，国密 SRTP 的套件标识）跑门禁②时，被架构护栏拦下：

```
Arch: ❌ 架构护栏拦截：文件无归属×1（deny）
  Design: dsg-1795166053036
```

A5 的写集是 `src/modules/srtp/include/nimrtc/srtp/srtp.hpp`（+ `CHANGELOG.md` + 规格）。
`srtp.hpp` 本身没问题 —— 它被设计里的某个模块认领了吗？

**没有。**

设计 `dsg-1795166053036`（「NimRTC v1.4 端到端连通性增强架构设计」）声明了 **10 个模块**：

| 模块 | 文件路径 |
|---|---|
| 网络适配层 (ice) | `src/modules/ice/**` |
| 设备管理层 (device) | `src/modules/audio_device/**`, `src/modules/video_capture/**` |
| 参考实现 (examples) | `examples/**` |
| 核心基础层 (core) | `src/core/**` |
| 引擎层 (engine) | `src/engine/**` |
| 插件层 (plugins/hw) | `src/plugins/**` |
| 编解码(opus) | `src/modules/opus/**` |
| 音频接收(audio_rx) | `src/modules/audio_rx/**` |
| 会话描述层 (sdp) | `src/modules/sdp/**` |
| 视频统计 (video_stats) | `src/modules/video_stats/**` |

而 `src/modules/` 下实际有 **30 个模块**。除上面列到的 4 个，其余 **26 个没有归属** ——
`srtp` / `dtls` / `transport` / `rtp` / `rtx` / `bwe` / `pacing` / `sched` / `sctp` /
`datachannel` / `session` / `assembly` / `audio3a` / `jb` / `jb_strategy` / `net_feedback` /
`net_sim` / `raw_udp` / `h264` / `h265` / `av1` / `vp9` / `nvcodec` / `dtmf` /
`video_bitrate_control` / `video_capture` / `video_frame` / `video_jb` / `video_payload` /
`video_pipeline` / `video_rtcp_feedback` / `video_sdp_attributes` / `video_sink` /
`video_source` / `video_sync` / `web_transport` / `rd_*` 系列。

A5 是**第一个改到这些目录**的切片，所以它是第一个撞上这道墙的。
ADR-078 推进的 A6 / A7（`src/modules/srtp/` 后端）、A8 也会撞同一道墙。

### 为什么此前没暴露

A1–A4 的写集全在 `src/engine/**` 下 —— 那是被声明过的模块。
`engine` 声明了 `src/engine/**`，所以那几片的文件有归属，护栏放行。
**这是运气，不是设计**：护栏只在「恰好有归属」时给出有效信号，
其余时候它对 `src/modules/` 下的其余 26 个模块**完全失明**。

### 一句话

**护栏在 26 个模块上是假阴性 —— 它没在守它们。**

## 2. 决策

### 2.1 决策一：补齐模块声明，不放宽 policy

把 `src/modules/*` 下全部模块补进设计的模块清单 —— **10 个 → 49 个**。

**明确不做**：不改 `policy.yaml` 的 `arch` 段。
`policy.yaml` 目前只有两条 `ask` 级规则（`missing_dependency` / `undeclared_dependency`），
`unmapped_file` 走默认 `deny`。把 `unmapped_file` 降成 `ask` 会**一次性关掉**对全部
49 个模块的归属检查 —— 那等于把护栏拆了，而不是修护栏。

补模块声明是**让设计追上树**；改 policy 是**让树追上设计**。这里是前者。

### 2.2 决策二：依赖声明按真实 include 图补全

模块的「依赖模块」栏原本只写了设计者当时想到的那几个。
例如 `engine` 声明了 `core, sdp, video_stats`，但代码里它实际 include 了 **14 个**模块
（`plugins/hw` / `ice` / `dtls` / `srtp` / `transport` / `rtp` / `rtx` / `audio3a` /
`web_transport` / `video_frame` / `video_sdp_attributes` / …）。

本次按**真实 include 图**（扫全部 `.cpp/.hpp` 的 `#include <nimrtc/...>`）补全全部 49 个模块的依赖声明。

### 2.3 决策三：模块名用「中文职责 (短标识)」格式

依赖名的解析规则（`core/arch/resolve.ts`）：先按**精确模块名**匹配，再按
**括号里的短标识**匹配（`moduleAliases()`，短标识须是 `词` / `词-词` 形状，
允许 `/`）。

所以模块名必须写成 `中文职责 (short_id)` —— 括号在**末尾**、里面是**标识符**。
写成 `short_id (中文职责)` 会让括号里的中文**不是合法标识符** → 没有短名 →
依赖解析不上 → 报「未知模块」。

依赖栏里写**裸短标识**（`core` / `srtp` / `plugins/hw`），不写完整模块名。

### 2.4 决策四：`src/modules/` 之外的目录不补

`interop/` / `scripts/` / `tests/` / `docs/` 等目录**不在**设计的模块清单里，
它们的文件仍然「无归属」。**这是有意的**：

`core/arch/guard.ts` 的 `filterDesignScopedDeviations()` 只把
「落在**设计模块声明过的文件范围里**的无归属」算作设计的账
（ADR-073 §3.2 的设计范围裁剪）：

> 设计压根没提 `tools/`，`tools/a.py` 无归属与这份设计无关。

所以这些目录的无归属**不会**拦住任何切片 —— A5 门禁报「文件无归属×1」时，
那个 ×1 正是 `srtp.hpp`（在 `src/modules/srtp/**` 下、属于设计范围、且无模块认领）。

**如果将来某个切片要改 `scripts/` 或 `interop/` 下的文件**，那时再单独决定
是补模块声明还是放行 —— 不在本次范围内。

## 3. 结果

| 指标 | 补齐前 | 补齐后 |
|---|---|---|
| 设计声明的模块数 | 10 | **49** |
| `unknown_module` 偏离 | 65 | **0** |
| `undeclared_dependency` 偏离 | 143 | **0** |
| `unmapped_file`（设计范围内） | 404 | **0** |
| `unmapped_file`（设计范围外，仍不管） | — | 108（`interop/` `scripts/` 等） |
| 与切片写集相关的偏离 | ×1（deny，拦住 A5） | **0** |

护栏重新变成**可判定的**：现在它守得住 `src/modules/` 下的每一个模块，
而不只是在 `src/engine/**` 下守得住。

## 4. 顺带修掉的两个真问题

### 4.1 A5 的 switch 在 GCC/Clang 上会编译失败

`src/modules/srtp/src/srtp.cpp` 的 `to_lib_profile()`：

```cpp
switch (suite) {
    case CryptoSuite::Aes128CmSha1_80: ...
    case CryptoSuite::Aes256CmSha1_80: ...
}                    // ← 没有 default，没有覆盖全部枚举
```

加 `Sm4Gcm` 之后，`-Wswitch` 会报 `enumeration value 'Sm4Gcm' not handled in switch`。
本工程 `NIMRTC_WARNINGS_AS_ERRORS` 默认 **ON** —— 也就是**编译直接失败**。

**MSVC 不把这条当 error**（那是 level-4 告警），所以 Windows 上的门禁 build 是绿的。
门禁在 Windows 上**漏掉了**这个跨平台编译失败。

A5 已补最小 `case`（落 `srtp_profile_aes128_cm_sha1_80` 兜底，**不实现 SM4 行为** ——
国密后端由 A6 承接）。详见 `specs/slices/v1-gm-srtp-suite.md` §实施发现。

### 4.2 A5 原本没有验收测试

门禁②要求验收目标存在，而 A5 的规格没写验收测试、写集里也没有验收目录。
已补 `tests/acceptance/v1-gm-srtp-suite/acceptance.test.cjs`（10 条判据逐条对应），
写集相应扩充。

## 5. 后果

- **正面**：`src/modules/` 下 26 个模块从此纳入架构护栏；A6/A7/A8 不再撞同一道墙；
  「未声明依赖」这个信号重新变得有意义（现在归零 = 依赖图与代码一致）。
- **负面（可接受）**：设计的模块数从 10 涨到 49，正文变长。这是**如实反映**——
  这个工程本来就有 49 个模块单元。
- **需要注意**：设计正文（`docs` 里的 markdown）现在是**真源**，
  `.zelto/design/<id>.json` 里的 `modules` 只是缓存（`deriveModules()` 以正文为准）。
  本次改模块名时直接改了正文并重新 `design confirm`；`zelto design patch`
  只支持改字段（文件路径 / 依赖模块），**不支持改模块名** —— 这是个待补的能力。

## 6. 未决

- `interop/` / `scripts/` 下要不要也建模块声明（当前不管，见 §2.4）—— 留给第一个
  要改这些目录的切片决定。
- `zelto design patch` 补 `--rename-module` 能力（见 §5 负面注意事项）。
