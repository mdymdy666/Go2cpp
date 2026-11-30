# tunnel Windows TLS 后端（Schannel）实现计划

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树 `/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp` 旧副本），分支 `feat/isolated`，HEAD `e1d67e1`。
- 现状：`src/tunnel/net.cpp` 的 Windows 分支只有「能力探测 + fail-closed」（`kWindowsTlsUnavailable`），Linux/POSIX 用 OpenSSL 透明层。
- 目标：Windows 用 Schannel 实现**同一透明层**（Dial/Accept 后自动加密，mux/relay 零改动）；Linux 分支不动。
- 约束：文件所有权只含 `src/tunnel/tls_schannel.*`、`net.cpp` Windows TLS 分支、本文件；**不改 CMake**。故后端做成 header-only（`tls_schannel.hpp`），用 `#pragma comment(lib, "secur32.lib"/"crypt32.lib")` 把链接依赖带进 MSVC 目标。

## 1. Schannel 调用序列（对照 libcurl `lib/vtls/schannel.c`）

**服务端**
1. 证书：PEM → DER（`CryptStringToBinaryA`）→ `CertCreateCertificateContext`；私钥 PEM（PKCS#1/PKCS#8）→ `CryptDecodeObjectEx(PKCS_RSA_PRIVATE_KEY)` → `CryptImportKey` → `CertSetCertificateContextProperty(CERT_KEY_PROV_INFO_PROP_ID)`。
2. `AcquireCredentialsHandleA(NULL, UNISP_NAME_A, SECPKG_CRED_INBOUND, NULL, &SCHANNEL_CRED{paCred, TLS1.2}, ...)`。
3. 循环 `AcceptSecurityContext`：`recv` → `ASC_REQ_ALLOCATE_MEMORY|ASC_REQ_STREAM|ASC_REQ_CONFIDENTIALITY|ASC_REQ_EXTENDED_ERROR`；`SEC_I_CONTINUE_NEEDED` 发 token；`SEC_E_INCOMPLETE_MESSAGE` 继续读；`SEC_E_OK` 完成（末 token 也要发）。
4. `QueryContextAttributes(SECPKG_ATTR_STREAM_SIZES)` → header/data/trailer 尺寸。

**客户端**
1. `AcquireCredentialsHandleA(..., SECPKG_CRED_OUTBOUND, &SCHANNEL_CRED{SCH_CRED_MANUAL_VALIDATION, TLS1.2})`。
2. 首次 `InitializeSecurityContextA(pszTargetName=SNI, phContext=NULL)` 发 ClientHello；之后循环喂入服务端 token，`SEC_I_CONTINUE_NEEDED`/`SEC_E_INCOMPLETE_MESSAGE` 与 `poll` 对接。
3. 握手完成后 `QueryContextAttributes(SECPKG_ATTR_REMOTE_CERT_CONTEXT)` → `CertGetCertificateChain(hAdditionalStore=自定义 CA)` → `CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, SSL_EXTRA_CERT_CHAIN_POLICY_PARA.pwszServerName=host)`；`_INSECURE=1` 跳过。

**记录层（收发）**
- 写：`EncryptMessage` 三缓冲 `SECBUFFER_STREAM_HEADER` / `SECBUFFER_DATA` / `SECBUFFER_STREAM_TRAILER`，整块 `send`；按 `cbMaximumMessage` 切块。
- 读：`DecryptMessage(SECBUFFER_DATA + SECBUFFER_EMPTY)`；`SEC_E_INCOMPLETE_MESSAGE` 继续 `recv`；成功取 DATA 明文、`SECBUFFER_EXTRA` memmove 保留；`SEC_I_CONTEXT_EXPIRED` = EOF。
- 关闭：`ApplyControlToken(SCHANNEL_SHUTDOWN)` + `EncryptMessage` 生成 close_notify（libcurl 同法）。
- 非阻塞：socket 已非阻塞；Schannel 无 OpenSSL 的 WANT_READ，用「`SEC_E_INCOMPLETE_MESSAGE` → poll(POLLIN)」和「发送侧 poll(POLLOUT)」驱动。

