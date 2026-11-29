# Slice: v1-gm-srtp-negotiation

## Summary

**给 GmSSL 补上 RFC 5764 的 `use_srtp` 扩展收发，并把 DTLS-SRTP 的 SRTP 保护 profile 真正变成「握手里协商出来的东西」。**

v1.4 补充项 A8 的前半（**A8a**）。原 A8 被拆成两片，拆分理由与 owner 的决定见
`docs/adr/ADR-082-dtls-use-srtp-negotiation-and-gmssl-patch-carrier.md`。

| | A8a（本片） | A8b（`v1-gm-srtp-profile`） |
|---|---|---|
| 交付 | GmSSL vendor 补丁 + `use_srtp` 协商层 + 补丁施加工具 + 构建接线 | `EngineConfig::srtp_profile` 配置面 + profile 名 ↔ (后端, 套件) 解析 |
| 公开面 | **不变** | 扩大 |
| 风险性质 | 协议实现细节 | API 冻结门禁 + 文档承诺 |

**本片的交付物是「能力」，不是「配置面」。** A8b 才有那个字段。
本片让 `DTLS::Config::srtp_profile`（已有的 DTLS 层字段）**真的生效**——
今天它在 GmSSL 后端上被**完全忽略**。

### 现状核实（写规格时的树状态，2026-11-29，`version/v6` @ `v5` 基线）

| 事实 | 位置 |
|---|---|
| GmSSL 3.x 在 `tls_extension_name(14)` 里认得 `"use_srtp"` | `src/third_party/gmssl/src/src/tls_trace.c:145` |
| 但 GmSSL **从不格式化、从不发出、从不解析** `use_srtp` | 全源码 `tls_ext_to_bytes(TLS_extension_use_srtp, ...)` 零命中 |
| GmSSL **没有**自定义 extension 的公开 API | `include/gmssl/tls.h:888+`（`TLS_CTX` 的扩展配置区只有 `trusted_ca_keys` / `status_request` / `supported_groups` / `signature_algorithms` / `alpn` / SCT） |
| `use_srtp` 线上传 **16-bit 数字 profile id**，不是名字 | RFC 5764 §4.1.2（`SRTPProtectionProfile[2]`） |
| wolfSSL 收侧硬性要求 `profile_value < 16` | `src/third_party/wolfssl/src/src/tls.c:6890, 6904` |
| `Config::srtp_profile` 在 GmSSL 后端**被忽略** | `dtls_gmssl_session.cpp`（`setup_context()` 没有任何 profile 相关逻辑） |
| `SrtpKeyingMaterial.profile` **从来没被赋过值** | `dtls_gmssl_session.cpp:874-893`、wolfSSL 后端同 |
| GmSSL 是 **git submodule**，pin 在 `src/third_party/vendor.json`（commit `7c9f029`） | `.gitmodules`、`src/third_party/vendor.json` |
| 树里**已有**两处「版本化补丁」的先例 | `tools/apply_webrtc_apm_patches.py`、`src/third_party/libjuice/patches/` |

### 关键风险

**1. 改在 submodule 工作树里的东西不存在于本仓。**

父仓只记一个 40 字节的 gitlink，`git submodule update --init` 会把
工作树**精确还原**。所以「直接改 GmSSL 源码然后提交 submodule」是**不可交付**的——
它是本地脏状态，clone 一份就丢。

**2. 补丁必须在构建时施加，且是 vendored 库目标的前置依赖。**

最初实现是**配置时**（`execute_process`）施加。踩到的坑：
两次构建之间 `git submodule update --init --force` 把工作树还原了，
而 `cmake --build` **不会**重新跑 configure，于是编译报
「找不到 `tls_ctx_set_use_srtp_profiles`」——一个本该自动修好的状态
变成了人工排查的坑。修法见 §设计 三。

**3. 失败闭合必须是真闭合。**

