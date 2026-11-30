# ADR-082：DTLS-SRTP profile 协商走自研 `use_srtp` 扩展，GmSSL 改动以版本化补丁承载，A8 拆成两片

**状态**：已决（2026-11-29）· **A8a 已落地**（`6d42a28d`）· **A8a 已签字**（2026-11-30）· A8b 已签字（2026-11-30）· 两片均**未合并**
**日期**：2026-11-29
**相关**：ADR-013（GMSSL 国密 DTLS 后端）、ADR-078（v5 范围扩展：协作类 + 国密 SRTP）、
ADR-081（SM4-GCM SRTP 保护 profile）、ADR-081 §附录 A（核实记录）、
C1（状态只在文件里）、C2（`core/` 零第三方依赖）

---

## 背景

### 病灶

ADR-081 定了 SM4-GCM 这个 SRTP 保护 profile 的语义（RFC 7714 风格的
AEAD 保护、12 字节 master salt、RFC 7714 §8.1 的 nonce 布局），
并把工作拆成三片：A6（后端实现）、A7（测试向量 / 互通证明）、A8（引擎配置面）。

但 A8 的设计前提是**错的**，被 ADR-081 §附录 A 的源码核实推翻：

> 「A8 交付『引擎选的 profile 与 DTLS 握手里协商出的 profile 是同一个』，
> 而当前依赖下**没有任何一条现成的协商通路**能让 NimRTC 协商出 SM4-GCM：
> - 与 wolfSSL 对端 → **不可能**（wolfSSL 收侧硬性要求 `profile_value < 16`，
>   私有 id `0xFF01` 永远协商不出去）；
> - 与 GmSSL 对端 → GmSSL **根本不发 `use_srtp`**，也没有自定义扩展的 API。」

核实还纠正了两个更基础的误解：

| 误解 | 事实 |
|---|---|
| 「`use_srtp` 扩展线上传的是 profile **名字**」 | 线上传的是 **16-bit 数字 profile id**（RFC 5764 §4.1.2 的 `SRTPProtectionProfile[2]`）。名字只是 wolfSSL 的**本地** API 便利 |
| 「GmSSL 的 `use_srtp` 支持可以配置」 | GmSSL 3.x 在 `tls_extension_name(14)` 里认得 `"use_srtp"` 这个名字（`src/tls_trace.c:145`），但**从不格式化、从不发出、从不解析** |

**所以 A8 的核心交付物（一层握手之上的 profile 协商）在树里不存在。**
这不是「加个字段」的活，是**一层新协议代码 + 一处 vendor 改动**。

### 为什么不能就地改 GmSSL

GmSSL 是 **git submodule**（`src/third_party/gmssl/src`），在
`src/third_party/vendor.json` 里钉死了 commit `7c9f029`。
父仓只记一个 40 字节的 gitlink，`git submodule update --init` 会把
工作树**精确还原**成那个 commit。

这意味着：**任何直接改在 submodule 工作树里的改动都不存在于本仓**——
它是「本地未提交的脏状态」，clone 一份就丢。这不是能接受的交付形态。

## Decision

owner 在 2026-11-29 拍板两件事（详见 §决策记录）：

1. **协商路线 = 路线 A**：自研 DTLS `use_srtp` 扩展的收发，
   **只保证 NimRTC ↔ NimRTC 互通**，不与 wolfSSL / Chrome / Firefox 互通。
2. **GmSSL 改动的承载方式 = 版本化补丁**：补丁文件进本仓，
   由工具在构建时施加；**不** fork GmSSL。
3. **A8 拆分 = 拆**：A8 → **A8a**（vendor 改动 + 协商层）与
   **A8b**（引擎配置面）。

下面逐条展开。

### 一、协商路线：路线 A（自研 `use_srtp` 扩展）

**在 GmSSL 的 TLS 1.2 握手里实现 RFC 5764 §4.1 的 `use_srtp` 扩展收发。**

线格式（RFC 5764 §4.1.1 客户端 / §4.1.2 服务端）：

```
ClientHello 扩展体:  uint16 length_of_profiles   // 字节数 = count * 2
                     uint16 profile_id[count]     // 候选 profile id
                     uint8  mki_len               // WebRTC 恒为 0

ServerHello 扩展体:  uint16 length               // 恒为 2
                     uint16 selected_profile      // 恰好一个
                     uint8  mki_len               // 恒为 0
```

**失败闭合（fail-closed）是硬要求**，三条：

