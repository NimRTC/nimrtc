# Slice: g1-gm-srtp-e2e

## Spec

**SM4-GCM 到今天为止的证据全是单元级的：后端自己的向量（V1–V8），加上一张解析表的映射断言。没有任何一次运行让两个引擎真正握手出 `SRTP_SM4_GCM`、装上 SM4-GCM 的 SRTP 密钥、保护媒体、再由对端解出来。**

本片（计划 `docs/plan/v1.4x-svc-send-and-gm-interop-plan.md` §2 的 **G1**）交付这一份端到端证明，外加它的负向对照：profile 不匹配的一对引擎必须在会话建立期以**可诊断的具名错误**失败，**绝不**静默地用 AES 保护媒体（ADR-081 §3 的 fail-closed 要求）。

来源：只读 `docs/plan/v1.4x-svc-send-and-gm-interop-plan.md` §2 G1、§4 G1 行、§5 G1-1；
只读 `docs/adr/ADR-081-sm4-gcm-srtp-profile.md`；
只读 `docs/adr/ADR-082-dtls-use-srtp-negotiation-and-gmssl-patch-carrier.md`。

## Summary

G1 收口：两端 NimRTC 引擎以 `srtp_profile = "SRTP_SM4_GCM"` 完成 DTLS 握手、装 SM4-GCM 密钥、媒体往返；不匹配的一对在建立期具名失败。

## 目标

1. **正向**：两个 `NimRTCEngine` 实例，配置 `srtp_profile = "SRTP_SM4_GCM"`，通过真实的
   SDP offer/answer 交换与真实的回环 UDP 传输完成 ICE + DTLS（GmSSL 后端）握手，
   DTLS 层协商出 `SrtpProfile::Sm4Gcm`（私有 id `0xFF01`），引擎把密钥装进
   `"gmssl-sm4"` 的 SM4-GCM SRTP 后端。
2. **媒体往返**：至少音频。发送侧送入一帧已知载荷，接收侧拿到的载荷与送入的**逐字节相同**
   （protect → unprotect 走的是引擎自己的调用点，不是直接调 SRTP 后端）。
3. **非中继**：媒体走直连的回环 host 候选对，没有 TURN 中继。
4. **负向对照一（握手期不匹配）**：一端 `SRTP_SM4_GCM`、另一端
   `SRTP_AES128_CM_SHA1_80` → 握手**失败**，两端都**没有**装上 SRTP 密钥，
   接收侧**收不到任何媒体**，失败以**具名**的形式上报。
5. **负向对照二（配置期未知名）**：`srtp_profile = "SRTP_BOGUS"` →
   `open()` 失败并返回 `core::kEngineInvalidParam`，错误信息**点名**这个 profile。
6. **只在这两个构建选项关闭时跳过**：`NIMRTC_ENABLE_SRTP_SM4_GCM` 或
   `NIMRTC_ENABLE_DTLS_GMSSL` 为 OFF 时，用例以 `GTEST_SKIP()` 报出**具体的跳过理由**，
   而不是失败；默认构建因此不变、仍然全绿。

## 与其它片的边界（本片**不做**）

- **不做** CI 接线（计划 **G2**）—— 本片只交付测试本身；`gmssl-vendored` 作业
  加 `-DNIMRTC_ENABLE_SRTP_SM4_GCM=ON` 并跑它是 G2。
- **不做** 文档收口（计划 **G3**）—— 只读 `docs/api/engine_config.md` 与
  只读 `CHANGELOG` 里「NimRTC ↔ NimRTC interop only」的完整表述归 G3；
  本片只加一条 `CHANGELOG.md` 的交付记录。
- **不做** 第三方互通验证（与任何国密产品、与 wolfSSL / Chrome / Firefox）——
  ADR-081 §Open questions 1 已决：互通对象是同样跑 NimRTC 的对端。
