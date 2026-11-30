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

> **修正记录（2026-11-28）**：本节的**结论方向对，理由错**。
> 详见 §2 的修正记录与 §附录 A.4：
> - RFC 3711 §4.1.1 的 AES-CM 计数器**本来就是 128 位递增**，
>   「mod-2^16」约束的是**同一 IV 下最多 2^16 块**（密钥流复用防护），
>   针对**加密**而非 **PRF**；
> - PRF 只派生 1~2 个块，且 `key_derivation_rate = 0` 时**只派生一次**，
>   计数器与包序号无关 —— **「第 65536 个包分道扬镳」不适用于 PRF**。
>
> **PRF 真正不能直接用 GmSSL CTR 的理由**是：
> RFC 3711 §4.3.3 规定 PRF 的 **IV 固定为 `x * 2^16`**，
> 而 `sm4_ctr_encrypt_blocks` 接受任意初始 ctr、不区分「固定 IV + 计数器」。
> A7 规格里那个「计数器第 65535→65536 块回绕」的测试用例
> **测不到它想测的东西**，需一并更正。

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
| master salt 长度 | **96 bit（12 字节）** | RFC 7714 Table 2：AEAD_AES_128_GCM 的 `cipher_salt_length` 与 master salt 长度均为 96 bits；GCM 的 12 字节 nonce 直接由 12 字节 salt 异或得到 |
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

**为什么 master salt 是 12 字节（而不是 AES-CM 的 14 字节）**：
GCM 的 nonce 是 96 bit（12 字节），按 RFC 7714 §8.1 它由
**12 字节**的 encryption salt 逐字节异或得到，所以 salt 必须也是 12 字节
（RFC 7714 Table 2：AEAD_AES_128_GCM 的 `cipher_salt_length` = 96 bits，
master salt 长度同为 96 bits）。
**salt 长度不是「格式固定」的**：RFC 5764 §4.2 的导出长度是
`2 * (master_key_len + master_salt_len)`，**由所选 profile 的参数决定**。
AES-CM 系的 14 字节 salt 与 GCM 系的 12 字节 salt 是**两套不同的参数**，
不能互相套用。

> **修正记录（2026-11-28）**：本节原先写「master salt 仍是 14 字节」，
> 理由是「RFC 5764 §4.2 的 60 字节布局不改，
> 所以 GmSSL 侧现有的 `derive_srtp_keys()` 不需要改动」。
> **那条理由是错的** —— 60 字节是 **AES-CM profile** 的导出长度，
> 不是协议常量。SM4-GCM 需要 `2 * (16 + 12) = 56` 字节，
> **GmSSL 的 `derive_srtp_keys()` 必须改**（见 §1.4 与 §附录 A.5）。
> 代价：DTLS 侧要多改一个后端文件，A6/A7 的写集要相应扩大。

### 2. 密钥派生：SM4-CTR PRF（自己实现计数器）

A6 的 PRF **不得**直接把 GmSSL 的 `sm4_ctr_encrypt_blocks` 当成 PRF 用。
**理由不是「计数器宽度」**（见 §1.3 的修正记录），而是：
RFC 3711 §4.3.3 规定 `PRF_n(k_master, x)` = AES-CM，
**IV 固定为 `x * 2^16`**（即 IV 的低 16 位恒为 0），
然后按 AES-CM 的语义连续取块。
GmSSL 的 `sm4_ctr_encrypt_blocks` 接受**任意初始 ctr** 并从它开始连续加密，
它不区分「固定 IV + 计数器」与「初始 ctr」。
实现上必须**自己填 `x * 2^16` 作为初始 counter 并按 RFC 3711 的语义取块**，
**不能**把 `x` 直接当 ctr 传进去。

PRF 的结构完全照抄 RFC 3711 §4.3.3（AES-CM PRF），
只把 AES 换成 SM4：

```
x = key_id XOR master_salt        # key_id = <label> || r
PRF_n(k_master, x) =
    SM4-CTR(k_master, IV=x*2^16) 的前 n 字节
```

**「右对齐」是这条公式里唯一容易写错的地方**，必须钉死。
RFC 3711 §4.3.1 原文：「Let x = key_id XOR master_salt, where key_id and
master_salt are aligned so that their least significant bits agree
(right-alignment)」。

两个操作数**都在 128 位块里靠右**：

| salt 长度 | `master_salt` 占据 | `key_id`（7 字节）占据 | label 落在 |
|---|---|---|---|
| 12（本 profile） | `x[4..15]` | `x[9..15]` | `x[9]` |
| 14（RFC 3711 B.3 的 AES-CM 布局） | `x[2..15]` | `x[9..15]` | `x[9]` |

然后 `x * 2^16` 把整块**左移 16 位**（丢高 2 字节、低 16 位补 0）：

| salt 长度 | `master_salt` 落到 | label 落到 | 尾部 |
|---|---|---|---|
| 12 | `IV[0..11]` | `IV[5]` | `IV[12..15] = 0` |
| 14 | `IV[0..13]` | `IV[7]` | `IV[14..15] = 0` |

