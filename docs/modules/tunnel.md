# 公网穿透（tunnel）

把 NAT 后的本地 HTTP 服务发布成公网 URL：公网 VPS 跑 `tunnel-server`，本地跑 `tunnel-client`，一条控制连接复用该隧道上的所有浏览器请求。零参数演示见 [tunnel-quickstart.md](tunnel-quickstart.md)；本页回答「上生产前必须知道什么」。

**相关文档**：[快速上手](tunnel-quickstart.md) · [生产部署](tunnel-deploy.md)（systemd / 容器 / nginx TLS 卸载 / 多租户） · 专项报告：[audit](../reports/t3/tunnel-audit.md) · [stress](../reports/t3/tunnel-stress.md) · [stress-final](../reports/t3/tunnel-stress-final.md) · [security](../reports/t3/tunnel-security.md) · [tls](../reports/t3/tunnel-tls.md) · [before-after](../reports/t3/tunnel-before-after.md) · [doc-fixes](../reports/t3/tunnel-doc-fixes.md) · [pair](../reports/t3/tunnel-pair.md) · [reply](../reports/t3/tunnel-reply.md)；索引见 [docs/INDEX.md](../INDEX.md)。

> **行号说明（2026-11-26，HEAD f375141）**：本文行号引用已移除（原基准 `7165680`，`src/tunnel/*_main.cpp` 的 CLI 行号在 TLS/ACL 选项扩充与 `server_main.cpp` 重构后不可维护；`{server,client}.cpp` 亦经协程改造）。请按文件名 + 符号名检索：CLI 选项在 `src/tunnel/*_main.cpp` 中搜 `--选项名`，协议布局在 `include/go2cpp/tunnel/protocol.hpp` 按字段名搜，实现分支按 `HandlePublic`/`HandleControl`/`Start` 等函数名搜。

## 0. 生产使用前置条件（TL;DR）

1. **必须开 TLS（仅 Linux/POSIX），公网入口也必须 TLS**：两端 `--tls`（或 `GO2CPP_TUNNEL_TLS=1`），服务端另给 `--tls-cert/--tls-key`。TLS 默认只保护 control 端口（兼容旧部署）；**生产必须再加 `--tls-public-ports <公网端口>`**，否则 `HELLO` 里的明文 token 与全部 HTTP 流量在公网明文传输（§2.3）。**2026-11-26 收紧**：`--domain` 公网部署（`--public-host` 非回环）若未同时提供 `--tls*` 全套与 `--tls-public-ports`，server 直接拒绝启动（rc=2）；本地联调请用 `--public-host 127.0.0.1`。Windows 的 Schannel 后端已实现（tls_schannel.hpp），但 CLI 仍 fail-closed：`--tls*` 直接 rc=2，环境变量路径 fail-closed（§4），不要直连公网。
2. **必须设 `--token`**：服务端空 token 拒绝启动（`server_main.cpp`），不再有「无鉴权模式」。
3. **公网务必配 `--metrics-token`**：`/__tunnel__/metrics`、`/__tunnel__/status` 与租户共用公网端口，默认无鉴权会暴露在线隧道清单与计数器（§9）。
4. **按机器规格下调 `--max-connections` / `--max-registrations`**：默认 1000 是**拒绝阈值**而非容量承诺。T-04 已由 `621f116` 改为协程模型（据提交说明 1000 并发 11-12 线程 / 70.3 MB；旧每流线程模型历史峰值 4633 线程 / 518.2 MB，§4、§5）。

## 1. 一条命令上手

```bash
python3 tests/tunnel/run_pair.py            # Linux/WSL：起两端 + curl 验证 + 清理
python3 tests/tunnel/run_pair.py --tls      # 追加 TLS（自动生成证书；仅 POSIX）
python  tests\tunnel\run_pair.py            # Windows/MinGW（自动加 DLL 路径；--tls 被拒绝）
```

真实输出（`tunnel-quickstart.md:18-24` 节选，端口因机器而异）：

```text
[tunnel-pair] online       : GET http://127.0.0.1:39989/shop/ -> 200（curl，0.01s）
 PASS  tunnel 端到端成功（0.07s）
```

