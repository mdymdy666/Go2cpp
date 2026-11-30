# tunnel TLS 支持（安全审查 P0-1）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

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
5. 未做 TLS1.3 resumption/0-RTT；CLI 参数已补（`aa10aa9`），运维文档见 [tunnel-deploy.md](../../modules/tunnel-deploy.md)（`6573734`）。

## 7. Windows 探测结果（2026-11-22，HEAD `aa10aa9` + 工作区改动）

| 探测项 | MinGW 13.2 | MSVC 2022 |
|---|---|---|
| 编译器 | `D:\mingw64-13\mingw64\bin\g++.exe` 13.2.0（x86_64-posix-seh） | VS 2022 BuildTools 17.x + SDK 10.0.26100（`D:\Windows Kits`） |
| `include/openssl/ssl.h` | 不存在；`g++ -c` 报 `fatal error: openssl/ssl.h: No such file or directory` | 不存在 |
| `libssl` / `libcrypto` | `lib` 与 `x86_64-w64-mingw32/lib` 均无（唯一含 "ssl" 的是无关的 `libw3ssl.a`） | 无 |
| `find_package(OpenSSL)` | **FALSE**（cmake 4.1.0，`-G "MinGW Makefiles"`） | **FALSE**（`-G "Visual Studio 17 2022" -A x64`） |
| vcpkg / 预编译 OpenSSL | `C:\vcpkg`、`C:\OpenSSL-Win64`、`C:\OpenSSL-Win32`、`C:\Program Files\OpenSSL*` 全部不存在 | 同左 |
| `schannel.h` / `sspi.h` | 自带（`x86_64-w64-mingw32/include`） | SDK 自带（`…\10.0.26100.0\um\schannel.h`） |
| Schannel 类型编译 | `SCHANNEL_CRED`/`CredHandle`/`CtxtHandle`/`SecBuffer` 编译+运行通过（需先 `#define SECURITY_WIN32`，否则 `sspi.h:36` 直接 `#error`） | 同左（头文件与宏一致） |

补充证据：

- 历史 Windows 构建缓存（`Go2Cpp-sync/build-msvc`、`Go2Cpp-sync/build-mingw13b`）均为
  `GO2CPP_WITH_TLS:BOOL=OFF`；顶层 `cmake/Go2CppModules.cmake:274-275` 对该选项做
  `find_package(OpenSSL REQUIRED)`，因此 Windows 上 `-DGO2CPP_WITH_TLS=ON` 会**配置期失败**。
- 结论：**Windows 无 OpenSSL，方案 A（直接复用 OpenSSL 透明层）不可行**；选方案 B
  （Schannel 骨架 + fail-closed），同时保留「后续装静态 OpenSSL 再切回 A」的路径。

## 8. Windows 落地（本次）与后续工作量

### 8.1 本次改动（已提交 `7ca1d09`）

| 文件 | 改动 |
|---|---|
| `src/tunnel/net.cpp` | `+186` 行：`#if defined(_WIN32)` 新增 Schannel 骨架（`SchannelSession`、配置解析、`fail-closed` 判定）；`TcpConn::Dial` 与 `TcpListener::Accept` 各加一处调用点；默认明文路径零改动 |
| `cmake/Go2CppTunnel.cmake` | Windows 不链接 `OpenSSL::SSL/Crypto`（`if (GO2CPP_WITH_TLS AND NOT WIN32)`），并打印「走 Schannel 骨架」状态 |
| `docs/reports/t3/tunnel-tls.md` | 本 §7/§8 |

骨架不调用任何 SSPI 函数 → 不引入 `secur32` 链接依赖，也不会「假装握手成功」。

### 8.2 行为矩阵（Windows）

