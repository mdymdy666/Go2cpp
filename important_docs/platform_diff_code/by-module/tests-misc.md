# tests/misc：其余 tests 子模块（26 个模块 / 79 文件 / 373 点）

> **定位**：`platform_diff_code/README.md` §2 的 **L2 测试代码**覆盖目标——「覆盖引用平台 API 的测试 + 说明为何不需要迁移」。
>
> **本文件覆盖 `INVENTORY.md`「按模块统计」里状态为 `TODO` 的 `tests/*` 子模块的全部 26 个**
> （`tests/storage` … `tests/media`）。**明确排除**：`tests/bento`(297)、`tests/os`(185) 由其他文档负责；
> `tests/concurrency`(187)、`tests/network`(204) 已是 `DONE`。
>
> **计数口径**：点数一律取 `INVENTORY.md` 的「按模块统计」值，**不重算**；四档点数之和逐模块对账（§5）。

---

## 0. 为什么这 26 个模块要单独成文

| 特征 | 后果 |
|---|---|
| 文件多（26 模块 / 79 文件）但单模块点数少（2–58） | 逐点写四件齐会产出 373 段，**信噪比极低**——多数点只是 `#include <unistd.h>` 的 `sleep`/`getpid` |
| **8 个模块的测试侧已经写了 `_WIN32` 分支** | 这些点是「已落地的等价」，只需**核实 + 指出残留差异**，不需要新方案 |
| 4 个重点模块（storage/rd_net/bench/relay）承载真正的平台难点 | 这 4 个给**完整四件齐**（§3.1–§3.4） |
| 其余 22 个小模块 | 给**模块级判定 + 1 个代表点四件齐**，按模块归并 |

**先给结论**：373 点里 **70 点（18.8%）已等价**、**243 点（65.1%）近似等价（有具体改法）**、
**53 点（14.2%）必须 SKIP**、**7 点（1.9%）纯逻辑不需迁移**。SKIP 只集中在 **7 个文件**（§4），
根因只有三个：Linux `/proc` 计量面、`LD_PRELOAD` 动态链接器注入、Unix 专有信号。

---

## 1. 判定总则（本文件执行口径）

| 判定 | 本文件的落地标准 | 反例（不算） |
|---|---|---|
| `等价` | 该点测的 API 在 Windows 已有**已合入的分支**，且**断言条数/内容不变**；只需复核 | 「能编译就算等价」 |
| `近似等价` | 给出**具体改法**（改哪个函数、换成哪个 Win32/开源库函数、哪条断言要放宽） | 「封装一层即可」 |
| `测试不迁移（SKIP）` | **四要素**：① 测什么能力 ② 为什么 Windows 没有 ③ SKIP 条件（构建/CTest 层怎么挡） ④ 替代测试建议 | 「Windows 不支持」 |
| `不需迁移` | 说明为什么是**纯逻辑**（不触达任何平台 API） | 「很简单所以不用」 |

**补充口径（本文件特有）**：`tests/bench` 下 6 个程序是**基准/工具程序**（README §7 的「工具不迁移」），
在 L2 四档里落到 `测试不迁移（SKIP）`——它们的「替代测试建议」就是 **Windows 重测方案**。

---

## 2. 总表（26 模块 / 79 文件 / 373 点）

| # | 模块 | 文件 | 点 | 等价 | 近似等价 | SKIP | 不需迁移 | 一句判定理由 |
|---:|---|---:|---:|---:|---:|---:|---:|---|
| 3.1 | `tests/storage` | 10 | 58 | 0 | 58 | 0 | 0 | 全部未做 Windows：`mkdtemp("/tmp")` 编译期就死；崩溃恢复要 `fork`+`kill -9` |
| 3.2 | `tests/rd_net` | 3 | 48 | 0 | 48 | 0 | 0 | 已写 `tsock` 平台层（select/句柄/WorkingSet），3 处语义差要收口 |
| 3.3 | `tests/bench` | 7 | 37 | 0 | 6 | 30 | 1 | 6 个程序读 `/proc` 计量，Windows 无等价计量面 → 工具 N/A |
| 3.4 | `tests/relay` | 3 | 31 | 0 | 11 | 20 | 0 | `LD_PRELOAD` 垫片（20 点）无 Windows 机制；`splice` 场景已 `__linux__` 门控 |
| 3.5 | `tests/bufio` | 4 | 26 | 6 | 20 | 0 | 0 | 4 文件全有 `_WIN32` 分支；真实 socket 两文件涉及 `writev` |
| 3.6 | `tests/debug` | 8 | 23 | 8 | 15 | 0 | 0 | dump 主体跨平台；`test_debug_dump`/`test_diagnostic` 走 AF_UNIX |
| 3.7 | `tests/distributed` | 4 | 21 | 3 | 18 | 0 | 0 | `fork + execv("/proc/self/exe")` + 共享内存 → `CreateProcessW` + `CreateFileMappingW` |
| 3.8 | `tests/replay` | 7 | 19 | 3 | 16 | 0 | 0 | 4 文件用 `pipe(2)` + `/proc/self/status`，其余只 `unistd.h` |
| 3.9 | `tests/p2p` | 2 | 17 | 6 | 11 | 0 | 0 | 跨进程打洞要 `fork`+`readlink("/proc/self/exe")` |
| 3.10 | `tests/config` | 4 | 16 | 15 | 1 | 0 | 0 | 4 文件全部已有 `_WIN32`；`test_config_watch` 的 inotify 语义只到目录级 → 近似 |
| 3.11 | `tests/app` | 3 | 11 | 3 | 8 | 0 | 0 | `test_gateway` 无条件 POSIX 头；其余 3 点已可移植 |
| 3.12 | `tests/compress` | 1 | 8 | 8 | 0 | 0 | 0 | 支撑层已有 `_WIN32`（含 `sys/wait.h` 门控） |
| 3.13 | `tests/go_api` | 1 | 8 | 0 | 5 | 3 | 0 | `kill(2)` 跨进程发信号；SIGUSR1/2 在 Windows 根本不存在 |
| 3.14 | `tests/error` | 3 | 7 | 1 | 6 | 0 | 0 | `syscall(SYS_gettid)` → `GetCurrentThreadId()` |
| 3.15 | `tests/json` | 1 | 7 | 0 | 7 | 0 | 0 | 仅峰值 RSS 断言用 `getrusage` |
| 3.16 | `tests/container` | 2 | 6 | 0 | 0 | 0 | 6 | 纯算法对照（`std::priority_queue`/`std::list`/`std::multiset`） |
| 3.17 | `tests/rpc` | 2 | 6 | 1 | 5 | 0 | 0 | `socketpair(AF_UNIX)` → 回环 TCP |
| 3.18 | `tests/logging` | 2 | 4 | 4 | 0 | 0 | 0 | 已 `_WIN32`（`_mktemp_s`+`_mkdir`） |
| 3.19 | `tests/path` | 1 | 4 | 4 | 0 | 0 | 0 | 已 `_WIN32`（`_getpid`+`create_symlink` 分支） |
| 3.20 | `tests/scenarios` | 4 | 4 | 0 | 4 | 0 | 0 | 4 个场景都靠 Unix socket 路径 `/tmp/*.sock` 驱动 |
| 3.21 | `tests/encoding` | 1 | 2 | 2 | 0 | 0 | 0 | 已 `_WIN32`（`_getpid`） |
| 3.22 | `tests/windows` | 1 | 2 | 2 | 0 | 0 | 0 | 本身就是 MinGW 13.1 冒烟测试 |
| 3.23 | `tests/frame` | 1 | 2 | 2 | 0 | 0 | 0 | `/proc/self/status` 已在 `#if defined(__linux__)` 内 |
| 3.24 | `tests/math` | 1 | 2 | 0 | 2 | 0 | 0 | 读 `/proc/cpuinfo` 拿 CPU 型号 |
| 3.25 | `tests/hash` | 1 | 2 | 2 | 0 | 0 | 0 | 已 `_WIN32`（`_getpid`） |
| 3.26 | `tests/media` | 2 | 2 | 0 | 2 | 0 | 0 | `sys/wait.h` 冗余 + PulseAudio/dlopen 能力面 |
| — | **合计** | **79** | **373** | **70** | **243** | **53** | **7** | — |

---

## 3. 逐模块分析

### 3.1 `tests/storage`（10 文件 / 58 点）— **重点模块**

**统计行**：`等价 0` ｜ `近似等价 58` ｜ `SKIP 0` ｜ `不需迁移 0`

**判定理由**：整个模块**没有任何 `_WIN32` 分支**（`grep` 全目录 0 命中），10 个文件全部用
`mkdtemp("/tmp/…")`，在 Windows 上**编译期就失败**（`<unistd.h>`、`<sys/wait.h>` 不存在）。
能力本身（KV 持久化、WAL 重放、崩溃恢复）是**必须测**的核心语义，Windows 有完整替代路径，
所以整体判 `近似等价`，不给 SKIP。改法集中在 **3 个替身**：临时目录、子进程、刷盘。

| 替身 | Linux 现状 | Windows 替代 | 参考实现 |
|---|---|---|---|
| 临时目录 | `mkdtemp("/tmp/x_XXXXXX")` | `GetTempPathW` + `GetTempFileNameW`（或 `std::filesystem::temp_directory_path()` + 随机后缀 + `CreateDirectoryW`） | SQLite **3.8.2** `os_win.c:winGetTempname`；CPython **3.12** `Modules/posixmodule.c:os_mkdtemp`（Windows 分支走 `_wmktemp_s`+`_wmkdir`） |
| 崩溃子进程 | `fork()` + 子进程 `_exit()` / 父进程 `waitpid` | `CreateProcessW(GetModuleFileNameW(), "--crash-child=<dir>")` + `WaitForSingleObject` + `GetExitCodeProcess` | libuv **1.53.0** `src/win/process.c:uv_spawn` |
| 强杀进程 | `kill -9` | `TerminateProcess(hProcess, 1)`（同样不给清理机会） | libuv **1.53.0** `src/win/process.c:uv_process_kill`（SIGKILL/SIGTERM/SIGINT 全走 `TerminateProcess`） |
| 刷盘 | `fsync`/`fdatasync` | `FlushFileBuffers(handle)` | SQLite **3.8.2** `os_win.c:winSync` |

**分布细节**（按文件）：

| 文件 | 点 | 档 | 关键改动 |
|---|---:|---|---|
| `kv_recovery_test.cpp` | 15 | 近似 | 4× `fork()`（:70/:115/:165/:225）+ `mkdtemp`（:36-41）→ 子进程模式 |
| `storage_audit_test.cpp` | 15 | 近似 | 5× `fork()`（:53/:150/:247/:321/:398）+ `WriteThenAbort`（:51-66）+ 只读目录（→ 用同名文件占位，或 `SetNamedSecurityInfoW` 撤 `FILE_WRITE_DATA`） |
| `test_leveldb_kv.cpp` | 10 | 近似 | 2× `fork()`（:618/:874）+ `mkdtemp`（:71-72） |
| `queue_test.cpp` | 5 | 近似 | 1× `fork()`（:420）+ `mkdtemp`（:53-54） |
| `kv_bench.cpp` | 4 | 近似 | 硬编码 `/tmp/go2cpp_kv_fsync.tmp`（:123）与 4 处 `/tmp/…`（:464-468）→ 临时目录函数；`ext4` 标签改名 |
| `features_bench.cpp` | 3 | 近似 | `mkdtemp`（:93-94） |
| `kv_concurrent_test.cpp` | 2 | 近似 | `mkdtemp`（:37-38） |
| `kv_test.cpp` | 2 | 近似 | `mkdtemp`（:36-37） |
| `watch_test.cpp` | 1 | 近似 | `mkdtemp`（:49-50） |
| `memcache_test.cpp` | 1 | 近似 | `mkdtemp`（:48-49） |

**代表点 A：崩溃恢复的 `fork + _exit`（15 点里最硬的 4 处）**

**原代码**（`tests/storage/storage_audit_test.cpp:51-66`，Linux 分支）
```cpp
void WriteThenAbort(const std::string& dir, const char* value) {
  const pid_t pid = ::fork();                       // 子进程继承已打开的 WAL fd
  if (pid == 0) {
    Options opt; opt.sync_writes = true;
    auto db = KV::Open(dir, opt);
    if (!db || !db->Put("k", value)) ::_exit(2);
    ::_exit(0);                                     // 不跑析构，模拟崩溃
  }
  int status = 0;
  ::waitpid(pid, &status, 0);                       // WIFEXITED / WEXITSTATUS
  CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}
```

