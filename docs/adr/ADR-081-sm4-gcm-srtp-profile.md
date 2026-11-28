# ADR-081: SM4-GCM SRTP 保护 profile

| | |
|---|---|
| Number | 081 |
| Status | **Proposed** |
| Date | 2026-11-28 (Proposed) |
| Phase | v1.4 线补充项 A6 / A7 / A8（Gate A） |
| Bound to | `v1.4-plan.md` §11.4.1 A6 / A7 / A8 |
| Related | `docs/adr/ADR-013-gmssl-dtls-backend.md`, `docs/adr/ADR-078-v5-scope-extension-collaborators-and-gm-srtp.md`, `docs/plan/post-v1.4-gap-inventory.md` §6, RFC 3711, RFC 5764, RFC 7714, RFC 8269 |

## Context

v1.4 的 Gate A 有八项补充工作（`docs/plan/v1.4-plan.md` §11.4.1 A1–A8）。
其中 A3、A4、A5 已随 `version/v5` 交付，A1、A2、A6、A7、A8 仍开着。

A5 已交付的部分只是**枚举值**：`srtp::CryptoSuite::Sm4Gcm`
（`src/modules/srtp/include/nimrtc/srtp/srtp.hpp:66`）。
树里**没有**任何 SM4-GCM 的行为——
`src/modules/srtp/src/srtp.cpp:64` 还把这个套件映射到
`srtp_profile_aes128_cm_sha1_80`，也就是 AES-128-CM。
所以 A6（后端实现）、A7（测试向量 / 互通证明）、A8（引擎配置面）
才是真正把「国密 SRTP」从枚举变成能力的三项。

### 1.1 问题：没有现成的 SM4-GCM SRTP profile 可抄

A6 要落地，第一件事是回答「**SM4-GCM 的 SRTP 保护 profile 长什么样**」。
查过之后，这个答案是：**没有标准答案**。

- IANA 的 SRTP Protection Profiles 注册表
  （<https://www.iana.org/assignments/srtp-protection/>）
  里只有 AES-CM 系列、AES-GCM 系列（RFC 7714）、DOUBLE_AEAD（RFC 8723）
  和 ARIA 系列（RFC 8269）。**没有 SM4-GCM。**
- RFC 8269（ARIA-GCM）是最近的先例，它的做法是「同 AES-GCM，
  只是把每一次 AES 换成 ARIA」，并且为此专门定义了一套
  `ARIA_128_CTR_PRF` / `ARIA_256_CTR_PRF` 密钥派生函数。
- RFC 3711 §4.3 规定的是**算法无关**的 SRTP 密钥派生：
  会话密钥由 `PRF_n(k_master, x)` 得出，`x = key_id XOR master_salt`，
  `key_id = <label> || r`。「默认 PRF」是 AES-CM，
  但**规范允许任何满足安全要求的 PRF**。
- RFC 5764（DTLS-SRTP）规定 `use_srtp` 扩展携带 profile 名字，
  由 IANA 注册表分配。

也就是说：**SM4-GCM 的 SRTP profile 目前不存在，
A6 要自己定一套语义，并且这套语义必须被对端接受才有互通价值。**
这不是一个可以「按 RFC 抄」的活儿，是一次协议层的设计决策。
A7 的「互通证明」同理——没有现成向量可以对照，
只能自己生成并把生成规则写清楚。

### 1.2 问题：wire profile id 与 seam id 是两套编号，且都要新增

SRTP 后端有两套 profile 编号，必须分别处理：

| 层 | 编号 | 现状 |
|---|---|---|
| seam id（`plugins::SrtpCryptoSuite`） | `kAes128CmSha1_80=0` … `kAes256CmSha1_80=3` | 加 `kSm4Gcm=4` |
| wire profile id（RFC 5764 `use_srtp` 名字） | `SRTP_AES128_CM_SHA1_80` 等 | **IANA 未分配** SM4-GCM 名字 |
| libsrtp profile id | `srtp_profile_aes128_cm_sha1_80=2` 等 | 与前两者都不同 |

`src/plugins/include/nimrtc/plugins/srtp_backend.hpp:75` 的 seam enum 是
`NIMRTC_API_UNSTABLE`，**加值是允许的**。
但 `use_srtp` 扩展里的 profile 名字是**线上协议**——
GmSSL 后端要能和 wolfSSL 后端区分，就需要一个明确的字符串。