**RFC 3711 Appendix B.3 印的就是 14 字节那一行**
（`x = 0EC675AD498AFEEBB6960B3AABE6`，
`x*2^16 = 0EC675AD498AFEEBB6960B3AABE60000`），
label 0x02 那一行是 `0EC675AD498AFEE9B6960B3AABE60000` ——
差的那个字节正是 label 落在 `x[9]` 的证明。
A7 的 V1 向量直接用这两行做断言，所以**取位规则错一个 bit 就会红**。

> **不要「左对齐」salt**（即 salt 放 `IV[0..11]`、label 放 `IV[5]`）。
> 那是 libsrtp 对它自己的 AES-GCM profile 的做法 ——
> 它把 12 字节 salt **右侧补零**到 legacy 的 14 字节 KDF salt 长度
> 再派生，而这是一个已知的互通隐患（cisco/libsrtp#179 / #184）。
> 本 profile 是 NimRTC 私有的（ADR-081「Alternatives Considered」C），
> 没有第三方实现约束我们；我们**按 RFC 的右对齐规则字面实现**，
> 不继承 libsrtp 的偏差。

标签（`label`）沿用 RFC 3711 §4.3.3：

| 用途 | label |
|---|---|
| 加密密钥 `k_e` | `0x00` |
| 认证密钥 `k_a` | `0x01` |
| 加盐密钥 `k_s` | `0x02` |

**AEAD 套件下 `k_a` 不需要单独派生**（与 RFC 7714 一致），
但 `k_s` 仍然需要——GCM 的 nonce 构造要用 salt。

实现要求：**用 GmSSL 的 `sm4_encrypt`（单块）做底层原语，
自己填初始 counter `x * 2^16` 并按 RFC 3711 §4.3.3 的语义取块**。
`sm4_ctr_encrypt_blocks` 只能作为「加密 16 字节块」的底层原语，
不能作为「带 SRTP 计数器语义」的 PRF 调用。

> **修正记录（2026-11-28）**：本段原先写
> 「实现要求：**自己写 mod-2^16 计数器**，在 `key_id` 的低 16 位上递增，
> 高 96 位固定为 IV」，理由是「GmSSL 全 128 位递增，与 RFC 3711 的 mod-2^16
> 在第 65536 个包之后分道扬镳」。
> **那条理由是错的**：
> - RFC 3711 §4.1.1 的 AES-CM 规定 `E(k, IV) || E(k, IV+1 mod 2^128) || ...`，
>   计数器**本来就是 128 位递增**；
> - 「mod 2^16」约束的是**同一个 IV 下最多 2^16 块**（§4.1.1 的
>   密钥流复用防护），针对的是**加密 RTP 负载**，
>   **不是 PRF 的计数器语义**；
> - SRTP PRF 派生密钥时只需要 1~2 个块（16 字节密钥 = 1 块，
>   20 字节 auth key = 2 块），**永远接近不到 2^16**，
>   所以「第 65536 个包分道扬镳」这个描述**不适用于 PRF**；
> - PRF 的计数器与**包序号无关**：`r = index DIV key_derivation_rate`，
>   `key_derivation_rate` 默认 0 → `r` 恒为 0 → **派生只做一次**。
>
> **结论方向不变**（不能直接把 GmSSL 的 CTR 当 PRF 用），
> 但**理由要换成上面第 1 条**（IV 必须是 `x * 2^16`）。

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

GCM 的 nonce = salt XOR (packet index)，按 **RFC 7714 §8.1**（SRTP）：

```
nonce[12] = salt[12] XOR (0x0000 || SSRC[4] || ROC[4] || SEQ[2])
```

即 12 字节 nonce 的构成是：2 字节 0、4 字节 SSRC、4 字节 ROC、2 字节 SEQ，
再逐字节 XOR 到 **12 字节**的 encryption salt 上。
本 profile 与 AES-128-GCM 一样使用 96-bit nonce、
**12 字节 master salt**（见 §1 的「master salt 长度」条目）。

> **修正记录（2026-11-28）**：本节原先写的是
> `nonce = (k_s * 2^16) XOR (SSRC * 2^64) XOR (packet_index * 2^16)`，
> 那是 **RFC 3711 §4.1.1 的 AES-CM IV 公式**，不是 GCM 的。
> 用错公式会让 **SEQ 不参与 nonce**（低 16 位恒为 0），
> 导致同一 ROC 下的 65536 个包只靠 32 bit 区分 nonce —— **GCM 的密钥流复用**。
> 详见 §附录 A.6（那里用 RFC 7714 §16 的官方测试向量做了实算比对）。

AAD 是 RTP 头（含 CSRC 列表），与 RFC 7714 §8.1 一致。
SRTCP 侧是**另一个**形式（RFC 7714 §9.1）：

```
nonce[12] = salt[12] XOR (0x0000 || SSRC[4] || 0x0000 || 0+SRTCP_index[31])
```

即第 6、7 字节恒为 0，第 8..11 字节放**31 位**的 SRTCP index
（**右对齐在 32 位里**，且**最高位恒为 0**）。

