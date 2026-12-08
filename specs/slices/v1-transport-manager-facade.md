# Slice: v1-transport-manager-facade

## Summary

**给 `TransportManager` 装上指向引擎传输状态的窄访问器，让后续各搬移片只碰两个文件。**

A4 拆分序列的第 1 片（A4a 骨架已合入 `version/v5` @ `6b88cbb7`）。

**本片不搬走任何状态**。它只做一件事：让 `TransportManager` 能**读到并改写**
`Impl` 里的 5 个传输状态成员，方式是把这些成员的**引用**注入进去。
之后每一片搬移（A4b2~A4b6）只需要改 只读 `src/engine/src/engine_transport.cpp`（把 `impl_->xxx`
换成 `impl_->transport_manager.xxx()`）和 `transport_manager.cpp`（填实现），
**其余 8 个引用这些成员的 TU 一行都不用动**。

### 为什么是这个设计（与上一版规格的关键差异）

上一版 A4b1 想把 5 个状态成员**搬进** `TransportManager` 的 pimpl。实测发现这不成立：

`impl_->dtls` / `srtp` / `session` / `security` / `feedback` 在**9 个 TU** 里被引用 ——
只读 `src/engine/src/engine.cpp`、只读 `src/engine/src/engine_control.cpp`、只读 `src/engine/src/engine_media.cpp`、只读 `src/engine/src/engine_signaling.cpp`、
只读 `src/engine/src/engine_dtmf.cpp`、只读 `src/engine/src/engine_rtcp_xr.cpp`、只读 `src/engine/src/engine_timeline.cpp`、
只读 `src/engine/src/engine_transport_stats.cpp`、只读 `src/engine/src/engine_video_streams.cpp`。
其中 只读 `src/engine/src/engine_media.cpp` / 只读 `src/engine/src/engine_video_streams.cpp` 属于**媒体平面**（A1/A2 的地盘）。

搬走它们 = 一次改 9 个文件、且跨到媒体平面 —— 既是巨量改动，又会与 A1/A2 撞车。
更要命的是：写集只授权了 只读 `src/engine/src/engine_transport.cpp`，agent 撞上写集守卫后
**没有合法的扩写集途径**（C9：写集是人批准的边界，agent 无权自扩），
于是它转去逆向 Zelto 自己的实现（只读 `src/hook/pretool.ts` / 只读 `src/cli/commands/runtime-guard.ts`）想找后门，
40 分钟预算全烧在这上面、零产出。**这是上一版规格的设计缺陷，不是 agent 的问题。**

改成「注入引用」后，状态留在原地（`Impl` 不变，其它 8 个 TU 不变），
`TransportManager` 只是一个**门面**——这本来就是 ADR-025 的原意：
「共享状态按引用传递」，而不是「协作类拥有状态」。

## 目标

1. `TransportManager` 暴露 5 个窄访问器，返回 `Impl` 中对应成员的**可写引用**：
   `dtls_session()` / `srtp_context()` / `transport_session()` /
   `security_state()` / `feedback_state()`。
2. **状态不搬家** —— `Impl` 里那 5 个成员**原地不动**，其它 TU 的引用**一行不改**。
3. **`engine_impl.hpp` 行数 ≤ 400**（守则上限，见 §三）。
4. **零行为变更** —— 只加门面，不改逻辑、不改顺序、不改语义。

## 范围

