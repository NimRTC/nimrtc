# Slice: v1-gm-srtp-profile

## Summary

**给引擎加一个「SRTP 保护 profile」的配置面（A8），并让它一路传到 DTLS 的 profile 协商。**

v1.4 补充项 A8（`docs/plan/v1.4-plan.md` §11.4.1；
`docs/plan/post-v1.4-gap-inventory.md` §6.3.4）。
gap inventory 的原话是「与 v1.4 D6 的 connectivity profile 并列」——
D6 已经把 `EngineConfig::connectivity_profile` 做成了**单字段、取枚举值**的形状
（`src/engine/include/nimrtc/engine/engine.hpp:586`），本片沿用那个形状。

**本片的字段语义由 `docs/adr/ADR-081-sm4-gcm-srtp-profile.md` §5 决定**
（字段名、取值、单字段而非多字段的理由）。本片不重新推导。

> **本片已从原 A8 拆出（2026-11-29，owner 决定）**。
> 原 A8 混了两件风险性质完全不同的事：
> 「一层新协议代码 + 一处 vendor 改动」（A8a）与
> 「一次公开面扩张」（A8b）。
> 拆分决定与理由见
> `docs/adr/ADR-082-dtls-use-srtp-negotiation-and-gmssl-patch-carrier.md` §决策 三。
>
> **对本片的直接影响**：
> - §三.6「协商路线：三个选项，owner 决定」**已决** ——
>   **路线 A**（自研 DTLS `use_srtp` 扩展）。
> - **写集去掉** `src/modules/dtls/backends/gmssl/**`（归 A8a）。
> - **新增**对 A8a 的**依赖**：本片消费的「协商能力」由 A8a 交付。
> - **互通范围收窄**：只保证 NimRTC ↔ NimRTC，
>   **不**与 wolfSSL / Chrome / Firefox 互通（ADR-082 §决策 一）。

### 现状核实（写规格时的树状态，2026-11-28，`feat/v14-turn-tls` @ `d537e0ff`）

| 事实 | 位置 |
|---|---|
| `EngineConfig::srtp_backend_name` 已存在，默认 `"libsrtp"` | `engine.hpp:342` |
| `EngineConfig::connectivity_profile` 已存在，默认 `"auto"` | `engine.hpp:586` |
| `EngineConfig::dtls_name` 已存在，默认空 | `engine.hpp:390` |
| **没有** `srtp_profile` 字段 | `engine.hpp`（`grep srtp_profile` 无命中） |
| SRTP profile 在 **DTLS-SRTP**（RFC 5764）里协商，不是引擎内部的事 | `dtls_wolfssl_session.cpp:693` |
| wolfSSL 侧用 `use_srtp` 协商，profile 名来自 `srtp_profile_name(SrtpProfile)` | `dtls_wolfssl_session.cpp:283` |
| **GmSSL 侧完全不协商 profile** | `dtls_gmssl_session.cpp`（`derive_srtp_keys()` 无协商逻辑） |
| GmSSL 后端的 `srtp_profile` 配置被忽略 | 对照 `dtls_wolfssl_session.hpp:65` 的同类注释 |
| **GmSSL 根本不发 `use_srtp`**，也没有自定义 extension 的 API | ADR-081 §附录 A.1 |
| **`use_srtp` 线上传的是 16-bit 数字 id，不是名字** | ADR-081 §附录 A.2（RFC 5764 §4.1.2） |
| **wolfSSL 收侧要求 `profile_value < 16`** → 私有 id `0xFF01` 协商不出来 | ADR-081 §附录 A.2（`wolfssl/src/src/tls.c:6890, 6904`） |
| **NimRTC 的 SDP 层不发 `a=crypto`** | ADR-081 §附录 A.3（`sdp/src/munger.cpp`） |
| `SrtpKeyingMaterial.profile` **从来没被赋过值** | ADR-081 §附录 A.7 |

### 关键风险（本片真正的难点不是加字段）

**SRTP profile 是在 DTLS 握手里协商的，不是在引擎内部选的。**

如果本片只加一个 `EngineConfig::srtp_profile` 字段，让引擎选到了
SM4-GCM 后端，但 DTLS 握手时协商的仍是 `SRTP_AES128_CM_SHA1_80`，
那么结果是：**两端用不同的 profile 保护媒体流**——
引擎选的是 SM4-GCM，对端以为协商的是 AES-CM。
这不会报错，只会在媒体流上表现为解不开的密文。

**所以本片必须同时解决「谁来协商」这个问题**，而不只是「加一个字段」。
这是本片与 A6/A7 的区别：A6/A7 交付的是**能力**，本片交付的是**能力与对端的对齐**。

## 目标

