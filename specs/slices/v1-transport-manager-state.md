# Slice: v1-transport-manager-state

## Summary

**把 `NimRTCEngine::Impl` 里的传输栈状态搬进 `TransportManager` 的 pimpl，
让 `src/engine/src/engine_impl.hpp` 腾出余量、让后续各搬移片不必再碰 `src/engine/src/engine_impl.hpp`。**

这是 A4 的第三段拆分（A4a 骨架 → **A4b1 状态搬运** → A4b2..A4b6 逐段搬实现）。

**为什么要这么拆**：A4b 单片曾三次卡死（agent 反复 grep `impl_->` 引用、
无限递归查询、零产出）。根因有二：
1. A4a 起草的 12 个方法签名与真实 27 个 `NimRTCEngine::` 成员**对不上** ——
   agent 必须先做完整对照才敢动手，一做就陷进去；
2. 每片都要碰 `src/engine/src/engine_impl.hpp`，而它只有 400 行、**余量为零**。

本片先把「搬状态」这件**一次性、纯机械**的事独立做完，后续各片就只碰
`src/engine/src/engine_transport.cpp` + `src/engine/src/transport_manager.cpp` 两个文件。

## 现状核实（2026-11-27，`version/v5` @ `6b88cbb7`）

`src/engine/src/engine_impl.hpp` 共 **401 行**（`tools/check_engine_layering.py` 的
`STATE_HEADER_MAX_LINES = 400`，**已超 1 行**）。`struct NimRTCEngine::Impl` 在第 264 行起。

传输相关成员（**本片要搬的**）：

| 行 | 声明 | 类型来源 | 谁在用 |
|---|---|---|---|
| 282 | `std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;` | `只读 `src/modules/dtls/include/nimrtc/dtls/dtls_session_iface.hpp`` | `src/engine/src/engine_transport.cpp`（ICE恢复 / 通话状态 / ICE闸 / 入站 / SRTP） |
| 283 | `std::unique_ptr<srtp::SrtpContext> srtp;` | `只读 `src/modules/srtp/include/nimrtc/srtp/srtp.hpp``（**具体后端**） | `src/engine/src/engine_transport.cpp`（DTLS / SRTP） |
| 294 | `TransportSession session;` | `只读 `src/modules/transport/include/nimrtc/transport/transport_stack.hpp`` | `src/engine/src/engine_transport.cpp`（策略/会话） |
| 302 | `detail::SecurityState security;` | 只读 `src/engine/src/engine_security_state.hpp` | `src/engine/src/engine_transport.cpp`（ICE恢复 / 通话状态 / ICE闸 / 入站） |
| 310 | `detail::FeedbackState feedback;` | 只读 `src/engine/src/engine_feedback_state.hpp` | `src/engine/src/engine_transport.cpp`（BWE / 节奏码率） |

**本片不搬**（留给后续片，避免牵连媒体平面）：
`detail::XrState xr`（318）、`detail::VideoState video_state`（326）、
`detail::RtcpProcessor rtcp_processor`（319，A3 已交付）、`detail::SessionState session_state`（328）。

## 目标

1. **`TransportManager` 的 pimpl（`src/engine/src/transport_manager.cpp` 里的 `struct TransportManager::Impl`）
   持有上述 5 个成员**；`src/engine/src/transport_manager.hpp` **只暴露方法签名**，
   header 里**不出现** `dtls::IDtlsSession` / `srtp::SrtpContext` / `TransportSession`
   这些具体类型 —— **A4a 钉死的 header 纪律不得破坏**。
2. **`Impl` 里的这 5 个成员被删除**，改为通过 `TransportManager` 的**访问器**取用。
   访问器**只在 `src/engine/src/transport_manager.hpp` 里声明**，实现在 `.cpp`（pimpl 转发）。
3. **`src/engine/src/engine_impl.hpp` 行数 ≤ 400**（本片净减，且给后续片留余量）。
4. **零行为变更** —— 只搬家，不改逻辑、不改顺序、不改语义。

### 关键设计决策（owner 已定，**实施照此定，不要再纠结**）

**Q1：`TransportManager` 怎么暴露这 5 个成员给 `src/engine/src/engine_transport.cpp` 用？**

答：**加窄访问器**，只给后续搬移片真正需要的入口，不给 `Impl&`：

```cpp
// src/engine/src/transport_manager.hpp（访问器声明，类型用接口/前置声明，不用具体后端）
std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls_session() const;
srtp::SrtpContext* srtp_context() const;          // ← 见 Q2
TransportSession& transport_session();              // ← 见 Q3
detail::SecurityState& security_state();
detail::FeedbackState& feedback_state();
```

**Q2：`srtp_context()` 返回 `srtp::SrtpContext*` —— 那不就是具体后端类型进 header 了？**