> **修正记录（2026-11-30，A6 实施）**：本节原先写
> `0x0000 || SSRC[4] || 0x0000 || E_bit || SRTCP_index[31]`，
> 并说「`E_bit` 位于第 9 字节的最高位」。
> **那个写法与 RFC 7714 不符**，而且它会让 **E_bit 进入 nonce**。
>
> RFC 7714 §9.1 的 nonce 里，第 8 字节的最高位是**固定的 0**，
> E_bit **不参与 nonce 构造**。E_bit 只出现在两个地方：
> - **线上**的 ESRTCP trailer 字（4 字节）的最高位；
> - **AAD** 里那个 4 字节 ESRTCP 字。
>
> 实算验证（用 RFC 7714 §17.1 的官方向量）：
> salt = `517569642070726f2071756f`，SSRC = `0x51616e74`，
> index = 1 → RFC 印出的 IV 是
> `51 75 24 05 52 03 72 6f 20 71 70 bb`。
> **只有**当 nonce 第 8 字节的最高位取 **0** 时才能对上；
> 取 E_bit 则对不上。
>
> **为什么这条值得较真**：如果 E_bit 进入 nonce，
> 同一个 SRTCP index 的「加密包」与「未加密包」会得到**两个不同的
> nonce** —— 而 RFC 的设计意图恰恰相反（未加密包用固定 nonce，
> 让接收侧能区分「明文但带鉴权」）。这是**语义**问题，
> 不是排版问题。

SRTCP 的**线上布局**（RFC 7714 §9.2）与 **AAD**：

```
线上：  [ RTCP 头 (8) ][ cipher ][ tag (16) ][ E_bit | SRTCP index (4) ]
AAD：   [ RTCP 头 (8) ][ E_bit | SRTCP index (4) ]        // 共 12 字节
```

E_bit 在 trailer 字的最高位（`trailer[0] & 0x80`），
index 是同余的 31 位。**tag 紧贴 cipher 之后**，index 在最后 ——
这与 AES-CM 的 SRTCP 布局（index 在前）**不同**。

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

1. ~~owner 必须确认：SM4-GCM 自有 profile 的互通对象是谁？~~
   **已决（2026-11-29）：互通对象是「同样跑 NimRTC 的对端」。**
   不存在与某个既有国密产品互通的要求，因此本 ADR 的语义定义
   **不需要**按对方的实现调整，A7 的向量也不需要跟着变。
   决定记录见 `ADR-082-dtls-use-srtp-negotiation-and-gmssl-patch-carrier.md`。

2. ~~GmSSL 3.x 能否自定义 `use_srtp` profile 名？~~
   **已核实（2026-11-28，树状态 `feat/v14-turn-tls` @ `24607738`）：不能。**
   结论与证据见 §附录 A.1。**这个问题的答案把 A8 的工作量改写了**，
   A8 规格（`specs/slices/v1-gm-srtp-profile.md`）据此需要重写。
   **解决方式已定（2026-11-29）**：给 GmSSL 打版本化补丁，
   自研 `use_srtp` 扩展的收发。见 ADR-082。

3. ~~owner 必须确认（新增）：A8 的「协商」要不要独立成片？~~
   **已决（2026-11-29）：拆。**
   A8 → **A8a**（`v1-gm-srtp-negotiation`：vendor 补丁 + 协商层）
   与 **A8b**（`v1-gm-srtp-profile`：引擎配置面）。
   理由与写集划分见 ADR-082 §决策 三。

> **另需知悉（2026-11-29）**：路线 A 的取舍是
> **互通范围收窄到 NimRTC ↔ NimRTC**（wolfSSL 收侧要求
> `profile_value < 16`，私有 id 协商不出去，见 §附录 A.2）。
> 这意味着 §1.5、§5 里「与既有 DTLS-SRTP 端点互通」的表述
> 要按 ADR-082 收窄，且 `CHANGELOG` 与 `docs/api/engine_config.md`
> **不得**暗示能与 wolfSSL / Chrome / Firefox 互通。

## 附录 A：核实记录（2026-11-28）

以下结论都在 `feat/v14-turn-tls` @ `24607738` 的树上直接读源码得到，
不是从文档或记忆推断的。

### A.1 GmSSL 3.x 不支持 `use_srtp` 扩展（对 ADR-081 Open question 2）

**结论：GmSSL 既不发 `use_srtp`，也不解析 `use_srtp` 的 profile 名，
更没有任何「自定义 extension」的公开 API。**

证据：