1. **`EngineConfig` 增加 `std::string srtp_profile`**，默认
   `"SRTP_AES128_CM_SHA1_80"`（wire profile 名，不是 seam id ——
   理由见 ADR-081 §5）。
2. **profile 名 ↔ 后端 id 的解析**：引擎据 `srtp_profile` 解析出
   `srtp_backend_name` 与 `CryptoSuite`，二者**必须一致**。
   - `SRTP_AES128_CM_SHA1_80` → 后端 `"libsrtp"` + `Aes128CmSha1_80`
   - `SRTP_SM4_GCM` → 后端 `"gmssl-sm4"` + `Sm4Gcm`
3. **DTLS 侧发出同一个 profile**：DTLS 握手必须协商出**与上面同一个**
   profile。对端不支持时**握手失败**，**不得**静默回落到 AES-CM。
4. **未知 profile 名 → 显式失败**（`open()` 返回非零 / `kEngineInvalidParam`），
   沿用 `srtp_backend_name` 与 `dtls_name` 已有的「未知 id 是硬失败」惯例
   （`engine.hpp:336-341` 的注释：*"the engine does not fall back to libsrtp
   behind the user's back"*）。
5. **默认行为不变**：不设 `srtp_profile` 时，一切与 1.4 现状一致。

## 与其它片的边界（本片**不做**）

- **不做** SM4-GCM 的 SRTP 后端实现（A6 / `v1-gm-srtp-backend`）。
  本片**只读** `src/modules/srtp/**`（除了 `srtp.hpp` 的枚举，本片不改）。
  后端 id `"gmssl-sm4"` 与 profile 名 `"SRTP_SM4_GCM"` 是
  **A6 交付的契约**，本片按契约消费；A6 未落地时本片要有明确的失败路径。
- **不做** 引擎协作类拆分（A1 / A2）—— 写集不相交，可并行。
- **不做** `EngineConfig` 以外的公开面变更（不加第二个字段、不加枚举类型）。
- **不做** SRTP profile 的**重新协商**（mid-call 换 profile）——
  profile 在 `open()` 时定死，**换 profile 要重建引擎**。
- **不做** `use_srtp` 扩展的收发实现（A8a / `v1-gm-srtp-negotiation`）——
  那是 A8a 的交付物，本片**只消费**它。
  本片**不改** `src/modules/dtls/backends/gmssl/**`。
- **不做** GmSSL 的 vendor 补丁与补丁施加工具（A8a）。

## 范围

写集（与版本计划 `versions/plan-1795166129234.json` 的 v6 一致）：

- `src/engine/include/nimrtc/engine/engine.hpp`
- `src/engine/src/engine_transport.cpp`
- `src/engine/src/transport_manager.cpp`
- `src/modules/dtls/include/nimrtc/dtls/dtls_types.hpp` —— **本片写集的一部分**：
  `SrtpProfile` 枚举要加 SM4-GCM 的私有 id（§设计 三.5）。
  这是本片**唯一**动 `src/modules/dtls/include/**` 的理由。
- `tests/acceptance/v1-gm-srtp-profile/**`
- `specs/slices/v1-gm-srtp-profile.md`
- `CHANGELOG.md`

> **写集变更记录（2026-11-29，A8 拆分）**：
> 本片**不再**包含 `src/modules/dtls/backends/gmssl/**` —— 它归 A8a。
> 本片与 A8a 写集不相交，但**串行**（A8a 先落地）。

只读参考（本片不改）：

- 只读 `docs/adr/ADR-081-sm4-gcm-srtp-profile.md` —— **字段语义的真源**（§5）。
- 只读 `src/modules/srtp/include/nimrtc/srtp/srtp.hpp` —— `CryptoSuite` 枚举（A5 已交付）。
- 只读 `src/plugins/include/nimrtc/plugins/srtp_backend.hpp` —— seam 枚举
  （A6 加 `kSm4Gcm=4`）。
- 只读 `src/modules/dtls/backends/wolfssl/src/dtls_wolfssl_session.cpp` ——
  `use_srtp` 协商的形状参考。
- 只读 `src/modules/dtls/include/nimrtc/dtls/dtls_types.hpp:101` ——
  `SrtpProfile` 枚举（DTLS 侧的 profile 取值）。
  **注意：它的值就是 IANA 的 SRTP Protection Profile id**
  （`Aes128CmSha1_80 = 0x0001`、`Aes256CmSha1_80 = 0x0003`、
  `Aes128Gcm = 0x0007`），且它带 `NIMRTC_API_STABLE` 标记。
  **SM4-GCM 在 IANA 没有 id**（ADR-081 §1.1），所以这个枚举要加值
  就必须用**私有保留 id**——这会动一个**公开的 STABLE 头**，
  而它**不在本片的写集里**。见 §设计 三.5。
