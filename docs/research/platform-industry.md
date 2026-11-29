# platform 工业实现调研（libuv / Boost.Asio / Rust std）

- 调研目标：为 go2cpp `platform` 的**平台抽象表、能力位、错误码归一**找工业参照。
- 真树：`/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `d91531f`。
- 结论先行：三家都把「平台差异」收敛到**单一层**，上层只依赖归一后的签名与能力查询；
  差异数量不是问题，**分散**才是问题。go2cpp 现状是 67 处 `#if defined(_WIN32)`
  分布在 8 个文件（见 `docs/research/platform-gap.md`），缺的是「一张表 + 一组能力位」。

## 1. libuv（事件循环 + 平台垫片）

| 位置 | 关键符号 | URL |
|---|---|---|
| `src/unix/core.c` | `uv__nonblock_ioctl()` / `uv__nonblock_fcntl()` / `uv__cloexec()` / `uv_close()` | https://github.com/libuv/libuv/blob/v1.x/src/unix/core.c |
| `src/win/core.c` | `uv__nonblock()`（`ioctlsocket(FIONBIO)`）/ `uv__close()` / `uv__io_poll()`（IOCP） / `uv__platform_invalidate_fd()` | https://github.com/libuv/libuv/blob/v1.x/src/win/core.c |
| `src/win/error.c` | `uv_translate_sys_error()`（WSA/Win32 → 负 errno） | https://github.com/libuv/libuv/blob/v1.x/src/win/error.c |

**抄什么**
1. `uv__nonblock()` 的**单点语义**：POSIX 用 `fcntl(O_NONBLOCK)`、Windows 用 `ioctlsocket(FIONBIO)`，
   但对外只暴露 `uv__nonblock(fd, set)` 一个签名，失败时保留系统错误码。go2cpp 的
   `SetNonBlockingSocket/SetBlockingSocket` 已是同构实现，可并入抽象表。
2. 关闭幂等：`uv_close()` 对已关闭句柄不重复释放；go2cpp `CloseSocket()` 已用
   `IsValidSocket` 守卫，保持。
3. 错误归一集中在 `win/error.c` 一张 switch 表，**不在每个调用点翻译**。go2cpp 的
   `WsaToErrno()`（`src/platform/last_error.cpp:79`）方向正确，但失败分支常忘记回写
   `errno`（D1–D3，P2），这正是「映射存在但未统一调用」的典型。

**不抄什么**
1. **handle + loop 生命周期**（`uv_handle_t` 引用计数、`uv__make_close_pending` 延迟回收）：
   go2cpp 无统一事件循环，引入会改变所有 socket 的所有权模型，收益不成比例。
2. `uv__io_poll()` 的 IOCP 完成端口实现：go2cpp 的 I/O 规模是千级 fd、单线程 poll，
   IOCP 需要配套的 overlapped 缓冲管理，属于过度设计；Windows 侧继续 `WSAPoll`。
3. libuv 的 `uv_loop_t` 全局单例：与 go2cpp 多 runtime/多 fiber 调度器冲突。

## 2. Boost.Asio（编译期能力探测）

| 位置 | 关键符号 | URL |
|---|---|---|
| `include/boost/asio/detail/config.hpp` | `BOOST_ASIO_HAS_IOCP` / `BOOST_ASIO_HAS_EPOLL` / `BOOST_ASIO_HAS_PTHREADS` / `BOOST_ASIO_WINDOWS` | https://github.com/boostorg/asio/blob/develop/include/boost/asio/detail/config.hpp |
| `include/boost/asio/detail/socket_ops.hpp` | `socket_ops::setsockopt`（`const char*` vs `const void*` 归一） | https://github.com/boostorg/asio/blob/develop/include/boost/asio/detail/socket_ops.hpp |

**抄什么**
1. **能力位由单一 config 头推导**：`BOOST_ASIO_HAS_EPOLL` 等宏只在 `detail/config.hpp`
   定义一次，其余代码只 `#if defined(BOOST_ASIO_HAS_...)` 查询。go2cpp 应把
   「有没有 futex / 文件 poll / 原生 wake handle / rename 原子性」收敛为
   `platform_capabilities.hpp` 的 `constexpr` 能力位，业务层只查位，不查 `_WIN32`。