### 1.3 问题：SM4-CTR PRF 的计数器语义与 GmSSL 的 API 不一致

如果按 RFC 8269 的模式，SM4-GCM 的 SRTP 密钥派生函数就是
「SM4-CTR PRF」——把 RFC 3711 §4.3.3 的 AES-CM PRF 里的每一次 AES
换成 SM4。而 RFC 3711 §4.3.3 的 AES-CM PRF 有两条硬性语义：

1. 计数器**只有低 16 位递增**（mod 2^16），高 96 位固定为 IV；
2. 密钥派生率 `r` 与 packet index 的取模关系。

GmSSL 提供 `sm4_ctr_encrypt_blocks`，但它的计数器语义是**全 128 位递增**：

```c
static void ctr_incr(uint8_t a[16]) {
	int i;
	for (i = 15; i >= 0; i--) {
		a[i]++;
		if (a[i]) break;
	}
}
```

（`src/third_party/gmssl/src/src/sm4.c:211`）
同样地，GmSSL 的 `aes_ctr_encrypt` 也是全 128 位递增
（`src/third_party/gmssl/src/src/aes_modes.c:107`）。

**全 128 位递增与 RFC 3711 的 mod-2^16 递增在第 65536 个包之后分道扬镳。**
这意味着 SRTP 的 PRF **不能**直接调用 GmSSL 的 CTR 函数——
必须自己实现低 16 位递增的计数器，把高 96 位固定为 IV。
这是一个很容易写错、且错了要等到第 65536 个包才暴露的错误，
所以它必须写成测试向量（A7）而不是靠代码审查。

### 1.4 问题：GmSSL 的 DTLS 侧已经有一套「国密 SRTP 密钥导出」

好消息是，密钥来源这一侧**不需要新设计**：

`src/modules/dtls/backends/gmssl/src/dtls_gmssl_session.cpp:220` 的
`derive_srtp_keys()` 已经用 GmSSL 的 `tls_prf()`，
以 SM3 为摘要、`"EXTRACTOR-dtls_srtp"` 为 label、
`client_random || server_random` 为 seed，
按 RFC 5764 §4.2 的 60 字节布局导出了
`client_write_key[16] | server_write_key[16] | client_salt[14] | server_salt[14]`。

这说明 A6 的 master key / master salt **来源是现成的**，
GmSSL DTLS 后端和 GmSSL SRTP 后端之间已经有一条自然的路径：
DTLS 侧出 master key/salt，SRTP 侧做会话密钥派生。
**这条路径不需要改 DTLS 侧**——除了一个 §5 里说明的 profile 名字协商问题。

### 1.5 上下文：DTLS-SRTP 的 `use_srtp` 协商

SRTP profile 是在 DTLS 握手里通过 `use_srtp` 扩展协商的：

- wolfSSL 侧：`wolfSSL_CTX_set_tlsext_use_srtp(ctx, srtp_profiles.c_str())`，
  名字来自 `srtp_profile_name(SrtpProfile)`
  （`src/modules/dtls/backends/wolfssl/src/dtls_wolfssl_session.cpp:283`）。
- GmSSL 侧：`src/modules/dtls/backends/gmssl/src/dtls_gmssl_session.cpp`
  里的 `derive_srtp_keys()` **没有协商 profile**——
  它无条件按 RFC 5764 的固定 60 字节布局导出，
  也就是默认 `SRTP_AES128_CM_SHA1_80`。
  GmSSL 后端当前的 `srtp_profile` 配置被忽略
  （对照 wolfSSL 侧 `dtls_wolfssl_session.hpp:65` 的注释：
  「cfg.srtp_profile is ignored — wolfSSL always negotiates
  SRTP_AES128_CM_SHA1_80」）。

所以 A8 的配置面**不只是给引擎加一个字段**：
它要能选国密 profile，并且这个选择要能一路传到 DTLS 的 `use_srtp` 协商，
否则引擎选了 SM4-GCM、DTLS 协商的却是 AES-CM，
结果是两端用不同的 profile 保护媒体流——静默的互通失败。

### 1.6 问题：互通对象是谁

A7 要的是「测试向量 / 互通证明」。这个要求隐含了一个前提：
**存在一个对端，其 SRTP 实现是已知的、或者向量是可复现的。**