发布本机 8080：`python3 tests/tunnel/run_pair.py --local 8080`。手工起两端：

```bash
./build/tunnel-server --public-port 8443 --control-port 7443 --token "$TOKEN" --max-connections 500
./build/tunnel-client --server <vps-ip>:7443 --local 8080 --subdomain shop --token "$TOKEN"
# TLS（生产必须同时保护公网入口）：server 加 --tls --tls-cert cert.pem --tls-key key.pem \
#   --tls-public-ports 8443；client 加 --tls --tls-ca ca.pem
```

## 2. 参数表（逐行核对 `src/tunnel/*_main.cpp` @ `7165680`）

### 2.1 tunnel-server（18 个配置项 + `-h`）

| 参数 | 默认 | 说明 | 代码 |
|---|---|---|---|
| `--control-port` | 7443 | 客户端控制端口 | `server_main.cpp` |
| `--public-port` | 8443 | 浏览器访问端口 | `server_main.cpp` |
| `--control-host` | `0.0.0.0` | 控制端口监听地址 | `server_main.cpp` |
| `--public-host` | `0.0.0.0` | 公网端口监听地址 | `server_main.cpp` |
| `--display-host` | 自动探测 | 公网 URL 里展示的主机 | `server_main.cpp` |
| `--domain` | 空 | 泛域名后缀；空则路径前缀模式 | `server_main.cpp` |
| `--token` | **必填** | 空值拒绝启动（rc=2） | `server_main.cpp` |
| `--metrics-token <令牌>` | 空（不鉴权） | 内部端点 `/__tunnel__/*` 访问令牌；非空时需 `X-Tunnel-Metrics-Token`，否则 401（§9） | `server_main.cpp` |
| `--no-strip` | 关 | 路径模式不剥 `/<子域>` 前缀 | `server_main.cpp` |
| `--tls` | 关 | 启用 control 端口 TLS；需证书/私钥 | `server_main.cpp` |
| `--tls-cert <PEM>` | 空 | 证书链；给出即启用 TLS | `server_main.cpp` |
| `--tls-key <PEM>` | 空 | 私钥；给出即启用 TLS | `server_main.cpp` |
| `--tls-ports <端口,...>` | 空（仅 control） | 要求 TLS 的监听端口；显式给出时与 `--tls-public-ports` 合并；不含 public 时 public 明文 | `server_main.cpp` |
| `--tls-public-ports <端口,...>` | 空（关） | **公网监听也走 TLS**（与 control 复用同一证书/私钥）；列表必须包含 `--public-port`，否则 rc=2（拒绝静默降级）；不带时行为与旧版一致 | `server_main.cpp`（工作树） |
| `--crc` | 关 | 帧尾 CRC-32；两端必须一致 | `server_main.cpp` |
| `--max-streams` | 1024 | 单隧道并发流上限（mux+raw 合计） | `server_main.cpp` |
| `--max-connections` | 1000；0=不限 | 同时存活 TCP 连接（含握手中） | `server_main.cpp` |
| `--max-registrations` | 1000；0=不限 | 在线隧道注册数 | `server_main.cpp` |

### 2.2 tunnel-client（10 个配置项 + `-h`）

| 参数 | 默认 | 说明 | 代码 |
|---|---|---|---|
| `--server` | 端口 7443 | 服务端控制端口 | `client_main.cpp` |
| `--local` | `127.0.0.1:80` | `port` 或 `host:port`；纯端口自动补 `127.0.0.1` | `client_main.cpp` |
| `--subdomain` | 空（服务端分配） | 期望子域名 | `client_main.cpp` |
| `--token` | 空 | 必须与服务端一致 | `client_main.cpp` |
| `--data-conns` | 0（0..64） | 控制/数据面分离的数据连接数 | `client_main.cpp` |
| `--max-streams` | 1024 | 本地并发流上限（帮助已用 `kDefaultMaxStreams`） | `client_main.cpp` |
| `--tls` | 关 | 到 `--server` 启用 TLS | `client_main.cpp` |
| `--tls-ca <PEM>` | 空（系统信任库） | CA；给出即启用 TLS | `client_main.cpp` |
| `--crc` | 关 | 帧尾 CRC-32；两端必须一致 | `client_main.cpp` |
| `--quiet` | 关 | 不打印每次上线/下线事件 | `client_main.cpp` |

