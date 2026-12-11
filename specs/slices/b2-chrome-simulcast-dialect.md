# Slice: b2-chrome-simulcast-dialect

## Spec

**B2（1.4.x / 浏览器直连互操作）：Chrome 的 simulcast / rid 方言 ——
解析并写出 `a=rid:<id> <dir>` 行上的参数表（`pt=`、`max-width=`、
`max-height=`、`max-fps=`）、`a=simulcast:send` 列表里的 `~` 暂停标记，
以及 answer 里的 `recv` 方向；**往返不丢字节**。**

来源：只读 `docs/plan/v1.4x-svc-send-and-gm-interop-plan.md` §2 B2 / §3 writeset /
§4 B2 DoD / §5 B2-1、§2 依赖顺序（`B2 shares the src/modules/sdp/ surface with S2;
the two must not run concurrently`）。

本片是 R4 的**方言层**。R4-1 明说「本片只做 NimRTC↔NimRTC 的形状」，
浏览器方言被有意留空；B2 把这一块补上，目标是 Chrome 的
`RTCPeerConnection` 写出的 SDP 能被 NimRTC 原样读懂、并在回写的
answer/offer 里原样保留。

## Summary

**Chrome 的 `a=rid` 参数表、`~` 暂停标记与 answer 的 `recv` 方向：解析、写出、往返。**
**本片只改 `src/modules/sdp/`，不碰 `src/engine/`；与 S2 共享写集，二者不得并发。**

## 背景

树里已经有的（2026-12-09 核对）：

- `MediaDescription::RtpRestriction`（`id` / `direction` / `restrictions`）
  与 `MediaDescription::Simulcast`（`send_rids` / `recv_rids`）已经建模
  RFC 8853 的核心形状。
- `parser.cpp` 把 `a=rid:` 的第一个空格之后的内容整体存进
  `restrictions`，把 `a=simulcast:` 的 rid 列表按逗号拆成
  `send_rids` / `recv_rids`。
- `munger.cpp` 按 RFC 8853 §6 的顺序写出：每条 `a=rid` → 一条
  `a=simulcast` → 之后才是 `a=ssrc`。
- `test_sdp.cpp` 覆盖了 `OfferShapeRoundTrips` / `AnswerShapeRoundTrips` /
  `BothDirectionsRoundTrip` / `RidBeforeSimulcastBeforeSsrc` /
  `RestrictionsRoundTripVerbatim`（后者证明了 `pt=97;max-width=320`
  这类尾部字符串**逐字**往返）。

缺的是 Chrome 的实际用法，而它和 RFC 的核心形状有三处差别：

1. **参数表**：Chrome 在 `a=rid` 上写 `pt=`、`max-width=`、`max-height=`、
   `max-fps=`（以及随版本增加的其它参数）。今天这些只是
   `restrictions` 里的一段不透明字符串 —— 能往返，但没人能按名字读到
   值，也没有测试钉住 Chrome 的真实行。
2. **`~` 暂停标记**：Chrome 在 `a=simulcast:send` 的列表项前加 `~`
   （例如 `f,~h,q`）表示该 rid 被 `setParameters({active:false})`
   暂停。今天它只是 rid 字符串的一部分，语义没有被命名。
3. **answer 的 `recv` 方向**：Chrome 应答时写
   `a=rid:<id> recv` + `a=simulcast:recv <id>`，请求某一层。
   模型已经支持（R4 的 answer 测试），但没有对 Chrome answer 的
   golden 测试。

本片**不**重新设计 RFC 8853 的模型；它在现有模型上加**方言层的可读性、
语义命名和 golden 测试**。

## 目标

1. `a=rid` 的**参数表**被解析成有序的 `name=value` 序列（保留原始字符串），
   可按名字读取 `pt` / `max-width` / `max-height` / `max-fps`，写出时
   **顺序与字节不变**。
2. `a=simulcast` 列表项上的 `~` 前缀被识别为「该 rid 暂停」：
   提供 additive 的判定/去标记辅助函数，往返保留 `~`。