目前树里没有这样的对端：
- wolfSSL 走 AES-CM，与 SM4-GCM 不互通；
- GmSSL 的 DTLS 后端不协商 profile，所以也没有国密 SRTP 对端。

## Decision

**定义 NimRTC 的 SM4-GCM SRTP 保护 profile，取「RFC 8269 ARIA-GCM 的模式」，
按 SM4 重写，并作为 NimRTC 自有的、非 IANA 注册的 profile 落地。
profile 名 `SRTP_SM4_GCM`；PRF 用 SM4-CTR（mod 2^16 计数器）；
GCM 认证标签 128 bit；会话密钥由 RFC 3711 §4.3 的密钥派生得出；
seam id 取 `kSm4Gcm = 4`。**

### 1. 保护 profile 的参数

| 参数 | 取值 | 依据 |
|---|---|---|
| 加密算法 | SM4 | GM/T 0002 |
| 加密模式 | GCM（AEAD） | `draft-pq-sectunnel-00` §7.2：SM4-GCM，128-bit key / 128-bit tag / 96-bit nonce |
| 密钥长度 | 128 bit | SM4 的密钥长度即 128 bit |
| master salt 长度 | 112 bit（14 字节） | RFC 5764 §4.2 的 60 字节布局，**不改** |
| GCM 认证标签 | 128 bit | 与 RFC 7714 的 AES-128-GCM 一致 |
| PRF | SM4-CTR PRF（RFC 3711 §4.3.3 结构，SM4 替换 AES） | RFC 8269 §3 的 ARIA-CTR PRF 模式 |
| 密钥派生率 | 0（默认，不做周期性重派生） | RFC 3711 §4.3.1 默认 |
| wire profile 名 | `SRTP_SM4_GCM` | 见 §1.2 |
| seam id | `plugins::SrtpCryptoSuite::kSm4Gcm = 4` | 见 §1.2 |

**为什么标签取 128 bit 而不是 80 bit**：这是 SM4-GCM 作为 **AEAD** 的定义。
RFC 7714 的 AES-128-GCM 用 128 bit 标签，
RFC 8269 的 ARIA-GCM 也用 128 bit 标签。
标称「SM4-GCM」的保护 profile 若用 80 bit 标签，
在 AEAD 里是说不通的（AEAD 的标签长度就是 AEAD 构造的参数）。
RFC 3711 那个 80 bit 标签是 **AES-CM + HMAC-SHA1** 的组合，
和 GCM 不是一个东西。
**改标签长度会让它不再是「SM4-GCM」。**

**为什么 master salt 仍是 14 字节**：RFC 5764 §4.2 的 60 字节
DTLS-SRTP 密钥导出布局是**格式固定的**，
`EXTRACTOR-dtls_srtp` 标签产出的就是 60 字节。
SM4 的 key/salt 结构与 AES-128 完全相同（16 / 14），
所以 GmSSL 侧现有的 `derive_srtp_keys()` **不需要改动**。
这一点是 A6 成本可控的关键。

### 2. 密钥派生：SM4-CTR PRF（自己实现计数器）

A6 的 PRF **不得**直接调用 GmSSL 的 `sm4_ctr_encrypt_blocks`，
理由见 §1.3：GmSSL 全 128 位递增，RFC 3711 要 mod 2^16。

PRF 的结构完全照抄 RFC 3711 §4.3.3（AES-CM PRF），
只把 AES 换成 SM4：

```
x = key_id XOR master_salt        # key_id = <label> || r
PRF_n(k_master, x) =
    SM4-CTR(k_master, IV=x, 计数器低 16 位递增) 的前 n 字节
```

标签（`label`）沿用 RFC 3711 §4.3.3：

| 用途 | label |
|---|---|
| 加密密钥 `k_e` | `0x00` |
| 认证密钥 `k_a` | `0x01` |
| 加盐密钥 `k_s` | `0x02` |

**AEAD 套件下 `k_a` 不需要单独派生**（与 RFC 7714 一致），
但 `k_s` 仍然需要——GCM 的 nonce 构造要用 salt。

实现要求：**自己写 mod-2^16 计数器**，
在 `key_id` 的低 16 位上递增，高 96 位固定为 IV。
GmSSL 的 `sm4_ctr_encrypt_blocks` 只能作为「加密 16 字节块」的底层原语，
不能作为「带 SRTP 计数器语义」的 PRF 调用。

