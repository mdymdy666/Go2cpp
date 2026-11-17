# network 示例：最小 HTTP/1.1 server + client

`examples/` 下此前没有 `network/` 目录，而 `docs/modules/http1.md`、`ws.md`、`sse.md`
多处引用 `example/network/*.cpp`（真树中不存在）。本示例补上可运行的最小入口，
只依赖 `go2cpp_network` 一个 target，不引入 TLS/HTTP2/WS/SSE 的额外依赖。

## 构建与运行（10 行内）

```bash
# 前置：主构建目录有 libgo2cpp_network
cmake -S . -B .build-t3-network -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_WITH_TLS=OFF
cmake --build .build-t3-network --target go2cpp_network -j

# 方式一：脚本直编（最快）
examples/network/build_and_run.sh

# 方式二：独立 CMake
cmake -S examples/network -B /tmp/t3n-example -G Ninja -DGO2CPP_SOURCE_DIR=$PWD
cmake --build /tmp/t3n-example && /tmp/t3n-example/http_minimal
```

## 三种运行模式

| 命令 | 行为 |
|---|---|
| `http_minimal` | 后台线程起服务端，主线程请求 `/hello` 后退出（一体演示） |
| `http_minimal --server 28080` | 前台监听 127.0.0.1:28080，注册 `GET /hello`、`POST /echo`，最多处理 8 条连接（可用第 3 个参数覆盖）后退出 |
| `http_minimal --client http://127.0.0.1:28080/hello` | 只发一次客户端请求并打印状态码/响应体 |

服务端 `accept()` 带 5s 超时，客户端失败重试 100 次 × 20ms —— 示例不会永久挂住。

## 覆盖的公开 API

| API | 位置 | 用途 |
|---|---|---|
| `net::ListenTCP(host, port)` | `include/go2cpp/network/socket.hpp:505` | 建监听 socket |
| `Socket::accept(timeout)` | `socket.hpp:158` | 接受连接（超时返回空） |
| `http::Server(listener)` | `http.hpp:698` | 单连接请求-响应循环 |
| `Server::route(method, pattern, handler)` | `http.hpp:724` | 注册路由（静态段/`:name`/`*` 通配） |
| `Server::serve_connection(conn, max_requests)` | `http.hpp:739` | 处理一条 keep-alive 连接 |
| `http::Get(url)` | `http.hpp:536` | 客户端入口 |
| `http::Response` | `http.hpp:212` | 状态/头/body，序列化自动补 `Content-Length` |

## 扩展点（新增传输/协议改几处）

- **新增 IO 多路复用后端**：实现 `io::IOBackend` 的 9 个虚函数（`include/go2cpp/network/io_backend.hpp:31-121`），
  在启动时 `io::RegisterBackend("uring", factory)` 一行注册；核心 0 处改动。内置平台默认后端
  另需改 `src/network/io_backend.cpp:177-195`（`ensure_builtin_backend`）与 `DefaultBackendName()`（2 处）。
- **新增 HTTP/2 传输**（如 TLS 变体）：实现 `http2::Transport` 的 `Read/Write/Closed`
  （`http2/transport.hpp:58-105`）一个新文件，构造时注入 `http2::Connection`
  （`connection.hpp:244`），核心 0 处改动。
- **新增应用协议**（WS/SSE 这类）：新文件 + 在 `http::Server` 路由里分发，核心 0 处改动；
  若要在 HTTP/1 上做 TLS，当前 `http::Client/Server` 直接持有 `Socket`，没有 `Transport`
  缝，需要改调用点（这是已知缺口，见 `docs/modules/tls.md` §1）。

## 为什么没有 TLS/WS/SSE/HTTP2 示例

| 协议 | 原因 |
|---|---|
| TLS | `TlsTransport` 只做客户端且需要真实服务端证书；hermetic 测试用 `openssl s_server` + `scripts/verify_tls_alpn.sh`，不适合放进零依赖示例 |
| HTTP/2 | `go2cpp_network` 已编入协议核心，但没有「监听 + ALPN 分发」的高层 server；h2c 闭环在 `tests/network/test_fiber_transport.cpp` |
| WS/SSE | 都建立在已连接 `Socket` 上，需要先由 `http::Parser` 产出请求；最小闭环是 socketpair，见 `tests/network/test_network.cpp:560-689` 与 `test_sse.cpp` |

## 相关文档

- [docs/modules/http1.md](../../docs/modules/http1.md)（本示例对应的 API 与边界）
- [docs/modules/network.md](../../docs/modules/network.md)（模块总览与传输分层）
- [examples/README.md](../README.md)（示例索引）