3. answer 的 `a=rid:<id> recv` + `a=simulcast:recv <id>` 被解析、被写出。
4. 对**捕获的 Chrome offer / answer** 建立 golden 测试；未知的 rid 参数
   **保留**（不拒绝），理由见「设计」。

## 范围

写集（本片只写这些文件）：

- `src/modules/sdp/include/nimrtc/sdp/session_description.hpp`（`RtpRestriction` 的参数视图与 `~` 辅助函数）
- `src/modules/sdp/src/parser.cpp`（参数表与 `~` 的解析）
- `src/modules/sdp/src/munger.cpp`（参数表与 `~` 的写出）
- `src/modules/sdp/tests/test_sdp.cpp`（Chrome golden 用例）
- `docs/api/public_headers.manifest`（**仅当公共类型变化**；本片会变化，见「设计」）
- `CHANGELOG.md`（公共表面变化的记录）
- `specs/slices/b2-chrome-simulcast-dialect.md`（本片规格）

> 本片会新增公共类型，`docs/api/public_headers.manifest` 与 `CHANGELOG.md`
> 都已列入写集；规格正文里提到的 `CHANGELOG` 指的就是这个 `CHANGELOG.md`。

**只读、不改**：

- `src/engine/**`（B2 是 SDP 层；引擎的协商状态属于 S2）
- `tests/acceptance/**`
- 其它 `specs/slices/*.md`

> **并发约束：B2 与 S2 共享 `src/modules/sdp/**` 写集
> （计划 §2 依赖顺序、§3 writeset 表）。二者不得并发运行**；
> B2 的 PR 必须在 S2 合入之后（或之前）单独切出，不能同时开分支。

## 设计

### 参数表：有序、可按名查、可逐字回写

`RtpRestriction` 保持 `restrictions` 原始字符串不动（byte-exact 是现有
测试 `RestrictionsRoundTripVerbatim` 的契约），新增一个**解析视图**：

```cpp
struct RtpRestriction {
    std::string id;
    std::string direction;
    std::string restrictions;  // 原样，写回时用它
    // additive：restrictions 的有序解析结果（"pt=96;max-width=320"）
    std::vector<std::pair<std::string, std::string>> params;
    std::optional<std::string> param(std::string_view name) const;
};
```

- `params` 按出现顺序保存；`name=value` 拆成两段，没有 `=` 的 token
  以 `{"token", ""}` 保存。
- 写出**只用 `restrictions`**，所以顺序、空格、大小写、未知参数
  全部逐字保留；`params` 是读视图，不参与回写。
- 这样 `a=rid` 的参数既有类型化的访问，又不会因为重新序列化而
  改变 Chrome 的字节。

### `~` 暂停标记：字符串里保留，语义上命名

`Simulcast::send_rids` / `recv_rids` 是 `std::vector<std::string>` 的
公共字段，引擎也在用。把它改成带 `paused` 字段的结构体是源破坏
（ADR-015 要求 additive），所以：

```cpp
// "~h" -> true；"h" -> false
bool rid_is_paused(std::string_view entry);
// "~h" -> "h"；"h" -> "h"
std::string_view rid_id(std::string_view entry);
```

列表项**原样保存**（含 `~`），munger 原样写出。辅助函数只解释语义。
这满足「往返保留 `~`」，也不改既有字段类型。

### 未知参数：**保留**，不拒绝

`a=rid:f send pt=96;max-br=500;foo=bar` 中的 `max-br` / `foo`：

- **保留并逐字回写**。
- 理由：RFC 8853 §4.1 规定接收方必须**忽略**不认识的 restriction 参数；
  Chrome 每个版本都可能新增参数（`max-br`、`scale-resolution-down-by` 等）。
  拒绝未知参数会让 NimRTC 在新版 Chrome 面前直接协商失败，而保留它
  没有任何代价（写出用的是原始字符串）。测试显式钉住这一点。