**开源库等价实现**：libuv **1.53.0** `src/win/process.c:uv_spawn`（`CreateProcessW`）与
`uv_process_kill`（`TerminateProcess`）；退出码回收用 `uv_exit_cb`（内部 `GetExitCodeProcess`）。
**等价性**：`近似等价`——
- 同：子进程是**全新地址空间**，父进程的 WAL 写缓冲不会被复制过去（这正是测试要的「崩溃后只剩 WAL 文件」）；
- 异：`fork` 的子进程**继承父进程已打开的 fd**，`CreateProcessW` 不继承（除非 `bInheritHandles=TRUE` 且句柄可继承）。
  但本测试的子进程自己 `KV::Open(dir)`，**不依赖继承**，故差异不影响断言；
- 异：`_exit(0)` 后的 `WEXITSTATUS` 语义 → `GetExitCodeProcess` 的 `DWORD`，`CHECK` 要改成比较 `== 0`；
- 异：`fork` 零成本，`CreateProcessW` 约 5–20 ms，15 点里 4 次创建 × 几十次循环会显著变慢 → 需要把
  「子进程二进制」做成同一可执行文件的 `--crash-child` 子命令（避免依赖外部 exe）；
- **口径**：这里是**用法级近似**（用 `CreateProcessW` 复刻测试要的「新地址空间 + 崩溃后回收退出码」），
  **不等于 API 等价**——`fork(2)` 的「复制地址空间 + 返回两次」在 Windows 上没有 API 级等价物
  （`os.md` §1.4 按 API 级判**不可能**）。**用法级近似 ≠ API 等价**。

**迁移方案**：
1. `main(int argc, char** argv)` 增加 `--crash-child=<dir>,<value>` 分支：走 `KV::Open`→`Put`→`_exit(0)`，
   **在 `main()` 最前面**（早于任何 `KV` 全局初始化），保证「崩溃点」与 Linux 版一致；
2. 父进程用 `CreateProcessW(NULL, cmdline, …)` 拉起自身，`GetModuleFileNameW` 取路径；
3. `WaitForSingleObject(hChild, INFINITE)` + `GetExitCodeProcess` 替代 `waitpid`；
4. `WIFEXITED(status)&&WEXITSTATUS(status)==0` → `exit_code == 0`；
5. 「只读目录」场景（`storage_audit_test.cpp` 第 3 项）用 `SetNamedSecurityInfoW` 撤 `FILE_WRITE_DATA`，
   或更简单：**把目录替换成一个同名文件**（`CreateFileW(dir)` 占位），`KV::Open` 必然失败——断言等价且零 ACL 依赖。

**代表点 B：`mkdtemp("/tmp/…")`（10 个文件全覆盖，58 点全中）**

**原代码**（`tests/storage/kv_test.cpp:34-39`）
```cpp
std::string TempDir(const char* tag) {
  char tmpl[256];
  std::snprintf(tmpl, sizeof(tmpl), "/tmp/go2cpp_kv_%s_XXXXXX", tag);
  char* dir = ::mkdtemp(tmpl);       // POSIX：原地替换 XXXXXX，建 0700 目录
  return dir != nullptr ? std::string(dir) : std::string();
}
```

**开源库等价实现**：SQLite **3.8.2** `os_win.c:winGetTempname`（`GetTempPathW` + `GetTempFileNameW` + `CreateDirectoryW`）；
CPython **3.12** `Modules/posixmodule.c:os_mkdtemp`（Windows 分支：`_wmktemp_s` 出唯一名 → `_wmkdir`）。
**等价性**：`近似等价`——`mkdtemp` 保证 **0700 私有目录**且**原子创建**；`GetTempFileNameW` 只保证唯一名，
目录创建与权限要自己补（Windows 下继承父目录 ACL，默认已比 0700 宽松）。对 storage 测试无影响
（测试不校验目录权限），但**要显式 `CreateDirectoryW` 后再用**，否则 `GetTempFileNameW` 会建出一个 0 字节文件。
**迁移方案**：
```cpp
std::wstring TempDir(const wchar_t* tag) {
  wchar_t base[MAX_PATH]{};
  ::GetTempPathW(MAX_PATH, base);                       // 以 '\' 结尾
  wchar_t name[MAX_PATH]{};
  ::GetTempFileNameW(base, L"g2c", 0, name);            // 返回 ...\g2cXXXX.tmp（文件已建）
  ::DeleteFileW(name);                                   // 改成目录
  ::CreateDirectoryW(name, nullptr);
  return name;
}
```
（若允许 C++17：`std::filesystem::temp_directory_path() / 随机后缀` + `create_directory` 更短，
但 `create_directory` 不保证原子，多进程并发时有极小碰撞窗口——storage 测试单进程，可接受。）
**分层建议**：把这 10 个文件里重复了 10 遍的 `TempDir` 抽到 `tests/storage/test_temp_dir.hpp`（一处实现、两平台分支），
否则改 10 次必然有 1 次漏（现在就是复制粘贴了 10 份）。

---

### 3.2 `tests/rd_net`（3 文件 / 48 点）— **重点模块**

**统计行**：`等价 0` ｜ `近似等价 48` ｜ `SKIP 0` ｜ `不需迁移 0`

**判定理由**：`test_socket.cpp`(34) 与 `test_event_loop.cpp`(13) **已经把全部平台差异收口到 `tsock` 命名空间**
（文件头 :9-18 明说「断言条数与 POSIX 分支完全一致：平台层只替换系统调用，不动任何 CHECK_*」），
所以能力已迁移、只差 **3 处语义收口**；`test_reliability.cpp`(1) 的 `/proc/self/status` **没有门控**，需要补。
整体判 `近似等价`（**不是等价**：`select` 判定、`SO_REUSEADDR`、`WorkingSetSize` 三处口径有实测差异）。

**3 处语义差（必须收口）**：

| # | 位置 | Linux | Windows 现状 | 差在哪 |
|---|---|---|---|---|
| 1 | `test_socket.cpp:220-253` `WaitReadable` | `poll(POLLIN)` | `select(0, &read_set, …)` | `select` 的 `fd_set` 是**数组**（默认 `FD_SETSIZE=64`）且**返回后集合被改写**；`poll` 是位掩码。单 fd 无碍，但将来加多 fd 会静默截断 |
| 2 | `test_socket.cpp:376`、`:1078` `SetOpt(…, SO_REUSEADDR, …)` | 允许 `TIME_WAIT` 复用 | 同样调用 | **Windows 的 `SO_REUSEADDR` 是「允许劫持」不是「允许复用」**：另一个进程可绑同一端口，测试会偶发「bind 成功但连到别人」 |
| 3 | `test_socket.cpp:327-354` `ProcessRssKb` | `/proc/self/status` 的 `VmRSS` | `GetProcessMemoryInfo().WorkingSetSize` | `WorkingSetSize` 含**共享页**；两者 `trim` 时机不同 → 断言要保留余量（现有断言是「前后不变」比较，可接受） |

**分布细节**：

| 文件 | 点 | 档 | 关键改动 |
|---|---:|---|---|
| `test_socket.cpp` | 34 | 近似 | 19 个 `_WIN32` 分支（:103/:123/:132/:141/:156/:183/:194/:204/:213/:224/:262/:283/:292/:304/:329/:564/:1618…）；3 处语义差见上 |
| `test_event_loop.cpp` | 13 | 近似 | 6 个 `_WIN32` 分支（:7/:80/:247/:301/:362/:425/:565）+ 同款 RSS/句柄口径 |
| `test_reliability.cpp` | 1 | 近似 | :290 `std::ifstream in("/proc/self/status")` **无 `#if`**，Windows 上读到空文件 → `rss_kb` 静默为 0 |

**代表点 A：`poll(POLLIN)` → `select` 的「可读」判定（用户点名项）**

**原代码**（`tests/rd_net/test_socket.cpp:220-253`）
```cpp
inline int WaitReadable(Handle fd, int timeout_ms) {
#if defined(_WIN32)
    for (;;) {
        fd_set read_set; FD_ZERO(&read_set); FD_SET(Native(fd), &read_set);
        timeval timeout{}; timeout.tv_sec = timeout_ms / 1000;
        timeout.tv_usec = static_cast<long>((timeout_ms % 1000) * 1000);
        const int rc = ::select(0, &read_set, nullptr, nullptr, &timeout);   // nfds 被忽略
        if (rc < 0 && IsInterrupted(LastError())) continue;
        return rc;
    }
#else
    pollfd pfd{}; pfd.fd = Native(fd); pfd.events = POLLIN;
    for (;;) {
        const int rc = ::poll(&pfd, 1, timeout_ms);
        if (rc > 0) return rc;
        if (rc < 0 && IsInterrupted(LastError())) continue;
        return rc;
    }
#endif
}
```

**开源库等价实现**：curl **8.5.0** `lib/select.c:Curl_select`——curl 在 Windows 侧把 `poll` 语义统一到
`select`，并自己维护「fd 集合 → 索引」的映射；配合 `lib/select.h` 的 `Curl_pselect` 包装。
**等价性**：`近似等价`——
- 同：`select` 的「可读」对 TCP 来说就是 `poll(POLLIN)`（有数据 / 对端 FIN）；
- 异 1：**`select` 无法表达 `POLLERR`/`POLLHUP` 单独置位**——它们会被塞进 `read`/`write`/`except` 三个集合；
  本测试只判 `rc > 0`，不受影响；
- 异 2：`fd_set` 上限 `FD_SETSIZE`（winsock2.h 默认 64）。curl 8.5.0 为此在 `lib/select.c` 里
  **自己建 fd 数组再逐个 FD_SET**（`Curl_socket_check`），而不是直接塞进 `fd_set`；
- 异 3：Windows `select` 的 `timeout` 参数在**返回后值被改写**（与 Linux 相同），但 Windows 上**精度更差**
  （受 `timeBeginPeriod` 影响，默认 ~15.6 ms）→ 若断言「100 ms 超时误差 < 20 ms」会偶发失败，需放宽到 50 ms。

**迁移方案**（当前写法已可用，收口 3 条）：
1. 保留 `select` 分支，但**把 `timeout_ms` ≤ 0 的语义单独处理**（Windows 上 `timeval{0,0}` 是「轮询一次」，
   Linux `poll(…, 0)` 也是轮询一次——已一致，无需改）；
2. 若将来 fd 数 > 64，改用 **WSAPoll**（Vista+，`ws2tcpip.h`）——但**不要用它判非阻塞 connect**：
   `WSAPoll` 对失败连接会把 `POLLIN|POLLHUP` 一起置位（微软已知 bug），这正是本文件 :12 注释选择 `select` 的原因；
3. 断言里出现「超时精度」的地方统一加 `kTimerSlackMs = 50`（对齐 `timeBeginPeriod(1)` 的实际情况）。

**代表点 B：`SO_REUSEADDR` 在 listener 上（34 点里最危险的一处）**

**原代码**（`tests/rd_net/test_socket.cpp:369-395`，`:1078` 同款）
```cpp
tsock::Handle MakeListener(std::uint16_t* port_out) {
    const tsock::Handle fd = tsock::TcpSocket();
    const int one = 1;
    tsock::SetOpt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));   // ← :376
    sockaddr_in addr{}; addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;                                                 // 端口由内核分配
    if (tsock::Bind(fd, addr) != 0) { … }
```

**开源库等价实现**：libuv **1.53.0** `src/win/tcp.c:uv__tcp_bind`——Windows 分支**不设 `SO_REUSEADDR`**，
在未要求 `UV_TCP_REUSEPORT` 时设 **`SO_EXCLUSIVEADDRUSE`**（独占绑定，防端口劫持）。
**等价性**：`近似等价`——
- Linux `SO_REUSEADDR` 的作用是「允许绑 `TIME_WAIT` 的端口」；Windows **没有**这个概念
  （Windows 的 `TIME_WAIT` 默认不阻塞新绑定，除非 `SO_EXCLUSIVEADDRUSE` 曾用过）；
- Windows 的 `SO_REUSEADDR` 允许**另一个进程**绑同一 `ip:port`，且后绑者可能抢走连接 →
  这不是「复用」而是「劫持」。测试里 `sin_port = 0` 本来就不需要复用，**这个调用是纯负担 + 风险**。
