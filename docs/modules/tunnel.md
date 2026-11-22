# 公网穿透（tunnel）

把 NAT 后的本地 HTTP 服务发布成公网 URL：公网 VPS 跑 `tunnel-server`，本地跑 `tunnel-client`，一条控制连接复用了该隧道上的所有浏览器请求。零参数演示见 [tunnel-quickstart.md](tunnel-quickstart.md)；本页回答「上生产前必须知道什么」。

## 0. 生产使用前置条件（TL;DR）

> 下面三条缺一不可。`run_pair.py` 的默认配置（回环地址、无 TLS、随机端口）**只用于演示**，不是生产模板。

1. **必须开 TLS**（仅 Linux）：两端 `GO2CPP_TUNNEL_TLS=1`，服务端另设 `GO2CPP_TUNNEL_TLS_CERT/KEY`。没有 TLS 时 token 与 HTTP 全部明文过公网——**控制端口与公网端口都不要暴露到公网**。Windows 二进制无 TLS 实现（§4）。
2. **必须设 `--token`**：服务端空 token 直接拒绝启动（`server_main.cpp:240-245`），不再有「无鉴权模式」降级。
3. **必须设 `--max-connections` / `--max-registrations`**：默认 1000 是**拒绝阈值**而非容量承诺——1000 并发实测 4633 线程 / 518 MB（T-04，§4），先按机器规格下调，再谈扩容。

## 1. 一条命令上手

```bash
python3 tests/tunnel/run_pair.py      # Linux/WSL：起两端 + curl 验证 + 清理
python  tests\tunnel\run_pair.py       # Windows/MinGW（自动加 DLL 路径）
```

真实输出（`tunnel-quickstart.md:18-24` 节选，端口因机器而异）：

```text
[tunnel-pair] online       : GET http://127.0.0.1:39989/shop/ -> 200（curl，0.01s）
 PASS  tunnel 端到端成功（0.07s）
   公网 URL : http://127.0.0.1:39989/shop/
   curl 验证: HTTP 200（tunnel-pair-ok）
```

发布本机 8080：`python3 tests/tunnel/run_pair.py --local 8080`。手工起两端：

```bash
./build/tunnel-server --public-port 8443 --control-port 7443 --token "$TOKEN" --max-connections 500
./build/tunnel-client --server <vps-ip>:7443 --local 8080 --subdomain shop --token "$TOKEN"
```

## 2. 参数表（逐行核对 `src/tunnel/*_main.cpp`）

### 2.1 tunnel-server（12 项）

| 参数 | 默认 | 说明 | 代码 |
|---|---|---|---|
| `--control-port` | 7443 | 客户端控制端口 | `server_main.cpp:161-167`、`server.hpp:67` |
| `--public-port` | 8443 | 浏览器访问端口 | `server_main.cpp:168-174`、`server.hpp:71` |
| `--control-host` | `0.0.0.0` | 控制端口监听地址 | `server_main.cpp:175-180`、`server.hpp:65` |
| `--public-host` | `0.0.0.0` | 公网端口监听地址 | `server_main.cpp:181-186`、`server.hpp:69` |
| `--display-host` | 自动探测 | 公网 URL 里展示的主机 | `server_main.cpp:187-192` |
| `--domain` | 空 | 泛域名后缀；设置后优先 `<子域>.<后缀>` 路由，否则路径前缀模式 | `server_main.cpp:193-198` |
| `--token` | **必填** | 空值拒绝启动（退出码 2） | `server_main.cpp:199-204`、`:240-245` |
| `--no-strip` | 关 | 路径模式下不剥掉 `/<子域>` 前缀 | `server_main.cpp:205-206` |
| `--crc` | 关 | 帧尾 CRC-32；两端必须一致 | `server_main.cpp:207-208` |
| `--max-streams` | 1024 | 单隧道并发流上限（mux + raw 合计） | `server_main.cpp:209-215`、`server.hpp:97` |
| `--max-connections` | 1000；0=不限 | 同时存活 TCP 连接（控制+数据+公网，含握手中） | `server_main.cpp:216-222`、`server.hpp:90` |
| `--max-registrations` | 1000；0=不限 | 在线隧道注册数 | `server_main.cpp:223-230`、`server.hpp:93` |

### 2.2 tunnel-client（9 项）

| 参数 | 默认 | 说明 | 代码 |
|---|---|---|---|
| `--server` | 端口 7443 | 服务端控制端口 | `client_main.cpp:172-180` |
| `--local` | `127.0.0.1`，缺省端口 80 | `port` 或 `host:port`；纯端口自动补 `127.0.0.1` | `client_main.cpp:181-189`、`:231-248` |
| `--subdomain` | 随机 6 位 | 期望子域名（服务端可改写） | `client_main.cpp:190-195`、`protocol.hpp:529` |
| `--token` | 空 | 必须与服务端一致 | `client_main.cpp:196-201` |
| `--data-conns` | 0（0..64） | 控制/数据面分离的数据连接数 | `client_main.cpp:202-212`、`client.hpp:88` |
| `--max-streams` | **1024** | 本地并发流上限；帮助文本写 128 已过时，以代码为准 | `client_main.cpp:213-219`、`client.hpp:80` |
| `--crc` | 关 | 帧尾 CRC-32；两端必须一致 | `client_main.cpp:220-221` |
| `--quiet` | 关 | 不打印每次上线/下线事件 | `client_main.cpp:222-223` |
| `-h/--help` | | 显示用法 | `client_main.cpp:168-171` |

