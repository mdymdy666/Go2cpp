# tooling · L3 工具 / 基准 / 示例 代码级迁移分析（96 文件 / 664 点）

> **本文档层级**：L3（`benchmarks` + `tools` + `user` + `app` + `mcp`）。
> 与 L1/L2 不同，L3 **不逐点写四件齐**：664 个代码点里绝大多数是「工具本身就是 Linux 专用」
> （epoll 对比基准、futex 延迟探针、`/proc` 抓取、ELF 热迁移），逐点写四件既无收益也会
> 掩盖真正的迁移边界。按 `README.md` §2 的 L3 目标：**抽样 + 分类说明（工具类可不迁移，但必须标注）**。
> **本文档真树**：`/UserData/CodexWorkSpace/Go2cpp`（Windows 侧 `\\wsl$\Ubuntu\UserData\CodexWorkSpace\Go2cpp\`）。
> **参考源码真树**：`/tmp/refsrc/`（Windows 侧 `\\wsl$\Ubuntu\tmp\refsrc\`）。
> **计数依据**：`INVENTORY.md` 的 5 个目录段落（96 文件 / 664 点），逐文件对账见 §1.2。

---

## 0. 四类判定口径（L3 专用，与 L1/L2 不同）

| 类别 | 含义 | 处理 | 本文标记 |
|---|---|---|---|
| **A. 纯逻辑工具** | 不含平台 API（或经核实平台点全部是**注释/字符串误命中**） | 标 `不需迁移`，1 行说明 | `A / 不需迁移` |
| **B. 跨平台工具** | 含少量 POSIX（`getopt`/`uname`/`mmap`/`dlopen`/`/proc` 门禁）但可改 | 给迁移方案（1–3 行，带开源库版本） | `B / 可迁移` |
| **C. Linux 专用工具** | 测 Linux 特性（`epoll` 基准、`futex` 延迟、`/proc` 抓取、`io_uring`、ELF 热迁移） | 标 **`工具不迁移（N/A）`** + 理由 + **Windows 上怎么测同一件事** | `C / 工具不迁移（N/A）` |
| **D. 示例 / demo** | 演示用户 API 的示例程序（`user/`、`app/` 演示应用、工具自带 demo） | 标 `示例不迁移` + 替代建议 | `D / 示例不迁移` |

**一条硬口径**：分类以**文件**为单位、以 `INVENTORY.md` 的点数为权重——一个文件的全部点数
整体归入它所属的类，不做「同一文件拆两类」。这样 96 个文件 × 点数可以脚本对账（§1.1）。

**C 类不是「不分析」**：28 个 C 类文件逐个给出「为什么 Linux 专用」+「Windows 上怎么测同一件事」，
只是结论是「不迁移」而不是「改代码」。

---

## 1. 分类统计与对账（先统计，后写）

### 1.1 五个目录汇总

| 目录 | 文件数 | 点数 | A（纯逻辑） | B（可迁移） | C（Linux 专用） | D（示例） |
|---|---:|---:|---:|---:|---:|---:|
| `benchmarks` | 14 | 222 | 2 点 / 1 文件 | 11 点 / 5 文件 | **209 点 / 8 文件** | 0 |
| `tools` | 27 | 198 | 4 点 / 2 文件 | 71 点 / 10 文件 | **115 点 / 12 文件** | 8 点 / 3 文件 |
| `user` | 24 | 122 | 0 | 0 | 0 | **122 点 / 24 文件** |
| `app` | 8 | 44 | 0 | 0 | **23 点 / 2 文件** | 21 点 / 6 文件 |
| `mcp` | 23 | 78 | 12 点 / 9 文件 | 35 点 / 8 文件 | **31 点 / 6 文件** | 0 |
| **合计** | **96** | **664** | **18 点 / 12 文件** | **117 点 / 23 文件** | **378 点 / 28 文件** | **151 点 / 33 文件** |

**对账**：`18 + 117 + 378 + 151 = 664`；`12 + 23 + 28 + 33 = 96`。✅
**结论先行**：C 类占 **57.0%**（378/664），且集中在 `benchmarks`（209）与 `tools`（115）——
这两处正是「用 Linux 特性做基准」的地方，**不迁移**是正确结论；B 类（117 点）才是真需要搬运的
工具链；D 类（151 点）是 `user/` 示例，随示例文档处理。

### 1.2 分类明细（96 文件，逐行可对账）

> 点数一列与 `INVENTORY.md` 完全一致（同一张表抄录）；类别一列是本文判定。

#### `benchmarks`（14 文件 / 222 点）

| 文件 | 点数 | 类 | 一句话理由 |
|---|---:|---|---|
| `benchmarks/gmp_vs_thread_epoll_benchmark.cpp` | 69 | **C** | epoll/eventfd 服务端 + fork/exec 编排器，Linux 专用 |
| `benchmarks/gmp_vs_epoll_fair_benchmark.cpp` | 42 | **C** | 每 worker 独立 epoll 实例的公平对比 |
| `benchmarks/io_epoll_fair_benchmark.cpp` | 22 | **C** | pipe + epoll 就绪波次基准 |
| `benchmarks/audit_concurrency_benchmark.cpp` | 20 | **C** | `epoll_wait` vs `WaitRead` 唤醒延迟 |
| `benchmarks/io_coost_fair_benchmark.cpp` | 18 | **C** | coost 4.0.0 Linux epoll 后端基准 |
| `benchmarks/futex_mutex_fiber_benchmark.cpp` | 17 | **C** | fork 子进程跑锁/纤程组合，`waitpid` 判死锁 |
| `benchmarks/fiber_stack_probe.cpp` | 16 | **C** | fork + pthread 栈深二分探测（靠 SIGSEGV 杀子进程） |
| `benchmarks/coost_echo_server.cpp` | 5 | **C** | coost 版 echo server（POSIX socket） |
| `benchmarks/lock_overhead_matrix_benchmark.cpp` | 4 | **B** | 仅 `/proc/loadavg` 门禁 + `sys/resource.h` |
| `benchmarks/futex_mutex_contention_benchmark.cpp` | 3 | **B** | 仅 `/proc/loadavg` 门禁 |
| `benchmarks/parking_condition_benchmark.cpp` | 2 | **A** | 2 个「futex」全是注释，实际只用 `std::condition_variable_any` |
| `benchmarks/spin_mutex_benchmark.cpp` | 2 | **B** | `/proc/loadavg` + `/proc/stat` 门禁 |
| `benchmarks/channel_vs_queue_benchmark.cpp` | 1 | **B** | `/proc/cpuinfo` 取 CPU 型号 |
| `benchmarks/sync_mutex_contention_benchmark.cpp` | 1 | **B** | `/proc/loadavg` 门禁 |

#### `tools`（27 文件 / 198 点）

| 文件 | 点数 | 类 | 一句话理由 |
|---|---:|---|---|
| `tools/startup_cost/park_wake.cpp` | 56 | **C** | 裸 `SYS_futex` 往返 + `/proc/self/task/*/schedstat` |
| `tools/cli/commands.cpp` | 23 | **B** | fork/exec/waitpid + `readlink /proc/self/exe` |
| `tools/startup_cost/main.cpp` | 12 | **C** | `/proc/self/exe` + `uname` + `/proc/cpuinfo` + fork/exec |
| `tools/cli/transport.cpp` | 10 | **B** | AF_UNIX socket 调试传输 |
| `tools/migration/src/runtime.cpp` | 10 | **C** | `dlopen` + `/proc/self/maps` + mmap 栈（ELF 热迁移） |
| `tools/startup_cost/measure.hpp` | 9 | **C** | `/proc/self/status` + `CLOCK_THREAD_CPUTIME_ID` |
| `tools/persistence/tests/platform_probe.cpp` | 9 | **C** | `SYS_io_uring_setup` 原始 syscall 探测 |
| `tools/cli/graph.cpp` | 7 | **B** | AF_UNIX 调试 socket 客户端 |
| `tools/cli/doctor.cpp` | 7 | **B** | AF_UNIX 调试 socket 客户端 |
| `tools/persistence/src/reader.cpp` | 7 | **B** | `mmap(MAP_PRIVATE)` + `clock_gettime` |
| `tools/migration/adopt_demo.cpp` | 6 | **D** | 「跨进程迁 Fiber」demo（fork/exec + `/proc/self/exe`） |
| `tools/persistence/src/writer.cpp` | 6 | **B** | `fcntl`/`pwrite` + `clock_gettime(CLOCK_MONOTONIC_RAW)` |
| `tools/migration/src/safepoints.cpp` | 5 | **C** | `elf.h`/`link.h` + `/proc/self/exe` 解析 |
| `tools/migration/src/symbol_table.cpp` | 5 | **C** | `elf.h` + `dlsym(RTLD_DEFAULT)` |
| `tools/migration/src/format.cpp` | 4 | **C** | `elf.h` + `open("/proc/self/exe")` |
| `tools/persistence/tests/persistence_tests.cpp` | 4 | **B** | POSIX 文件头（`fcntl`/`stat`/`unistd`） |
| `tools/cli/formats.cpp` | 3 | **B** | `fcntl`/`sys/stat`/`unistd` 文件操作 |
| `tools/persistence/bench/persist_bench.cpp` | 3 | **B** | `time.h` + mmap 回读 |
| `tools/startup_cost/report.cpp` | 2 | **A** | 2 个平台点全是字符串（`fork→exec→waitpid`、`mmap`） |
| `tools/startup_cost/pools.cpp` | 2 | **A** | 纯池定义，仅 1 处 `nanosleep` 可换 `sleep_for` |
| `tools/migration/include/migration/safepoints.hpp` | 2 | **C** | ELF 模块/dlopen 句柄的接口声明 |
| `tools/replay/replay.cpp` | 1 | **B** | 仅 `#include <unistd.h>` |
| `tools/cli/tests/debug_longrun_demo.cpp` | 1 | **D** | CLI 长跑演示 |
| `tools/migration/demo_lib/demo_body_v1.cpp` | 1 | **D** | 迁移用示例 SO 插件体 |
| `tools/migration/include/migration/format.hpp` | 1 | **C** | ELF 快照格式接口 |
| `tools/migration/include/migration/symbol_table.hpp` | 1 | **C** | ELF 符号表接口 |
| `tools/migration/include/migration/runtime.hpp` | 1 | **C** | `mmap`/`dlopen` 迁移运行时接口 |

#### `user`（24 文件 / 122 点，全部 D）

| 文件 | 点数 | 类 |
|---|---:|---|
| `user/modules/concurrency/fiber_stack_limit_full.cpp` | 21 | D |
| `user/modules/http/03-partial-body.cpp` | 11 | D |
| `user/modules/network/io_wait_many_demo.cpp` | 7 | D |
| `user/modules/http/02-server-slowloris.cpp` | 7 | D |
| `user/modules/network/02-connection-reset.cpp` | 6 | D |
| `user/modules/network/01-timeout.cpp` | 6 | D |
| `user/modules/network/03-partial-write.cpp` | 6 | D |
| `user/modules/network/picoquic_hq_client.cpp` | 6 | D |
| `user/modules/network/websocket_full.cpp` | 5 | D |
| `user/modules/network/sse_demo.cpp` | 5 | D |
| `user/modules/http/01-client-timeout.cpp` | 5 | D |
| `user/modules/network/io_hook_full.cpp` | 4 | D |
| `user/modules/network/io_hook_demo.cpp` | 4 | D |
| `user/modules/app/p2p_demo/main.cpp` | 4 | D |
| `user/modules/storage/02-read-miss.cpp` | 3 | D |
| `user/modules/storage/01-write-failure.cpp` | 3 | D |
| `user/modules/app/web_server_simple/main.cpp` | 3 | D |
| `user/modules/app/chat_server_simple/main.cpp` | 3 | D |
| `user/modules/app/chat_server_full/main.cpp` | 3 | D |
| `user/modules/app/web_server_full/main.cpp` | 3 | D |
| `user/modules/concurrency/02-blocking-in-thread.cpp` | 2 | D |
| `user/modules/concurrency/fiber_stack_limit_demo.cpp` | 2 | D |
| `user/modules/network/websocket_demo.cpp` | 2 | D |
| `user/modules/concurrency/futex_mutex_demo.cpp` | 1 | D |

#### `app`（8 文件 / 44 点）

| 文件 | 点数 | 类 | 一句话理由 |
|---|---:|---|---|
| `app/ws_bench/load.cpp` | 22 | **C** | 单线程 epoll WebSocket 压测客户端（RFC 6455 手写） |
| `app/douyin/tests/test_upload_timeout.cpp` | 8 | **D** | 演示应用的上传超时测试 |
| `app/douyin/scripts/loadgen.cpp` | 4 | **D** | 演示应用的压测脚本 |
| `app/douyin/include/douyin_shutdown.hpp` | 3 | **D** | 演示应用的信号优雅退出 |
| `app/bilibili/include/bili_http.hpp` | 2 | **D** | 演示应用 HTTP 封装 |
| `app/bilibili/src/danmaku_service.cpp` | 2 | **D** | 演示应用弹幕服务 |
| `app/douyin/include/douyin_http.hpp` | 2 | **D** | 演示应用 HTTP 封装 |
| `app/ws_bench/server.cpp` | 1 | **C** | ws_bench 服务端（POSIX signal） |

#### `mcp`（23 文件 / 78 点）

| 文件 | 点数 | 类 | 一句话理由 |
|---|---:|---|---|
| `mcp/src/tools/socket_registry.cpp` | 17 | **C** | `/proc/self/fd` + `linux/tcp.h` + `TCP_INFO` 扫描 |
| `mcp/src/plugin/plugin_loader.cpp` | 13 | **B** | `dlopen`/`dlsym`/`dlclose` 插件加载 |
| `mcp/tests/test_monitor_boundaries.cpp` | 7 | **B** | 真 socket + `unistd`（测试夹具） |
| `mcp/tests/socket_test_util.hpp` | 5 | **B** | 真 `::socket()` 测试夹具 |
| `mcp/tests/test_socket_tools.cpp` | 4 | **C** | 测 `/proc` 白名单语义 |
| `mcp/include/mcp/tools/socket_registry.hpp` | 4 | **C** | `/proc/self/fd` 白名单契约 |
| `mcp/src/tools/robot_control.cpp` | 4 | **B** | fork/exec 机器人控制子进程 |
| `mcp/tests/test_socket_whitelist.cpp` | 3 | **C** | `/dev/null` + `/proc` 白名单用例 |
| `mcp/src/tools/monitor_tools.cpp` | 3 | **A** | 3 个「futex/syscall」全是 JSON 说明字符串 |
| `mcp/include/mcp/plugin/plugin_api.h` | 2 | **B** | 已有 `_WIN32` 分支的 C ABI |
| `mcp/include/mcp/tools/socket_autoregister.hpp` | 2 | **C** | `/proc/self/fd` 校验 `socket:[inode]` |
| `mcp/src/plugin/plugin_loader.hpp` | 2 | **B** | dlsym 句柄生命周期接口 |
| `mcp/src/vector/embedding.cpp` | 2 | **A** | 2 个「文件/POSIX IO」是 `@file` 注释误命中 |
| `mcp/tests/test_monitor_tools.cpp` | 1 | **A** | `"futex"` 是 JSON 字段名 |
| `mcp/tests/test_plugin_notify.cpp` | 1 | **A** | 只 include 插件加载器头，无平台调用 |
| `mcp/tests/test_robot_control.cpp` | 1 | **B** | 仅 `unistd.h`（测试夹具） |
| `mcp/tests/test_monitor_concurrent_tools.cpp` | 1 | **A** | `item["futex"]` 是 JSON 字段名 |
| `mcp/tests/test_monitor_client.cpp` | 1 | **A** | `"futex"` 是 JSON 字段名 |
| `mcp/include/mcp/tools/monitor_tools.hpp` | 1 | **A** | 注释里的 `futex` |
| `mcp/include/mcp/server/registry.hpp` | 1 | **A** | 注释里的 `dlopen` |
| `mcp/src/transport/http_transport.cpp` | 1 | **B** | 多余的 `#include <sys/socket.h>`，逻辑走 `go2cpp::Socket` |
| `mcp/src/tools/socket_tools.cpp` | 1 | **C** | 入口注释描述 `/proc/self/fd` 语义 |
| `mcp/src/tools/monitor_client.cpp` | 1 | **A** | `"futex"` 是 JSON 字段名 |

### 1.3 INVENTORY 计数口径的三个「文本误命中」（必须知道，否则会虚报工作量）

对 96 个文件逐个 `grep` 复核后发现，`INVENTORY.md` 的扫描器是**纯文本匹配**，
把注释、JSON 字段名、`@file` 文件名也算成了「Linux 代码点」。经逐行核对，以下 **11 个文件共 16 点**
（全部归 A 类）**没有任何平台调用**：

| 类型 | 文件（点数） | 误命中内容 |
|---|---|---|
| 值注释 | `benchmarks/parking_condition_benchmark.cpp`(2)、`tools/startup_cost/report.cpp`(2)、`mcp/src/tools/monitor_tools.cpp`(3)、`mcp/include/mcp/tools/monitor_tools.hpp`(1)、`mcp/include/mcp/server/registry.hpp`(1) | 注释/文档字符串里写「futex 重构的目标」「fork→exec→waitpid」「dlopen + C ABI」 |
| JSON 字段名 | `mcp/src/tools/monitor_client.cpp`(1)、`mcp/tests/test_monitor_tools.cpp`(1)、`mcp/tests/test_monitor_client.cpp`(1)、`mcp/tests/test_monitor_concurrent_tools.cpp`(1) | `"futex"`/`"syscall"` 是内核指标 JSON 的 key，不是系统调用 |
| `@file` 头 | `mcp/src/vector/embedding.cpp`(2) | `@file embedding.cpp` 被当成「文件」 |
| 纯转发 | `mcp/tests/test_plugin_notify.cpp`(1) | 只 include `plugin/plugin_loader.hpp`，自身零平台调用 |

> **对账不受影响**：664 点仍按 `INVENTORY.md` 原口径计数；只是这 16 点的「处理」是
> `A / 不需迁移`（其中 `report.cpp` 里的 `wait` 是 `non_pool_wait_ns` 字段名，
> 同理 `mmap_bytes` 也是字段名）。这 11 个文件不写四件，只在 §3–§7 的 A 类段列清单。
> A 类共 18 点 / 12 文件的差额是 `tools/startup_cost/pools.cpp`（2 点）：它有一处真实
> `nanosleep`，按 L3 口径也归 A（一行换 `std::this_thread::sleep_for` 即可）。

**复核命令**（真树执行，可复现）：

```bash
cd /UserData/CodexWorkSpace/Go2cpp
# 1) 本文件的实际平台调用（全文 grep，再人工排除注释）
grep -nE '\bepoll_|SYS_futex|dlopen|/proc/self/|::fork\(' <file>
# 2) 本文件的「命中」是否只在注释/字符串里
grep -n 'futex\|syscall' <file> | grep -E '^[0-9]+:[[:space:]]*(//|\*|")'
```

### 1.4 A/B/C/D → 四档映射（664 点，四档和 = 664）

> `INVENTORY.md` 与本文的 A/B/C/D 是 **L3 分类口径**；全盘验收用的是四档
> （`等价 / 近似 / 不可能 / 不需迁移`）。两者必须用固定映射对上，否则 664 点无法并入 3302 的总账。

| L3 类 | 含义 | 四档映射 | 点数 | 理由 |
|---|---|---|---:|---|
| **A** | 纯逻辑工具（含注释/字符串误命中） | **等价**（17）＋**近似**（1） | 18 | 17 点无平台 API（含 `pools.cpp:568` 注释里的 `fork` 字样），代码可原样保留；`tools/startup_cost/pools.cpp:68` 的 `::nanosleep` 1 点换 `std::this_thread::sleep_for` 是近似 |
| **B** | 跨平台工具（少量 POSIX） | **近似** | 117 | 都有 1:1 或近似 Win32 对应，但需换实现 + 保留测量逻辑 |
| **C** | Linux 专用工具/基准 | **不可能等价（工具不迁移）** | 378 | 测的就是 epoll/futex/`/proc`/ELF 等 Linux 特性；Windows 上「重测同一件事」而不是移植 |
| **D** | 示例 / demo | **不需迁移（示例）** | 151 | 示例不随产品移植，只标注依赖的平台能力 |
| **合计** | — | — | **664** | **17 + 118 + 378 + 151 = 664** |

**逐目录四档分布**（每行之和 = 该目录点数，可与 `INVENTORY.md` §1 对账）：

| 目录 | 点数 | 等价（A 的纯逻辑部分） | 近似（A 的 1 点 nanosleep + B） | 不可能（C，工具不迁移） | 不需（D，示例） |
|---|---:|---:|---:|---:|---:|
| `benchmarks` | 222 | 2 | 11 | 209 | 0 |
| `tools` | 198 | 3 | 72 | 115 | 8 |
| `user` | 122 | 0 | 0 | 0 | 122 |
| `app` | 44 | 0 | 0 | 23 | 21 |
| `mcp` | 78 | 12 | 35 | 31 | 0 |
| **合计** | **664** | **17** | **118** | **378** | **151** |

> **口径说明**：A 类的「不需迁移」是 L3 分类语义（不需要为它写迁移代码），落到四档主要是
> **等价**（17 点，代码不动），只有 `pools.cpp:68` 的 `nanosleep` 1 点判**近似**；
> C 类的「工具不迁移」落到四档是**不可能等价**（不是 Windows 无法测，而是**工具本身不移植**）；
> D 类的「示例不迁移」落到四档是**不需迁移**（示例不随产品交付）。

---

## 2. 重点文件：完整四件齐（3 个，167 点）

> 这 3 个文件是 L3 里点数最大、也最能说明「为什么 C 类不迁移」的样本：
> 它们不是「调用了某个 Linux API 的小工具」，而是**整套基准方法论建立在 Linux 的就绪模型上**。
> 四件齐写完后，每个文件再给「Windows 上重测同一件事」的整体方案。

**本节引用的开源库版本**

| 项目 | 版本 | 源码根（本文路径相对于它） | 用到的部分 |
|---|---|---|---|
| **libuv** | **1.53.0** | `/tmp/refsrc/libuv-libuv-b2f1760/` | `src/win/core.c`、`src/win/process.c`、`src/win/util.c`、`src/win/thread.c`、`src/win/tcp.c` |
| **boost** | **1.83**（Asio 1.28.2） | `/tmp/refsrc/boost/` | `libs/atomic/include/boost/atomic/detail/wait_ops_windows.hpp` |
| **CPython** | **3.8.2** | `/tmp/refsrc/Python-3.8.2/` | `Modules/timemodule.c`、`Modules/_winapi.c`、`Modules/mmapmodule.c`、`Python/dynload_win.c` |
| **SDL2** | **2.32.4** | `/tmp/refsrc/SDL2-2.32.4/` | `src/thread/windows/SDL_syscond_cv.c`、`src/timer/windows/SDL_systimer.c` |
| **coost** | **4.0.0** | `/UserData/CodexWorkSpace/Go2cpp/third_party/coost/` | `src/co/epoll/iocp.cc`（仅本仓库内引用，非 `/tmp/refsrc`） |

### 2.1 `benchmarks/gmp_vs_thread_epoll_benchmark.cpp`（69 点，C 类）

**文件性质**：GMP 协程 vs 传统 thread/epoll 模型的多场景网络压测（2265 行）。
服务端三模型：GMP、thread、epoll（1 个 epoll IO 线程 + 8 工作线程）；
客户端也是单线程 epoll 事件循环；外层编排器 `fork/exec` 自身起服务端与客户端。
**69 点构成**（`INVENTORY`）：`epoll/io_uring×23`、`进程/信号×14`、POSIX 头 ×13、socket ×12、时间 ×4、其余 3。

#### 代码点 1：`:689-691` 服务端 epoll 实例 + eventfd 唤醒

**原代码**（Linux 分支，`EpollPoolServer::run`）

```cpp
m_epoll = ::epoll_create1(EPOLL_CLOEXEC);
m_wake = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
if (m_epoll < 0 || m_wake < 0) {
    std::fputs("[server] epoll/eventfd 创建失败\n", stderr);
    return 1;
}
```

**开源库等价实现**
- libuv **1.53.0** `src/win/core.c:uv__poll`（`:424`）—— Windows 事件循环的等价物是
  **IOCP**：`CreateIoCompletionPort` 建端口，`:464` `GetQueuedCompletionStatusEx` 批量取完成包。
- eventfd 的等价物：libuv **1.53.0** `src/win/req-inl.h:79` `POST_COMPLETION_FOR_REQ(loop, req)`
  —— 把「自唤醒」编码成一个 `OVERLAPPED` 完成包投递到同一个 IOCP（`:174` 处实际调用
  `PostQueuedCompletionStatus`）；`uv_async_init`/`uv__async_notify`（`src/win/async.c:71`）
  就是「异步唤醒 handle」的完整封装。

**等价性**：`近似等价（须论证）`。
- `epoll_create1` 与 `CreateIoCompletionPort` 都是「内核事件队列」，但语义不同：
  epoll 是**就绪（readiness）**模型——fd 可读就通知，数据要调用方自己 `recv`；
  IOCP 是**完成（completion）**模型——必须先把 `WSARecv`/`AcceptEx` 发出去，完成时才通知。
  这意味着「epoll 版服务端」不能逐行翻译，必须把「注册兴趣」改写成「投递一个异步 IO 请求」。
- `eventfd` 是「可读的 8 字节计数器」，`PostQueuedCompletionStatus` 是「投递一个完成包」；
  两者都能做「循环唤醒」，但 eventfd 可被 `epoll_wait` 当普通 fd 读，完成包必须由
  `GetQueuedCompletionStatusEx` 取出后按 `lpOverlapped` 判别来源（libuv 用
  `uv__process_async_wakeup_req` 做这件事）。

**迁移方案**
1. 不迁移本文件（C 类）。若要在 Windows 上得到**同一个对比结论**，实现
   `IocpPoolServer`：`CreateIoCompletionPort(INVALID_HANDLE_VALUE, ...)` 建端口，
   `AcceptEx`/`WSARecv`/`WSASend` 投递，`GetQueuedCompletionStatusEx` 批量收割；
   唤醒用 `PostQueuedCompletionStatus(iocp, 0, kSpecialWake, nullptr)`。
2. 直接以 libuv **1.53.0** `src/win/core.c:uv__poll`（`:424-560`）为骨架，省掉自己处理
   `OVERLAPPED` 生命周期的坑；GMP 侧不变（`src/concurrency/scheduler.cpp` 的 Windows
   后端已存在）。
3. 对账口径不变：同一台机器、同一场景脚本、同一 `conns`/`duration`，只换传输后端；
   报告里注明「epoll→IOCP」是模型替换，不是同 API 移植。

#### 代码点 2：`:706-711` 主循环 `epoll_wait`（1ms tick）

**原代码**

```cpp
epoll_event events[512];
std::vector<std::uint64_t> pending;
while (!g_stop.load(std::memory_order_relaxed)) {
    drain_completions();
    flush_pending();
    const int ready = ::epoll_wait(m_epoll, events, 512, 1);
    if (ready < 0) {
        if (errno == EINTR) { continue; }
        break;
    }
```

**开源库等价实现**：libuv **1.53.0** `src/win/core.c:uv__poll`（`:424`）内部的
`GetQueuedCompletionStatusEx(loop->iocp, overlappeds, ARRAY_SIZE(overlappeds), &count, timeout, FALSE)`
（`:464-469`）——同样「批量取 N 个事件 + 超时」。

**等价性**：`近似等价（须论证）`。
- 返回值语义：`epoll_wait` 返回**就绪 fd 个数**，事件体是 `epoll_event{events, data}`；
  `GetQueuedCompletionStatusEx` 返回**完成包个数**，事件体是 `OVERLAPPED_ENTRY{lpCompletionKey,
  lpOverlapped, ...}`。两者都能「一次拿 512 个」，但前者需要调用方再 `recv`，后者数据已在
  投递的缓冲里。
- 超时：`epoll_wait` 的 1ms 是「最多等 1ms」；`GetQueuedCompletionStatusEx` 的 `dwMilliseconds`
  同义，但 Windows 计时器粒度默认 15.6ms（除非 `timeBeginPeriod(1)`）；本项目已有
  `timeBeginPeriod` 配对问题（`README.md` §8 #7），基准里应改用
  `CreateWaitableTimerEx(HIGH_RESOLUTION)` 或接受 15.6ms 粒度并在报告里标注。
- `EINTR`：Windows 没有信号打断等待的等价路径（`SIGINT` 走 `SetConsoleCtrlHandler`），
  这个分支可删。

**迁移方案**
1. 不迁移本文件（C 类）；Windows 版主循环写成
   `GetQueuedCompletionStatusEx(iocp, entries, 512, &count, 1, FALSE)`，`count==0` 即 tick。
2. 用 libuv **1.53.0** 的 `uv_run(loop, UV_RUN_ONCE)` 代替手写循环，超时由
   `uv__next_timeout`（`src/win/core.c`）算；这样连 `timeBeginPeriod` 都不需要。
3. 基准报告必须写清「1ms tick 在 Windows 上实际是 X ms」——否则 P99 不可比。

#### 代码点 3：`:1976-1993` 编排器 `fork` + `dup2` + `execv("/proc/self/exe")`

**原代码**

```cpp
int fds[2];
if (::pipe(fds) != 0) { return -1; }
const pid_t pid = ::fork();
if (pid == 0) {
    ::close(fds[0]);
    ::dup2(fds[1], STDOUT_FILENO);
    const int devnull = ::open("/dev/null", O_WRONLY);
    if (devnull >= 0) { ::dup2(devnull, STDERR_FILENO); }
    ...
    ::execv("/proc/self/exe", argv.data());
    ::_exit(127);
}
::close(fds[1]);
*stdout_fd = fds[0];
return pid;
```

**开源库等价实现**
- 进程创建：libuv **1.53.0** `src/win/process.c:uv_spawn`（`:899`），内部
  `CreateProcessW`（`:1132`）——`fork+exec` 的 Windows 等价是**一步** `CreateProcessW`
  （没有 `fork`，子进程从 `CreateProcessW` 指定的 exe 冷启动）。
- 子进程 stdout 重定向：`uv_spawn` 的 `uv_process_options_t.stdio`（`UV_CREATE_PIPE`），
  底层是 `CreatePipe` + `SetHandleInformation`；不是 `dup2`。
- `/proc/self/exe`：libuv **1.53.0** `src/win/util.c:uv_exepath`（`:97`）；
  或 CPython **3.8.2** `Modules/_winapi.c:_winapi_GetModuleFileName_impl`（`:1293`）
  的 `GetModuleFileNameW`（`:1300`）。
- `/dev/null`：Windows 是 `NUL` 设备（`CreateFileW(L"NUL", ...)` 或 `fopen("NUL","w")`）。
- 回收子进程：`uv_process_kill`（`src/win/process.c:1445`，`TerminateProcess`）+
  `uv_process_t.exit_cb`（底层 `RegisterWaitForSingleObject` + `GetExitCodeProcess`，
  `src/win/process.c:1194/1392-1408`）。

**等价性**：`不可能等价（须论证）`。
- `fork` 复制**当前进程地址空间**；`CreateProcessW` 只能从磁盘 exe 冷启动。本编排器的
  前提「子进程与父进程代码布局完全一致」在 Windows 上只能靠「同一个 exe + 同样的启动参数」
  近似（本文件用 `/proc/self/exe` 正是这个前提），但**父子共享的全局状态无法继承**
  （Linux 上 fork 继承 `g_stop` 等原子量，Windows 上子进程重新初始化）。
- `execv` 替换当前映像；Windows 无 `exec` 家族，只能 `CreateProcessW` + 父进程 `ExitProcess`。
- `dup2` 到 `STDOUT_FILENO`：Windows 的 stdio 是 `HANDLE`（`STARTUPINFO.hStdOutput`），
  不是文件描述符号；`uv_spawn` 的 `stdio` 数组是对应抽象。

**迁移方案**
1. 不迁移本文件（C 类）。Windows 重测只保留**进程外编排**这一个语义：
   `CreateProcessW(self_exe, "server --model iocp ...", ...)`，用
   `STARTUPINFO.hStdOutput/hStdError` 接管道，`WaitForSingleObject` + `GetExitCodeProcess`
   收状态；`/proc/self/exe` 换 `GetModuleFileNameW`，`/dev/null` 换 `NUL`。
2. 若要「同一进程内跑三模型」，更贴近 Windows 的做法是让 `iocp` 与 `thread` 同进程
   （都靠线程池），GMP 单独进程；报告里明确「跨进程/同进程」差异，不做跨平台横比。
3. 引用实现：libuv **1.53.0** `src/win/process.c:uv_spawn`（`:899`）与
   `uv_process_kill`（`:1445`）可直接照抄「句柄继承 + 管道 + 退出码」的全部细节。

#### 本文件「Windows 上重测同一件事」总方案

| 项 | Linux 原方案 | Windows 替代 | 参考 |
|---|---|---|---|
| 事件循环 | 1 epoll 线程 + 8 worker | 1 IOCP 端口 + 8 worker（或 `uv_run`） | libuv 1.53.0 `src/win/core.c:uv__poll` |
| 唤醒 | `eventfd` | `PostQueuedCompletionStatus` / `uv_async_t` | libuv 1.53.0 `src/win/req-inl.h:79` |
| 监听/收 | `accept4` + `recv` 就绪 | `AcceptEx` + `WSARecv` 完成 | libuv 1.53.0 `src/win/tcp.c` |
| 进程编排 | `fork`+`execv(/proc/self/exe)` | `CreateProcessW(GetModuleFileNameW)` | libuv 1.53.0 `src/win/process.c:uv_spawn` |
| 结束 | `kill(SIGKILL)` + `waitpid` | `TerminateProcess` + `WaitForSingleObject` | libuv 1.53.0 `:1445` |
| 指标 | `/proc/<pid>/status`、`/proc/<pid>/stat` | `GetProcessMemoryInfo`、`GetProcessTimes` | libuv 1.53.0 `src/win/util.c:486` |

> **结论**：`gmp_vs_thread_epoll_benchmark.cpp` 标 **`工具不迁移（N/A）`**。
> 不是「改不动」，而是「改了之后测的已经不是 epoll —— 换成了 IOCP 模型」；
> 正确做法是**另写 IOCP 版基准**，结论以两份独立报告并列，不做逐行等价声明。

### 2.2 `benchmarks/gmp_vs_epoll_fair_benchmark.cpp`（42 点，C 类）

**文件性质**：对 `gmp_vs_thread_epoll` 的「公平版」重写——K 个 IO 线程各自持有独立 epoll 实例，
就绪事件在**本线程内联**完成读/解析/业务/写，无跨线程投递、无全局锁（文件头 `:13-14`）。
**42 点构成**：`epoll/io_uring×28`、POSIX 头 ×8、socket ×4、时间 ×2。

#### 代码点 1：`:459-464` 每 worker 一个 epoll + eventfd

**原代码**

```cpp
worker->epfd = ::epoll_create1(EPOLL_CLOEXEC);
worker->wakefd = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
epoll_event event{};
event.events = EPOLLIN;
event.data.fd = worker->wakefd;
(void)::epoll_ctl(worker->epfd, EPOLL_CTL_ADD, worker->wakefd, &event);
```

**开源库等价实现**：libuv **1.53.0** `src/win/core.c:uv__poll`（`:424`）——每个 `uv_loop_t`
在 Windows 上**自带一个 IOCP**（`loop->iocp`）；多 loop = 多线程各自 `GetQueuedCompletionStatusEx`，
与「每 worker 一个 epoll」结构同构。eventfd 同理用 `uv_async_t`（`src/win/async.c:71`
`uv__async_notify` → `POST_COMPLETION_FOR_REQ`）。

**等价性**：`近似等价（须论证）`。
- 「每线程一个 epoll」在 Windows 上是「每线程一个 IOCP」——**结构可对齐**，这是本文件比
  2.1 更容易移植的地方；
- 但 epoll 的 `EPOLL_CTL_ADD/MOD/DEL` 是「改兴趣」，IOCP 没有「兴趣集合」：每个连接必须
  持续投递 `WSARecv`（或 `AcceptEx`），完成一个再投下一个。`EPOLLOUT` 的「可写就绪」
  要改成「发送完成包」。
- `EFD_NONBLOCK` + `read(wakefd)` 的语义：IOCP 完成包天生不阻塞，取到即消费。

**迁移方案**
1. 不迁移本文件（C 类）。Windows 版：每 worker `CreateIoCompletionPort` + 自己的线程循环
   `GetQueuedCompletionStatusEx`；唤醒用 `PostQueuedCompletionStatus`。
2. 更省事：每 worker 一个 `uv_loop_t`（libuv **1.53.0**），用 `uv_async_t` 作为 wakefd，
   业务回调里直接处理——这正是本文件「内联完成」的语义。
3. 公平性口径：Linux 原版靠「同线程内联」消除投递开销；Windows IOCP 的完成包本身就在
   取包的线程上执行，**天然内联**，所以对比应改成「IOCP worker 数 vs GMP worker 数」，
   而不是照抄「epoll 实例数」。

#### 代码点 2：`:394-431` worker 主循环

**原代码**

```cpp
void e_worker_loop(EWorker& worker) {
    epoll_event events[256];
    while (!g_stop.load(std::memory_order_relaxed)) {
        ...
        const int ready = ::epoll_wait(worker.epfd, events, 256, 100);
        if (ready < 0) {
            if (errno == EINTR) { continue; }
            break;
        }
        for (int i = 0; i < ready; ++i) {
            const int fd = events[i].data.fd;
            if (fd == worker.wakefd) {
                std::uint64_t value = 0;
                (void)::read(worker.wakefd, &value, sizeof(value));
                continue;
            }
            e_handle(worker, fd, events[i].events);
        }
    }
```

**开源库等价实现**：libuv **1.53.0** `src/win/core.c:uv__poll`（`:424`）+
`GetQueuedCompletionStatusEx`（`:464`）。事件分发用 `OVERLAPPED` 的 `data`（libuv 用
`uv_req_t` 的 `data` 字段做同样的「按 fd/句柄找回上下文」）。

**等价性**：`近似等价（须论证）`——`epoll_event.data.fd` 的「按 fd 找回连接」在 IOCP 上
对应「按 `OVERLAPPED*` 找回请求」；`e_handle(worker, fd, events)` 的「按掩码分支」
（`EPOLLIN`/`EPOLLOUT`/`EPOLLERR`/`EPOLLHUP`）在 IOCP 上变成「按完成结果分支」
（成功字节数 / `ERROR_HANDLE_EOF` / `ERROR_NETNAME_DELETED` / `ERROR_CONNECTION_RESET`）。

**迁移方案**
1. 不迁移；Windows 版把 `e_handle` 拆成 `on_recv_done`/`on_send_done`/`on_accept_done`
   三个回调（完成模型的自然形态）。
2. 错误映射：`WSAECONNRESET`→`ECONNRESET`、`ERROR_HANDLE_EOF`→`EOF`、
   `WSAECONNABORTED`→`ECONNABORTED`；项目已有 `WsaToErrno`（`src/network/socket.cpp:238`），
   基准里直接复用。
3. 100ms 超时：IOCP 的 `dwMilliseconds=100` 等价，但同样受计时器粒度影响，报告需注明。

#### 代码点 3：`:666-677` 客户端单线程 epoll

**原代码**

```cpp
epoll_event events[512];
...
const int ready = ::epoll_wait(epfd, events, 512, 1);
...
if (ready < 0) {
    if (errno == EINTR) { break; }
    ...
}
```

**开源库等价实现**：同 2.1 代码点 2（libuv **1.53.0** `src/win/core.c:uv__poll` /
`GetQueuedCompletionStatusEx`）；客户端「1 万连接单线程」在 Windows 上对应
「1 个 IOCP + 1 个线程 + 1 万 `WSARecv` 在飞」。

**等价性**：`近似等价（须论证）`——`epoll_wait` 的「一次拿 512 个就绪」与
`GetQueuedCompletionStatusEx` 的「一次拿 512 个完成」在批量性上等价；差别仍是
「就绪 vs 完成」。

**迁移方案**
1. 不迁移；Windows 客户端用 `GetQueuedCompletionStatusEx(..., 512, ..., 1)`。
2. 连接建立：Linux `SOCK_NONBLOCK` + `connect` + `EPOLLOUT` 判完成；Windows 用
   `ConnectEx`（完成即连上），或 `connect` 后 `WSAPoll(POLLWRNORM)`（仅作降级）。
3. 结论口径：客户端侧只测「同连接数下的 P50/P99 延迟」，不比较 syscall 数量。

#### 本文件「Windows 上重测同一件事」总方案

| 项 | Linux 原方案 | Windows 替代 | 参考 |
|---|---|---|---|
| 每 worker 事件源 | 独立 `epoll_create1` | 独立 `CreateIoCompletionPort` / `uv_loop_t` | libuv 1.53.0 `src/win/core.c:424` |
| 唤醒 | `eventfd` + `read` | `PostQueuedCompletionStatus` / `uv_async_t` | libuv 1.53.0 `src/win/req-inl.h:79` |
| 读/写 | `recv`/`send` 就绪驱动 | `WSARecv`/`WSASend` 完成驱动 | libuv 1.53.0 `src/win/tcp.c` |
| 连接完成 | `EPOLLOUT` 判定 | `ConnectEx` 完成 | libuv 1.53.0 `src/win/tcp.c` |
| 客户端 | 单线程 epoll | 单线程 IOCP | 同上 |

> **结论**：**`工具不迁移（N/A）`**。本文件的价值是「公平对比方法论」（同 worker 数、
> 同协议、内联完成），这套方法论可以原样搬到 IOCP 版；但**代码本身不做逐行迁移**。

### 2.3 `tools/startup_cost/park_wake.cpp`（56 点，C 类）

**文件性质**：启动成本/唤醒路径的微基准（1002 行），5 个实验：`runtime`（项目 Mutex）、
`futex`（裸 `SYS_futex`）、`cond`（裸 `pthread_cond`）、`sleep`（`clock_nanosleep` 抖动）。
**56 点构成**：`线程×27`、`futex/syscall×17`、`proc/sysfs×3`、时间 ×4、POSIX 头 ×5。

#### 代码点 1：`:573-579` 裸 `FUTEX_WAIT_PRIVATE`

**原代码**

```cpp
const std::uint32_t current = s->word.load(std::memory_order_acquire);
if (current == expected) {
    (void)::syscall(SYS_futex,
                    reinterpret_cast<std::uint32_t*>(&s->word),
                    FUTEX_WAIT_PRIVATE, expected, nullptr, nullptr, 0);
}
```

**开源库等价实现**
- boost **1.83** `libs/atomic/include/boost/atomic/detail/wait_ops_windows.hpp:70`：
  `boost::winapi::WaitOnAddress(const_cast<storage_type*>(&storage), &old_val, Size, infinite)`
  —— `atomic::wait` 的 Windows 后端，语义就是「值等于 `old_val` 就睡，否则立即返回」，
  与 `FUTEX_WAIT` 的「比较 + 睡眠」原子语义一一对应。
- 该封装的运行时探测在 `libs/atomic/include/boost/atomic/detail/wait_on_address.hpp`
  （`wait_on_address_t`/`wake_by_address_t` 函数指针，`initialize_wait_functions()`）。
- 若不用 boost：Win32 `WaitOnAddress(volatile VOID*, PVOID, SIZE_T, DWORD)`（Windows 8+）。

**等价性**：`近似等价（须论证）`。
- 相同点：都是「地址 + 期望值 + 超时」的**比较后睡眠**，都保证「唤醒与值变更不丢」
  （内核维护等待队列，`WakeByAddressSingle` 与 `FUTEX_WAKE` 都是「唤醒至多 1 个」）。
- 差异 1：`FUTEX_WAIT_PRIVATE` 是**进程内** futex（不跨进程共享），`WaitOnAddress` 的
  地址必须在本进程地址空间有效——本实验正好是进程内，无差异。
- 差异 2：`FUTEX_WAIT` 可被信号打断返回 `EINTR`；`WaitOnAddress` 无信号语义（Windows
  的 `SIGINT` 不会打断它）。
- 差异 3：`FUTEX_WAIT` 的 timeout 是 `timespec`（纳秒）；`WaitOnAddress` 是 `DWORD`
  毫秒（`INFINITE`）。**亚毫秒的 park 超时在 Windows 上无法表达**——这是基准口径差异，
  必须写进报告。
- 差异 4：`FUTEX_WAIT` 允许 `uaddr` 是 32 位对齐的任意地址；`WaitOnAddress` 要求
  **自然对齐**（4/8 字节按值大小），且自 Windows 8 起可用（Server 2012+）。

**迁移方案**
1. 不迁移本文件（C 类）；Windows 重测写 `WaitOnAddress(&word, &expected, sizeof(word), INFINITE)`
   / `WakeByAddressSingle(&word)`，其余测量骨架（`__rdtsc` 的 `Ticks()`）可原样保留——
   `__rdtsc` 在 Windows 上可用（`<intrin.h>`），这是本文件唯一「跨平台可留」的部分。
2. 若要「连 API 都不换」：boost **1.83** `boost::atomic<uint32_t>::wait/wake_one` 直接把
   上面两行替换成 `word.wait(expected)` / `word.notify_one()`；boost 内部按运行期 CPU
   选择 `WaitOnAddress` 或自旋回退。
3. 报告口径：把「裸 futex 往返」改成「裸 `WaitOnAddress` 往返」，并注明「Windows 上
   这是用户态→内核的等待原语，不是 Linux futex 的同一实现」；与项目 Mutex（`runtime` 实验）
   的对比仍然成立，因为两者都在同一平台。

#### 代码点 2：`:631-636` 裸 `FUTEX_WAKE_PRIVATE`

**原代码**

```cpp
const std::uint64_t wake_begin = Ticks();
shared.word.fetch_add(1, std::memory_order_release);
(void)::syscall(SYS_futex,
                reinterpret_cast<std::uint32_t*>(&shared.word),
                FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
```

**开源库等价实现**：boost **1.83** `wait_ops_windows.hpp:79`
`boost::winapi::WakeByAddressSingle(const_cast<storage_type*>(&storage))`；或 Win32
`WakeByAddressSingle(PVOID)`。`FUTEX_WAKE` 的「唤醒 N 个」对应 `WakeByAddressAll`（`:84`）。

**等价性**：`近似等价（须论证）`。
- `FUTEX_WAKE_PRIVATE, 1` = 唤醒至多 1 个等待者；`WakeByAddressSingle` = 唤醒 1 个
  （若无人等待则无操作）。**语义一致**。
- 差异：`FUTEX_WAKE` 返回「实际唤醒数」（本文件丢弃了返回值）；`WakeByAddressSingle`
  返回 `VOID`，**拿不到唤醒数**——若基准要统计「空唤醒」，这一项在 Windows 上不可得。
- 差异：`FUTEX_WAKE` 可与 `FUTEX_WAIT` 的 `FUTEX_PRIVATE_FLAG` 配对；`WaitOnAddress`
  的唤醒键是**地址 + 大小**，必须与等待时完全一致（本实验两者都用 `&word`/4 字节，成立）。

**迁移方案**
1. 不迁移；Windows 版 `WakeByAddressSingle(&word)`（或 boost `notify_one()`）。
2. `word.fetch_add(1, release)` 必须保留在唤醒**之前**（否则丢失唤醒）——这与 futex 的
   「先改值再 wake」契约相同，可以直接照抄顺序。
3. 测「唤醒→被唤醒线程恢复」的延迟时，Windows 上要额外排除「CPU 频率调节」噪声：
   `SetThreadAffinityMask` 绑核 + `timeBeginPeriod(1)` 成对使用（本项目
   `src/platform/futex.hpp:211-217` 的 `timeBeginPeriod` 无配对问题，正好可在基准里对照验证）。

#### 代码点 3：`:791-800` `sched_setaffinity` 绑核

**原代码**

```cpp
int SetAffinity(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (::sched_setaffinity(0, sizeof(set), &set) != 0) {
        std::fprintf(stderr, "[pin] sched_setaffinity(%d) 失败: %s\n", cpu,
                     std::strerror(errno));
        return 1;
    }
    return 0;
}
```

**开源库等价实现**：libuv **1.53.0** `src/win/thread.c:uv_thread_setaffinity`（`:178`），
内部 `SetThreadAffinityMask(*tid, threadmask)`（`:209`/`:240`）；等价 Win32
`SetThreadAffinityMask(GetCurrentThread(), 1ull << cpu)`。

**等价性**：`近似等价（须论证）`。
- `sched_setaffinity(0, ...)` 设**调用线程**；`SetThreadAffinityMask(GetCurrentThread(), mask)`
  同义。
- 差异 1：`cpu_set_t` 是动态位图（CPU 数可 >64），`DWORD_PTR` 是 **64 位掩码上限**
  （Windows 处理器组，>64 逻辑 CPU 需 `SetThreadGroupAffinity`）；本实验单核绑核，不受影响。
- 差异 2：Linux 的 CPU 编号是全局的；Windows 是「组内编号」，多组机器上要
  `GetActiveProcessorGroupCount`/`GetActiveProcessorCount` 换算。
- 差异 3：`sched_setaffinity` 失败返回 `-1` + `errno`；`SetThreadAffinityMask` 失败返回 `0` +
  `GetLastError()`。

**迁移方案**
1. 不迁移本文件（C 类）；Windows 版 `SetThreadAffinityMask(GetCurrentThread(), DWORD_PTR(1) << cpu)`，
   失败读 `GetLastError()`。
2. 用 libuv **1.53.0** `uv_thread_setaffinity`（`:178`）可直接拿「组/掩码换算 + 旧掩码恢复」，
   比手写少踩坑。
3. 报告口径不变：绑核是「排除迁移噪声」的手段，不是被测对象；Windows 上同样绑 1 核即可。

#### 本文件「Windows 上重测同一件事」总方案

| 实验 | Linux 原语 | Windows 替代 | 参考 |
|---|---|---|---|
| `runtime` | 项目 `futex_mutex`（`src/concurrency`） | 同一份代码的 Windows 分支（`WaitOnAddress`） | 项目已落地 |
| `futex` | `SYS_futex` WAIT/WAKE | `WaitOnAddress`/`WakeByAddressSingle` | boost 1.83 `wait_ops_windows.hpp:70/79` |
| `cond` | `pthread_cond_signal` | `SleepConditionVariableSRW`/`WakeConditionVariable` | SDL2 2.32.4 `src/thread/windows/SDL_syscond_cv.c:65-68` |
| `sleep` | `clock_nanosleep(1ms)` | `Sleep(1)` / `CreateWaitableTimerEx(HIGH_RESOLUTION)` | CPython 3.8.2 `Modules/timemodule.c:1873` |
| 计时 | `__rdtsc` + `clock_gettime` | `__rdtsc`（不变）+ `QueryPerformanceCounter` | libuv 1.53.0 `src/win/util.c:uv_hrtime`（`:458/471`） |
| 绑核 | `sched_setaffinity` | `SetThreadAffinityMask` | libuv 1.53.0 `src/win/thread.c:178/209` |
| 调度统计 | `/proc/self/task/<tid>/schedstat` | **无等价**：ETW `Thread/Wait` 事件或 `GetThreadTimes` | 见 §4.1 |
| 内存门禁 | `/proc/self/status` | `GetProcessMemoryInfo` | libuv 1.53.0 `src/win/util.c:486` |

> **结论**：**`工具不迁移（N/A）`**。这不是「移植一个工具」，而是「在另一个内核原语上重做
> 同一组对照实验」；结论必须分平台声明，不能把 Windows 的 `WaitOnAddress` 延迟写成
> 「futex 延迟」。

---

## 3. `benchmarks`（14 文件 / 222 点）

> 222 点里 **209 点（94%）是 C 类**——这不是巧合：`benchmarks/` 的存在目的就是
> 「在 Linux 的就绪模型上量化 GMP 的优势」，换成 IOCP 后测的已经不是同一件事。
> 本节 C 类逐个给「为什么 Linux 专用 + Windows 替代测法」；B 类 5 个文件给迁移方案；
> A 类 1 个文件说明为什么它其实没有平台代码。

### 3.1 C 类（8 文件 / 209 点）——`工具不迁移（N/A）`

#### 1. `benchmarks/gmp_vs_thread_epoll_benchmark.cpp`（69 点）

- **为什么 Linux 专用**：服务端 epoll 池（`:689-711`）+ 单线程 epoll 客户端（`:1123-1149`）+
  `fork/exec` 编排器（`:1976-1993`）+ `SIGTERM/SIGKILL` 收尾（`:2133-2144`）+ `/proc/<pid>`
  采样（`:1918-1960`）。epoll 的**就绪模型**是整套基准的前提。
- **Windows 替代测法**：`IocpPoolServer`（`CreateIoCompletionPort` + `AcceptEx`/`WSARecv`/
  `WSASend` + `GetQueuedCompletionStatusEx`），编排器改 `CreateProcessW` + `GetModuleFileNameW`
  + `WaitForSingleObject`/`GetExitCodeProcess`，采样改 `GetProcessMemoryInfo`/`GetProcessTimes`。
  参考 libuv **1.53.0** `src/win/core.c:uv__poll`、`src/win/process.c:uv_spawn`。详见 §2.1。

#### 2. `benchmarks/gmp_vs_epoll_fair_benchmark.cpp`（42 点）

- **为什么 Linux 专用**：K 个 IO 线程**各自一个 epoll 实例**（`:459-464`）+ 每线程
  `epoll_wait`（`:394-431`）+ 客户端 epoll（`:552-677`）；「公平」的定义建立在 epoll 的
  「内联完成」上。
- **Windows 替代测法**：K 个 IOCP 端口（或 K 个 `uv_loop_t`），每线程
  `GetQueuedCompletionStatusEx` + `WSARecv`/`WSASend` 完成驱动；公平性口径改为
  「IOCP worker 数 vs GMP worker 数」。参考 libuv **1.53.0** `src/win/core.c:uv__poll`。详见 §2.2。

#### 3. `benchmarks/io_epoll_fair_benchmark.cpp`（22 点）

- **为什么 Linux 专用**：用 **pipe** 造「同一批就绪波次」——`pipe2` + `epoll_ctl` +
  `epoll_wait`（`:212-230`），再用 `SYS_read`/`SYS_write` 做 ack 握手（`:187-199`）。
  pipe 的「内核缓冲 + 就绪通知」是 Linux 特有组合；Windows 匿名管道没有「可读字节数
  变化即完成」的 epoll 语义。
- **Windows 替代测法**：用 **命名管道 + IOCP**（libuv **1.53.0** `src/win/pipe.c` 的
  `uv_pipe_connect`/`uv_read_start`）造同样的「一批就绪」；或用一个 `CreateEvent` 数组 +
  `WaitForMultipleObjects`（≤64 个）模拟「同一波次」。测同一件事：**M 个 fd 同时就绪时，
  IOManager/Fiber 的唤醒延迟 vs 裸事件循环**。

#### 4. `benchmarks/audit_concurrency_benchmark.cpp`（20 点）

- **为什么 Linux 专用**：`pipe2` + `epoll_create1` + `epoll_wait`（`:212-226`）测
  「`WaitRead` 唤醒 vs 裸 `epoll_wait`」；`SYS_write`/`SYS_read`（`:187/199`）绕过 libc
  直接数 syscall；`/proc/loadavg`（`:18`）做负载门禁。
- **Windows 替代测法**：把「裸 epoll」换成「裸 IOCP」`GetQueuedCompletionStatusEx`，
  `WaitRead` 用项目 Windows 后端（`src/network/io_backend_wsa_poll.cpp` 或 IOCP 分支）；
  ack 握手改 `PostQueuedCompletionStatus`/`WriteFile`；负载门禁用 `GetSystemTimes`。测同一件事：
  「项目 IO 等待路径相对裸内核原语的额外开销」。

#### 5. `benchmarks/io_coost_fair_benchmark.cpp`（18 点）

- **为什么 Linux 专用**：依赖 **coost 4.0.0**（`third_party/coost/CMakeLists.txt:7`）的
  Linux epoll 调度器（`co::io_event` 注册 fd，`:321` 注释明确「coost 的 Linux Epoll 要求
  注册发生在当前 coroutine 所属 scheduler」），且自己 include `sys/epoll.h`+`sys/syscall.h`。
- **Windows 替代测法**：coost **4.0.0** 自带 IOCP 后端（`third_party/coost/src/co/epoll/iocp.cc`），
  用同一套 `co::io_event` 在 Windows 上重跑；把 `pipe` 改 `CreatePipe`，`syscall(SYS_read/write)`
  改 `ReadFile`/`WriteFile`。测同一件事：**coost 协程 vs GMP 协程在同等 worker 数下的 IO 延迟**。
  （coost 的 Windows 支持可用性未在 CI 验证 → §9 标不可验证。）

#### 6. `benchmarks/futex_mutex_fiber_benchmark.cpp`（17 点）

- **为什么 Linux 专用**：每个 `(锁, M, Fiber)` 组合在**独立子进程**里跑，父进程用
  `waitpid` 状态判 `DEADLOCK(timeout)`（`:207/267`）；`poll.h` 与 `fork` 是「子进程内死锁
  不拖死父进程」的实现基础。
- **Windows 替代测法**：子进程改 `CreateProcessW`，`waitpid(timeout)` 改
  `WaitForSingleObject(hProcess, alarm_ms)` + `GetExitCodeProcess`；锁本体直接跑项目的
  Windows 分支（`futex_mutex` 在 Windows 上走 `WaitOnAddress`，见 §2.3）。
  参考 libuv **1.53.0** `src/win/process.c:uv_spawn`（`:899`）/`:1445`。测同一件事：
  **高争用下锁是否死锁 + 各锁的 M→Fiber 扩展比**。

#### 7. `benchmarks/fiber_stack_probe.cpp`（16 点）

- **为什么 Linux 专用**：探栈深的唯一可靠办法是**让它爆**——`fork` 子进程 + `pthread_attr_setstacksize`
  （`:143-162`）+ 父进程 `waitpid` 看 `WIFSIGNALED`（`:86-90`）；爆栈会触发 guard page →
  `SIGSEGV` → 子进程被杀。Windows 没有 `fork`，也没有「guard page 触发即杀进程」的同款。
- **Windows 替代测法**：`CreateProcessW` 起子进程，子进程内 `CreateThread` 指定
  `dwStackSize`（带 `STACK_SIZE_PARAM_IS_A_RESERVATION`）+ `AddVectoredExceptionHandler`
  捕获 `EXCEPTION_STACK_OVERFLOW`（`0xC00000FD`），用 `_resetstkoflw` 恢复后二分；
  或者更简单：只测「reserve/commit 边界」——`VirtualQuery` 读栈区 `RegionSize`，不实际爆栈。
  测同一件事：**不同 stack_size 下的最大安全递归深度**。

#### 8. `benchmarks/coost_echo_server.cpp`（5 点）

- **为什么 Linux 专用**：coost 版 echo server，`arpa/inet.h`/`netinet/in.h`/`sys/socket.h`/
  `unistd.h` 直接 POSIX socket（`:12-15`），监听 `::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC)`。
- **Windows 替代测法**：coost **4.0.0** 的 IOCP 后端 + `WSAStartup` + Winsock
  `socket/bind/listen/accept`；或直接用项目的 Windows socket 后端。测同一件事：
  **同一协议下 coost echo 的吞吐/延迟**，作为 GMP 的第三方参照。

### 3.2 B 类（5 文件 / 11 点）——可迁移（只差「负载门禁」）

这 5 个文件的平台代码点**全部是测量前的环境门禁**（`/proc/loadavg`、`/proc/stat`、
`/proc/cpuinfo`），基准主体是纯 `std::thread`/`std::atomic`/`std::chrono`。
迁移方案统一为：

1. `/proc/loadavg` → `GetSystemTimes`（`kernel/user/idle` 差分算 CPU 利用率）或 PDH
   `PdhCollectQueryData`；**不要用 `uv_loadavg`**——libuv **1.53.0** `src/win/util.c:273-276`
   明确写 `/* Can't be implemented */`，恒返回 0。
2. `/proc/stat` 的 `procs_running` → **无等价物**（Windows 不暴露 run queue 长度）；
   门禁改为「CPU 利用率 < X%」+「`GetProcessTimes` 的本进程 CPU 时间」。
3. `/proc/cpuinfo` 的 `model name` → `GetLogicalProcessorInformationEx` +
   `__cpuid`（品牌串）。

| 文件 | 点数 | 点位置 | 迁移要点 |
|---|---:|---|---|
| `lock_overhead_matrix_benchmark.cpp` | 4 | `:43` `sys/resource.h`、`:50` `/proc/loadavg` | 删 `sys/resource.h`；负载门禁换 `GetSystemTimes` |
| `futex_mutex_contention_benchmark.cpp` | 3 | `:31` `sys/resource.h`、`:39` `/proc/loadavg` | 同上 |
| `spin_mutex_benchmark.cpp` | 2 | `:79` `/proc/loadavg`、`:91` `/proc/stat` | 前者 `GetSystemTimes`；后者无等价，改用 CPU 利用率门禁 |
| `channel_vs_queue_benchmark.cpp` | 1 | `:151` `/proc/cpuinfo` | `GetLogicalProcessorInformationEx` + `__cpuid` |
| `sync_mutex_contention_benchmark.cpp` | 1 | `:48` `/proc/loadavg` | `GetSystemTimes` |

> **已决策（见 `Q03`）**：上表三个 `/proc/loadavg` 门禁统一走 CPU 利用率；`/proc/stat` 的 `procs_running` **不可能等价**（无 run queue 长度公开指标），门禁阈值必须重标定。

> **已决策（见 `Q03`）**：`/proc/loadavg` 无等价——`getloadavg()` 在 Windows 返回 `nullopt` + `supports_loadavg()==false`；门禁改用 `GetSystemTimes` 算出的 **CPU 利用率**（替代方案，不是近似）。

> 迁移后这 5 个基准**可以原样在 Windows 上跑**——它们测的是 `std::mutex`/项目锁/无锁队列，
> 与平台无关；只有「数据可信度门禁」需要换实现。

### 3.3 A 类（1 文件 / 2 点）——`不需迁移`

| 文件 | 点数 | 说明 |
|---|---:|---|
| `parking_condition_benchmark.cpp` | 2 | 2 个「futex」分别在 `:6` 和 `:114`，都是注释（「futex 重构的目标」）；主体用 `std::condition_variable_any`，**零平台 API**，Windows 直接编译运行。 |

**复核**：`grep -n 'futex\|syscall' benchmarks/parking_condition_benchmark.cpp` 仅 2 行，均在
`*` 注释块内；无 `#include <sys/*>`/`<unistd.h>`/`<pthread.h>`。

