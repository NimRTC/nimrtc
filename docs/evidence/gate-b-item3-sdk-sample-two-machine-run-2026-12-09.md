# NimRTC Gate B item 3（SDK sample 双机运行）执行记录

> 依据：`docs/evidence/gate-b-item3-sdk-sample-two-machine.md`
> 执行时间：2026-12-09 11:30–12:50、14:00–15:05（Asia/Shanghai）
> 结论：**LAN 双机通话通过；TLS-only TURN 中继链路和双向媒体通过；早期两侧 `relayed=1` 门禁未通过，最终复测已通过。**

## 1. 环境

| 项 | 机器 A（中继宿主） | 机器 B |
|---|---|---|
| 主机名 | Runshine-Workstation | DESKTOP-HSRUK6P |
| 系统 | Windows 11 10.0.26300 | Windows 11 10.0.26300 |
| CPU | i5-12400F | i7-12700K |
| GPU | RTX 3060 | RTX 4060 Ti |
| 地址 | 172.16.33.44（另加中继别名 172.16.33.240） | 172.16.33.134 |
| 接入方式 | SSH（Administrator，密钥） | SSH（admin，2222，密钥） |

中继运行在机器 A 的 WSL2 Ubuntu-22.04 中，coturn 4.6.1 为 TLS-only（`no-udp`、`no-tcp`、`no-dtls`，`tls-listening-port=5349`），realm 为 `nimrtc.local`，relay 端口为 49500–49540。第二轮使用 NAT 模式、`vmIdleTimeout=86400000`、常驻 WSL 任务和 S4U 用户态 TCP/UDP 转发器，解决了 WSL 空闲停止导致的中继漂移。

## 2. 代码与产物

- 两台机器使用同一 SDK sample bundle；样例 exe SHA256 为 `911C5EA42A842BB9AA98518FAEB0BEF31BA58F355068990F484E16F6C3CA7E77`。
- 该 bundle 在修复 TURN/TLS SNI 透传后重新构建和打包。
- 桥脚本使用仓库版 `tools/sdk_sample_bridge.py`，SHA256 为 `42396DA9B14D9EBAAF85180D091CE3E97A753EA19E44706127AC317D3B710A08`。
- 两侧输出目录保留于 `D:\gateb_item3\` 和 `E:\gateb_item3\`，各轮包含 `child.stdout.log`、`peer.stdout.log`、`child.stderr.log`、`evidence.json`。

## 3. 已通过的验证

### 3.1 LAN 直连双机通话

调用方（机器 A，caller）：`success=true`，`au_tx/au_rx=304/291`，`c_rx=1`，`rc=0`。

被叫方（机器 B，callee）：`success=true`，`au_tx/au_rx=294/293`，`c_rx=1`，`rc=0`。

### 3.2 TURN/TLS 中继链路

- `NimRTC test CA` 签发的 `turn.nimrtc.local` 证书 SAN 覆盖 DNS 名称及 `172.16.33.240`、`172.16.33.44`、`127.0.0.1`，`openssl verify` 通过。
- 外部 TLS 1.2 握手连续 5/5 成功，cipher 为 `ECDHE-RSA-AES256-GCM-SHA384`。
- 样例单进程带 `--turn-ca` 校验时出现 `TURN/TLS: handshake complete`，并分配 `172.16.33.240:49509` relay 地址。

### 3.3 直接媒体路径隔离

机器 B 到机器 A 的 UDP 阻断探针为 5 发 0 收，机器 A 到机器 B 的 UDP 阻断探针为 5 发 0 收。第二轮确认中继从机器 B 侧 TLS 连续 3/3 成功。

## 4. 第二轮正式双机中继结果

在机器 B 上仅阻断机器 A 的 UDP 直连，同时允许信令和中继流量。两轮使用同一 bundle：

| 轮次 | callee 侧 | caller 侧 |
|---|---|---|
| `relay-caller-03` / `relay-callee-03` | `au=239/239`、`v=98/97`、`c_rx=1`、`relayed=1`、`success=true` | `au=256/234`、`v=103/96`、`c_rx=1`、`relayed=0` |
| `relay-caller-04` / `relay-callee-04` | `relayed=1`、`success=true` | `relayed=0` |

角色对调（机器 B 为 caller、机器 A 为 callee）后仍然是 callee `relayed=1`、caller `relayed=0`，说明现象与角色相关，而非主机相关。

## 5. 未通过项与根因

Gate B item 3 要求两台不同物理机的两侧均报告 `au_tx/au_rx/v_tx/v_rx/c_rx > 0`、`rc=0`、`relayed=1`，并附 TLS-only 中继日志。本记录中双向媒体和控制计数均为正，且直连已阻断；但 caller 侧 `relayed` 持续为 0，因此不能作为通过证据归档。

现场日志和隔离结果表明中继实际承载了媒体。callee 侧已报告 `relayed=1`，而 caller 侧的 `TransportStats.relayed` 仍为 0。当前实现主要依据 selected pair 的候选类型；offerer 将对端 relay 地址记录为 peer-reflexive 候选时，候选类型可能不再是 `relay`。对应代码为 `src/engine/src/engine_transport_stats.cpp` 的 relay 投影和 `src/modules/ice/src/ice.cpp` 的 selected-path 查询，底层判定位于 vendored libjuice 的 selected-path relay tracking。

另有一项当时记为 answerer 缺陷的 `0xC0000005`：2026-12-09 16:40 在本机复现后定位为**桥脚本的缺陷**，不是引擎缺陷。`bridge_relayonly.py` 的 `filter_line()` 在重写 SDP 后返回 `str`
而 socket 是二进制流，转发线程写入时抛 `TypeError` 并静默退出；callee 侧的信令随后被截断，进程在异常收尾路径上以 `0xC0000005` 退出。修正为返回 `bytes`（并使用紧凑分隔符，保证样例的行解析器能识别 `"sdp":"`）后，同一 relay-only 流程在本机连续 4 轮全部通过：caller 与 callee 两侧均为 `relayed=1`、五项计数全正、`rc=0`、exit 0。因此 `relay-caller-02` / `relay-callee-02` 的崩溃证据不应再归因于 answerer。