**迁移方案**：
```cpp
#if defined(_WIN32)
    // Windows 上 sin_port=0 由内核分配，无需复用；显式独占，防同机测试互相抢端口
    tsock::SetOpt(fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, &one, sizeof(one));   // :376
#else
    tsock::SetOpt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#endif
```
`SO_EXCLUSIVEADDRUSE` 必须**在 `bind` 之前**设置，且与 `SO_REUSEADDR` 互斥（同时设会 `WSAEINVAL`）——
`:376` 与 `:1078` 两处都要改；改完这 34 点里的「端口冲突偶发失败」一并消失。

---

### 3.3 `tests/bench`（7 文件 / 37 点）— **重点模块**

**统计行**：`等价 0` ｜ `近似等价 6` ｜ `SKIP 30` ｜ `不需迁移 1`

**判定理由**：**6 个基准程序是「工具」不是「验收测试」**，它们的输出是 `/proc` 计量面
（`VmRSS`/`VmSize`/`VmData`/`VmHWM`/`smaps_rollup` 的 `Pss`/`Anonymous`/`loadavg`），
**Windows 没有对应计量面**：`GetProcessMemoryInfo` 只给 `WorkingSetSize`/`PeakWorkingSetSize`/`PagefileUsage`，
没有 `Pss`（共享页归属）、没有 `VmSize`（地址空间预留）、没有 `loadavg`。所以这些程序**不迁移**，
按 README §7 的「工具不迁移」处理，落到 L2 四档的 `测试不迁移（SKIP）`，**替代建议 = Windows 重测方案**。

| 文件 | 点 | 档 | 依据 |
|---|---:|---|---|
| `fiber_vs_thread_memory.cpp` | 18 | **SKIP** | `/proc/self/status`(:98)、`/proc/self/smaps_rollup`(:122)、`getrusage`(:144)、`pthread_attr_setstacksize`(:282) |
| `persistence_bench.cpp` | 8 | **SKIP** | `clock_gettime(CLOCK_MONOTONIC_RAW)`(:60)、`VmRSS`(:75)、`/proc/loadavg`(:89)、`fdatasync` |
| `perf_uncovered/bench_hook.cpp` | 4 | 近似 | 只 `#include <unistd.h>`(:14)，无实质平台语义 |
| `debug_overhead.cpp` | 3 | **SKIP** | `VmRSS`/`VmHWM`(:92-97) 是核心指标 |
| `channel_thread_mixed_retry.cpp` | 2 | 近似 | 只 `#include <unistd.h>`(:57) |
| `concurrency_baseline.cpp` | 1 | **SKIP** | `VmRSS`/`VmHWM`(:109-111) |
| `ops_bench.cpp` | 1 | **不需迁移** | 单线程纯 ops 计时，无平台调用（:8 只是注释里的 `-pthread`） |

> **已决策（见 `Q03`）**：该基准的 loadavg 指标在 Windows 上整段删掉；`VmRSS` 用 `GetProcessMemoryInfo` 替代，`CLOCK_MONOTONIC_RAW` 无对应（见 13 #24）。

**SKIP 四要素（以 `fiber_vs_thread_memory.cpp` 为族代表，30 点共用）**：

1. **测什么能力**：量化「fiber 栈 vs OS 线程」的**三种内存视角**——物理驻留（`VmRSS`/`Pss`）、
   地址空间（`VmSize`/`VmData`）、可创建数量；并区分「已触页」与「仅预留」。这是 fiber 存量的核心论据。
2. **为什么 Windows 没有**：
   - `Pss`（按共享页比例分摊）**无 Win32 API**；`QueryWorkingSetEx` 能拿到每页的 `Shared`/`ShareCount`，
     但要**自己实现 Pss 分摊算法**，且其结果与 Linux Pss 的**分摊粒度不同**（Windows 页粒度 vs Linux 映射粒度）；
   - `VmSize`（`VirtualSize`）可由 `GetProcessMemoryInfo().PagefileUsage` 近似，但 `PagefileUsage` 混入
     提交页语义，与「地址空间预留」**不是同一个量**（fiber 的 8 MiB 预留根本不计入 `PagefileUsage`）→
     **正好把本基准要证明的东西测没了**；

> **已决策（见 `Q03`）**：`tests/bench` 的 `/proc/loadavg` 门禁在 Windows 上删除（`nullopt`），改用 CPU 利用率；`cut -f1 /proc/loadavg` 这类 shell 片段必须显式报错，不能静默输出空。
   - `loadavg` 无等价（`GetSystemTimes` 只能算 CPU 利用率，不能算 runnable 队列长度）。
3. **SKIP 条件**：`tests/bench/CMakeLists.txt` 里对该 target 加 `if(NOT WIN32)`；`run_memory_bench.sh`
   在 Windows 上不存在（`.sh` 网关）。CI 的 Windows job **不注册**这 6 个 target，且**在
   `tests/bench/README.md` 显式写明「Windows 无对应计量面」**，不允许静默跳过（当前 `run_*.sh` 里
   `cut -f1 /proc/loadavg` 在 Windows 会静默输出空 → 必须改成显式报错）。
4. **替代测试建议（Windows 重测方案）**：
   - **fiber vs 线程的内存对比**改用两段式：
     (a) `GetProcessMemoryInfo` 的 `WorkingSetSize` + `PeakWorkingSetSize` 做「前后差值」——只保留
         「fiber 栈触页 N 页后 RSS 增加 ≈ N×4 KiB」这一条**单值断言**，删掉 Pss/VmSize 三视角；
     (b) 用 **Job Object 的 `JOBOBJECT_EXTENDED_LIMIT_INFORMATION.ProcessMemoryLimit`** 做「能创建多少个」
         的容量测试——这是 Windows 上唯一**可靠**的「地址空间/提交量」上限口径（fiber 预留会消耗提交额度）；
     (c) 若要保留 Pss 口径：用 **VMMap（Sysinternals）** 的 CLI 导出 CSV 后解析，标为「外部工具口径」，
         不进 ctest 断言。
   - **持久化基准**改用：(a) 延迟用 `QueryPerformanceCounter`（`steady_clock` 在 MSVC 已映射到 QPC，
     直接复用）；(b) `fsync` 换成 `FlushFileBuffers` 并**单独计时**（这是唯一有意义的对比项）；
     (c) `VmRSS`→`WorkingSetSize`、`VmHWM`→`PeakWorkingSetSize`；(d) `loadavg` 直接删掉，
     改为记录 `GetSystemTimes` 的空闲率并要求 >50% 才采信。
   - **调试开销基准**：保留「耗时」维度（`steady_clock` 完全可移植），删掉 RSS 维度；
     若必须保留，用 `PeakWorkingSetSize` 并注明「含共享页，绝对值不可与 Linux 对齐」。

**代表点：`ReadStatus` 的三视角采样（18 点里最有信息量的一段）**

**原代码**（`tests/bench/fiber_vs_thread_memory.cpp:96-113`、`:121-136`、`:138-148`）
```cpp
void ReadStatus(Sample& s) {                       // VmRSS / VmSize / VmData / VmHWM / Threads
    std::ifstream f("/proc/self/status");
    … if (line.rfind("VmRSS:", 0) == 0) s.rss_kb = ParseNumber(line);
      else if (line.rfind("VmSize:", 0) == 0) s.vsize_kb = ParseNumber(line);
      else if (line.rfind("VmData:", 0) == 0) s.vdata_kb = ParseNumber(line);
}
void ReadSmapsRollup(Sample& s) {                   // Rss / Pss / Anonymous
    std::ifstream f("/proc/self/smaps_rollup");
    … if (line.rfind("Pss:", 0) == 0) s.pss_kb = ParseNumber(line);
}
Sample TakeSample() {
    Sample s; ReadStatus(s); ReadSmapsRollup(s);
    struct rusage ru {};
    if (::getrusage(RUSAGE_SELF, &ru) == 0) s.maxrss_kb = ru.ru_maxrss;
    return s;
}
```

**开源库等价实现**：libuv **1.53.0** `src/win/process.c:uv_resident_set_memory`（`GetProcessMemoryInfo` →
`WorkingSetSize`）——这是**唯一**有开源库背书的 Windows 侧「驻留内存」取法。
**等价性**：`不可能等价`（本档判 SKIP）——
- `WorkingSetSize` ≈ `VmRSS`：**近似但不相等**（工作集包含已被换出的页的计数时机不同，且 Windows 有
  Working Set Trim，同一进程连续两次读数可能差几 MB）；
- `Pss`：**无 API**（需按 `QueryWorkingSetEx` 的 `Shared`/`ShareCount` 自算，分摊粒度与 Linux 不同）；
- `VmSize`/`VmData`：**无语义对应**（`PagefileUsage` 是提交量；`VirtualSize` 只能由 `VirtualQueryEx` 遍历
  累加，成本 O(区域数) 且统计口径与 Linux 的 `VmSize` 不同）；
- `ru_maxrss` ↔ `PeakWorkingSetSize`：同上，只近似。

**迁移方案**（不在测试里做，只作为「Windows 重测方案」的输入）：
1. 新建 `tests/bench/win/memory_probe.cpp`（**不并入本仓库的 ctest**），只输出三列：
   `WorkingSetSize` / `PeakWorkingSetSize` / `PagefileUsage`（`PROCESS_MEMORY_COUNTERS_EX`）；
2. 用 Job Object 提交额做「可创建数量」上限：`CreateJobObjectW` + `SetInformationJobObject`
   （`JobObjectExtendedLimitInformation.ProcessMemoryLimit`），二分找上限；
3. 报告里**必须写清**「本组数据口径 = Windows Working Set，不可与 Linux VmRSS 数值直接比较」，
   只比较**同平台内的 fiber/线程比值**——这才是唯一有意义的结论。

---

### 3.4 `tests/relay`（3 文件 / 31 点）— **重点模块**

**统计行**：`等价 0` ｜ `近似等价 11` ｜ `SKIP 20` ｜ `不需迁移 0`


> **已决策（见 `Q01`）**：`tests/relay` 的 `LD_PRELOAD` 垫片**不迁移**——假时钟改成「注入 `Clock` 接口」（`lease.hpp` 已可注入），不再依赖动态链接器。
**判定理由**：这个模块的 **20 点（65%）靠 `LD_PRELOAD` 工作**——Windows 的 PE 加载器**没有**「符号插入」
机制（导入表在加载时静态绑定，不存在 `RTLD_NEXT` 的「下一个定义」概念），所以 `fake_clock_jump.cpp`(15)
与 `test_lease_clockjump.cpp`(5) **必须 SKIP**；`test_relay_review.cpp`(11) 的 `RelayPipe` 部分是纯抽象流
（可跑），只有末尾两个 `splice` 场景不可迁移，且**已经被 `#if defined(__linux__)` 门控**（:198/:320/:333）。

| 文件 | 点 | 档 | 依据 |
|---|---:|---|---|
| `fake_clock_jump.cpp` | 15 | **SKIP** | `dlfcn.h`(:31)、`dlsym(RTLD_NEXT, "clock_gettime")`(:57)、`syscall(SYS_clock_gettime)`(:81)、覆盖 `clock_gettime`(:77) |
| `test_relay_review.cpp` | 11 | 近似 | 7 个场景里 5 个（双向/半关闭/RST/取消/写超时）纯抽象流可跑；`splice` 2 个已门控（:198-320） |
| `test_lease_clockjump.cpp` | 5 | **SKIP** | 依赖 `LD_PRELOAD=libgo2cpp_relay_fake_clock.so`（:12/:163），经 `dlsym(RTLD_DEFAULT,…)`(:50-53) 取垫片函数 |

**SKIP 四要素（族代表：`fake_clock_jump.cpp` + `test_lease_clockjump.cpp`，20 点）**：

1. **测什么能力**：验证 `Lease` 的到期计算**只依赖单调时钟**——
   在租约计时中间把 `CLOCK_REALTIME` 拨 ±1 小时，正确实现仍在 monotonic 的 timeout 处到期；
   墙钟实现则会「立即到期」或「永不到期」。这是分布式租约的**核心正确性**（REQ-005）。