- 只读 `src/engine/src/engine_media.cpp`、`src/engine/src/engine_impl.hpp` ——
  A1/A2 的写集。
- 只读 `docs/adr/ADR-024-engineconfig-string-ownership.md` ——
  `EngineConfig` 的字符串形状契约（本片新增的字段必须遵守）。
- 只读 `scripts/api_freeze_scan.js`、`scripts/check_api_manifest.py`。

> 若实施中发现必须改 `src/modules/srtp/**` 或 `src/engine/src/engine_media.cpp`，
> **停下来**：前者是 A6/A7 的写集，后者是 A1/A2 的写集。

## 设计

### 一、字段形状

```cpp
// SRTP protection profile (RFC 5764 wire profile name).
// Default = "SRTP_AES128_CM_SHA1_80" (RFC 5764's mandatory profile).
//
// **This is a wire profile name, not a backend id** and not a seam id.
// The three are different namespaces:
//
//   wire profile name        seam id              backend id
//   -----------------------  -------------------  ------------
//   SRTP_AES128_CM_SHA1_80   kAes128CmSha1_80=0   "libsrtp"
//   SRTP_AES128_GCM          kAes128Gcm_128=2     "libsrtp"
//   SRTP_SM4_GCM             kSm4Gcm=4            "gmssl-sm4"
//
// The engine resolves the wire profile name to a (backend, suite) pair
// and **requires them to agree**; the same profile name is what the
// DTLS handshake must negotiate (RFC 5764 `use_srtp`).
//
// Unknown names are a **hard failure** at open() time — the engine
// does not silently fall back to AES-128-CM.
//
// @see docs/adr/ADR-081-sm4-gcm-srtp-profile.md §5.
std::string srtp_profile = "SRTP_AES128_CM_SHA1_80";
```

**为什么是 wire profile 名而不是 seam id 或后端 id**：
- 不用**后端 id**（`srtp_backend_name`）：后端 id 选的是**实现**，
  profile 选的是**协议**。两个 peer 可以用不同的库实现同一个 profile。
- 不用**seam id**（`kAes128CmSha1_80`）：seam id 是进程内的数字，
  不是协议上可协商的东西。
  引擎内部要用名字去查 seam id，两边正好对上。

**为什么不加第二个字段**（「国密开关」）：
ADR-081 §5 的 Alternatives E。`connectivity_profile`（D6）已经证明了
单字段 + 枚举取值的做法更稳；两个旋钮必须保持一致而不一致时无诊断，
是纯粹的负担。

> **修正说明（2026-11-28）**：本节原先还写
> 「而 DTLS 的 `use_srtp` 扩展里传的是**名字**」——
> **那是错的**：`use_srtp` 扩展线上传的是 **16-bit 数字 profile id**
> （RFC 5764 §4.1.2 的 `SRTPProtectionProfile[2]`）。
> 名字只出现在 wolfSSL 的**本地** API
> （`wolfSSL_CTX_set_tlsext_use_srtp(ctx, "名字:名字")`），
> 那个 API 会把名字查成 id 再放进扩展。
> **这不影响本字段用名字**——名字仍是**配置面**上最合适的形状
> （可读、跨实现可比、与 RFC 5764 §8 的 SDP `a=crypto` 一致），
> 只是「名字如何变成线上字节」的那一步不由本字段负责。
> 详见 §三 的核实记录与 §三.6 的三条路线。

**与 `srtp_backend_name` 的关系**：`srtp_backend_name` **已存在**
（`engine.hpp:342`）且默认 `"libsrtp"`。本片**不改**那个字段的语义，
但要处理二者的**一致性**：

- `srtp_profile = "SRTP_SM4_GCM"` 时，后端**必须**是 `"gmssl-sm4"`；
- 用户**同时**设了 `srtp_profile = "SRTP_SM4_GCM"` 和
  `srtp_backend_name = "libsrtp"` → **显式失败**（不是「后者赢」，
  也不是「前者赢」）——因为这是配置矛盾，静默选一个会让用户以为
  国密生效了。
- 用户**只**设了 `srtp_profile = "SRTP_SM4_GCM"`（后端保持默认
  `"libsrtp"`）→ 这是**正常用法**，引擎按 profile 解析出后端
  `"gmssl-sm4"`，`srtp_backend_name` 的默认值**不与之冲突**
  （默认值不是「用户显式选的」）。