### 2.3 TLS：CLI 与环境变量（`net.cpp`）

CLI 在 `Start()` 前把选项映射成环境变量（显式 CLI 覆盖 env），`net.cpp` 的透明层只读 env（`net.cpp`）。

| 变量 | 端 | 说明 |
|---|---|---|
| `GO2CPP_TUNNEL_TLS=1` | 两端 | 总开关；CLI `--tls` |
| `GO2CPP_TUNNEL_TLS_CERT` / `_KEY` | server | PEM 证书链/私钥；缺一即 fail-closed（`net.cpp`） |
| `GO2CPP_TUNNEL_TLS_PORTS` | server | 要求 TLS 的端口；未设 = 全部。CLI `--tls-ports` / `--tls-public-ports`（两者合并写回）；CLI 都未给且 env 未设时只钉 `--control-port`（public 保持明文）；纯 env 路径不设则 public 也要求 TLS |
| `GO2CPP_TUNNEL_TLS_SERVER` | client | `host:port`；CLI 自动钉成当前 `--server`；缺省拒绝明文回退 |
| `GO2CPP_TUNNEL_TLS_CA` | client | CA PEM；缺省系统信任库；CLI `--tls-ca` |
| `GO2CPP_TUNNEL_TLS_SERVER_NAME` | client | SNI/校验名；缺省 host |
| `GO2CPP_TUNNEL_TLS_INSECURE=1` | client | 跳过证书校验，**仅测试** |
| `GO2CPP_TUNNEL_TLS_HANDSHAKE_TIMEOUT_MS` | 两端 | 握手超时，默认 5000 |

> **公网入口 TLS（`--tls-public-ports`，2026-11-23 工作树新增）**：TLS 是**连接级透明层**，握手在 `TcpListener::Accept()` 返回连接之前完成（`net.cpp`）；握手成功后 `HandlePublic` 读到的已是明文 HTTP 头，**路径前缀 / Host 子域路由完全不变**（`server.cpp`，工作树）。SNI 不参与路由（control 与 public 复用同一张证书），子域仍按 `Host` 头选择。启用后公网 URL（`PublicUrlFor()` / 目录页 / `HELLO_ACK`）变 `https://`（端口 443 时省略），转发给后端的 `X-Forwarded-Proto` 为 `https`（`server.cpp`）。默认关闭；`--tls-public-ports` 未包含 `--public-port`、或 `--public-port 0` 与它同用，都会在监听前 rc=2。验证见 [tunnel-tls.md §10](../reports/t3/tunnel-tls.md)。

> **核对结论**（`7165680`）：server 17 项 + client 10 项均与代码一致；**TLS CLI 已存在**（`aa10aa9`，旧文档的「仅环境变量」作废）。两端 `--max-streams` 帮助均取 `kDefaultMaxStreams`=1024（server 也改为常量拼接，不再硬编码）；`protocol.hpp` 的 HELLO 布局已是 `flags(4)`。

## 3. 协议要点

- **帧头 12 B**（小端）：`magic "TUNL"(4) / version 1(1) / type(1) / flags(2，保留) / length(4)`（`protocol.hpp`）。帧头 flags 与 HELLO flags 不是同一字段。
- **HELLO flags 是 4 B U32**（`protocol.cpp` 编码 /  解码）：bit0 数据连接（`protocol.hpp`）、bit1 per-stream raw（`protocol.hpp`）。
- **握手顺序**：`CHALLENGE(16B) → AUTH(16B tag) → HELLO → HELLO_ACK`；PSK = `SHA-256(token)`，AUTH 只传 16 B tag（挑战随机，不可重放）。控制连接 `HELLO.token` 仍带明文 token（`client.cpp`），所以 TLS 是硬要求。
- **session-id 绑定**：数据连接回传 `sha256("go2cpp-tunnel-session-v1" \x1f token \x1f subdomain)` 前 16 B 的 32 位小写 hex（`protocol.hpp`、`server.cpp`、`client.cpp`）。服务端注册时算并存（`server.cpp`），数据连接先比 session-id，兼容期再接受明文 token 并打 WARN（`server.cpp`）；客户端默认回传（`client.cpp`）。
- **升级顺序：先 server 后 client**。新 server 同时认 session-id 与明文 token，旧 client 不受影响；新 client 只发 session-id，旧 server 会拒。必须反序时在 client 设 `GO2CPP_TUNNEL_LEGACY_DATA_TOKEN=1` 回退明文 token（`client.cpp`），代价是子域顶替旁路重开，只作过渡。
- **并发流上限 1024**：两端共用 `kDefaultMaxStreams`（`protocol.hpp`；`server.hpp`、`client.hpp`），超出回 503。