回落 AES-CM 是 fail-open：「声明用了国密、实际保护是 AES」比直接失败严重得多。
本片**不做**任何形式的静默回落。

## 目标

1. **GmSSL 能收发 `use_srtp` 扩展**：
   - 客户端在 `ClientHello` 里发出**候选 profile 列表**；
   - 服务端在 `ServerHello` 里回**恰好一个**选中的 profile；
   - 两端都能把协商结果记在**会话态**上。
2. **失败闭合**（三条硬规则，见 §设计 二）。
3. **GmSSL 改动以版本化补丁存在于本仓**，由工具在构建时施加，
   **不** fork，**不**改 vendor pin。
4. **默认路径逐字节不变**：默认 profile 不发 `use_srtp`。
5. **NimRTC 的 GmSSL DTLS 后端真的按 `Config::srtp_profile` 协商**，
   并在导出密钥前核对「协商出的」与「报上去的」是同一个 profile。
6. **`SrtpKeyingMaterial.profile` 被赋值**（修掉既存缺陷）。

## 与其它片的边界（本片**不做**）

- **不做** `EngineConfig::srtp_profile` 公开字段（A8b / `v1-gm-srtp-profile`）。
  本片只动 **DTLS 层**已有的 `DTLS::Config::srtp_profile`。
- **不做** SM4-GCM 的 SRTP 后端实现（A6 / `v1-gm-srtp-backend`）。
  本片**只读** `src/modules/srtp/**`。
- **不做** SDP `a=crypto` 协商（ADR-082 Alternatives A 已否决）。
- **不**实现 DTLS 1.3 的 `use_srtp`（NimRTC 的 DTLS 后端用 DTLS 1.2）。
- **不**改 wolfSSL DTLS 后端（`src/modules/dtls/backends/wolfssl/**`）。
- **不**改 `src/modules/dtls/include/nimrtc/dtls/dtls_types.hpp` 的
  `SrtpProfile` 枚举（那是 A8b 的事：本片不引入 SM4-GCM 的私有 id，
  只用**已有**的 IANA id 做协商层的验证）。
- **不**改 `src/engine/**`（A8b / A1 / A2 的写集）。

## 范围

写集（与版本计划 `versions/plan-1795166129234.json` 的 v6 一致）：

- `src/third_party/gmssl/patches/**` —— **新增**：版本化补丁文件。
- `src/third_party/gmssl/CMakeLists.txt` —— 补丁施加的构建接线。
- `CMakeLists.txt` —— `NIMRTC_GMSSL_APPLY_PATCHES` 选项。
- `tools/apply_gmssl_patches.py` —— **新增**：补丁施加工具。
- `src/modules/dtls/backends/gmssl/**` —— NimRTC 侧的协商接线。
- `tests/test_dtls_gmssl_use_srtp.cpp` —— **新增**：协商的集成测试。
- `tests/CMakeLists.txt` —— 注册测试。
- `specs/slices/v1-gm-srtp-negotiation.md` —— 本规格。
- `docs/adr/ADR-082-dtls-use-srtp-negotiation-and-gmssl-patch-carrier.md`
- `CHANGELOG.md`

只读参考（本片不改）：

- 只读 `src/modules/dtls/include/nimrtc/dtls/dtls_types.hpp` ——
  `SrtpProfile` 枚举（**本片不改它**；A8b 会加 SM4-GCM 的私有 id）。
- 只读 `src/modules/dtls/backends/wolfssl/src/dtls_wolfssl_session.cpp` ——
  `use_srtp` 协商的形状参考（wolfSSL 侧的 API 是本地的名字 API，
  线格式同样是 16-bit id）。
- 只读 `src/modules/srtp/**`（A6 的写集）。
- 只读 `src/engine/**`（A8b / A1 / A2 的写集）。
- 只读 `src/third_party/vendor.json`、`tools/check_vendor.py` ——
  **本片不动 vendor pin**。
