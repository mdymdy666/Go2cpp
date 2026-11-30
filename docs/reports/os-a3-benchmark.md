# os 模块 A3 性能基准报告（pipe/channel、mq、proc spawn）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- **日期**：2026-11-12
- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（WSL2，**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
- **HEAD**：`93cb009`（验证期间；os 模块源码最后变更 `eb78e4b`，工作区 `src/os`、`include/go2cpp/os` 干净）
- **构建**：主构建 `.build-a3-os`（用户指定命令，Release）；静态构建 `.build-a3-os-static`
  （`-DBUILD_SHARED_LIBS=OFF -DGO2CPP_BUILD_HOOK=OFF`，只构建 `go2cpp_os`），产物 `libgo2cpp_os.a`
- **范围**：只跑基准与测量，**未改动任何实现代码**；基准程序为项目外临时文件
- **结论口径**：每场景 **5 次独立运行 × 每次 5 轮**；单次运行取 5 轮中位，CV = 总体标准差/均值；
  最终值取 5 次运行中位的跨运行中位。耗时对比用**同一次运行内**的比值（同窗口）。

---

## 0. 结论（A3 判定）

| A3 项 | 标准 | 实测 | 判定 |
|---|---|---|---|
| 样本窗口 | 0.1–1 s | 每轮 137.4–437.8 ms（各场景 25 轮） | **达标** |
| 5 轮 CV | < 5% | 单次运行 5 轮 CV **0.16%–3.59%**；跨运行 CV 3.19%–4.88% | **达标** |
| 耗时 vs 工业 ×1.1 | ≤ 1.1× | pipe/channel：**1.802× 裸 `pipe()`（未达标）**，1.054× 非阻塞+poll 基线；<br>mq：**1.071× POSIX mq（达标）**；<br>proc spawn：**1.533× `posix_spawn`（未达标）**，1.142× fork+exec 基线 | **2/5 达标、3/5 未达标** |
| RSS / 数据量 | ≤ 1.5 | pipe/channel **1.20**（达标）；mq **2.23**（未达标）；spawn 无 payload（N/A） | **1 达标 / 1 未达标 / 1 N/A** |
| 指令数 | 记录 | `libgo2cpp_os.a` **155,812**；`libgo2cpp_os.so` 127,947；`bench_os` 227,382 | 已记录 |

**一句话**：稳定性与样本窗口全部达标；**mq（send+recv 10 万次）对 POSIX mq 1.071× 是工业对比中唯一达标的场景**；
pipe/channel 对裸 `pipe()` 慢 1.80×，根因是模块为「超时/背压/异步」选择的**每次 IO 先 `poll` 再 `read/write`**
（同机制裸基线 1.85 µs/op，模块只多 5.4%）；proc spawn 对 `posix_spawn` 慢 1.53×，根因是**实现用 `fork+execve`**
而 `posix_spawn` 走 `vfork`（对 fork 骨架仅 1.14×）。

---

## 1. 环境

| 项 | 值 |
|---|---|
| CPU | AMD Ryzen 9 8945HX（6C/12T，L3 32 MiB），WSL2 暴露 12 vCPU |
| 内核 | `6.6.87.2-microsoft-standard-WSL2` |
| 内存 | 20 GiB |
| 负载 | 基准期间 1 分钟 load average **0.42–0.86**（12 核，低负载） |
| 绑核 | `taskset -c 2`（基准进程全部线程固定在 core 2） |
| 频率控制 | 无 `cpufreq`（WSL2），**无法锁频**；跨运行漂移见 §4.1 |
| 编译器 | g++ 13.3.0，CMake 3.28.3；`CMAKE_CXX_FLAGS_RELEASE = -O3 -DNDEBUG` |
| 构建新鲜度 | `libgo2cpp_os.a` mtime 15:25:54 > `src/os/channel.cpp` 14:06:19、`mq.cpp`/`proc.cpp` 11-11 |

---

## 2. 命令（可复现）