2. **为什么 Windows 没有**：
   - `LD_PRELOAD` 是 **glibc 动态链接器**的环境变量特性：它在 `ld.so` 解析符号时把 `.so` 提前插入搜索序。
     **Windows 的 PE 没有等价机制**——`kernel32!GetSystemTimeAsFileTime` 由导入表在加载时绑定，
     没有「先加载谁就覆盖谁」的规则；
   - `dlsym(RTLD_NEXT, …)` 的「取下一个同名定义」语义**不存在**（`GetProcAddress` 只能取一个已解析的导出）；
   - `clock_gettime(CLOCK_REALTIME)` 本身也是 POSIX API，Windows 上 MSVC 从 VS2015 起才在 `<time.h>`
     提供 `timespec_get`，UCRT 的 `clock_gettime` 是**模拟实现**（走 `GetSystemTimePreciseAsFileTime`），
     没有可供覆盖的 ELF 符号。
3. **SKIP 条件**：
   - `tests/relay/CMakeLists.txt` 里 `libgo2cpp_relay_fake_clock`（SHARED）只在 `NOT WIN32` 时 `add_library`；
   - `relay_lease_clockjump` 的 `add_test` 用 `set_tests_properties(... PROPERTIES ENVIRONMENT "LD_PRELOAD=…")`
     仅在 `NOT WIN32` 生效；
   - Windows 上**不要**把 `test_lease_clockjump` 编进构建（当前 :163 是「打印 skipped 并 return 0」——
     这在 Windows 上会**伪装成通过**，必须改成 `return 77`（CTest SKIP 码）或直接从构建里摘掉，
     见 §6 待重构条目 #5/#22）。

> **已决策（见 `Q01`）**：Win 侧用 MinHook（1.3.3）做 inline hook 也不行——它覆盖不了 `GetProcAddress` 动态解析；结论是**改测试注入点**，不是加 hook 层。

4. **替代测试建议**（按优先级）：
   - **(a) 依赖注入（首选，零平台依赖）**：把 `Lease` 的时钟源从硬编码 `steady_clock` 改成构造参数
     `std::function<TimePoint()>`（生产传 `steady_clock::now`），测试传 `FakeMonotonicClock` 直接推进
     ±1h。**这样「墙钟跳变」根本不需要发生**——只需断言「注入的单调时钟推进 1h，租约不提前到期」，
     逻辑等价且 Linux/Windows 同构。这是 curl 8.5.0 `lib/timediff.c` 与 Go 1.22
     `src/time/time_test.go` 的 `fakeClock` 采用的思路。
   - **(b) 若必须真跳墙钟**：用 **Microsoft Detours 4.0.1** `src/detours.cpp:DetourAttach`（或 **MinHook 1.3.3**
     `src/hook.c:MH_CreateHook`）inline hook `GetSystemTimePreciseAsFileTime`/`GetSystemTimeAsFileTime`，
     注入 ±1h。成本：需 x64 指令长度反汇编（Detours 自带 `detour_instruction_length`），且对
     Control Flow Guard（CFG）进程可能被拦。**只在 (a) 不可行时用**。
   - **(c) 纯逻辑兜底**：把 `Lease` 的到期判定抽成纯函数 `ExpiredAt(start, timeout, now)`，
     用单元测试穷举 `now` 的单调/非单调序列——覆盖「跳变」的**判定层**，不覆盖「时钟源选型」。

**代表点 A：`clock_gettime` 覆盖垫片（15 点）**

**原代码**（`tests/relay/fake_clock_jump.cpp:31-34`、`:50-61`、`:77-92`）
```cpp
#include <dlfcn.h>
#include <sys/syscall.h>
using ClockGettimeFn = int (*)(clockid_t, struct timespec *);

ClockGettimeFn ResolveReal() {                    // :51
    ClockGettimeFn real = g_real_clock_gettime.load(std::memory_order_acquire);
    if (real != nullptr || g_resolving) return real;
    g_resolving = true;
    real = reinterpret_cast<ClockGettimeFn>(dlsym(RTLD_NEXT, "clock_gettime"));  // :57
    g_resolving = false;
    g_real_clock_gettime.store(real, std::memory_order_release);
    return real;
}

extern "C" int clock_gettime(clockid_t clock_id, struct timespec *ts) {           // :77
    const ClockGettimeFn real = ResolveReal();
    if (real == nullptr) return static_cast<int>(syscall(SYS_clock_gettime, clock_id, ts));
    const int result = real(clock_id, ts);
    if (result != 0 || clock_id != CLOCK_REALTIME || g_resolving) return result;
    const std::int64_t offset = g_offset_seconds.load(std::memory_order_acquire);
    if (offset != 0) ts->tv_sec += static_cast<time_t>(offset);                  // 只改 REALTIME
    return result;
}
```

**开源库等价实现**：**不存在**。同类能力在 Windows 侧只能靠 **Detours 4.0.1** `DetourAttach` /
**MinHook 1.3.3** `MH_CreateHook` 做 inline hook；而 `LD_PRELOAD` 的「符号级插入」与「指令级 inline patch」
**不是同一件事**（前者不改变函数入口字节，后者要改页属性 `VirtualProtect` 并处理指令边界）。
**等价性**：`不可能等价`（SKIP）——理由见上「为什么 Windows 没有」。
**迁移方案**：不迁移该文件；按 SKIP 要素 4 的 (a) 依赖注入改造 `Lease`，用 `FakeMonotonicClock` 覆盖同一断言集。

**代表点 B：`SplicePipe` 场景（11 点里的 2 个 `__linux__` 场景）**

**原代码**（`tests/relay/test_relay_review.cpp:198-320`、`:333-336`）
```cpp
#if defined(__linux__)
void TestSpliceForward() {
    int a_pair[2] = {-1, -1}, b_pair[2] = {-1, -1};
    RELAY_CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, a_pair) == 0);   // :262
    RELAY_CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, b_pair) == 0);   // :263
    SplicePipe pipe(a_pair[1], b_pair[1]);
    …
    RELAY_CHECK(::shutdown(a_pair[0], SHUT_WR) == 0);                   // :282 FIN 传播
}
void TestSpliceCancel() {  // :300  fcntl(F_GETFD) 验 fd 未被关闭
}
#endif
…
#if defined(__linux__)
    TestSpliceForward();  TestSpliceCancel();      // :333-336
#endif
```

**开源库等价实现**：**不存在 socket→socket 的零拷贝**。Windows 的 `TransmitFile`/`WSASendFile`
只支持 **文件→socket**；`WSADuplicateSocket` 只是传句柄不改数据路径。
Go **1.22** 的 netpoll 也是同样结论：只有 `src/internal/poll/splice_linux.go`，**没有 `splice_windows.go`**
（对比 `splice_darwin.go` 存在）——这就是「Windows 无 splice」的上游证据。
**等价性**：`近似等价（须论证）`，但**零拷贝用例 SKIP**——`splice(2)` 的零拷贝依赖 Linux 的 `pipe_buffer` 页引用传递，
Windows 的 AFD 没有「把 socket 缓冲区页挂到另一个 socket」的内核原语。
**迁移方案**：
1. `SplicePipe` 的**产品实现**在 Windows 上走「`WSARecv` 到 buffer → `WSASend`」双拷贝路径（`RelayPipe` 就是），
   `tests/relay/test_relay_review.cpp` 的 5 个 `RelayPipe` 场景**已覆盖**这条路径 → splice 场景无需替代；
2. 若必须验证「零拷贝路径存在」：Windows 侧唯一可测的是 **`TransmitFile` 的文件→socket**（`mswsock.h`），
   断言语义正确即可（用户态 memcpy 无法可靠观测）；
3. `SplicePipe::Run` 在 Windows 上应**显式返回 `ENOTSUP`**（不要静默退化成双拷贝），
   并在测试里断言这个错误码——这样「不可用」是**被测行为**而不是「测试跑了但没测到」。

---

### 3.5 `tests/bufio`（4 文件 / 26 点）

**统计行**：`等价 6` ｜ `近似等价 20` ｜ `SKIP 0` ｜ `不需迁移 0`

**判定理由**：4 个文件**全部已有 `_WIN32` 分支**（`test_bufio_batch.cpp:42-51`、`test_bufio.cpp:43-47`、
`test_bufio_stress.cpp:55-59`、`bench_bufio_batch.cpp:53-61`），Windows 侧统一 `#include "go2cpp/platform/net_types.hpp"`
（`winsock2/ws2tcpip/iovec/ssize_t`）+ `<process.h>`。纯内存策略/边界测试（`test_bufio` 3 点、`test_bufio_stress` 3 点）
判 `等价`；两个带**真实 TCP loopback + `writev`**的文件判 `近似等价`。

**代表点**：`writev` 批量写
**原代码**（`tests/bufio/test_bufio_batch.cpp:42-51`）
```cpp
#if defined(_WIN32)
#include "go2cpp/platform/net_types.hpp"  // winsock2/ws2tcpip/iovec/ssize_t
#include <process.h>                      // getpid
#else
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/uio.h>                      // ← writev
#include <unistd.h>
#endif
```
**开源库等价实现**：libuv **1.53.0** `src/win/stream.c:uv__write`（把 `uv_buf_t[]` 转成 `WSABUF[]` 后
一次 `WSASend`）；`net_types.hpp` 已在本项目内做了 `iovec`→`WSABUF` 的别名。
**等价性**：`近似等价`——同：都是一次提交多个缓冲（scatter）；异：`WSABUF.len` 是 `ULONG`（单段 ≤4GiB-1），
`dwBufferCount` 是 `DWORD`；`writev` 返回 `ssize_t` 可部分写，`WSASend` 返回 `int` 且**部分写语义相同**（需循环）。
**迁移方案**：不改测试代码（`net_types.hpp` 已吸收）；只核实两点：① `net_types.hpp` 的 `iovec` 是
`WSABUF` 的 `using`，`iov_base` 是 `char*` 而 POSIX 是 `void*` → 需要 `const_cast` 的调用点要确认无 UB；
② 断言里 `n == iovcnt` 的「全部发出」假设在 Windows 上**不成立**（部分写更常见），需改成循环累积。

---

### 3.6 `tests/debug`（8 文件 / 23 点）

**统计行**：`等价 8` ｜ `近似等价 15` ｜ `SKIP 0` ｜ `不需迁移 0`

**判定理由**：dump 主体（scheduler/fiber/channel/parking/sync/io 的内省）**完全跨平台**；
只有 `test_debug_dump.cpp`(11) 与 `test_diagnostic.cpp`(4) 用 **AF_UNIX Unix domain socket** 做 DebugServer/Doctor 传输。
其余 6 个文件（`test_resource_history_stress` 2、`test_debug_signal_dump` 2、`resource_history_demo` 1、
`debug_subscribe_demo` 1、`test_debug_cli` 1、`diagnostic_deadlock_demo` 1）只用 `unistd.h` 的 `sleep`/`getpid` → `等价`。
**注意目标平台含 Win7**（`test_socket.cpp:12` 明写「Win7 SP1 可用」）：AF_UNIX 是 **Win10 1803+**，
所以走**命名管道**而不是「Win10 的 AF_UNIX」。

**代表点**：DebugServer 的 AF_UNIX 监听
**原代码**（`tests/debug/test_debug_dump.cpp:38-43`、`:140`、`:981`）
```cpp
#if defined(__linux__)
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>
#endif
…
#if defined(__linux__)
    const std::string path = "/tmp/go2cpp_debug_" + std::to_string(::getpid()) + ".sock";
    server.Start(path);
#endif
…
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP && defined(__linux__)
```
**开源库等价实现**：libuv **1.53.0** `src/win/pipe.c:uv_pipe_bind`（`CreateNamedPipeW`，名字形如
`\\.\pipe\go2cpp_debug_<pid>`）；客户端侧 `uv_pipe_connect`（`CreateFileW` + `WaitNamedPipeW`）。
**等价性**：`近似等价`——同：字节流 + 单机 + 有连接语义；异：① 命名管道**没有文件系统路径**（不能用
`std::filesystem::remove` 清理，`CloseHandle` 即消失）；② 管道有**实例数上限**（`nMaxInstances`），
DebugServer 是串行 accept 的话设 1 即可；③ 没有 `chmod`/目录权限概念（安全边界靠 `SECURITY_ATTRIBUTES` 的 DACL）。
**迁移方案**：把 `DebugServer::Start(path)` 的 `path` 参数在 Windows 上解释为**管道名**（而非文件路径），
内部 `#if defined(_WIN32)` 走 `CreateNamedPipeW`；测试侧把 `"/tmp/…sock"` 换成 `"\\\\.\\pipe\\go2cpp_debug_<pid>"`，
断言（写入/读回/错误码）不变。**另一条更省事的路**：DebugServer 已经支持 TCP 的话（`Server::Listen("127.0.0.1:0")`），
测试直接改用回环 TCP——零新增平台代码，代价是 Windows 上多一个端口占用（选 `:0` 即可）。