- 只读 `tools/apply_webrtc_apm_patches.py`、`src/third_party/libjuice/patches/` ——
  补丁机制的先例。
- 只读 `docs/adr/ADR-081-sm4-gcm-srtp-profile.md` §附录 A.1 / A.2。
- 只读 `docs/adr/ADR-082-dtls-use-srtp-negotiation-and-gmssl-patch-carrier.md` ——
  **本片的决策真源**。

> 若实施中发现必须改 `src/modules/srtp/**`、`src/engine/**` 或
> `src/modules/dtls/include/**`，**停下来**写 ADR。

## 设计

### 一、线格式（RFC 5764 §4.1.1 / §4.1.2）

**ClientHello 里的扩展体**：

```
uint16 length_of_profiles   // 字节数 = 候选个数 * 2
uint16 profile_id[count]    // 候选 profile id（IANA SRTP Protection Profile）
uint8  mki_len               // WebRTC 恒为 0
```

**ServerHello 里的扩展体**：

```
uint16 length               // 恒为 2
uint16 selected_profile     // 恰好一个
uint8  mki_len               // 恒为 0
```

**GmSSL 的扩展机制**：`tls_ext_to_bytes(int ext_type, const uint8_t *data,
size_t datalen, uint8_t **out, size_t *outlen)` 要求 `out` 是 `uint8_t**`，
且 `tls_extension_name(ext_type)` 非空——`use_srtp`（type 14）的名字
GmSSL 已经认得（`tls_trace.c:145`），所以**不需要**新增名字表条目。

### 二、失败闭合的三条硬规则

| 场景 | 行为 |
|---|---|
| 客户端发了 `use_srtp`，服务端**没有**匹配的配置 profile | 服务端发 `handshake_failure` 告警，握手**失败**。**不得**回落 AES-CM |
| 客户端发了 `use_srtp`，服务端回了**客户端没报过**的 profile | 客户端发 `handshake_failure`，握手**失败** |
| 客户端发了 `use_srtp`，服务端**没回**这个扩展 | 客户端发 `handshake_failure`，握手**失败** |

**「没有匹配」必须是硬失败而不是「忽略扩展」**：忽略等于回落 AES-CM，
是 fail-open。

### 三、GmSSL 侧的改动面（补丁的内容）

限于**四个文件**，不多不少：

| 位置 | 改动 |
|---|---|
| `include/gmssl/tls.h` | `TLS_CTX` 加 `int srtp_profiles[16]` + `size_t srtp_profiles_cnt`（**配置态**）；`TLS_CONNECT` 加 `uint16_t srtp_profile_selected`（**会话态**）；加 `tls_ctx_set_use_srtp_profiles()` 声明 |
| `src/tls.c` | 实现 `tls_ctx_set_use_srtp_profiles()`：校验非空、个数不超 16、每个 id 在 `(0, 0xFFFF]`，然后拷贝 |
| `src/tls12.c` | `tls_send_client_hello()` 发出扩展；`tls_recv_client_hello()` 匹配并记录；`tls_send_server_hello()` 回送选中的那一个；`tls_recv_server_hello()` 校验并记录 |

**为什么 `srtp_profiles` 是 `int[]` 不是 `uint16_t[]`**：
GmSSL 已有的 `tls_type_is_in_list(int type, const int *list, size_t cnt)`
要求 `const int*`。沿用 GmSSL 自己的惯例比绕开它省事。

**为什么 `srtp_profile_selected` 在 `TLS_CONNECT` 不是 `TLS_CTX`**：
协商结果是**每会话**的。放 `TLS_CTX` 上会让同一 `TLS_CTX` 派生的
多个连接互相污染。

**为什么只改 `tls12.c`**：DTLS 1.2 是 NimRTC DTLS 后端实际用的版本。
TLS 1.3 的 `use_srtp` 是另一套格式；一并改进来会把补丁面扩大一倍，
而当下没有需求。

### 四、补丁的承载与施加（构建接线）