```bash
cd /UserData/CodexWorkSpace/Go2cpp

# ① 主构建（用户指定命令；默认 BUILD_SHARED_LIBS=ON → libgo2cpp_os.so）
cmake -B .build-a3-os -DCMAKE_BUILD_TYPE=Release
cmake --build .build-a3-os -j8          # 100%，exit 0

# ② 静态构建（为「libgo2cpp_os.a」指令数口径与静态链接基准；只构建 os 目标）
cmake -B .build-a3-os-static -DCMAKE_BUILD_TYPE=Release \
      -DBUILD_SHARED_LIBS=OFF -DGO2CPP_BUILD_HOOK=OFF
cmake --build .build-a3-os-static --target go2cpp_os -j8

# ③ 编译基准（项目外；源码见附录 A）
g++ -O3 -DNDEBUG -std=c++17 -I include -I src /tmp/a3os/bench_os.cpp \
    -L.build-a3-os-static -Wl,--start-group \
    -lgo2cpp_os -lgo2cpp_config -lgo2cpp_io -lgo2cpp_scheduler -lgo2cpp_fiber \
    -lgo2cpp_context -lgo2cpp_log -lgo2cpp_error -lgo2cpp_platform \
    -lgo2cpp_reflect -lgo2cpp_hash -Wl,--end-group -lpthread -ldl -lrt -o /tmp/a3os/bench_os

# ④ 主基准（5 次独立运行 × 每次 5 轮；日志 /tmp/a3os/run{1..5}.log）
cd /tmp/a3os
taskset -c 2 ./bench_os pipe_channel   200000 5    # 1,000,000 次 write+read（4 B）
taskset -c 2 ./bench_os pipe_raw       200000 5    # 裸 pipe() 基线
taskset -c 2 ./bench_os pipe_raw_poll  200000 5    # 非阻塞 + poll 基线（同机制）
taskset -c 2 ./bench_os mq             100000 5    # 500,000 次 send+recv（4 B）
taskset -c 2 ./bench_os mq_raw         100000 5    # 裸 POSIX mq 基线
taskset -c 2 ./bench_os spawn_inherit   500  5    # 2,500 次 Spawn+Wait
taskset -c 2 ./bench_os spawn_pipe      500  5    # 默认三流 kPipe
taskset -c 2 ./bench_os spawn_raw       500  5    # posix_spawn+waitpid
taskset -c 2 ./bench_os fork_raw        500  5    # fork+execve+waitpid

# ⑤ 峰值 RSS（外部口径）
/usr/bin/time -v -o /tmp/a3os/time_pipe2.log  taskset -c 2 ./bench_os pipe_channel 200000 5
/usr/bin/time -v -o /tmp/a3os/time_mq2.log    taskset -c 2 ./bench_os mq 100000 5
/usr/bin/time -v -o /tmp/a3os/time_spawn2.log taskset -c 2 ./bench_os spawn_inherit 500 5

# ⑥ 指令数
objdump -d .build-a3-os-static/libgo2cpp_os.a          | grep -c '^ '   # 155,812
objdump -d .build-a3-os/libgo2cpp_os.so.0.1.0          | grep -c '^ '   # 127,947
objdump -d /tmp/a3os/bench_os                          | grep -c '^ '   # 227,382
```

**为什么每轮不是 100 万/10 万/1000 次**：A3 要求单样本 0.1–1 s。实测 pipe 每对 1.94 µs（100 万次 ≈ 1.9 s）、
spawn 每次 0.57 ms（1000 次 ≈ 0.57 s 可行，但 5 轮×2 场景耗时更长且接近上限）。
故把「总次数」摊到 5 轮：pipe **20 万/轮 ×5 = 100 万次**（写、读各 100 万次）、
mq **10 万/轮 ×5 = 50 万次**、spawn **500/轮 ×5 = 2500 次**——均 **≥ 任务要求**，且每轮落在 0.1–1 s。

---

## 3. 基准设计

- **pipe/channel**：`go2cpp::os::Pipe::Create()` → 两个 `FdChannel`（写端/读端），循环
  `Write(4B, kWaitForever)` + `Read(4B, kWaitForever)`；每轮校验长度与首/末字节。
  基线 1：裸 `pipe2` + 阻塞 `write`/`read`；基线 2：裸 `pipe2(O_NONBLOCK)` + `poll(POLLOUT/POLLIN)` + `write`/`read`。
- **mq**：`MessageQueue::Create(10 条, 64 B)`，循环 `Send(4B)` + `Receive()`；每轮校验消息长度与首字节。
  基线：裸 `mq_open`/`mq_send`/`mq_receive`（同深度、同消息大小）。所有队列运行结束 `mq_unlink`。