---

### 3.7 `tests/distributed`（4 文件 / 21 点）

**统计行**：`等价 3` ｜ `近似等价 18` ｜ `SKIP 0` ｜ `不需迁移 0`

**判定理由**：`test_multiprocess.cpp`(18) 是「3 节点选主（SIGKILL 主进程）+ 4 进程抢锁（共享内存校验互斥）」，
用 `fork + execv("/proc/self/exe")` + `mmap(MAP_SHARED)` + `pipe(2)` + `SIGKILL` + `waitpid`。
Windows 每一项都有等价物，且**能力必须测**（多进程互斥是分布式锁的核心）→ `近似等价`。
其余 3 文件（`test_metadata_store` 1、`test_transport` 1、`test_coordinator_snapshot` 1）只 `unistd.h` → `等价`。

**代表点**：`fork + execv("/proc/self/exe")` 与共享内存
**原代码**（`tests/distributed/test_multiprocess.cpp:23-27`、`:160`、`:175-180`）
```cpp
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
…
    const pid_t pid = ::fork();                    // :160
…
        argv.push_back(const_cast<char *>("/proc/self/exe"));   // :175
        ::execv("/proc/self/exe", argv.data());                 // :180
```
**开源库等价实现**：libuv **1.53.0** `src/win/process.c:uv_spawn`（`CreateProcessW` + `GetModuleFileNameW`
取自身路径）；共享内存用 **CPython 3.12** `Modules/mmapmodule.c`（Windows 分支 `CreateFileMappingW` +
`MapViewOfFile`，命名对象跨进程共享）；管道用 libuv `src/win/pipe.c`（`CreatePipe` 匿名）或 `uv_pipe`（命名）。
**等价性**：`近似等价`——
- 同：`CreateProcessW` 得到**全新地址空间**（与 `execv` 一致），后台线程持有的 mutex 不会僵死——这正是
  文件头 :5-8 选择 `execv` 而非裸 `fork` 的理由，Windows 天然满足；
- 异：`CreateProcessW` **不继承 fd**（除非 `bInheritHandles=TRUE` + 句柄 `HANDLE_FLAG_INHERIT`）；
  原测试用「父进程持管道写端、子进程读」做退出信号 → 要显式设可继承，或改用**命名事件**
  （`CreateEventW` + `WaitForSingleObject`），语义更清晰；
- 异：`mmap(MAP_SHARED)` 的匿名共享（`MAP_ANONYMOUS|MAP_SHARED`）在 Windows 上**没有直接对应**——
  必须用**命名** `CreateFileMappingW(INVALID_HANDLE_VALUE, name)` 让子进程按名字打开；
- 异：`std::atomic<int>` 在共享内存里跨进程有效的前提是**同一物理页**——`MapViewOfFile` 满足，
  但 Windows 上要确认 `is_always_lock_free`（文件里已有 `static_assert`，:57-60，会编译期兜住）。

**迁移方案**：
1. 子进程入口改为 `--role=election-child --port=<p> --index=<i> --event=<name>`，父进程用
   `CreateProcessW(GetModuleFileNameW(NULL))` 拉起；
2. 退出信号：`CreateEventW(NULL, TRUE, FALSE, L"g2cpp_exit_<pid>_<i>")`，父进程 `SetEvent`，
   子进程 `WaitForSingleObject(ev, 0)` 轮询（对应原 `fcntl(O_NONBLOCK)` + `read` 返回 0 的语义）；
3. 共享内存：`CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(SharedState), name)`，
   子进程 `OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name)`；`SharedState` 布局不变（lock-free 断言保留）；
4. `SIGKILL` → `TerminateProcess(hChild, 9)`；`waitpid` → `WaitForSingleObject` + `GetExitCodeProcess`；
5. 4 进程抢锁的断言（`max_inside == 1`、`errors == 0`、`max_fencing` 单调）**一字不改**——这是本测试的价值所在。

---

### 3.8 `tests/replay`（7 文件 / 19 点）

**统计行**：`等价 3` ｜ `近似等价 16` ｜ `SKIP 0` ｜ `不需迁移 0`

**判定理由**：录制/回放的核心是**事件格式与重放语义**（纯逻辑），平台依赖只有两处：
`pipe(2)`（真实 IO 事件源，3 个文件各 1 处）与 `/proc/self/status`（压测 RSS，1 处）。
`pipe` → `CreatePipe` 判**近似**（同：单向字节流；异：`HANDLE` 不是 `int` fd、无 `fcntl(O_NONBLOCK)`，
见下方代表点），`/proc` → `GetProcessMemoryInfo` 近似；3 个 `::getpid()` → `_getpid()` 才是 1:1 等价。

**代表点**：`pipe(2)` 驱动的真实 IO 录制
**原代码**（`tests/replay/test_io_replay.cpp:15-16`、`:85`）
```cpp
#include <unistd.h>
#include <sys/syscall.h>
…
        if (::pipe(fds) != 0) {            // :85
```
**开源库等价实现**：libuv **1.53.0** `src/win/pipe.c:uv_pipe`（匿名管道 `CreatePipe`；命名 `CreateNamedPipeW`）。
**等价性**：`近似等价`——同：单向字节流，`read`/`write` 语义一致（EOF 时机、阻塞行为）；
异：`CreatePipe` 返回 `HANDLE` 不是 `int` fd，`IOManager` 的 fd 抽象层需要把 `HANDLE` 当 `uintptr_t` 存
（`tests/rd_net/test_socket.cpp:96` 的 `Handle = std::uintptr_t` 已是这个模式，可复用）；
异：匿名管道**没有 `fcntl(O_NONBLOCK)`**——非阻塞要 `CreateNamedPipeW` 的 `FILE_FLAG_OVERLAPPED`
或 `PeekNamedPipe` 探测。
**迁移方案**：把 `pipe(fds)` 换成 `go2cpp::os::Pipe(fds)`（产品层应有此封装；若无则新增，内部 `#if` 两分支），
测试只改一行；`/proc/self/status`（`replay_v5_test_support.hpp:275-277`）换成 `GetProcessMemoryInfo`。

**逐文件对账（7 文件 / 19 点）**：

| # | 文件 | 点数 | 等价 | 近似 | SKIP | 不需 | 依据 |
|---|---:|---:|---:|---:|---:|---:|---|
| 1 | `test_io_replay.cpp` | 5 | 0 | 5 | 0 | 0 | `pipe(2)` + `syscall(SYS_read/write)`（:85/:129/:135/:155）→ `CreatePipe` + `ReadFile/WriteFile` |
| 2 | `resource_v5_demo.cpp` | 4 | 0 | 4 | 0 | 0 | `<unistd.h>`/`<sys/syscall.h>`（:25/:26）+ `pipe`（:146）+ `syscall`（:154/:158） |
| 3 | `test_resources_v5.cpp` | 4 | 0 | 4 | 0 | 0 | `<unistd.h>`/`<sys/syscall.h>`（:32/:33）+ `pipe`（:595）+ `syscall`（:602/:606） |
| 4 | `replay_v5_test_support.hpp` | 3 | 0 | 3 | 0 | 0 | `/proc/self/status` 读 RSS（:275-277）→ `GetProcessMemoryInfo` |
| 5 | `test_timer_replay.cpp` | 1 | 1 | 0 | 0 | 0 | `::getpid()`（:92）→ `_getpid()`，1:1 |
| 6 | `resource_replay_demo.cpp` | 1 | 1 | 0 | 0 | 0 | `::getpid()`（:227）→ `_getpid()`，1:1 |
| 7 | `test_resource_replay.cpp` | 1 | 1 | 0 | 0 | 0 | `::getpid()`（:33）→ `_getpid()`，1:1 |
| **合计** | — | **19** | **3** | **16** | **0** | **0** | 3 + 16 = 19 ✓ |

---

### 3.9 `tests/p2p`（2 文件 / 17 点）

**统计行**：`等价 6` ｜ `近似等价 11` ｜ `SKIP 0` ｜ `不需迁移 0`

**判定理由**：`test_p2p_interprocess.cpp`(11) 要「两个独立进程各自 bind/收集候选/打洞」，用
`fork`(:201) + `readlink("/proc/self/exe")`(:262) + `pipe` 交换候选。打洞本身是**真实 UDP 语义**，Windows 完全支持，
所以只差进程创建与自身路径 → `近似等价`。`mock_nat.hpp`(6) 只 `unistd.h`(:33) → `等价`。

**代表点**：`readlink("/proc/self/exe")`
**原代码**（`tests/p2p/test_p2p_interprocess.cpp:25-26`、`:201`、`:262`）
```cpp
#include <sys/wait.h>
#include <unistd.h>
…
    const pid_t pid = ::fork();                                       // :201
…
    const ssize_t length = ::readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);  // :262
```
**开源库等价实现**：libuv **1.53.0** `src/win/process.c:uv_spawn`（`CreateProcessW`）；自身路径用
`GetModuleFileNameW(NULL, buf, MAX_PATH)`（libuv `uv_exepath`，`src/win/process.c`）。
**等价性**：`近似等价`——同：拿到自身可执行文件绝对路径（`readlink` 在 Linux 上也是这个语义）；
异：`GetModuleFileNameW` 返回的是 **NT 路径解析后的 DOS 路径**，长度超 `MAX_PATH` 要两阶段调用；
异：`fork` 的管道继承 → Windows 要显式 `SetHandleInformation(hPipe, HANDLE_FLAG_INHERIT, ...)`。
**迁移方案**：`--role=a|b --signal-pipe=<name>` 子命令 + `CreateProcessW`；候选交换用**命名管道**
（`\\.\pipe\g2cpp_p2p_<pid>`，因为匿名管道句柄跨 `CreateProcessW` 继承要额外设标志，命名管道更省事）；
两个子进程的 `bind 127.0.0.1:0` 与 STUN 交互**零改动**。

---

### 3.10 `tests/config`（4 文件 / 16 点）

**统计行**：`等价 15` ｜ `近似等价 1` ｜ `SKIP 0` ｜ `不需迁移 0`

**判定理由**：**4 个文件全部已有 `_WIN32` 分支**（`test_config_watch.cpp:36-42`、`:73`；
`test_config_registry_macro.cpp:23-26`、`:47/:56/:65`；`test_so_manifest.cpp:41-44`、`:52`；
`test_config_reflect.cpp:41-44`、`:51`），Windows 侧是 `_getpid` + `_mkdir` + `_mktemp_s`。
**唯一要核实的**：`test_config_watch` 第 3 项断言「写 `.tmp` 再 `rename` → 验证 `IN_MOVED_TO` 路径」——
`IN_MOVED_TO` 是 **inotify 事件名**（`watch.hpp` 的抽象层），Windows 侧应映射到
`ReadDirectoryChangesW` 的 `FILE_ACTION_RENAMED_TO`。**但 `ReadDirectoryChangesW` 只有目录级**，
即使映射完成也要按文件名过滤、拿不到 per-file watch 语义，故统一判**近似等价**
（测试第 7 项 `prefer_inotify=false` 的轮询路径作为兜底）。
**代表点**：`rename` 原子替换的监听
**开源库等价实现**：libuv **1.53.0** `src/win/fs-event.c:uv_fs_event_start`（`ReadDirectoryChangesW`，
`FILE_NOTIFY_CHANGE_FILE_NAME | LAST_WRITE | SIZE`）——libuv 明确在 Windows 上**只有目录级监听**，
没有「按单个文件」的 inotify 等价。
**等价性**：`近似等价`——`ReadDirectoryChangesW` **只有目录级**（libuv 1.53.0 同样如此），没有
「按单个文件」的 inotify 等价；Windows 的目录监听会**多报**同目录其它文件的事件，测试的回调必须
按文件名过滤（`watch.hpp` 应已做），`prefer_inotify=false` 的轮询路径要作为兜底保留。
**迁移方案**：无需改测试；核实 `FileWatchOptions.prefer_inotify` 在 Windows 上恒为 `false`（轮询），
并在 `watch_win32` 里保证「目录级事件 → 单文件过滤」不丢事件。