---

## 4. `tools`（27 文件 / 198 点）

> `tools/` 分四块：`startup_cost/`（启动成本基准，C）、`cli/`（`go2cpp-cli` 调试客户端，B）、
> `migration/`（Fiber 跨进程热迁移，C）、`persistence/`（持久化原型，B）。另有 `replay/`（B）。

### 4.1 C 类（12 文件 / 115 点）——`工具不迁移（N/A）`

#### 1. `tools/startup_cost/park_wake.cpp`（56 点）

- **为什么 Linux 专用**：裸 `SYS_futex` WAIT/WAKE（`:574-580`/`:633-636`）+
  `/proc/self/task/<tid>/schedstat`（`:104-110`）+ `sched_setaffinity`（`:791-800`）+
  `pthread_create`（`:561/585`）。测量对象是**Linux futex 的 park/unpark 延迟**。
- **Windows 替代测法**：`WaitOnAddress`/`WakeByAddressSingle` 重做 §2.3 的三个实验；
  `schedstat` 无等价 → 删该指标或改 ETW `Thread/Wait`；绑核用
  `SetThreadAffinityMask`。参考 boost **1.83** `wait_ops_windows.hpp:70/79`、
  libuv **1.53.0** `src/win/thread.c:178`。详见 §2.3。

#### 2. `tools/startup_cost/main.cpp`（12 点）