| 入口 | 行为 |
|---|---|
| 默认（未设 `GO2CPP_TUNNEL_TLS*`） | 明文，与改动前一致 |
| CLI `--tls*` | rc=2（`client_main.cpp:284` / `server_main.cpp:317` 原有拦截，文案不变） |
| 直接设 `GO2CPP_TUNNEL_TLS=1` + `_SERVER=host:port` | **本次修复**：`Dial` 返回 `TLS host:port: Windows TLS 未实现…`，不再静默明文 |
| 服务端 `GO2CPP_TUNNEL_TLS=1`（+ `_PORTS`） | **本次修复**：`Accept` 关闭连接并继续 accept（fail-closed），日志限流 |
| `--help` | `--tls/--tls-cert/--tls-key/--tls-ports/--tls-ca` 均可解析（文本仍写「仅 POSIX 构建」） |

### 8.3 工作量估计

**方案 B：Schannel 完整实现 = 3–5 人日**：

| 步骤 | 内容 | 估计 |
|---|---|---|
| a | 凭证与证书：PEM→`SCHANNEL_CRED`（或 `CERT_STORE` + `SCH_CRED_MANUAL_CRED_VALIDATION`）、客户端根证书/SNI | 0.5–1 人日 |
| b | 握手状态机：`AcceptSecurityContext`/`InitializeSecurityContext` + `SEC_I_CONTINUE_NEEDED`/`SEC_E_INCOMPLETE_MESSAGE` + `SECBUFFER_EXTRA` 重放 + poll 对接 | 1.5–2 人日 |
| c | 数据面：`SECBUFFER_DATA/STREAM` 加解密、`WriteV` 逐段、close_notify 与 `ShutdownWrite` | 0.5–1 人日 |
| d | 测试：`run_pair.py` 去掉 `.exe` + `--tls` 拦截（当前 `tests/tunnel/run_pair.py:585`）、Windows 证书生成/验证、失败注入 | 1 人日 |

**方案 A（静态 OpenSSL）= 1.5–2 人日**：MSYS2/vcpkg 装静态 `openssl` → 把 `net.cpp` 的
`#if !defined(_WIN32)` 换成统一宏 → 修 `SSL_set_fd` 的 64 位 `SOCKET`（自定义 BIO）→
Linux 已验证的 784 行逻辑与 `run_pair --tls` 直接复用；风险主要是工具链/分发（DLL 或静态库体积）。

### 8.4 建议

1. **若要尽快让 Windows TLS 可用：选静态 OpenSSL（A）**。复用已验证逻辑，1.5–2 人日；
   前提是能给 MinGW/MSVC 提供静态 `libssl/libcrypto`（vcpkg 或 MSYS2 包）。
2. **若要零外部依赖/单一工具链：选 Schannel（B）**，3–5 人日；需重写握手与证书校验，
   OpenSSL 的 `WANT_READ` 语义、`SSL_CTX` 证书链加载都不能直接映射。
3. 不建议长期维持「Windows 明文」上生产；本次已把**配置层**的静默降级堵死，
   真正的加密仍缺实现。
4. 可选防御性改进（不在本次文件所有权内）：把 `cmake/Go2CppModules.cmake:274` 的默认值
   改成 `if (WIN32) OFF`，避免 Windows 配置必须手工 `-DGO2CPP_WITH_TLS=OFF`。

### 8.5 本次验证

见 §9（构建与测试证据）。

## 9. 本次验证证据（2026-11-22）

验证时真树 HEAD：`b63d121`（父提交 `aa10aa9`；验证期间另一 agent 提交了 docs）。本次两个源码文件改动在工作区、**未提交**。

### 9.1 Linux（独立 worktree，排除并行 agent 未完成的测试改动）

`/tmp/g2c-wintls-clean` = `b63d121` + 本次 `net.cpp`/`Go2CppTunnel.cmake` 改动：

```
cmake -S /tmp/g2c-wintls-clean -B /tmp/g2c-wintls-clean/.build \
      -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=ON
cmake --build .build --target go2cpp_tunnel_test tunnel_server tunnel_client \
      go2cpp_tunnel_api_test go2cpp_mux_session_test -j12      # rc=0，0 error
ctest --test-dir .build -R tunnel --output-on-failure
#   1/2 tunnel      Passed 49.79s
#   2/2 tunnel_api  Passed 0.04s   → 100% tests passed, 0 failed
```

