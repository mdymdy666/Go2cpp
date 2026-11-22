# tunnel TLS 支持（安全审查 P0-1）

- 真树：`/UserData/CodexWorkSpace/Go2cpp`（非旧副本），分支 `feat/isolated`
- 验证时 HEAD：`d7d1725`（验证过程中另一 agent 提交了 `docs/reports/t3/tunnel-stress.md`；本文改动在工作区未提交）
- 结论：**Linux 侧最小可用已实现并验证 PASS**；Windows 侧给出方案与工作量，未实现

## 1. 盘点

| 对象 | 现状 |
|---|---|
| `src/network/http2/tls_transport.cpp`（任务里写的 `src/network/tls_transport.cpp` 不存在） | 784 行。Linux：OpenSSL 3 完整**客户端**（TLS1.2+、ALPN h2/http1.1、SNI、证书/主机名校验、`send(MSG_NOSIGNAL)` 自定义 BIO、SIGPIPE 处理）。`_WIN32` 或 `GO2CPP_WITH_TLS=0`：stub——`CreateClient` 返回 nullptr + `PlatformAbilityError`，`Handshake` 返回错误文本 |
| `include/go2cpp/tunnel/net.hpp` | `TcpConn::Dial` / `TcpListener::Listen` / `Accept`，**无 TLS 接口**；刻意不链接 `go2cpp_network`，因此不能复用上面的 `TlsTransport` |
| 连接建立点 | `client.cpp:288`（control Dial；raw/独立 data 连接同样走 `ConnectAndRegister`→同一 Dial）；`server.cpp:818/827`（control/public Listen）、`967/978`（Accept）；mux 流复用 control 连接 |
| public 入口 | 被隧道转发的用户 HTTP 走 public listener，**保持明文**（TLS 只保护 client↔server 公网链路） |

## 2. 方案

- **选定：同一 TLS 连接 + mux 复用**。control 连接承载所有 mux 流；raw/独立 data 连接各自握手 TLS。每条 TCP 连接独立 TLS，协议帧不变，改连接建立层即可。
- 否决：每 data 连接单独 TLS（mux 已复用，多握手无收益）；DTLS/QUIC（TCP 隧道不适用）。
- 证书：服务端 `--tls-cert/--tls-key`；客户端 `--tls-ca` 或 `--insecure`（默认校验系统 CA，TLS1.2+）。
- 本次因文件所有权（`client_main.cpp`/`server_main.cpp` 不可改）用**环境变量映射**，CLI 参数留作后续（两文件各约 30 行）：
  - 服务端：`GO2CPP_TUNNEL_TLS=1`、`_CERT`、`_KEY`、`_PORTS`（要求 TLS 的监听端口）
  - 客户端：`GO2CPP_TUNNEL_TLS=1`、`_SERVER=host:port`（仅该目标 TLS）、`_CA`、`_INSECURE`、`_SERVER_NAME`
  - 缺配置时 **fail-closed**：拒绝连接，不静默回退明文。

## 3. 实现范围（Linux）

- `src/tunnel/net.cpp`（+784 行，唯一源码改动）：
  - `TlsSession` + fd→session 注册表；`SSL_*` 全部在会话锁内，`WANT_READ/WANT_WRITE` 时锁外 `poll`
  - `TcpConn::Dial`：目标匹配 `GO2CPP_TUNNEL_TLS_SERVER` 时做客户端握手并登记
  - `TcpListener::Accept`：监听端口在 `_PORTS` 内时做服务端握手（失败限流打日志并继续 accept）
  - `Read/WriteAll/WriteV/Shutdown/ShutdownWrite` 透明走 TLS（writev 退化为逐段 `SSL_write`，字节序不变）
  - 进程级忽略 SIGPIPE；握手超时默认 5s
- `tests/tunnel/run_pair.py`：`--tls` 自动生成自签证书（CN/SAN=127.0.0.1）、注入 env、`openssl s_client` 验证证书、明文探测必须被拒；另补 `--token`（server 已强制 token，脚本过期）。
- 未改：`net.hpp`、`client.cpp`、`server*.cpp`、`protocol.*`（只读）。

## 4. Windows 方案与工作量

现状：`net.cpp` 的 TLS 代码在 `#if !defined(_WIN32)` 内，Windows 构建保持明文；`http2/tls_transport.cpp` 也是 stub。

- **方案 B（推荐，1.5–2 人日）**：静态 OpenSSL 交叉编译（vcpkg 的 `openssl:x64-mingw-static` 或 MSVC 静态库），把 `#if !defined(_WIN32)` 改为 `GO2CPP_TUNNEL_WITH_OPENSSL` 宏，复用本次 net.cpp 全部逻辑；补 CMake 链接与 `SSL_set_fd` 的 64 位 SOCKET 适配（自定义 BIO，和 http2 版同样处理）。
- **方案 A（3–5 人日）**：Schannel（SSPI）。需抽象 NetIO；Schannel 无 OpenSSL 的 WANT_READ 语义，要改成重叠 I/O/事件驱动，与现有 `poll` 模型差异大；证书校验与 SNI 也要重写。不建议先做。

## 5. 验证证据

构建（独立目录，未污染他人在用 build）：
```
cmake -S . -B .build-tls -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=OFF \
      -DCMAKE_CXX_STANDARD_LIBRARIES='-lssl -lcrypto'
cmake --build .build-tls --target tunnel_server tunnel_client -j12   # 0 error
ldd .build-tls/tunnel-server | grep ssl   # libssl.so.3 / libcrypto.so.3
```

TLS 端到端（`python3 tests/tunnel/run_pair.py --build-dir .build-tls --tls`）：
```
server ready : control 35283 就绪（0.05s）
tls verify   : Peer certificate: CN = 127.0.0.1
tls plaintext: 已拒绝（对端直接关闭）
online       : GET http://127.0.0.1:.../shop/ -> 200（curl，0.12s）
passthrough  : GET .../shop/missing -> 404（本地 404 正确透传）
 PASS  tunnel 端到端成功（0.18s）
rc           : server=0 client=0    PASS rc=0
```
- 证书可见：`openssl s_client -connect 127.0.0.1:<port> -CAfile cert.pem -verify_ip 127.0.0.1`
  输出 `subject=CN = 127.0.0.1`、`Verify return code: 0 (ok)`、`Protocol version: TLSv1.3`
- 明文拒绝：向 control 端口发明文伪帧，TLS 服务端回 alert/直接关闭，不返回 16B challenge（run_pair 断言）
- 非 TLS 回归：`run_pair.py --build-dir .build-tls`（不带 `--tls`）`PASS rc=0`
- 变异：注释掉 Dial 的 TLS 分支 → `run_pair.py --tls` 红（`no tunnel for path /shop/`，client rc=1，16.4s）；还原并重编译 → 绿

## 6. 已知限制 / 后续

1. Accept 内同步握手会阻塞 accept 线程（超时 5s）；生产建议改为握手线程池 + 非阻塞 accept。
2. TLS 下 `WriteV` 退化为逐段 `SSL_write`（每段一个 record），帧合并写收益下降。
3. Linux 的 raw 流（`client.cpp:875`）在 TLS 下仍会走 `splice`，密文被直接搬运 → **raw 模式不可用**；默认 mux 模式不受影响。修复需改 `client.cpp`（本次只读），按 `TlsSession` 存在时禁用 splice。
4. 进程级 `SIGPIPE=SIG_IGN`（守护进程常规）；证书/私钥权限未校验，env 配置需重启生效。
5. 未做 TLS1.3 resumption/0-RTT；CLI 参数与运维文档待补。