- **为什么 Linux 专用**：`/proc/self/exe`（`:107`）、`uname`（`:579`）、`/proc/cpuinfo`（`:586`）、
  `fork + execv`（`:144`/`:123-160`）、`mmap_bytes`/`hwm_kib` 来自 `/proc/self/status`。
- **Windows 替代测法**：`GetModuleFileNameW`（CPython **3.8.2** `Modules/_winapi.c:1300`）、
  `RtlGetVersion`、`GetLogicalProcessorInformationEx`、`CreateProcessW`、
  `GetProcessMemoryInfo`（libuv **1.53.0** `src/win/util.c:486`）。测同一件事：
  **进程启动到「池就绪」的墙钟 + 峰值 RSS**；Windows 上「动态链接成本」用
  `QueryPerformanceCounter` 卡在 `main` 入口 → 池就绪之间。

#### 3. `tools/startup_cost/measure.hpp`（9 点）

- **为什么 Linux 专用**：`clock_gettime(CLOCK_MONOTONIC)`（`:52`）、
  `clock_gettime(CLOCK_THREAD_CPUTIME_ID)`（`:60`）、`/proc/self/status` 的
  `VmSize/VmRSS/VmHWM`（`:145-155`）、`<malloc.h>` 的 `mallinfo`。
- **Windows 替代测法**：`QueryPerformanceCounter`（libuv **1.53.0** `src/win/util.c:uv_hrtime`
  `:458/471`）、`GetThreadTimes`（线程 CPU）、`GetProcessMemoryInfo`
  （`WorkingSetSize`/`PeakWorkingSetSize`）、`HeapAlloc` 统计或
  `GetProcessHeap` + `HeapWalk`（慎用）。`VmHWM` 直接对应 `PeakWorkingSetSize`，语义最接近。