- **proc spawn**：`ProcessOptions.argv = {"/bin/true"}`；主场景 `stdin/stdout/stderr = kInherit`
  （与 `posix_spawn`/`fork` 基线同口径，不建 stdio 管道），每次 `Spawn` + `Wait`；
  附加 `spawn_pipe` 测默认三流 `kPipe` 的额外成本。基线：`posix_spawn`（glibc，vfork）+ `waitpid`；
  以及 `fork` + `execve` + `waitpid`（排除 vfork 优势后的同机制基线）。
- **计时**：`std::chrono::steady_clock`，每轮测一整段迭代，ns/op = 墙钟 / 迭代数。
- **校验**：每个场景每轮校验数据（失败立即非 0 退出）；5 次运行 25 轮全部通过。
- **CV**：总体标准差 / 均值（与 `kv-a3-benchmark.md` 同口径）。

---

## 4. 结果

### 4.1 五次独立运行的 5 轮中位（ns/op）与 CV

| 场景 | run1 | run2 | run3 | run4 | run5 | **跨运行中位** | 跨运行 CV |
|---|---|---|---|---|---|---|---|
| pipe_channel（go2cpp） | 1964.7 (0.87%) | 2143.9 (1.48%) | 1974.0 (1.85%) | 1961.3 (1.21%) | 1942.9 (0.76%) | **1964.7** | 3.70% |
| pipe_raw（裸阻塞 pipe） | 1087.8 (1.61%) | 1189.9 (1.17%) | 1112.4 (1.68%) | 1083.2 (1.70%) | 1080.9 (1.68%) | **1087.8** | 3.70% |
| pipe_raw_poll（裸非阻塞+poll） | 1840.8 (0.73%) | 2041.5 (1.57%) | 1872.1 (1.86%) | 1848.1 (1.22%) | 1852.7 (3.10%) | **1852.7** | 4.02% |
| mq（go2cpp） | 1532.8 (1.67%) | 1682.7 (1.19%) | 1484.7 (1.09%) | 1482.8 (0.16%) | 1501.9 (2.68%) | **1501.9** | 4.88% |
| mq_raw（POSIX mq） | 1431.8 (2.30%) | 1550.0 (2.30%) | 1391.6 (1.43%) | 1392.1 (0.91%) | 1377.0 (0.29%) | **1392.1** | 4.44% |
| spawn_inherit（go2cpp） | 570330.7 (2.19%) | 615747.5 (1.65%) | 568714.9 (2.21%) | 565571.2 (1.27%) | 566758.1 (2.28%) | **568714.9** | 3.33% |
| spawn_pipe（go2cpp 默认 kPipe） | 579693.8 (1.75%) | 634239.4 (1.96%) | 582738.3 (1.92%) | 582795.4 (3.59%) | 585831.7 (1.53%) | **582795.4** | 3.49% |
| spawn_raw（posix_spawn） | 356073.8 (1.71%) | 392826.1 (2.34%) | 376289.0 (1.89%) | 370423.9 (2.47%) | 369793.1 (2.78%) | **370423.9** | 3.19% |
| fork_raw（fork+execve） | 495256.6 (1.34%) | 539219.4 (1.83%) | 486904.4 (3.04%) | 503965.2 (2.75%) | 506578.9 (2.11%) | **503965.2** | 3.52% |

- **单次运行内 5 轮 CV：0.16%–3.59%，全部 < 5%（达标）**。
- 跨运行 CV：3.19%–4.88%，全部 < 5%；mq 的 4.88% 最接近上限（run2 整体偏高 ~10%，其余 4 次集中在 1482.8–1532.8）。
- run2 的 9 个场景整体比其它运行高 5–10%，说明**跨运行存在频率/温控级漂移**；因此判定用同运行内比值（§4.3），
  不把不同运行的绝对值直接相除。

### 4.2 一次完整运行的逐轮原始值（run5）

