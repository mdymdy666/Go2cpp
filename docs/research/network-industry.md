# network 模块工业真源码调研（阶段①，2026-11-29 @ `f712f31`）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树：`/UserData/CodexWorkSpace/Go2cpp`（`git rev-parse --show-toplevel` 已核，**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本），分支 `feat/isolated`。
- 取源：Windows 侧 `urllib` 拉 GitHub raw 快照（2026-11-29）：nginx master `src/event/ngx_event.c` 1344 行、
  `src/http/ngx_http_request.c` 4236 行；libuv `v1.x` `src/unix/tcp.c` 678 行；Beast 用本机 `/usr/include/boost/beast/http/message.hpp`（749 行）。
- 现状对照：`src/network/http.cpp`（2104 行，`Parser`/`Headers`/`Response`/`Server`）、`include/go2cpp/network/http.hpp`（796 行，`Headers` 为 `std::map<string,string>`）、
  `src/network/io.cpp`（EPOLLET，`epoll_wait` 批量出队）、`src/network/socket.cpp`、`src/network/fd_manager.cpp`。

## 1. nginx — `src/event/ngx_event.c`（事件循环/连接接纳）

| file:line | 函数 | 抄什么 | 不抄什么 |
|---|---|---|---|
| `:632` | `ngx_event_process_init` | 把「accept 事件 / posted 事件 / next 事件」拆成 **3 条队列**（`ngx_posted_accept_events`/`ngx_posted_events`/`ngx_posted_next_events`），每轮先处理 accept 再处理普通事件，防止新连接被已就绪请求饿死；定时器先 `ngx_event_timer_init` 再初始化后端 | **accept mutex**：master/worker 时代的惊群方案，现代用 `SO_REUSEPORT`/`EPOLLEXCLUSIVE` 更优；本项目 io.cpp 已是多 worker，引入 mutex 反而串行化 |
| `:268` | `ngx_handle_read_event` | **ET 与 LT 语义分派**：`NGX_USE_CLEAR_EVENT`（epoll/kqueue）只在 `!active && !ready` 时 `ADD` 一次，不每次 `DEL/MOD`；LT 才在 ready 后删事件。本项目 io.cpp 同样 EPOLLET，抄这条避免每请求 2 次 `epoll_ctl` | LT 分支的「每次 ready 删/加」——在 ET 后端是纯浪费，且会掩盖「未消费完边沿」的 bug |
| `:185` | `ngx_event_core_module` 注册表 | **后端用函数表注入**（`ngx_event_actions`），编译期选 epoll/kqueue/select，上层代码零 `#ifdef`；本项目 `io_backend.hpp` 已有同类注入点，可对照补注册表文档 | 模块数组 + `ctx_index` 的间接寻址（每次事件多一次索引），本项目用虚接口 + 工厂已足够 |

## 2. nginx — `src/http/ngx_http_request.c`（HTTP/1 请求生命周期）

| file:line | 函数 | 抄什么 | 不抄什么 |
|---|---|---|---|
| `:211` | `ngx_http_init_connection` | 连接级别只分配 **一个小结构**（`ngx_http_connection_t`），请求对象延后到首字节到达才建；wildcard 监听才调 `getsockname` 定位 server（`port->naddrs > 1` 分支），常规路径 0 系统调用 | 用 `c->pool` 承载连接生命周期（我们无 pool，靠 `shared_ptr` + 显式 `erase`；把 fd 元数据挂在 pool 上会与 `FdManager` 双所有权冲突） |
| `:377` | `ngx_http_wait_request_handler` | **读缓冲延迟分配 + 复用**：`c->buffer` 首次 `ngx_create_temp_buf(pool, client_header_buffer_size)`，之后只重置 `pos/last`；`size = b->end - b->last` 只把剩余空间交给 `recv`。本项目 `Server` 用固定 `std::array<char,8192>`（`http.cpp:925/2061`），可抄「剩余空间」计算避免超读 | 默认 1 KiB 头缓冲 + 大缓冲二次分配（`large_client_header_buffers`）的整套阈值；我们单缓冲 8 KiB 已覆盖常见头，再引入分级缓冲要改 `Parser::feed` 边界 |
| `:571` | `ngx_http_alloc_request` | **每请求独立内存边界**：`request_pool_size` 建 pool，`headers_out` 预分配 20 槽，`ctx`/`variables` 一次算好；`header_in = hc->busy ? hc->busy->buf : c->buffer` 复用连接读缓冲（pipelining 时用 busy 链） | 20 槽 `ngx_list_t` + pool 的「不释放只重置」模型：我们 `Headers` 是 `std::map`，换成侵入式 list 会改公共 API 与 100% 覆盖测试 |
| `:2960` 附近调用 `:3050` | `ngx_http_set_keepalive` | keepalive 判定：读完整个请求后 `r->keepalive && !r->connection->error`，把 `hc->busy` 链上的剩余字节（pipelined）搬到下一请求，**不丢已读数据**；否则 `ngx_http_close_request` | `hc->busy` 缓冲链的引用计数细节（依赖 pool 生命周期），我们按「Parser 保留未消费字节 + 新请求重 feed」实现即可 |