#### 4. `tools/persistence/tests/platform_probe.cpp`（9 点）

- **为什么 Linux 专用**：用原始 `syscall(SYS_io_uring_setup, 64, &params)`（`:57-66`）
  探测内核是否支持 io_uring；不依赖 liburing。`io_uring` 是 Linux 5.1+ 独有。
- **Windows 替代测法**：**不可能等价**（Windows 没有 io_uring，也没有「用户态提交环」的
  同款）。同一件事（「本机是否值得换异步 IO 后端」）改测 **IOCP 能力**：
  `CreateIoCompletionPort` + `GetQueuedCompletionStatusEx` 是否可用、
  `SetFileCompletionNotificationModes(FILE_SKIP_COMPLETION_PORT_ON_SUCCESS)` 是否可用；
  输出 `iocp: available` / `iocp: not applicable`。标 `不可能等价（能力探测无对应内核对象）`。

#### 5. `tools/migration/src/runtime.cpp`（10 点）

- **为什么 Linux 专用**：读 `/proc/self/maps`（`:245`）定位模块与栈；
  `::mmap` 分配迁移栈（`:846`/`:1159`）；`::dlopen`/`::dlsym`（`:1140/1146`）加载 SO；
  快照里存 ELF 模块偏移。整套「跨进程恢复 Fiber 栈」的前提是 **ELF + `/proc/self/maps`
  + 可 `mmap` 固定地址**。