| 事实 | 位置 |
|---|---|
| `use_srtp` 在 GmSSL 里只有 4 处出现，**全部是 trace 打印或 switch 的 no-op 分支** | `src/third_party/gmssl/src/src/tls13.c:2472, 2921, 5555, 7054` |
| `tls13.c:5555` 的 `case TLS_extension_use_srtp:` 落在 `break;` 分支组里（与 heartbeat / max_fragment_length 并列），**不解析任何内容** | 同上 |
| TLS 1.2 / TLCP 路径的 ClientHello 扩展**全部**由 `tls_ext_to_bytes` / `*_ext_to_bytes` 显式枚举，共 5 个：`server_name`、`trusted_ca_keys`、`renegotiation_info`、`ec_point_formats`、`supported_groups` / `signature_algorithms` | `src/third_party/gmssl/src/src/tls12.c:2381, 2389, 2399, 1005` + `tls12.c:2068-2111`（收侧 switch） |
| **没有任何 `use_srtp` 的发射点**（`tls_ext_to_bytes(TLS_extension_use_srtp, ...)` 在 GmSSL 源码里零命中） | 全 `src/third_party/gmssl/src/src/` |
| `TLS_CTX` 的扩展配置区只有 `trusted_ca_keys` / `status_request` / `supported_groups` / `signature_algorithms` / `alpn` / `signed_certificate_timestamp`，**没有 SRTP 相关字段** | `src/third_party/gmssl/src/include/gmssl/tls.h:888+` |
| GmSSL 的 `tls_prf()` 是公开 API，可以自建 label/seed —— 所以**密钥导出侧不缺能力** | `src/third_party/gmssl/src/include/gmssl/tls.h` (`tls_prf`) |

**这对 A8 的影响**：ADR-081 §5 与 A8 规格 §三 原本写的
「在握手里发出 `SRTP_SM4_GCM`」在 GmSSL 后端上**没有落脚点**。
master key/salt 的导出（`derive_srtp_keys()`，`dtls_gmssl_session.cpp:220`）
是现成的、可复用的；**但「发什么 profile 名、收什么 profile 名、
不同意就失败」这一层必须由 NimRTC 自己实现**，
而 GmSSL 的公开 API 不提供「塞一个自定义 extension 进 ClientHello」的口子。

### A.2 wolfSSL 侧的 `use_srtp` 也接不住私有 profile 名

**结论：wolfSSL 支持 `use_srtp`，但它的 profile 集合是硬编码的 4 个 IANA profile，
且扩展里传的是 16-bit 数字 id，不是名字。私有名传不进去。**

证据：

| 事实 | 位置 |
|---|---|
| `wolfSSL_CTX_set_tlsext_use_srtp(ctx, profile_str)` → `DtlsSrtpSelProfiles()`，它**按名字查表** | `src/third_party/wolfssl/src/src/ssl_api_dtls.c:533, 492` |
| 名字表 `gSrtpProfiles[]` 硬编码 5 项，全是 IANA profile：`SRTP_AES128_CM_SHA1_80` / `_32` / `SRTP_NULL_SHA1_80` / `_32` / `SRTP_AEAD_AES_128_GCM` / `_256_GCM` | `src/third_party/wolfssl/src/src/ssl_api_dtls.c:430-451` |
| 查表失败（名字不认识）→ **静默跳过**，不报错（`*id` 里那个位就没置上） | `ssl_api_dtls.c:518-521` |
| 名字→数字 id 的转换是 `1 << profile->id`，**表外的名字无法进入位掩码** | `ssl_api_dtls.c:519` |
| 扩展线上传的**只有 2-byte 数字 id**，没有名字字段 | `TLSX_UseSRTP_Write()`，`src/third_party/wolfssl/src/src/tls.c:6937-6956` |
| 收侧校验 `profile_value < 16 && (dtlsSrtpProfiles & (1 << profile_value))` —— **只接受 id < 16** | `src/third_party/wolfssl/src/src/tls.c:6890, 6904` |

**关键结论**：`use_srtp` 扩展在 RFC 5764 §4.1.2 的定义里就是
`SRTPProtectionProfile[2]` —— **两字节的数字 id，不是名字**。
wolfSSL 的 `set_tlsext_use_srtp()` 接受**名字**只是它的本地 API 便利，
名字在本地被查成 id 后，扩展里放的仍然是 id。
所以 A8 规格里「`use_srtp` 里传的是名字」这句话**是错的**，
必须改成「`use_srtp` 里传的是 16-bit profile id」。
这直接推翻了 A8 规格 §三.5 的前提（§设计 三.5 写的是
「DTLS 侧的 `use_srtp` 扩展里传的是**名字**」）。

**推论**：`0xFF01` 这个私有 id 在 wolfSSL 侧**根本不可能**被协商
（收侧硬性要求 `profile_value < 16`），所以即便 NimRTC 自实现协商层，
也**不可能**与一个用 wolfSSL 的对端协商出 SM4-GCM。
这与 ADR-081「Negative / risks」第一条一致，但比那条更严重：
**A8 的「对端不支持时握手失败」这一验收标准（§三.3 第 13 条）
在当前依赖下无法被正向测试** —— 只能是「失败」，永远不可能「成功」。

### A.3 NimRTC 的 SDP 层没有 `a=crypto` 属性