答：**是**，所以本片**不返回它**。`SrtpContext` 是 `nimrtc::srtp` 的具体类，
A4a 的纪律是「header 不含具体后端类型」。

改法：`src/engine/src/transport_manager.hpp` **只前置声明** `namespace nimrtc::srtp { class SrtpContext; }`
（前置声明**不算**「含具体后端类型」—— 它不含任何定义、不含成员、不含依赖），
访问器返回 `nimrtc::srtp::SrtpContext*`。若守则/评审认为前置声明也算违规，
**改用 `void*` + 在 `.cpp` 里做 static_cast 的内部 helper**，并在 §实施发现记录。

> 这是本片唯一的自由度。先按「前置声明」做，它保持类型安全；
> 若 `tools/check_engine_layering.py`（只读）已有规则禁止，退回 `void*` 方案。

**Q3：`TransportSession` 呢？**

答：它来自 `只读 `src/modules/transport/include/nimrtc/transport/transport_stack.hpp``，是**传输栈的组合对象**，
不属于「具体后端」（它是引擎自己的组合，见只读 `src/engine/src/engine_session_state.hpp`
头注释的分类口径）。**允许**在 header 里出现，
但**必须**用 include 方式引入该头，而不是前置声明（它是按值成员，需要完整类型）。

**Q4：`dtls` / `security` / `feedback` / `session` 搬走后，`src/engine/src/engine_transport.cpp` 里
几百处 `impl_->xxx` 怎么办？**

答：逐处改成 `impl_->transport_manager.xxx()`。这是本片的**主体工作量**，
但它是**纯文本替换**（见下面的实施顺序）。

## 范围

- `src/engine/src/transport_manager.hpp`（改：加访问器声明）
- `src/engine/src/transport_manager.cpp`（改：pimpl 持有 5 个成员 + 访问器实现）
- `src/engine/src/engine_impl.hpp`（改：删 5 个成员 + 加 `TransportManager transport_manager;`）
- `src/engine/src/engine_transport.cpp`（改：`impl_->dtls` → `impl_->transport_manager.dtls_session()` 等）
- `src/engine/src/engine_session_state.hpp`（仅在需要腾行数时改，且只做搬入）
- `src/engine/CMakeLists.txt`（仅在需要时改）
- `tests/test_engine_transport_manager.cpp`（改：加访问器可用性断言）
- `tests/CMakeLists.txt`（仅在需要时改）
- `tests/acceptance/v1-transport-manager-state/acceptance.test.cjs`（新增）
- `CHANGELOG.md`
- `specs/slices/v1-transport-manager-state.md`

**显式不写**：

- 只读 `src/engine/src/engine.cpp`（本片不碰引擎主流程）
- 只读 `tools/check_engine_layering.py`（守则归 A4b6）
- 只读 `src/engine/include/nimrtc/engine/engine.hpp`（公共头，受 `NIMRTC_API_STABLE` 冻结）

只读参考：

- 只读 `src/engine/src/engine_impl.hpp` —— 成员声明与注释（搬移来源）
- 只读 `src/engine/src/engine_transport.cpp` —— 搬移目标与调用点
- 只读 `src/engine/src/engine_security_state.hpp` —— `detail::SecurityState`
- 只读 `src/engine/src/engine_feedback_state.hpp` —— `detail::FeedbackState`
- 只读 `src/engine/src/engine_session_state.hpp` —— `detail::SessionState` 与状态外置范式
- 只读 `src/engine/src/transport_manager.hpp` —— A4a 交付的骨架与纪律
- 只读 `src/engine/src/rtcp_processor.hpp` —— pimpl 协作类范本
- 只读 `src/engine/include/nimrtc/dtls/dtls_session_iface.hpp` —— `IDtlsSession` 接口
- 只读 `src/engine/include/nimrtc/srtp/srtp.hpp` —— `SrtpContext` 定义
- 只读 `src/engine/include/nimrtc/transport/transport_stack.hpp` —— `TransportSession` 定义
- 只读 `tools/check_engine_layering.py` —— 现有守则（本片不改，但必须仍通过）

> 若实施中发现必须改公共头（详见 `src/engine/include/nimrtc/engine/engine.hpp`），**停下来**写 ADR。

## 设计

### 一、`TransportManager` 的 pimpl 持有者

`src/engine/src/transport_manager.hpp` 里 A4a 已声明：

```cpp
private:
    struct Impl;             // pimpl-ish: 本片为空壳，A4b 填
    std::unique_ptr<Impl> impl_;
```

本片在 `src/engine/src/transport_manager.cpp` 里**定义**它：