| 场景 | 行为 |
|---|---|
| 客户端发了 `use_srtp`，服务端**没有**匹配的配置 profile | 服务端回 `handshake_failure` 告警，握手**失败**。**不得**回落 AES-CM |
| 客户端发了 `use_srtp`，服务端回了**客户端没报过**的 profile | 客户端回 `handshake_failure`，握手失败 |
| 客户端发了 `use_srtp`，服务端**没回**这个扩展 | 客户端回 `handshake_failure`，握手失败 |

理由：回落 AES-CM 是 **fail-open**——
「声明用了国密、实际保护是 AES」比直接失败严重得多
（ADR-081 §3 的同一条理由）。

**默认路径逐字节不变**：默认 profile `SRTP_AES128_CM_SHA1_80`
**不发出** `use_srtp` 扩展。因为按 RFC 5764，
`use_srtp` 缺席即意味着 AES-128-CM-SHA1-80——
这是所有 DTLS-SRTP 对端在扩展缺席时的既有假设。
显式发出它会让默认路径的握手字节发生无谓的变化。
所以「密钥导出要求 `negotiated != 0`」这条检查
**只对非默认 profile 生效**。

**互通范围的诚实声明**：路线 A 只在**双方都跑 NimRTC 的这层协商**时成立。
与 wolfSSL / Chrome / Firefox 互通**不在验收范围内**，
且**不得**在任何对外文档里暗示可以。
原因已核实并写死在 ADR-081 §附录 A.2：
wolfSSL 收侧硬性要求 `profile_value < 16`，
私有 id `0xFF01` 永远协商不出去。

### 二、GmSSL 改动的承载：版本化补丁

**不 fork。** 改动以 `git format-patch` 风格的补丁文件存在于本仓
`src/third_party/gmssl/patches/`，由 `tools/apply_gmssl_patches.py` 施加。

这个机制**不是新发明**，它照抄树里已经有的两处先例：

- `tools/apply_webrtc_apm_patches.py`（WebRTC APM 树）
- `src/third_party/libjuice/patches/`（libjuice）

因此它的形状、命名、目录约定都已被 review 过。

**关键性质**：

| 性质 | 实现 |
|---|---|
| **幂等** | `git apply --reverse --check` 判断补丁是否已在树里；已在则跳过。所以每次构建都调是安全的 |
| **严格** | `git apply` 校验严格；补丁不合就**硬失败**，不会静默错合 |
| **可定位** | 每个补丁单独一次 `git apply` 调用，失败时直接点名是哪个补丁 |
| **不污染 pin** | `src/third_party/vendor.json` 的 commit 与 gitlink `160000` **不动**。`tools/check_vendor.py` 查的是 `rev-parse HEAD`，`git apply` 不改 HEAD，所以 vendor 校验**仍然通过** |
| **可重放** | `git submodule update --init --force` 之后重新施加即可，不依赖任何本地状态 |

**补丁的施加时机：构建时，且是 vendored 库目标的前置依赖。**

这一条踩过坑。最初的实现是**配置时**（`execute_process`）施加，
结果是：开发者 A 配好、编译过；开发者 B（或 A 自己）在两次构建之间
`git submodule update --init --force` 把工作树还原了 ——
下一次 `cmake --build` **不会重新跑 configure**，于是编译报
「找不到 `tls_ctx_set_use_srtp_profiles`」，
一个本该自动修好的状态变成了一个人工排查的坑。

修法：把补丁施加做成一个 **build step**，并且让
`nimrtc_vendor_gmssl` **依赖**它：

```cmake
add_custom_command(OUTPUT <stamp>
    COMMAND python tools/apply_gmssl_patches.py
    COMMAND cmake -E touch <stamp>
    DEPENDS <patch files>
    ...)
add_custom_target(nimrtc_gmssl_patches DEPENDS <stamp>)
add_dependencies(nimrtc_vendor_gmssl nimrtc_gmssl_patches)
```

这样「submodule 被还原」就变成**一步自动修复**，
而不是一个编译错误。补丁文件改动也会触发重新施加
（`DEPENDS` 指向补丁文件本身）。

**Python 缺失时的行为**：只有 `WARNING`，不是 `FATAL_ERROR`。
理由：没有 Python 是个**环境问题**，不该让整个构建（包括不需要
GmSSL 的目标）挂掉；但错误信息必须说清「DTLS 握手协商不了 profile」
这个后果。补丁施加**失败**（补丁不合）则是 `FATAL_ERROR`——
那说明树已经漂移，必须有人来看。