说明：真树工作区 `.build-wintls` 直接跑 `ctest -R tunnel` 时 `tunnel` 会 abort
（`malloc(): unsorted double linked list corrupted`，50.94s）。原因不是本次改动：工作区另有并行 agent
正在改 `tests/tunnel/test_tunnel.cpp` 并新增 `tests/tunnel/tunnel_features.inc`（`git diff` 可见
`+#include "tunnel_features.inc"`）；用 `b63d121` 版测试文件后同一源码改动即全过。

### 9.2 Windows MinGW 13.2（独立源码副本 + 独立 build）

源码副本：`E:\CodexWorkspace\Go2Cpp-wintls-src`（`b63d121` + 本次改动，测试文件用 `b63d121` 版）；
构建目录：`E:\CodexWorkspace\Go2Cpp-wintls-src\build`。

```
cmake -S <src> -B <build> -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_CXX_COMPILER=D:/mingw64-13/mingw64/bin/g++.exe \
      -DCMAKE_MAKE_PROGRAM=D:/mingw64-13/mingw64/bin/mingw32-make.exe \
      -DGO2CPP_WITH_TLS=OFF -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_BUILD_EXAMPLES=OFF
#   -- tunnel: Windows 无 OpenSSL，net.cpp 走 Schannel 骨架（TLS 请求 fail-closed）
#   -- Configuring done (7.0s)；rc=0
cmake --build <build> --target tunnel_server tunnel_client go2cpp_tunnel_test \
      go2cpp_mux_session_test go2cpp_tunnel_api_test -j12     # rc=0，0 error
```

警告：0 error；`net.cpp` 仅剩 HEAD 既有的 2 条 `-Wsign-compare`（`:149`/`:154`），
本次新增骨架无警告；`server_main.cpp`/`client_main.cpp` 的「未使用函数」警告是 HEAD 既有
（Windows 分支不用 `SetEnvVar`）。

测试：

```
ctest --test-dir <build> -R tunnel --output-on-failure
#   1/2 tunnel      Passed 62.66s
#   2/2 tunnel_api  Passed 0.07s   → 100% tests passed
ctest --test-dir <build> -R mux_session --output-on-failure
#   1/1 mux_session Passed 0.44s
python tests/tunnel/run_pair.py --build-dir <build> --mingw-bin D:\mingw64-13\mingw64\bin
#   online: 200（0.03s）；passthrough 404；PASS tunnel 端到端成功（0.33s）；PASS rc=0
```

TLS 参数与 fail-closed：

```
tunnel-server.exe --help   rc=0，含 --tls/--tls-cert/--tls-key/--tls-ports
tunnel-client.exe --help   rc=0，含 --tls/--tls-ca
tunnel-client.exe --tls ...                     rc=2  "错误: --tls/--tls-ca 仅在 POSIX 构建可用…"
tunnel-server.exe --tls ...                     rc=2  "错误: --tls* 仅在 POSIX 构建可用…"
```

行为级验证（socket 观测，不依赖日志缓冲）：

| 场景 | 观测 | 结论 |
|---|---|---|
| A. server 设 `GO2CPP_TUNNEL_TLS=1`，客户端明文连 control | 收到 **0 字节**，对端立即关闭 | Accept fail-closed，不泄露明文 challenge |
| B. 同一 server 不设 TLS（对照） | 收到 **28 字节**，连接保持 | 默认明文路径不受影响 |
| C. client 设 `GO2CPP_TUNNEL_TLS=1` + `_SERVER`，连假 server | TCP 建立 1 次，**0 字节**即关闭 | Dial 在发出任何明文前中止 |