### 3. 两套编号：seam id 与 wire profile id

| 层 | 动作 |
|---|---|
| `plugins::SrtpCryptoSuite` | 加 `kSm4Gcm = 4`（`NIMRTC_API_UNSTABLE`，加值允许） |
| `srtp::CryptoSuite` | 已有 `Sm4Gcm`（A5 已交付），**不改** |
| wire profile 名 | `SRTP_SM4_GCM` |
| libsrtp profile id | **不存在**——libsrtp 后端不支持这个套件，映射必须**显式报错**而不是回落到 AES-CM |

**最后一条是本 ADR 最重要的一条安全性决策。**

今天 `src/modules/srtp/src/srtp.cpp:64` 的行为是：

```cpp
case CryptoSuite::Sm4Gcm: return srtp_profile_aes128_cm_sha1_80;
```

也就是说，**请求 SM4-GCM 会静默拿到 AES-128-CM 保护**。
这是一个 fail-open：调用方以为在用国密，实际用的是 AES，
而且没有任何错误、没有日志、没有任何可见的差异。
在合规场景下这比直接失败严重得多。

A6 必须把这条改成**显式失败**（`ErrorCode::NotSupported` 之类），
libsrtp 后端只支持它真正支持的套件。
**「声明支持 SM4-GCM 但实际保护算法是 AES」不在任何情况下被接受。**

`to_libsrtp_profile()` 是**公开 API**，加 SM4-GCM 的映射会改变它的行为。
它当前返回 `std::uint32_t`，没有失败通道。
因此：**`to_libsrtp_profile(CryptoSuite::Sm4Gcm)` 保持返回
`srtp_profile_aes128_cm_sha1_80` 是不行的**——
那正是要消灭的 fail-open。
处理方式见 §6 的契约变更说明。

### 4. GCM nonce 构造

GCM 的 nonce = salt XOR (packet index)，
按 RFC 7714 §9.1：

```
nonce = (k_s * 2^16) XOR (SSRC * 2^64) XOR (packet_index * 2^16)
```

其中 `packet_index` 是 48 位的 `ROC || SEQ`。
本 profile 与 AES-128-GCM 一样使用 96-bit nonce
（RFC 7714 的 AES-GCM SRTP 用 12 字节 nonce，其中 4 字节为 0）。

AAD 是 RTP 头（含 CSRC 列表），与 RFC 7714 §9.1 一致。
RTCP 侧用 SRTCP 的 `E || SRTCP index` 作为 nonce 输入
（RFC 7714 §9.2）。

### 5. 配置面（A8）与 DTLS 的 profile 协商

A8 在 `EngineConfig` 上加**一个**字段，不是两个：

```cpp
// 与 D6 的 connectivity_profile 并列
std::string srtp_profile = "SRTP_AES128_CM_SHA1_80";
```

**不引入「国密 profile」这个独立概念。**
理由：SRTP profile 是一个**有取值的枚举**（wire 上的名字），
不是一个可以自由组合的开关。
宿主真正要表达的是「我要用 SM4-GCM 保护媒体流」，
一个字段直接说清；两个字段（`national_crypto = true` +
`connectivity_profile = ...`）会制造两个必须保持一致的旋钮，
而它们不一致时没有任何地方会报错。

字段名用 `srtp_profile`（而不是 `srtp_profile_name`），
取值是 **wire profile 名**（`SRTP_AES128_CM_SHA1_80` / `SRTP_SM4_GCM`），
而不是 seam id。这跟 `dtls_name` 用后端 id 的惯例不同，
但 `dtls_name` 选的是**实现**，而这里选的是**协议 profile**，
两者语义不同，值得分开。

**这带来一个必须一并解决的问题**：profile 必须在 DTLS 握手里协商。
§1.5 已说明 GmSSL 后端当前**不协商** profile。
因此 A8 的实现必须包含：
- GmSSL DTLS 后端在 `use_srtp`（或 GmSSL 的等价机制）里发出 `SRTP_SM4_GCM`；
- GmSSL DTLS 后端接受对端提出的 profile，并在不接受时握手失败，
  **不得**静默回落到 AES-CM。