## 2. 与现有 TLS 抽象的映射

| 现有（`net.cpp`） | Windows/Schannel 实现 |
|---|---|
| `TlsSession{SSL*, mutex io, eof, shutdown_sent}` | `schannel::Session{CredHandle, CtxtHandle, SecPkgContext_StreamSizes, recv/plain 缓冲, mutex io, eof, shutdown_sent}` |
| `TlsClientHandshake(fd, host, err)` | `schannel::ClientHandshake` + `RegisterTlsSession` |
| `TlsServerHandshake(fd, err)` | `schannel::ServerHandshake` + `RegisterTlsSession` |
| `TlsReadImpl/TlsWriteImpl/TlsShutdownImpl` | `schannel::Read/Write/Shutdown`（签名逐项对齐，返回相同 `IoResult`/errno 语义） |
| `ServerTlsConfig/ClientTlsConfig`（env） | `WinServerTlsConfig/WinClientTlsConfig` 扩展 cert/key/ca/name/insecure/timeout |
| Dial/Accept/Read/WriteAll/WriteV/Shutdown/析构 调用点 | Windows 块由 fail-closed 改为调用上述函数 |

## 3. 证书配置：`--tls-cert/--tls-key` 如何映射

- 服务端 `GO2CPP_TUNNEL_TLS_CERT`（PEM 路径）→ 叶子+中间证书 `CERT_CONTEXT` 数组（`paCred`）；`_KEY` → RSA 私钥导入命名 CSP 容器并绑定 `CERT_KEY_PROV_INFO_PROP_ID`。
- 证书存储模式（后续）：cert 值可写 `store:subject=...` / `thumbprint=...`，`CertOpenStore` + `CertFindCertificateInStore`；私钥由存储绑定，`_KEY` 忽略。
- 客户端 `_CA` PEM → 内存 store（`CertAddCertificateContextToStore`），作为 `hAdditionalStore`；缺省系统根；`_SERVER_NAME` 覆盖 SNI/校验名。
- CLI 现状：`server_main.cpp:408` / `client_main.cpp:284` 在 Windows 上对 `--tls*` 返回 rc=2；本轮不改（所有权），先走 env 路径（`run_pair.py` 正是 env 注入）。
- 私钥首版只支持**未加密 RSA**（PKCS#1/PKCS#8）；EC/加密私钥报明确错误。

## 4. 工作量（3–5 人日）

| 项 | 人日 |
|---|---|
| D1 凭证/证书：PEM→CERT_CONTEXT、私钥导入、CA store、错误诊断 | 1.0 |
| D2 握手状态机：ISC/ASC 循环、EXTRA/INCOMPLETE、超时、SNI | 1.0 |
| D3 记录层：Encrypt/Decrypt、STREAM_SIZES、读缓冲、close_notify | 1.0 |
| D4 接入：net.cpp Windows 分支、注册表、env 映射、错误语义 | 0.5 |
| D5 验证：MSVC 单 target、env 模式 E2E、`run_pair.py --tls`、失败注入 | 0.5–1.5 |

## 5. 本轮落地与验证

- 新增 `src/tunnel/tls_schannel.hpp`（header-only；不改 CMake）；`net.cpp` 只改 Windows 分支。
- 构建：Windows 侧 Python 调 `cmake --build E:\CodexWorkspace\Go2Cpp-sync\build-msvc --target go2cpp_tunnel`（WSL 路径 `/mnt/e` 会失败）。
- E2E：env 模式 + `run_pair.py --tls` 的临时副本（原脚本按 `.exe` 拦截 Windows）；跑不通则记录「需 Windows 实机验证」。
- **回填（2026-11-26）**：MSVC/MinGW 侧验证到「编译链接 0 error」（commit `f446047`）；**E2E 未跑通**——沙箱无法创建 CAPI 密钥容器（`CryptAcquireContextW` error 5），`run_pair.py --tls` 的临时副本在 Windows 被 `.exe` 判定拦截。结论：代码路径已就绪，**实机 E2E 待 Windows 机器**（C1）。