`src/modules/sdp/` 的 munger 只发 `ice-ufrag` / `ice-pwd` / `fingerprint` /
`setup` / `mid` / `msid` / `rtpmap` / `fmtp` / `rtcp-fb` / `extmap` /
`candidate` / `group` / `ice-options` / `msid-semantic`，
**不发 `a=crypto`**（`src/modules/sdp/src/munger.cpp:125-264, 352-407`）。
`SessionDescription` / `MediaDescription` 里也没有 crypto 字段
（`src/modules/sdp/include/nimrtc/sdp/session_description.hpp`），
只有一个泛化的 `extra_attrs`（`:138, :203`）。

这意味着 WebRTC 侧真正的 profile 协商机制（SDP 的 `a=crypto`，
RFC 5764 §8）**在 NimRTC 里没有实现**。
**A8 若走 SDP 路线，写集要扩到 `src/modules/sdp/**`** —— 那超出了 A8 现在的写集。

### A.4 关于 ADR-081 §1.3 的计数器结论：结论正确，但理由要修正

ADR-081 §1.3 说 GmSSL 的 `sm4_ctr_encrypt_blocks` 是「全 128 位递增」，
与 RFC 3711 的 mod-2^16 递增分道扬镳。**实测代码确认了这一点**：

```
// src/third_party/gmssl/src/src/sm4.c:211
static void ctr_incr(uint8_t a[16]) {
	int i;
	for (i = 15; i >= 0; i--) { a[i]++; if (a[i]) break; }
}
```

**但这个差异对 SRTP PRF 其实不构成问题**，需要把理由改准确：

RFC 3711 §4.3.3 说 `PRF_n(k_master, x)` = AES-CM，以 `IV = x * 2^16`。
`x * 2^16` 意味着 **IV 的低 16 位恒为 0**，计数器从 0 开始，
每次 keystream 块递增。SRTP PRF 派生密钥时只需要
**很少几个块**（16 字节密钥 = 1 块，20 字节 auth key = 2 块），
**永远不会接近 2^16**。
RFC 3711 §4.1.1 的 mod-2^16 约束是针对 **AES-CM 加密 RTP 负载**的
（`E(k, IV) || E(k, IV+1) || ...`，且明文最多 2^23 bit = 2^16 块），
是「同一个 IV 下最多 2^16 块」的**密钥流复用**约束，
**不是 PRF 的计数器语义**。

也就是说：
- **「PRF 必须自己实现 mod-2^16 计数器」这个要求是多余的**；
- 真正必须自己实现的是「**不要把 GmSSL 的 CTR 直接当 PRF 用**」，
  原因是 PRF 的 IV 是 `x * 2^16`（低 16 位为 0 的固定 IV），
  而 GmSSL 的 `sm4_ctr_encrypt_blocks` 接受**任意初始 ctr** 并从它开始连续加密 ——
  它不区分「固定 IV + 计数器」和「初始 ctr」。
  实现上必须自己填 `x * 2^16` 作为初始 counter，
  然后按 RFC 3711 的语义取块；
- **A7 里那个「第 65535 → 65536 个包计数器回绕」的测试用例是错的** ——
  PRF 的计数器跟包序号**无关**（`r = index DIV key_derivation_rate`，
  `key_derivation_rate` 默认 0 → `r` 恒为 0 → 派生只做一次）。
  「回绕」现象发生在**加密**侧的 AES-CM/SM4-CM keystream，不是 PRF。

**结论**：ADR-081 §1.3 的**结论方向**（不能直接用 GmSSL 的 CTR 当 PRF）
是对的，但**技术理由写错了**，而 A7 的验收标准 V3（计数器回绕用例）
是**基于错误理由**设计的、且**测不到它想测的东西**。
这一条要在 A7 实施前更正，否则会写出一个永远通过、
但证明不了任何事的测试。

### A.5 ADR-081 §1 的 master salt 长度决定有一个未解决的不一致

ADR-081 §1 决定 master salt 仍是 **112 bit（14 字节）**，
理由是「RFC 5764 §4.2 的 60 字节布局不改」。
但**同一个 ADR 的 §4 又规定 GCM nonce 是 96 bit（12 字节）**，
其构造为 `nonce = (k_s * 2^16) XOR (SSRC * 2^64) XOR (i * 2^16)`。

对照 RFC 7714 §8.1 / §11（Table 2）：
- AES-128-GCM 的 `cipher_salt_length` 是 **96 bits（12 字节）**，
  master salt 长度也是 96 bits；
- RFC 7714 §11 的 12-octet IV 是
  `0x00000000 || SSRC || ROC || SEQ`（12 字节）**XOR** 12 字节 salt。
  **salt 就是 12 字节**，IV 的构成与 AES-CM 的 `x*2^16` 形式不同。

也就是说 **GCM 系的 SRTP profile 用的是 12 字节 master salt，不是 14 字节**。
RFC 5764 §4.2 的导出长度是 `2 * (master_key_len + master_salt_len)`，
**由所选 profile 的参数决定**，不是固定 60 字节。

**这带来两个具体后果**：

1. GmSSL 的 `derive_srtp_keys()` 现在固定导出 60 字节
   （16+16+14+14，`dtls_gmssl_session.cpp:255-259`），
   它**只能**服务 AES-CM 系 profile。**若要 SM4-GCM，导出长度必须变成
   `2*(16+12) = 56` 字节** —— 这**要改 GmSSL DTLS 后端**，
   而 ADR-081 §1.4 说「这条路径不需要改 DTLS 侧」。**那句话是错的。**