- **不做** DTLS 1.3 的 `use_srtp`（ADR-082 §Out of scope）。
- **不做** `src/modules/srtp/**` 的任何改动 —— SM4-GCM 后端已存在
  （只读 `sm4gcm_backend.cpp`，`NIMRTC_ENABLE_SRTP_SM4_GCM` 门控）。
  **若端到端测试暴露了后端缺陷，那是一个单独的条目**（见 §风险 三），
  本片不顺手修它，也不把它塞进本片写集。
- **不做** profile 解析表、DTLS 协商层、`EngineConfig` 的改动 —— 它们都已交付
  （`v1-gm-srtp-profile` / `v1-gm-srtp-negotiation` / `v1-gm-srtp-backend`）。

> **只读清单**（分开成条，避免只读作用域扩散）：
>
> - 只读 `docs/plan/v1.4x-svc-send-and-gm-interop-plan.md` —— 本片所属计划
> - 只读 `docs/adr/ADR-081-sm4-gcm-srtp-profile.md` —— profile 语义与 fail-closed 的真源
> - 只读 `docs/adr/ADR-082-dtls-use-srtp-negotiation-and-gmssl-patch-carrier.md` —— 协商路线与互通范围
> - 只读 `src/engine/src/engine_srtp_profile.cpp` —— 解析表（`SRTP_SM4_GCM` → `gmssl-sm4` / `Sm4Gcm` / `dtls::SrtpProfile::Sm4Gcm`）
> - 只读 `src/engine/src/transport_manager.cpp` —— `maybe_install_srtp_keys()` 的 profile 一致性检查与 salt 切长
> - 只读 `src/engine/include/nimrtc/engine/engine.hpp` —— `EngineConfig::srtp_profile` 与 `CallStateReport` 的形状
> - 只读 `tests/test_dtls_gmssl_use_srtp.cpp` —— DTLS 协商层的既有证据（本片不复测它，只在其上做端到端）
> - 只读 `tests/test_engine_control_channel.cpp` —— 两引擎 SDP 交换 + 真实 socket 的既有写法
> - 只读 `src/modules/srtp/src/sm4gcm_backend.cpp` —— 被证明的后端（本片不修改）
> - 只读 `src/modules/srtp/tests/test_srtp_sm4gcm.cpp` —— 既有单元级向量 V1–V8（本片不重复它们）
> - 只读 `tools/apply_gmssl_patches.py` —— 构建期施加 GmSSL 补丁的工具（本片依赖它，不改它）
> - 只读 `src/third_party/gmssl/patches/**` —— `use_srtp` 补丁的载体
> - 只读 `CHANGELOG.md` 的既有内容（它在写集里，本片要加一行）

## 范围

写集：

- `src/engine/tests/**`（新增端到端用例；若放在这里则在本目录的 `CMakeLists.txt` 注册）
- `tests/CMakeLists.txt`（注册新测试目标，仅在这两个选项都 ON 时）
- `tests/test_*.cpp`（新增的端到端测试，例如 `tests/test_engine_srtp_sm4gcm_e2e.cpp`）
- `CHANGELOG.md`（G1 交付记录）
- 只读 `specs/slices/g1-gm-srtp-e2e.md`（本文件：实施结束时由人补「实施发现」，agent 不改它）

**不**包含：`src/modules/srtp/**`、`src/modules/dtls/**`、`src/engine/src/**`、
`src/engine/include/**`、`tests/acceptance/**`。若实施中必须改它们，**停下来**并单开条目。

## 设计

### 一、测试的形态：真引擎、真握手、真保护

测试必须是**引擎级**的：两个 `NimRTCEngine`，用公开 API 交换 SDP（`create_offer()` /
`process_remote_sdp()`），在回环 UDP 上跑 ICE 与 DTLS，然后走引擎自己的媒体发送与
接收路径。

**禁止**在测试里直接调用 SRTP 后端（`sm4gcm_backend` / `SrtpSession::protect`）。
直接调后端就退回单元级了，而单元级已经存在（V1–V8）。本片要证明的是**引擎把它们接起来**。