> **注意**：GmSSL 3.x 的 `tls.h` 公开 API 里，
> `use_srtp` 的协商与 profile 名字是否可定制，需要在 A6/A8 的实现阶段
> 实际核对 `src/third_party/gmssl/src/include/gmssl/tls.h`。
> 如果 GmSSL 不支持自定义 profile 名（很可能——RFC 5764 的 profile
> 由 IANA 分配，GmSSL 只实现了分配好的那些），
> 那么 SM4-GCM 的 DTLS-SRTP 协商必须**在 NimRTC 侧自己实现**：
> 用 GmSSL 的 `tls_prf()` 导出 master key/salt（这部分已经现成），
> 而 profile 的**协商与同意**由 NimRTC 在握手之上做。
> 这一条是 A6/A8 实现阶段的首要技术风险，
> 规格里必须留出「若 GmSSL 不支持则走自实现路径」的分叉。

### 6. 契约变更

| 契约 | 变更 | 影响 |
|---|---|---|
| `plugins::SrtpCryptoSuite` | 加 `kSm4Gcm = 4` | `NIMRTC_API_UNSTABLE`，加值允许；`api_freeze_scan.js` 逐符号分类要过 |
| `EngineConfig` | 加 `std::string srtp_profile` | **公开面扩大** → `MINOR`；须过 `api_freeze_scan.js` |
| `srtp::to_libsrtp_profile()` | 需要能表达「不支持」 | **这是契约变更，必须单独处理**（见下） |
| `plugins::ISrtpSessionBackend` | 不变 | 后端通过 `suite_id` 分派；SM4-GCM 后端自实现 protect/unprotect |

**`to_libsrtp_profile()` 的问题**：它返回 `std::uint32_t`，
没有失败通道。要让它对 SM4-GCM 表达「不支持」，只有三条路：

1. 改返回类型为 `core::Result<std::uint32_t>` —— **破坏性**，
   要升 `MAJOR`；
2. 加一个并列的 `bool to_libsrtp_profile(SecuritySuite, std::uint32_t&)`，
   保留原函数 —— 不破坏，但两个函数讲同一件事，容易用错；
3. 保留原函数对 SM4-GCM 返回一个**保留值**（如 `UINT32_MAX`），
   由调用方检查 —— 不破坏，但把失败塞进了一个 `uint32_t` 里。

**本 ADR 采纳方案 3**，并规定：
- `to_libsrtp_profile(CryptoSuite::Sm4Gcm)` 返回 `UINT32_MAX`（保留值）；
- `srtp.cpp` 内部把该套件映射到 libsrtp 的代码路径
  **必须先检查该保留值并返回 `ErrorCode::NotSupported`**，
  不再落到 `default:` 分支；
- 保留值在头文件里用 `constexpr` 命名，调用方有办法检查。

理由：方案 1 要升 `MAJOR`，而 1.4.0 尚未发布，
此时升 `MAJOR` 会浪费 1.4.x 这条线；
方案 2 会让「忘记用新函数」的调用方静默拿到错误结果，
正是本 ADR 要消灭的那类 fail-open。

## Alternatives Considered

### A — 不做 SM4-GCM SRTP，把 A6/A7/A8 从 Gate A 划掉

**优点**：成本最低。Gate A 立刻从 5 项变 2 项（只剩 A1/A2）。

**缺点**：
- 国密 SRTP 是**合规场景必需**（gap inventory §6 的级别标注是「中（合规场景必需）」）。
  DTLS 侧已经有 TLCP/国密了，SRTP 侧还是 AES——
  这恰恰是 gap inventory §6 标题说的「SRTP 侧仍是接缝」。
- `CryptoSuite::Sm4Gcm` 枚举已经进了 1.4（A5 已交付），
  留着不实现比一开始就不加更糟：
  调用方会以为有这个东西。
- **不能靠「划掉」绕过，因为 v1.4.0 的 tag hold 正是 Gate A 要求的。**
  划掉等于 Gate A 未清。

**结论**：否决。A6/A7/A8 必须做，且必须现在做。

### B — 用 AES-GCM 冒充国密（保留 SM4 枚举但保护用 AES）

**缺点**：这正是今天 `srtp.cpp:64` 的行为。
**这是 fail-open，比不支持更危险**——合规审计看到的是「用了 SM4-GCM」，
实际保护是 AES。**明确否决**（见 §3）。

### C — 等 IANA 分配 SM4-GCM profile id

**优点**：profile 名字不用自己定，天然有互通性。