变异（改坏 → 红 → 还原 → 绿）：把 Dial 的 `if (WinClientTlsRequired(host, port))` 改为
`if (false && WinClientTlsRequired(host, port))` → 重建后同一观测变成
`{'accepted': 1, 'bytes': 0, 'closed': False, 'held_open': True}`（连接保持，fail-closed 消失）；
还原并重建后恢复 `{'accepted': 1, 'bytes': 0, 'closed': True}`。

### 9.3 未做 / 限制

- Windows 未实现真正加密（本报告 §8.3/§8.4）；`run_pair.py --tls` 在 Windows 仍由脚本
  `:585` 的 `.exe` 分支拒绝，本次未改（不在文件所有权内）。
- `ctest` 结果对应 `b63d121` + 本次两个源码文件（`net.cpp`/`Go2CppTunnel.cmake`）；不含验证时
  并行 agent 对 `tests/tunnel/*`、`src/tunnel/client.cpp`、`src/tunnel/server.cpp`、
  `include/go2cpp/tunnel/*.hpp` 的未提交改动（这些改动仍在真树工作区）。

## 10. 公网入口 TLS（2026-11-23，工作树；最终 HEAD `54b4c1f`，开工时 `d22bce7`）

### 10.1 背景（安全审计缺口）

此前 TLS 只覆盖 control/data 链路：`--tls` 默认把 `GO2CPP_TUNNEL_TLS_PORTS` 钉在
`--control-port`（`server_main.cpp:457-467`），**公网 public 端口仍是明文 HTTP**。
浏览器到 VPS 的 URL、Cookie、Authorization 头全程可被旁路读取；`HELLO.token` 也在
control 连接里明文传（`client.cpp:534-542`），因此公网入口是链路上唯一未加密的一段。

### 10.2 实现

| 改动 | 说明 | 位置 |
|---|---|---|
| CLI `--tls-public-ports <端口,...>` | 把公网端口加入 TLS 端口集合；与 `--tls-ports` / `GO2CPP_TUNNEL_TLS_PORTS` 合并（去重、保序）；集合为空（=全部端口）时保持「全部」，不窄化 | `server_main.cpp:354-363`、`:436-485` |
| 复用同一 TLS 层 | 不新增 `TlsListen`：`TcpListener::Accept()` 已按 `ServerTlsForPort(m_port)` 在 Accept 内调用 `TlsServerHandshake`（`net.cpp:1901-1909`）；把 public 端口放进 `_PORTS` 即复用 control 的同一证书/私钥/握手超时/SIGPIPE 处理 | `net.cpp:426-436`、`:696-726`、`:1873-1923`（只读，未改） |
| 子域路由不变 | 握手在 Accept 内完成后 `ReadHttpHead` 读到的是解密后的 HTTP 头；路径前缀 / Host 子域选择零改动。SNI 不参与路由（两入口同一张证书） | `server.cpp:2000-2130`（工作树） |
| 对外语义 | 新增 `TunnelServer::public_tls()`：`Start()` 绑定实际端口后按 env 计算；公网 URL 改 `https://`（443 省略）、后端 `X-Forwarded-Proto: https` | `server.hpp:623-630`、`server.cpp:480-511`、`:1394-1397`、`:445-447`、`:2523-2540` |
| 默认不启用 | 不带 `--tls-public-ports` 时 `_PORTS` 仍只含 control（旧行为兼容）；启动日志与文档标注「生产必须启用」 | `server_main.cpp:478-484` |
| fail-closed | `--tls-public-ports` 不含 `--public-port` → rc=2；`--public-port 0` 与它同用 → rc=2；Windows 上该参数与其它 `--tls*` 一样 rc=2 | `server_main.cpp:436-456`、`:405-412` |

### 10.3 验证证据（`.build-pubtls`，2026-11-23，最终 HEAD `54b4c1f` + 工作树）

> 开工时 HEAD `d22bce7`；验证期间其他 agent 提交了 `cf04bd4`/`37d641f`/`df10049`/`54b4c1f`，
> 均**不涉及** `src/tunnel/*` 与 `include/go2cpp/tunnel/server.hpp`（`git log d22bce7..54b4c1f -- <5 个文件>` 为空）。
> §10.3 的端到端/回归数字为最终 HEAD 上重建后复跑；变异红绿在 `d22bce7` 上完成，代码相同。