后续又发现第二个 `0xC0000005` 来源（引擎自身）：在 `open()` 之前读取 `stats()` 会解引用未绑定的槽，见第 6.2 节。

## 6. 后续修复（2026-12-09 工作树）

- **caller 侧 `relayed` 判定已修**：selected-path relay 扫描现在也把落在 TURN 服务器地址上的选中条目判为中继（IPv4-mapped IPv6 先归一化），并以对端 host/srflx 候选作否决，避免把直连误判为中继。补丁 `0004-selected-path-relayed.patch` 已重新生成；`TurnTcp.DataPathRelaysOverTcpControlConnection` 增加了两侧 `selected_path_is_relayed()` 断言，TURN/ICE 定向用例全部通过（116/116）。
- **callee 崩溃已定性为非引擎问题**：见第 5 节，`bridge_relayonly.py` 的 bytes/str 缺陷已修正，修正后本机 relay-only 流程 4/4 通过。
- **`stats()` 空指针已修**：见第 6.2 节。

## 6.1 最终双机复测（17:15–17:17，bundle7）

用官方 bundle `build\sdk-lan-bundle7.zip`（exe SHA-256 `6180357e…`，与本仓库当前构建一致），按本文档的操作流程重跑两轮。134 上对 `172.16.33.44` 做了 UDP 双向阻断（探针 134→44 为 5 发 0 收，中继 `RELAY_OK`），信令 TCP 9000 与中继 TCP 5349 保持可达。

| 轮次 | 侧 | au_tx/rx | v_tx/rx | c_rx | relayed | rc | success |
|---|---|---|---|---|---|---|---|
| 01 | caller（44） | 234/225 | 95/94 | 1 | **1** | 0 | true |
| 01 | callee（134） | 250/228 | 103/92 | 1 | **1** | 0 | true |
| 02 | caller（44） | 250/236 | 103/99 | 1 | **1** | 0 | true |
| 02 | callee（134） | 241/234 | 102/98 | 1 | **1** | 0 | true |

中继同一时间窗的 TLS 日志（`ECDHE-RSA-AES256-GCM-SHA384`）记录了第 1 轮 `49508`/`49504`、第 2 轮 `49527`/`49531` 两个 allocation，与样例打印的 `Allocated TURN relayed address` 一一对应。证据在 `gateb_item3/replay7/{caller-01,caller-02,callee-01,callee-02}`，汇总见 `gateb_item3/gate-b-item3-replay-bundle7-evidence.md`。

## 6.2 `stats()` 空指针（已修）

`--role callee < NUL`（从未收到 offer、引擎从未 `open()`）在 bundle7 上退出 `0xC0000005`（`-1073741819`），stderr 为空。反汇编定位到 `AudioPipeline::append_audio_stream_stats()`：`[this+0x390]`（`config_` 槽）为 0，随后 `movzx eax, byte ptr [rax+1C0h]` 崩溃（WER 偏移 `0x19a8a4`）。该槽只在 `open()` 的 `init_audio_modules()` 中绑定，而 `stats()` 从引擎构造起就可调用；`ice_state_string()` 对同类槽有判空，这里没有。同参数 `--role caller` 正常退 1，只有 callee 崩。