参照形状（不是复制）：
- `tests/test_engine_control_channel.cpp::TwoEnginesExchangeControlMessagesOverTheRawUdpControlPath`
  是「两引擎 + 真 UDP + SDP 交换」的既有写法；
- `src/engine/tests/test_engine_audio_device.cpp` 是「真引擎 + 假采集/播放设备」的音频写法。

媒体可以走假采集 / 假播放设备（`audio_source_name` / `audio_sink_name` 指向测试内注册的
假插件），但 **DTLS 与 SRTP 必须是真的**（GmSSL DTLS 后端 + `gmssl-sm4` SRTP 后端）：
被证明的正是这两者之间的接缝。

### 二、配置

```cpp
EngineConfig cfg{};
cfg.srtp_profile      = "SRTP_SM4_GCM";
cfg.dtls_name         = "gmssl";          // 真实 DTLS 后端（需要 NIMRTC_ENABLE_DTLS_GMSSL）
cfg.transport_name    = "udp";            // 或测试用的回环 ICE 传输
cfg.srtp_backend_name = "";               // 或默认：profile 决定后端
// 不设 TURN server -> 非中继
```

证书：与 `tests/test_dtls_gmssl_use_srtp.cpp` 相同的 SM2 证书生成方式
（`gmssl sm2keygen` / `gmssl certgen`）。**`gmssl.exe` 必须在 PATH 上**
（Windows 上 `build/gmssl-bin/Debug`，见只读 `AGENTS.md`）。

### 三、观测点

正向用例要断言的是**关系**，不是各自的值（`v1-gm-srtp-profile` §实施发现 十 的教训）：

| 观测 | 断言 |
|---|---|
| DTLS 两侧协商的 profile | 两侧都是 `SrtpProfile::Sm4Gcm`（`0xFF01`），且**相等** |
| 引擎解析的 profile | 等于协商的那个（不是两个独立断言） |
| SRTP 会话的 suite | `srtp::CryptoSuite::Sm4Gcm` |
| SRTP 后端 id | `"gmssl-sm4"` |
| 接收侧收到的载荷 | 与发送侧送入的载荷**逐字节相同** |
| 中继 | 传输统计里没有 TURN 中继候选对（直连 host） |

### 四、负向对照一：握手期不匹配

一端 `SRTP_SM4_GCM`，另一端 `SRTP_AES128_CM_SHA1_80`。

预期（ADR-082 §Decision 一 的 fail-closed 三条）：
- 握手**失败**（`DtlsState::Failed`）；
- 两端**都没有**可用的 SRTP keying material，都没有安装 SRTP 密钥；
- 接收侧**收不到**任何媒体（没有「用 AES 保护、对端恰好解开」的路径）；
- 失败被**具名**上报：`CallStateReport.failure == CallFailure::kDtlsFailed`，
  `failure_reason == "dtls-handshake-failed"`（既有词汇，不发明新字符串），
  且引擎的 error 日志/回调**点名两个 profile**，让根因可查。

> 若实施时发现既有错误面**不足以**点名 profile（例如日志里只有一句泛泛的
> 「握手失败」），那是 `src/engine/src/**` 的缺陷，**单开条目**，本片不越界修。

### 五、负向对照二：配置期未知名

`srtp_profile = "SRTP_BOGUS"` → `open()` 返回非零，错误码 `core::kEngineInvalidParam`，
错误信息里出现 `SRTP_BOGUS`。这正是只读 `transport_manager.cpp` 的解析失败分支
（已存在），本片只是把它钉在端到端测试里。

### 六、跳过与失败

- 构建选项 OFF（`NIMRTC_ENABLE_SRTP_SM4_GCM` 或 `NIMRTC_ENABLE_DTLS_GMSSL`）：
  目标仍然编译，每个用例第一行 `GTEST_SKIP() << "NIMRTC_ENABLE_SRTP_SM4_GCM is OFF: ...
  (or NIMRTC_ENABLE_DTLS_GMSSL) -- the SM4-GCM end-to-end proof needs both";`
  —— **这是唯一的跳过条件**。
