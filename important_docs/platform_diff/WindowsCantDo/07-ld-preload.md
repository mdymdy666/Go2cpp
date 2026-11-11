# 07 · `LD_PRELOAD` 透明拦截

> **决策**：**能力可达、方式不同** —— 异步服务用 IOCP（`go2cpp::network` 显式 API）、socket 属性用 `setsockopt`，
> **只是不透明**：业务/第三方库必须显式调用，不能靠预载库把阻塞调用原地改写。
> **关联**：[Q01](../../platform_diff_P0_questions/Q01-ld-preload.md)、`../10-build-and-linking.md` §2、`../13-equivalence-matrix.md` #55
## 1. 能力是什么（Linux 语义）

- **机制**：`LD_PRELOAD=libgo2cpp_hook.so` → `ld.so` 把预载库插到符号搜索序最前 → 任何模块的**未定义符号**
  在首次调用时绑定到 hook 实现；hook 内 `dlsym(RTLD_NEXT, "read")` 取回原函数。
- **「透明」的三条判据**（缺一条就不叫透明）：① 只对**动态链接且经 PLT** 的调用生效（`-static`、`-Wl,-Bsymbolic`、
  直接 `syscall(2)` 全部绕过）；② hook 在 `read` 返回 `EAGAIN` 时把 fd 注册进 epoll、`Scheduler::Suspend()` 当前 fiber，
  就绪后 resume——**调用方栈帧完全不动**；③ `nanosleep/usleep/clock_nanosleep` 同法换成定时器 park，
  `poll/select` 换成「注册 fd + 挂起」。
- **本质**：不是「异步 IO」，而是**把同步调用的执行流原地改写**；业务方与第三方库（openssl/zlib/curl）
  都无需知道 fiber 存在。
## 2. 为什么 Windows 没有（**透明**这一层）

- PE 的导入在**加载期**一次性解析成 IAT 里的绝对地址（`LoadLibraryW`/`LdrLoadDll`，Win2000+），
  **没有运行期符号解析器**，也没有「按进程设置符号搜索顺序」的开关；`LD_PRELOAD` 依赖的
  「全局符号表 + 先加载者优先」在 PE 里不存在。
- `GetProcAddress`（kernel32，Win2000+）返回**导出表里的地址**，调用方把它存进自己的函数指针；
  IAT hook 只能改目标模块的 `IMAGE_IMPORT_DESCRIPTOR`（静态导入项），**对 `GetProcAddress` 拿到的指针无效**
  ——而本项目自己的动态加载器正是走 `GetProcAddress`（`10-build-and-linking.md` §1）。
- 三类系统级注入都不满足语义：`AppInit_DLLs`（已废弃，只影响加载 user32 的进程）、`SetWindowsHookEx`（只挂消息钩子）、
  `CreateRemoteThread`+`LoadLibraryW`（能注入，但注入后仍要自己解决「怎么替换已解析的地址」）。
- 结论：**不是「难做」，是缺一层机制**——没有「符号」这个可替换对象，只有已被写死的地址。
## 3. 工业库怎么做（版本 + `文件:函数`，均已 read 确认）

| 项目 | 版本 | 它怎么做 | 评价 |
|---|---|---|---|
| **libuv** | 1.53.0 | `src/win/fs.c` 阻塞 fs 投线程池（`POST` 宏 → `uv__work_submit(..., UV__WORK_FAST_IO, ...)`，L82/L86）；同步分支 `ReadFile`（**L906**） | 入口必须显式 `uv_fs_read()`；全树 grep `LD_PRELOAD` **0 命中** |
| **curl** | 8.5.0 | `lib/multi.c:multi_wait`（**L1136**）、`curl_multi_wait`（L1424）；事件循环由**应用**驱动 | 那处 `LD_PRELOAD` 只用于测试套件的 `libhostname.so`，且明写「static library release builds no overriding takes place」——本项目正是静态链接 |
| **CPython** | 3.8.2 | `Python/fileutils.c:_Py_read`（**L1505**）→ `Py_BEGIN_ALLOW_THREADS`（L1525）+ `read(fd, ...)`（L1528） | 只放 GIL，调用仍阻塞在 OS 线程上；「不阻塞事件循环」靠**多线程**，不是 fiber |
| **Boost.Asio** | 1.83 | `libs/asio/include/boost/asio/detail/impl/win_iocp_handle_service.ipp:468 ::ReadFile(impl.handle_, ...)`（overlapped） | 只有显式 `windows::random_access_handle` / `async_*` 才进 IOCP；同步 `read_some` 是另一条路径 |
| **SDL2** | 2.32.4 | `src/file/SDL_rwops.c:830 SDL_RWread` 走 vtable（`rwops->read = windows_file_read`，L623）；`src/misc/unix/SDL_sysurl.c:39 unsetenv("LD_PRELOAD")` | 抽象是**显式对象**（`SDL_RWops*`），调用方必须换类型；它唯一与 `LD_PRELOAD` 的交互是**清除** |
## 4. 本项目的处理（用户最终决策：**能力可达、方式不同**）