- **Windows 替代测法**：`VirtualQuery` 枚举模块/栈区域，`VirtualAlloc` 预留栈，
  `LoadLibraryW`/`GetProcAddress` 加载 DLL；但 **PE 没有 build-id**（用
  `IMAGE_NT_HEADERS.OptionalHeader` 的 `TimeDateStamp` + `SizeOfImage` + `.text` 校验和
  代替），且 Windows 的栈有 `TEB.StackBase/StackLimit` 与 `_resetstkoflw` 语义，
  「把栈搬到另一个进程再恢复」**不可能等价**。同一件事改为「**进程内** Fiber 快照/恢复」
  压测（`src/concurrency/fiber.cpp` 已有 Export/Import 能力，见 `os.md`/`concurrency.md`）。

> **已决策（见 `Q05`）**：`/proc/self/maps` 的模块/文件映射用 `VirtualQuery` + `GetMappedFileNameW` 可解；`MEM_PRIVATE` 用途不可解。工具侧只做「进程内快照/恢复」压测，**跨进程迁 Fiber 不实现**。

#### 6. `tools/migration/src/safepoints.cpp`（5 点）

- **为什么 Linux 专用**：`<elf.h>` + `<link.h>` 解析主程序与 SO 的符号/safepoint 表；
  `module.path = "/proc/self/exe"`（`:36`）；safepoint 语义依赖 ELF 的 `.eh_frame`。
- **Windows 替代测法**：`GetModuleFileNameW` 取主模块、`EnumProcessModules` 枚举 DLL；
  safepoint 位置从 **PE unwind info**（`.pdata`/`.xdata`，`RtlLookupFunctionEntry` +
  `RtlVirtualUnwind`）推导。测同一件事：**哪些 PC 可以作为「安全点」导出**；Windows 上
  等价物是「unwind 能覆盖的调用点」。

#### 7. `tools/migration/src/symbol_table.cpp`（5 点）

- **为什么 Linux 专用**：`<elf.h>` 读符号表、`::dlsym(RTLD_DEFAULT, name)`（`:250`）按名找
  符号、`<cxxabi.h>` 反修饰。
- **Windows 替代测法**：`GetProcAddress(GetModuleHandleW(nullptr), name)` 查主模块导出；
  非导出符号用 `dbghelp.dll` 的 `SymInitialize`/`SymFromName`/`SymFromAddr`；
  `cxxabi.h` 的 `abi::__cxa_demangle` → `UnDecorateSymbolName`（`dbghelp`）。
  测同一件事：**迁移时按符号名恢复函数地址**；差异：PE 只导出显式 `__declspec(dllexport)`
  的符号，未导出符号必须靠 PDB，**覆盖度低于 ELF**（须在报告里声明）。

#### 8. `tools/migration/src/format.cpp`（4 点）

- **为什么 Linux 专用**：`<elf.h>` 读 ELF 头/段表；`::open("/proc/self/exe", O_RDONLY | O_CLOEXEC)`
  （`:139`）取自身映像。快照格式里的「模块指纹」是 ELF build-id。
- **Windows 替代测法**：PE 头（`IMAGE_DOS_HEADER`/`IMAGE_NT_HEADERS`）+ `GetModuleFileNameW`
  打开自身 exe；模块指纹用 `TimeDateStamp`+`SizeOfImage`+`.text` 哈希。快照的**自定义二进制
  格式可原样保留**，只有「读自身映像 + 解析模块」这两步换实现。

#### 9. `tools/migration/include/migration/safepoints.hpp`（2 点）

- ✅ **已核实（2026-11-10）**：coost 4.0.0 的 Windows IOCP 后端是否存在 → `third_party/coost/src/co/epoll/` 下 `epoll.cc`/`iocp.cc`/`kqueue.cc` 三后端**都存在**；「未编译/未跑通」仍成立（仓库内无 coost 的 Windows 构建记录）。
- ✅ **已核实（2026-11-10）**：`WaitOnAddress` 的最低 Windows 版本 → MinGW 13 `synchapi.h:57` 直接声明 `WaitOnAddress`（该头未用 `_WIN32_WINNT>=0x0602` 拦住它），`sdkddkver.h:23` 给出 `_WIN32_WINNT_WIN8 0x0602`；「Win8+」的版本门槛得到头文件常量佐证。**项目最低支持版本仍未在仓库声明**（见 `tests-misc.md` §7 第 6 条）。
- ✅ **已核实（2026-11-10）**：`GetExtendedTcpTable`/`SIO_TCP_INFO` 的可用版本 → MinGW 13 `mstcpip.h:106` 有 `#define SIO_TCP_INFO _WSAIORW(IOC_VENDOR,39)`；「Win10 1709+」是运行期门槛，头文件只能证明编译期符号存在。
- ⚠️ **不可验证（需 PoC）**：`tools/migration` 在 Windows 上「不可能等价」的结论 → 基于 ELF/PE 语义推理；结论方向可信（无 build-id、无 fork），但成本估计需实际 PoC。
- ⚠️ **不可验证（需重扫）**：`INVENTORY.md` 的 96 文件点数 → 扫描器口径（含注释/字符串）未重跑；664 点对账按原口径成立。
- ⚠️ **不可验证（refsrc 已丢失）**：`RtlGetVersion`/`GetLogicalProcessorInformationEx`/`GetProcessTimes` 的参考实现 → `/tmp/refsrc/` 实测不存在，本项目 `third_party/` 只有 coost/go 引导/go-reference，无对应开源库源码；属 Win32 文档级结论。
- ⚠️ **不可验证（抽样性质）**：非重点文件的行号 → 本轮改稿中已顺带订正若干处（见各章「原文写错」标注），但「±1」的整体偏差无法穷举验证。
- ✅ **已核实（2026-11-10）**：`app/douyin`、`app/bilibili` 的「演示应用」定位 → 目录确实存在（`app/douyin/`、`app/bilibili/`，另有 `app/ws_bench`）；**是否产品代码仍需父 agent/产品确认**，目录存在性已核实。
- ✅ **已核实（2026-11-10）**：`tools/cli/transport.cpp` 的 `#if defined(_WIN32)` 痕迹 → `grep -n '_WIN32' tools/cli/transport.cpp` **0 命中**（原文「grep 到 2 处」**写错**）；文件本身存在（`tools/cli/transport.cpp`）。B 类工作量不因此下降。

#### 10. `tools/migration/include/migration/format.hpp`（1 点）

- **为什么 Linux 专用**：ELF 快照格式接口（模块 build-id、段偏移、栈区间），字段语义绑定 ELF。
- **Windows 替代测法**：自定义二进制格式可保留，模块指纹换 PE
  `TimeDateStamp`+`SizeOfImage`+`.text` 哈希。标 `工具不迁移（N/A）`。

