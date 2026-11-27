# monitor：主机监控采集、聚合与推送

> **适用 HEAD**：`17fdf4e`（2026-11-27，分支 `feat/isolated`）。本文 `file:line` 均按当前树 `grep -n` / `wc -l` 核对。
> **范围**：`include/go2cpp/os/monitor/**`、`src/os/monitor/**`、`cmake/Go2CppMonitor.cmake`、`tests/os/monitor/**`。
> **基线说明**：五维报告 `docs/reports/t3/five-dim-goapi-monitor-rdnet-cache-bufio.md`（HEAD `a5ae206`）的性能与断言数字为现场记录，本文引用处标注来源，**未复跑**。

## 1. 定位与职责

一句话：把主机指标采成 `Snapshot`——4 个 `/proc` 采集器（CPU/内存/磁盘/网络）+ 6 个 eBPF 采集器（net/syscall/sched/futex/tcp/fileio）——再由 `Aggregator` 周期聚合、经 `Pusher` / `HttpSnapshotSink` 送到 `Manager`（HTTP 接收端）或文件/内存 sink。

- 命名空间 `go2cpp::os::monitor`，构建目标 `go2cpp::os_monitor`（`cmake/Go2CppMonitor.cmake:85`）。它是**独立库**，不并入 `go2cpp_os`：监控依赖 HTTP 与 libbpf，而 os 的进程/IPC 用例不需要这些依赖（同文件 `:3-5`）。
- 与 `go2cpp::os` 的边界：只共享 `os` 名字空间层级。`docs/modules/os.md:8` 明确「监控（os/monitor）只在边界处提及」，本文是该模块的正式入口。
- 与 `go2cpp::network` / `go2cpp::json` 的边界：Manager 的 HTTP 服务端、Pusher/HttpSnapshotSink 的 HTTP 客户端复用 network；Snapshot 序列化用自研 json（`cmake/Go2CppMonitor.cmake:76`）。
- 与 `go2cpp::scheduler` / `go2cpp::channel` 的边界：周期采集与 HTTP 接收跑在 scheduler 的 Fiber 上，Channel 传递采集结果（同 `:76`）。

## 2. 源码布局

| 层 | 路径 | 实测行数（`wc -l`） |
|---|---|---|
| 公共 API / 数据结构 | `include/go2cpp/os/monitor/monitor.hpp` | 598 |
| 聚合器与配置 | `include/go2cpp/os/monitor/aggregator.hpp` | 169 |
| HTTP 接收端 | `include/go2cpp/os/monitor/manager.hpp` | 124 |
| sink / store 抽象 | `include/go2cpp/os/monitor/interfaces.hpp` | 219 |
| 聚合实现 | `src/os/monitor/aggregator.cpp` | 582 |
| 接收端实现 | `src/os/monitor/manager.cpp` | 607 |
| eBPF 加载器 | `src/os/monitor/kernel_ebpf.cpp` / `kernel_ebpf.hpp` | 259 / 134 |
| 四个 `/proc` 采集器 | `src/os/monitor/{cpu,mem,disk,net}_monitor.cpp` | 147 / 121 / 209 / 139 |
| 六个 eBPF 采集器 | `src/os/monitor/{syscall,sched,futex,tcp,fileio,net_ebpf}_monitor.cpp` | 195 / 217 / 242 / 433 / 526 / 635 |
| 测试（9 个 TU） | `tests/os/monitor/` | 5519（汇总） |

- eBPF 程序在 `bpf/*.bpf.c`（net_stats / syscall_latency / sched_latency / futex_latency / tcp_monitor / fileio_monitor），由 `cmake/Go2CppMonitor.cmake:137-154` 编译并以 `<symbol>_elf` 符号嵌入；每个监控器独立 ELF，单个 tracepoint 缺失只影响对应监控器（`:99-101`）。
- Windows 上 `go2cpp_os_monitor` 是空 INTERFACE 库（`cmake/Go2CppMonitor.cmake:40-46`），源码不参与编译。

## 3. 默认配置

| 开关 / 字段 | 默认值 | 证据 |
|---|---|---|
| `GO2CPP_ENABLE_EBPF` | `ON` | `cmake/Go2CppMonitor.cmake:14` |
| `GO2CPP_BUILD_OS_MONITOR_TESTS` | `ON` | `cmake/Go2CppMonitor.cmake:13` |
| `AggregatorConfig::interval` | 1000 ms | `include/go2cpp/os/monitor/aggregator.hpp:28` |
| `enable_cpu/mem/disk/net/ebpf` | 全 `true` | `aggregator.hpp:30-34` |
| `enable_syscall/sched/futex/tcp/fileio` | 全 `true`（非 root 自动降级） | `aggregator.hpp:36-41` |
| `AggregatorConfig::workers` | 0（硬件并发度） | `aggregator.hpp:43` |
| `PusherConfig::manager_url` | `http://127.0.0.1:9101/api/push` | `include/go2cpp/os/monitor/pusher.hpp:27` |
| `PusherConfig::interval` / `timeout` | 1000 ms / 5000 ms | `pusher.hpp:29-31` |
| `ManagerConfig` | `127.0.0.1:9101`，内存容量 256 条 | `include/go2cpp/os/monitor/manager.hpp:28-31` |
| `HttpSinkConfig` | 同推送地址，超时 5000 ms | `interfaces.hpp:165-167` |
| 五个内核采集器 `top_n` | 10 | 如 `tcp_monitor.hpp:46`、`syscall_monitor.hpp:29` |