**缺点**：IANA 的 SRTP registry 三年多没有新增条目（现有条目是
RFC 7714 / 8269 / 8723），而且 SRTP profile 的分配需要
IETF 的规范文档。**等下去 1.4.0 的 tag hold 永远解不开。**

**结论**：否决，但不能装作不存在——所以 §3 明确选了
`SRTP_SM4_GCM` 这个 **NimRTC 自有**名字，
并在文档里写清楚它是自有 profile，
互通仅限双方都实现本 profile 的端。
**这是一个已知的、记录在案的互通限制。**

### D — 复用 RFC 8269 的 ARIA profile 骨架，改算法名不改语义

**优点**：有现成的规范文本可以对照。

**缺点**：ARIA profile 的 PRF 是 ARIA-CTR PRF，
label 分配、认证方式（GCM 无独立 auth key）都是 ARIA 语境下的。
把它改叫 SM4 就会得到一份「假装是 RFC 8269 的私有 profile」，
比明确写一份自有 profile 更糟。

**结论**：否决。**照抄它的模式**（§1.1），
但**不假装是它**。

### E — 把 A8 的配置面做成两个独立字段（`national_crypto` + `srtp_profile`）

**缺点**：见 §5。两个旋钮必须保持一致，不一致时无任何诊断。
`connectivity_profile`（D6）的教训是它已经证明了
「单字段、取值枚举」的做法更稳。

**结论**：否决。采纳单字段 `srtp_profile`。

### F — A8 推迟到 A6/A7 之后，作为独立评审项

**优点**：把「公开面扩大」的风险与「实现」的复杂度分开评审。

**缺点**：A6/A7 的后端需要一个入口来选择自己，
如果 seam 只能通过 `suite_id` 到达引擎，那 A8 就是必需的路径；
没有 A8，SM4-GCM 后端注册了也没人能选它。

**结论**：否决。A8 与 A6/A7 同批交付，
但**在 A6/A7 的规格里就把 A8 的字段形状定下来**（§5），
A8 的公开面变更单独走一次评审（ADR-078 §2.3 定的「单独评审」）。

## Consequences

### Positive

- A6/A7/A8 有了一份明确的、可评审的 profile 规格，
  不再是「按 RFC 抄」这种没有依据的期待。
- 消灭了 `srtp.cpp:64` 的 fail-open：
  声明 SM4-GCM 但实际保护 AES 的路径被显式失败取代。
- SM4-GCM 的 master key/salt 来源复用 GmSSL DTLS 侧已有的
  `derive_srtp_keys()`，**DTLS 侧零改动**（除非 §5 的 profile 协商需要）。
- seam id 加值 + `EngineConfig` 加字段，都是 `MINOR`，
  落在 1.4.x，不需要升 `MAJOR`（`RELEASING.md` §1.1）。
- A7 的测试向量有了一个明确的生成规则（§2 的 PRF + §4 的 nonce），
  规格可以据此写出**可复现**的向量，而不只是「跑通即通过」。

### Negative / risks

- **SM4-GCM 是 NimRTC 自有 profile，不在 IANA 注册表里**。
  与任何未实现本 profile 的对端**都不能互通**。
  与 wolfSSL / Chrome / Firefox 也不能互通（它们只认 AES-CM / AES-GCM）。
  与其它实现了 SM4-GCM 的国密产品**能不能互通，取决于对方是否恰好
  实现了同一套语义**——本 ADR 定义了语义，但没有让对方采用它的机制。
  **这是本 ADR 最大的风险，必须由 owner 在接受本 ADR 时确认。**
- **DTLS-SRTP 的 profile 协商可能需要在 NimRTC 侧自实现**（§5 的注意框）。
  GmSSL 3.x 很可能不支持自定义 `use_srtp` profile 名。
  若如此，A8 的工作量显著上升，且要对握手失败路径做额外测试。
- **PRF 的 mod-2^16 计数器是易错点**（§1.3）。
  错误的症状要到第 65536 个包才出现——即**几分钟后才断流**，
  且症状是「互通失败」而非「报错」。
  A7 必须有一个**显式的计数器回绕测试**，
  不能只测前几个包。
- `to_libsrtp_profile()` 返回保留值（§6 方案 3）
  是一个把失败塞进 `uint32_t` 的做法。
  它不如 `Result` 干净，但因为它避免了 `MAJOR`，在 1.4.0 未发布时是合算的。
  **将来若在 1.5 改回 `Result`，这是一个 breaking change。**