2. wolfSSL 的 `wolfSSL_export_dtls_srtp_keying_material()` 的长度
   也是**按 profile 表**算的（`profile->kdfBits`，
   `ssl_api_dtls.c:620-647`）—— AES-GCM 那项是
   `((128 + 96) * 2) / 8 = 56` 字节。**所以 wolfSSL 侧本来就有 56 字节这条路径。**
   nimrtc 的 wolfSSL 后端若要支持 SM4-GCM，对应的 kdfBits 应是 `((128+96)*2)/8 = 56`。

**这个不一致必须在实施前解决**，否则 A6 会在「salt 到底是 14 还是 12 字节」
这个问题上写出一个与 ADR-081 §4 冲突的实现。

### A.6 ADR-081 §4 与 A6/A7 规格 §四 的 nonce 公式是错的（**最严重的一条**）

ADR-081 §4 与 `specs/slices/v1-gm-srtp-backend.md` §四 都写：

```
nonce = (k_s * 2^16) XOR (SSRC * 2^64) XOR (packet_index * 2^16)
```

**这个公式是 AES-CM 的 IV 公式（RFC 3711 §4.1.1），不是 GCM 的。**
ADR-081 §4 与 A6/A7 规格都声称它「按 RFC 7714 §9.1」，
但 RFC 7714 §8.1 的 GCM IV 形式完全不同：

```
RFC 7714 §8.1： 12-octet IV = (0x0000 || SSRC || ROC || SEQ)  XOR  salt
                 ← 2 字节 pad、SSRC 在**第 3..6 字节**、ROC 第 7..10 字节、SEQ 最后 2 字节
RFC 3711 §4.1.1（AES-CM）：IV = (k_s * 2^16) XOR (SSRC * 2^64) XOR (i * 2^16)
                 ← SSRC 在**第 5..8 字节**，低 16 位留空给计数器
```

用 RFC 7714 §16 的官方测试向量实算即可看出差别
（salt = `517569642070726f2071756f`，SSRC = `5501a0b2`，SEQ = `f17b`）：

| 公式 | 得到的 IV | |
|---|---|---|
| RFC 7714 §8.1（正确） | `51 75 3c 65 80 c2 72 6f 20 71 84 14` | ✅ 与 RFC 7714 §16.1 印出的 IV 逐字节相同 |
| ADR-081 §4 的公式 | `04 74 c9 d6 20 70 72 6f d1 0a 75 6f` | ❌ 完全不同 |

**这个错误的后果不是「不互通」，而是「nonce 复用」。**
按 ADR-081 的公式，SSRC 落在 IV 的第 5..8 字节，
而 GCM 的 nonce 只有 12 字节 = 96 bit，其中 **`SSRC(32) || ROC(32) || SEQ(16)`
正好占满 80 bit**。用错公式后：
- SSRC 与 ROC/SEQ 的位域**互相错位**，
- SSRC 实际只贡献了 IV 的中间 32 位，ROC 与 SEQ 会**溢出到 salt 区之外**，
- 更严重的是：**32 bit 的 SSRC 只被用掉一部分**，
  不同 SSRC 之间的 nonce 区分度被压缩，
  且 `packet_index << 16` 让 48-bit 的 `ROC||SEQ` 只用了 IV 的 32..79 位，
  **低 16 位恒为 0** —— 也就是 **SEQ 不参与 nonce**。

**SEQ 不参与 nonce 意味着同一个 ROC 下的 65536 个包，nonce 只有 32 bit 的区分度**
（且那 32 bit 还是 ROC 的低 32 位），而 GCM 在同一 key 下**绝不能复用 nonce**。
这是**密钥流复用**，属于密码学上的灾难性缺陷，
不是「互通失败」，是**静默地降低了保护强度**。

> **注意 ADR-081 自己写对了、但规格写错了的那一半**：
> ADR-081 §4 末尾写「与 RFC 7714 的 AES-128-GCM 一样使用 96-bit nonce
> （RFC 7714 的 AES-GCM SRTP 用 12 字节 nonce，其中 4 字节为 0）」——
> 这句**是对的**（12 字节 nonce 的前 2 字节是 pad 0，
> 且 RFC 7714 的 salt 也是 12 字节，与 §A.5 的结论一致），
> 但**紧挨着它的那个公式是 AES-CM 的**，两者自相矛盾。
> A6/A7 规格只抄了公式、没抄那句限定，于是把错的部分固化了。

**正确的 GCM nonce 公式**（RFC 7714 §8.1，SRTP）：

```
nonce[12] = salt[12] XOR (0x0000 || SSRC[4] || ROC[4] || SEQ[2])
```

SRTCP 侧（RFC 7714 §9.1）是**另一个**形式：

```
nonce[12] = salt[12] XOR (0x0000 || SSRC[4] || 0x0000 || E_bit || SRTCP_index[31])
```