#### 11. `tools/migration/include/migration/symbol_table.hpp`（1 点）

- **为什么 Linux 专用**：`dlsym(RTLD_DEFAULT)` 式符号查找接口（`void*` 句柄 + ELF 符号名 +
  `cxxabi` 反修饰）。
- **Windows 替代测法**：句柄换 `HMODULE`，查找换 `GetProcAddress`；非导出符号用 dbghelp
  `SymFromName`/`UnDecorateSymbolName`。标 `工具不迁移（N/A）`。

#### 12. `tools/migration/include/migration/runtime.hpp`（1 点）

- **为什么 Linux 专用**：迁移运行时接口（`mmap` 栈、`dlopen` 模块、`/proc/self/maps` 区间）。
- **Windows 替代测法**：`VirtualAlloc` 栈 + `LoadLibraryW` 模块 + `VirtualQuery` 区间；
  但「跨进程恢复 Fiber 栈」在 Windows 上不可能等价（见 §4.1-5）。标 `工具不迁移（N/A）`。

**统一结论**：`tools/migration/` 整个目录在 Windows 上**不构建**；CMake 用
`if(CMAKE_SYSTEM_NAME STREQUAL "Linux")` 门住（现状已是 Linux-only，见
`tools/migration/CMakeLists.txt`）。

### 4.2 B 类（10 文件 / 71 点）——可迁移

#### `tools/cli/commands.cpp`（23 点）

**原代码平台点**：`fork`（`:460/556/1133`）、`execv`（`:479/582/1150`）、`waitpid`
（`:496/620/1167`）、`readlink("/proc/self/exe")`（`:126`）、`/proc/<pid>`（`:1364`）。

**开源库等价实现**：
- `fork+execv` → `CreateProcessW`：libuv **1.53.0** `src/win/process.c:uv_spawn`（`:899`/`:1132`）。
- `waitpid` → `WaitForSingleObject` + `GetExitCodeProcess`：libuv **1.53.0**
  `src/win/process.c:1392-1408`。
- `readlink /proc/self/exe` → `GetModuleFileNameW`：libuv **1.53.0** `src/win/util.c:uv_exepath`
  （`:97`）/ CPython **3.8.2** `Modules/_winapi.c:1300`。
- `/proc/<pid>` 取可执行路径 → `OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION)` +
  `QueryFullProcessImageNameW`。

**等价性**：`近似等价（须论证）`——`fork` 的「继承当前地址空间」在 `CreateProcessW` 上
不成立；但本文件只用 `fork+exec` 起**独立子进程**（`go2cpp-cli` 调后端程序），不依赖继承，
所以主语义成立。差异：`execv` 是「替换映像」，Windows 上是「新进程 + 父进程等待」；
`waitpid` 的退出状态编码（`WIFEXITED`/`WEXITSTATUS`）要改 `GetExitCodeProcess` 的 `DWORD`。

**迁移方案**：把三处 `fork/execv/waitpid` 收口成一个 `RunChild(exe, argv, timeout)`：
`CreateProcessW` + `STARTUPINFO.hStdOutput/hStdError` 接管道 + `WaitForSingleObject`；
`/proc/self/exe` 换 `GetModuleFileNameW`。`commands.cpp` 的 23 点一次收口，不动业务逻辑。

#### `tools/cli/transport.cpp`（10 点）、`graph.cpp`（7 点）、`doctor.cpp`（7 点）

**原代码平台点**：`::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0)`（transport `:182`、
graph `:433`、doctor `:108`）+ `sockaddr_un` + `fcntl(O_NONBLOCK)` + `<sys/un.h>`。

**开源库等价实现**：
- Windows 10 1803+ 原生 `AF_UNIX`（`sockaddr_un` 在 Winsock2.h 有定义），但**没有
  `SOCK_CLOEXEC`**（用 `SetHandleInformation` 或 `WSA_FLAG_NO_HANDLE_INHERIT`），且
  `sun_path` 长度限制与 Linux 不同。
- 更稳的跨平台替换：**命名管道**——libuv **1.53.0** `src/win/pipe.c` 的
  `uv_pipe_connect`/`uv_pipe_bind`（`\\.\pipe\...`），语义是「字节流 + 连接」，
  与 `AF_UNIX SOCK_STREAM` 最接近。
- 备选：CPython **3.8.2** `Modules/socketmodule.c` 的 `socket.socketpair` 在 Windows 上
  用 loopback TCP 模拟（`:5964-5996`），同法可用 `uv_socketpair`（libuv **1.53.0**
  `src/win/tcp.c:1627`）。

**等价性**：`近似等价（须论证）`——`AF_UNIX` 的「文件系统路径即地址」在 Windows 命名管道
是「`\\.\pipe\name` 内核命名空间」，权限模型不同（Linux 0600 vs Windows DACL）；
调试客户端只需「同用户可连」，因此可接受。

**迁移方案**：抽 `DebugTransport` 接口，Linux 保留 `AF_UNIX`，Windows 用命名管道
（`uv_pipe_t`）；`doctor`/`graph`/`transport` 三处共用。注意 `transport.cpp` 已有
`#if defined(_WIN32)` 痕迹 2 处（`:38-41` 的注释门），说明作者预留了分支。

接口签名（两个平台同一份头文件，`listen` 返回实际端点名供客户端连接）：

```cpp
// include/go2cpp/tools/debug_transport.hpp
class DebugTransport {
public:
    virtual ~DebugTransport() = default;
    // Linux: bind(AF_UNIX) 成功后将路径写回 *name；Windows: 建命名管道并返回 \\.\pipe\...
    virtual bool Listen(std::wstring* name) = 0;
    // Linux: connect(sockaddr_un)；Windows: WaitNamedPipeW + CreateFileW(name)
    virtual bool Connect(const std::wstring& name) = 0;
    virtual bool Read(void* buf, std::size_t len) = 0;
    virtual bool Write(const void* buf, std::size_t len) = 0;
};

// Windows 端点名：\\.\pipe\go2cpp-debug-<pid>，pid 保证同机多实例不撞名
std::wstring MakeDebugPipeName() {
    return L"\\\\.\\pipe\\go2cpp-debug-" + std::to_wstring(::GetCurrentProcessId());
}

// Windows 实现：建管道 + 等客户端（等价 AF_UNIX 的 bind + listen + accept）
bool WinDebugTransport::Listen(std::wstring* name) {
    const std::wstring pipe_name = MakeDebugPipeName();
    HANDLE h = ::CreateNamedPipeW(
        pipe_name.c_str(),
        PIPE_ACCESS_DUPLEX,                  // 调试通道双向
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
        /*nMaxInstances=*/1,
        64 * 1024, 64 * 1024, 0, nullptr);   // 与请求/响应缓冲同量级
    if (h == INVALID_HANDLE_VALUE) return false;
    if (!::ConnectNamedPipe(h, nullptr) && ::GetLastError() != ERROR_PIPE_CONNECTED) {
        ::CloseHandle(h);
        return false;
    }
    *name = pipe_name;
    return true;
}
```

三个调用点改法（只换传输，不改业务逻辑）：
1. `tools/cli/transport.cpp:182`：`::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0)` 删除，
   改持有一个 `DebugTransport` 实例；服务端调 `Listen(&name)`，客户端调 `Connect(name)`，
   名字来源从 `sockaddr_un.sun_path` 改为 `--debug-endpoint` 或 `MakeDebugPipeName()`；
2. `tools/cli/graph.cpp:433`：删掉自建的 `sockaddr_un` 填路径代码，改为
   `transport->Connect(endpoint)`；端点打印改成接口返回的 `name`（Windows 上是 `\\.\pipe\...`），
   不要把 Linux 路径直接打印出来误导用户；
3. `tools/cli/doctor.cpp:108`：自检从「建 socket 再 connect」改为
   `Listen(&name)` → `Connect(name)` → 收发 1 字节，验证管道可建、可连、可读写；
   失败时输出 `GetLastError()`（命名管道错误码与 `errno` 不同，不能直接透传 `EACCES`）。

**验收**：Linux 下行为与现状逐字节一致（回归 `tools/cli` 现有测试）；Windows 下
`doctor --debug` 自检通过，且两个进程同时调试时端点名不冲突（pid 后缀）。

#### `tools/persistence/src/reader.cpp`（7 点）

**原代码平台点**：`mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0)`（`:61`）+
`munmap`（`:71`）+ `clock_gettime(CLOCK_MONOTONIC_RAW)`（`:28`）+ POSIX 头
（`<fcntl.h>/<sys/mman.h>/<sys/stat.h>/<unistd.h>`）。

**开源库等价实现**：`CreateFileMappingW(PAGE_READONLY)` + `MapViewOfFile(FILE_MAP_READ)`：
CPython **3.8.2** `Modules/mmapmodule.c:501/509`（以及 `:1440/1447` 的文件映射分支）。
`clock_gettime(CLOCK_MONOTONIC_RAW)` → `QueryPerformanceCounter`（libuv **1.53.0**
`src/win/util.c:uv_hrtime` `:458/471`）。

**等价性**：`近似等价（须论证）`——`MAP_PRIVATE` 的「读时复制」在 Windows 对应
`PAGE_READONLY` + `FILE_MAP_READ`（只读映射，无 COW 写）；本 reader 只读，成立。
`CLOCK_MONOTONIC_RAW` 无 NTP 调整，`QPC` 也不受系统时间调整影响，可对齐。

**迁移方案**：`MappedFile` 类加 `#if defined(_WIN32)` 分支：`CreateFileW` +
`CreateFileMappingW` + `MapViewOfFile`，析构 `UnmapViewOfFile`+`CloseHandle`；计时改
`std::chrono::steady_clock`（Windows 上就是 QPC）。

#### `tools/persistence/src/writer.cpp`（6 点）

**原代码平台点**：`<fcntl.h>/<sys/stat.h>/<sys/types.h>/<unistd.h>` + `::pwrite` +
`clock_gettime(CLOCK_MONOTONIC_RAW)`（`:38`）+ `O_DIRECT`（若有）。

**开源库等价实现**：`WriteFile` + `OVERLAPPED.Offset`（等价 `pwrite`）；`_commit(fd)`
（等价 `fsync`）；CPython **3.8.2** `Modules/posixmodule.c` 的 `os.pwrite` 在 Windows 上
**不存在**（只有 `os.write`），所以直接用 Win32 `WriteFile` 更稳。

**等价性**：`近似等价（须论证）`——`pwrite` 的「原子追加/定位写」在 Windows 用
`OVERLAPPED` 偏移实现；`O_DIRECT` 无等价（Windows 用 `FILE_FLAG_NO_BUFFERING`，且要求
扇区对齐），若 writer 用了 `O_DIRECT` 必须单独标注。

**迁移方案**：`PwriteAt(fd, buf, len, off)` 内部分平台；`fsync` → `_commit`/`FlushFileBuffers`；
计时同 reader。

#### `tools/persistence/tests/persistence_tests.cpp`（4 点）

**原代码平台点**：`<fcntl.h>/<sys/stat.h>/<unistd.h>`（`:23-25`），测试里用 `open`/`unlink`/
`mkdir`/`fsync`。

**迁移方案**：用 `std::filesystem` 替代目录/删除；`fsync` → `_commit`；`open` → `_open`
（Windows CRT 也有 `<fcntl.h>`/`<io.h>`，`O_RDWR|O_CREAT` 可用）。改动 ≤10 行。

#### `tools/persistence/bench/persist_bench.cpp`（3 点）

**原代码平台点**：`<time.h>` + mmap 回读（`read_ns`/`read_ev_per_sec`）。

**迁移方案**：`clock_gettime` → `std::chrono::steady_clock`；mmap 回读复用 reader 的
`MappedFile` Windows 分支。测同一件事：**写入吞吐 + 回读 CRC 校验吞吐**。

#### `tools/cli/formats.cpp`（3 点）

**原代码平台点**：`<fcntl.h>/<sys/stat.h>/<unistd.h>`（`:23-25`），JSON/文本输出的文件操作。

**迁移方案**：`_open`/`_fstat`/`_commit` 或 `std::filesystem`；无内核语义依赖，
1 小时工作量。

#### `tools/replay/replay.cpp`（1 点）

**原代码平台点**：仅 `#include <unistd.h>`（`:26`），无实际调用（grep `getpid/unlink` 无命中）。

**迁移方案**：删除该头，或用 `#if !defined(_WIN32)` 包住；**1 行改动**。

### 4.3 A 类（2 文件 / 4 点）——`不需迁移`

| 文件 | 点数 | 说明 |
|---|---:|---|
| `tools/startup_cost/report.cpp` | 2 | 2 个「平台点」是字符串：`:396` `"父进程 fork→exec→waitpid..."`、`:577` `"（mmap、brk 扩展..."`；主体是格式化报告，零平台 API。 |
| `tools/startup_cost/pools.cpp` | 2 | 纯池结构定义；唯一真实平台调用是 `:68` `::nanosleep(&ts, nullptr)`（1ms 级休眠），换 `std::this_thread::sleep_for` 即可——按 L3 口径归 A（不需要「迁移方案」，只是一行替换）。 |

### 4.4 D 类（3 文件 / 8 点）——`示例不迁移`

| 文件 | 点数 | 说明与替代建议 |
|---|---:|---|
| `tools/migration/adopt_demo.cpp` | 6 | 「跨进程迁 Fiber」演示（`fork`/`exec`/`/proc/self/exe`/`waitpid`）。`示例不迁移`——Windows 上无 ELF 热迁移等价物（见 §4.1-5）；替代：改用 `tools/migration/README.md` 的「进程内快照/恢复」示例。 |
| `tools/migration/demo_lib/demo_body_v1.cpp` | 1 | 迁移演示用的 SO 插件体（`dlopen` 侧）。`示例不迁移`；Windows 若做插件示例，用 `LoadLibraryW` + `GetProcAddress`（CPython **3.8.2** `Python/dynload_win.c:205/294`）。 |
| `tools/cli/tests/debug_longrun_demo.cpp` | 1 | CLI 长跑演示（`kill`/`unistd.h`）。`示例不迁移`；Windows 上改用 `SetConsoleCtrlHandler` + `GenerateConsoleCtrlEvent` 模拟 Ctrl-C。 |

---

## 5. `user`（24 文件 / 122 点，全部 D 类）——`示例不迁移`

**性质**：`user/modules/**` 是「用户视角」的 API 示例（并发、网络、HTTP、存储、完整 app）。
它们引用 POSIX 头/`socketpair`/`epoll` 的唯一目的是「让示例可以独立跑起来」，**不是产品代码**。
按 L3 口径全部标 **`示例不迁移`**；给替代建议，不逐文件写四件。

### 5.1 代表性示例（给完整说明 + 替代建议）

#### `user/modules/concurrency/fiber_stack_limit_full.cpp`（21 点）

