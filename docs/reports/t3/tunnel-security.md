# tunnel 安全 / 鉴权 / 生产就绪审查（t3 · 2026-11-22）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 复核：开工 `git log -1` = **10c2cc8**；收尾时 HEAD 已前进到 **af14e9a**（docs(longrun) 提交，`git merge-base --is-ancestor 10c2cc8 HEAD` 通过）。
> 工作树仍含他人未提交改动（client/server/protocol/net 等，3 个 agent 正在改）；本报告行号以**当前工作区**为准。只读审查，未改 `src/`/`include/`，未 commit。
> 姊妹篇 `tunnel-audit.md` 讲可靠性（HEAD/并发/容量），本篇只讲安全面。

## 1. 结论：**生产不可用**（功能可用，安全基线不成立）

三条硬阻断：**全线明文（S-01）**、**默认无鉴权（S-02）**、**子域可被顶替（S-03）**。任何一条都足以让「公网 VPS + 多租户」场景不可上线；
再加上 token 明文（S-04），即使手工开启 `--token` 也只是「把共享口令写在明信片上」。与 frp/ngrok 的差距不是「缺功能」，是**缺一整套信任模型**（§5）。

## 2. 缺陷表（P0–P3，file:line + 证据）

| ID | 级 | 位置（当前工作区） | 证据 | 影响 |
|---|---|---|---|---|
| **S-01** | **P0** | `include/go2cpp/tunnel/net.hpp:66-79`、`:238-259`；`src/tunnel/server.cpp:964-988`；`src/tunnel/server.cpp:371` | `TcpConn`/`TcpListener` 是裸 fd + `poll`；两个 accept 循环直接 `Spawn`；`tunnel/**` 无 TLS/SSL 符号（grep 仅命中 `ioctlsocket` 注释）；`X-Forwarded-Proto` 硬编码 `http` | 控制握手、子域注册、浏览器流量全明文；token/cookie/body 可被链路嗅探与篡改。**生产不可用** |
| **S-02** | **P0** | `src/tunnel/server_main.cpp:196-201`；`include/go2cpp/tunnel/server.hpp:76-77`；`src/tunnel/server.cpp:1006-1008`、`:1033-1035` | `--token` 可选、`token` 默认空；空 token 时挑战为**全零**、`!m_auth_required \|\|` 短路使全零 tag 通过；客户端 `client.cpp:319-342` 同样不发 tag | 默认配置下**任何人**可连 7443 注册任意子域 |
| **S-03** | **P0** | `src/tunnel/server.cpp:1786-1813`（`Register`） | 同名子域「以最新连接为准」：旧会话 `SendGoAway(2)` + `Shutdown` | 攻击者一条 HELLO 即可**顶掉真实客户端**并接管其公网流量（默认配置即可） |
| **S-04** | **P0** | `src/tunnel/client.cpp:373`；`src/tunnel/protocol.cpp:265`；`server_main.cpp:196-201`、`client_main.cpp:196-201` | 客户端把 token 写进 HELLO（`hello.token = m_config.token`，每次连接含数据连接）；token 只从 argv 读 | 抓包即得全站共享 token；`ps`/`/proc/<pid>/cmdline` 可见；TLS 缺失时等于没有秘密 |
| **S-05** | **P1** | `src/tunnel/server.cpp:1128-1142`、`:1155-1181`、`:1189-1196`、`:720-725` | 数据连接只 `Lookup(subdomain)`，不校验「你是不是该子域的注册者」；`data_sessions` 无上限、服务端轮询分配 | 无 token（默认）或持 token 者可给**任意**隧道挂数据连接，接收/注入公网流量；raw 模式同理 |
| **S-06** | **P1** | `src/tunnel/server.cpp:964-988`、`:1923-1948`、`:1251-1253`；`Register` `:1772` | accept 后立即 detached 线程，无线程池/无 cap；`m_tunnels` 无上限；每注册占一条保活线程 | 数千连接/注册即线程或内存耗尽；无 per-IP 限速（slowloris 变种） |
| **S-07** | **P1** | `src/tunnel/server.cpp:1301-1307`、`:728-758`、`:1389-1419` | `/__tunnel__/status` **无鉴权**返回 JSON：全部 subdomain/url/**peer IP**/**local=内网端口**/流量；`/` 目录页同样列出 `local_target` | 任何扫描器可枚举租户、内网拓扑、客户端公网 IP |
| **S-08** | **P1** | `src/tunnel/server.cpp:648-649`；`grep -ri 'audit' src/tunnel include/go2cpp/tunnel` 无命中 | 只有 `go2cpp_tunnel_auth_failures_total` 计数器；无连接/注册/拒绝/顶替审计 | 爆破、顶替、数据面注入无日志可追溯 |
| **S-09** | **P2** | `src/tunnel/protocol.cpp:480-503`、`:509-543` | PSK = **单次 SHA-256(token)**，无盐无迭代；全局单一 token，无 per-client 身份/吊销 | 弱 token 离线爆破；一 token 全站通用，泄露即全失守 |
| **S-10** | **P2** | `server.cpp:46`、`:296-310`、`:1023`、`:1055`；`mux.cpp:384-391`；`mux_aux.hpp:75/80`；`server.hpp:85` | 头 64 KiB / 10 s；握手每帧 10 s；帧载荷 64 KiB 越界即断；控制队列 1024/4096；idle 90 s | 单连接**有界**，但 S-06 的并发无上限让 slowloris 仍可耗尽线程；raw 流仅靠 90 s idle |
| **S-11** | **P2** | `include/go2cpp/tunnel/server.hpp:63-97`；grep `acl\|allowlist\|rate.?limit\|per.?ip` 无命中 | 无 ACL、无来源 IP 限制、无每 IP 速率 | token 持有者可用任意子域、任意来源；无法租户隔离 |
| **S-12** | **P2** | `src/tunnel/client.cpp:563-613` | 无限重连：`Backoff` 500 ms..15 s、jitter 0.2，GOAWAY 也重连 | 服务端重启/网络故障时重连风暴；服务端无注册限速（叠加 S-06） |
| **S-13** | **P3** | `server_main.cpp:97` vs `server.hpp:81`；`client_main.cpp:84` vs `client.hpp:80` | 帮助写 256/128，实际 `kDefaultMaxStreams=1024`（工作区已改，帮助未同步） | 容量规划按错误值估算 |
| **S-14** | **P3** | `src/tunnel/server.cpp:1421-1422`、`:1429-1430`、`:1352-1354` | 404/502 回显 `path`/`subdomain`/`Host` 到 text/plain 响应 | 探测辅助/反射信息；无 XSS（非 HTML） |
| **S-15** | **P3** | `src/tunnel/server.cpp:1245-1246`；`server_main.cpp:237-257` | 日志含 peer IP、`local_target`（127.0.0.1:port）、监听地址；无脱敏开关 | 日志外泄即内网拓扑；审计需要，但缺 PII 策略 |