2. `socket_ops::setsockopt` 把 `const void*`/`const char*` 差异压在**一个函数**里：
   go2cpp `SetSocketOptionInt/GetSocketOptionInt` 已是此形态，只需补 errno 回写。

**不抄什么**
1. **service/io_context 模板层次**（`execution_context` + service registry + handler 分配器）：
   几十层模板只为可扩展的异步模型，go2cpp 的 `platform` 是同步垫片，引入即编译期爆炸。
2. **proactor 语义**（`async_*` + completion handler）：与 go2cpp fiber 调度模型重叠，
   两套异步模型并存会导致「谁负责唤醒」不可判定。

## 3. Rust std（pal 分层 + 显式 Unsupported）

| 位置 | 关键符号 | URL |
|---|---|---|
| `library/std/src/sys/pal/unix/mod.rs` | `pub mod fs/net/thread/time`；`pal::unix::fs::File` | https://github.com/rust-lang/rust/blob/master/library/std/src/sys/pal/unix/mod.rs |
| `library/std/src/sys/pal/windows/mod.rs` | `pal::windows::fs::File`（同名 API，不同实现） | https://github.com/rust-lang/rust/blob/master/library/std/src/sys/pal/windows/mod.rs |
| `library/std/src/sys/net/mod.rs` | `Socket::new` 跨平台签名 | https://github.com/rust-lang/rust/blob/master/library/std/src/sys/net/mod.rs |

**抄什么**
1. **按能力组织、按平台实现**：上层 `std::fs` 只调用 `pal::fs::*`，两个平台提供**同名同签名**
   实现。对应 go2cpp：抽象表 `PlatformOps` 用函数指针表达同名操作，两个 `.cpp` 各实现一份。
2. **缺失能力显式报错**：Rust 用 `io::ErrorKind::Unsupported`，绝不静默成功。go2cpp 现有
   `ENOTSUP` + `PlatformAbilityError` 语义一致（`file_io.hpp:272`、`error_support.hpp:188`），
   应把「哪些能力缺失」变成**可查询的能力位**，而不是只写在注释里。
3. **`#[cfg]` 只出现在 pal 层**：std 上层零 `cfg(target_os)`。go2cpp 业务层已基本做到，
   但 `net_types.hpp` 同时承担头聚合/类型补齐/垫片/包装四职责，是下一层要拆的点。

**不抄什么**
1. **整模块复制**（unix/ 与 windows/ 各一套完整 fs/net）：Rust 有编译器与 CI 双平台保证；
   go2cpp Windows 目标不在 CI，复制两份必然漂移（已有 `Send` 两份实现不一致，D9/D10）。
   改用「一张表 + 少量 `#if` 实现函数」。
2. **`dyn` 动态分发 / trait 对象**：能力位与操作表都应是编译期常量，避免间接调用开销
   （POSIX 热路径当前 6 条指令，动态分发会破坏该结论）。

## 4. 对 go2cpp 的三条落地结论

1. **抽象表**：`PlatformOps` 只收「实现确有差异」的操作（socket 创建/关闭/非阻塞/发送/接收/
   等待/唤醒/文件截断），编译期选表，调用点零分支；不求覆盖全部 API。
2. **能力位**：`PlatformCapability` 用 `uint32_t` 位掩码 + `constexpr` 查询，值与现有
   `ENOTSUP` 行为一一对应；Windows 缺的 4 项（文件非阻塞、文件 poll、futex、原生 wake handle）
   显式置 0，并在测试中断言「查询结果 == 实际调用结果」。
3. **错误归一**：所有失败分支统一 `errno = WsaToErrno(WSAGetLastError())`，补 3 个缺失 WSA 码
   （`WSAENETDOWN`/`WSAENOTINITIALISED`/`WSAEPROTONOSUPPORT`），并用同一函数
   `LastSocketErrorCode()` 供调用方取错误域。