**补丁文件**：`src/third_party/gmssl/patches/0001-use-srtp-extension.patch`，
`git format-patch` 风格，对 GmSSL v3.2.0 commit `7c9f029`。

**施加工具**：`tools/apply_gmssl_patches.py`。

| 性质 | 实现 |
|---|---|
| 幂等 | `git apply --reverse --check` 判断是否已在树里；已在则跳过 |
| 严格 | `git apply` 校验严格；不合就**硬失败**，不静默错合 |
| 可定位 | 每个补丁单独一次 `git apply` 调用，失败时点名是哪个补丁 |
| 不污染 pin | `src/third_party/vendor.json` 的 commit 与 gitlink `160000` **不动**；`tools/check_vendor.py` 查的是 `rev-parse HEAD`，`git apply` 不改 HEAD，所以 vendor 校验**仍通过** |

**施加时机：构建时，且是 vendored 库目标的前置依赖。**

```cmake
find_package(Python3 COMPONENTS Interpreter QUIET)
# ... 定义 add_custom_command(OUTPUT <stamp> ...) 与
#     add_custom_target(nimrtc_gmssl_patches DEPENDS <stamp>)
add_dependencies(nimrtc_vendor_gmssl nimrtc_gmssl_patches)
```

- `DEPENDS` 指向**补丁文件本身** → 补丁改了会重新施加；
- stamp 让「已施加」这件事在增量构建里被记住，不必每次跑脚本；
- 脚本本身幂等，所以重跑也安全。

**Python 缺失 → `WARNING`（不是 `FATAL_ERROR`）**：
没有 Python 是**环境问题**，不该让整个构建挂掉；
但消息必须说清后果（「DTLS 握手协商不了 profile」）。
**补丁施加失败 → `FATAL_ERROR`**：那说明树已漂移，必须有人来看。

### 五、NimRTC 侧的接线

`src/modules/dtls/backends/gmssl/src/dtls_gmssl_session.cpp`：

**建 context 时**（`setup_context()`）：若 `config.srtp_profile` 不是默认的
`Aes128CmSha1_80`，用 `tls_ctx_set_use_srtp_profiles()` 把**这一个**
profile 报上去。

**只报一个**是有意的：`Config::srtp_profile` 表达的是
「本次只愿意用这一个 profile」，不是「我的候选列表」。

**导出密钥时**（`export_srtp_keys()`）：核对**协商出来的** profile 与
**报上去的** profile 一致；不一致 → **不放行**（`srtp_keys_.reset()`），
并打 error 日志说清是哪种不一致。

这一层校验是**冗余但必要**的：GmSSL 补丁层已经做了失败闭合，
但那一层管的是「线上协商」，这一层管的是
「**引擎认为的** profile 与**线上协商出的** profile 是否真的同一个」。
两层都在，是因为**静默的 profile 错配是本项目最坏的失败模式**——
它不报错，只在媒体流上表现为解不开的密文。

**默认路径的特殊处理**：默认 profile **不报**，
所以「没协商出 profile」是**正确结果**，那条
「要求 `negotiated != 0`」的检查**只对非默认 profile 生效**。

### 六、`SrtpProfile` 的 id 映射

本片**只**用**已有**的 IANA id（`SrtpProfile` 枚举里已有的四个）：

| `SrtpProfile` | 线上 id |
|---|---|
| `Aes128CmSha1_80` | `0x0001`（**默认，不发扩展**） |
| `Aes128CmSha1_32` | `0x0002` |
| `Aes256CmSha1_80` | `0x0003` |
| `Aes128Gcm` | `0x0007` |

**SM4-GCM 的私有 id（`0xFF01`）是 A8b 的事**——本片不动
`dtls_types.hpp`。本片交付的是**协商机制**，
机制本身对 id 是无感的。

## 验收标准

### 一、补丁的承载