---

### 3.11 `tests/app`（3 文件 / 11 点）

**统计行**：`等价 3` ｜ `近似等价 8` ｜ `SKIP 0` ｜ `不需迁移 0`

**判定理由**：`test_gateway.cpp`(8) **无条件**包含 `<arpa/inet.h>`（:19）、`<poll.h>`（:21）、
`<sys/socket.h>`、`<sys/time.h>`、`<unistd.h>`（:19-24）——Linux 专有头全在，Windows 编不过。
但它测的是**网关产品能力**（路由/中间件/Resolver/502/健康聚合），与 `tests/network/test_network.cpp` 同构，
后者已 DONE → 直接复用其平台层即可。`bench_app_ready.cpp`(2) 与 `app_test_resource.cpp`(1) 无实质平台依赖 → `等价`。

**代表点**：网关测试的 `poll` 等待
**原代码**（`tests/app/test_gateway.cpp:19-24`）
```cpp
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
```
**开源库等价实现**：curl **8.5.0** `lib/select.c:Curl_select`（`poll`→`select` 统一层）；
`socket`/`inet_pton` 等用 `go2cpp/platform/net_types.hpp`（项目已有，见 `tests/bufio/test_bufio_batch.cpp:42-44`）。
**等价性**：`近似等价`——同：都是等「可读可写」；异：`poll` 的 `revents` 位掩码 → `select` 的三个集合
（`POLLERR`/`POLLHUP` 被塞进 read/write），网关测试只判 `>0`，无影响；`inet_pton` 在 `ws2tcpip.h` 有同名函数。
**迁移方案**：把 6 个 POSIX 头换成 `#include "go2cpp/platform/net_types.hpp"` + `#include <ws2tcpip.h>`（Windows 分支），
`poll` 调用点换成 `WaitReadable(fd, timeout_ms)`（`tests/rd_net/test_socket.cpp:220-253` 的实现可抽成
`tests/support/wait_readable.hpp` 供多个测试共用——现在 `tests/rd_net` 和 `tests/app` 各写一份）。

---

### 3.12 `tests/compress`（1 文件 / 8 点）

**统计行**：`等价 8` ｜ `近似等价 0` ｜ `SKIP 0` ｜ `不需迁移 0`

**判定理由**：`compress_test_support.cpp` 的 `_WIN32` 分支**齐全**：`:10-16`（`<process.h>` 的 `_getpid`、
`<direct.h>` 的 `_mkdir`、`<stdlib.h>` 的 `_mktemp_s`），且 `:17-19` 把 `<sys/wait.h>` 收在
`#if !defined(_WIN32)` 里——**这是 26 个模块里唯一把「子进程头」也正确门控的文件**，可作其他模块的模板。
**代表点**：临时目录 + 子进程门控
**开源库等价实现**：CPython **3.12** `Modules/posixmodule.c:os_mkdtemp`（Windows 分支 `_wmktemp_s`+`_wmkdir`）。
**等价性**：`等价`——`_mktemp_s` 给唯一名、`_mkdir` 建目录，与 `mkdtemp` 的组合语义一致（差 0700 权限，本测试不校验）。
**迁移方案**：无需改；建议把这段（`:10-19` + `:84-95` 的 `TempDir`）**上提为公共 `tests/support/temp_dir.hpp`**，
供 §3.1 的 storage 10 个文件与 §3.18 logging、§3.19 path 复用——否则同一段要修 4 遍。

---

### 3.13 `tests/go_api`（1 文件 / 8 点）

**统计行**：`等价 0` ｜ `近似等价 5` ｜ `SKIP 3` ｜ `不需迁移 0`

**判定理由**：8 个场景里，**能用 Windows 信号模型覆盖的 5 个**（`Notify(SIGINT)`/`Stop`/两通道同收/
`Signal::String()` 名字表/无缓冲丢弃/多次 `Notify` 并集）→ `近似等价`；
**SIGUSR1/SIGUSR2 相关 3 个**（`Ignore(SIGUSR1)` :114-122、`Reset(SIGUSR1)` :206-218、`raise(SIGUSR2)` :188-198）
→ **SKIP**：Windows **没有自定义信号**，`SIGUSR1/SIGUSR2` 是 POSIX 编号（MSVC 的 `<csignal>` 不定义），
`kill(pid, sig)` 也不存在（只有 `raise(int)` 对本进程，且只支持 `SIGABRT/SIGFPE/SIGILL/SIGINT/SIGSEGV/SIGTERM`）。

**SKIP 四要素（3 点）**：
1. **测什么能力**：`os/signal` 的 Go 兼容层——`Ignore` 让指定信号被吞、`Reset` 恢复默认处置、
   同一信号投递到多通道、`kill(2)` 从子进程向父进程定向投递。
2. **为什么 Windows 没有**：Windows 的信号是 **CRT 模拟的 6 个常量**，内核只有「控制台事件」
   （Ctrl+C / Ctrl+Break / Ctrl+Close / 关机 / 注销），由 `SetConsoleCtrlHandler` 注册；
   没有「任意编号信号」的可扩展空间。Go 官方 **1.22** `src/os/signal/signal_windows.go` 也只实现
   `os.Interrupt`（Ctrl+C）与 `syscall.SIGTERM`（接收端），**明确不支持 SIGUSR1/2**——
   这是上游的结论，不是本项目取舍。
3. **SKIP 条件**：`tests/go_api/CMakeLists.txt` 里对 `test_go_signal` 用
   `set_tests_properties(... PROPERTIES DISABLED ...)` **不要这样做**（会静默消失）。
   正确做法：把 3 个 SIGUSR 场景用 `#if !defined(_WIN32)` 门控，并在 `main` 里**打印一行**
   `"[SKIP] SIGUSR1/2: Windows 无自定义信号（见 tests-misc.md §3.13）"`，同时 `return 0` 前
   检查「至少跑了 5 个场景」——**不允许「一个场景都没跑但返回 0」**。
4. **替代测试建议**：
   - `Ignore`/`Reset` 的**可迁移替身**：用 **Ctrl+C 事件**——子进程 `GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0)`
     投递，父进程 `SetConsoleCtrlHandler(NULL, TRUE)` 忽略 / `FALSE` 恢复默认，断言「进程存活 / 退出码」；
   - 「多通道同收」与「多次 `Notify` 并集」是**派发器逻辑**（与信号编号无关）→ 用 `SIGINT` 覆盖，**这 2 个点其实已可跑**；
   - `Signal::String()` 名字表：Windows 只需覆盖 `SIGINT/SIGTERM/SIGABRT/SIGFPE/SIGILL/SIGSEGV` 6 项，
     其余返回 `"signal N"`——用**表驱动测试**断言「6 项精确 + 其余兜底格式」，不需要真实信号。

---

### 3.14 `tests/error`（3 文件 / 7 点）

**统计行**：`等价 1` ｜ `近似等价 6` ｜ `SKIP 0` ｜ `不需迁移 0`

**判定理由**：`test_error_fiber.cpp`(3) 与 `test_control_flow_fiber.cpp`(3) 用
`::syscall(SYS_gettid)`（:105 / :104）取**内核线程 id**，用来证明「G 从 M1 换到 M2」。Windows 有
`GetCurrentThreadId()`（等价语义：内核调度实体 id，非 `std::thread::id`）→ `近似等价`。
`test_error_scope.cpp`(1) 只 `unistd.h` → `等价`。
**代表点**：`gettid`
**原代码**（`tests/error/test_error_fiber.cpp:35-37`、`:104-105`）
```cpp
#include <sys/syscall.h>
#include <unistd.h>
…
long CurrentThreadId() noexcept { return static_cast<long>(::syscall(SYS_gettid)); }
```
**开源库等价实现**：libuv **1.53.0** `src/win/thread.c:uv_thread_self`（返回 `uv_thread_t` = `HANDLE`，
**不是** tid）；要 tid 需 `GetCurrentThreadId()`（libuv 在 `src/win/thread.c` 的调试路径里用过）。
**等价性**：`近似等价`——同：都是**内核调度实体**的唯一 id（同一线程恒定，不同线程不同）；
异：Linux tid 是 `pid_t`（int），Windows tid 是 `DWORD`（32 位无符号），**会回绕**，不能当长期 key。
**迁移方案**：
```cpp
#if defined(_WIN32)
    return static_cast<long>(::GetCurrentThreadId());
#else
    return static_cast<long>(::syscall(SYS_gettid));
#endif
```
注意：`GetCurrentThreadId` 需要 `<windows.h>`，且**不要**用 `GetThreadId(GetCurrentThread())`（伪句柄语义有坑）。

---

### 3.15 `tests/json`（1 文件 / 7 点）

**统计行**：`等价 0` ｜ `近似等价 7` ｜ `SKIP 0` ｜ `不需迁移 0`

**判定理由**：JSON 流式解析是**纯逻辑**，唯一的平台依赖是**峰值 RSS 断言**（`<sys/resource.h>` 的
`getrusage(RUSAGE_SELF).ru_maxrss`，:49-50 已 `#if defined(__linux__)` 门控，非 Linux 会跳过该断言）。
7 点全部因这个门控判 `近似等价`（**能力可迁移，只是断言被静默跳过**——应补 Windows 实现而不是放过）。
**代表点**：峰值 RSS 断言
**原代码**（`tests/json/test_stream.cpp:49-50`）
```cpp
#if defined(__linux__)
#include <sys/resource.h>
#endif
```
**开源库等价实现**：libuv **1.53.0** `src/win/process.c:uv_resident_set_memory`（`GetProcessMemoryInfo`）；
峰值用 `PROCESS_MEMORY_COUNTERS_EX.PeakWorkingSetSize`。
**等价性**：`近似等价`——`ru_maxrss`（KB）与 `PeakWorkingSetSize`（字节）都表示「历史峰值驻留」，
但 `WorkingSet` 含共享页且会被系统 trim，**绝对值不可与 Linux 对齐**。本测试的断言是
「流式峰值 < 输入 × 3」，是**相对阈值**，可以直接用 `PeakWorkingSetSize` 替代（阈值放宽到 ×4）。
**迁移方案**：加 `#elif defined(_WIN32)` 分支，`PeakRssKb()` 返回
`PROCESS_MEMORY_COUNTERS_EX.PeakWorkingSetSize / 1024`；断言阈值 `×3` → `×4` 并注明原因。

---

### 3.16 `tests/container`（2 文件 / 6 点）

**统计行**：`等价 0` ｜ `近似等价 0` ｜ `SKIP 0` ｜ **`不需迁移 6`**

**判定理由**：`test_random.cpp` 与 `test_scenarios.cpp` 全部是**算法对照**——
Heap vs `std::priority_queue`、Ring vs 手工 oracle、List vs `std::list`、`std::multiset`，
**`grep` 全目录 0 个平台 API**（无 `unistd.h`/`/tmp`/`fopen`）。**纯逻辑，不需迁移**。
**说明**：`INVENTORY` 把 6 点归到「文件/POSIX IO」类别是**分类误判**（扫描器把 `container_test_support.hpp`
里的 `std::FILE*` 使用当成了 POSIX IO）。建议在 INVENTORY 里把该模块类别订正为「纯逻辑」，**点数不变**。
**代表点**：无（本模块不需要四件齐——不含平台代码点）。

---

### 3.17 `tests/rpc`（2 文件 / 6 点）

**统计行**：`等价 1` ｜ `近似等价 5` ｜ `SKIP 0` ｜ `不需迁移 0`