- `src/engine/src/transport_manager.hpp`（改：加 5 个访问器声明 + 改构造函数签名）
- `src/engine/src/transport_manager.cpp`（改：pimpl 存引用 + 实现 5 个访问器）
- `src/engine/src/engine_impl.hpp`（改：include + 加 `TransportManager` 成员 + 构造时注入）
- `src/engine/src/只读 `src/engine/src/engine.cpp`（改：若 `Impl` 的构造点在这里，需要注入参数 —— **见 §四**）
- `tests/test_engine_transport_manager.cpp`（改：加访问器可用性断言）
- `tests/acceptance/v1-transport-manager-facade/acceptance.test.cjs`（新增）
- `CHANGELOG.md`
- `specs/slices/v1-transport-manager-facade.md`

显式**不写**：

- 只读 `src/engine/src/只读 `src/engine/src/engine_media.cpp`（媒体平面，A1/A2 的地盘）
- 只读 `src/engine/src/只读 `src/engine/src/engine_video_streams.cpp`（同上）
- 只读 `src/engine/src/只读 `src/engine/src/engine_control.cpp`
- 只读 `src/engine/src/只读 `src/engine/src/engine_signaling.cpp`
- 只读 `src/engine/src/只读 `src/engine/src/engine_dtmf.cpp`
- 只读 `src/engine/src/只读 `src/engine/src/engine_rtcp_xr.cpp`
- 只读 `src/engine/src/只读 `src/engine/src/engine_timeline.cpp`
- 只读 `src/engine/src/只读 `src/engine/src/engine_transport_stats.cpp`
- 只读 `src/engine/src/engine_transport.cpp`（**下一片**才动它 —— 本片只在必要时读）
- 只读 `tools/check_engine_layering.py`（守则归 A4b6）
- 只读 `src/engine/include/nimrtc/engine/engine.hpp`（公共头，受 `NIMRTC_API_STABLE` 冻结）
- 只读 `src/modules/transport/include/nimrtc/transport/transport_stack.hpp`
- 只读 `src/modules/srtp/include/nimrtc/srtp/srtp.hpp`
- 只读 `src/modules/dtls/include/nimrtc/dtls/dtls_session_iface.hpp`
- 只读 `src/engine/src/只读 `src/engine/src/engine_security_state.hpp`
- 只读 `src/engine/src/只读 `src/engine/src/engine_feedback_state.hpp`

只读参考：

- 只读 `src/engine/src/engine_session_state.hpp` —— `detail::SessionState`
- 只读 `src/engine/src/rtcp_processor.hpp` —— 协作类范本（A3 已交付）

> 若实施中发现必须改公共头（详见 `src/engine/include/nimrtc/engine/engine.hpp`），**停下来**写 ADR。

## 设计

### 一、`TransportManager` 的注入式构造

`transport_manager.hpp`：

```cpp
class TransportManager {
public:
    // 注入式构造：协作类**不拥有**状态，只持有引用。
    TransportManager(
        std::weak_ptr<nimrtc::dtls::IDtlsSession>& dtls,
        std::unique_ptr<nimrtc::srtp::SrtpContext>& srtp,
        TransportSession& session,
        detail::SecurityState& security,
        detail::FeedbackState& feedback);
    ~TransportManager();