1. **不做透明拦截**：`hook::enabled()` 恒 `false`（`src/network/hook_win32_stub.cpp:31`），作为能力位暴露；`cmake/Go2CppModules.cmake:369-401` **已在 Windows 分支建 stub 目标**（P0-1 已修：旧实现外层 Linux 条件 + 内层 `if(WIN32)` 永不成立，stub 从未被编译）。旧描述：
   `go2cpp_hook` 目标在 Windows 上**会建**（stub，所有 op 返回 false）；
2. **异步走 IOCP 显式 API**：`go2cpp::network` 的 `AsyncRead`/`AsyncWrite`/`Socket::wait_ready` 在 Windows 上映射到 IOCP；
   **不透明但可达**——业务改调用签名即可获得同等并发模型；
3. **socket 属性走 `setsockopt`**：`TCP_NODELAY`、`SO_RCVBUF`、`IPV6_V6ONLY` 等本就是显式 API，
   Linux 上可能靠 sysctl 默认值，Windows 上必须显式设置（与 `03-proc-sys.md` 的结论一致）；
4. **业务若依赖透明拦截**（如第三方库直调 `::read`）：返回 `kPlatformUnsupported` +
   `PlatformAbilityError("ld_preload")`，并提示两条出路——包 `BlockingRegion`（承认占线程），或换显式 API；
5. **不提供 IAT hook**（Q01 选项②）：默认关、不承诺、不进构建。9 个工业实现无一尝试透明拦截，
   且即使做也**不等价**（`GetProcAddress` 漏、静态/动态链接行为不同）。
## 5. 上层怎么感知

- 能力位：`go2cpp::network::hook::enabled() == false`（唯一权威判定，README §3 第 2 条要求）；
- 错误码：调用方请求「透明 hook」时返回 `kPlatformUnsupported`，`ability="ld_preload"`；
- 日志：`LOG_ERROR` 一次（含「use go2cpp::network explicit API or BlockingRegion」的指引），不刷屏；
- `GO2CPP_PLATFORM_ABILITY_LOG_ONLY=1`：log 后继续（按普通阻塞线程模型跑），仍打 error；
- 测试口径：`tests-network.md` 的 78 点 SKIP 从「等待迁移」改判为「**已决策：显式 API**」。
## 6. 对用户的影响

- **不是功能丢失，是吞吐与尾延迟降级**：在 Windows 上调 `::read`/`::recv` 的第三方库会**占住整个 OS 线程**，
  GMP 里该 P 被占，只能靠 `allow_worker_oversubscription`（`scheduler.hpp:276-278`）补 M；
- 业务可见：调用签名要改成异步 API；第三方库要么包 `BlockingRegion`（显式声明「这段会阻塞」），要么换实现；
- 「同步写法 + 高并发」这个核心卖点在 Windows 上**依赖业务主动走显式 API**，不再自动成立——
  必须写进移植指南，不能让用户以为「同一份代码行为一样」。
## 7. 验证方式（证明「不透明」是平台事实，不是实现没做）

- **`hook::enabled()`**：Windows `false`、Linux `true`；若 Windows true，说明有人偷偷开了 IAT hook。
- **`go2cpp_hook` 目标**：Windows 上**存在** stub 目标（`cmake/Go2CppModules.cmake:369-401`），但 `enabled()` 恒 false、所有 op 返回 false——判据是「stub 存在 + 符号全 false」，不再是「产物里没有该 lib」。
- **直调 `::read` 的线程占用**：一个 fiber 直调阻塞 `::read`，断言同线程其他 fiber **无法推进**（wall time ≈ 阻塞时长）；
  若其他 fiber 仍推进，说明 hook 生效了（与本判定矛盾）。
- **显式 `AsyncRead`**：同场景下其他 fiber 正常推进，吞吐不随阻塞下降——证明「能力可达、方式不同」成立。
- **`GetProcAddress` 指针**：取 `read`/`recv` 地址比对模块导出表，断言未被替换（无 detour）——防注入的证据。
- **Linux 对照**：`LD_PRELOAD` 下同测试 34 点全过——证明测试本身有效。