eBPF 是否可用在 configure 阶段探测：clang 支持 `-target bpf`、可链接 libbpf/libelf/libz、架构为 x86_64（`cmake/Go2CppMonitor.cmake:22-32`）。任一不满足时 `GO2CPP_HAVE_EBPF=0`，用户态代码仍编译，只是 eBPF 采集器永久 `kUnsupported`（`:10-11`、`src/os/monitor/kernel_ebpf.cpp:34-35`）。

## 4. 使用示例

最小片段：只读 `/proc`、不需要 root。API 用法取自 `tests/os/monitor/test_monitor_collectors.cpp:709-710`（`Aggregator aggregator;` + `CollectNow()`）。

```cpp
#include <chrono>
#include <cstdio>

#include "go2cpp/os/monitor/aggregator.hpp"
#include "go2cpp/os/monitor/monitor.hpp"

int main() {
    using namespace go2cpp::os::monitor;

    AggregatorConfig config;
    config.interval = std::chrono::milliseconds(1000);
    Aggregator aggregator(config);

    Snapshot snapshot = aggregator.CollectNow();  // 同步采集，无需 Start()
    if (!snapshot.cpus.empty()) {
        std::printf("cpu0=%.2f%% load1=%.2f mem=%.2f%% ebpf=%d\n",
                    snapshot.cpus[0].usage_percent, snapshot.load.load1,
                    snapshot.mem.used_percent,
                    static_cast<int>(snapshot.ebpf_active));
    }
    // 后台周期模式：aggregator.Start(); ... aggregator.Stop();
    // 注入 sink 后由周期发布器推送（见 Aggregator::SetSink）。
    return 0;
}
```

- CMake 链接：`target_link_libraries(your_target PRIVATE go2cpp::os_monitor)`（alias 见 `cmake/Go2CppMonitor.cmake:85`）。
- 需要 HTTP 闭环时：先 `Manager mgr; mgr.Start();`（默认 9101），另一端 `Pusher pusher(PusherConfig{}, aggregator); pusher.Start();`（`pusher.hpp:49-61`）。两处需额外 include `manager.hpp` / `pusher.hpp`。
- 只想落盘：把 sink 换成 `FileSnapshotSink`（JSON Lines，`interfaces.hpp:139`）。

## 5. 限制与已知问题

- **root 依赖**：6 个 eBPF 采集器要求 `euid==0`（`src/os/monitor/kernel_ebpf.cpp:20`）。非 root 时返回 `kUnsupported` 并给出可读 reason（`:28-30`），四个 `/proc` 采集器不受影响；这是五维报告评为「可用性最佳实践」的降级路径（报告 §5）。
- **构建期能力缺失**：未探测到 eBPF 时，`NetEbpfMonitor` 与五个内核采集器永久 `kUnsupported`（`kernel_ebpf.cpp:34-35`），属预期行为，不是错误。
- **Windows 无实现**：`go2cpp_os_monitor` 为空 INTERFACE 库（`cmake/Go2CppMonitor.cmake:40-46`），`/proc` 与 tracepoint 都不可用。
- **io_uring 缺口**：`/proc/sys/kernel/io_uring_disabled==2` 时跳过 `io_read`/`io_write` 探针，原因写入 `FileIoStats::coverage_gap`（`src/os/monitor/fileio_monitor.cpp:251-253`），不静默。
- **节拍偏差**：1 Hz 真实节拍下 3 s 只推送 2/3（五维报告 §2，HEAD `a5ae206`）；报告未定性，本文未复测。
- **巡检陷阱**：`ctest -R 'os_monitor'` 只命中 8 条，漏 `go2cpp_os_kernel_monitor`、`go2cpp_os_tcp_io_monitor` 及 2 条 root 用例；应统一用 `-R 'monitor'`（12 条），见报告 §7 P1。
- **root 用例环境耦合**：3 条 root 测试用 `echo root | sudo -S`（`cmake/Go2CppMonitor.cmake:227-246`），换机器需改口令或让其 SKIP。

## 6. 测试与验证命令

12 条 ctest：普通 9 条 + root 3 条，注册见 `cmake/Go2CppMonitor.cmake:197-246`。

- 普通：`go2cpp_os_monitor_collectors`、`go2cpp_os_monitor_interfaces`、`go2cpp_os_monitor_ebpf`、`go2cpp_os_monitor_e2e`、`go2cpp_os_monitor_stress`、`go2cpp_os_kernel_monitor`、`go2cpp_os_tcp_io_monitor`、`go2cpp_os_monitor_ebpf_nonroot`、`go2cpp_os_monitor_overhead`
- root：`go2cpp_os_monitor_ebpf_root`、`go2cpp_os_kernel_monitor_root`、`go2cpp_os_tcp_io_monitor_root`（无法提权时返回 77，ctest 记 SKIP，见 `:217-218`、`:230-232`）

```bash
# 全模块（构建目录按实际替换；root 3 条在无 sudo 时以 77 记 SKIP）
ctest --test-dir .build-p204 -R 'monitor' --output-on-failure

# 单跑一条：非 root 降级契约
ctest --test-dir .build-p204 -R '^go2cpp_os_monitor_ebpf_nonroot$' --output-on-failure
```

证据（五维报告 §1-§2，HEAD `a5ae206`，本文未复跑）：12/12 通过；`ebpf_nonroot` 82 项断言 0 失败；overhead 测试 1 Hz 单次 wall 180.6 µs、CPU 占比 0.02%，5 Hz 0.10%，20 Hz 0.35%。