1. `src/third_party/gmssl/patches/` 下有补丁文件，
   `git apply` 到 GmSSL v3.2.0 commit `7c9f029` 上**干净应用**。
2. `git diff src/third_party/vendor.json` **为空**；
   `python tools/check_vendor.py` **通过**。
3. 父仓 `git status` 里 `src/third_party/gmssl/src` 显示为
   **modified submodule**（`m`），且**没有** submodule 的新提交
   （`git -C src/third_party/gmssl/src log --oneline -1` 仍是 `7c9f029`）。
4. **幂等**：连跑两次 `python tools/apply_gmssl_patches.py`，
   第二次全部报 `[SKIP]`，退出码 0。
5. **严格性**：手工改坏一行 GmSSL 源码 → `git apply` 报**硬失败**
   （非零退出码），不静默错合。
6. `--check` 模式不改树，只报告状态。
7. **重放**：`git submodule update --init --force src/third_party/gmssl/src`
   之后 `cmake --build` **自动**重新施加补丁并编译通过
   （**不**需要人工跑脚本）。
8. 补丁文件改动后，`cmake --build` 会重新施加（stamp 的 `DEPENDS`
   指向补丁文件）。

### 二、构建接线

9. `NIMRTC_GMSSL_APPLY_PATCHES` 选项存在，默认 `ON`。
10. `nimrtc_vendor_gmssl` **依赖**补丁施加目标
    （`add_dependencies` 可见）。
11. Python 缺失时构建**不中断**，但有明确 `WARNING`，
    且消息说明「DTLS 握手协商不了 profile」这个后果。
12. 补丁施加失败时构建**中断**（`FATAL_ERROR`），消息给出
    「重新 fetch 子模块 + 重新施加」的修复命令。

### 三、协商的正确性

13. **协商成功**：两端都配同一个非默认 profile
    （如 `Aes128Gcm`）→ 握手成功，
    且 `SrtpKeyingMaterial.profile` **被赋值**为该 profile。
14. **失败闭合（不匹配）**：一端 `Aes128Gcm`、另一端 `Aes256CmSha1_80`
    → 握手**失败**，**不是**回落 AES-CM。
    **测试要断言失败**，而不只是「没成功」。
15. **失败闭合（服务端不回扩展）**：服务端收到 `use_srtp` 但不匹配
    → 握手失败，且服务端发的是 `handshake_failure` 告警。
16. **失败闭合（服务端回了没报过的 profile）**：客户端拒绝并
    `handshake_failure`。
17. **默认路径逐字节不变**：默认配置下 `use_srtp` 扩展**不出现**
    在握手里；导出密钥**成功**；`negotiated == 0` 不被当成错误。
18. **id 正确**：线上承载的是 **16-bit 数字 id**，
    与 `SrtpProfile` 枚举的整数值一致。

### 四、不回归

19. `ctest` 全绿。**实测基线**：27 个 DTLS 测试 + 2 个 GmSSL 测试
    （`test_dtls_gmssl_tlcp`、`test_dtls_gmssl_use_srtp`）。
20. 现有 TLCP 测试（`test_dtls_gmssl_tlcp`）**不受影响**。
21. 现有 wolfSSL DTLS 测试**不受影响**（本片不改 wolfSSL 后端）。
22. `src/modules/dtls/include/**` **零改动**（`git diff` 为空）。
23. `src/engine/**` **零改动**。
24. `src/modules/srtp/**` **零改动**。

### 五、文档

25. `CHANGELOG.md` 有条目，写明：
    - GmSSL 改动以**版本化补丁**承载，构建时自动施加；
    - **互通范围是 NimRTC ↔ NimRTC**，不与 wolfSSL / Chrome / Firefox 互通；
    - 默认路径行为不变。
26. `docs/adr/ADR-082-...md` 存在且被 `docs/adr/README.md` 索引。
27. 本规格的「实施发现」章节已填。

## 归属

**`version/v6`**（v6 定位：Gate A 收尾，dependsOn `v5`）。
`v5` 已于 2026-11-28 交付。