- `gmssl.exe` 不在 PATH：**失败**（不是跳过），并给出明确的 setup 指引。
  跳过会让证明静默消失，而只读 `AGENTS.md` 已经说明这是环境问题、可修复。
  理由写进测试注释。

## 验收标准

1. 两个引擎都以 `srtp_profile = "SRTP_SM4_GCM"` 配置时，DTLS 握手成功，且两侧 `SrtpKeyingMaterial::profile` 都是 `SrtpProfile::Sm4Gcm` 并彼此相等。
   验证方式：`tests/test_engine_srtp_sm4gcm_e2e.cpp` 的 gtest 断言。
2. 握手协商出的 profile 与引擎解析出的 profile 相同时，SRTP 密钥确实被安装，且安装后的 suite 是 `srtp::CryptoSuite::Sm4Gcm`、后端 id 是 `"gmssl-sm4"`（不是「两个值相等但都不装」）。
   验证方式：gtest 断言 + 安装后媒体可解。
3. 通过引擎发送路径送入一段非平凡的已知音频载荷（例如 320 字节伪随机序列，避免全零）后，接收路径取回的载荷与送入的逐字节相同且非空。
   验证方式：gtest 断言。
4. 会话配置里不设 TURN 时，媒体在直连 host 候选对上传送，传输统计/会话视图里没有 relay 候选对。
   验证方式：gtest 断言。
5. 一端 `SRTP_SM4_GCM`、另一端 `SRTP_AES128_CM_SHA1_80` 时，DTLS 握手失败，两端都没有安装 SRTP 密钥，且接收侧收到的媒体计数为 0（没有任何「用 AES 保护、对端恰好解开」的路径）。
   验证方式：gtest 断言。
6. 上述不匹配的失败被上报为 `CallFailure::kDtlsFailed` 且 `failure_reason == "dtls-handshake-failed"`，同时错误文本点名两个 profile。
   验证方式：捕获 `set_on_call_state` 与 `set_on_error`，断言字段与文本。
7. `srtp_profile = "SRTP_BOGUS"` 时，`open()` 返回非零，错误码是 `core::kEngineInvalidParam`，错误消息包含 `SRTP_BOGUS`。
   验证方式：gtest 断言。
8. 当 `NIMRTC_ENABLE_SRTP_SM4_GCM` 或 `NIMRTC_ENABLE_DTLS_GMSSL` 为 OFF 时，本片每个用例都以 `GTEST_SKIP` 结束，且跳过理由字符串里出现对应的选项名。
   验证方式：在默认构建里跑该目标，观察 skip 输出。
9. `gmssl.exe` 不在 PATH 时，本片用例失败并给出 setup 指引，而不是跳过。
   验证方式：在去掉 PATH 的环境里跑一次。
10. 不传任何新构建选项时，`cmake` 配置成功，且全量 `ctest` 的结果与 1.4 现状一致（新目标全部 skip，不引入新失败）。
    验证方式：`ctest --test-dir build -C Debug` 的摘要行。
11. 在 `-DNIMRTC_ENABLE_SRTP_SM4_GCM=ON -DNIMRTC_ENABLE_DTLS_GMSSL=ON` 的构建里，本片测试目标全绿，且 `ctest -R srtp` 不回归。
    验证方式：定向 ctest 运行。
12. `CHANGELOG.md` 有一条 G1 条目，写明这是 NimRTC ↔ NimRTC 的端到端证明，且不暗示与第三方互通。
    验证方式：diff `CHANGELOG.md`。

## DoD

- 在 `-DNIMRTC_ENABLE_SRTP_SM4_GCM=ON -DNIMRTC_ENABLE_DTLS_GMSSL=ON`（`gmssl.exe` 在 PATH）下：

  ```powershell
  $env:PATH = "$PWD\build\gmssl-bin\Debug;$env:PATH"
  ctest --test-dir build -C Debug -R srtp --output-on-failure
  ```

  绿，且包含本片新增的端到端用例。
