# sdk-sample

一个 **≤200 行**的 SDK 样例：两个进程，同一台机器，跑完一通话（音频 + 视频 + 控制消息），信令复用 `examples/remote-desktop/signalling.py`，媒体走 TURN 中继。宿主只写信令与四个钩子，其余（设备、编解码、BWE、RTX、恢复、渲染、AEC）全是引擎的。

## 怎么跑

样例是**独立工程**，在安装树上编译（spec §五）：

```bash
# 先造一个安装树（N9 的形状），再指向它
cmake --install build --config Debug --prefix build/_install/windows-x86_64
cmake -S examples/sdk-sample -B build/sdk-sample \
  -DCMAKE_PREFIX_PATH=build/_install/windows-x86_64
cmake --build build/sdk-sample --config Debug
```

两个进程分别跑 caller / callee：

```bash
build/sdk-sample/Debug/sdk-sample.exe --role caller --turn-host 127.0.0.1 \
  --turn-port 5349 --turn-user user --turn-pass pass --turn-ca ca.pem
build/sdk-sample/Debug/sdk-sample.exe --role callee --turn-host 127.0.0.1 \
  --turn-port 5349 --turn-user user --turn-pass pass --turn-ca ca.pem
```

`--turn-ca` 是**信任锚**（ADR-037 的缝）：参考中继是 TLS-only + 自签证书，
不给锚就**过不了 TLS 握手**（wolfSSL 空信任库 → `ASN_NO_SIGNER_E`），
于是**根本不会有 relay 候选**，两个进程会退回到 127.0.0.1 的 host 候选
把通话走通 —— 看着是绿的，其实没经过中继。锚由
`examples/turn-server/gen-certs.sh` 生成在
`examples/turn-server/secrets/ca/ca.pem`。

中间要有一个信令桥把两个进程的 stdin/stdout 对起来，还要有一个 TLS-only 的 TURN 中继 —— CI 的验收腿（`tests/acceptance/v1-sdk-sample/acceptance.test.cjs`）把这两件事都做了。信令桥同时扮演规格里那个**模拟 NAT**：它把非 relay 的候选（host / srflx，含 SDP 里那份）藏起来，于是唯一能成对的只有中继对，通话**必须**穿过中继。

## 需要什么

- 一个 **TLS-only** 的 TURN 服务器（`--turn-host/--turn-port/--turn-user/--turn-pass`）**加它的信任锚**（`--turn-ca`）。
- 信令服务：`examples/remote-desktop/signalling.py`（样例只写客户端）。
- 引擎的公开面：`set_on_call_state`（D7）、`set_on_control_message`、`set_on_ice_recovery`（N8）、`EngineConfig::turn_credentials`（N7）。

## 双机（局域网）跑

样例也可在两台物理机上跑一遍，这正是 Gate B item 3 的归档证据。两个命令行的差别只有角色、绑定地址和桥的模式：

```bash
# 机器 A（先起，监听信令）
python sdk_sample_bridge.py --mode listen --host 192.168.1.10 --port 9000 \
  --role caller --exe ./sdk-sample.exe --bind-address 192.168.1.10 --out ./runs/lan-caller
# 机器 B
python sdk_sample_bridge.py --mode connect --host 192.168.1.10 --port 9000 \
  --role callee --exe ./sdk-sample.exe --bind-address 192.168.1.11 --out ./runs/lan-callee
```

`--bind-address`（别名 `--bind`）让 ICE 绑到本机的局域网地址，而不是 `127.0.0.1`。桥不过滤候选，逐字转发；中继验收由 `--require-relay` 判定，它检查最终选中的路径是否中继，**不**强制选择中继 —— 同一局域网通常优先直连，要做到中继验收必须隔离两机之间的直连媒体流量。`--turn-sni` 让 `--turn-host` 用局域网 IP 连接、同时按证书的 DNS SAN 校验。

打包与分发的完整步骤、以及两侧证据的归档格式，见
`docs/evidence/gate-b-item3-sdk-sample-two-machine.md`；打包用
`python tools/package_sdk_sample.py --binary-dir build/sdk-sample/Debug --out build/sdk-lan-bundle`。

## 行数预算

预算 **200** 非注释行，10% 漂移余量（上限 220）。每次 CI 用 `tools/check_sample_line_budget.py` 重新量；量的是 `examples/sdk-sample/` 下**全部** `.cpp` / `.hpp`。涨过 200 会打警告，涨过 220 会红。预算声明在 `sample_line_budget.json`。

## 行为

- 10 秒后退出；退出码 0 表示控制消息交换完成。
- 结束时打一行 `[sdk-sample] summary ...`，验收测试解析它。里面那个
  `relayed=1` 表示**被选中的** ICE 对走的是中继 —— 它是唯一能区分
  「过了中继」和「走了回环」的读数，验收腿断言它。