```cpp
// src/engine/src/transport_manager.cpp
#include "src/engine/src/transport_manager.hpp"
#include "只读 src/engine/src/engine_security_state.hpp"      // detail::SecurityState
#include "只读 src/engine/src/engine_feedback_state.hpp"     // detail::FeedbackState
#include 只读 `src/modules/dtls/include/nimrtc/dtls/dtls_session_iface.hpp`
#include 只读 `src/modules/srtp/include/nimrtc/srtp/srtp.hpp`
#include 只读 `src/modules/transport/include/nimrtc/transport/transport_stack.hpp`

namespace nimrtc::engine::detail {

struct TransportManager::Impl {
    std::weak_ptr<nimrtc::dtls::IDtlsSession> dtls;
    std::unique_ptr<srtp::SrtpContext>        srtp;
    TransportSession                           session;
    detail::SecurityState                      security;
    detail::FeedbackState                      feedback;
};

TransportManager::TransportManager() : impl_(std::make_unique<Impl>()) {}
TransportManager::~TransportManager() = default;
```

**注意**：`TransportSession` 的**析构**可能依赖栈的关闭顺序。搬进 pimpl 后
`TransportManager` 的析构时机 = `Impl` 的析构时机，**晚于** `Impl` 里其它成员
（`unique_ptr<Impl>` 是 `Impl` 的最后一个成员，先析构 `Impl` 再析构 `impl_`）。
搬移后要**确认**：原来 `Impl` 里 `session` 的析构顺序相对 `dtls`/`srtp` 是否变了。
若变了且影响行为（栈先关还是后关），在 `TransportManager::Impl` 里**显式声明成员顺序**
使析构顺序与原来一致，并在 §实施发现记录。

### 二、`src/engine/src/engine_impl.hpp` 的改动

删掉这 5 行（连同其上方注释块要一并处理或保留 —— 注释若描述成员归属，
改写为「已移入 `TransportManager`」的指路注释）：

```cpp
std::weak_ptr<nimrtc::dtls::IDtlsSession>  dtls;
std::unique_ptr<srtp::SrtpContext> srtp;
TransportSession session;
detail::SecurityState security;
detail::FeedbackState feedback;
```

加一行：

```cpp
detail::TransportManager transport_manager;   // transport stack + transport state (v1-transport-manager-state)
```

**行数预算**：删 5 行 + 加 1 行 = 净减 4 行，加上不再需要的 include（若可删）
→ 401 → ≤ 395。**判据：≤ 395 行**（比 A4b 的 400 更紧，给后续片留余量）。

若因 include 不能删而达不到 ≤ 395，允许 ≤ 400，但**必须**在 §实施发现记录
实际行数与原因。

### 三、`src/engine/src/engine_transport.cpp` 的调用点改写（主体工作量）

**逐字替换表**（左边是现状，右边是搬后）：

| 现状 | 搬后 |
|---|---|
| `impl_->dtls` | `impl_->transport_manager.dtls_session()` |
| `impl_->srtp` | `impl_->transport_manager.srtp_context()` |
| `impl_->session` | `impl_->transport_manager.transport_session()` |
| `impl_->security` | `impl_->transport_manager.security_state()` |
| `impl_->feedback` | `impl_->transport_manager.feedback_state()` |

**注意赋值场景**：原 `impl_->dtls = some_shared_ptr;` 这种**写入**，
访问器要能返回可写引用 → `dtls_session()` 必须返回
`std::weak_ptr<nimrtc::dtls::IDtlsSession>&`（可写引用），不是按值返回。
`srtp_context()` 同理返回 `std::unique_ptr<srtp::SrtpContext>&`。
`transport_session()` / `security_state()` / `feedback_state()` 返回 `&`。

> **Q5：那 header 里出现 `std::unique_ptr<srtp::SrtpContext>&` 不就又是具体后端类型了？**
> 答：**是**，所以 `srtp_context()` 用**前置声明**（见 Q2）。
> `std::weak_ptr<nimrtc::dtls::IDtlsSession>&` 用 `IDtlsSession`（**接口**，非具体后端）→ 允许。
> `TransportSession&` / `detail::SecurityState&` / `detail::FeedbackState&` → 允许
> （前两者按 Q3，前两者是引擎自己的状态类型）。

### 四、实施顺序（**强制，按步走**）

**不许先通读引擎其它文件再动笔。** 按下列顺序，每步做完即 commit：

1. **第一步（改 `src/engine/src/transport_manager.cpp` 的 pimpl）**
   - 只读：`src/engine/src/transport_manager.hpp`、只读 `src/engine/src/engine_impl.hpp` 的 264–330 行。
   - 写 `struct TransportManager::Impl`（5 个成员）+ 构造函数 + 5 个访问器实现。
   - 只改 `src/engine/src/transport_manager.cpp`（`.hpp` 的访问器声明放这一步一起）。
   - **编译通过** → commit `feat(engine): hold transport stack state in TransportManager pimpl`。