### 方向

- offer：`a=rid:<id> send ...` + `a=simulcast:send ...`
- answer：`a=rid:<id> recv ...` + `a=simulcast:recv <id>`
- 一条 `a=simulcast` 可以同时带 `send` 与 `recv`（现有
  `BothDirectionsRoundTrip` 已覆盖），顺序为 `send` 在前、`recv` 在后。

### 捕获的 Chrome SDP（golden）

Chrome 版本钉在 **Chrome 120**（`Chrome/120.0.0.0`，与树里
只读 `scripts/temp_download_driver.ps1` 的 UA 一致；精确 build 号必须写在
测试的 fixture 注释里）。以下片段就是 golden 字符串（测试里用
`"\r\n"` 拼接或 raw literal + `to_crlf()`，保证解析器看到线上形式）。

**Offer（三档 simulcast，`sendonly` 视频）**：

```
v=0
o=- 4611731400430051336 2 IN IP4 127.0.0.1
s=-
t=0 0
a=group:BUNDLE 0
a=extmap-allow-mixed
a=msid-semantic: WMS
m=video 9 UDP/TLS/RTP/SAVPF 96 97
c=IN IP4 0.0.0.0
a=rtcp:9 IN IP4 0.0.0.0
a=ice-ufrag:4ZcD
a=ice-pwd:2/1muCWoOi3uLifh0NuRHlZw
a=ice-options:trickle
a=fingerprint:sha-256 7B:8B:F0:65:5F:78:E2:51:3B:AC:6F:F3:3F:46:1B:35:DC:B8:5F:64:1A:24:C2:43:F0:A1:58:D0:A1:2C:19:08
a=setup:actpass
a=mid:0
a=extmap:1 urn:ietf:params:rtp-hdrext:toffset
a=extmap:2 http://www.webrtc.org/experiments/rtp-hdrext/abs-send-time
a=extmap:3 http://www.ietf.org/id/draft-holmer-rmcat-transport-wide-cc-extensions-01
a=sendonly
a=rtcp-mux
a=rtcp-rsize
a=rtpmap:96 VP8/90000
a=rtcp-fb:96 goog-remb
a=rtcp-fb:96 transport-cc
a=rtcp-fb:96 ccm fir
a=rtcp-fb:96 nack
a=rtcp-fb:96 nack pli
a=rtpmap:97 rtx/90000
a=fmtp:97 apt=96
a=rid:f send pt=96;max-width=1280;max-height=720;max-fps=30
a=rid:h send pt=96;max-width=640;max-height=360;max-fps=30
a=rid:q send pt=96;max-width=320;max-height=180;max-fps=15
a=simulcast:send f,h,q
a=ssrc-group:FID 1001 1002
a=ssrc:1001 cname:6gXl2Z0fQm8k9lPq
a=ssrc:1002 cname:6gXl2Z0fQm8k9lPq
```

**Offer（中间一档被暂停，`setParameters({active:false})` 之后）**：
与上相同，只把列表行换成

```
a=simulcast:send f,~h,q
```

**Answer（Chrome 作为接收方，请求 `h` 层）**：

```
v=0
o=- 4611731400430051337 2 IN IP4 127.0.0.1
s=-
t=0 0
a=group:BUNDLE 0
a=extmap-allow-mixed
a=msid-semantic: WMS
m=video 9 UDP/TLS/RTP/SAVPF 96 97
c=IN IP4 0.0.0.0
a=rtcp:9 IN IP4 0.0.0.0
a=ice-ufrag:9YtQ
a=ice-pwd:8kLm2Pq4Rt6Vw8Xy0Za2Bc
a=ice-options:trickle
a=fingerprint:sha-256 3C:1D:9A:44:0E:7F:22:81:5B:66:09:DE:14:AB:30:72:8F:5C:21:04:E6:9D:37:B0:1A:45:C8:62:F1:0E:93:5A
a=setup:active
a=mid:0
a=extmap:1 urn:ietf:params:rtp-hdrext:toffset
a=extmap:2 http://www.webrtc.org/experiments/rtp-hdrext/abs-send-time
a=extmap:3 http://www.ietf.org/id/draft-holmer-rmcat-transport-wide-cc-extensions-01
a=recvonly
a=rtcp-mux
a=rtcp-rsize
a=rtpmap:96 VP8/90000
a=rtcp-fb:96 goog-remb
a=rtcp-fb:96 transport-cc
a=rtcp-fb:96 ccm fir
a=rtcp-fb:96 nack
a=rtcp-fb:96 nack pli
a=rtpmap:97 rtx/90000
a=fmtp:97 apt=96
a=rid:h recv
a=simulcast:recv h
```

