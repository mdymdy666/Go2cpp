# rpc_websocket_test 偶发失败调查（2026-11-27）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

## 观察
- `go2cpp_rpc_websocket_test`（105 checks）在护栏 `scripts/quick_regression.sh` 首跑报 `[FAIL] rc=1`，输出被脚本捕获未留存；此后手动 3 次 + 护栏 2 次均 PASS。
- 本机 WSL2，真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 feat/isolated，开工 HEAD `abdb215`（调查期间 docs agent 推进至 `01287d4`）；二进制 `.build-p204/go2cpp_rpc_websocket_test`（Release/Ninja/TLS=ON，mtime 15:14）。

## 复现统计（串行，无并发自起进程）
| 批次 | 次数 | rc=1（5 s 超时） | rc=141（SIGPIPE） |
|---|---|---|---|
| 初始循环 | 50 | 1（i=5） | 0 |
| 耗时统计 | 100 | 2（i=56/81，5118/5114 ms） | 0 |
| 抓栈批次 | 120 | 0 | 2（i=29/92） |
| 超时抓栈 | 200 | 1（i=95） | 0 |
| 线程探测 | 150 | 1（i=12） | 0 |
| **合计** | **620** | **5** | **2** |

失败率 7/620 ≈ 1.1%；超时失败耗时恒为 ~5.1 s。首次护栏 rc=1 与上表 rc=1 同型（非外部偶发）。

## 失败点与现场
- 断言：`tests/rpc/test_rpc_websocket.cpp:447`（`transport != nullptr`）与 `:468`（`server_error.empty()`）；日志固定为 `102 checks, 2 failures`（wss 段失败，socketpair 段仍过）。
- 客户端：`Connect 失败: UNAVAILABLE (websocket handshake over tls: websocket timeout)`（`io_timeout=5s`）。
- 服务端：`server error: ws handshake recv failed`（`server_socket->recv` 5 s 超时/EOF）。
- 线程探测（失败现场 7 线程）：4×`do_sys_poll`、2×`unix_stream_read_generic`、1×`wait_woken`——全部静止在等待，无数据流动；客户端与服务端互相等不到对方的 WS 握手数据。
- SIGPIPE 现场：仅输出 `:447 FAIL` 后进程被信号杀死（rc=141），stdout 缓冲未 flush；发生在 `Connect` 失败后的清理路径。

## 根因（已定位，未改代码）
1. **WSS 桥接双线程并发使用同一 `TlsTransport`（SSL 对象）**：客户端 `include/go2cpp/rpc/websocket_transport.hpp:519-567` 用 `to_socket`（`tls->Read`）与 `to_tls`（`tls->Write`）两个线程；测试服务端 `test_rpc_websocket.cpp:347-394` 同样用 `to_pipe`（`SSL_read`）/`to_ssl`（`SSL_write`）双线程。
2. `include/go2cpp/network/http2/tls_transport.hpp:81` 明确写「**非线程安全**：与 `Connection` 一样只由一个 Fiber 驱动」；`tls_transport.cpp` 无互斥锁，`m_eof`/`m_last_error` 为普通成员。
3. 并发 `SSL_read`/`SSL_write` 偶发使客户端 WS 请求未被正确写出（或服务端未正确读入），双侧超时：客户端 5 s `websocket timeout`、服务端 5 s `ws handshake recv failed`（服务端 `to_pipe` 的 3 s `SO_RCVTIMEO` 更早放大失败）。
4. SIGPIPE：失败清理时桥接线程仍向已关闭 fd `::send`/`::write`，未用 `MSG_NOSIGNAL`/未忽略 `SIGPIPE`，进程被信号 13 终止。

## 排除项
- 端口：`TcpListener::Bind(127.0.0.1:0)` 内核随机分配、backlog 8，无固定端口冲突；`ss -ltnp` 未见相关监听残留。
- `/tmp` 残留：`/tmp/go2cpp-*` 为其它测试目录，本测试只用进程内证书/内存 socketpair，不依赖临时文件。
- 外部负载：dmesg 同期有 `go2cpp_fiber_channel_test` SIGABRT（WSL CaptureCrash），证明有其他测试并发；但 50 次/100 次串行循环在无并发自起进程下仍复现，排除「纯外部干扰」，负载仅为放大因素。
- 排除「测试自身断言写错」：105 checks 全过时稳定；失败时 wss 段为真实超时。

## TSan
- 独立 `.build-ws-tsan`（RelWithDebInfo + `-fsanitize=thread -g -O1`）构建成功（88/88）。
- 运行 10 次均 `FATAL: ThreadSanitizer: unexpected memory mapping`（rc=66）——WSL2 ASLR 限制，未取得 race 报告；可尝试 `setarch $(uname -m) -R` 或宿主关闭 ASLR 后复跑。

## 建议
1. **产品修复（推荐）**：WSS 桥接改为单线程驱动（BIO pair/队列 + 单事件循环），满足 `TlsTransport` 非线程安全契约；或为该类加显式互斥并声明支持并发（需 OpenSSL 单 SSL 对象串行化）。
2. 桥接 `send`/`write` 使用 `MSG_NOSIGNAL`（或进程内 `SIG_IGN`），消除 rc=141。
3. 测试服务端 `to_pipe` 对 `SSL_read` 超时做 `continue`（与客户端 `to_socket` 对称），并把 3 s 与 5 s 超时对齐——治标但可消除 3 s 提前失败。
4. 护栏失败自动保存输出：`quick_regression.sh` 对失败用例保留 last log（或 `tee` 到 `.build-*/last_failure.log`），避免「输出被捕获未保存」。

## 结论
- **可复现**：620 次串行运行 7 次失败（5 次 rc=1 超时 + 2 次 rc=141 SIGPIPE）。
- 根因指向产品 WSS 桥接的线程安全契约违反（非测试断言缺陷、非端口/临时文件竞争）；修复前该测试在护栏中仍有 ~1% 偶发红。
- 本次未改任何产品/测试代码（仅新增本报告与 ledger C38 行）。