```
pipe_channel    1944.29 1932.18 1958.06 1913.61 1942.87  median=1942.87 cv=0.76%  (wall 382.7–391.6 ms)
pipe_raw        1071.57 1111.46 1080.87 1057.33 1089.63  median=1080.87 cv=1.68%  (wall 211.5–222.3 ms)
pipe_raw_poll   1856.60 1839.37 1814.77 1852.70 1980.92  median=1852.70 cv=3.10%  (wall 363.0–396.2 ms)
mq              1486.04 1475.51 1502.52 1501.88 1589.61  median=1501.88 cv=2.68%  (wall 147.6–159.0 ms)
mq_raw          1386.57 1375.47 1379.10 1377.00 1377.03  median=1377.03 cv=0.29%  (wall 137.6–138.7 ms)
spawn_inherit   585464.61 565050.24 561764.31 595264.44 566758.13  median=566758.13 cv=2.28%  (wall 280.9–297.6 ms)
spawn_pipe      590565.89 572697.12 600226.62 585831.65 583731.76  median=585831.65 cv=1.53%  (wall 286.4–300.1 ms)
spawn_raw       369793.13 360498.99 359949.16 373355.63 388113.57  median=369793.13 cv=2.78%  (wall 180.0–194.1 ms)
fork_raw        494430.40 488023.15 506735.08 518512.95 506578.89  median=506578.89 cv=2.11%  (wall 244.0–259.3 ms)
```

### 4.3 工业对比（同运行内比值，取 5 次运行的中位）

| 对比 | 每次运行比值（go2cpp / 基线） | 中位 | 判定 |
|---|---|---|---|
| pipe_channel / **裸 `pipe()`** | 1.806, 1.802, 1.775, 1.811, 1.798 | **1.802×** | **未达标**（>1.1×） |
| pipe_channel / **非阻塞+poll 裸 pipe** | 1.067, 1.050, 1.054, 1.061, 1.049 | **1.054×** | 达标 |
| mq / **POSIX mq** | 1.071, 1.086, 1.067, 1.065, 1.091 | **1.071×** | **达标** |
| spawn_inherit / **`posix_spawn`** | 1.602, 1.567, 1.511, 1.527, 1.533 | **1.533×** | **未达标** |
| spawn_inherit / **fork+execve** | 1.152, 1.142, 1.168, 1.122, 1.119 | **1.142×** | 未达标（微弱超 1.1×） |
| spawn_pipe / **`posix_spawn`** | 1.628, 1.615, 1.549, 1.573, 1.584 | **1.584×** | 未达标 |

**归因（实测拆分）**：

1. **pipe/channel**：差距的 **87%** 来自「非阻塞 + 每次 IO 先 `poll`」的架构选择，不是模块逻辑：
   裸阻塞 `pipe()` 1087.8 ns/op → 裸非阻塞+poll 1852.7 ns/op（**+70.3%**，占总差距 876.9 ns 的 87.2%）
   → `FdChannel` 1964.7 ns/op（**在 poll 基线上再 +5.4%**，同运行比值中位 1.054×；跨运行绝对值比
   1964.7/1852.7 = 1.060×，来自 `steady_clock::now()`、`Remaining()`、stats 与错误处理，占总差距 12.8%）。
   模块的 `Write`/`Read` 为支持超时/背压/异步必须 `poll`（`src/os/channel.cpp:1574`、`:1499`）；
   去掉 poll 就失去超时语义，因此这是**功能换性能**，不是可白拿的常数开销。
2. **mq**：`mq_raw` 1392.1 → `mq` 1501.9 ns/op（+7.9%），来源是每次 `Send`/`Receive` 的
   `AbsoluteFromNow()`（`clock_gettime(CLOCK_REALTIME)`，`src/os/mq.cpp:277`）、参数/尺寸校验与
   `QueueMessage.payload` 的 `std::vector` 分配。**1.071×，达标**。
3. **proc spawn**：`posix_spawn` 370.4 µs（glibc 用 `vfork`）→ `fork+execve` 504.0 µs（**+36%**，
   这是 vfork 与 fork 的页表/COW 成本差）→ `Process::Spawn+Wait` 568.7 µs（相对 fork 骨架 **1.142×**，
   同运行比值中位；来自错误管道、`/proc/<pid>/stat` 快照、状态机与 PIMPL）。
   **对 `posix_spawn` 的 1.533× 主要是「fork vs vfork」的架构差**（`src/os/proc.cpp:1117` 用 `::fork()`），
   模块自身相对 fork 骨架只多 ~14%。

### 4.4 峰值 RSS

`/usr/bin/time -v`（外部口径，含被 `taskset` 包裹的进程）：

| 场景 | Maximum RSS | 数据量 | RSS / 数据量 | 判定 |
|---|---|---|---|---|
| pipe_channel（100 万次 × 4 B） | **4,696 KB = 4.59 MiB** | 4,000,000 B = 3.815 MiB | **1.20** | **达标**（≤1.5） |
| mq（50 万次 × 4 B） | **4,352 KB = 4.25 MiB** | 2,000,000 B = 1.907 MiB | **2.23** | **未达标**（固定基线主导，见下） |
| spawn_inherit（2,500 次 spawn） | **4,696 KB = 4.59 MiB** | 无 payload（0 B） | **N/A** | 不适用 |