## 3. libuv — `src/unix/tcp.c`（TCP 连接/选项）

| file:line | 函数 | 抄什么 | 不抄什么 |
|---|---|---|---|
| `:113` | `uv_tcp_init_ex` | **socket 惰性创建**：`uv_tcp_init` 不建 fd，首次 `bind/connect` 才 `maybe_new_socket(af, READABLE|WRITABLE)`；`uv_tcp_open` 接管外部 fd | 惰性创建：本项目 `Socket` 构造即 `socket(2)`，改惰性要动 `Socket::valid()`/`fd()` 语义与 hook 拦截点，收益仅在「只 init 不连」的场景，本轮不做 |
| `:277` | `uv__tcp_connect` | **connect 错误分期**：`EINPROGRESS` 视为成功；`ECONNREFUSED`/`EHOSTUNREACH` 存 `delayed_error` 并 `uv__io_feed` 下一 tick 报，避免「握手其实成功但 connect 返回 -1 且 errno=0」的假失败；先 `uv__io_start(POLLOUT)` 再等可写 | `errno==0 && r==-1` 的特例注释（Android 4.3）——本项目只跑 Linux/WSL2 + Win32，不需要该平台补丁 |
| `:354` | `uv_tcp_open` | **外部 fd 接管时统一状态**：`uv__stream_open` 设置读写标志、非阻塞、`SO_ERROR` 清零；出错回滚 `close` | 整套 `uv_stream_t` 继承 + `io_watcher` 重绑定；我们 `Socket` 已持有 fd 与 `m_closing` 原子，接管语义在 hook 层 |
| `:575/:593` | `uv_tcp_nodelay` / `uv_tcp_keepalive_ex` | **TCP 选项封装成幂等函数**：`setsockopt` 失败返回 `UV__ERR(errno)` 而非抛异常，重复设置不报错；`keepalive_ex` 同时设 `TCP_KEEPIDLE/TCP_KEEPINTVL/TCP_KEEPCNT` | 把选项存进 handle 再同步（我们 `Socket` 每次直接 `setsockopt`，无缓存一致性问题；加缓存反而多一份状态） |

## 4. Boost.Beast — `include/boost/beast/http/message.hpp`（消息模型）

| file:line | 函数/类型 | 抄什么 | 不抄什么 |
|---|---|---|---|
| `:50/:57/:262` | `class header : public Fields`（`header<true>` 请求特化 = method/target/version；`header<false>` 响应特化 = result/version） | **请求/响应头共享字段容器、只特化差异字段**；`is_request` 是编译期常量，`header::method()` 等零运行时分支 | 模板双特化：本项目 `Request`/`Response` 是两个具体类，改成 `basic_header<bool>` 会破坏 `http.hpp` 公共 API 与 43/43 测试 |
| `:494/:709` | `class message` + `base()` | **header 与 body 类型分离**：`message<is_request, Body, Fields>` 只组合，不做序列化；`base()` 返回 `header&` 供解析器只依赖头 | 模板化的 Body（`string_body`/`file_body`/`empty_body` 的编译期分派）；我们用运行时 `Body` 变体 + `std::function` 回调，模板化会让 `Server` 头文件膨胀 |
| `:337/:347`（`fields.hpp`） | `fields::operator[](field)` / `operator[](string_view)` | **按 `string_view` 查找 + 大小写不敏感比较**，命中返回 `string_view` 引用、不构造 `std::string`；本项目已加 `Headers::get_view`（`http.hpp`，`:1826-1865` 调用点），本轮继续把剩余 `get()` 调用点清零 | `fields` 的 `vector` 存储 + 惰性 `set`（重复键合并策略与我们的 map 语义不同：我们「后写覆盖」已由测试固定，不改成 Beast 的「保留多值」） |
| `:709` | `base()` 重载（const/非 const） | **const 正确性**：解析器只拿 `base()` 写头，body 由上层 `body()` 访问；避免把整个 message 传给只需要头的函数 | `message::prepare_payload`（自动 Content-Length/Chunked）——我们 `Response::to_string` 已算 Content-Length，引入会自动改用户显式设置的头 |

## 5. 本轮取用结论

1. **抄**：nginx `ngx_handle_read_event` 的 ET 单次注册语义（io.cpp 已有，补文档/验证）、`wait_request_handler` 的「剩余空间 recv」、`alloc_request` 的每请求缓冲边界；libuv `uv__tcp_connect` 的错误分期；Beast 的 `string_view` 查找与 header/body 分离。
2. **不抄**：accept mutex、nginx pool/`ngx_list_t`、libuv 惰性 socket、Beast 模板 Body 与自动 payload——均与现有公共 API/所有权模型冲突，改造收益 < 回归风险。
3. **本轮架构落点**（供阶段②③）：HTTP 静态路径剩余 `get()` 构造点、socket 批量写合并（`sendv` 已有但静态响应未用）、`FdManager` 读侧快照（当前 `get()` 每次 `mutex`，虽不在 send/recv 热路径，但 `set_timeout`/hook 路径会争用）。