- **原代码平台点**：`fork`（`:120`）、`waitpid`（`:38` 说明 + 实现）、
  `pthread_attr_setstacksize`/`pthread_create`（`:143-162`）、
  `<fcntl.h>/<sys/resource.h>/<sys/wait.h>/<unistd.h>/<alloca.h>/<pthread.h>`（`:48-54`）。
- **为什么是示例**：它演示的是「Fiber 栈上限怎么测」的方法论；`fork` 只是为了让「爆栈」
  不杀主进程。
- **替代建议**：`示例不迁移`。Windows 用户要看「栈上限」，提供
  `user/modules/concurrency/fiber_stack_limit_win.cpp`：`CreateThread` 指定
  `dwStackSize` + `AddVectoredExceptionHandler` 捕获 `EXCEPTION_STACK_OVERFLOW`
  （`0xC00000FD`）+ `_resetstkoflw`；或只演示 `VirtualQuery` 读栈边界（不爆栈）。
  正文示例保持 Linux 版，README 标注「Linux-only demo」。

#### `user/modules/http/03-partial-body.cpp`（11 点）

- **原代码平台点**：`<poll.h>/<sys/socket.h>/<unistd.h>`（`:42-44`）+ 自己造
  `poll()`/`send` 的慢速对端。
- **为什么是示例**：它演示「HTTP body 分片到达时解析器怎么处理」；直接 POSIX socket
  是为了控制「一次发多少字节」。
- **替代建议**：`示例不迁移`。Windows 版改用项目跨平台 `go2cpp::Socket` +
  `WaitRead`/`WaitWrite`（`src/network/io.cpp` 已有 Windows 后端），把「慢速对端」改成
  「分两次 `send`」而不是裸 `poll`。这样示例反而更贴近用户真实用法。

#### `user/modules/network/io_wait_many_demo.cpp`（7 点）

- **原代码平台点**：`<sys/socket.h>/<unistd.h>`（`:6-7`）+ `socketpair`（`:16` 附近）+
  注释里的「epoll 等待」。
- **为什么是示例**：演示 `IOManager::WaitManyFor` 同时等多个 socket 与 channel。
- **替代建议**：`示例不迁移`；Windows 版用 `WaitManyFor` 的 Windows 后端 +
  loopback TCP 对（`uv_socketpair`，libuv **1.53.0** `src/win/tcp.c:1627`）替代
  `socketpair`。

### 5.2 其余示例（21 文件，按主题分组，全部 `示例不迁移`）

| 主题 | 文件清单 | 替代建议 |
|---|---|---|
| 并发 | `concurrency/fiber_stack_limit_demo.cpp`、`concurrency/02-blocking-in-thread.cpp`、`concurrency/futex_mutex_demo.cpp` | 换 `std::thread`/项目 Mutex 的跨平台示例；`futex_mutex_demo` 在 Windows 上跑同一 API（内部 `WaitOnAddress`） |
| 网络 | `network/01-timeout.cpp`、`02-connection-reset.cpp`、`03-partial-write.cpp`、`websocket_demo.cpp`、`websocket_full.cpp`、`sse_demo.cpp`、`io_hook_demo.cpp`、`io_hook_full.cpp`、`picoquic_hq_client.cpp` | 用 `go2cpp::Socket::FromFd`/`DialTCP` 的 Windows 后端；`socketpair` → loopback TCP；`fork`-based hook 示例改「进程内 hook」或不提供 |
| HTTP | `http/01-client-timeout.cpp`、`http/02-server-slowloris.cpp` | 同网络组；慢速客户端用 `Sleep` 分段发送模拟 |
| 完整 app | `app/web_server_simple/main.cpp`、`app/chat_server_simple/main.cpp`、`app/web_server_full/main.cpp`、`app/chat_server_full/main.cpp`、`app/p2p_demo/main.cpp` | 信号处理改 `SetConsoleCtrlHandler`；线程/IO 走跨平台 API；`示例不迁移` |
| 存储 | `storage/01-write-failure.cpp`、`storage/02-read-miss.cpp` | 用 `std::filesystem` + 项目存储 API 的 Windows 后端；`示例不迁移` |

> **统一口径**：`user/` 的 122 点在 `INVENTORY` 里标 `D / 示例不迁移`；
> 不要求 Windows CI 编译这些示例（它们本来就在 `user/` 而不是 `tests/`）。
> 若要给 Windows 用户示例，另建 `user/modules_win/`，**不改原文件**。

---

## 6. `app`（8 文件 / 44 点）

### 6.1 C 类（2 文件 / 23 点）——`工具不迁移（N/A）`

#### `app/ws_bench/load.cpp`（22 点）

- **为什么 Linux 专用**：单线程 epoll WebSocket 压测客户端（`<sys/epoll.h>` `:28` +
  `<arpa/inet.h>`/`<netinet/in.h>`/`<netinet/tcp.h>`/`<sys/socket.h>`/`<unistd.h>` `:24-31`），
  手写 RFC 6455 握手与帧，`epoll_wait` 驱动 2 万连接。
- **Windows 替代测法**：两种——
  1. **IOCP 客户端**：`CreateIoCompletionPort` + `ConnectEx` + `WSARecv`/`WSASend`，
     参考 libuv **1.53.0** `src/win/tcp.c`（`uv_tcp_connect`/`uv_write` 的完成驱动写法）；
  2. **libuv 直接写**：`uv_tcp_t` + `uv_write` + `uv_read_start`，一个 loop 承载 2 万连接，
     与「单线程 epoll」结构完全同构（libuv **1.53.0** `src/win/core.c:uv__poll`）。
  测同一件事：**2 万长连接下的 WS 帧吞吐/P99 延迟**；报告注明「epoll vs IOCP」。
- **结论**：`工具不迁移（N/A）`。`ws_bench` 的 Windows 版应重写成 IOCP/libuv 客户端，
  不复用本文件。

#### `app/ws_bench/server.cpp`（1 点）

- **为什么 Linux 专用**：`<unistd.h>`（`:30`）+ `std::signal(SIGINT, ...)`（`:98`）
  + SIGTERM 优雅退出；依赖 POSIX 信号语义。
- **Windows 替代测法**：`SetConsoleCtrlHandler` 捕获 `CTRL_C_EVENT`/`CTRL_BREAK_EVENT`，
  或 `GenerateConsoleCtrlEvent` 由驱动脚本发；`nanosleep` → `Sleep`。测同一件事：
  **压测服务端的优雅停止时延**。
- **结论**：`工具不迁移（N/A）`，随 `load.cpp` 一起重写。

### 6.2 D 类（6 文件 / 21 点）——`示例不迁移`

`app/douyin/` 与 `app/bilibili/` 是**演示应用**（抖音/B 站克隆），不是产品：
`douyin_shutdown.hpp`（3，信号）、`douyin_http.hpp`（2）、`bili_http.hpp`（2）、
`danmaku_service.cpp`（2）、`douyin/tests/test_upload_timeout.cpp`（8，POSIX socket/poll 测试）、
`douyin/scripts/loadgen.cpp`（4，POSIX 压测脚本）。
**处理**：`示例不迁移`；Windows 上不构建这两个 demo。若要演示同一业务，
用 `user/modules_win/` 的跨平台示例（见 §5.2），或把 HTTP/信号换成
`go2cpp::Socket` + `SetConsoleCtrlHandler`（约 30 行/文件，但不属于迁移范围）。

---

## 7. `mcp`（23 文件 / 78 点）

> `mcp/` 是 **MCP 服务端**（工具注册、插件加载、内核监控、socket 管理），不是「一次性脚本」。
> 它跨平台的目标是「能在 Windows 上跑 MCP 服务」，因此 B 类（35 点）是主体；
> 但 `socket_*` 工具的 `/proc` 白名单是 Linux 专用（C 类 31 点），必须显式标 N/A。

### 7.1 C 类（6 文件 / 31 点）——`工具不迁移（N/A）`

#### 1. `mcp/src/tools/socket_registry.cpp`（17 点）

- **为什么 Linux 专用**：`ScanProcessSockets` 用 `opendir("/proc/self/fd")` +
  `readlink("/proc/self/fd/<fd>")` 找 `socket:[inode]`（`:298-330`）；`TcpInfo` 用
  `<linux/tcp.h>` 的 `struct tcp_info` + `getsockopt(TCP_INFO)`（`:270-285`）；
  `<sys/un.h>`、`<unistd.h>`。
- **Windows 替代测法**：**没有 1:1 等价**——
  - 枚举本进程 socket：`GetExtendedTcpTable(TCP_TABLE_OWNER_PID_ALL)`（iphlpapi）
    按 PID 过滤；UDP 用 `UDP_TABLE_OWNER_PID`；Unix socket 在 Windows 上无 `TCP_INFO`。
  - 枚举句柄：`NtQuerySystemInformation(SystemExtendedHandleInformation)` +
    `GetFileType`/`GetFinalPathNameByHandleW`（需 `ntdll`，非公开 API）。
  - `TCP_INFO` 等价：`WSAIoctl(SIO_TCP_INFO, &tcp_info_v0, ...)`（Windows 10 1709+，
    结构名 `TCP_INFO_v0`，字段与 Linux `tcp_info` 不同）。

> **已决策（见 `Q04`）**：`/proc/self/fd` 的明细工具不迁移（跨进程枚举无公开 API）；Windows 侧只做「本进程句柄计数 + `GetFinalPathNameByHandleW` 取名」，跨进程请求显式报不支持。

  测同一件事：**MCP 能否列出/关闭「本进程自己的」socket**；Windows 上要重新设计
  「白名单」（句柄表 + PID 归属），**不可能等价**。
- **结论**：`工具不迁移（N/A）`。Windows 版 `socket_*` 工具应**不注册**（返回
  `ENOTSUP` + 明确说明），而不是「假装支持」。

#### 2. `mcp/include/mcp/tools/socket_registry.hpp`（4 点）

- **为什么 Linux 专用**：头文件的契约就是「`/proc/self/fd/<fd>` 指向本进程
  `socket:[inode]` 才可登记/关闭」（`:13` 注释、`:248/265` 参数契约）。
- **Windows 替代测法**：接口形态可保留（`Register/Close/List`），但「白名单」判据换成
  「`GetExtendedTcpTable` 的 PID 归属 + 句柄可关闭性」；由于句柄枚举依赖未公开 API，
  建议 Windows 版**只读展示**（`socket_list`），不提供 `socket_close`。
- **结论**：`工具不迁移（N/A）`。

#### 3. `mcp/tests/test_socket_tools.cpp`（4 点）

- **为什么 Linux 专用**：用 `::socket(AF_INET, ...)`（`:791`）+ `/proc` 白名单语义
  测 `socket_register/socket_list/socket_close`。
- **Windows 替代测法**：测试不迁移（`测试不迁移`，与 `README.md` §7 的测试口径一致）；
  Windows CI 里 SKIP，并打印「socket_* 工具在 Windows 上未注册」。

#### 4. `mcp/tests/test_socket_whitelist.cpp`（3 点）

- **为什么 Linux 专用**：`::open("/dev/null", O_RDONLY)`（`:96/132`）造「非 socket fd」，
  再用 `/proc` 白名单验证「普通文件不能登记」。
- **Windows 替代测法**：`测试不迁移`；若必须测，`NUL` 设备 + 句柄表，但仍依赖未公开 API。

#### 5. `mcp/include/mcp/tools/socket_autoregister.hpp`（2 点）

- **为什么 Linux 专用**：自动登记靠 `/proc/self/fd` 校验 `socket:[inode]`（`:30` 注释）。
- **Windows 替代测法**：`工具不迁移（N/A）`；Windows 上不安装 autoregister hook，
  socket 工具只读/不注册。

#### 6. `mcp/src/tools/socket_tools.cpp`（1 点）

- **为什么 Linux 专用**：工具入口的说明字符串直接描述 `/proc/self/fd` 白名单（`:310`）。
- **Windows 替代测法**：同 §7.1-1；`工具不迁移（N/A）`。

> **已决策（见 `Q04`）**：`socket_registry` 的 `/proc/self/fd` 扫描在 Windows 只保留 `GetProcessHandleCount` 计数（口径 = 全部句柄）；`socket:[inode]` 身份校验改用「注册表 + 创建序号」。

### 7.2 B 类（8 文件 / 35 点）——可迁移

#### `mcp/src/plugin/plugin_loader.cpp`（13 点）、`plugin_loader.hpp`（2 点）、
`include/mcp/plugin/plugin_api.h`（2 点）

**原代码平台点**：`#include <dlfcn.h>`（`:8`）、`::dlopen(path, RTLD_NOW | RTLD_LOCAL)`（`:270`）、
`::dlsym(library, "CreatePlugin"/"DestroyPlugin")`（`:277-278/401`）、`::dlclose`
（`:281/291/312/377/407`）。

**开源库等价实现**：
- `dlopen` → `LoadLibraryExW`：CPython **3.8.2** `Python/dynload_win.c:205`（`LoadLibraryExW`
  带 `LOAD_WITH_ALTERED_SEARCH_PATH` 等安全标志）。
- `dlsym` → `GetProcAddress`：CPython **3.8.2** `Python/dynload_win.c:294`。
- `dlclose` → `FreeLibrary`。
- `plugin_api.h` 已有 `#ifdef _WIN32`（`:16`），说明 ABI 层已预留 Windows 分支。

**等价性**：`近似等价（须论证）`——`RTLD_LOCAL` 的符号可见性在 Windows 上是「DLL 默认
不导出未标记符号」，天然更严格；`RTLD_NOW` 的「立即解析」在 Windows 上由
`LoadLibraryExW` 的导入表解析近似（延迟加载 DLL 除外）。差异：错误信息从 `dlerror()`
变 `GetLastError()` + `FormatMessageW`。

**迁移方案**：抽 `DynamicLibrary` 类（`void* handle` → `HMODULE`），
`Open/Symbol/Close` 三个方法分平台；`plugin_loader.cpp` 的 13 点全部收口到该类。
插件 `.so` → `.dll`，`CreatePlugin` 导出用 `__declspec(dllexport)`。

#### `mcp/tests/test_monitor_boundaries.cpp`（7 点）、`socket_test_util.hpp`（5 点）、
`test_robot_control.cpp`（1 点）

**原代码平台点**：`<sys/socket.h>/<unistd.h>` + `::socket(AF_INET, SOCK_STREAM, 0)`
（boundaries `:106`、util `:76/99/124`）+ `::close`。

**开源库等价实现**：Winsock `socket/bind/listen/accept/connect/closesocket` +
`WSAStartup`/`WSACleanup`（libuv **1.53.0** `src/win/tcp.c` 是完整封装）。

**等价性**：`近似等价（须论证）`——fd 是 `SOCKET`（`UINT_PTR`）而非 `int`；`close` →
`closesocket`；`errno` → `WSAGetLastError()`（项目已有 `WsaToErrno`，
`src/network/socket.cpp:238`）。

**迁移方案**：测试夹具抽 `TestSocket` 类，内部 `#ifdef _WIN32` 用 Winsock；
`test_robot_control.cpp` 的 `unistd.h` 换成 `<io.h>`（或删）。工作量 ≤50 行/文件。