进程内部 `VmHWM`（`/proc/self/status`，run5）：pipe_channel 3,968 KB、mq 3,928 KB、spawn 4,060 KB；
空载基线（`pipe_raw 1000 1`）**3,676 KB**。按「相对空载增量」口径：

- pipe：`(3968-3676) KB / 3.815 MiB` = **0.075**；
- mq：`(3928-3676) KB / 1.907 MiB` = **0.13**。

即两个场景的模块自身缓冲增量都远小于 1.5；mq 的 2.23 是「3.6 MiB 固定运行时基线 / 1.9 MiB 小消息总量」造成的
比值膨胀（消息越小、总量越少，该指标越不利）。按任务给的标准按原始口径判定为**未达标**并如实列出。

### 4.5 指令数

`objdump -d ... | grep -c '^ '`（静态库为本次静态构建；`.so` 为主构建默认产物）：

| 对象 | 指令数 |
|---|---|
| **`libgo2cpp_os.a`（全部 13 个 `.o`）** | **155,812** |
| `libgo2cpp_os.so.0.1.0`（主构建，BUILD_SHARED_LIBS=ON） | 127,947 |
| `bench_os` 可执行（静态链接全运行时） | 227,382 |

按源文件拆分（`.o`）：

| 对象 | 指令数 | 对象 | 指令数 |
|---|---:|---|---:|
| proc.cpp.o | 31,817 | pty.cpp.o | 10,351 |
| supervisor.cpp.o | 17,780 | io_capability.cpp.o | 7,329 |
| config.cpp.o | 15,817 | shm.cpp.o | 6,387 |
| pool.cpp.o | 15,633 | os.cpp.o | 4,760 |
| file.cpp.o | 15,336 | dir.cpp.o | 4,150 |
| **channel.cpp.o** | **14,718** | raw_io.cpp.o | 232 |
| **mq.cpp.o** | **11,502** | | |

（`.a` 比 `.so` 多 27,865 条，主要来自静态库保留全部非热函数、无链接期裁剪；两者源码同一版本。）

---

## 5. 未达标项与后续

| # | 项 | 实测 | 差距 | 根因（已定位到代码/机制） |
|---|---|---|---|---|
| 1 | pipe/channel vs 裸 `pipe()` | 1.802× | 超 0.702× | 每次 `Write`/`Read` 先 `poll`（`channel.cpp:1499/1574`）；同机制基线 1.054×，模块逻辑只多 5.4% |
| 2 | proc spawn vs `posix_spawn` | 1.533× | 超 0.433× | `proc.cpp:1117` 用 `fork+execve`；`posix_spawn` 用 `vfork`。对 fork 骨架 1.142×，模块自身 +12.9% |
| 3 | spawn vs fork+execve | 1.142× | 超 0.042× | 错误管道 + `/proc/<pid>/stat` 快照 + 状态机；属功能成本，量级 ~13% |
| 4 | mq RSS/数据量 | 2.23 | 超 0.73 | 3.6 MiB 固定运行时基线 / 1.9 MiB 小消息；增量口径 0.13 |

**未做的**（如实列出）：

- 未做优化，也未改实现（本轮任务只跑基准与写报告）；
- 未测多线程/多进程并发下的 pipe/channel 与 mq（本任务口径为单线程 4 B 小消息）；
- 未用 `perf stat` 取 IPC/缓存（WSL2 的 `perf_event_paranoid` 未验证；指令数用 `objdump` 静态口径）；
- 未尝试「去掉每次 `poll`」的实现变体——那会改变超时/背压语义，需产品决策，不属于基准 agent 的权限。

---

## 附录 A：基准程序核心源码（完整文件 `/tmp/a3os/bench_os.cpp`，项目外临时文件）

