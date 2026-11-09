# Q01 · `LD_PRELOAD` 透明 IO 拦截

> **状态**：已决策（见 `WindowsCantDo/`）｜ **关联**：`platform_diff/10-build-and-linking.md` §2、`13-equivalence-matrix.md` #55、`platform_diff_code/by-module/network.md` §1.3
> **一句话**：Linux 上「业务一行不改，阻塞 `read/write/recv/send/poll/nanosleep` 自动变 fiber park」靠的是**动态链接器的符号插入**；PE 没有这一层，**查过的 9 个工业库没有一个做透明拦截**——它们全部要求业务显式调用自己的异步 API。

## 1. Linux 语义（精确定义）

- **机制**：`LD_PRELOAD=libgo2cpp_hook.so` → `ld.so` 把预载库插到符号搜索序最前 → 任何模块的**未定义符号**在首次调用时绑定到 hook 实现；hook 内 `dlsym(RTLD_NEXT, "read")` 取回原函数。
- **可写成测试的边界**（三条，缺一条就不叫「透明」）：
  1. 只对**动态链接且经 PLT** 的调用生效；`-static`、`-Wl,-Bsymbolic`、直接 `syscall(2)` 全部绕过——`tests/network/test_hook_sleep.cpp` 的 34 点正是按这条判定的；
  2. hook 在 `read` 返回 `EAGAIN` 时把 fd 注册进 epoll、`Scheduler::Suspend()` 当前 fiber，就绪后 resume——**调用方栈帧完全不动**；
  3. `nanosleep/usleep/clock_nanosleep` 同法换成定时器 park，`poll/select` 换成「注册 fd + 挂起」。
- **本质**：这不是「异步 IO」，而是**把同步调用的执行流原地改写**。业务方与第三方库（openssl/zlib/curl）都无需知道 fiber 存在。

## 2. Windows 为什么没有（API 层证据）

- PE 的导入在**加载期**一次性解析成 IAT 里的绝对地址（`LoadLibraryW`/`LdrLoadDll`，Windows 2000+），**没有运行期符号解析器**，也没有「按进程设置符号搜索顺序」的开关；`LD_PRELOAD` 依赖的「全局符号表 + 先加载者优先」在 PE 里不存在。
- `GetProcAddress`（kernel32，Windows 2000+）返回**导出表里的地址**，调用方把它存进自己的函数指针；IAT hook 只能改目标模块的 `IMAGE_IMPORT_DESCRIPTOR`（静态导入项），**对 `GetProcAddress` 拿到的指针无效**——而本项目自己的动态加载器正是走 `GetProcAddress`（`10-build-and-linking.md` §1）。
- 三类系统级注入都不满足语义：`AppInit_DLLs`（已废弃，只影响加载 user32 的进程）、`SetWindowsHookEx`（只挂消息钩子）、`CreateRemoteThread`+`LoadLibraryW`（能注入，但注入后仍要自己解决「怎么替换已解析的地址」）。
- 结论：**不是「难做」，是缺一层机制**——没有「符号」这个可替换对象，只有已被写死的地址。

## 3. 查过的工业实现（9 个，源码均在本机 `/tmp/refsrc/`，逐条 `read` 核对）

| 项目 | 版本 | 它怎么做（文件:函数） | 为什么不能用于本项目 |
|---|---|---|---|
| **libuv** | 1.53.0 | `src/win/fs.c:82` `POST` 宏 → `:86 uv__work_submit(..., UV__WORK_FAST_IO, ...)`；同步分支 `:906 ReadFile` | 阻塞 fs 是**投线程池**，入口必须是显式 `uv_fs_read()`；`src/` 全树 grep `LD_PRELOAD` **0 命中** |
| **curl** | 8.5.0 | `lib/multi.c:1136 multi_wait`、`:1424 curl_multi_wait`；`lib/curl_gethostname.c:43-50` 注释 | 事件循环由**应用**驱动；那处 LD_PRELOAD 只用于**测试套件**的 `libhostname.so`，且明写 "static library release builds no overriding takes place"——本项目正是静态链接 |
| **CPython** | 3.8.2 | `Python/fileutils.c:1505 _Py_read` → `:1524 Py_BEGIN_ALLOW_THREADS` + `:1527 read(fd,...)`；`Modules/posixmodule.c:8792 os_read_impl` 直转 | 只放 GIL，调用仍阻塞在 OS 线程上；「不阻塞事件循环」靠**多线程**，不是 fiber |
| **Boost.Asio** | 1.83（Asio 1.28.2） | `libs/asio/include/boost/asio/detail/impl/win_iocp_handle_service.ipp:468 ::ReadFile(impl.handle_, ...)`（overlapped） | 只有显式 `windows::random_access_handle` / `async_*` 才进 IOCP；同步 `read_some` 是另一条路径 |
| **SDL2** | 2.32.4 | `src/file/SDL_rwops.c:623 rwops->read = windows_file_read`、`:830 SDL_RWread` 走 vtable；`src/misc/unix/SDL_sysurl.c:39 unsetenv("LD_PRELOAD")` | 抽象是**显式对象**（`SDL_RWops*`），调用方必须换类型；它唯一与 LD_PRELOAD 的交互是**清除**（给 Steam/Chrome 让路） |
| **libevent** | 2.1.8 | `bufferevent_sock.c:343 bufferevent_socket_new(base, evutil_socket_t fd, ...)`，Windows 下 `:351` 转 `bufferevent_async_new_` | 异步是显式 `bufferevent` 对象，且**只对 socket / overlapped 句柄**成立；全树 grep `LD_PRELOAD` **0 命中** |
| **SQLite** | 3.8.2 | `src/os_win.c:2392 winRead`（`:2435 osReadFile` 同步 / `:2440` overlapped） | VFS 是显式方法表（xRead/xWrite），换实现要**注册 VFS**，不是拦截 |
| **zlib** | 1.3.2 | `gzread.c:30 read(state->fd, ...)`、`:396 gzread` | 纯同步，连异步 API 都没有——它对「阻塞」不设抽象层 |
| **OpenSSL** | 4.0.3 | `crypto/bio/bss_file.c:57 BIO_new_file`（`:71 openssl_fopen`）；`crypto/` grep `LD_PRELOAD` **0 命中** | BIO 是显式抽象，调用方必须持有 `BIO*` |