修复：对 `config_` 与 `bitrate_current_` 判空，回归用例 `EngineAudioStats.StatsBeforeOpenIsSafe` 覆盖 open 前与 `pre_open()` 后两种读取（音频统计套件 8/8 通过）。修复后重编的同一个 exe 不再崩溃，正常收尾（`rc=1`，summary 全零）。

## 6.3 bundle8 relay-only 复测（2026-12-09 19:18–19:20）

被测 `build\sdk-lan-bundle8.zip`（zip `d4b7787a…`，exe `52650a5e…`，桥为上游原版 `42396da9…`）。桥用 `--relay-only` 双向丢弃所有非 relay 候选，两端只交换到一条 `typ relay`；134 另对 `.44` 做 UDP 双向封禁（探针 5 发 0 收）。

| 轮次 | 侧 | au_tx/rx | v_tx/rx | c_rx | relayed | rc |
|---|---|---|---|---|---|---|
| 01 | caller (44) | 253/141 | 102/59 | 1 | **1** | 0 |
| 01 | callee (134) | 144/141 | 60/58 | 1 | **1** | 0 |
| 02 | caller (44) | 251/152 | 101/63 | 1 | **1** | 0 |
| 02 | callee (134) | 158/149 | 65/61 | 1 | **1** | 0 |

关键点：两侧 verdict 均为 `own_relay=1 peer_relay=1 turn_server=1`。relay-only 下入口与对端公布的 relay 候选完全相等、且本端分配在承载流量，**上游原有两条判据本身就成立**，不再依赖第三条兜底；因此这一轮的 `relayed=1` 不再只对打过补丁的树成立。中继同窗日志分配 `49507`+`49530`、`49523`+`49517`，与两侧样例打印一一对应。bundle8 单跑 `--role callee < NUL` 返回 1 并打印 summary，不再是 `0xC0000005`（第 6.2 节的修复）。证据：`gateb_item3/replay8/`。直连隔离仍是防火墙构造，不是真实 NAT 拓扑。

## 7. 当前结论

- 两台真实物理机身份和 LAN 拓扑已验证。
- TLS-only TURN 分配、TLS 握手、直连隔离和双向音频/视频/控制媒体已验证。
- **Gate B item 3 已通过（2026-12-09 17:17）**：两台不同物理机的两侧均为 `relayed=1`、五项计数全正、`rc=0`，并附同一时间窗的 TLS-only 中继日志。早期出现的 caller `relayed=0` 已定位为 selected-path relay 判定缺陷并修复；callee 的 `0xC0000005` 有两个来源，桥脚本缺陷（已修）和 `stats()` 在 `open()` 前的空指针（已修，见第 6.2 节）。
- 归档需要：两台机器身份、两侧输出目录、bundle 清单（SHA-256）、中继配置与 TLS 日志。上述材料已在 `gateb_item3/` 与本文档中给出。

## 7.1 口径说明（归档时请保留）

1. **早前几轮的 `relayed=1` 依赖本地补丁，不等同上游接受。** 判定来自 vendored libjuice 上的 `0004-selected-path-relayed.patch`，它新增只读接口 `juice_is_selected_path_relayed`（对 selected entry 的快照）。截至 2026-12-09，上游 `paullouisageneau/libjuice` 没有该接口的 PR 或合并记录（主线只有内部的 `selected_entry` 状态），该补丁「不适用于 pristine upstream checkout」，叠在 PR #34/#50/#139/#171 之上。因此结论只对打过补丁的树成立；换回上游代码，同样的场景仍可能报 `relayed=0`。 **例外**：bundle8 的 relay-only 复测（2026-12-09 19:18–19:20，见第 6.3 节）两侧 verdict 为 `own_relay=1 peer_relay=1 turn_server=1`，由上游原有判据得出，不依赖本补丁。
2. **直连隔离是防火墙构造，不是真实 NAT。** 机器 B 上对 `172.16.33.44` 做 UDP 双向阻断（探针 5 发 0 收，同时中继 `RELAY_OK`），信令 TCP 9000 与中继 TCP 5349 保持可达。这证明了媒体确实经过 TLS-only TURN，但不是双 NAT 拓扑下的穿透；若验收方要求真实 NAT，应另跑一次双 NAT 验证。本文档口径「LAN 直连预检不等于 N6 TLS-only TURN 验收」要求的是中继证据，本次已满足。

## 8. 现场状态

机器 A 的 WSL2 中继保持 NAT 模式，`nimrtc_wslkeep2`、`nimrtc_tcp2`、`nimrtc_udp2` 常驻任务运行；机器 B 的临时阻断规则已删除，防火墙恢复关闭。复现脚本包括 `gateb_item3/relay_up.ps1`、`gateb_item3/bridge_relayonly.py`、`gateb_item3/relay_caller.ps1` 和 `gateb_item3/relay_callee.ps1`。