## 4. 已知限制与修复状态

| 项 | 状态 | 证据 / 影响 |
|---|---|---|
| Windows TLS | **Schannel 已实现，CLI 仍 fail-closed** | `tls_schannel.hpp`（1,322 行，`f446047`）+ `net.cpp` Windows 分支已实现（MSVC 构建 0 error）；**E2E 未验证**（沙箱无法创建 CAPI 密钥容器，需 Windows 实机）。CLI `--tls/--tls-cert/--tls-key/--tls-ports/--tls-public-ports` → rc=2（`server_main.cpp`）；client `--tls/--tls-ca` → rc=2（`client_main.cpp`）。直接设 env `GO2CPP_TUNNEL_TLS=1`：server Accept **关闭连接**（客户端观测 0 字节）、client Dial **报错不发字节**（`net.cpp`），不再静默明文。公网需 Linux 或前置 nginx/caddy。 |
| Windows 构建 | 限制 | `-DGO2CPP_WITH_TLS=ON` 会在配置期 `find_package(OpenSSL REQUIRED)` 失败；Windows 需显式 `-DGO2CPP_WITH_TLS=OFF`（`cmake/Go2CppTunnel.cmake`）。 |
| T-03 Spawn 静默 | **已修**（`219b3d4`） | `Spawn()` 返回 bool；线程创建失败回滚 active、递增 `go2cpp_tunnel_spawn_failures_total`、写 ERROR 日志（含 errno）、public 回 503、control 关闭（`server.cpp`）。1000 并发 ×3 仍 100%。 |
| T-04 每流线程 | **已修**（`621f116`） | 改为 accept 单线程 + 每连接协程（ucontext，4 workers）；据提交说明 1000 并发 server **11-12 线程 / 70.3 MB**（旧 4807-5105 线程 / 482-512 MB）、client 9 线程 / 70.2 MB，3000/3000，ctest 3/3；本索引未复跑。旧数据（50 并发 307 线程、1000 并发 4633 线程）见 `tunnel-stress-final.md` §1、`tunnel-stress.md:39`。TLS/Windows 自动回退线程模型。 |
| T-08 client RSS | **已修**（`d2773a1`） | 1000 并发后 client RSS 66.5→10.0 MB；C 场景结束 12.8 MB（5aff4d3 为 105.7 MB，−88%）。`GO2CPP_TUNNEL_ALLOC_TUNE=0` 关闭 mallopt 调优，`GO2CPP_TUNNEL_TRIM_IDLE_MS` 覆盖 60 s 空闲 trim（`client.cpp`）。 |
| 验证面 | 仅 Linux 回环 | 1000 并发与 TLS 压测只在 Linux/路径模式跑过；Windows 只验证 fail-closed 与冒烟；TLS 数据连接（`--data-conns`）、raw、24 h 斜率未测。公网入口 TLS 已补端到端验证（HTTPS 200、明文拒绝、`X-Forwarded-Proto: https`、默认明文回归、`run_pair --tls`、`ctest -R tunnel` 2/2；见 `tunnel-tls.md §10`），但未做高并发压测。 |
| 路径模式 | 限制 | 强制 `Connection: close`（一请求一条流）；不重写响应绝对路径，需相对路径或 `<base href="/shop/">`；正式部署推荐子域模式。 |
| 单实例 | 限制 | 路由表在内存，重启即丢；多 VPS 集群共享路由表**未实现**。 |
| 多租户配额 | **未实现** | 单 token 可占满 `max-registrations`；per-token ACL/配额未做。 |