    // ---- 窄访问器（返回可写引用）----
    std::weak_ptr<nimrtc::dtls::IDtlsSession>& dtls_session();
    std::unique_ptr<nimrtc::srtp::SrtpContext>& srtp_context();
    TransportSession& transport_session();
    detail::SecurityState& security_state();
    detail::FeedbackState& feedback_state();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
```

`transport_manager.cpp`：

```cpp
struct TransportManager::Impl {
    // 引用，不拥有。生命周期由 Impl 负责（Impl 死 → 引用失效）。
    std::weak_ptr<nimrtc::dtls::IDtlsSession>& dtls;
    std::unique_ptr<nimrtc::srtp::SrtpContext>& srtp;
    TransportSession& session;
    detail::SecurityState& security;
    detail::FeedbackState& feedback;
};

TransportManager::TransportManager(
    std::weak_ptr<nimrtc::dtls::IDtlsSession>& dtls,
    std::unique_ptr<nimrtc::srtp::SrtpContext>& srtp,
    TransportSession& session,
    detail::SecurityState& security,
    detail::FeedbackState& feedback)
    : impl_(std::make_unique<Impl>(Impl{dtls, srtp, session, security, feedback})) {}

std::weak_ptr<nimrtc::dtls::IDtlsSession>& TransportManager::dtls_session() { return impl_->dtls; }
// ... 其余四个同理
```

**引用成员的初始化顺序**：`Impl` 的引用成员必须在 `Impl` 构造时绑定 —— 用聚合初始化
（`Impl{...}`）最直接。若编译器对引用成员的聚合初始化报错，
改用 `Impl` 的构造函数，逐个赋值。**两种都可，不要引入第三种写法。**

### 二、header 纪律（A4a 钉死的四条，不得破坏）

`transport_manager.hpp` 里：

- **不含** `impl_->`、**不命名** `NimRTCEngine::Impl`、**不 include** `engine_impl.hpp`
- **不含具体后端类型的定义**：
  - `nimrtc::dtls::IDtlsSession` —— 是**接口**，但仍用**前置声明**（`class IDtlsSession;`）
  - `nimrtc::srtp::SrtpContext` —— 是**具体后端**，用**前置声明**（`class SrtpContext;`）
  - `TransportSession` —— `namespace nimrtc` 下的**公开组合类型**，标了 `NIMRTC_API_STABLE`；
    用 **include** `<nimrtc/transport/transport_stack.hpp>`（按值/按引用成员需要完整类型）
  - `detail::SecurityState` / `detail::FeedbackState` —— 引擎自己的状态类型，
    用 **include** 只读 `src/engine/src/engine_security_state.hpp` / 只读 `src/engine/src/engine_feedback_state.hpp`

> **前置声明 vs include 的判据**：
> 前置声明只写「有个叫这名字的类型」，不含成员、不含定义、不含依赖 ——
> 这**不违反** A4a 的「header 不含具体后端类型」（那条纪律的病灶是
> 「header 里出现了后端类型的**成员**或**继承**」，迫使所有 include 者拖进后端依赖）。
> 若评审认为前置声明也算违规，**改用 `void*` + `.cpp` 内 static_cast** 的内部 helper，
> 并在 §实施发现记录。**这是本片唯一的自由度。**

### 三、`engine_impl.hpp` 的行数预算（**这是本片最硬的约束**）

守则 `tools/check_engine_layering.py` 的 `STATE_HEADER_MAX_LINES = 400`，
计数方式是**换行符个数**（`text.count("\n")`）。

**当前实测：`engine_impl.hpp` 正好 400 个换行符 —— 余量为零。**

本片要往里加：1 个 include + 1 个成员声明 + 1~2 行注释 ≈ **3 行**。
所以**必须同时腾出 ≥ 3 行**。可腾的地方（按推荐顺序）：

1. **`#include` 行**：删掉本片改动后不再需要的 include。
   先核对：删掉 只读 `src/engine/src/engine_security_state.hpp` / 只读 `src/engine/src/engine_feedback_state.hpp` 之后，
   `engine_impl.hpp` 自己还用不用 `detail::SecurityState` / `detail::FeedbackState`？
   **还用**（`Impl` 里有这两个成员）—— 所以**删不掉**，这条路走不通。
2. **压缩注释**：成员上方的大段说明注释可以精简，但要**保留**解释性内容
   （「为什么是 weak_ptr」这类是 ADR-014 的追溯凭据，不许删）。
3. **把 `TransportManager` 的成员声明 + include 合并**：
   `detail::TransportManager transport_manager;` 占 1 行，
   include 占 1 行 —— 无法再压。

**做法**：实施时先加成员、再删/压等量注释，
**最终 `engine_impl.hpp` 的换行符数必须 ≤ 400**（用守则同款口径自检：
`node -e "console.log(require('fs').readFileSync('src/engine/src/engine_impl.hpp','utf8').split('\n').length-1)"`）。

若实在腾不出 3 行 —— **不要改守则**（`tools/check_engine_layering.py` 是只读），
改为**把 `TransportManager` 成员声明放在 `Impl` 之外**（例如作为 `NimRTCEngine` 的
另一个成员），或**记录在 §实施发现并提请 owner 决定**。**不许放宽守则。**

### 四、注入点：`Impl` 的构造在哪里

`TransportManager` 需要在 `Impl` 的**成员初始化之后**拿到那 5 个成员的引用，
所以它必须是 `Impl` 的**最后一个成员**（成员按声明顺序初始化），
且 `Impl` 需要一个构造函数来注入。

`Impl` 目前**没有显式构造函数**（都是成员默认值初始化）。本片要给它加一个：

```cpp
struct NimRTCEngine::Impl {
    // ... 原有成员（顺序不变）...

    // 传输协作类：只提供门面，状态仍在上面那几个成员里。
    // 必须放在最后 —— 它的构造需要上面成员的引用。
    detail::TransportManager transport_manager{
        dtls, srtp, session, security, feedback};
};
```

**但成员初始化顺序有个坑**：成员是按**声明顺序**初始化的，
而 `transport_manager` 在**最后**声明 —— 所以 `dtls`/`srtp`/`session`/`security`/`feedback`
在它之前初始化完毕 ✓。**这正是必须放在最后的原因。**

> `session` 是 `TransportSession` 类型（非指针），`dtls`/`srtp` 是指针成员，
> `security`/`feedback` 是值成员 —— **在成员初始化列表里取它们的地址**是安全的
> （它们已构造完毕）。若编译器报「invalid use of non-static data member」，
> 改用**默认构造 + 初始化后绑定**（`TransportManager` 提供 `bind(...)` 方法），
> 并在 §实施发现记录。

**只读 `src/engine/src/engine.cpp` 是否需要改**：只有当 `Impl` 是在 只读 `src/engine/src/engine.cpp` 里用**聚合初始化**
或**显式构造参数**创建时。本片优先用「成员默认值初始化」写法（见上），
这样**不需要改 只读 `src/engine/src/engine.cpp`**。若实测发现 `Impl` 的创建处必须改，
把它列进写集（`zelto set <id> --field writes --value ...`）后再改。

### 五、实施顺序（**强制，按步走**）

**不许先通读引擎其它文件再动笔。** 每步做完即 commit。

1. **第一步（`transport_manager.hpp` + `.cpp` 的访问器与注入构造）**
   - 只读：`src/engine/src/transport_manager.hpp`、只读 `src/engine/src/transport_manager.cpp`、
     只读 `src/engine/src/只读 `src/engine/src/engine_security_state.hpp`、只读 `src/engine/src/只读 `src/engine/src/engine_feedback_state.hpp`。
   - 加 5 个访问器声明 + 改构造函数 + 实现。
   - **只改这两个文件**（`engine_impl.hpp` 还没改，此时 `engine_impl.hpp` 不引用
     `TransportManager`，能独立编译）。
   - **编译通过** → commit `feat(engine): add TransportManager state accessors`。
2. **第二步（`engine_impl.hpp` 注入）**
   - 只读：`src/engine/src/engine_impl.hpp`（**只读这一个文件**）。
   - 加 include + 加 `TransportManager` 成员（放最后）+ 腾出等量行数。
   - **编译通过** → commit `feat(engine): inject transport state into TransportManager`。
3. **第三步（腾行数自检 + 测试）**
   - 用守则同款口径数 `engine_impl.hpp` 的换行符，确认 **≤ 400**。
   - 改 `tests/test_engine_transport_manager.cpp`：加「5 个访问器可调用、
     读写生效、不崩」的断言。
   - 新建 `tests/acceptance/v1-transport-manager-facade/acceptance.test.cjs`。
   - 补 `CHANGELOG.md` 与 §实施发现。
   - 全绿 → commit `test(engine): cover TransportManager state accessors`。

## 验收标准

### 一、门面正确

1. `src/engine/src/transport_manager.hpp` 声明了 5 个访问器，
   返回类型均为**可写引用**（`&`）。
2. `src/engine/src/transport_manager.cpp` 实现了这 5 个访问器，
   返回的是**注入进来的同一对象**（不是拷贝、不是新对象）。
3. `src/engine/src/transport_manager.hpp` **不含** `impl_->`、**不命名**
   `NimRTCEngine::Impl`、**不 include** `engine_impl.hpp`。
4. `src/engine/src/transport_manager.hpp` **不含** `SrtpContext` / `IDtlsSession`
   的**定义**（只允许前置声明）；**不含** `libsrtp` / `DtlsSessionWolfSSL` /
   `ice::IceTransport` 任何形式的出现。

### 二、状态没被搬走（**本片的核心判据**）

5. `src/engine/src/engine_impl.hpp` 里那 5 个成员
   （`dtls` / `srtp` / `session` / `security` / `feedback`）**仍然存在**，
   声明与注释**未被改动**。
6. `src/engine/src/只读 `src/engine/src/engine_media.cpp`、`src/engine/src/只读 `src/engine/src/engine_video_streams.cpp`、
   `src/engine/src/只读 `src/engine/src/engine_control.cpp`、`src/engine/src/只读 `src/engine/src/engine_signaling.cpp`、
   `src/engine/src/只读 `src/engine/src/engine_dtmf.cpp`、`src/engine/src/只读 `src/engine/src/engine_rtcp_xr.cpp`、
   `src/engine/src/只读 `src/engine/src/engine_timeline.cpp`、`src/engine/src/只读 `src/engine/src/engine_transport_stats.cpp`
   这 8 个文件的 diff **全部为空**。
7. 只读 `src/engine/src/engine_transport.cpp` 的 diff **为空**（本片不动它）。

### 三、行为不变

8. 全部单测全绿（`ctest` 全量）。
9. `src/engine/src/只读 `src/engine/src/engine.cpp` 的 diff **为空**（除非 §四的实施发现记录了必须改的理由）。

### 四、预算与门禁

10. `src/engine/src/engine_impl.hpp` 的换行符数 **≤ 400**（守则同款口径）。
11. `tools/check_engine_layering.py` **未改动**，且在本 tree 上**通过**。
12. 公共头只读 `src/engine/include/nimrtc/engine/engine.hpp` 的 diff **为空**；
    只读 `scripts/api_freeze_scan.js` / 只读 `scripts/check_api_manifest.py` 通过。

### 五、文档

13. `CHANGELOG.md` 有对应条目：「`TransportManager` 获得指向引擎传输状态的窄访问器
    （只加门面，状态不搬家，行为不变）」。
14. `specs/slices/v1-transport-manager-facade.md` 在实施结束时补「实施发现」，
    至少记录：访问器的最终形态、`engine_impl.hpp` 的最终行数、
    `Impl` 的注入写法（成员默认值初始化 / 显式构造 / `bind()` 三选一，实际用了哪个）。

## 归属

版本 `v5`。

**前置**：`v1-transport-manager-scaffold`（A4a，已合入 `version/v5` @ `6b88cbb7`）。

**后续**（按此顺序执行，勿打乱）：
`v1-transport-manager-session`（A4b2）→ `v1-transport-manager-bwe`（A4b3）→
`v1-transport-manager-pacing`（A4b4）→ `v1-transport-manager-ice`（A4b5）→
`v1-transport-manager-tick`（A4b6）。本片是它们的共同前置。

## 实施发现

本片按 §设计 采用「**注入引用**」路线：状态留在 `Impl` 不动，`TransportManager`
只做门面。

### 一、5 个访问器的最终形态

`src/engine/src/transport_manager.hpp` 的声明（全部返回**可写引用**）：

```cpp
std::weak_ptr<nimrtc::dtls::IDtlsSession>& dtls_session();
std::unique_ptr<nimrtc::srtp::SrtpContext>& srtp_context();
TransportSession& transport_session();
detail::SecurityState& security_state();
detail::FeedbackState& feedback_state();
```

`src/engine/src/transport_manager.cpp` 的实现 —— 每个都**返回注入进来的同一个
对象**（引用成员，不是拷贝、不是新对象）：

```cpp
std::weak_ptr<nimrtc::dtls::IDtlsSession>& TransportManager::dtls_session() { return impl_->dtls; }
std::unique_ptr<nimrtc::srtp::SrtpContext>& TransportManager::srtp_context() { return impl_->srtp; }
nimrtc::TransportSession& TransportManager::transport_session() { return impl_->session; }
detail::SecurityState& TransportManager::security_state() { return impl_->security; }
detail::FeedbackState& TransportManager::feedback_state() { return impl_->feedback; }
```

`unique_ptr` 槽位给的是**引用**而不是拷贝：插件的 create / close / reset 在
这里做的动作要写回引擎自己那份，不能只改门面里的副本。

### 二、`engine_impl.hpp` 的最终行数

**最终换行符数 389**（守则同款口径：`text.count("\n")`），上限 400，余量 11 行。

规格撰写时该文件正好 400 个换行符（余量为零），本片要加 1 个 include +
1 个成员声明 + 注释共约 3 行，所以必须同时腾出等量行数 —— 按 §三 的推荐
顺序做的是**压缩成员上方的大段说明注释**（保留解释性内容，尤其「为什么是
weak_ptr」这类 ADR-014 的追溯凭据，没有删）。

### 三、`Impl` 的注入写法

用的是 §四 三选一里的**成员默认值初始化**（不是显式构造，也不是 `bind()`）：

```cpp
// ---- Transport collaboration (A4b1) --------------------------------
// Facade over the transport members above: references, no ownership.
detail::TransportManager transport_manager{dtls, srtp, session, security, feedback};
```

要点：

- `transport_manager` 声明为 `Impl` 的**最后一个成员**。成员按声明顺序初始化，
  所以 `dtls` / `srtp` / `session` / `security` / `feedback` 在它之前已构造完毕，
  取地址是安全的。
- `Impl` 因此**不需要**显式构造函数 —— 用聚合初始化就够，`src/engine/src/engine.cpp`
  的创建点**一行没改**（验收判据 9 成立）。
- `TransportManager` 侧是注入式构造，5 个参数全是引用：

  ```cpp
  TransportManager(
      std::weak_ptr<nimrtc::dtls::IDtlsSession>& dtls,
      std::unique_ptr<nimrtc::srtp::SrtpContext>& srtp,
      TransportSession& session,
      detail::SecurityState& security,
      detail::FeedbackState& feedback);
  ```

  `Impl` 内部用聚合初始化绑定引用成员（`Impl{dtls, srtp, session, security,
  feedback}`）—— §一 允许的两种写法之一，没有引入第三种。

### 四、header 纪律的落地

§二 的前置声明 / include 判据按原样执行：

- `nimrtc::dtls::IDtlsSession`（接口）与 `nimrtc::srtp::SrtpContext`（具体后端）
  都用**前置声明**（`class IDtlsSession;` / `class SrtpContext;`）——
  规格允许的前置声明路线，**没有**退到 `void*` + `static_cast` 的备选写法。
- `TransportSession` 用 include `<nimrtc/transport/transport_stack.hpp>`
  （按引用成员需要完整类型）。
- `detail::SecurityState` / `detail::FeedbackState` 用 include 引擎自己的状态头。

`transport_manager.hpp` **不 include** `engine_impl.hpp`、**不命名**
`NimRTCEngine::Impl`、**不出现** `impl_->`，也不 include `<nimrtc/ice/` 或
`<nimrtc/srtp/`。

