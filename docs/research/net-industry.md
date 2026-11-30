# net 模块工业真源码调研（阶段①，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树：`/UserData/CodexWorkSpace/Go2cpp` @ `cd1dbb3`（feat/isolated），**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本。
- 取源：网络经 Windows 侧 `urllib` 拉官方 master/v1.x 原文（快照 2026-11-29，nginx 2472 行、libuv `unix/tcp.c` 677 行、
  `unix/stream.c` 1630 行）；Beast 用本机安装头 `/usr/include/boost/beast/http/detail/basic_parser.ipp`（849 行）。
- 现状对照：`src/network/http.cpp`（2104 行，`Parser`/`Headers`/`Response`/`Server`）、`include/go2cpp/network/http.hpp`（786 行）。

## 1. nginx（HTTP/1 请求解析）

- `src/http/ngx_http_parse.c:108 ngx_http_parse_request_line`（https://github.com/nginx/nginx/blob/master/src/http/ngx_http_parse.c）
  - **逐字节状态机**：`for (p = b->pos; p < b->last; p++) switch (state)`，一个字符一次分支，无 `find`、无回溯、无分配；
  - 方法用**长度 switch + 常量比较**（`:169 switch (p - m)` 的 3/4/5/6… 分支，`ngx_str3_cmp`/`ngx_str3Ocmp`），
    不做「先拼 std::string 再字典比较」；
  - URI 快判用 **位图表**：`:649 if (usual[ch >> 5] & (1U << (ch & 0x1f))) break;`——常见字符一次查表跳过；
  - **零拷贝**：只记 `r->request_start/method_end/uri_start/uri_end/args_start` 指针，报文原地引用，不复制字段；
  - 到 `:663 ~ :690` 的 CR/LF 分支直接 `goto done`，状态机自带走完即停，不重扫。
- `:871 ngx_http_parse_header_line`：同一状态机（`sw_name`/`sw_value`/`sw_almost_done`），头名/值只记边界指针，
  `:1873` 附近对 `Content-Length` 只做数字累加与溢出检查，不做哈希/字典。
- `:2204 ngx_http_parse_chunked`：chunk 行状态机 + 十六进制累加，半包由调用方重入。
- **抄什么**：①方法按长度分派；②头/值单遍扫描 + 位图表校验（把「找 CRLF」「找冒号」「校验 value」合成一遍）；
  ③解析只产边界、不产字符串副本；④错误即停，不继续扫剩余头部。
- **不抄什么**：`ngx_buf_t` 链 + 内存池（我们 `std::string` 缓冲已能复用）；filter 模块链（net 层不承担）；
  `ngx_http_parse_request_line` 的 HTTP/0.9 兼容分支（现代服务端不需要）。

## 2. libuv（TCP 读写路径）

- `src/unix/tcp.c:455 uv__tcp_nodelay`（`:470 uv__tcp_keepalive`、`:423 uv__tcp_listen`、`:398 uv_tcp_close_reset`、
  `:634 uv_socketpair`）——TCP 选项/监听/关闭复位都在连接建立期一次性设置，热路径不再改。
- `src/unix/stream.c:755 uv__try_write`：**writev 批量提交**，`iovmax = uv__getiovmax()` 兜住 `IOV_MAX`，
  超限截断 `iovcnt`（`:773`），不拆成多次 `write`；写不完的部分进 `uv__write_queue`（`:841 uv__write`），
  由 `uv__write_callbacks` 在可写事件里续写。
- `src/unix/stream.c:1033 uv__read`：**单轮读预算 `count = 32`**（`:1045`，注释「Prevent loop starvation」），
  每次 `read` 上限 `UV__IO_MAX_BYTES`（64 KiB）；读到 EOF 走 `uv__stream_eof`（`:936`），
  不把「一次事件」变成「无限次系统调用」。
- **抄什么**：①`writev`/`sendmsg` 一次提交多段（头 + 小 body 合并，避免两次 syscall）；②单轮读次数预算（防热 fd 饿死）；
  ③写队列 + 部分写续传（`SendAll` 已有等价语义，但缺 iov 批量入口）；④TCP_NODELAY/keepalive 只在建连时设置。
- **不抄什么**：回调式 `uv_read_cb/uv_write_cb` 异步 API（我们 Fiber 同步语义）；`uv_buf_t` 双分配器
  （alloc_cb 让用户管理缓冲，复杂度高、收益只在零拷贝 splice 场景）。

## 3. Boost.Beast（增量解析器）

- `include/boost/beast/http/detail/basic_parser.ipp:493 parse_field`（本地安装；同文件 `:108` 附近
  `parse_request_line`/`parse_status_line`）：
  - 解析器**只做 token 化与边界校验**，字段值不复制，交给 `Fields` 回调（`:555 error::bad_field`、
    `:594 error::bad_value`、`:617 error::header_limit`）；
  - **增量语义**：数据不够一律 `error::need_more`（`:545/:561/:600`），由上层 `put()` 再喂；
    状态机在读入时即校验，错误位置精确；
  - 头数量/字节上限是 parser 的显式配置（`:617 header_limit`），超限即错，不做截断。
- `include/boost/beast/http/field.ipp`：常见头名到枚举的**静态映射**，命中后比较枚举而非字符串。
- **抄什么**：①`need_more` 显式增量契约（我们已有 `ParseState::NeedMore`）；②头数量/字节上限显式化（已有
  `ParserLimits`）；③常见头名字典/枚举快判（`Content-Length`/`Transfer-Encoding` 已特判，可扩到静态路径关心的
  `Range`/`If-None-Match`/`If-Modified-Since`，避免每请求 4 次线性 `get()`）。
- **不抄什么**：`Body`/`Fields` 模板参数化（编译期膨胀、二进制变大）；`std::function` 回调（热路径间接调用）；
  Beast 的 `message<is_request>` 全量拷贝模型（我们要零拷贝边界视图）。

## 4. 对本轮开发的直接结论

1. 头解析热路径现在每头做 3 次独立扫描（`find("\r\n")`、`find(':')`、value 逐字节校验），且 `Headers::add`
   再完整校验一次 name/value → **同一份数据校验两遍**；按 nginx 单遍状态机 + 位图表合并为一遍。
2. `parse_method` 是 9 次 `std::string_view ==` 链，按 nginx 长度分派改为 O(1) 分支。
3. 静态路径 `Header::get()` 每请求 4 次（`Range`/`If-Range`/`If-None-Match`/`If-Modified-Since`）各构造一个
   `std::string`；按 Beast 静态头名字典思路加零分配 `get_view()`。