## 5. 最终压测基线（`b63d121` @ `d2773a1`，WSL2 12C/12G，Linux 回环）

| 场景 | 结果 |
|---|---|
| A：50×HEAD 保持 120 s | **活跃流 0**；server fd/线程 7/7，RSS 23.8 MB 恒定（T-01 无回归） |
| B：300/500/1000 GET ×3 | 300/500 **100%**；1000 **3000/3000 = 100%**（基线 2999/3000） |
| C：60 s × 50 混合 | **61605 请求 100%**；结束流 0、fd/线程 7/7；client RSS **12.8 MB**（T-08） |
| D：TLS 300×3 | **900/900 100%**；P50 **97.2 ms vs 明文 123.1 ms（−25.9 ms）**；P99 146.6 vs 141.7 ms（+3.5%，噪声内） |

- 1000 并发单轮 1.51–1.63 s，server 峰值 2395 线程 / 398 fd / 275.3 MB（100 ms 采样，下界；`b63d121` 时点）。T-04 已于 `621f116` 改协程（据提交说明 11-12 线程 / 70.3 MB），扩容前按新模型重测。
- 上表 D 场景只加密 control/mux（server `TLS_PORTS=control`，client `TLS_SERVER=127.0.0.1:control`），public 入口保持明文；明文客户端直连 TLS 端口 0.001 s 被关闭（server 日志 `SSL routines::http request`），server/client 存活。**公网入口 TLS（`--tls-public-ports`）为 2026-11-23 新增**，功能验证通过但未并入本压测基线（TLS 下 server 保持线程模型，高并发需按新配置重测）。
- 完整数据与复跑命令见 `docs/reports/t3/tunnel-stress-final.md`。

## 6. 故障排查

| 症状 | 原因 | 处理 |
|---|---|---|
| 客户端 `15 秒内未能上线` / `Connection refused`（rc=1） | 地址/端口错、server 未监听、防火墙、TLS 不匹配 | 看 server 日志；`nc -vz <vps> 7443`；核对 `--server`、`--tls*` 与两端 token |
| `错误: --tls* 仅在 POSIX 构建可用`（rc=2） | Windows 无 TLS 实现（§4） | 用 Linux server；或前置 nginx/caddy；**不要**改成明文直连公网 |
| Windows 设了 `GO2CPP_TUNNEL_TLS=1` 后连不上 | fail-closed：Accept 关闭 / Dial 报错 | 去掉 TLS 只在内网；公网必须换 Linux 或反代 |
| TLS 握手失败：server `tunnel TLS: 服务端握手失败`；client `TLS host:port: ...` | 证书/私钥不匹配、CA 不认、SNI 名不符、客户端缺 `_SERVER`（fail-closed） | 服务端查 `_CERT/_KEY`；客户端设 `_CA` 与 `_SERVER_NAME`；`_INSECURE=1` 仅测试（`net.cpp`） |
| HTTP 503 `server connection limit reached` | `max_connections` 到顶（`server.cpp`） | 调大或设 0（先算 T-04 线程/内存成本） |
| HTTP 503 `... at stream limit` | 单隧道流到顶（1024，`server.cpp`） | 两端 `--max-streams` 同值调大；线程成本随流数线性增长 |
| HTTP 503 `... at raw stream limit` | raw 流原子预留失败（`server.cpp`） | 调 `GO2CPP_TUNNEL_RAW_THRESHOLD` 让更多请求走 mux；或同上调大流上限 |
| HTTP 503 `server worker unavailable (thread spawn failed)` | 线程/内存耗尽（T-03 修复后的显式拒绝，`server.cpp`） | 降连接/流上限；查 `go2cpp_tunnel_spawn_failures_total` 与 ERROR 日志 |
| HTTP 502 `tunnel '<sub>' is offline` | 客户端掉线或控制会话已死 | 重启 client；看是否 fatal 退出 |
| `unauthorized` / `invalid token`（rc=3） | token 不一致；数据连接 session-id 不匹配（`server.cpp`） | 两端 token 逐字节一致；升级顺序先 server 后 client（§3） |
| `subdomain 'x' is already in use`（rc=3） | 同名隧道在线，禁顶替（`server.cpp`） | 换子域或停旧 client |
| `数据连接使用明文 token 兼容路径` WARN | 旧 client 未回传 session-id（`server.cpp`） | 升级 client；临时可设 `GO2CPP_TUNNEL_LEGACY_DATA_TOKEN=1`（不推荐） |