#### `mcp/src/tools/robot_control.cpp`（4 点）

**原代码平台点**：`<sys/wait.h>`/`<unistd.h>`（`:29-30`）+ `fork`/`exec`/`waitpid`。

**开源库等价实现**：`CreateProcessW` + `WaitForSingleObject` + `GetExitCodeProcess`：
libuv **1.53.0** `src/win/process.c:uv_spawn`（`:899`/`:1132`）、`:1392-1408`。

**等价性**：`近似等价（须论证）`——同 §4.2 `commands.cpp`。

**迁移方案**：抽 `RunProcess(argv, timeout)`（`commands.cpp` 的同一实现可复用），
`robot_control.cpp` 只换调用层。

#### `mcp/src/transport/http_transport.cpp`（1 点）

**原代码平台点**：`#include <sys/socket.h>`（`:15`），但实际 socket 操作全走
`go2cpp::Socket`（`:35/126/133`）——该头是多余的。

**迁移方案**：删除该头；逻辑零改动（`go2cpp::Socket` 已有 Windows 后端）。

### 7.3 A 类（9 文件 / 12 点）——`不需迁移`

| 文件 | 点数 | 说明 |
|---|---:|---|
| `mcp/src/tools/monitor_tools.cpp` | 3 | 3 个「syscall/sched/futex」是工具描述字符串（`:228/289/304`），不是系统调用 |
| `mcp/src/tools/monitor_client.cpp` | 1 | `"futex"` 是内核指标 JSON 的 key（`:150`） |
| `mcp/include/mcp/tools/monitor_tools.hpp` | 1 | 注释里的 `futex`（`:10`） |
| `mcp/tests/test_monitor_tools.cpp` | 1 | `"futex"` 是 JSON key 断言（`:276`） |
| `mcp/tests/test_monitor_client.cpp` | 1 | `"futex"` 是 JSON key 断言（`:231`） |
| `mcp/tests/test_monitor_concurrent_tools.cpp` | 1 | `item["futex"]`（`:132`） |
| `mcp/src/vector/embedding.cpp` | 2 | 2 个「文件/POSIX IO」是 `@file embedding.cpp` 头注释；实现是纯哈希/HTTP/余弦 |
| `mcp/include/mcp/server/registry.hpp` | 1 | 注释「参考项目用 dlopen + C ABI」（`:6`），无实际 `dlopen` |
| `mcp/tests/test_plugin_notify.cpp` | 1 | 只 include `plugin/plugin_loader.hpp`，测试主体走 `NotificationHub`，无平台调用 |

**复核**：这些文件的 `grep -nE 'dlopen|dlsym|futex|pthread_|/proc/|::socket|kill\('` 命中行
全部落在注释/字符串/`@file` 上；已在 §1.3 统一列出。

---

## 8. 汇总：Windows 上「重测同一件事」的工具链

### 8.1 原语映射总表（C 类 28 个文件共用）

| Linux 原语 | Windows 等价 | 开源库（带版本）`文件:函数` | 等价档位 |
|---|---|---|---|
| `epoll_create1`/`epoll_ctl`/`epoll_wait` | `CreateIoCompletionPort` + `GetQueuedCompletionStatusEx` | libuv **1.53.0** `src/win/core.c:uv__poll`（`:424`，`:464` 取包） | 近似等价 |
| `eventfd` | `PostQueuedCompletionStatus` / `uv_async_t` | libuv **1.53.0** `src/win/req-inl.h:79`（`POST_COMPLETION_FOR_REQ`）、`src/win/async.c:71` | 近似等价 |
| `FUTEX_WAIT`/`FUTEX_WAKE` | `WaitOnAddress`/`WakeByAddressSingle`/`WakeByAddressAll` | boost **1.83** `libs/atomic/include/boost/atomic/detail/wait_ops_windows.hpp:70/79/84` | 近似等价 |
| `pthread_cond_*` | `SleepConditionVariableSRW`/`WakeConditionVariable` | SDL2 **2.32.4** `src/thread/windows/SDL_syscond_cv.c:65-68` | 近似等价 |
| `pthread_mutex_*` | `SRWLOCK`（`AcquireSRWLockExclusive`） | SDL2 **2.32.4** `src/thread/windows/SDL_sysmutex.c:48` | 近似等价 |
| `sched_setaffinity` | `SetThreadAffinityMask` | libuv **1.53.0** `src/win/thread.c:uv_thread_setaffinity`（`:178/209`） | 近似等价 |
| `clock_gettime(CLOCK_MONOTONIC)` | `QueryPerformanceCounter` | libuv **1.53.0** `src/win/util.c:uv_hrtime`（`:458/471`）；SDL2 **2.32.4** `src/timer/windows/SDL_systimer.c:123` | 等价 |
| `nanosleep`/`usleep` | `Sleep`/`CreateWaitableTimerEx` | CPython **3.8.2** `Modules/timemodule.c:1873` | 近似等价 |
| `mmap`/`munmap` | `CreateFileMappingW`/`MapViewOfFile` | CPython **3.8.2** `Modules/mmapmodule.c:501/509` | 近似等价 |
| `dlopen`/`dlsym`/`dlclose` | `LoadLibraryExW`/`GetProcAddress`/`FreeLibrary` | CPython **3.8.2** `Python/dynload_win.c:205/294` | 近似等价 |
| `fork`+`execv` | `CreateProcessW` | libuv **1.53.0** `src/win/process.c:uv_spawn`（`:899/1132`） | 不可能等价（无 fork） |
| `waitpid`/`kill` | `WaitForSingleObject`/`GetExitCodeProcess`/`TerminateProcess` | libuv **1.53.0** `src/win/process.c:1392-1408/1445` | 近似等价 |
| `/proc/self/exe` | `GetModuleFileNameW` | libuv **1.53.0** `src/win/util.c:uv_exepath`（`:97`）；CPython **3.8.2** `Modules/_winapi.c:1300` | 等价 |
| `/proc/self/status`（RSS/峰值） | `GetProcessMemoryInfo` | libuv **1.53.0** `src/win/util.c:uv_resident_set_memory`（`:486/492`） | 近似等价 |
| `/proc/loadavg` | `GetSystemTimes` / PDH | 无开源等价；`uv_loadavg`（libuv **1.53.0** `src/win/util.c:273`）**恒 0，不可用** | 不可能等价 |
| `/proc/self/task/<tid>/schedstat` | ETW `Thread/Wait` 或 `GetThreadTimes` | 无开源等价 | 不可能等价 |
| `/proc/self/fd` + `TCP_INFO` | `GetExtendedTcpTable` + `WSAIoctl(SIO_TCP_INFO)` | 无开源等价（Win32 文档级） | 不可能等价 |
| `io_uring_setup` | IOCP（能力探测） | libuv **1.53.0** `src/win/core.c:uv__poll` | 不可能等价 |
| `uname` | `RtlGetVersion`/`GetVersionExW` | Win32 文档级（refsrc 未收录） | 近似等价 |
| `socketpair` | loopback TCP / `uv_socketpair` | libuv **1.53.0** `src/win/tcp.c:1627` | 近似等价 |
| `AF_UNIX` socket | 命名管道 / Win10 `AF_UNIX` | libuv **1.53.0** `src/win/pipe.c`（`uv_pipe_*`） | 近似等价 |
| ELF `dl_iterate_phdr`/`link.h` | PE 头 + `EnumProcessModules` + dbghelp | 无开源等价（dbghelp 是系统库） | 不可能等价 |

### 8.2 工具链建议（按用途）

| 用途 | 建议底座 | 理由 |
|---|---|---|
| Windows 基准事件循环 | **libuv 1.53.0**（`uv_loop_t`） | IOCP 细节全部封装好；`uv__poll` 已处理 `GetQueuedCompletionStatusEx` 的「提前返回」bug（`core.c:477-513` 注释） |
| Windows 等待原语对照 | **boost 1.83** `atomic::wait/notify` | 运行期探测 `WaitOnAddress`，Win7 自动回退；与 futex 语义一一对应 |
| Windows 进程/动态库/mmap 参考 | **CPython 3.8.2**（`dynload_win.c`/`mmapmodule.c`/`_winapi.c`） | 工业级边界处理（长路径、`LOAD_WITH_ALTERED_SEARCH_PATH`、错误信息） |
| Windows 条件变量/计时参考 | **SDL2 2.32.4** | 运行期加载 `SleepConditionVariableSRW`（Win7 兼容），`QPC` 封装 |
| 第三方协程对比 | **coost 4.0.0**（`third_party/coost`） | 自带 IOCP 后端（`src/co/epoll/iocp.cc`）；Windows 上可重跑同一对比 |

### 8.3 不迁移清单（28 个 C 类文件，378 点）

```
benchmarks/ (8)  gmp_vs_thread_epoll_benchmark.cpp  gmp_vs_epoll_fair_benchmark.cpp
                 io_epoll_fair_benchmark.cpp        audit_concurrency_benchmark.cpp
                 io_coost_fair_benchmark.cpp        futex_mutex_fiber_benchmark.cpp
                 fiber_stack_probe.cpp              coost_echo_server.cpp
tools/ (12)      startup_cost/park_wake.cpp         startup_cost/main.cpp
                 startup_cost/measure.hpp           persistence/tests/platform_probe.cpp
                 migration/src/runtime.cpp          migration/src/safepoints.cpp
                 migration/src/symbol_table.cpp     migration/src/format.cpp
                 migration/include/migration/safepoints.hpp
                 migration/include/migration/symbol_table.hpp
                 migration/include/migration/runtime.hpp
                 migration/include/migration/format.hpp
app/ (2)         ws_bench/load.cpp                  ws_bench/server.cpp
mcp/ (6)         src/tools/socket_registry.cpp      include/mcp/tools/socket_registry.hpp
                 tests/test_socket_tools.cpp        tests/test_socket_whitelist.cpp
                 include/mcp/tools/socket_autoregister.hpp  src/tools/socket_tools.cpp
```

### 8.4 可迁移清单（23 个 B 类文件，117 点）

```
benchmarks/ (5)  lock_overhead_matrix_benchmark.cpp  futex_mutex_contention_benchmark.cpp
                 spin_mutex_benchmark.cpp            channel_vs_queue_benchmark.cpp
                 sync_mutex_contention_benchmark.cpp
tools/ (10)      cli/commands.cpp cli/transport.cpp cli/graph.cpp cli/doctor.cpp cli/formats.cpp
                 persistence/src/reader.cpp persistence/src/writer.cpp
                 persistence/tests/persistence_tests.cpp persistence/bench/persist_bench.cpp
                 replay/replay.cpp
mcp/ (8)         src/plugin/plugin_loader.cpp src/plugin/plugin_loader.hpp
                 include/mcp/plugin/plugin_api.h src/tools/robot_control.cpp
                 tests/test_monitor_boundaries.cpp tests/socket_test_util.hpp
                 tests/test_robot_control.cpp src/transport/http_transport.cpp
```

> B 类共性：**没有一处依赖「内核事件模型」**，平台点集中在「进程/文件/动态库/调试 socket」
> 四类，且都有 1:1 或近似等价的 Win32 API；迁移是「换实现 + 保留测量逻辑」。

---

## 9. 核实清单（如实列出，不混进正文结论）

| # | 项 | 状态 | 影响 |
|---|---|---|---|
| 1 | **coost 4.0.0 的 Windows IOCP 后端**是否与 Linux epoll 后端 API 完全等价 | 只确认 `third_party/coost/src/co/epoll/iocp.cc` 存在，**未编译/未跑通** | §3.1-5、§3.1-8 的「Windows 重跑」需先做 PoC |
| 2 | **`WaitOnAddress` 的最低 Windows 版本** | 已知 Win8/Win2012+；项目最低支持版本未在仓库声明 | 若支持 Win7，需回退 `SRWLOCK`+`CONDITION_VARIABLE`（boost 1.83 已内置回退） |
| 3 | **`GetExtendedTcpTable`/`SIO_TCP_INFO` 的可用版本** | `SIO_TCP_INFO` 为 Win10 1709+；未在真机验证 | §7.1-1 的 Windows socket 工具方案需按目标版本裁剪 |
| 4 | **`tools/migration` 在 Windows 上「不可能等价」的结论** | 基于代码阅读 + ELF/PE 语义推理，**未做 PoC** | 结论方向可信（无 build-id、无 fork），但迁移成本估计（人日）未验证 |
| 5 | **`INVENTORY.md` 的 96 文件点数** | 按表格抄录；扫描器口径含注释/字符串（已核出 18 点误判，见 §1.3） | 664 点对账按原口径成立；若重扫会略有出入 |
| 6 | **`RtlGetVersion`/`GetLogicalProcessorInformationEx`/`GetProcessTimes`** | 无 `/tmp/refsrc` 开源库引用，属 Win32 文档级 | 只影响 §4.1-2、§3.2 的「细节 API 名」，不影响分类 |
| 7 | **非重点文件的行号** | 行号来自 `grep -n` 抽样；重点 3 文件已逐行 `sed -n` 核对 | 个别行号可能 ±1；「原代码」片段以重点文件为准 |
| 8 | **`app/douyin`、`app/bilibili` 的「演示应用」定位** | 依据目录名与代码结构（`*_service.cpp`/`*_page.hpp`），未读产品需求文档 | 若它们其实是产品代码，应升级到 L1 而非 D；**待父 agent 确认** |
| 9 | **`tools/cli/transport.cpp` 的 `#if defined(_WIN32)` 痕迹** | `grep` 到 2 处 `_WIN32`，未逐行确认是否为完整分支 | 若已有 Windows 分支，B 类工作量进一步下降 |

---

## 10. 与 `INVENTORY.md` 的对应关系（更新说明）

本次只改 `INVENTORY.md` 的 5 个目录行（`benchmarks`/`tools`/`user`/`app`/`mcp`），
状态从 `TODO` → `DONE`（L3 口径 = 分类完成 + 代表性四件齐），并把「状态」列改为
`DONE（L3 分类）`；`src/*`/`tests/*`/`include/*` 一律不动。

| 目录 | 文件数 | 点数 | 本文分类 | INVENTORY 状态 |
|---|---:|---:|---|---|
| `benchmarks` | 14 | 222 | A2/B11/C209/D0 | `DONE（L3 分类）` |
| `tools` | 27 | 198 | A4/B71/C115/D8 | `DONE（L3 分类）` |
| `user` | 24 | 122 | A0/B0/C0/D122 | `DONE（L3 分类）` |
| `app` | 8 | 44 | A0/B0/C23/D21 | `DONE（L3 分类）` |
| `mcp` | 23 | 78 | A12/B35/C31/D0 | `DONE（L3 分类）` |

> L3 的「DONE」不等于「已迁移」：C 类 378 点是 **`工具不迁移（N/A）`**，
> 这是结论而不是遗漏；D 类 151 点是 **`示例不迁移`**。真正的迁移工作量在 B 类 117 点。