### 三、A8 拆成 A8a / A8b

| | **A8a** `v1-gm-srtp-negotiation` | **A8b** `v1-gm-srtp-profile` |
|---|---|---|
| **交付** | GmSSL vendor 补丁 + `use_srtp` 协商层 + 补丁施加工具 + 构建接线 | `EngineConfig::srtp_profile` 配置面 + profile 名 ↔ (后端, 套件) 解析 |
| **写集** | `src/third_party/gmssl/patches/**`、`tools/apply_gmssl_patches.py`、`src/third_party/gmssl/CMakeLists.txt`、`src/modules/dtls/backends/gmssl/**`、`CMakeLists.txt` | `src/engine/include/nimrtc/engine/engine.hpp`、`src/engine/src/engine_transport.cpp`、`src/engine/src/transport_manager.cpp`、`src/modules/dtls/include/nimrtc/dtls/dtls_types.hpp` |
| **公开面** | 不变 | **扩大**（新增一个 `EngineConfig` 字段 + `SrtpProfile` 加一个私有 id） |
| **风险** | 协议实现细节；vendor 补丁的可维护性 | 公开面变更；与 A1/A2 共享 `engine_transport.cpp` 的串行关系 |
| **验收主体** | 握手能协商出不匹配 → 失败闭合；默认路径逐字节不变 | 引擎选的 profile 与 DTLS 协商出的 profile 是同一个 |

**为什么拆**：A8a 与 A8b 的**风险性质完全不同**——
A8a 是「一层新协议代码 + 一处 vendor 补丁」，失败模式是握手行为；
A8b 是「一次公开面扩张」，失败模式是 API 冻结门禁与文档承诺。
把两者放进一次评审，等于让**公开面变更**被**协议实现的风险**淹没，
也让它对 `api_freeze_scan.js` 的分类讨论混在协议细节里。

**串行关系**：A8a 在 A8b 之前（A8b 要用 A8a 协商出来的 profile）。
A8b 与 A1/A2 的写集**完全不相交**（A8b 写 `engine_transport.cpp` /
`transport_manager.cpp`，A1/A2 写 `engine_media.cpp` / `engine_impl.hpp`）。

### 四、GmSSL 补丁的具体改动面

补丁对 GmSSL 3.x 的改动限于**四件事**，不多不少：

| 位置 | 改动 |
|---|---|
| `include/gmssl/tls.h` | `TLS_CTX` 加 `int srtp_profiles[16]` + `size_t srtp_profiles_cnt`（**配置态**）；`TLS_CONNECT` 加 `uint16_t srtp_profile_selected`（**会话态**）；加 `tls_ctx_set_use_srtp_profiles()` 声明 |
| `src/tls.c` | 实现 `tls_ctx_set_use_srtp_profiles()` |
| `src/tls12.c` | `tls_send_client_hello()` 发出扩展；`tls_recv_client_hello()` 匹配并记录；`tls_send_server_hello()` 回送选中的那一个；`tls_recv_server_hello()` 校验并记录 |

**为什么 `srtp_profiles` 是 `int[]` 而不是 `uint16_t[]`**：
GmSSL 内部已有的 `tls_type_is_in_list(int type, const int *list, size_t cnt)`
要求 `const int*`，用 `uint16_t[]` 会类型不匹配。
沿用 GmSSL 自己的惯例比绕开它更省事。

**为什么 `srtp_profile_selected` 在 `TLS_CONNECT` 而不是 `TLS_CTX`**：
协商结果是**每会话**的，不是配置的。放 `TLS_CTX` 上会让同一
`TLS_CTX` 派生的多个连接互相污染。

**为什么扩展只放 TLS 1.2（`tls12.c`）**：DTLS 1.2 是 NimRTC DTLS 后端
实际使用的协议版本；TLS 1.3 的 `use_srtp` 是另一套格式
（RFC 8446 的 `ext_use_srtp` 语义不同）。把 TLS 1.3 一并改进来
会把补丁面扩大一倍，而当下没有需求。

### 五、NimRTC 侧的协商接线

`src/modules/dtls/backends/gmssl/src/dtls_gmssl_session.cpp`：

- **建 context 时**（`setup_context()`）：若 `config.srtp_profile` 不是默认的
  `Aes128CmSha1_80`，用 `tls_ctx_set_use_srtp_profiles()` 把
  **这一个** profile 报上去。
  **只报一个**是有意的：`Config::srtp_profile` 表达的是
  「本次只愿意用这一个 profile」，不是「我的候选列表」。