**如何区分「默认」与「用户显式设成默认值」**：
`std::string srtp_backend_name = "libsrtp"` 的默认就是 `"libsrtp"`，
与用户显式写 `"libsrtp"` 在值上不可区分。
处理办法：**不比较 `srtp_backend_name` 的值**，
而是**让 profile 决定后端**，并把 `srtp_backend_name` 降级为
「profile 未指定时用的后端」。也就是：

| `srtp_profile` | `srtp_backend_name` | 结果 |
|---|---|---|
| 默认（`SRTP_AES128_CM_SHA1_80`） | 默认（`libsrtp`） | libsrtp + AES-128-CM（**1.4 现状**） |
| `SRTP_SM4_GCM` | 未改（`libsrtp`） | **gmssl-sm4 + SM4-GCM**（profile 赢，正常用法） |
| `SRTP_SM4_GCM` | 显式 `gmssl-sm4` | gmssl-sm4 + SM4-GCM（一致） |
| `SRTP_SM4_GCM` | 显式 `libsrtp` | **失败**（配置矛盾） |
| 未知名 | 任意 | **失败**（未知 profile） |

「显式 `libsrtp`」与「默认 `libsrtp`」的区分，
靠的是**记住 `srtp_backend_name` 是否被用户改过**——
而 `EngineConfig` 是纯数据、无来源追踪。
**这条要在实施时定夺**：要么把上表第 4 行改成「profile 赢」
（则「用户显式设了 libsrtp 但 profile 是 SM4-GCM」也是 gmssl-sm4，
不失败，但要在文档里写清楚），要么在 `EngineConfig` 上加一个
「是否被显式设置」的标记（**这会扩大公开面，本片不做**）。

**本片的取舍**：取「**profile 赢**」，并且**不做**矛盾检测。
理由：矛盾检测需要「字段是否被显式设置」的信息，
而 `EngineConfig` 是纯数据结构，拿不到这个信息；
为了拿它而加标记字段是**更大的公开面扩张**，
不值得。取「profile 赢」后，`srtp_backend_name` 的作用变成
「profile 未被识别的自定义 profile 时用哪个后端」——
这时它仍有意义，且不再与 profile 矛盾。

> **但这条要在实施时明确写进规格的「实施发现」**，并且
> `CHANGELOG` 与 `docs/api/engine_config.md` 必须写明：
> **设了 `srtp_profile` 时，`srtp_backend_name` 对已知的 profile 无效。**
> 否则用户会以为两个字段可以叠加。

### 二、profile 名 ↔ (后端, 套件) 的解析表

引擎里放一张**穷举表**（不是散落的 `if`）：

```cpp
struct SrtpProfileBinding {
    std::string_view wire_name;        // "SRTP_AES128_CM_SHA1_80"
    std::string_view backend_id;        // "libsrtp"
    srtp::CryptoSuite   suite;         // Aes128CmSha1_80
};
```

**穷举表是刻意的**：profile 的取值集合是**封闭且已知的**
（AES-CM-80 / AES-CM-32 / AES-GCM / SM4-GCM 四个），
每个取值的「后端 + 套件」绑定是**协议事实**，不是策略。
把它写成表，是为了让「新增一个 profile 要改哪几处」一目了然，
也让「未知名 → 失败」这件事只有一处判定。

**未知名的处理**：`open()` 返回失败（`kEngineInvalidParam`），
并打一条 error 日志说明**这个名字不被支持**。
**不得**回落 AES-128-CM —— 理由同 ADR-081 §3：
「声明用了国密、实际保护是 AES」是 fail-open，比直接失败严重得多。

### 三、profile 必须一路传到 DTLS 协商

这是本片的核心难点（§关键风险）。