### 2.3 TLS 只有环境变量，没有 CLI 参数（`net.cpp:243-252`）

| 变量 | 端 | 说明 |
|---|---|---|
| `GO2CPP_TUNNEL_TLS=1` | 两端 | 总开关 |
| `GO2CPP_TUNNEL_TLS_CERT` / `_KEY` | server | PEM 证书链 / 私钥；缺失时 TLS 监听拒绝连接（fail-closed） |
| `GO2CPP_TUNNEL_TLS_PORTS` | server | 要求 TLS 的监听端口，逗号分隔；缺省全部 |
| `GO2CPP_TUNNEL_TLS_SERVER` | client | `host:port`；只对该目标启用 TLS，缺省拒绝明文回退 |
| `GO2CPP_TUNNEL_TLS_CA` | client | CA PEM；缺省系统信任库 |
| `GO2CPP_TUNNEL_TLS_SERVER_NAME` | client | SNI/校验名；缺省 host |
| `GO2CPP_TUNNEL_TLS_INSECURE=1` | client | 跳过证书校验，**仅测试** |
| `GO2CPP_TUNNEL_TLS_HANDSHAKE_TIMEOUT_MS` | 两端 | 握手超时，默认 5000 |

> **核对结论**：server 12 项 + client 9 项均与代码一致；**`--tls-cert/--tls-key/--tls-ca` 不存在**（TLS 走环境变量）。
> 发现两处文档/帮助与实现不符：client 帮助的 `--max-streams` 默认写 128（实际 1024）；`protocol.hpp:36` 写 HELLO `flags(2)`（实际为 4 B U32，见 §3）。

## 3. 协议要点

- **帧头 12 B**（小端）：`magic "TUNL"(4) / version 1(1) / type(1) / flags(2，保留恒 0) / length(4)`（`protocol.hpp:17-24`、`:109`）。帧头 flags 与 HELLO flags 不是同一字段。
- **HELLO flags 是 4 B U32**（`protocol.cpp:259` 编码 / `:279` 解码）：bit0 = 数据连接、bit1 = per-stream raw（`protocol.hpp:129`、`:133`）。
- **握手顺序**：`CHALLENGE(16B) → AUTH(16B tag) → HELLO → HELLO_ACK`；`kChallenge=8`、`kAuth=9`（`protocol.hpp:120-121`）。PSK = `SHA-256(token)`，AUTH 只传 16 B tag（挑战随机会话，不可重放）；但控制连接 `HELLO.token` 仍带明文 token（`client.cpp:462`），所以 TLS 是硬要求（`protocol.hpp:440-470`）。
- **session-id 绑定**：`sha256("go2cpp-tunnel-session-v1" ‖ 0x1f ‖ token ‖ 0x1f ‖ subdomain)` 前 16 B，32 个小写 hex（`protocol.hpp:172-181`、`server.cpp:657-667`）。服务端对数据连接 `HELLO.token` 先比 session-id，不匹配再走明文 token 兼容路径（`server.cpp:1292-1318`）；**客户端回传 session-id 未实现**（`client.cpp:462` 仍发明文 token，服务端打 WARN），只凭子域名挂不上数据连接。
- **并发流上限 1024**：两端共用 `kDefaultMaxStreams`（`protocol.hpp:93`；server `server.hpp:97`、client `client.hpp:80`），超出回 503。

## 4. 已知限制（如实）

| 项 | 状态 | 证据 / 影响 |
|---|---|---|
| Windows TLS | **未实现** | `net.cpp:41-50`、`:233-896` 整段在 `#if !defined(_WIN32)` 内；Windows 上设 `GO2CPP_TUNNEL_TLS=1` 被静默忽略、仍走明文——不要把 Windows 直连公网 |
| TLS CLI 参数 | **未实现** | 只有 §2.3 的环境变量 |
| T-04 每流线程 | **未修** | 每流约 6 线程；1000 并发峰值 4633 线程 / 518.2 MB（`docs/reports/t3/tunnel-before-after.md:20`）；需线程池，不能只调大上限 |
| T-03 Spawn 静默 | **HEAD 未修；当前工作树已修、未提交** | 工作树：线程创建失败回 503、回滚计数、`spawn_failures` 指标、ERROR 日志（`server.cpp:1116-1124`、`:2220-2236`）；`5aff4d3` 上仍静默丢 task |
| 客户端 session-id 回传 | **未实现** | `client.cpp:462` 仍发明文 token；服务端兼容路径接受但打 WARN（`server.cpp:1312-1318`），无法证明数据连接属于注册该子域的控制连接 |
| T-08 client RSS | **HEAD 未修；工作树已加空闲 trim、未压测验证** | 曾实测压测后 client RSS 停 135.5 MB（`docs/reports/t3/tunnel-stress.md:44`）；工作树新增 `MaybeReleaseIdleHeap` + `GO2CPP_TUNNEL_TRIM_IDLE_MS`（`client.cpp:247`、`:737`），效果未经压测 |
| 验证面 | **仅 Linux + 路径模式** | 1000 并发压测只在 Linux/路径前缀跑过；Windows 与子域模式无同规模数据（`tunnel-stress.md:21`） |
| 路径模式 | 限制 | 强制 `Connection: close`（一请求一条流）；不重写响应绝对路径，需相对路径或 `<base href="/shop/">`；正式部署推荐子域模式 |
| 单实例 | 限制 | 路由表在内存，重启即丢；多 VPS 集群共享路由表未实现 |