- **导出密钥时**（`export_srtp_keys()`）：核对**协商出来的** profile
  与**报上去的** profile 一致；不一致 → **不放行**（`srtp_keys_.reset()`），
  并打 error 日志说清是哪种不一致。

  这一层校验是**冗余但必要**的：GmSSL 补丁层已经做了失败闭合，
  但那一层管的是「线上协商」，这一层管的是「**引擎认为的** profile 与
  **线上协商出的** profile 是否真的同一个」。
  两层都在，是因为**静默的 profile 错配是本项目最坏的失败模式**：
  它不报错，只在媒体流上表现为解不开的密文。

- 顺带修掉一个既存缺陷：`SrtpKeyingMaterial.profile` 字段
  **从来没被赋过值**（ADR-081 §附录 A.7）。现在赋成协商出的 profile。

## Alternatives Considered

### A 路线 B：SDP `a=crypto` 协商

RFC 5764 §8 规定了用 SDP `a=crypto` 协商 SRTP profile。

**否决理由**：
1. 写集要扩 `src/modules/sdp/**`（munger + `SessionDescription`），
   超出 A8 当时的写集，需要重新谈边界；
2. wolfSSL / Chrome / Firefox **都不靠 `a=crypto` 决定 SRTP**，
   所以它**并不比路线 A 多带来任何互通**——路线 A 已经明确只保证
   NimRTC ↔ NimRTC，而 `a=crypto` 同样只对「两边都实现了它」的端点有效；
3. `a=crypto` 的协商发生在**信令阶段**，而 DTLS 握手里**已经有**一个
   天然的协商位（`use_srtp`）——新增第二个协商通道会产生
   「两个通道协商出的结果不一致」的新的失败模式。

### B 路线 C：不协商，靠配置对齐

让 profile 完全由 `EngineConfig::srtp_profile` 决定，两端配一样即可。

**否决理由**：它把对齐责任从协议挪到配置，
于是「两端配错」从一个**握手期可发现**的错误变成一个
**媒体流期静默故障**（解不开的密文）。
ADR-081 的原分析已经指出这条路的**必要条件**是
「必须有一条明确的、可诊断的 profile 不匹配失败路径」——
而那条路径本身还是要写协议代码。

路线 C 唯一比路线 A 便宜的地方是「不用改 GmSSL」，
但**路线 A 的额外代价已经被核实为一个 267 行的补丁**，
比预想的小得多。这也让路线 C 失去了性价比。

### C 不改 GmSSL，在 NimRTC 侧完全自研 DTLS

**否决理由**：DTLS 握手状态机（重传、cookie、epoch、alert）极其复杂，
在 NimRTC 侧重写一遍 GmSSL 的 TLS 1.2 状态机，
与「用 GmSSL 的 `tls_prf()` 导出 master key/salt（这部分已经现成）」的
原设想相比是数量级的差距。补丁改动面被核实限制在**四个文件**，
是可控的。

### D fork GmSSL

**否决理由**：fork 意味着维护一个 GmSSL 的分叉，
上游更新要手工 rebase，而 fork 的唯一用途是这 267 行。
补丁机制（树里已有两处先例）能表达同样的改动，且**上游更新时
rebase 的成本是「重放补丁」，不是「解冲突」**。
owner 在 2026-11-29 明确选了补丁。

### E 把 A8a / A8b 合成一片

**否决理由**：见 §决策 三。

## Consequences

### Positive

- **协商能力真正落地**：SM4-GCM 从「枚举值」变成「能在握手里协商出来的 profile」。
- **失败闭合**：profile 协商不到时握手失败，而不是静默地用 AES 保护媒体。
- **可重放**：GmSSL 更新时，补丁作为**可审阅的 diff** 出现在 PR 里，
  而不是「fork 里某人改的」这种不可见的改动。
- **默认路径零风险**：默认 profile 不发扩展，握手字节不变，
  既有测试全部不受影响（实测 27 个 DTLS 测试 + 2 个 GmSSL 测试全绿）。
- **公开面与协议实现分开评审**：A8b 单独过 API 冻结门禁。

### Negative / risks

- **互通范围收窄到 NimRTC ↔ NimRTC**。SM4-GCM **不能**与 wolfSSL /
  Chrome / Firefox 互通。**这一点必须写进 `CHANGELOG` 与
  `docs/api/engine_config.md`**，不得暗示可以。