> **⚠️ 本节的前提已被核实推翻（2026-11-28）。**
> §三 与 §三.5 原来写的是「SRTP profile 在 DTLS 握手里通过
> RFC 5764 的 `use_srtp` 扩展协商」「`use_srtp` 扩展里传的是**名字**」，
> 并假设 GmSSL 后端「可以发 `SRTP_SM4_GCM`」。
> **核实结论（ADR-081 §附录 A.1 / A.2 / A.3）**：
>
> | 事实 | 证据 |
> |---|---|
> | **GmSSL 完全不发 `use_srtp`** —— `use_srtp` 在 GmSSL 里只有 4 处出现，**全是 trace 打印或 switch 的 no-op** | `tls13.c:2472, 2921, 5555, 7054`；`tls_ext_to_bytes(TLS_extension_use_srtp, ...)` 全源码零命中 |
> | **GmSSL 没有「自定义 extension」的公开 API** —— `TLS_CTX` 的扩展配置区只有 `trusted_ca_keys` / `status_request` / `supported_groups` / `signature_algorithms` / `alpn` / SCT | `gmssl/tls.h:888+` |
> | **`use_srtp` 扩展线上传的是 16-bit 数字 profile id，不是名字** —— RFC 5764 §4.1.2 定义的是 `SRTPProtectionProfile[2]` | RFC 5764 §4.1.1；wolfSSL 的 `TLSX_UseSRTP_Write()` 只写 2-byte id（`tls.c:6937-6956`） |
> | **wolfSSL 的 `set_tlsext_use_srtp()` 接受名字只是本地 API 便利** —— 名字在本地被查成 id 后放进扩展；查表失败**静默跳过** | `ssl_api_dtls.c:492-521`（`DtlsSrtpSelProfiles` + `gSrtpProfiles[]`） |
> | **wolfSSL 收侧硬性要求 `profile_value < 16`** —— 私有的 `0xFF01` **不可能**被协商 | `tls.c:6890, 6904` |
> | **NimRTC 的 SDP 层不发 `a=crypto`** —— munger 只发 ice/fingerprint/setup/mid/msid/rtpmap/fmtp/rtcp-fb/extmap/candidate | `src/modules/sdp/src/munger.cpp:125-264, 352-407`；`session_description.hpp` 无 crypto 字段（只有泛化的 `extra_attrs`） |
>
> **结论**：本片原来的设计（「加字段 + 让 DTLS 协商出同一个 profile」）
> **在当前依赖下没有落脚点**：
> - 与 wolfSSL 对端 → **不可能**协商出 SM4-GCM（收侧要求 id < 16）；
> - 与 GmSSL 对端 → GmSSL **根本不发** `use_srtp`，也没有扩展注入的 API。
>
> **所以「profile 走哪条路协商」是 owner 的决定，不是实现细节。**
> 三个选项见 §三.6。

**现状（仍然成立的部分）**：SRTP profile 的**协商意图**在 WebRTC 里
由 RFC 5764 §4.1 的 `use_srtp` 扩展（或 RFC 5764 §8 的 SDP `a=crypto`）
承担；NimRTC 今天**两者都没有实现**——
`SrtpKeyingMaterial.profile` 字段**从来没被赋过值**
（`dtls_gmssl_session.cpp:874-893` 与 wolfSSL 后端都没写）。

- **wolfSSL 侧**：`wolfSSL_CTX_set_tlsext_use_srtp(ctx, srtp_profiles.c_str())`，
  profile 名来自 `srtp_profile_name(SrtpProfile)`
  （`dtls_wolfssl_session.cpp:283-296`）。
  现有映射：AES128_CM_SHA1_80 / AES128_CM_SHA1_32 / AES128_GCM。
  **wolfSSL 侧本片不改**（本片的写集不含 `src/modules/dtls/backends/wolfssl/**`）：
  本片只让**引擎侧**的选择与 wolfSSL 侧的协商保持一致——
  现有 wolfSSL 侧本来就只协商 AES-CM-80，
  而引擎默认也是 AES-CM-80，**默认路径不需要改动**。
- **GmSSL 侧**：`derive_srtp_keys()` **完全不协商 profile**，
  它无条件按 RFC 5764 的 60 字节布局导出 master key/salt，
  也就是隐含默认 `SRTP_AES128_CM_SHA1_80`。

> **本片必须新增的一项（A6/A7 核实带来的）**：
> SM4-GCM 的 master salt 是 **12 字节**（不是 AES-CM 的 14 字节），
> 所以 GmSSL 的 `derive_srtp_keys()` 导出长度要从 **60 变成 56** 字节
> （`2 * (16 + 12)`）。
> GmSSL 侧现有的 `derive_srtp_keys()` **只**服务 AES-CM 系 profile。
> 详见 ADR-081 §附录 A.5 与 `specs/slices/v1-gm-srtp-backend.md`
> 的「DTLS 侧密钥导出长度」一节。

### 三.5 `SrtpProfile` 枚举：IANA 没有 SM4-GCM 的 id（本片的第二个难点）

`src/modules/dtls/include/nimrtc/dtls/dtls_types.hpp:101`：

```cpp
enum class NIMRTC_API_STABLE SrtpProfile : std::uint16_t {
    Aes128CmSha1_80 = 0x0001,
    Aes128CmSha1_32 = 0x0002,
    Aes128Gcm       = 0x0007,
    Aes256CmSha1_80 = 0x0003,
};
```

**这些值就是 IANA 的 SRTP Protection Profile id**
（注册表：`{0x00, 0x01}` = SRTP_AES128_CM_SHA1_80，
`{0x00, 0x03}` = SRTP_AES256_CM_SHA1_80，
`{0x00, 0x07}` = SRTP_AEAD_AES_128_GCM）。