## 7. 安全边界

- **无 TLS 不暴露公网；公网 TLS 默认关闭，生产必须显式打开**：token 在 `HELLO` 里明文、HTTP 全明文；TLS 只做传输加密，不替代认证。`--tls` 默认只保护 control（兼容旧部署），公网入口需再加 `--tls-public-ports <public_port>`；两者都开才没有明文段。Windows 无加密，fail-closed 只防「误以为加密」。
- **token 泄露 = 该实例所有子域可被注册**：token 是唯一注册凭据，per-token ACL/配额**未实现**。一人一 token、定期轮换；泄露后两端同时换。
- **session-id 绑定**：数据连接必须回传 `sha256(域前缀‖0x1f‖token‖0x1f‖subdomain)` 前 16 B 的 hex；不知道 token 算不出，同 token 不同子域不通用。客户端默认回传（`client.cpp`），服务端优先校验；明文 token 兼容路径仍在（`server.cpp`），可用 `GO2CPP_TUNNEL_LEGACY_DATA_TOKEN=1` 退化——只作临时逃生口。
- **上限不是安全边界**：单 token 可占满 `max-registrations`；多租户隔离需要每 token 配额（未实现）。

## 8. 一键回归

`scripts/tunnel_ci.py`（已提交 ca0407b）把 tunnel 的验证串成一条命令（Linux/WSL）：

```bash
cd /UserData/CodexWorkSpace/Go2cpp      # 真树；不是 E:\CodexWorkspace\Go2Cpp 旧副本
python3 scripts/tunnel_ci.py            # 全量：构建 → ctest → 明文/TLS 冒烟 → 1000 并发 → 安全门禁
python3 scripts/tunnel_ci.py --quick    # 跳过 1000 并发
python3 scripts/tunnel_ci.py --ctest-timeout 120   # 测试挂起时 2 分钟快速失败（默认沿用 CMake 的 900s）
```

| 步骤 | 命令 / 检查 | 通过条件 |
|---|---|---|
| 1 构建 | `cmake -S . -B .build-tunnel-ci -DGO2CPP_WITH_TLS=ON -DGO2CPP_BUILD_TESTS=ON -DCMAKE_BUILD_TYPE=Release` + `ninja tunnel_server tunnel_client go2cpp_tunnel_test go2cpp_tunnel_api_test` | rc=0 且 0 个 error |
| 2 ctest | `ctest --test-dir .build-tunnel-ci -R tunnel --output-on-failure` | 2/2（tunnel、tunnel_api） |
| 3 冒烟 | `tests/tunnel/run_pair.py --build-dir .build-tunnel-ci`（明文）+ `--tls` | 两次 rc=0 |
| 4 并发 | 1000 条并发短连接（每请求一条流，`Connection: close`） | 成功率 ≥ 99% |
| 5 安全① | 无 `--token` 启动 server | 非 0 退出 + 输出「必须提供 --token」 |
| 6 安全② | 同名子域二次注册 | 服务端日志 `already in use`，第二个 client 非 0 退出 |
| 7 安全③ | `--data-conns 2` | 服务端日志「明文 token 兼容路径」计数 = 0，且数据连接确实建立（`数据连接 +1` ≥ 2） |

2026-11-27 新增 ctest `tunnel_public_tls`（`go2cpp_tunnel_public_tls_test`，
`tests/tunnel/test_public_tls.cpp`，注册见 `cmake/Go2CppTunnel.cmake:146-151`，LABELS `tunnel`、
TIMEOUT 60）：断言 `public_tls()` 与 `GO2CPP_TUNNEL_TLS` / `PORTS` 三种组合的映射。定向运行：