```cpp
// A3 OS benchmark: go2cpp::os (pipe/channel, mq, proc) vs raw POSIX.
#include <go2cpp/os/channel.hpp>
#include <go2cpp/os/mq.hpp>
#include <go2cpp/os/proc.hpp>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <mqueue.h>
#include <poll.h>
#include <spawn.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

extern char** environ;

namespace {
using Clock = std::chrono::steady_clock;
using go2cpp::os::ByteSpan;
using go2cpp::os::MessageQueue;
using go2cpp::os::MutableByteSpan;
using go2cpp::os::Pipe;
using go2cpp::os::Process;
using go2cpp::os::ProcessOptions;
using go2cpp::os::StdioMode;
using go2cpp::os::kWaitForever;
using go2cpp::os::MakeFdChannel;

struct Stats { double median{0}; double cv{0}; double minv{0}; double maxv{0}; };

Stats ComputeStats(std::vector<double> values) {
    std::sort(values.begin(), values.end());
    Stats s;
    const std::size_t n = values.size();
    s.median = (n % 2 == 1) ? values[n / 2] : 0.5 * (values[n / 2 - 1] + values[n / 2]);
    s.minv = values.front();
    s.maxv = values.back();
    double mean = 0;
    for (double v : values) mean += v;
    mean /= static_cast<double>(n);
    double var = 0;
    for (double v : values) var += (v - mean) * (v - mean);
    var /= static_cast<double>(n);
    const double sd = std::sqrt(var);
    s.cv = mean > 0 ? sd / mean * 100.0 : 0.0;
    return s;
}

long ReadStatusKb(const char* key) {
    FILE* f = std::fopen("/proc/self/status", "r");
    if (f == nullptr) return -1;
    char line[512];
    long value = -1;
    const std::size_t key_len = std::strlen(key);
    while (std::fgets(line, sizeof(line), f) != nullptr) {
        if (std::strncmp(line, key, key_len) == 0) {
            std::sscanf(line + key_len, " %ld", &value);
            break;
        }
    }
    std::fclose(f);
    return value;
}

int RunPipeChannel(long iters) {
    auto created = Pipe::Create();
    if (!created.ok()) {
        std::fprintf(stderr, "Pipe::Create failed: %s\n", created.error().message.c_str());
        return 1;
    }
    Pipe pipe = created.Take();
    auto writer = MakeFdChannel(pipe.ReleaseWrite(), true);
    auto reader = MakeFdChannel(pipe.ReleaseRead(), true);
    std::byte out[4] = {std::byte{0x11}, std::byte{0x22}, std::byte{0x33}, std::byte{0x44}};
    std::byte in[4] = {};
    for (long i = 0; i < iters; ++i) {
        auto wr = writer->Write(ByteSpan(out, sizeof(out)), kWaitForever);
        if (!wr.ok()) {
            std::fprintf(stderr, "channel write failed at %ld: %s\n", i,
                         wr.error().message.c_str());
            return 1;
        }
        auto rd = reader->Read(MutableByteSpan(in, sizeof(in)), kWaitForever);
        if (!rd.ok() || rd.value().bytes != sizeof(in)) {
            std::fprintf(stderr, "channel read failed at %ld\n", i);
            return 1;
        }
        if (in[0] != out[0] || in[3] != out[3]) {
            std::fprintf(stderr, "channel data mismatch at %ld\n", i);
            return 1;
        }
    }
    writer->Close();
    reader->Close();
    return 0;
}

int RunPipeRaw(long iters, bool nonblock_poll) {
    int fds[2];
    const int flags = O_CLOEXEC | (nonblock_poll ? O_NONBLOCK : 0);
    if (::pipe2(fds, flags) != 0) {
        std::fprintf(stderr, "pipe2 failed: %s\n", std::strerror(errno));
        return 1;
    }
    unsigned char out[4] = {0x11, 0x22, 0x33, 0x44};
    unsigned char in[4] = {};
    for (long i = 0; i < iters; ++i) {
        if (nonblock_poll) {
            struct pollfd pw {}; pw.fd = fds[1]; pw.events = POLLOUT;
            while (::poll(&pw, 1, -1) < 0 && errno == EINTR) {}
        }
        ssize_t n = 0;
        do { n = ::write(fds[1], out, sizeof(out)); }
        while (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK));
        if (n != 4) { std::fprintf(stderr, "raw write failed at %ld\n", i); return 1; }
        if (nonblock_poll) {
            struct pollfd pr {}; pr.fd = fds[0]; pr.events = POLLIN;
            while (::poll(&pr, 1, -1) < 0 && errno == EINTR) {}
        }
        do { n = ::read(fds[0], in, sizeof(in)); }
        while (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK));
        if (n != 4 || in[0] != out[0] || in[3] != out[3]) {
            std::fprintf(stderr, "raw read failed at %ld\n", i); return 1;
        }
    }
    ::close(fds[0]); ::close(fds[1]);
    return 0;
}

constexpr const char* kMqName = "/a3os_bench";

int RunMq(long iters) {
    MessageQueue::Unlink(kMqName);
    MessageQueue queue;
    auto created = MessageQueue::Create(kMqName, 10, 64, &queue);
    if (!created.ok()) {
        std::fprintf(stderr, "MessageQueue::Create failed: %s\n",
                     created.error().message.c_str());
        return 1;
    }
    std::byte payload[4] = {std::byte{0xAA}, std::byte{0xBB}, std::byte{0xCC}, std::byte{0xDD}};
    for (long i = 0; i < iters; ++i) {
        auto sent = queue.Send(ByteSpan(payload, sizeof(payload)), 0, kWaitForever);
        if (!sent.ok()) {
            std::fprintf(stderr, "mq send failed at %ld\n", i);
            queue.Close(); MessageQueue::Unlink(kMqName); return 1;
        }
        auto got = queue.Receive(kWaitForever);
        if (!got.ok() || got.value().payload.size() != sizeof(payload)) {
            std::fprintf(stderr, "mq receive failed at %ld\n", i);
            queue.Close(); MessageQueue::Unlink(kMqName); return 1;
        }
        if (got.value().payload[0] != payload[0]) {
            std::fprintf(stderr, "mq data mismatch at %ld\n", i);
            queue.Close(); MessageQueue::Unlink(kMqName); return 1;
        }
    }
    queue.Close();
    MessageQueue::Unlink(kMqName);
    return 0;
}

int RunMqRaw(long iters) {
    ::mq_unlink(kMqName);
    struct mq_attr attr {};
    attr.mq_maxmsg = 10;
    attr.mq_msgsize = 64;
    mqd_t queue = ::mq_open(kMqName, O_CREAT | O_EXCL | O_RDWR, 0600, &attr);
    if (queue == static_cast<mqd_t>(-1)) {
        std::fprintf(stderr, "mq_open failed: %s\n", std::strerror(errno));
        return 1;
    }
    char payload[4] = {static_cast<char>(0xAA), static_cast<char>(0xBB),
                       static_cast<char>(0xCC), static_cast<char>(0xDD)};
    char buffer[64];
    for (long i = 0; i < iters; ++i) {
        if (::mq_send(queue, payload, sizeof(payload), 0) != 0) {
            std::fprintf(stderr, "mq_send failed at %ld\n", i); ::mq_close(queue);
            ::mq_unlink(kMqName); return 1;
        }
        const ssize_t n = ::mq_receive(queue, buffer, sizeof(buffer), nullptr);
        if (n != 4 || buffer[0] != payload[0]) {
            std::fprintf(stderr, "mq_receive failed at %ld\n", i); ::mq_close(queue);
            ::mq_unlink(kMqName); return 1;
        }
    }
    ::mq_close(queue);
    ::mq_unlink(kMqName);
    return 0;
}

int RunSpawn(long iters, bool pipe_stdio) {
    ProcessOptions options;
    options.argv = {"/bin/true"};
    if (!pipe_stdio) {
        options.stdin_mode = StdioMode::kInherit;
        options.stdout_mode = StdioMode::kInherit;
        options.stderr_mode = StdioMode::kInherit;
    }
    for (long i = 0; i < iters; ++i) {
        Process process;
        auto spawned = Process::Spawn(options, &process);
        if (!spawned.ok()) {
            std::fprintf(stderr, "Process::Spawn failed at %ld: %s\n", i,
                         spawned.error().message.c_str());
            return 1;
        }
        auto waited = process.Wait();
        if (!waited.ok()) {
            std::fprintf(stderr, "Process::Wait failed at %ld: %s\n", i,
                         waited.error().message.c_str());
            return 1;
        }
    }
    return 0;
}

int RunForkRaw(long iters) {
    char* argv[] = {const_cast<char*>("/bin/true"), nullptr};
    for (long i = 0; i < iters; ++i) {
        const pid_t pid = ::fork();
        if (pid == 0) { ::execve("/bin/true", argv, environ); ::_exit(127); }
        if (pid < 0) { std::fprintf(stderr, "fork failed at %ld\n", i); return 1; }
        int status = 0;
        if (::waitpid(pid, &status, 0) != pid) {
            std::fprintf(stderr, "fork waitpid failed at %ld\n", i); return 1;
        }
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            std::fprintf(stderr, "fork child status unexpected at %ld\n", i); return 1;
        }
    }
    return 0;
}

int RunSpawnRaw(long iters) {
    char* argv[] = {const_cast<char*>("/bin/true"), nullptr};
    for (long i = 0; i < iters; ++i) {
        pid_t pid = -1;
        const int rc = ::posix_spawn(&pid, "/bin/true", nullptr, nullptr, argv, environ);
        if (rc != 0) { std::fprintf(stderr, "posix_spawn failed at %ld\n", i); return 1; }
        int status = 0;
        if (::waitpid(pid, &status, 0) != pid) {
            std::fprintf(stderr, "waitpid failed at %ld\n", i); return 1;
        }
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            std::fprintf(stderr, "child status unexpected at %ld\n", i); return 1;
        }
    }
    return 0;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: %s <scenario> [iters] [rounds]\n", argv[0]); return 2; }
    const std::string scenario = argv[1];
    long default_iters = 200000;
    if (scenario == "mq" || scenario == "mq_raw") default_iters = 100000;
    if (scenario == "spawn" || scenario == "spawn_pipe" || scenario == "spawn_inherit" ||
        scenario == "spawn_raw" || scenario == "fork_raw") {
        default_iters = 1000;
    }
    const long iters = argc > 2 ? std::atol(argv[2]) : default_iters;
    const int rounds = argc > 3 ? std::atoi(argv[3]) : 5;

    std::function<int(long)> run;
    if (scenario == "pipe_channel") run = [](long n) { return RunPipeChannel(n); };
    else if (scenario == "pipe_raw") run = [](long n) { return RunPipeRaw(n, false); };
    else if (scenario == "pipe_raw_poll") run = [](long n) { return RunPipeRaw(n, true); };
    else if (scenario == "mq") run = [](long n) { return RunMq(n); };
    else if (scenario == "mq_raw") run = [](long n) { return RunMqRaw(n); };
    else if (scenario == "spawn" || scenario == "spawn_pipe") run = [](long n) { return RunSpawn(n, true); };
    else if (scenario == "spawn_inherit") run = [](long n) { return RunSpawn(n, false); };
    else if (scenario == "spawn_raw") run = [](long n) { return RunSpawnRaw(n); };
    else if (scenario == "fork_raw") run = [](long n) { return RunForkRaw(n); };
    else { std::fprintf(stderr, "unknown scenario\n"); return 2; }

    std::printf("[bench] scenario=%s iters_per_round=%ld rounds=%d\n", scenario.c_str(), iters, rounds);
    std::vector<double> ns_per_op;
    for (int round = 1; round <= rounds; ++round) {
        const auto start = Clock::now();
        const int rc = run(iters);
        const auto end = Clock::now();
        if (rc != 0) return rc;
        const double elapsed_ns = std::chrono::duration<double, std::nano>(end - start).count();
        const double per_op = elapsed_ns / static_cast<double>(iters);
        ns_per_op.push_back(per_op);
        std::printf("[bench] round=%d ns_per_op=%.3f wall_ms=%.2f\n", round, per_op, elapsed_ns / 1e6);
        std::fflush(stdout);
    }
    const Stats stats = ComputeStats(ns_per_op);
    std::printf("[bench] summary scenario=%s median_ns=%.3f cv_pct=%.2f min_ns=%.3f max_ns=%.3f "
                "total_ops=%lld\n", scenario.c_str(), stats.median, stats.cv, stats.minv, stats.maxv,
                static_cast<long long>(iters) * rounds);
    std::printf("[bench] rss scenario=%s vmhwm_kb=%ld vmrss_kb=%ld\n", scenario.c_str(),
                ReadStatusKb("VmHWM:"), ReadStatusKb("VmRSS:"));
    return 0;
}
```

## 附录 B：原始日志

- `/tmp/a3os/run1.log` … `/tmp/a3os/run5.log`（5 次独立运行，每次 9 场景 × 5 轮，含每轮 `wall_ms`）
- `/tmp/a3os/time_pipe2.log`、`time_mq2.log`、`time_spawn2.log`（`/usr/bin/time -v` RSS）
- 本报告数字均由上述日志直接汇总；`bench_os` 每轮带数据校验，5 次运行 25 轮全部通过（无失败退出）。