## 5. 故障排查

| 症状 | 原因 | 处理 |
|---|---|---|
| 客户端 `15 秒内未能上线` / `Connection refused`（退出码 1） | 地址/端口错、server 未监听、防火墙挡 7443、TLS 配置不匹配导致握手卡住（token 错会走下一行的 `unauthorized`） | 看 server 启动日志；先 `nc -vz <vps> 7443`；核对 `--server`、TLS 环境变量与两端 token |
| HTTP 503 `server connection limit reached` | `max_connections` 到顶（控制+数据+公网连接总数，`server.cpp:1109-1112`） | 调大或设 0（先算 T-04 线程/内存成本）；控制端口超限则直接关闭并打 `connection rejected: max_connections`（`server.cpp:1079-1082`） |
| HTTP 503 `tunnel '<sub>' is at stream limit` | 单隧道并发流到顶（mux+raw 合计 1024，`server.cpp:1630-1634`） | 两端 `--max-streams` 同值调大；线程成本随流数线性增长 |
| HTTP 503 `... at raw stream limit` | raw 流原子预留失败（`server.cpp:1650-1656`） | 同上；或调 `GO2CPP_TUNNEL_RAW_THRESHOLD` 让更多请求走 mux |
| HTTP 503 `server worker unavailable (thread spawn failed)` | 进程线程/内存耗尽（T-03 修复后的显式拒绝，`server.cpp:1116-1124`） | 降 `--max-connections`/`--max-streams`；查 `spawn_failures` 指标与 ERROR 日志 |
| HTTP 502 `tunnel '<sub>' is offline` | 客户端掉线或控制会话已死（`server.cpp:1578`、`:1622`） | 重启 client；看 client 是否已 fatal 退出 |
| `unauthorized` / `invalid token`（客户端退出码 3） | 两端 token 不一致；数据连接 session-id 不匹配（`server.cpp:1187`、`:1299`） | 两端 `--token` 逐字节一致；升级客户端到回传 session-id 的版本 |
| `subdomain 'x' is already in use`（退出码 3） | 同名隧道在线，禁顶替（`server.cpp:1991`） | 换 `--subdomain`，或先停旧 client；服务端不再允许「最新连接顶替」 |
| TLS 握手失败：server `tunnel TLS: 服务端握手失败`；client `TLS host:port: ...` | 证书/私钥不匹配、CA 不认、SNI 名不符、客户端缺 `_SERVER`（fail-closed） | 服务端查 `_CERT/_KEY`；客户端设 `_CA` 与 `_SERVER_NAME`；`_INSECURE=1` 仅测试 |
| Windows 上设了 TLS 仍明文 | Windows 无 TLS 实现（§4） | 改用 Linux 服务端；或前置 nginx/caddy 终结 TLS |

## 6. 安全边界

- **无 TLS 不暴露公网**：token 在 `HELLO` 载荷里明文传输、HTTP 全明文；TLS 只做传输加密，不替代认证。
- **token 泄露 = 该实例所有子域可被注册**：token 是唯一注册凭据，且没有 per-token ACL/配额（**未实现**）。一人一 token、定期轮换；泄露后两端同时换 token 并重启。
- **session-id 派生**：`sha256(域前缀 ‖ 0x1f ‖ token ‖ 0x1f ‖ subdomain)` 前 16 B 的 32 位小写 hex；没有 token 算不出，同 token 不同子域互不通用，服务端优先校验 session-id，其次接受明文 token 兼容路径（当前客户端只走后者，`server.cpp:1312-1318` 打 WARN）；只凭子域无法挂数据连接，但明文 token 路径无法证明属于同名控制连接，升级客户端回传 session-id 后可关闭该旁路。
- **TLS 默认 fail-closed**：服务端缺 cert/key 拒绝 TLS 连接（`net.cpp:404-406`）；客户端缺 `_SERVER` 拒绝明文回退（`net.cpp:447-449`）。`_INSECURE=1` 跳过证书校验，只能测试用。
- **上限不是安全边界**：单 token 可占满 `max-registrations`；多租户隔离需要每 token 配额（未实现）。