ADR-081 §4 与 A6/A7 规格把 SRTCP 那条写成
「`E || SRTCP index` 参与 nonce/AAD 构造」，方向对，
但**没说清 E 位的宽度与它在 12 字节里的位置**（第 9 字节的最高位），
实施时容易写错。

**这一条必须在 A6 实施前更正规格**，否则会写出一个
「SEQ 不进 nonce」的 GCM 实现 —— 它能通过所有往返测试
（往返测试用同一个函数加密解密，自洽），
**但保护强度已经被破坏了**，而且不会有任何测试报错。

### A.9 A6/A7 实施记录（2026-11-30）

A6（后端 + fail-open 消灭）与 A7（向量）已实施。
实施过程中**核实**并**修正**了本 ADR 的三处表述，
下面记录改了什么、依据是什么。

#### A.9.1 §4 的 SRTCP nonce 里的 E_bit —— 改：E_bit **不进 nonce**

本 ADR §4 原先写 `0x0000 || SSRC[4] || 0x0000 || E_bit || SRTCP_index[31]`，
并说「E_bit 位于第 9 字节的最高位」。
**RFC 7714 §9.1 不是这样**：nonce 的第 8 字节最高位是**固定的 0**，
E_bit 只出现在**线上 trailer 字**与 **AAD** 里。

**依据（实算，不是推断）**：RFC 7714 §17.1 的官方向量给出
salt = `517569642070726f2071756f`、SSRC = `0x51616e74`、index = 1
时的 IV = `51 75 24 05 52 03 72 6f 20 71 70 bb`。
把 nonce 第 8 字节的最高位取 **0** 才对得上；取 E_bit 则对不上。
**只有「E_bit 不进 nonce」这一种写法能复现 RFC 印出的 IV。**

#### A.9.2 §4 的 SRTCP 线上布局 —— 补：tag 在 cipher 之后，index 在最后

RFC 7714 §9.2 的 AEAD SRTCP 布局与 AES-CM 的不同：

```
线上：  [ RTCP 头 (8) ][ cipher ][ tag (16) ][ E_bit | index (4) ]
AAD：   [ RTCP 头 (8) ][ E_bit | index (4) ]        // 12 字节
```

A6 按此实现，A7 的 V6 用例钉死了这个布局。

#### A.9.3 §2 的「右对齐」—— 补：两行取位表

本 ADR §2 写了 `x = key_id XOR master_salt`，
但**没写清右对齐在 12 字节与 14 字节 salt 下的具体落点**，
实施时容易写成 libsrtp 那种「左对齐 / 右侧补零」。
§2 已补上取位表，并明确：

- 12 字节 salt → salt 在 `x[4..15]`、label 在 `x[9]`、
  左移后 salt 在 `IV[0..11]`、label 在 `IV[5]`；
- 14 字节 salt（RFC 3711 B.3）→ salt 在 `x[2..15]`、label 在 `x[9]`、
  左移后 salt 在 `IV[0..13]`、label 在 `IV[7]`。

**RFC 3711 Appendix B.3 印的就是 14 字节那一行**，
A7 的 V1 直接拿它做断言 —— 取位规则错一个 bit 就会红。

#### A.9.4 实施中发现的两个**非语义**问题（记录以免复发）

| 问题 | 现象 | 处置 |
|---|---|---|
| `gmssl/mem.h` 没有 `extern "C"` | 从 C++ 翻译单元包含它，`gmssl_secure_clear` 被 mangle，链接报 LNK2019 | 把该头文件包在 `extern "C" { ... }` 里包含。**这不是 GmSSL 的 bug** —— 那个头是纯 C 头，`sm4.h` 反而有 `extern "C"` 保护 |
| `prf_iv` 的 salt 长度被写死成 12 | V1 向量要用 RFC 3711 B.3 的 **14 字节** salt 来钉取位规则，写死 12 就对不上 | `prf_iv` 改成显式收 salt 长度；后端内部仍传 12 |

#### A.9.5 V1–V8 的锚点与它们各自证明什么

| 向量 | 锚点 | 证明什么 |
|---|---|---|
| V1 | RFC 3711 Appendix B.3 的 `x*2^16`（14 字节 salt，label 0x00 与 0x02） | **PRF 的取位规则**（右对齐 + `x*2^16`）。取位错 → 红 |
| V2 | GmSSL 实跑的 SM4 PRF 输出（session key / session salt） | SM4 侧的派生链 |
| V3 | `key_derivation_rate = 0` → 连发 8 个包后派生结果不变 | PRF 与包序号**无关**（取代原「计数器回绕」用例） |
| V4 | protect → unprotect 恒等；篡改 tag / 篡改 payload 均被拒 | 往返 + 拒错 |
| V5 | RFC 7714 §16.1 的官方向量（同构对照） | **SRTP nonce 构造** |
| V6 | RFC 7714 §17.1 的官方向量 + 线上布局 | **SRTCP nonce / E 域 / 线上布局** |
| V7 | `to_libsrtp_profile(Sm4Gcm) == 0xFFFFFFFF` + libsrtp 后端拒绝 id 4 | fail-open 已死 |
| V8 | 保留值 == `kLibsrtpProfileUnsupported` | 契约一致 |

