# ADR-086 — TURN-over-TLS 客户端的版本策略与所有权不变量

- **Status**: Accepted
- **Date**: 2026-12-29
- **Supersedes**: —
- **Related**: ADR-037（TURN/TLS 信任锚）、ADR-018（带宽信号策略，本 ADR 的触发来源之一不在此列，仅为同一轮 review 的产出）

## 背景

2026-12-29 的每日 Review 在 `src/modules/ice` 上判出两条"代码正确、但契约没有被写下来"的问题。它们都不是 bug，而是**未记录的决定**，而一份没有记录的决定在下一次重构里就会被当成失误改掉。

### 问题一：TLS 版本是硬编码的，且没有暴露成策略

`TurnTlsClient` 的构造直接把方法钉在 `wolfTLSv1_2_client_method()`：

```cpp
WOLFSSL_CTX* ctx = wolfSSL_CTX_new(wolfTLSv1_2_client_method());
```

RFC 8656 §12 只说控制连接要跑 TLS，没有规定版本；RFC 6062 §3.2 同理。现状是"只能用 1.2"，而 wolfSSL 构建里 `WOLFSSL_TLS13` 是打开的（`src/third_party/wolfSSL/CMakeLists.txt`，DTLS 1.3 才被刻意关掉）。也就是说：**能力在库里，策略在代码里，配置在代码外**——部署方想让某个 relay 走 1.3，唯一办法是改代码重编。

### 问题二：`turn_tls_` 与 `agent` 的析构顺序靠调用纪律维持，而不是靠类型

`IceTransport::Impl` 把 `TurnTlsClient` 交给 libjuice 的 seam，libjuice 通过 seam 的 `ctx` 回指这个对象（`Session::owner`）。注释写的是"The TLS client is owned here and outlives the libjuice agent"，但：

- `agent` 声明在 `Impl` 的第 ~408 行，`turn_tls_` 在第 ~558 行；
- C++ 成员按**声明逆序**析构，因此 `turn_tls_` 会**先**于 `agent` 被释放；
- 真正保证顺序的是 `IceTransport::close()` 里显式 `juice_destroy(agent)`，而 `close()` 是否被调用，是 `IceTransport` 的析构函数体决定的，不是类型系统决定的。

今天不会崩，因为 `~IceTransport()` 一定调 `close()`。但只要有人把 `agent` 换成智能指针、或者在 `Impl` 上新增一条不走 `close()` 的销毁路径，`Session::owner` 就是悬垂指针——而它唯一的作用就是**写错误信息**，所以崩溃会出现在"连接失败"的路径上，看起来像网络问题。

## 决策

### 决策 1：版本是一个**钉死值**，不是范围；默认不变

`TurnTlsClient::Config::version` 是 `Config::TlsVersion { Tls12, Tls13 }`，默认 `Tls12`。

- **没有"1.2 或更新"这一档。** 一个"最低 1.2、最高随构建"的写法会在升级 wolfSSL 时悄悄把线上控制连接切到 1.3，而控制连接背后是**未加密的 TURN 凭证**：真出问题，现场是"relay 候选突然不出现"，日志里只有一次握手失败。跨版本协商是部署方要买的东西，不是升级的赠品。
- **`Tls13` 是 opt-in，且不降级。** 请求 1.3 而构建没有 `WOLFSSL_TLS13` 时，客户端**不可用**并把原因写进 `last_error()`（`"TLS 1.3 was requested but this wolfSSL build has no TLS 1.3 (WOLFSSL_TLS13 is off)"`）。这与空 `ca_file` 的既有做法一致：能验证不了就说验证不了，不退回更弱的路径。
- **能力探测是编译期常量、运行期函数**（`TurnTlsClient::tls13_available()`），让构造函数里的拒绝分支是一个普通 `if`，而不是把 `#ifdef` 塞进错误处理中间。

ICE 层对外暴露为 `IceConfig::turn_tls_version`（`TurnTlsVersion::Tls12/Tls13`）。

### 决策 2：引擎层的旋钮不在本 ADR 范围内，且理由写在这里

`TurnCredentials`（引擎的 per-credential 结构）**没有**加 `turn_tls_version`。原因是它到 ICE 的传递路径是 `plugins::IICETransport::set_turn_credentials(...)` 的**位置参数列表**（已有 `host, port, username, password, transport, verify_peer, ca_file, tls_server_name` 等）。加一个参数就改一次插件接口签名，属于 v1.5 的接口批次，不该跟着一次 review 修复混进来。

因此：**今天想让引擎走 1.3 的宿主还没有旋钮**。这是已知的、被记录的缺口，不是被忽略的缺口。ICE 层的用户（直接持有 `IceTransport` 的宿主、`examples/`、测试）已经可以用。

### 决策 3：所有权不变量由 `~Impl` 保证，并写进注释

`IceTransport::Impl` 增加显式析构体，函数体里 `juice_destroy(agent)`：

```cpp
~Impl() {
    if (agent) { juice_destroy(agent); agent = nullptr; }
}
```

析构体**先于**任何成员析构执行，所以无论 `turn_tls_` 声明在什么位置、无论 `close()` 有没有被调用，agent 一定先于 TLS 客户端消失。这一条把"客户端比 agent 活得久"从**调用纪律**变成**类型属性**。

声明顺序**没有被挪动**：挪动它只会让注释与代码"看起来一致"，而真正的保证来自析构体。注释改为说明这一点，避免下一个人以为顺序就是保证。

## 后果

**正面**

- 版本成为可配置策略，且默认行为逐字节不变（`Tls12` 仍走 `wolfTLSv1_2_client_method()`）。
- 拒绝路径可诊断：请求 1.3 而构建不支持时，`last_error()` 直接说明原因，而不是握手超时。
- 生命周期不变量由析构体保证，`close()` 不再是唯一防线。

**代价**

- ICE 层多了一个枚举与一个配置字段；`TurnTlsVersion` 与内部 `Config::TlsVersion` 是两份枚举，映射处是一个显式三元（故意不用 `static_cast`：两份枚举的顺序不应该被当作契约）。
- 引擎层仍然只能在 1.2 上用 TLS（默认档），要 1.3 得等 `set_turn_credentials` 的签名批次。

**验证**

- `TurnTls.TheClientPinsTls12ByDefault`：默认档是 1.2，且客户端可用。
- `TurnTls.RequestingTls13EitherPinsItOrSaysTheBuildCannot`：构建支持则可用，不支持则不可用且原因里出现 `TLS 1.3`。
- `TurnTls.HandshakeSucceedsWhenTls13IsPinnedAtBothEnds`：服务端**只**提供 1.3，客户端钉 1.3，握手完成并协商到 `TLS13-AES256-GCM-SHA384`。这条用例让"策略真的传到了 wolfSSL"成为可观测量，而不只是构造函数的返回值。
- 本机实测（本 ADR 落地时）：`test_turn_tls_test` 14/14、`test_ice_test` 13/13、`test_turn_relay_test` 10/10。

## 未做的事（明确记录）

1. **引擎层旋钮**：见决策 2。
2. **"最低 1.2 / 最高随构建"档**：需要一条独立的线去验证 coturn 与常见中间盒在 1.3 下的表现，目前没有测量，所以不做。
3. **协商到的版本上报**：`TurnTlsClient` 没有暴露"实际用了哪个版本"。要加就得在 `Session` 里存 `wolfSSL_version()` 的结果，属于可观测性增强，与本 ADR 的决策正交，另行处理。