### Neutral

- A6/A7/A8 的交付顺序：**A6 与 A7 同批**（一个后端没有向量不算证据），
  A8 与 A6/A7 同批但**单独评审**（公开面扩大）。
- A6/A7/A8 与 A1/A2 的文件集不相交
  （`src/modules/srtp/` + `src/engine/include/nimrtc/engine/engine.hpp`
  vs `src/engine/src/engine_media.cpp` + `engine_impl.hpp`），
  两组仍可并行——但 A8 碰 `engine.hpp`、A1/A2 碰 `engine_impl.hpp`，
  **两者都在 `src/engine/`**，需要在版本计划里确认写集不重叠。

## Verification

| Check | Where | Required |
|---|---|---|
| `plugins::SrtpCryptoSuite::kSm4Gcm == 4`，`api_freeze_scan.js` 逐符号分类通过 | `scripts/api_freeze_scan.js` | yes |
| `EngineConfig::srtp_profile` 默认 `"SRTP_AES128_CM_SHA1_80"`，公开面扫描通过 | 同上 | yes |
| **libsrtp 后端请求 SM4-GCM 返回 `NotSupported`，绝不回落 AES-CM** | A6 新增测试 | yes |
| `to_libsrtp_profile(CryptoSuite::Sm4Gcm)` 返回保留值 `UINT32_MAX` | `src/modules/srtp/tests/test_srtp.cpp` | yes |
| PRF 计数器 **mod 2^16**：第 65535 → 65536 个包处计数器低 16 位回绕，高 96 位不变 | A7 向量测试（**显式回绕用例**） | yes |
| PRF 向量与 RFC 3711 §4.3.3 结构一致（用 AES-CM PRF 对照验证 label / salt 排布） | A7 向量测试 | yes |
| SM4-GCM protect/unprotect 往返；tag 长度 128 bit；错误 tag 被拒 | A7 | yes |
| GCM nonce = salt XOR (SSRC‖index) 构造正确（RFC 7714 §9.1 结构） | A7 | yes |
| SRTCP 侧 nonce / E 域处理（RFC 7714 §9.2） | A7 | yes |
| `EngineConfig::srtp_profile = "SRTP_SM4_GCM"` 时引擎选中 SM4-GCM 后端 | A8 | yes |
| **DTLS 握手时 profile 不被静默降级**（对端不支持 SM4-GCM 时握手失败，不是回落 AES-CM） | A8 | yes |
| 未知 profile 名（如 `"SRTP_BOGUS"`）→ 显式报错，不静默取默认 | A8 | yes |
| 默认配置（不设 `srtp_profile`）行为与 1.4 现状**逐字节一致** | 全量 ctest | yes |

## Out of scope

- **与第三方国密产品的实际互通验证**（§「Negative / risks」第一条）。
  本 ADR 定义语义，不承诺互通；互通需要对方采用同一套语义，
  属于集成方的工作。
- **SM4-GCM 的 SRTCP 索引 / rollover 策略**以外的 SRTP 扩展
  （如 header extension 加密）。
- **TLCP / GM/T 0044 自身的 SRTP profile 定义**——
  本 profile 是 NimRTC 自有的，不是 GM/T 标准的一部分。
- **`SM4-GCM` 的 TLS 1.3 / TLS 1.2 cipher suite**（那是 DTLS 侧的，
  由 ADR-013 覆盖）。
- **A1 / A2**（引擎的 `VideoPipeline` / `AudioPipeline` 协作类）——
  与本 ADR 无文件交集，但同属 Gate A，在 `v1.4-plan.md` §11.4.4
  的同一版本里推进。

## Open questions

1. **owner 必须确认**：SM4-GCM 自有 profile 的互通对象是谁？
   若目标是与某个既有国密产品互通，本 ADR 的语义定义**可能需要按对方
   的实现调整**，那么 A7 的向量也要跟着变。
   **这个问题不解决，A6/A7 的产物没有落地价值。**
2. GmSSL 3.x 能否自定义 `use_srtp` profile 名？
   若不能，DTLS-SRTP 的协商与同意是否在 NimRTC 侧实现？
   （§5 的注意框；A6/A8 规格编写时须先核实。）