> **V5/V6 的「同构对照」是什么意思**：RFC 7714 的官方向量是给
> **AES-GCM** 的。我们不能拿它当 SM4-GCM 的密文向量用
> （块密码不同），所以它被用来钉**构造规则**：
> nonce 的**字节布局**与 RFC 印出的 IV 逐字节一致。
> 这正是「结构对不对」能独立验证的地方。
>
> **互通的诚实表述**：V4 证明的是**本实现自洽**（两个 NimRTC 实例之间）。
> 它**不**证明与第三方国密产品互通 —— ADR-081 §Open questions 第 1 条
> 已定「互通对象是同样跑 NimRTC 的对端」，所以**不存在**
> 与外部产品互通的要求。

### A.7 其它已核实的细节

| 事实 | 位置 |
|---|---|
| `to_libsrtp_profile(CryptoSuite::Sm4Gcm)` 今天返回 `srtp_profile_aes128_cm_sha1_80`（**fail-open**，ADR-081 §3 要消灭的就是它） | `src/modules/srtp/src/srtp.cpp:64` |
| libsrtp 后端已经有「未知 suite id 拒绝而不是默认」的机制，A6 要沿用它而不是另起一套 | `src/modules/srtp/src/libsrtp_backend.cpp:63-91` |
| GmSSL 有现成的 SM4-GCM API：`sm4_gcm_encrypt` / `sm4_gcm_decrypt`，**默认 IV 12 字节、默认 tag 16 字节** —— 与 ADR-081 的 96-bit nonce / 128-bit tag 一致 | `src/third_party/gmssl/src/include/gmssl/sm4.h:88-136` |
| GmSSL 的 `sm4_gcm_encrypt` 的 IV 长度下限是 1、上限 64，默认 12 —— 96-bit nonce **可以直接喂** | 同上 |
| `SrtpKeyingMaterial.profile` 字段**从来没被赋过值**（两个后端都没有）—— DTLS 侧与 SRTP 侧的 profile 从来没有真正「对齐」过 | `dtls_gmssl_session.cpp:874-893`、`dtls_wolfssl_session.cpp` |
| `src/modules/dtls/include/nimrtc/dtls/dtls_types.hpp:101` 的 `SrtpProfile` 枚举值确实就是 IANA id | 同上 |

### A.8 核实结论对 Gate A 排期的影响

核实下来，A6/A7 本身的**实现成本没有变大**（GmSSL 的 SM4-GCM API 现成，
nonce 是 12 字节、tag 是 16 字节，都与 ADR-081 的意图一致），
但**规格里有三处必须先改**：

| # | 位置 | 问题 | 修正 |
|---|---|---|---|
| 1 | A6/A7 规格 §四、ADR-081 §4 | GCM nonce 用了 AES-CM 的公式 → **SEQ 不进 nonce**（nonce 复用） | 改成 RFC 7714 §8.1 的 `0x0000\|\|SSRC\|\|ROC\|\|SEQ` |
| 2 | A6/A7 规格 §三、ADR-081 §1.3 | 「PRF 必须自己实现 mod-2^16 计数器」的理由是错的；**V3 回绕用例测不到它想测的东西** | 理由改成「PRF 的 IV 是 `x * 2^16`，不是任意初始 ctr」；**V3 删掉或改成「PRF 输出与包序号无关」** |
| 3 | ADR-081 §1、§1.4 | master salt 14 字节 vs GCM 的 12 字节；「DTLS 侧不用改」是错的 | master salt 改 12 字节；GmSSL 的 `derive_srtp_keys()` 要改（56 字节导出） |

**A8 的问题最大**：它原本被设计成「加一个字段 + 让 DTLS 协商出同一个 profile」，
但核实结果是 **GmSSL 完全不发 `use_srtp`、wolfSSL 只认 4 个硬编码 IANA profile、
`use_srtp` 线上传的是数字 id 不是名字**。
也就是说 A8 要交付的「协商」在当前依赖下**没有落脚点**：
- 与 wolfSSL 对端 → **不可能**协商出 SM4-GCM（收侧硬性要求 id < 16）；
- 与 GmSSL 对端 → GmSSL **根本不发** `use_srtp`，也**没有**自定义 extension 的 API。

A8 要真正成立，得先回答「profile 走哪条路协商」：
DTLS `use_srtp`（需 NimRTC 自己实现扩展收发，且要改 GmSSL）、
还是 SDP `a=crypto`（需扩 `src/modules/sdp/**` 写集）、
还是**不做协商**，让 SM4-GCM 只在「两侧都是 NimRTC 且配置一致」的部署里可用
（此时 profile 对齐靠配置而非协议，**但这就必须有一个明确的
「profile 不匹配 → 媒体流解不开」的可诊断失败路径**）。

**这三条路的取舍是 owner 的决定，不是实现细节** —— 见 §Open questions 第 3 条。
