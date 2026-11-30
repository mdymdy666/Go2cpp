# relay 工业调研：frp / HAProxy / nginx stream（阶段①）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（`git rev-parse --show-toplevel` 核对），分支 `feat/isolated`，HEAD `4cdd008`（2026-11-29）。只读调研：本机**无**三者源码镜像（`find / -name ngx_stream_proxy_module.c` 零命中），下列 `文件:函数` 按上游 master/稳定标签的公开路径引用，**未逐行核对**，引用 URL 均为 GitHub 原始文件。
> 对象：relay 的**数据面**（双向字节搬运）、**半关闭**、**连接复用**。范围：`client/proxy/`、`src/proto_http.c`、`src/stream/ngx_stream_proxy_module.c`。

## 1. frp（Go，反向代理/内网穿透）

| 文件:函数 | 关键做法 | URL |
|---|---|---|
| `client/proxy/proxy.go`：`Proxy` 接口、`handleWorkConnection` | 数据连接建好后交给各协议 `Proxy`；通用循环 = 双向 `io.Copy` + 统一收尾 | https://github.com/fatedier/frp/blob/master/client/proxy/proxy.go |
| `client/proxy/tcp.go`：`TCPProxy.Run`、`handleTCPWorkConnection` | TCP：`io.Join` 双向，任一侧完成即 `CloseWrite`（半关闭），两侧都完成才整体关闭 | https://github.com/fatedier/frp/blob/master/client/proxy/tcp.go |
| `pkg/util/io/io.go`：`Join`、`JoinConfig`、`copyBuffer` | `sync.Pool` 复用 32 KiB 读缓冲；`CloseWrite` 接口探测（`*net.TCPConn`）；`errgroup` 语义：首错取消另一侧 | https://github.com/fatedier/frp/blob/master/pkg/util/io/io.go |
| `pkg/transport/pipe/pipe.go`：`New`、`Pipe` | 内存 pipe（channel + 缓冲池）给 mux 流用；无内核零拷贝 | https://github.com/fatedier/frp/blob/master/pkg/transport/pipe/pipe.go |

- **抄**：① `Join` 的「双向独立 + 每方向 EOF 后 `CloseWrite` + 双向都结束才 Close」半关闭状态机（对应本模块 `SplicePipe` 现有语义，`RelayPipe` 缺）；② `sync.Pool` 级别缓冲复用思路（C++ 侧用 per-direction 固定缓冲，不做全局池，避免锁）。
- **不抄**：① `io.Copy` 的用户态缓冲（32 KiB × 2 次拷贝），本模块已有 `splice(2)` 内核零拷贝；② `CloseWrite` 靠类型断言 + 接口探测，C++ 用 `Stream::ShutdownWrite()` 虚函数显式契约更可测；③ `errgroup` 首错即取消另一侧——与 relay 现有「方向隔离」语义相反，**不引入**。

## 2. HAProxy（C，`src/proto_http.c` 的 relay）

| 文件:函数 | 关键做法 | URL |
|---|---|---|
| `src/proto_http.c`：`http_msg_forward_body`、`http_msg_forward_chunked_body` | HTTP body 转发：只在 buffer 间移动指针（`channel_forward`），不 memcpy body；chunked 逐块解析边界 | https://github.com/haproxy/haproxy/blob/v2.4.0/src/proto_http.c |
| `src/proto_http.c`：`http_wait_for_request_body`、`http_request_forward_body`、`http_response_forward_body` | 状态机：`HTTP_MSG_BODY` → `HTTP_MSG_DATA` → `HTTP_MSG_DONE`，每态只做一件事 | 同上 |
| `src/channel.c`：`channel_forward`、`b_xfer` | 环形 buffer 的读指针前移 + 引用传递；零拷贝的本质是「所有权转移」而非「共享内存」 | https://github.com/haproxy/haproxy/blob/master/src/channel.c |
| `src/stream.c`：`stream_handle_shutr`、`stream_handle_shutw` | 读/写两个方向分别 shutdown，`SF_SHUTR/SF_SHUTW` 标志位驱动 | https://github.com/haproxy/haproxy/blob/master/src/stream.c |

- **抄**：① 显式半关闭状态机（`shutr`/`shutw` 分离 + 标志位），本模块用它补齐 `RelayPipe` 的 `SHUT_WR` 传播；② 状态机每态只做一件事、错误与状态分离（可测）。
- **不抄**：① 环形 buffer + 引用计数（本模块 `SplicePipe` 直接用内核 pipe，无需用户态 buffer 管理）；② HTTP 语义（chunked/content-length 解析）——relay 是纯字节层，**不解析**；③ HAProxy 无后端连接池（每请求新建 `si_conn`），其连接复用靠前端 keep-alive，不能作为池的参照。

## 3. nginx stream（C，`ngx_stream_proxy_module.c`）

| 文件:函数 | 关键做法 | URL |
|---|---|---|
| `src/stream/ngx_stream_proxy_module.c`：`ngx_stream_proxy_handler`、`ngx_stream_proxy_init_upstream` | 建连 → 注册读写事件 → 双向事件驱动；连接建立与数据面分离 | https://github.com/nginx/nginx/blob/master/src/stream/ngx_stream_proxy_module.c |
| 同文件：`ngx_stream_proxy_process`、`ngx_stream_proxy_process_connection` | 单函数内 `recv`/`send` 循环；EOF 置 `eof` 标志但**不立即 close**，由连接状态机决定何时 shutdown | 同上 |
| 同文件：`ngx_stream_proxy_abort_connection`、`ngx_stream_proxy_next_upstream` | 失败/超时统一走 abort；上游失败可换 peer 重试 | 同上 |
| `src/stream/ngx_stream_upstream_keepalive_module.c`：`ngx_stream_upstream_keepalive_get_peer`、`..._save_peer`、`..._free` | 连接池：`ngx_queue_t` 空闲队列 + `max_cached` 上限 + `timeout` 淘汰 + 每 peer 计数 | https://github.com/nginx/nginx/blob/master/src/stream/ngx_stream_upstream_keepalive_module.c |

- **抄**：① keepalive 池的三要素——**上限（max_cached）+ 空闲超时淘汰 + 取出/归还配对**，本模块连接池照此实现（`ConnPool`）；② EOF 标志与 shutdown 分离（状态机先标记、后动作）。
- **不抄**：① 事件驱动 + 过滤器链（本模块每方向独立线程 + 阻塞 I/O，模型不同）；② `proxy_next_upstream` 的自动重试（relay 已配对连接，重试会破坏字节顺序）；③ `recv`/`send` 用户态拷贝（本模块 `SplicePipe` 已用内核 splice）。

## 4. 对本模块的三条结论

1. **半关闭**：三库一致——EOF 只 `SHUT_WR`，另一方向继续，双向结束才 close。本模块 `SplicePipe` 已达标（`src/relay/splice_pipe.cpp:344-348`），`RelayPipe` 仅「不关闭」→ 需补 `Stream::ShutdownWrite()` + 状态位。
2. **零拷贝**：HAProxy 是「buffer 所有权转移」，nginx 是用户态拷贝，frp 是用户态拷贝；本模块 `splice(2)` 是唯一真内核零拷贝路径，应保留并作为默认（`Supported()` 时）。
3. **连接池**：仅 nginx 有成熟实现（上限 + 淘汰 + 归还）；frp/HAProxy 均无。本模块池按 nginx 三要素实现，**不做**健康探测与自动重试（由调用方负责）。