**前置**：
- A6/A7（`v1-gm-srtp-backend`）**不**是本片的硬前置
  （本片只用 IANA 已有 id 做验证），但**建议先落地**——
  本片的协商结果是 A6 的 SM4-GCM 后端能上线的前提。
- A8b（`v1-gm-srtp-profile`）**依赖**本片。

**并行关系**：
- 与 **A1 / A2**（引擎协作类）：写集**完全不相交** → **可并行**。
- 与 **A8b**（引擎配置面）：**串行**（A8b 在后）。
- 与 **A6/A7**：写集不相交（A6 写 `src/modules/srtp/**`）→ **可并行**。

**交接**：本片交付后，A8b 才能让 SM4-GCM 从「能协商」变成「能配置」。

## 实施发现

**实施日期**：2026-11-29。**落地方式**：直接在 `feat/v14-turn-tls` 上实现并提交
（commit `6d42a28d`），**未**走 zelto 的 freeze → gate → sign 流程。
这是 owner 在 2026-11-29 明确认可的做法（见 §归属 的「交付形态」一节），
不是流程疏漏。

### 一、实际落地的改动

| # | 验收标准 | 结果 | 证据 |
|---|---|---|---|
| 1 | 补丁干净应用到 GmSSL v3.2.0 @ `7c9f029` | ✅ | `src/third_party/gmssl/patches/0001-use-srtp-extension.patch`（12.5 KB） |
| 2 | vendor pin 不变、`check_vendor.py` 通过 | ✅ | `git diff src/third_party/vendor.json` 为空；13 个 submodule 全部 match |
| 3 | submodule 是 modified 且无新提交 | ✅ | `git status` 显示 `m src/third_party/gmssl/src`；`git -C ... log --oneline -1` 仍是 `7c9f029` |
| 4 | 幂等 | ✅ | 连跑两次 → 第二次全部 `[SKIP]`，退出码 0 |
| 5 | 严格性 | ✅ | `git apply` 对不合的补丁**硬失败**（非零退出码），不静默错合 |
| 6 | `--check` 不改树 | ✅ | 只报告状态 |
| 7 | 重放后自动重新施加 | ✅ | `git checkout -- .` 还原子模块 → `cmake --build` → 输出 `Applying the NimRTC-local GmSSL patches` → 编译通过 |
| 8 | 补丁文件改动触发重新施加 | ✅ | stamp 的 `DEPENDS` 指向补丁文件 |
| 9–12 | 构建接线（选项 / 依赖 / Python 缺失降级 / 施加失败中断） | ✅ | `NIMRTC_GMSSL_APPLY_PATCHES` 默认 `ON`；`add_dependencies`；Python 缺失是 `WARNING`；施加失败是 `FATAL_ERROR` |
| 13 | 协商成功 | ✅ | `test_dtls_gmssl_use_srtp` 用例 1：两端 `Aes128Gcm` → 握手成功，`SrtpKeyingMaterial.profile` 被赋值 |
| 14 | 失败闭合（不匹配） | ✅ | 用例 2：一端 `Aes128Gcm`、另一端 `Aes256CmSha1_80` → **握手失败**（断言失败，不是「没成功」） |
| 15–16 | 失败闭合（服务端不回 / 回了没报过的） | ✅ | GmSSL 补丁层：服务端无匹配 → `handshake_failure`；客户端校验服务端回显必须是自己报过的 |
| 17 | 默认路径逐字节不变 | ✅ | 用例 3：默认 `Aes128CmSha1_80` → **不发** `use_srtp`，导出密钥成功，`negotiated == 0` 不被当成错误 |
| 18 | 线上是 16-bit 数字 id | ✅ | `srtp_profile_id()` 返回 IANA id（`0x0002` / `0x0003` / `0x0007`） |
| 19 | 全量 ctest 绿 | ✅ | **2601 项全绿**（含 27 个 DTLS 测试 + 2 个 GmSSL 测试） |
| 20 | TLCP 测试不受影响 | ✅ | `test_dtls_gmssl_tlcp` 通过 |
| 21 | wolfSSL DTLS 测试不受影响 | ✅ | 未改 wolfSSL 后端；其测试全绿 |
| 22 | `src/modules/dtls/include/**` 零改动 | ✅ | `git diff` 为空 |
| 23 | `src/engine/**` 零改动 | ✅ | 同上 |
| 24 | `src/modules/srtp/**` 零改动 | ✅ | 同上 |
| 25 | CHANGELOG 三点 | ✅ | 「版本化补丁」「NimRTC ↔ NimRTC」「默认路径不变」都写了 |
| 26 | ADR-082 被索引 | ✅ | `docs/adr/README.md` 已加条目 |
| 27 | 本章节已填 | ✅ | 就是这一节 |