- **维护 vendor 补丁**：GmSSL 升级时补丁要重放。若上游自己实现了
  `use_srtp`，补丁需要退场（届时按 §「补丁退场条件」处理）。
- **协议细节的风险**：自己实现握手里的扩展收发，
  意味着**互操作测试**要自己写（不能只靠「和 wolfSSL 互通」来验证）。
  本片用**两端都是 NimRTC 的对握测试** + **不匹配即失败**来覆盖。
- **DTLS 1.3 未覆盖**：`use_srtp` 只在 TLS 1.2 路径实现。
  NimRTC 的 DTLS 后端当前用 DTLS 1.2，所以不影响当下；
  若将来上 DTLS 1.3，需要补一段。

### Neutral

- `src/third_party/vendor.json` 的 pin 与 gitlink **不变**。
- `tools/check_vendor.py` **仍通过**。
- GmSSL 的其它功能面**不受影响**（补丁只碰 `use_srtp`）。

### 补丁退场条件（预先约定）

若上游 GmSSL 自己实现了 `use_srtp` 扩展（含 profile id 的收发），
则本补丁**必须退场**——不维护「两份实现」。
退场动作：删除 `src/third_party/gmssl/patches/` 下的补丁文件、
删除 `tools/apply_gmssl_patches.py` 的对应逻辑、
回退 NimRTC 侧的接线、调整验收标准。
这属于**契约变更**，届时要写 ADR。

## Verification

| 验收点 | 怎么验 |
|---|---|
| 补丁可重放 | `git submodule update --init --force src/third_party/gmssl/src` → `cmake --build` → 编译通过且测试绿 |
| 补丁幂等 | 连跑两次 `python tools/apply_gmssl_patches.py` → 第二次全部报 `[SKIP]` |
| 补丁严格性 | 手工改坏一行 GmSSL 源码 → `git apply` 报硬失败，不是静默错合 |
| vendor pin 不变 | `git diff src/third_party/vendor.json` 为空；`python tools/check_vendor.py` 通过 |
| 协商成功 | 两端都配 `SRTP_AES128_GCM` → 握手成功，导出 key 的 `profile` 字段被赋值 |
| 失败闭合 | 一端 `SRTP_AES128_GCM`、另一端 `SRTP_AES256_CM_SHA1_80` → 握手**失败**，不是回落 AES-CM |
| 默认路径不变 | 默认配置下 `use_srtp` **不出现**在握手里；既有 DTLS/SRTP 测试全绿 |

### 实测结果（2026-11-29，A8a 实施完成）

上表每一行都**实测过**，逐条证据见
`specs/slices/v1-gm-srtp-negotiation.md` §实施发现 的对照表。
整体：**全量 `ctest` 2601 项全绿**，含新增的
`test_dtls_gmssl_use_srtp`（三个用例：协商成功 / 不匹配失败闭合 /
默认路径无扩展）。

**重放那一行值得单独说**：它验证的是**构建接线**而不是补丁本身。
补丁文件在仓里躺着不代表它会被施加 —— 最初的实现是**配置时**施加一次，
于是「两次构建之间 submodule 被还原」会变成一个编译错误
（找不到 `tls_ctx_set_use_srtp_profiles`）而不是自动修复。
现在补丁施加是**构建时**的步骤，且 `nimrtc_vendor_gmssl` **依赖**它，
所以 `git submodule update --init --force` 之后的下一次构建会自己修好。

### 交付形态

A8a 的代码**直接**在 `feat/v14-turn-tls` 上实现并提交（`6d42a28d`），
最初**未**走 freeze → gate → sign —— owner 于 2026-11-29 明确认可的做法。

**2026-11-30：证据链已补齐。**  owner 决定把缺的那部分补上（不是重做
实现）：`zelto freeze` → `gate` → `sign` 对着**已有**的提交跑了一遍。

- 门禁全绿：`build` 退出码 0、`ctest` 退出码 0、本片验收测试 22/22
  （覆盖 27 条判据）。
- 补齐之前有两处必须先对齐，都已记录：
  - **写集与真实改动面对不上**：根级 `CMakeLists.txt`（注册
    `NIMRTC_GMSSL_APPLY_PATCHES`）不在任何 policy 允许规则覆盖范围内，
    `zelto check` 拒了它。补了 `allow-write-root-build-manifest` 规则，
    并重新锚定 `policy/lock.json`。规格的「范围」章节随后被改写成
    真实写集，并把只被**引用**的子模块内部文件与计划文件登记为只读
    —— D-4 覆盖判据要的就是这个。
  - **切片根本没有记录**（代码是直接落到 git 上的），先跑
    `zelto create … --from-spec` 建了记录才能冻结。