- 默认构建（两个选项都不传）配置成功、全量 `ctest` 与改动前一致（新目标全 skip，无新失败）。
- 写集之外零改动（`git diff --stat` 只列出 §范围 的文件）。

## 不做的事

见 §与其它片的边界。另：

- 不重复 V1–V8 的向量测试（它们在 `src/modules/srtp/tests/test_srtp_sm4gcm.cpp`）。
- 不重复 `test_dtls_gmssl_use_srtp` 的三条协商用例（它是协商层的证明；
  本片在其上证明**引擎 + 媒体**）。
- 不做性能/吞吐测量（S4 是另一条线）。
- 不做视频（音频是下限；视频若免费则顺带，不作为验收标准）。

## 风险

1. **GmSSL 补丁必须由构建施加**：`use_srtp` 扩展的收发来自
   `src/third_party/gmssl/patches/` 的版本化补丁，由 `tools/apply_gmssl_patches.py`
   在构建期施加（ADR-082 §Decision 二）。子模块被 `git submodule update --force`
   还原后，下一次构建会自动重放补丁；若补丁施加失败是 `FATAL_ERROR`，
   若 Python 缺失则只是 `WARNING`（此时握手协商不了 profile，端到端用例会失败）。
   测试注释里要写明这条因果。
2. **profile 的 DTLS id 是私有的 `0xFF01`**，只有同样跑 NimRTC 协商层的对端能接受。
   wolfSSL 收侧硬性要求 `profile_value < 16`，Chrome / Firefox 只认 IANA 的 AES profile。
   所以本片的正向用例**只能**是 NimRTC ↔ NimRTC；任何「与外端点互通」的断言都是错的。
3. **端到端可能暴露后端缺陷**：若 SM4-GCM 后端在真实引擎路径上有缺陷（例如 salt 长度、
   key 方向、nonce 构造），本片会红。**那是好消息**，但修复属于**另一个条目**：
   本片写集不含 `src/modules/srtp/**`。记录缺陷、让它红，不越界修。
4. **`gmssl.exe` 环境**：证书生成依赖它；CI 上由 G2 负责把 `build/gmssl-bin/Debug`
   放进 PATH。本片在本地用它，缺失即失败（见 §设计 六）。
5. **ICE 时间**：真实 UDP 上的握手需要轮询等待（有界）。用「轮询到条件成立或超时」，
   不 sleep 固定时长；超时必须有诊断信息（两端的 ICE / DTLS 状态）。

## Checklists

- [ ] 端到端测试文件（引擎级，真 DTLS + 真 SRTP）
- [ ] `tests/CMakeLists.txt` 注册（两选项都 ON 才建目标）
- [ ] 正向：握手 + 密钥安装 + 音频载荷恒等
- [ ] 负向一：不匹配 → 握手失败、无密钥、无媒体、具名上报
- [ ] 负向二：未知名 profile → `kEngineInvalidParam`
- [ ] 唯一跳过条件（构建选项 OFF）已落实并带理由字符串
- [ ] 默认构建全量 `ctest` 不变
- [ ] `CHANGELOG.md` 条目
- [ ] §实施发现

## 归属

**1.4.x 线的 G1 片**（只读 `v1.4x-svc-send-and-gm-interop-plan.md` §2 G1，
里程碑 M6）。依赖已交付的三片：`v1-gm-srtp-backend`（A6/A7）、
`v1-gm-srtp-negotiation`（A8a）、`v1-gm-srtp-profile`（A8b）。
后续 G2（CI leg）依赖本片。

## 实施发现

（实施结束时填写：实际测试放在哪个文件、握手耗时、媒体路径的入口、
`gmssl.exe` 环境的表现、以及是否暴露了后端缺陷。）
