# os 模块工业真源码调研（阶段①，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树：`/UserData/CodexWorkSpace/Go2cpp` @ `80cd518`（feat/isolated），**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本。
- 读法：未在本地 clone 三库；按官方仓库**公开源码路径 + 稳定函数名**整理（URL 可复核），行号不写死（会随主分支漂移）。
  对照对象：`src/os/proc.cpp`（2532 行）、`src/os/file.cpp`（1565）、`src/os/dir.cpp`（563）、`include/go2cpp/os/**`（≈4.3k 行）。
- 现状基线：`Spawn` 已用 `O_CLOEXEC` 错误管道 + `fork/execve`（`proc.cpp:1072` 建管道、`:1127` fork、`:842` execve）；
  `StatPath` 单路径同步 `stat`（`dir.cpp:539-555`）；**无批量 stat、无信号处理表**（仅 `IgnoreSigPipe`，`proc.hpp:868`）。

## 1. libuv（process.c / fs.c / signal.c）

### 1.1 `src/unix/process.c` —— spawn 全链路

- 调用链：`uv_spawn` → `uv__process_init_stdio` → `uv__process_open_stream` → `uv__process_child_init`
  （fork 后 exec 前依次 `setsid`/`setgid`/`setuid`/`chdir`/`dup2` 0-2/关多余 fd）→ `uv__chld`（SIGCHLD 统一回收）。
- 错误回传：父进程建 `CLOEXEC` 管道；exec 成功内核自动关写端，失败子进程把 errno `write` 回父进程后 `_exit(127)`；
  `uv__process_open_stream` 把父端设非阻塞，避免回调线程被读阻塞。
- **抄什么**：① 错误管道 + CLOEXEC（`os` 已有，`proc.cpp:1072-1127`）；② fork 后只做 async-signal-safe 调用，
  参数/环境在 fork 前装进预分配 plan（`proc.cpp:723` 的 fd≥10 挪移正是同类处理）；③ SIGCHLD 回收用 `waitpid(WNOHANG)` 循环防丢。
- **不抄什么**：`uv_loop_t` 全局耦合、Windows 分支、把 spawn 完成回调挂到事件循环（我们同步 `Wait`）。
- URL：<https://github.com/libuv/libuv/blob/v1.x/src/unix/process.c>

### 1.2 `src/unix/fs.c` —— stat/scandir

- 调用链：`uv_fs_stat` → `uv__fs_stat`（`stat`/`lstat` 结果写 `req->statbuf`）→ 线程池 `uv__fs_work` → `uv__fs_done` 回调；
  `uv_fs_scandir` → `uv__fs_scandir`（`scandir` + 直接复用 `d_type`，条目入 `uv__fs_scandir_next`）。
- 关键事实：**一次 request 只服务一个路径**，批量靠调用方发多次 request 在线程池并发；库本身没有 `StatMany`。
- **抄什么**：① stat 结果随句柄/条目带回，避免上层二次 stat（`SpawnedProcess::stat_snapshot` 已同思路）；② scandir 直接吃
  `d_type`、`DT_UNKNOWN` 才回退（`dir.hpp:108` 已有）；③ 所有 syscall 统一 EINTR 重试。
- **不抄什么**：线程池 + `uv_fs_t` 生命周期（同步 API 不需要，且会引入完成顺序问题）。
- URL：<https://github.com/libuv/libuv/blob/v1.x/src/unix/fs.c>

### 1.3 `src/unix/signal.c` —— 信号安全处理表

- 结构：`uv_signal_t` 句柄表 + 全局 `uv__signal_global_once_init` 建 **self-pipe**；POSIX handler 只做 `write(pipe, 1 字节)`；
  事件循环线程在 `uv__signal_event` 里查表分发、合并同信号重复投递。
- **抄什么**：① handler 内**只 write**（async-signal-safe），其余逻辑回主线程；② 表驱动（sig → 句柄列表），
  不写 per-signal 全局函数；③ 安装/恢复 `sigaction` 时保存旧动作。