**判定理由**：`test_rpc_websocket.cpp`(5) 用 `socketpair(AF_UNIX, SOCK_STREAM, 0, pair)`（:50）造一条
真实字节流跑 WebSocket 握手。Windows **不提供 `socketpair()` 函数**（Win10 1803+ 有 `AF_UNIX` 地址族，
但仍无 `socketpair` 便捷函数）→ `近似等价`。`bench_rpc.cpp`(1) → `等价`。
**代表点**：`socketpair(AF_UNIX)`
**原代码**（`tests/rpc/test_rpc_websocket.cpp:16`、`:49-55`）
```cpp
#include <sys/socket.h>
…
    int pair[2]{};
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0) { … }
    auto server_socket = net::Socket::FromFd(pair[0], AF_UNIX, SOCK_STREAM);
```
**开源库等价实现**：libuv **1.53.0** `src/win/pipe.c:uv_pipe`（`CreateNamedPipeW` 双端）；
或**回环 TCP**（更简单）：`socket(AF_INET)` + `bind 127.0.0.1:0` + `listen` + `connect`。
**等价性**：`近似等价`——同：全双工字节流；异：① `CreateNamedPipeW` 的双端打开顺序敏感
（server 先 `CreateNamedPipe`、client 再 `CreateFile`），不像 `socketpair` 两边同时拿到；
② 回环 TCP 会**经过完整 TCP 栈**（有端口、有 `TIME_WAIT`），但本测试只是「造一条流」，语义足够。
**迁移方案**：用回环 TCP 替身（本文件 :44 已经在用 `server.Listen("127.0.0.1:0")`，说明项目内已有该能力）：
```cpp
  // 一个 listener + 一个 connect，得到两条已连接 socket
  auto listener = net::Socket::Listen("127.0.0.1:0");
  auto client   = net::Socket::Connect("127.0.0.1:" + listener.Port());
  auto server   = listener.Accept();
```
断言（握手/普通调用/流式/心跳/关闭唤醒）一字不改。

---

### 3.18 `tests/logging`（2 文件 / 4 点）

**统计行**：`等价 4` ｜ `近似等价 0` ｜ `SKIP 0` ｜ `不需迁移 0`

**判定理由**：`test_log_rotate.cpp:45-48` 已有 `_WIN32`（`<direct.h>` 的 `_mkdir`、`<stdlib.h>` 的 `_mktemp_s`），
`:84-95` 的 `TempDir` 也有 Windows 分支（注释明说「Windows CRT 没有 mkdtemp」）。
`test_log_config.cpp:10` 只 `unistd.h`。→ `等价`。
**唯一注意**：第 1 项断言「gzip 归档可被独立解压」——Windows 侧无 `zlib` 时 `Gzip::Reader` 若走自研实现则无影响；
**不要**改成调用外部 `gzip.exe`（那就把 CI 依赖引进来了）。

---

### 3.19 `tests/path`（1 文件 / 4 点）

**统计行**：`等价 4` ｜ `近似等价 0` ｜ `SKIP 0` ｜ `不需迁移 0`

**判定理由**：`test_path_filepath.cpp` 已有完整 `_WIN32` 分支：`:30-35`（`<io.h>`/`<process.h>` 的 `_getpid`）、
`:92-99`（`symlink(2)` → `std::filesystem::create_symlink`，注释写明「Windows 没有 symlink(2)」）。
→ `等价`。**但**：本测试测的 `Filepath::Abs` 在产品侧有 **README §8 #10 的 P1 bug**
（`src/path/filepath.cpp:957` 用 ANSI `_getcwd`，非 UTF-8 路径乱码）——**测试在中文路径下会失败**，
这不是测试的迁移问题，是产品 bug；迁移时建议**顺手加一条中文路径用例**（`C:\用户\测试`），
现在没有，所以这个 bug 之前没被抓到。

---

### 3.20 `tests/scenarios`（4 文件 / 4 点）

**统计行**：`等价 0` ｜ `近似等价 4` ｜ `SKIP 0` ｜ `不需迁移 0`

**判定理由**：4 个场景程序都靠 **Unix socket 路径**驱动（`/tmp/go2cpp-full-trace-<pid>.sock`、
`/tmp/go2cpp-ctx-cancel-*.sock`、`/tmp/go2cpp-scenario-*.sock`），且用 `.sh` 脚本编排
（`run_full_trace.sh`、`run_ctx_cancel_rollback.sh`、`run_deadlock_scenario.sh`、`run_channel_deadlock.sh`）。
socket 路径 → 命名管道（同 §3.6 改法）；`.sh` → **跨平台 Python 3.12**（不要写 `.ps1`，项目禁 PowerShell）。
**代表点**：场景驱动脚本
**原代码**（`tests/scenarios/full_trace/full_trace_scenario.cpp:55`、`:134-136`）
```cpp
#include <unistd.h>
…
    const std::string socket_path =
        "/tmp/go2cpp-full-trace-" + std::to_string(::getpid()) + ".sock";
    if (!server.Start(socket_path)) { … }
```
**开源库等价实现**：libuv **1.53.0** `src/win/pipe.c:uv_pipe_bind`。
**等价性**：`近似等价`——见 §3.6（命名管道无文件系统路径、实例数上限、无 `chmod`）。
**迁移方案**：① `DebugServer::Start()` 接受「抽象名」而非路径（Windows 内部拼 `\\.\pipe\`）；
② 4 个 `.sh` 改成 `tests/scenarios/runner.py`（`subprocess` + `glob` + `socket` 替代 `nc`/`sed`），
   一份脚本跑两平台；③ 断言（`verify_coverage.py` 的事件覆盖）**不变**——那是纯日志解析。

**逐文件对账（4 文件 / 4 点，全部近似）**：

| # | 文件 | 点数 | 等价 | 近似 | SKIP | 不需 | 依据 |
|---|---:|---:|---:|---:|---:|---:|---|
| 1 | `full_trace/full_trace_scenario.cpp` | 1 | 0 | 1 | 0 | 0 | `/tmp/...sock` + `::getpid()`（:135/:231）→ 命名管道 |
| 2 | `channel_deadlock/channel_deadlock_demo.cpp` | 1 | 0 | 1 | 0 | 0 | Unix socket 路径驱动（`run_channel_deadlock.sh:85`）→ 命名管道 |
| 3 | `ctx_cancel_rollback/ctx_cancel_rollback_demo.cpp` | 1 | 0 | 1 | 0 | 0 | `--socket /tmp/...sock`（`run_ctx_cancel_rollback.sh:74/108/132`）→ 命名管道 |
| 4 | `deadlock_routes/deadlock_routes_server.cpp` | 1 | 0 | 1 | 0 | 0 | `/tmp/go2cpp-scenario-*.sock`（`run_deadlock_scenario.sh:90-97`）→ 命名管道 |
| **合计** | — | **4** | **0** | **4** | **0** | **0** | 0 + 4 = 4 ✓ |

---

### 3.21 `tests/encoding`（1 文件 / 2 点）

**统计行**：`等价 2` ｜ 其余 0
**判定理由**：`:36-40` 已有 `_WIN32`（`<process.h>` 的 `getpid`）。6 个场景（JWT/hex dump/二进制协议/CSV/base64/LEB128）
全是纯数据变换，文件读写走 `std::ofstream`。→ `等价`。**不需改**。

---

### 3.22 `tests/windows`（1 文件 / 2 点）

**统计行**：`等价 2` ｜ 其余 0
**判定理由**：`test_windows_smoke.cpp` **本身就是 Windows 侧的验收测试**（MinGW 13.1，验证 6 个 Linux-free 模块
「可编译、可链接、可运行」，含 `gmtime_r`→`gmtime_s` 的适配验证）。→ `等价`。
**附加价值**：它 :15-17 记录了一条关键约束——`relay/lease` 在 Windows 上**能编译不能链接**
（`go2cpp::Context` 牵出 `context_x64.S` Linux 汇编）。这条要写进迁移验收清单：
**Windows 上 `Lease` 的任何测试都要先解决 `context` 后端的 Win32 实现**（`src/concurrency/context_backend_win32.cpp` 已有 1 点 DONE，需确认是否覆盖 fiber 切换）。

---

### 3.23 `tests/frame`（1 文件 / 2 点）

**统计行**：`等价 2` ｜ 其余 0
**判定理由**：`test_frame_codec.cpp:172-175` 把 `/proc/self/status` 的 `VmHWM` 读数收在
`#if defined(__linux__)` 内，**非 Linux 返回 0 且断言自动放过**（代码注释明说「非 Linux 返回 0」）。
→ `等价`（编译与主断言都不受平台影响）。**建议**：补 `#elif defined(_WIN32)` 用 `PeakWorkingSetSize`，
把「1e6 帧压测不爆内存」这条断言在 Windows 上也**真正执行**（现在是被跳过）。

---

### 3.24 `tests/math`（1 文件 / 2 点）

**统计行**：`等价 0` ｜ `近似等价 2` ｜ 其余 0
**判定理由**：`test_math_env.hpp:17-35` 读 `/proc/cpuinfo` 的 `model name` 打印 CPU 型号，**无 `_WIN32` 分支**。
→ `近似等价`（只是环境信息，不影响断言）。
**代表点**：`CpuModel()`
**原代码**（`tests/math/test_math_env.hpp:17-35`）
```cpp
inline std::string CpuModel() {
    std::ifstream file("/proc/cpuinfo");           // ← 只 Linux
    … if (line.rfind("model name", 0) == 0) return line.substr(start);
    return "unknown";
}
```
**开源库等价实现**：libuv **1.53.0** `src/win/util.c:uv_cpu_info`（`GetNativeSystemInfo` + 注册表
`HARDWARE\DESCRIPTION\System\CentralProcessor\0` 的 `ProcessorNameString`）——这正是 libuv 取 CPU 型号的路径。
**等价性**：`近似等价`——同：拿 CPU 型号字符串；异：注册表值是**厂商原始串**（含 `(R)`/`(TM)`/多余空格），
Linux `model name` 是内核整理后的串 → 打印可以，**不要用它做断言/分支**。
**迁移方案**：`#if defined(_WIN32)` 分支读注册表（`RegOpenKeyExW` + `RegQueryValueExW`），失败返回 `"unknown"`。

---

### 3.25 `tests/hash`（1 文件 / 2 点）

**统计行**：`等价 2` ｜ 其余 0
**判定理由**：`test_hash_scenarios.cpp:33-37` 已有 `_WIN32`（`<process.h>` 的 `getpid`）；
临时文件用 `std::filesystem::temp_directory_path()`（注释 :6 明说），**不是** `/tmp`。
→ `等价`。**不需改**。

---

### 3.26 `tests/media`（2 文件 / 2 点）

**统计行**：`等价 0` ｜ `近似等价 2` ｜ 其余 0
**判定理由**：2 个文件各 1 点（`test_audio` 的「动态库×1」、`test_h264` 的「POSIX 头×1」）。
- `test_h264.cpp:21` 的 `<sys/wait.h>` **根本没用到**（`std::system` 不需要它，`popen` 在 :114 也只需 `<cstdio>`）
  → 删掉即等价；`std::system("ffmpeg …")` 在 Windows 上调用 `cmd.exe`，语义一致（`system` 返回 `cmd.exe` 的退出码）。
- `test_audio.cpp` 的 `Opus（dlopen）` 与 `PulseAudio 真实采集/播放`（:1050-1132、:1500）是**能力面**问题：
  `dlopen`→`LoadLibraryW` 可迁移；**PulseAudio 在 Windows 不存在** → 场景级 SKIP（用 WASAPI 重写才有意义）。
**代表点**：`dlopen` 加载 Opus
**原代码**（`tests/media/test_audio.cpp:1050-1063` 的采集/播放 + 产品层 `audio.cpp` 的 `dlopen`）
**开源库等价实现**：libuv **1.53.0** `src/win/dl.c:uv_dlopen`（`LoadLibraryW`）/ `uv_dlsym`（`GetProcAddress`）/
`uv_dlclose`（`FreeLibrary`）。
**等价性**：`近似等价`——同：运行时按需加载 + 取符号；异：① `LoadLibraryW` 需要**绝对路径或 PATH 内**，
`dlopen("libopus.so")` 的「按 soname 搜索」在 Windows 上要改成 `opus.dll` 显式名；② 符号名**无 `_` 前缀差异**
（MinGW 下 `extern "C"` 导出名一致，MSVC 也一致——只要 DLL 是 C ABI）。
**迁移方案**：`#if defined(_WIN32)` 用 `LoadLibraryW(L"opus.dll")` + `GetProcAddress(h, "opus_decode")`；
**PulseAudio 场景**：在 Windows 上打印一行 SKIP 原因并 `return 77`（CTest SKIP），
替代方案是用 **PortAudio 19.7.0**（Windows 后端 WASAPI/WDM-KS）或直接 **WASAPI**（`IAudioClient`），
但那是**新功能**不是迁移，不进本次范围。

---

## 4. SKIP 汇总（四要素，7 个文件 / 53 点）

> 另有 **2 个场景级 SKIP**（不单独计点，因为所在文件已按主体判档）：`relay` 的 `splice` 两场景（§3.4）、
> `media` 的 PulseAudio 采集/播放 smoke（§3.26）。