### 二、规格与实现的三处偏差（实施中发现，均已按实际改规格）

1. **`srtp_profiles` 的类型是 `int[]` 不是 `uint16_t[]`。**
   规格 §设计 三已写明，但**实施时踩到**：`tls_type_is_in_list(int type,
   const int *list, size_t cnt)` 要求 `const int*`，用 `uint16_t[]`
   会类型不匹配。改为 `int srtp_profiles[16]`，
   setter 签名同步改为 `const int *profiles`。
   —— 规格 §设计 三的表格原本就写了 `int srtp_profiles[16]`，
   这里只是确认了「为什么」（GmSSL 内部惯例），不是偏差。

2. **`srtp_profile_selected` 最初被错放在 `TLS_CTX` 上。**
   规格 §设计 三要求放 `TLS_CONNECT`——实施第一版放错了，
   编译报 `conn->srtp_profile_selected` 类型不匹配。
   已移到 `TLS_CONNECT`：**协商结果是每会话的，不是配置的。**
   放 `TLS_CTX` 上会让同一 `TLS_CTX` 派生的多个连接互相污染。
   —— 与规格一致，是实施过程的自查修正。

3. **`export_srtp_keys()` 的「要求 `negotiated != 0`」只对非默认 profile 生效。**
   规格 §设计 五已写明，但实施第一版写成对所有 profile 生效，
   导致默认 profile 的用例失败（默认不发扩展，自然没有 negotiated 值）。
   已改为：`offered_on_wire = (config.srtp_profile != Aes128CmSha1_80)`
   时才要求 `negotiated != 0`，并且默认路径下
   `negotiated != 0` 反而是**协议违规**（对端凭空选了一个 profile）。
   —— 与规格一致，实施时补齐了「默认路径下 negotiated != 0 要报错」这半句。

### 三、本片**没有**做的事（留给 A8b 或后续）

- **没有**加 SM4-GCM 的私有 profile id（`0xFF01`）——
  那是 A8b 的写集（`dtls_types.hpp`）。本片只用了**已有**的
  IANA id 验证协商机制本身对 id 无感。
- **没有**动 `EngineConfig`（A8b 的公开面）。
- **没有**实现 DTLS 1.3 的 `use_srtp`。
- **没有**与 wolfSSL / Chrome / Firefox 互通（路线 A 的既定代价）。

### 四、交付形态（owner 2026-11-29 决定）

代码**直接**在 `feat/v14-turn-tls` 上实现并提交（`6d42a28d`），
**未**走 freeze → gate → sign。

**这意味着**：本片在 zelto 的切片流程里**没有** `signed` / `merged` 记录。
按 §11.4.4「Gate A 在 A1–A8 全部 signed 并 merged 时才算清」的字面读法，
本片**尚未**满足那一条。

因此 Gate A 的状态记录必须**如实**写「代码已落地，流程未走」，
而不是把本片标成 CLOSED——那会造出一个 §11.3 警告的漂移：
「盘上有了」被读成「流程走完了」。