**P0 数 = 4**（S-01..S-04）。**DoS 结论**：单连接上限齐全（64 KiB 头/帧、10 s 握手、90 s idle），但**并发连接与注册无上限**，
`Spawn` 每连接一线程（`server.cpp:1923-1948`）——这是比慢速攻击更直接的线程耗尽面。`max_header_bytes`/`max_frame_bytes` 两名**不存在**，
对应硬编码为 `kMaxHttpHead=64 KiB`（`server.cpp:46`）与 `kMaxPayload=64 KiB`（`protocol.hpp:98`）。

## 3. 若要在生产用：最小安全改造清单（按优先级 + 工作量）

| 优先级 | 动作 | 落点 | 工作量 |
|---|---|---|---|
| **P0** | **控制+公网 TLS（服务端）**：在 `HandleControl`/`HandlePublic` 之前包 TLS；复用 `src/network/http2/tls_transport.cpp`（OpenSSL，仅 Linux）或 tunnel 自建 `TlsStream` | `server.cpp:964-988`；`net.cpp` 的 `Dial/Accept` 后 | 2–3 人日 |
| **P0** | **客户端 TLS**：Windows 当前 `tls_transport.cpp:9-15` 是 **stub**（无 OpenSSL），需 Schannel 或静态 OpenSSL | `client.cpp:278+` 的 `Dial` 后；`platform` 层 | 3–4 人日 |
| **P0** | **默认强制鉴权**：`--token` 必填（无则拒启）、支持 `--token-file`/env、去掉 argv；协议 v2 删除 HELLO 明文 token | `server_main.cpp:196`、`client.cpp:373`、`protocol.cpp:265` | 1–2 人日 |
| **P0** | **禁止同名覆盖**：已注册子域返回 409，或 per-client token 绑定子域 | `server.cpp:1786-1813` | 0.5–1 人日 |
| **P1** | **连接/注册/每 IP 上限** + 每子域 `data_conns` 上限；线程池替代 detached thread | `server.cpp:964-988`、`:1189`、`Register` | 2 人日 |
| **P1** | **关闭或鉴权目录页/status**（默认只绑 127.0.0.1 或加 `--admin-token`），隐藏 `local_target` | `server.cpp:1301-1307`、`:1389-1419` | 0.5 人日 |
| **P1** | **结构化审计日志**：连接/注册/拒绝/鉴权失败/顶替，JSON 行（peer、subdomain、结果、原因） | `Emit`/`HandleControl` | 1 人日 |
| **P2** | **ACL + token 强度**：per-token 子域/IP allowlist、32 B 随机 token、Argon2 派生、失败限速 | 配置 + `DerivePsk` | 1–2 人日 |
| **P3** | 文档默认值修正（256/128→1024）、错误/日志脱敏 | `server_main.cpp:97`、`client_main.cpp:84` | 0.5 人日 |