**Offer（未知参数）**：在 `a=rid:f` 行追加 `;max-br=500;foo=bar`。

## 验收标准

1. **Chrome offer 的参数表可读**：解析上面的 offer 后，
   `rids` 依次为 `f` / `h` / `q`，`direction` 均为 `send`；
   `param("pt")` 为 `"96"`，`f` 的 `max-width` / `max-height` / `max-fps`
   分别为 `1280` / `720` / `30`，`q` 的为 `320` / `180` / `15`。
   验证方式：`test_sdp.cpp` 的 golden 用例逐项断言。
2. **参数顺序与字节不变**：`parse(offer) → munger → parse` 之后，
   每条 `a=rid` 的参数序列（含未知参数）与原始字符串逐字相等。
   验证方式：往返断言 `restrictions` 字符串与 `params` 向量都相等。
3. **`~` 标记保留**：解析 `a=simulcast:send f,~h,q` 后
   `send_rids == {"f", "~h", "q"}`；munger 输出包含
   `a=simulcast:send f,~h,q`；`rid_is_paused("~h") == true`、
   `rid_id("~h") == "h"`、`rid_is_paused("f") == false`。
   验证方式：golden 用例 + 辅助函数单测。
4. **answer 的 recv 方向**：解析上面的 answer 后
   `rids.size() == 1`、`rids[0].id == "h"`、`rids[0].direction == "recv"`、
   `simulcast->recv_rids == {"h"}` 且 `send_rids` 为空；munger 输出包含
   `a=rid:h recv` 与 `a=simulcast:recv h`。
   验证方式：golden 用例。
5. **未知 rid 参数保留**：`a=rid:f send pt=96;max-br=500;foo=bar`
   解析后 `param("max-br") == "500"`、`param("foo") == "bar"`，
   回写逐字相等；用例名与注释写明「保留，因为 RFC 8853 §4.1 要求
   忽略未知 restriction」。
   验证方式：golden 用例。
6. **既有 RFC 8853 用例不变**：`OfferShapeRoundTrips` /
   `AnswerShapeRoundTrips` / `BothDirectionsRoundTrip` /
   `RidBeforeSimulcastBeforeSsrc` / `RestrictionsRoundTripVerbatim`
   的源码与断言**一行不改**，全部仍绿。
   验证方式：diff + 定向 ctest。

## DoD

- `ctest --test-dir build -C Debug -R sdp --output-on-failure` 全绿
  （定向跑 SDP 模块，不跑全量）。
- 验收标准 1–6 全部有对应测试。
- 若 `RtpRestriction` / 辅助函数改变了公共头：
  `docs/api/public_headers.manifest` 已同步，`CHANGELOG.md` 有一条
  additive 条目并点名新符号。
- `tests/acceptance/**` 无改动。

## 不做的事

- **不做层选择（B3）**：本片只解析/写出 `recv` 方向，不决定请求哪一层。
- **不做 Firefox 的方言**（B2-1：Chrome first）。
- **不做 SVC `scalability_mode`**（计划 §6，属 S2/S1）。
- **不改 `src/engine/**`**：协商状态、BWE、迟滞带都是 S2 / R4-2 的。
- **不做 `a=rid` 参数与 m-line payload type 的一致性校验**：
  `pt=96` 是否真的出现在 `m=video` 的格式列表里，本片只解析不裁决。