**SM4-GCM 在 IANA 没有 id**（ADR-081 §1.1 已核实）。
所以 DTLS 侧要表达「本次用 SM4-GCM」，只有三条路：

1. **给 `SrtpProfile` 加一个私有 id**（例如 `0xFF01`，落在
   IANA 未分配的自有区间），并在头文件里写明
   「这是 NimRTC 自有 id，不是 IANA 的」。**这会动一个
   `NIMRTC_API_STABLE` 的公开头** —— 而它**不在本片的写集里**。
2. **不改 `SrtpProfile`**，让 DTLS 侧的 profile 协商**用字符串**
   （`"SRTP_SM4_GCM"`）而不是枚举值。
   代价：DTLS 侧的 `SrtpProfile` 枚举就**不能表达** SM4-GCM，
   GmSSL 后端需要一个**枚举之外的通道**来表达它。
3. **给 `SrtpProfile` 加值 + 把写集扩到 `src/modules/dtls/include/**`**。

**本片的选择：方案 1（私有 id 0xFF01），并把
`src/modules/dtls/include/nimrtc/dtls/dtls_types.hpp` 加入本片写集。**

理由：
- 方案 2 会让 DTLS 侧出现**两套** profile 表达方式
  （枚举给 AES、字符串给 SM4），比一个枚举多一个值更乱；
- 方案 1 与既有形状一致（枚举 + id），且 id 的来源被注释说清楚；
- `SrtpProfile` 是 `NIMRTC_API_STABLE`，但**加一个枚举值是 `MINOR`**
  （`RELEASING.md` §1.1：加枚举值不是破坏性改动），
  已有值的整数值不变。**与 A5（`CryptoSuite::Sm4Gcm`）是同一类变更**，
  同样要过 `api_freeze_scan.js`。

> **写集要改**：本片必须把
> `src/modules/dtls/include/nimrtc/dtls/dtls_types.hpp` 加进写集。
> 这一点在版本计划里也要同步（`versions/plan-1795166129234.json`
> 的 v6 / `v1-gm-srtp-profile`）。

> **0xFF01 这个值的取舍**：IANA 的 SRTP Protection Profile 注册表
> 用的是 `{0x00, 0xNN}` 的两字节形式。`0xFF01` 落在 `0xFFxx`，
> 与任何 IANA 已分配值不冲突。**但它不是 IANA 分配的**，
> 所以**不得**在任何对外文档里说它是「标准 id」。

> **⚠️ 核实后补的一条（2026-11-28）**：方案 1 的私有 id `0xFF01`
> **在 wolfSSL 对端上不可能被协商成功**——
> wolfSSL 收侧硬性要求 `profile_value < 16`
> （`src/third_party/wolfssl/src/src/tls.c:6890, 6904`）。
> 也就是说，**即便本片实现了完整的协商层，
> 也只能在「双方都跑 NimRTC 的协商层」时协商出 SM4-GCM**。
> 这不否定方案 1（id 的形状是对的），
> 但它把「互通范围」钉死成「NimRTC ↔ NimRTC」，
> **这一点必须写进 `CHANGELOG` 与 `docs/api/engine_config.md`，
> 不得暗示能与 wolfSSL / Chrome / Firefox 互通。**

### 三.6 协商路线：**已决（2026-11-29）—— 路线 A**

**owner 已拍板走路线 A**（自研 DTLS `use_srtp` 扩展的收发）。
完整决定、理由与取舍见
`docs/adr/ADR-082-dtls-use-srtp-negotiation-and-gmssl-patch-carrier.md`。

**对本片的三个后果**：

1. **协商层不在本片的写集里** —— 它归 **A8a**（`v1-gm-srtp-negotiation`）。
   本片是 A8a 的**消费者**：A8a 交付「能协商」，本片交付「能配置」。
   **本片与 A8a 串行**（A8a 在前）。
2. **写集收窄**：本片**不再**写 `src/modules/dtls/backends/gmssl/**`。
   本片对 DTLS 侧的改动只限于**把 `EngineConfig::srtp_profile` 的值
   传成 `DTLS::Config::srtp_profile`**。
3. **互通范围收窄到 NimRTC ↔ NimRTC** —— 不与 wolfSSL / Chrome / Firefox 互通。

**三条路线对照表（保留，作为决定依据的存档）**：