**P0 最小闭环 ≈ 6–9 人日**（Linux 服务端 2–3 + Windows 客户端 3–4 + 鉴权/防顶替 1.5–3）；**达到 frp/ngrok 基线 ≈ 9–14 人日**。

## 4. 攻击面示意（默认配置，无需任何凭据）

```text
公网攻击者
 ├─ 7443/tcp 控制端口（明文）
 │   ├─ HELLO{sub=shop}                    → Register 覆盖 → 顶掉真实客户端、接管流量（S-03）
 │   ├─ HELLO{data=1, sub=shop}            → 挂数据连接 → 接收/注入该隧道流量（S-05）
 │   ├─ 海量连接（每连接 1 线程，10 s 握手） → 线程/内存耗尽（S-06）
 │   └─ 反复注册随机子域                    → m_tunnels 无界 → 内存耗尽（S-06）
 ├─ 8443/tcp 公网端口（明文 HTTP）
 │   ├─ GET /                              → 目录页：所有子域 + local_target(127.0.0.1:port)（S-07）
 │   ├─ GET /__tunnel__/status             → JSON：peer IP、流量、内网端口（S-07）
 │   └─ 并发慢速请求                       → slowloris（单连接 10 s/64 KiB，但并发无上限）（S-10）
 └─ 链路嗅探（VPS 上/路径中）
     ├─ HELLO 内明文 token                  → 全站共享口令泄露（S-04）
     └─ 浏览器 cookie/body                  → 明文（S-01）
```

## 5. 对比 frp / ngrok 的安全基线

| 能力 | 本模块 | frp | ngrok | 差距性质 |
|---|---|---|---|---|
| 传输加密 | ❌ 控制/数据/公网全明文 | ✅ frpc↔frps TLS/mTLS（`transport.tls`） | ✅ agent↔edge 强制 TLS | **P0 硬伤** |
| 鉴权 | ⚠️ 可选共享 token、默认关、明文传输 | ✅ token/OIDC，服务端可强制 | ✅ authtoken + OAuth/OIDC | **P0** |
| 子域归属 | ❌ 先到先得、同名可覆盖 | ✅ 用户绑定 + allowPorts | ✅ 账号绑定 | **P0** |
| ACL/来源限制 | ❌ 无 | ✅ allow/deny、HTTP basic | ✅ IP restrictions / traffic policy | P1/P2 |
| 审计日志 | ❌ 仅一个失败计数 | ✅ 日志/dashboard | ✅ 审计（企业版） | P1 |
| 限速/配额 | ❌ 无 | ✅ 按用户配额 | ✅ 用量配额 | P2 |
| 管理面 | ❌ `/status`+目录页公开 | ✅ dashboard（可鉴权） | ✅ 控制台 | P1 |

基线依据：[frp README](https://github.com/fatedier/frp)、[ngrok security quick wins](https://dev-ngrok.com/docs/guides/security-dev-productivity/securing-your-tunnels)。