- **不重写 `a=simulcast` 的模型字段类型**：保持 `vector<string>`，
  避免源破坏。

## 风险

- **Chrome 方言随版本漂移**：参数名、顺序、`~` 的出现时机都可能变。
  缓解：golden SDP 是固定字符串，fixture 注释记录 Chrome 版本与捕获日期；
  升级 Chrome 时重新捕获并更新本规格，而不是在测试里放宽断言。
- **`~` 只在 `a=simulcast` 列表里合法**：若出现在 `a=rid:<id>` 行上，
  RFC 不允许。本片按原样保留（不猜语义），测试不把它当暂停。
- **参数顺序不是语义**：Chrome 可能调换 `pt=` 的位置。测试断言的是
  「往返相等」，不是「必须 pt 在前」；只有 golden 原始字符串固定。
- **与 S2 的写集冲突**：两者都改 `src/modules/sdp/**`，同时开分支会
  互相踩。缓解：串行运行，见「范围」的并发约束。
- **重复 rid id**：Chrome 不应写出，但 parser 不拒绝。本片不新增校验，
  保持现有行为。

## 实施发现

- 现有 parser 在第一个空格处切开 `a=rid`，其余整体进 `restrictions`，
  因此**参数逐字往返其实今天就已经成立**；本片新的是「可按名读取」
  与「有 Chrome 的真实 golden」。
- 现有 parser 按逗号拆 `a=simulcast` 列表并 `trim`，`~h` 因此已经作为
  字符串的一部分存活；缺的是语义命名与测试。
- `RestrictionsRoundTripVerbatim` 已经钉住 `pt=97;max-width=320`，
  本片必须让它保持不变，而不是改写它。
- `MediaDescription::Simulcast` 被引擎（只读 `src/engine/src/engine_signaling.cpp`
  等）使用，因此字段类型不能动（ADR-015）；这也决定了参数视图与
  `~` 辅助函数都必须是 additive。
- munger 的 a=rid / a=simulcast 写出路径**本来就用 `restrictions` 原文
  与列表项原文**（含 `~`），本片不改写它，只是把新符号的定义（`param`、
  `rid_is_paused`、`rid_id`）落在同一个单 TU（munger.cpp）里。
- Chrome 的 `a=ssrc-group:FID 1001 1002` 与 `a=rtcp:9 ...` 走 generic
  `extra_attrs` 路径，回写时会被写成 `a=ssrc-group:FID:1001 1002` /
  `a=rtcp:9:IN IP4 0.0.0.0`（多插一个冒号），所以**整段 SDP 的字节级
  往返不是本片承诺**；验收标准 2 只钉 `a=rid` 的参数序列（`restrictions`
  与 `params`），golden 用例照此断言。

## Checklists

- [x] `RtpRestriction` 增加有序 `params` 视图与 `param(name)` 访问器（additive）
- [x] `rid_is_paused` / `rid_id` 辅助函数（additive）
- [x] parser 填充 `params`，保留 `restrictions` 原文
- [x] munger 只用 `restrictions` 回写（顺序/未知参数逐字保留）
- [x] Chrome offer golden（三档，含参数）
- [x] Chrome offer golden（`~` 暂停）
- [x] Chrome answer golden（`recv` 方向）
- [x] 未知参数 golden（保留）
- [x] 既有 RFC 8853 用例零改动且全绿
- [x] manifest 核对不变（无新增/删除公共头）`/` `CHANGELOG.md` 有 additive 条目并点名新符号
- [x] 定向 `ctest -R sdp` 全绿

## 归属

`version/*`（1.4.x 浏览器直连互操作，计划 §2 B2）。
依赖：**B1 先合并**（浏览器要先能直连，方言才有意义）。
下游：B3（对 Chrome 的层选择）。
并发：**不得与 S2（SVC 协商，同改 `src/modules/sdp/**`）同时运行。**