```bash
ctest --test-dir .build-tunnel-ci -R '^tunnel_public_tls$' --output-on-failure
```

同目录共注册 `tunnel` / `mux_session` / `tunnel_api` / `tunnel_public_tls` 四项
（`cmake/Go2CppTunnel.cmake:121/132/143/151`）。

- 端口全部由内核临时端口分配（`bind(0)`），不占用 7443/8443；子域、token 每次随机，
  可与其它任务并行运行。
- 所有子进程（本地 target / server / client）在 `finally` 中 terminate→kill；失败保留
  `/tmp/tunnel-ci-*` 日志目录并打印 server/client 日志尾部，成功自动删除。
- 退出码：0 = 全部 PASS（`--quick` 的 SKIP 不算失败）；1 = 任一项 FAIL；2 = 参数/环境错误。
- 前置：Linux/WSL + cmake/ctest/python3 + OpenSSL 开发包（`-DGO2CPP_WITH_TLS=ON`）；
  TLS 冒烟另需 `openssl` 命令。
- 汇总表头打印当前 `git log -1` 短 hash；失败诊断包含 ctest/子进程退出码与日志尾部。
- 实测（2026-11-22，HEAD `b63d121` 干净 worktree）：**8/8 PASS，59.6s**，1000 并发
  **1000/1000（100%）**。若在含未提交改动的真树工作区运行，ctest/并发可能因半成品
  失败——脚本如实报 FAIL，不掩盖。

**Windows 侧**：`scripts/tunnel_ci.py` 检测到 Windows 会打印说明并退出 2；Windows 只做
端到端冒烟：

```powershell
python tests\tunnel\run_pair.py --build-dir <Windows 构建目录>
# 需先构建 tunnel-server/tunnel-client；--tls 仅 Linux（Windows TLS fail-closed，不静默降级）
```

完整回归（构建、ctest、1000 并发、安全门禁）请在 WSL/Linux 侧运行。

## 9. 指标与状态端点（`/__tunnel__/*`）

公网端口同时提供两个**只读**运维端点（与租户流量共用端口，默认无鉴权）。它们是**保留前缀**，先于租户路由处理；`--domain` 模式下另受 Host 白名单约束（§9.2）。

| 路径 | 内容 | Content-Type |
|---|---|---|
| `/__tunnel__/metrics` | Prometheus 文本格式 0.0.4（tunnel 指标） | `text/plain; version=0.0.4; charset=utf-8` |
| `/__tunnel__/status` | JSON（uptime / version / active / limits / counters + 在线隧道列表） | `application/json; charset=utf-8` |

只接受 `GET` / `HEAD`；其它方法 405。未知的 `/__tunnel__/*` 子路径 404，**绝不**落到租户转发。

### 9.1 指标项

| 指标 | 类型 | 含义 |
|---|---|---|
| `go2cpp_tunnel_spawn_failures_total` | counter | 工作线程创建失败、连接被拒（T-03） |
| `go2cpp_tunnel_auth_failures_total` | counter | 控制握手鉴权失败（token / session-id 不匹配） |
| `go2cpp_tunnel_streams_rejected_total` | counter | 因单隧道并发流上限被拒的流（mux 预检 + raw 原子抢槽） |
| `go2cpp_tunnel_active_connections` | gauge | 当前占用的连接名额（控制 + 数据 + 公网，含握手中） |
| `go2cpp_tunnel_active_streams` | gauge | 当前活跃流（所有隧道的 mux + raw 合计） |
| `go2cpp_tunnel_connections_total` | counter | 累计接受的公网连接 |
| `go2cpp_tunnel_streams_total` | counter | 累计建立的隧道流 |
| `go2cpp_tunnel_bytes_in_total` | counter | 公网 → 隧道字节数 |
| `go2cpp_tunnel_bytes_out_total` | counter | 隧道 → 公网字节数 |
| `go2cpp_tunnel_online` | gauge | 当前在线隧道数 |

> 实现：`BuildMetricsText()` 输出上述 10 项；指标名 / HELP 与 `InitMetrics()` 共用 `kMetric*` 常量，两处不会漂移。counter / gauge 直接读进程级 `metrics::Registry` 与连接计数，与 `/__tunnel__/status` 同源。