| # | 文件 | 点 | ① 测什么能力 | ② 为什么 Windows 没有 | ③ SKIP 条件 | ④ 替代测试建议 |
|---|---|---:|---|---|---|---|
| 1 | `tests/bench/fiber_vs_thread_memory.cpp` | 18 | fiber 栈 vs 线程的**三视角内存成本**（Rss/Pss/VmSize/VmData + 可创建数） | `Pss` 无 API；`VmSize/VmData` 无语义对应；`/proc/self/smaps_rollup` 无等价；`loadavg` 无等价 | `tests/bench/CMakeLists.txt` 加 `if(NOT WIN32)`；`.sh` 驱动脚本不进 CI | 见 §3.3 要素 4（WorkingSet 差值 + Job Object 提交额 + VMMap 外部口径） |
| 2 | `tests/bench/persistence_bench.cpp` | 8 | 事件流「追加写 + 持久化」的**延迟/吞吐/fsync 策略**对比 | `CLOCK_MONOTONIC_RAW` 无（QPC 可替），但 `VmRSS`/`VmHWM`/`loadavg` 不可替 | 同上 | `FlushFileBuffers` 单独计时；`PeakWorkingSetSize`；`GetSystemTimes` 空闲率门禁 |
| 3 | `tests/bench/debug_overhead.cpp` | 3 | 调试内省开启后的 **RSS 增长**与耗时 | `VmRSS`/`VmHWM` 无精确等价（见 #1） | 同上 | 只保留耗时维度；RSS 用 `PeakWorkingSetSize` 且注明不可与 Linux 对齐 |
| 4 | `tests/bench/concurrency_baseline.cpp` | 1 | 并发基线 + `VmRSS`/`VmHWM` 采样 | 同 #3 | 同上 | 删 RSS 列，保留吞吐列 |
| 5 | `tests/relay/fake_clock_jump.cpp` | 15 | 用 `LD_PRELOAD` 覆盖 `clock_gettime`，把 `CLOCK_REALTIME` 拨 ±1h | PE 无符号插入机制；无 `RTLD_NEXT`；UCRT 的 `clock_gettime` 是模拟实现 | `tests/relay/CMakeLists.txt` 只在 `NOT WIN32` 建 SHARED target | **依赖注入 `FakeMonotonicClock`**（首选）；或 Detours 4.0.1 `DetourAttach` inline hook |
| 6 | `tests/relay/test_lease_clockjump.cpp` | 5 | 租约在墙钟跳变下**仍按单调时钟到期**（REQ-005） | 依赖 #5 的垫片；`dlsym(RTLD_DEFAULT)` 取不到 | 同 #5；且**禁止**在 Windows 上「打印 skipped 后 return 0」（会伪装通过） | 同 #5（依赖注入后本用例可在 Windows 直接跑）；否则 `return 77` |
| 7 | `tests/go_api/test_go_signal.cpp`（部分 3/8） | 3 | `Ignore(SIGUSR1)` / `Reset(SIGUSR1)` / `raise(SIGUSR2)` 的 Go 兼容语义 | Windows 只有 6 个 CRT 模拟信号 + 控制台事件；无 SIGUSR1/2、无跨进程 `kill` | 3 个场景 `#if !defined(_WIN32)` 门控 + **打印 SKIP 行** + 断言「至少跑了 5 个场景」 | 用 `GenerateConsoleCtrlEvent(CTRL_C_EVENT)` + `SetConsoleCtrlHandler` 覆盖 Ignore/Reset；派发器逻辑（多通道/并集）用 SIGINT 覆盖 |
| — | **合计** | **53** | — | — | — | — |

**共性**：`53/373 = 14.2%` 不可迁移，**没有 1 点是「懒得迁」**——全部卡在「Windows 内核/加载器根本不提供该原语」。

---

## 5. 对账（脚本口径，可复跑）

**模块数**：26（`INVENTORY.md`「按模块统计」中状态为 `TODO` 的 `tests/*` 子模块，剔除 `tests/bento`、`tests/os`）。

**点数**：取 INVENTORY 值，逐模块四档之和 = 该模块点数：

| 模块 | INVENTORY 点 | 本文件 等价+近似+SKIP+不需 |
|---|---:|---:|
| storage | 58 | 0+58+0+0 = **58** ✓ |
| rd_net | 48 | 0+48+0+0 = **48** ✓ |
| bench | 37 | 0+6+30+1 = **37** ✓ |
| relay | 31 | 0+11+20+0 = **31** ✓ |
| bufio | 26 | 6+20+0+0 = **26** ✓ |
| debug | 23 | 8+15+0+0 = **23** ✓ |
| distributed | 21 | 3+18+0+0 = **21** ✓ |
| replay | 19 | 3+16+0+0 = **19** ✓ |
| p2p | 17 | 6+11+0+0 = **17** ✓ |
| config | 16 | 15+1+0+0 = **16** ✓ |
| app | 11 | 3+8+0+0 = **11** ✓ |
| compress | 8 | 8+0+0+0 = **8** ✓ |
| go_api | 8 | 0+5+3+0 = **8** ✓ |
| error | 7 | 1+6+0+0 = **7** ✓ |
| json | 7 | 0+7+0+0 = **7** ✓ |
| container | 6 | 0+0+0+6 = **6** ✓ |
| rpc | 6 | 1+5+0+0 = **6** ✓ |
| logging | 4 | 4+0+0+0 = **4** ✓ |
| path | 4 | 4+0+0+0 = **4** ✓ |
| scenarios | 4 | 0+4+0+0 = **4** ✓ |
| encoding | 2 | 2+0+0+0 = **2** ✓ |
| windows | 2 | 2+0+0+0 = **2** ✓ |
| frame | 2 | 2+0+0+0 = **2** ✓ |
| math | 2 | 0+2+0+0 = **2** ✓ |
| hash | 2 | 2+0+0+0 = **2** ✓ |
| media | 2 | 0+2+0+0 = **2** ✓ |
| **合计** | **373** | **70 + 243 + 53 + 7 = 373** ✓ |

**文件数**：10+3+7+3+4+8+4+7+2+4+3+1+1+3+1+2+2+2+1+4+1+1+1+1+1+2 = **79** ✓
（与 INVENTORY 各模块「文件数」之和一致。）

**四档占比**：等价 `18.8%`｜近似等价 `65.1%`｜SKIP `14.2%`｜不需迁移 `1.9%`。

---

## 6. 待重构清单（本文件新发现，**建议追加到 README §8**）

> 都是逐行读代码发现、**Linux 上不报错**但要带到代码阶段的问题。

| # | 问题 | 位置 | 类型 | 优先级 | 发现于 |
|---|---|---|---|---|---|
| 18 | **测试侧也在设 `SO_REUSEADDR`**：Windows 上允许端口劫持，与 README §8 #17 同源，但 #17 只提了产品层 | `tests/rd_net/test_socket.cpp:376`、`:1078` | 正确性 | **P1** | 本文件 §3.2 |
| 19 | **`tests/storage` 整模块 Windows 编不过**：10 个文件全无 `_WIN32` 门，`mkdtemp`/`<unistd.h>`/`<sys/wait.h>` 编译期失败 | `tests/storage/*.cpp`（10 文件 / 58 点） | 构建 | **P1** | 本文件 §3.1 |
| 20 | **`tests/bench` 脚本在 Windows 上静默产出空值**：`cut -f1 /proc/loadavg` 输出空串而不是报错，报告会被「采信」 | `tests/bench/run_debug_overhead.sh:154`、`run_persistence_bench.sh:100`、`run_concurrency_baseline.sh:183` | 正确性 | **P2** | 本文件 §3.3 |
| 21 | **`test_debug_dump` 的 socket 场景在非 Linux 静默消失**：`#if … && defined(__linux__)` 既不跑也不打印 SKIP | `tests/debug/test_debug_dump.cpp:981`（另 :140、:639） | 正确性（测试可信度） | **P2** | 本文件 §3.6 |
| 22 | **`test_lease_clockjump` 在无垫片时「假通过」**：打印 skipped 后 `return 0`，CI 无法区分「跳过」与「通过」 | `tests/relay/test_lease_clockjump.cpp:163` | 正确性（测试可信度） | **P2** | 本文件 §3.4 |
| 23 | **`temp_dir` 逻辑被复制 10+ 遍**：`tests/storage` 10 份 `mkdtemp`、`tests/compress` 1 份、`tests/logging` 1 份、`tests/path` 1 份——修 Windows 要改 13 处 | `tests/storage/*`、`tests/compress/compress_test_support.cpp:84-95` 等 | 重复代码 | **P2** | 本文件 §3.1/§3.12 |
| 24 | **`WaitReadable`/`poll` 替身在两处各写一份**：`tests/rd_net/test_socket.cpp:220-253` 与 `tests/app/test_gateway.cpp`（用裸 `poll`） | 同上 | 重复代码 | **P2** | 本文件 §3.11 |
| 25 | **`tests/path` 缺中文路径用例**：产品 `Abs` 的 ANSI `_getcwd` bug（README #10）因此一直没被测试抓住 | `tests/path/test_path_filepath.cpp` | 测试覆盖 | **P2** | 本文件 §3.19 |
| 26 | **`INVENTORY` 类别误判**：`tests/container` 6 点被归到「文件/POSIX IO」，实际零平台 API（纯逻辑） | `INVENTORY.md` `tests/container` 行 | 文档准确性 | **P3** | 本文件 §3.16 |

---

## 7. 核实结论（2026-11-10 逐项复核）

- ⚠️ **不可验证（refsrc 已丢失）**：`curl 8.5.0 lib/select.c` 的具体函数边界（`Curl_select` 是否已拆 `Curl_pselect`） → `/tmp/refsrc/` 实测不存在（`find / -maxdepth 4 -name 'refsrc*'` 0 命中），仓库 `third_party/` 也无 curl；迁移方案只依赖「curl 用 select 统一 poll 语义」，不依赖函数名。
- ⚠️ **不可验证（refsrc 已丢失）**：libuv 1.53.0 `src/win/tcp.c` 是否在 `uv__tcp_bind` 里设 `SO_EXCLUSIVEADDRUSE` → 同上，源码树不可读；项目内 `rd_net.md` 记录的「libuv 在 Windows 不设 `SO_REUSEADDR`」结论未受影响。
- ✅ **已核实（2026-11-10）**：`go2cpp/config/watch.hpp` 的 Windows 后端是否已实现 `FILE_ACTION_RENAMED_TO` 映射 → 全仓 `grep -rn FILE_ACTION_RENAMED_TO src/ include/` **0 命中**；`src/config/` 实有 `config_codec.cpp`/`config.cpp`/`so_manifest.cpp`/`so_reloader.cpp`，**没有 watch 后端文件** → Windows 后端**确未实现**（`watch.hpp:134` 的 `#if defined(__linux__)` 只保留 Linux 实现，`:139` 的 `#else` 仅 include `<sys/stat.h>`）。
- ✅ **已核实（2026-11-10）**：`go2cpp::os::Pipe` 是否已存在 → **存在**：`include/go2cpp/os/channel.hpp:344` 的 `class Pipe final`。原文「若不存在需新增约 40 行」的前提不成立。
- ⚠️ **不可验证（缺 Windows 运行时；静态已确认存在且可编译）**：`src/concurrency/context_backend_win32.cpp` 是否覆盖 fiber 的**完整切换** → 文件存在且 MinGW 13 交叉 `-fsyntax-only` 零错误；「是否只做了初始化」需读实现 + `test_fiber` 真机，本环境无 Windows 运行栈。
- ⚠️ **不可验证（需产品决策）**：目标平台是否**必须含 Win7** → `tests/rd_net/test_socket.cpp:12-14` 的原文是「`poll` → `select`（Win7 SP1 可用）」，这是**兼容性说明**，不是「项目基线声明」；仓库内无显式平台基线声明，故该结论只能由产品决策确定。
- ✅ **已核实（2026-11-10）**：`tests/bench/ops_bench.cpp` 的「纯逻辑」判断 → `grep -n 'syscall|unistd|fcntl' tests/bench/ops_bench.cpp` **0 处直调**（仅 `:4`/`:337` 两处注释提到 syscall），无 POSIX 头依赖，「纯逻辑」判断成立。
- ✅ **已核实（2026-11-10）**：~~`tests/storage/watch_test.cpp` 是否依赖 inotify~~ → 原文已标「已闭环」，本轮复核确认该条不再构成核实清单。