| | 路线 A：DTLS `use_srtp` | 路线 B：SDP `a=crypto` | 路线 C：不协商，靠配置对齐 |
|---|---|---|---|
| **机制** | NimRTC 自己实现 `use_srtp` 扩展的收发，填私有的 16-bit profile id | NimRTC 在 SDP 里发 `a=crypto:<id> ...`，按名字协商 | 两侧都靠 `EngineConfig::srtp_profile` 配置，不在协议里协商 |
| **写集** | 要扩 `src/modules/dtls/backends/gmssl/**`（**改 GmSSL 收发扩展**）+ `src/modules/dtls/include/**` | 要扩 `src/modules/sdp/**`（munger + `SessionDescription`） | 现有写集够用 |
| **与 wolfSSL 对端** | **不可能**（收侧 `id < 16`）→ 只能失败 | 不通（wolfSSL 不靠 `a=crypto` 决定 SRTP） | 只能两端都是 NimRTC |
| **与 GmSSL 对端** | 双方都实现 NimRTC 侧扩展后可通 | 双方都实现后可通 | 只能两端都是 NimRTC |
| **Chrome / Firefox** | 不通 | 不通（只认 AES-CM / AES-GCM） | 不通 |
| **工作量** | **最大**（一层新协议代码 + 握手失败路径测试） | 中（SDP 生成/解析 + munger 扩展） | **最小** |
| **失败模式** | 协商不到 → 握手失败（**fail-closed**） | 协商不到 → SDP 阶段失败 | **两侧配错 → 媒体流解不开**（需要一条可诊断的失败路径，否则是静默故障） |

> **路线 C 的关键要求**：它不是「什么都不做」——
> 它把 profile 对齐的责任从协议挪到**配置**，
> 因此**必须**有一条**明确的、可诊断的**失败路径：
> 两端 profile 不一致时，媒体流要**报得出**「profile 不匹配」，
> 而不是「解密失败」这种查不到根因的错。
> 这条要求本身也要写进验收标准。

**路线 B / C 被否决的理由**（ADR-082 Alternatives A / B）：
- 路线 B **不多带来任何互通**（wolfSSL / Chrome 都不靠 `a=crypto`
  决定 SRTP），却要扩 SDP 写集，而且会引入
  「DTLS 协商结果与 SDP 协商结果不一致」这个新的失败模式。
- 路线 C 把「两端配错」从**握手期可发现**的错误变成
  **媒体流期静默故障**，而那条「可诊断的失败路径」本身还是协议代码；
  且路线 A 的额外代价被核实为**一个 267 行的补丁**，比预想小得多。

### 四、不改的东西

- **不改** `plugins::SrtpCryptoSuite`（A6 的写集）。
- **不改** `src/modules/srtp/**`（A6/A7 的写集）。
- **不改** `EngineConfig` 以外的公开头（不加第二个字段、不加新类型）。
- **不改** wolfSSL DTLS 后端。
- **不改** `connectivity_profile`（D6 的产物，与本片并列但独立）。

## 验收标准

### 一、字段

1. `EngineConfig` 含 `std::string srtp_profile`，
   默认 `"SRTP_AES128_CM_SHA1_80"`。
2. 该字段是 `std::string`（**不是** `string_view`）——
   ADR-024 Decision 1 的契约。
3. `scripts/api_freeze_scan.js` 通过，`srtp_profile` 被分类为
   **新增 STABLE 符号**（`MINOR`，非破坏性）。
4. `scripts/check_api_manifest.py` 通过。
5. `git diff` 该公共头**只有**一个字段新增：
   没有第二个字段、没有新类型、没有改已有字段的默认值。
6. `src/modules/dtls/include/nimrtc/dtls/dtls_types.hpp` 的
   `SrtpProfile` 加了一个 SM4-GCM 的**私有 id**；
   **已有四个值的整数值不变**（`0x0001` / `0x0002` / `0x0007` / `0x0003`）；
   新值的注释里写明它是 **NimRTC 自有 id，不是 IANA 分配的**。
   `scripts/api_freeze_scan.js` 通过且把它分类为新增 STABLE 符号。

### 二、解析与失败

7. `srtp_profile = "SRTP_SM4_GCM"` 时，引擎解析出
   后端 `"gmssl-sm4"` + 套件 `CryptoSuite::Sm4Gcm`。
8. `srtp_profile = "SRTP_AES128_CM_SHA1_80"`（默认）时，
   解析出 `"libsrtp"` + `Aes128CmSha1_80`。
9. **未知 profile 名**（如 `"SRTP_BOGUS"`、`""`、`sm4-gcm`）
   → `open()` **失败**（非零返回 / `kEngineInvalidParam`），
   **不**静默取默认。
10. **大写/小写/连字符变体**（`"srtp_sm4_gcm"`、`"SRTP-SM4-GCM"`）
    → 与未知名同等对待（失败）。**不做**大小写不敏感匹配——
    wire profile 名是**协议上的字符串**，匹配必须精确。
11. 解析表是**穷举的**：每一个 `CryptoSuite` 成员都在表里，
    每一个表项的 (wire_name, backend, suite) 三元组自洽
    （有单元测试遍历断言，不是靠肉眼）。

