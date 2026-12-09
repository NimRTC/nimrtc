# Gate B item 3：SDK sample 双机运行

本工具准备双机信令和每侧证据；双机执行结果尚待物理机实跑。
LAN 直连预检不等于 N6 TLS-only TURN 验收。最终必须两侧都收到音频、视频和控制消息，且 `relayed=1`，并附中继日志证明 TLS-only 部署。

## 构建与打包（Windows x64）

从仓库根目录执行，安装树必须已完成构建和安装：

```powershell
cmake -S examples/sdk-sample -B build/sdk-sample -DCMAKE_PREFIX_PATH="$PWD/build/_install/windows-x86_64"
cmake --build build/sdk-sample --config Debug
python tools/check_sample_line_budget.py --verbose
python tools/package_sdk_sample.py --binary-dir build/sdk-sample/Debug --out build/sdk-lan-bundle
```

打包工具要求新的输出目录，不覆盖旧归档。生成 `build/sdk-lan-bundle.zip`，包含 exe、SDK DLL、`certs/`、桥脚本及 SHA256 清单。默认 DTLS 测试证书来自 `tests/wolfssl_dtls/certs`；独立源码副本可通过 CMake `NIMRTC_SAMPLE_CERT_DIR` 指定证书目录。测试身份私钥仅用于此验证。

把同一个 zip 复制并解压到两台 Windows x64 物理机。两台均需 Python 3.10+ 和 Microsoft Visual C++ x64 Redistributable。桥自动把子进程工作目录切到 exe 所在目录，无需源码树或源码 PATH。

## LAN 直连预检

以下命令在解压目录执行。示例机器 A 地址为 `192.168.1.10`，机器 B 为 `192.168.1.11`；替换成实际 IPv4 地址。允许 A 的入站 TCP 9000 和两侧样例所需 UDP 流量。桥是无认证明文测试信令，只在可信测试网使用。

机器 A 先执行：

```powershell
python sdk_sample_bridge.py --mode listen --host 192.168.1.10 --port 9000 --role caller --exe ./sdk-sample.exe --bind-address 192.168.1.10 --out ./runs/lan-caller
```

机器 B 执行：

```powershell
python sdk_sample_bridge.py --mode connect --host 192.168.1.10 --port 9000 --role callee --exe ./sdk-sample.exe --bind-address 192.168.1.11 --out ./runs/lan-callee
```

先连通信令，再启动本侧样例；样例运行约 10 秒。默认连接/进程各有 60 秒超时，可用 `--timeout` 调整。每次换一个新的 `--out`，保留失败证据。

## TLS-only TURN 验收

在上述两侧命令均追加以下参数（使用实际服务地址和凭据）：

```powershell
--turn-host TURN_CERT_DNS_NAME --turn-port 5349 --turn-user USER --turn-pass PASSWORD --turn-ca ./ca.pem --require-relay
```

把 CA 文件复制到两台机器，并确保两端都能将 `TURN_CERT_DNS_NAME` 解析到中继的 LAN 地址。证书须包含该 DNS SAN。若 `--turn-host` 使用 IP，证书须包含对应的 IP SAN。样例通过 `--turn-sni TURN_CERT_DNS_NAME` 显式设置 TLS SNI 和证书校验名称；这允许 `--turn-host` 使用中继 LAN IP，同时按证书 DNS SAN 验证。正式归档保持证书验证开启。中继服务可参考 `examples/turn-server/README.md`，跨机部署要发布 LAN 可达的监听和 relay 地址及端口。

桥逐字转发全部 SDP/candidate，不过滤 host/srflx 候选。`--require-relay` 仅检查最终所选路径，不强制选择中继。同一 LAN 通常优先选直连：应通过独立测试网络或防火墙隔离两机之间的直接媒体流量，同时允许信令 TCP 和至 TURN 的连接及 relay 流量。若 `relayed=0`，该轮中继验收失败；不得删除直连候选伪装成物理网络隔离。

## 归档与判定

两侧各保存输出目录，其中包含 `child.stdout.log`、`peer.stdout.log`、`child.stderr.log`、`evidence.json`。JSON 记录主机身份、exe SHA256、时间、地址、退出码与摘要，不记录 TURN 密码；信令日志仍含临时 ICE 凭据，应按测试证据管理。

桥退出 0 要求子进程退出 0、摘要 `rc=0`，且 `au_tx/au_rx/v_tx/v_rx/c_rx` 全部大于零；加 `--require-relay` 后还要求 `relayed=1`。超时、连接失败、缺失 exe 等失败也写入 JSON。

最终归档需合并：两台不同物理机的身份和网络拓扑、两侧输出目录、相同 bundle 清单、中继配置与同一时间窗 TLS 日志，必要时加抓包。单个 `success=true` 或本机双进程不能单独证明 Gate B item 3 已通过。