### 9.2 鉴权与 Host 白名单

`--metrics-token <t>`（配置项 `TunnelServerConfig::metrics_token`）非空时，两个端点都要求请求头 `X-Tunnel-Metrics-Token`：

```bash
curl -s -H 'X-Tunnel-Metrics-Token: <t>' http://<vps>:8443/__tunnel__/metrics
curl -s -H 'X-Tunnel-Metrics-Token: <t>' http://<vps>:8443/__tunnel__/status
```

缺失或不匹配返回 **401**（响应体 `missing or invalid X-Tunnel-Metrics-Token`）；比较复用 `ConstantTimeEquals`。不传 `--metrics-token` 时**只允许回环来源**（`src/tunnel/server.cpp` 的 `IsLoopbackPeer`），非回环返回 401——本机调试仍可直接 200，但反代部署必须配 token（否则 nginx 回环转发即可读在线隧道列表）。启用 `--tls-public-ports` 后这两个端点同样走 HTTPS：把 URL 换成 `https://`，自签证书加 `-k`（或 `--cacert`）。

**Host 白名单（仅 `--domain` 模式，`614832b` 起）**：反代把请求送到本机时来源恒为回环，`IsLoopbackPeer` 分不清调用者，因此 `--domain` 非空时先校验 Host（`InternalHostAllowed`）：只接受 `--display-host`（未设时为自动探测地址）、`--domain` 本身、及其任意子域；空 Host 或外部域返回 **403**（响应体 `host: internal endpoints are restricted to domain <domain>`）。
它先于 token：Host 不合法时**即使 token 正确也是 403**；`--domain` 为空（路径模式）则不做 Host 校验，保持「回环来源或 `--metrics-token`」；未配 token 时仍只允许回环来源——两项串联，不互相替代。
反代需透传域内 Host（nginx 默认 `Host $proxy_host` 会把 `127.0.0.1:8443` 发给上游而被 403），显式写 `proxy_set_header Host $host;` 或 `--domain` 内的名字。

### 9.3 保留前缀与安全边界

- `/__tunnel__/*` 在租户路由**之前**处理：路径前缀模式（`/<子域>/...`）与 Host 子域模式都无法遮蔽它。
- 子域名 `__tunnel__`（及以它开头的名字）被显式拒绝（`IsReservedSubdomain`）：当前 `IsValidSubdomain` 已不允许下划线，此检查确保将来放宽字符集时租户不能抢占运维端点。
- `/__tunnel__/status` 含在线子域名、peer 与本地目标，属于敏感信息；公网部署务必配 `--metrics-token`，或在前置反代上加 IP 白名单。`/metrics` 也会暴露在线隧道数（`go2cpp_tunnel_online`）。

### 9.4 Prometheus 抓取

```yaml
scrape_configs:
  - job_name: go2cpp-tunnel
    metrics_path: /__tunnel__/metrics
    static_configs:
      - targets: ["<vps>:8443"]
```

Prometheus 2.x 的 `scrape_config` **不支持**自定义请求头；开启 `--metrics-token` 时，用 nginx / caddy 反代注入 `X-Tunnel-Metrics-Token` 后再抓取，或在抓取端内网映射一个无 token 的实例。

### 9.5 本机验证

```bash
./build/tunnel-server --public-port 18443 --control-port 17443 \
    --token t --metrics-token m &
curl -s http://127.0.0.1:18443/__tunnel__/metrics | grep -E 'spawn_failures|auth_failures|streams_rejected|active_'
curl -s http://127.0.0.1:18443/__tunnel__/status | head -c 400
curl -s -o /dev/null -w '%{http_code}\n' http://127.0.0.1:18443/__tunnel__/metrics                    # 401
curl -s -o /dev/null -w '%{http_code}\n' -H 'X-Tunnel-Metrics-Token: m' \
     http://127.0.0.1:18443/__tunnel__/metrics                                                         # 200
curl -s -o /dev/null -w '%{http_code}\n' http://127.0.0.1:18443/__tunnel__/nope                       # 404
```