### 三、协商对齐（**本片的硬核**）

> **路线已定（2026-11-29）：路线 A。**
> 协商层由 **A8a** 交付，本片是它的**消费者**。
> 下面第 12–14 条的形态**已确定**：
> - 12–13 条可正向执行（双方都是 NimRTC 时协商成功 / 对端不支持时失败）；
>   与 wolfSSL / Chrome 互通**不在验收范围内**；
> - 第 14 条在本片只要求「把 `EngineConfig::srtp_profile` 的值
>   **传到** `DTLS::Config::srtp_profile`」，
>   **协商实现本身由 A8a 验收**（见
>   `specs/slices/v1-gm-srtp-negotiation.md` §验收标准 三）。

12. 引擎选的 profile 与 **DTLS 握手里协商出的 profile 是同一个**，
    有测试钉住（不是「引擎认为是 X」与「DTLS 认为是 Y」两个独立断言）。
13. **对端不支持时握手失败**，不是回落 AES-CM。
    有测试：DTLS 侧对端只支持 AES-CM 时，
    选 `SRTP_SM4_GCM` 的引擎**握手失败**。
14. GmSSL 后端的 `srtp_profile` 配置**不再被忽略**——
    本片负责把引擎解析出的 profile **传下去**
    （`EngineConfig::srtp_profile` → `DTLS::Config::srtp_profile`）；
    协商本身由 A8a 交付。在「实施发现」里写明
    **本片依赖 A8a 的协商层**。
15. **默认路径不变**：不设 `srtp_profile` 时，
    DTLS 协商出的 profile 与 1.4 现状**一致**（AES-CM-80）。

### 四、不回归

16. **默认配置逐字节不变** —— 全量 `ctest` 绿；
    现有 DTLS / SRTP / engine 测试全部不受影响。
17. `connectivity_profile`（D6）行为不变。
18. `dtls_name` 行为不变。
19. `srtp_backend_name` 行为不变（默认 `"libsrtp"` 仍然如此）。

### 五、文档

20. `CHANGELOG.md` 有条目，且写明
    **「设了 `srtp_profile` 时，`srtp_backend_name` 对已知的 profile 无效」**。
21. `docs/api/engine_config.md`（**已存在**）已更新，
    说明新字段的取值集合与「未知名 → 失败」的语义。
22. 本规格的「实施发现」章节已填，且**写明**：
    - GmSSL 的 profile 协商走的是**路线 A**（ADR-082）；
    - 本片**依赖 A8a** 交付的协商层；
    - **互通范围是 NimRTC ↔ NimRTC**，不与 wolfSSL / Chrome / Firefox 互通
      —— 这一条**必须**出现在 `CHANGELOG.md` 与
      `docs/api/engine_config.md` 里，**不得**暗示能与外部端点互通。

## 归属

**`version/v6`**（v6 定位：Gate A 收尾，dependsOn `v5`）。
`v5` 已于 2026-11-28 交付（tag `plan-1795166129234/v5`）。

**前置**：
- **A8a**（`v1-gm-srtp-negotiation`）**必须先落地** ——
  本片消费的「DTLS 握手里能协商出 profile」这个能力由 A8a 交付。
  **本片与 A8a 串行**（A8a 在前）。
- A6/A7（`v1-gm-srtp-backend`）**必须先落地**——
  本片要消费的 `"gmssl-sm4"` 后端 id、`kSm4Gcm` seam 值、
  `SRTP_SM4_GCM` profile 名都是 A6 的产物。
  **本片与 A6/A7 串行**（A6/A7 在前）。
- A5（`v1-gm-srtp-suite`）已交付于 `v5`（提供了 `CryptoSuite::Sm4Gcm`）。

**并行关系**：
- 与 **A1 / A2**（引擎协作类）：写集**完全不相交**
  （本片写 `engine.hpp` / `engine_transport.cpp` / `transport_manager.cpp`；
  A1/A2 写 `engine_media.cpp` / `engine_impl.hpp` / `engine_audio_frames.cpp`）
  → **可并行**。
  但注意 `engine_impl.hpp` 由 A1/A2 写、本片只读 → 无冲突。
- 与 **A6/A7**：**串行**（见上）。
- 与 **A8a**：**串行**（见上）。
- 与 **A1/A2 之间的串行**（共享 `engine_media.cpp`）与本片无关。

**交接**：本片是 Gate A 的最后一片（依赖 A6/A7 与 A8a），
交付后 A1–A8 八项**全部**关闭，`v1.4.0` 的 tag hold 解除条件满足。

## 实施发现

（实施结束时填写。）