2. **第二步（改 `src/engine/src/engine_impl.hpp`）**
   - 删 5 个成员、加 `TransportManager transport_manager;`。
   - **此时 `src/engine/src/engine_transport.cpp` 编译不过**（引用了已删成员）—— 这是预期的。
   - 不要 commit 编译不过的状态；先做第三步再一起 commit。
   - 若 include 可删则删（只读 `src/engine/src/engine_security_state.hpp` / 只读 `src/engine/src/engine_feedback_state.hpp` /
     只读 `src/modules/srtp/include/nimrtc/srtp/srtp.hpp` / 只读 `src/modules/dtls/include/nimrtc/dtls/dtls_session_iface.hpp` / 只读 `src/modules/transport/include/nimrtc/transport/transport_stack.hpp` —— 只要 `src/engine/src/engine_impl.hpp`
     自身不再需要）。

3. **第三步（改 `src/engine/src/engine_transport.cpp` 的调用点）**
   - 只读：`src/engine/src/engine_transport.cpp`（**只读这一个文件**，2587 行）。
   - 按 §三 的替换表逐处替换（用编辑器的全局替换，不要逐个手改）。
   - **编译通过** → commit `refactor(engine): route transport state access through TransportManager`。

4. **第四步（其它文件的引用点）**
   - 编译，若报错指向 只读 `src/engine/src/engine.cpp` 或其它文件里的 `impl_->dtls` 等，
     **只读**该文件，把它列进写集（用 `zelto set --field writes`）后再改。
   - 编译通过 → commit（若有）。

5. **第五步（测试与收尾）**
   - 改 `tests/test_engine_transport_manager.cpp`：加「5 个访问器可调用、不崩」
     的断言。
   - 新建 `tests/acceptance/v1-transport-manager-state/acceptance.test.cjs`。
   - 补 `CHANGELOG.md` 与 §实施发现。
   - 全绿 → commit `test(engine): cover TransportManager state accessors`。

## 验收标准

### 一、搬运正确

1. `src/engine/src/engine_impl.hpp` 中**不再有** `dtls` / `srtp` / `session` /
   `security` / `feedback` 这 5 个成员（作为 `Impl` 的直接成员）。
2. `src/engine/src/transport_manager.cpp` 的 `struct TransportManager::Impl` **持有**这 5 个成员。
3. `src/engine/src/transport_manager.hpp` **不含** `srtp::SrtpContext` 的**定义**
   （只允许前置声明）、**不含** `impl_->`、**不含** `NimRTCEngine::Impl`、
   **不含** `src/engine/src/engine_impl.hpp`。
4. 访问器返回**可写引用**（`&`），调用点没有「赋值给临时」的编译错误。

### 二、行为不变

5. 现有传输相关单测全绿：`ctest -R 'Transport|transport|Ice|ice|Dtls|dtls|Srtp|srtp'`。
6. 全部单测全绿（`ctest` 全量）。
7. `src/engine/src/engine_transport.cpp` 的**逻辑**未变 —— 只应有 `impl_->` → 访问器的机械替换
   与相应 include 调整；`git diff` 里不应出现控制流改动。

### 三、预算与门禁

8. `src/engine/src/engine_impl.hpp` 行数 **≤ 395**（若因 include 不能删而达不到，
    允许 ≤ 400，但须在 §实施发现记录实际值与原因）。
9. `tools/check_engine_layering.py` **未改动**，且在本 tree 上**通过**。
10. 公共头只读 `src/engine/include/nimrtc/engine/engine.hpp` 的 diff **为空**；
    只读 `scripts/api_freeze_scan.js` / 只读 `scripts/check_api_manifest.py` 通过。

### 四、文档

11. `CHANGELOG.md` 有对应条目：「传输栈状态（DTLS / SRTP / TransportSession /
    SecurityState / FeedbackState）移入 `TransportManager`，行为不变」。
12. `specs/slices/v1-transport-manager-state.md` 在实施结束时补「实施发现」，
    至少记录：访问器的最终形态、析构顺序是否变化、`src/engine/src/engine_impl.hpp` 实际行数。

## 归属

版本 `v5`。

**前置**：`v1-transport-manager-scaffold`（A4a，已合入 `version/v5` @ `6b88cbb7`）。

**后续**：`v1-transport-manager-bwe`（A4b2）、`v1-transport-manager-session`（A4b3）、
`v1-transport-manager-pacing`（A4b4）、`v1-transport-manager-ice`（A4b5）、
`v1-transport-manager-tick`（A4b6）—— 本片是它们的共同前置。

## 实施发现

（实施结束时填写）