构建：`cmake -S . -B .build-pubtls -G Ninja -DGO2CPP_WITH_TLS=ON -DGO2CPP_BUILD_TESTS=ON -DCMAKE_BUILD_TYPE=Release`；`ninja -C .build-pubtls -j4 <单 target>` 依次构建 `tunnel_server` / `tunnel_client` / `go2cpp_tunnel_test` / `go2cpp_mux_session_test` / `go2cpp_tunnel_api_test`，全部 rc=0，新增代码 0 warning。

端到端（临时脚本 `.dsh_tmp/pubtls/verify.sh`；openssl 自签证书 CN/SAN=127.0.0.1；
server：`--tls --tls-cert cert.pem --tls-key key.pem --tls-public-ports 28443 --public-port 28443 --control-port 27443`；
client：`--tls --tls-ca cert.pem`）：

```text
HTTPS_CODE=200
HTTPS_BODY=pubtls-target-ok
PLAINTEXT_CODE=000 PLAINTEXT_RC=52          # 明文 curl → TLS 公网端口：empty reply，非 200
FORWARDED=X-Forwarded-Proto: https          # 本地目标实际收到的转发协议
MISMATCH_RC=2                                # --tls-public-ports 不含 --public-port → rc=2
DEFAULT_PUBLIC_CODE=200                      # 不带 --tls-public-ports：public 仍明文（兼容旧行为）
PASS: 公网 TLS 验证全部通过
```

服务端日志同时确认 `TLS: 已启用（cert=…，ports=27443,28443）；公网 TLS 已启用`、
`公网地址 : https://…:28443/<子域名>/`；client 上线输出的公网 URL 也是 `https://`。

变异（改坏 → 红 → 还原 → 绿）：
- 改坏：`if (public_tls_requested && !resolved_ports.empty())` → `if (false && …)`（public 端口不再写入 `_PORTS`），重建 `tunnel_server` → `HTTPS_CODE=000`、server 日志 `ports=27443`、公网 URL 回 `http://`，脚本 FAIL（`FAIL: HTTPS /shop/ 期望 200，实际 000`）。
- 还原该行并重建 → 上表 5 项恢复，`PASS`。

回归：
- `python3 tests/tunnel/run_pair.py --build-dir .build-pubtls --tls` → `PASS rc=0`（0.18s；control/data TLS 不受影响）。
- `ctest --test-dir .build-pubtls -R '^tunnel$' --output-on-failure` → 1/1 Passed 82.35s（最终 HEAD 复跑）。
- `ctest --test-dir .build-pubtls -R '^tunnel_api$'` → 1/1 Passed 0.04s（最终 HEAD 复跑，重建测试目标）。
- 最终状态复验（HEAD `54b4c1f`，重建 `tunnel_server`/`tunnel_client` 后）：`HTTPS_CODE=200`、`HTTPS_BODY=pubtls-final-ok`、`PLAINTEXT_CODE=000 PLAINTEXT_RC=52`、`MISMATCH_RC=2`、`DEFAULT_PUBLIC_CODE=200`、`PASS: final public-TLS verification`。

### 10.4 限制 / 后续

1. 公网 TLS 与 control 共用同一张证书，不支持按 SNI 多证书；子域仍按 `Host` 头路由。
2. TLS 下 server 保持「每连接一线程」（`server.cpp:1361` 的 `m_fiber_mode=false`），公网 TLS 的高并发容量未压测；§5 的 1000 并发基线只覆盖明文，扩容前需按 TLS 配置重测。
3. 仅 POSIX；Windows 仍 fail-closed（§8）。
4. 默认关闭是兼容性决定，不是安全默认：生产必须显式加 `--tls-public-ports`；若前置 nginx/caddy 做 TLS 卸载，可不开该参数（此时 VPS 到反代段在可信网络内）。