- **不抄什么**：把信号表挂进全局 loop 单例；`SIGCHLD` 与子进程管理器耦合（`os` 用 `wait4` 直取）。
- URL：<https://github.com/libuv/libuv/blob/v1.x/src/unix/signal.c>

## 2. Boost.Process v2（`include/boost/process`）

- 关键文件/类型：`v2/process.hpp:process`（子进程句柄 + `wait`/`terminate`）、`v2/spawn.hpp:spawn()`、
  `v2/system.hpp:system()/async_system()`、`v2/environment.hpp:environment`、`v2/stdio.hpp`（`stdio` 三态对象）、
  `v2/process_group.hpp:process_group`；POSIX 落地在 `v2/detail/posix/fork.hpp`（`fork`/`exec`）+ `detail/posix/handles.hpp`。
- **抄什么**：① `process_group` 把「建会话/进程组」显式成对象（对应 `ProcessOptions::new_session`，`proc.hpp:487`）；
  ② `environment` 白名单对象（对应 `env_clear`，`proc.hpp:447`）；③ stdio 用对象表达 inherit/null/pipe/file（对应 `StdioMode`）。
- **不抄什么**：异常错误模型（`os` 统一 `Result<T>/ProcError`，不抛异常）；header-only 深模板（编译期成本高）；
  `async_system` 的协程调度（`os` 由 `Supervisor/Pool` 承担）。
- URL：<https://github.com/boostorg/process/tree/develop/include/boost/process/v2>（`process.hpp`、`spawn.hpp`、`detail/posix/fork.hpp`）

## 3. Rust `std::process`（`std/sys/unix/process`）

- 关键文件/函数：`library/std/src/sys/unix/process/process_unix.rs`：`Command::spawn` → `Command::do_exec`（fork 后 exec）；
  `pre_exec` 闭包在 fork 后、exec 前运行；满足条件（无 `pre_exec`、无新进程组等）时走 `posix_spawn` 快路径。
  配套 `Stdio`（`Inherit`/`Null`/`Piped`）与 `Child::wait`。
- **抄什么**：① **posix_spawn 快路径**：无 pre-exec 钩子时用 `posix_spawn` 避免 fork 的 COW 成本（`os` 目前一律 fork）；
  ② 错误管道 + CLOEXEC（同 libuv）；③ 在 fork 前完成 argv/envp/路径解析与 fd 搬移，fork 后零分配。
- **不抄什么**：panic/abort 错误模型；`cfg(target_os)` 巨网（`os` 用 `ProcessBackend` 注入 + 平台 TU 已够）。
- URL：<https://github.com/rust-lang/rust/blob/1.75.0/library/std/src/sys/unix/process/process_unix.rs>（旧路径，用户指定）；
  当前主线已迁至 `library/std/src/sys/process/unix/unix.rs`。

## 4. 对 os 的结论（输入 ②③④）

- **已有且不落后**：CLOEXEC 错误管道、fork 前 plan/fd 搬移、`ProcessBackend` 可注入、`ProcessOptions` 已是「批量参数」
  （env 列表、rlimits 列表、supplementary_groups、cpu_affinity 一次生效）。
- **真缺口（按架构价值排序）**：① 批量 stat（多路径一次 API、逐路径错误隔离、可选 `fstatat` 相对目录句柄）——
  三库都无对应 API，是 `os` 自身空白；② 信号安全处理表（libuv signal.c 同构，`os` 只有 `IgnoreSigPipe`）；
  ③ `posix_spawn` 快路径（Rust 有，`os` 无）。
- **本轮 ④ 选择**：批量 stat（`StatMany`）——与 `StatPath` 同层、可单测、可与 libuv `uv_fs_stat` 多次调用做 5 维对照；
  信号表与 posix_spawn 记入 ② 差距矩阵，留后续轮次。