> **统计结论**：9 个项目里至少 5 个（libuv/curl/boost/libevent/SQLite）把「异步」做成了工程化 API，**0 个**做「透明进程级拦截」。这不是能力问题，是**没有先例的工程路径**。

## 4. 尝试过的替代方案（以及为什么不够）

| 方案 | 能做到什么 | 缺什么 | 结论 |
|---|---|---|---|
| IAT hook（Detours 4.x `DetourAttach` / MinHook 1.3.3 `MH_CreateHook`；均为第三方库，`/tmp/refsrc` 未收录、未逐字核实） | 改目标模块的静态导入项 | 不改 `GetProcAddress` 指针；要每进程注入；杀软/CFG 会拦 | 只能覆盖一部分，且**语义不等价** |
| inline hook（改函数头） | 覆盖所有经该入口的调用 | 直接 syscall 绕过；与代码完整性校验/热补丁冲突 | 更脆，同上 |
| 全局 `operator new` / CRT 替换 | 只覆盖 CRT 层 | 覆盖不到第三方库内部的 `read` | 覆盖面不足 |
| 只给本项目自己的 fd 做 park | `go2cpp::network` 内部能 park | 第三方库仍阻塞整个线程 | 就是选项 ① |

## 5. 产品影响

- **Linux**：`src/network/hook.cpp`（约 2979 行、53 个拦截点）；`test_hook_sleep.cpp` 34 点靠它；`tests/relay` 20 点靠 `libgo2cpp_relay_fake_clock.so` 注入。
- **Windows**：`src/network/hook_win32_stub.cpp` 的 `enabled()` 恒 false；`cmake/Go2CppModules.cmake:355` 的内层 `if(WIN32)` 不可达，`go2cpp_hook` 目标根本不创建；`tests-network.md` 判 78 点 SKIP。
- **用户可见**：在 Windows 上调 `::read`/`::recv` 的第三方库会**占住整个 OS 线程**，GMP 里该 P 被占，只能靠 `allow_worker_oversubscription`（`scheduler.hpp:276-278`）补 M。不是功能丢失，是**吞吐与尾延迟**降级。

## 6. 需要决策的点（给选项，不要只问「怎么办」）

| 选项 | 代价 | 影响面 |
|---|---|---|
| **① 业务强制走 `go2cpp::network` 显式 API**（`AsyncRead`/`AsyncWrite`/`Socket::wait_ready`），Windows 不提供 hook | 业务/示例要改调用签名；第三方库阻塞调用需包 `BlockingRegion` 声明 | 53 个拦截点作废；78 点测试 SKIP 变**永久**；行为可预测、零注入风险 |
| **② 可选 IAT hook（仅静态链接、可关闭）** | 每进程注入、杀软误报、`GetProcAddress` 仍漏、维护两套路径 | 补回一部分「第三方库零改动」，但**不等价**；须新增能力位与开关 |
| **③ 不做 fiber 化（Windows 用普通阻塞线程模型）** | 并发模型分叉，调度器在 Windows 退化 | 简单，但「同步写法 + 高并发」这个核心卖点在 Windows 消失 |

## 7. 推荐

**选 ①，② 只作「不承诺」的可选兼容层**（默认关，`GO2CPP_WIN32_IAT_HOOK=1` 才开）。

理由：① 9 个工业实现无一尝试透明拦截（§3），说明这不是本项目工程量问题，而是平台没有这层机制；② 即使做也**不等价**（`GetProcAddress` 漏、静态/动态链接行为不同），却要把「杀软兼容 + 注入稳定性」变成长期负担；③ ① 的前提已具备——`include/go2cpp/network/hook.hpp:344` 已记录「绕过 hook 直调原函数」的路径，`scheduler.hpp:276-278` 已有 `BlockingRegion` 声明机制，业务改造成本可控。

**落地要求**：`hook::enabled()` 保持 `false` 并作为**能力位**暴露（README §3 第 2 条，禁止静默降级）；`tests-network.md` 的 78 点 SKIP 改判为「已决策：显式 API」，而不是「等待迁移」。

**用户最终决策（2026-11-10）**：**能力可达、方式不同**——异步服务用 IOCP（`go2cpp::network` 显式 API）、socket 属性用 `setsockopt`，**只是不透明**；业务须走 `go2cpp::network` 显式 API，不接受 IAT hook（默认关、不承诺）。详见 [`WindowsCantDo/07-ld-preload.md`](../platform_diff/WindowsCantDo/07-ld-preload.md)。