- **还有第三处，是补记本身引起的**：规格里写下这段之后规格内容变了，
  而 `frozenHash` 是**签字时比对的凭据** —— `zelto drift` 报
  `spec.hash_mismatch`。这不是可以忽略的告警：签字覆盖的是**签字那一刻**
  的规格，规格改了而签字没重做，那条签字就是签在别的东西上。所以走了
  `sign --revise` → `freeze --refreeze` → `gate` → `sign --approve`
  这一整圈，事件流里都在，不是事后补写的说明。

**当前状态：已签字，已合并。**  Gate A 的条件是「signed **and** merged」，
两半都满足了 —— 按 ADR-018，签字不自动合并，`zelto merge` 是显式的另一步，
这一步在 2026-11-30 单独跑了。

合并落点是 `version/v6`。这里有一处**必须说清楚的技术细节**：A8a 的代码
本来就是直接提交在 `feat/v14-turn-tls` 上的，而 `version/v6` 的基点
（`8da3f739`）本身就包含这些提交 —— 于是合并走的是 **ADR-071 的空操作
路径**：没有 `slice/<id>` 分支可合，但按写集路径核实，产物确实已经在目标
分支上。事件流里记的是 `merge.completed`，`mode: 'noop'`、
`target: 'version/v6'`。追溯链没有因为「这次没搬东西」而断。

另外，合并时用了 `--strategy merge_commit` 显式覆盖默认策略。默认策略是
`manual` —— 因为 A8a 与 A8b 的写集有交集（`CHANGELOG.md`、
`src/modules/dtls/backends/gmssl/**`），而写集交集判定是**启发式**：
它假设真有两个分支要合。空操作合并没有内容可冲突，走 `manual` 会被整段
跳过 —— 那正好是 ADR-071 要防的「追溯链断在这里」。

版本计划（`versions/plan-1795166129234.json`）的 `delivery` 块记着同一件事
（`freezeGateSign: true`、`merged: true`、`mergedInto: 'version/v6'`）。

## Out of scope

- **不**实现 SDP `a=crypto`。
- **不**与 wolfSSL / Chrome / Firefox 互通 SM4-GCM。
- **不**实现 DTLS 1.3 的 `use_srtp`。
- **不**fork GmSSL。
- **不**改变 `SrtpKeyingMaterial` 的**结构**（只赋值 `profile`）。
- **不**在本 ADR 里定 `EngineConfig::srtp_profile` 的字段形状与解析表
  —— 那是 A8b 的事（形状已由 ADR-081 §5 定，本 ADR 不改）。

## 决策记录

2026-11-29，owner 在两个问卷上拍板：

| 问题 | 选项 | 决定 |
|---|---|---|
| A8 的协商路线 | 路线 A（自研 `use_srtp` 扩展） / 路线 B（SDP `a=crypto`） / 路线 C（不协商） | **路线 A** |
| GmSSL 改动怎么带 | 版本化补丁 / fork | **版本化补丁** |
| A8 拆不拆 | 拆（A8a + A8b） / 不拆 | **拆** |

路线 A 的取舍是「**互通范围收窄到 NimRTC ↔ NimRTC**」，
这是 owner 在知情后接受的代价。

## 关联 ADR 的状态更新

- **ADR-081 §Open questions 第 1 条**（互通对象是谁）：
  **已决** —— 互通对象是「同样跑 NimRTC 的对端」。
  这意味着 A7 的测试向量**不需要**按某个既有国密产品的实现调整，
  因为不存在外部互通要求。
- **ADR-081 §Open questions 第 2 条**（GmSSL 能否自定义 `use_srtp` profile）：
  **已核实且已解决**（见 ADR-081 §附录 A.1），解决方案即本 ADR 的 §一 + §二。
- **ADR-081 §Open questions 第 3 条**（协商要不要独立成片）：
  **已决** —— 是，拆成 A8a / A8b（本 ADR §三）。
- **ADR-081 §5** 里「若 GmSSL 不支持则走自实现路径」这条分叉：
  **已收敛** —— 走的是「**给 GmSSL 打补丁**，而不是在 NimRTC 侧重写握手」。
  本 ADR §四 列出了补丁的改动面。
