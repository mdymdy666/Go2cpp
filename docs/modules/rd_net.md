# rd_net：跨平台 UDP/TCP 基础层与单线程事件循环

> **适用 HEAD**：`17fdf4e`（2026-11-27，分支 `feat/isolated`）。本文 `file:line` 均按当前树 `grep -n` / `wc -l` 核对。
> **范围**：`include/go2cpp/rd_net/**`、`src/rd_net/**`、`cmake/Go2CppRdNet.cmake`、`tests/rd_net/**`。
> **历史材料**：`docs/reports/t3/module/rd_net.md`（2026-11-18）是验收报告，其中「5 个测试」「P1 未修」等结论已部分过时；本文引用处标注时效。

## 1. 定位与职责

一句话：JinShan REQ-006..009 的 `rd::net` 网络基础层——非阻塞 UDP/TCP 四态 Socket、单线程事件循环、协议挂载骨架、可靠传输原语（序号回绕、RTT、重传队列、拥塞控制接口）。

- 构建目标 `go2cpp::rd_net`（`cmake/Go2CppRdNet.cmake:35`），静态库，C++17，`POSITION_INDEPENDENT_CODE ON`（`:42-43`）。
- 与 `go2cpp::net` 的边界：POSIX 分支**复用** `go2cpp::net::Socket`（`:60-62`），但 `rd::net` 有自己的错误模型（`IoStatus`）、事件循环与协议回调；`docs/modules/network.md` 不覆盖本模块。
- 平台边界：Linux 用 `poll(2)` + `eventfd(2)`；Windows 用 Winsock（`WSAEventSelect` + `WaitForMultipleObjectsEx`），只依赖 `ws2_32`（`:45-58`）。
- 职责边界：不提供 DNS 缓存、TLS、keepalive/linger（历史报告 §2）。

## 2. 源码布局

| 层 | 路径 | 实测行数（`wc -l`） |
|---|---|---|
| Socket | `include/go2cpp/rd_net/socket.hpp` / `src/rd_net/socket.cpp` | 607 / 2227 |
| 事件循环 | `include/go2cpp/rd_net/event_loop.hpp` / `src/rd_net/event_loop.cpp` | 234 / 1493 |
| 协议骨架 | `include/go2cpp/rd_net/protocol.hpp` / `src/rd_net/protocol.cpp` | 297 / 440 |
| 可靠传输（header-only） | `include/go2cpp/rd_net/reliability.hpp` | 261 |
| 测试（7 个 TU） | `tests/rd_net/*.cpp` | 4690（汇总） |

- 测试由 `tests/rd_net/CMakeLists.txt` 独立注册；根工程在 `cmake/Go2CppTests.cmake:2057-2059` 以 `add_subdirectory` 接入。
- Windows 分支与 POSIX 共用同一批测试源文件，平台差异在 `test_socket.cpp` / `test_event_loop.cpp` 的 `_WIN32` 分支内（`tests/rd_net/CMakeLists.txt:1-4`）。

## 3. 默认配置

| 开关 / 字段 | 默认值 | 证据 |
|---|---|---|
| `GO2CPP_WITH_RD_NET` | `ON` | `cmake/Go2CppRdNet.cmake:17-18` |
| `SocketOptions` | 收发缓冲 0（系统默认）、`reuse_address=false`、`broadcast=false`、批量全关 | `include/go2cpp/rd_net/socket.hpp:127-149` |
| `DialOptions` | `connect_timeout=3000 ms`、`tcp_no_delay=true`、批量全关 | `socket.hpp:151-171` |
| `kMaxBatchEntries` | 1024（单次 SendBatch 段数上限） | `socket.hpp:76` |
| `kMaxPacketsPerTick` | 64（单 socket 单 tick 最多派发包数） | `src/rd_net/event_loop.cpp:25` |
| `kScratchBytes` | 65536（单次 recvfrom 临时缓冲，超出返回 `kTruncated`） | `event_loop.cpp:27` |
| `kMaxPollTimeoutMs` | 60000（单次 poll 最长阻塞） | `event_loop.cpp:31` |
| 单循环挂载上限 | 63 个 socket（Windows 句柄上限） | `include/go2cpp/rd_net/event_loop.hpp:18` |

## 4. 使用示例

最小片段：打开一个绑定到临时端口的 UDP socket，挂到事件循环，100 ms 后停止。API 用法取自 `tests/rd_net/test_api_coverage.cpp:87` 与 `tests/rd_net/test_event_loop.cpp:69-84`。

```cpp
#include <chrono>
#include <cstdio>
#include <utility>

#include "go2cpp/rd_net/event_loop.hpp"
#include "go2cpp/rd_net/socket.hpp"

int main() {
    auto opened = rd::net::DatagramSocket::Open(rd::net::Endpoint{"127.0.0.1", 0});
    if (!opened.ok()) {
        std::printf("open failed: %s errno=%d\n",
                    rd::net::IoStatusName(opened.status()),
                    opened.system_error());
        return 1;
    }
    auto created = rd::net::EventLoop::Create();
    if (!created.ok()) {
        return 1;
    }
    auto loop = std::move(created.value());
    loop->AttachDatagram(opened.value(), nullptr);  // 只登记 fd，不设协议回调
    loop->ScheduleAfter(std::chrono::milliseconds(100), [&loop] { loop->Stop(); });
    loop->Run();
    return 0;
}
```

- CMake：`target_link_libraries(your_target PRIVATE go2cpp::rd_net)`（alias 见 `cmake/Go2CppRdNet.cmake:35`）。
- 挂协议时**直接**调用 `rd::net::AttachProtocol(loop, socket, handler)`，不要先手动 `AttachDatagram` 再挂（历史 P1-1 的顺序坑已修，但直接挂仍是最短路径，见 `protocol.hpp:264`）。

## 5. 限制与已知问题

- **poll 单次最长 60 s**：`kMaxPollTimeoutMs=60000`（`event_loop.cpp:31`）；有定时器时按最近 deadline 截断，无定时器返回 `-1` 依赖 eventfd 唤醒，语义正确（五维报告 §5）。
- **独立 bench（2026-11-27 补）**：`go2cpp_rd_net_bench`（`tests/rd_net/bench_rd_net.cpp`，注册见 `cmake/Go2CppRdNet.cmake`，不注册 ctest）——场景 1 Post 吞吐 median **38–42 ns/event**（3 次运行，n=5，CV 4.4%–8.8%）；场景 2 跨线程唤醒 p50 **6.95–7.31 µs**、p99 **20.5–29.7 µs**（n=1000，bad=0）；`taskset -c 2`，loadavg 0.76–1.47（12 核、非空载）。复现：`cmake -S . -B .build-rdbench -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON && ninja -C .build-rdbench go2cpp_rd_net_bench -j4 && taskset -c 2 ./.build-rdbench/go2cpp_rd_net_bench 200000 5`。历史报告 §4 的补测套件 5 轮耗时（中位 5.0 ms、CV 16.6%）**不代表数据面吞吐**。
- **历史 P1 已修（2026-11-18 报告 → 当前树复核）**：P1-1「预挂载后换 handler 不回调 `OnAttached`」已由补发逻辑修复（`src/rd_net/event_loop.cpp:158-166`）；P1-2「drain 持 `Slot&` 跨用户回调导致 UAF」已改为每轮重取槽位（`:608-614`），注释明确「引用绝不跨用户回调」。
- **P2-2 已修**：poll 超时改为先除后加 + 钳制（`event_loop.cpp:537-556`），`tests/rd_net/test_p2_hardening.cpp` 覆盖 `-1/0/999/1000/1001` 与饱和值。
- **测试注册注释过时**：`cmake/Go2CppTests.cmake:2053` 仍写「4 用例」，实际注册 7 条（见 §6）。
- **平台验证缺口**：Windows 分支未在 Linux 侧执行（仅 CI 构建，历史报告 §8）；无 keepalive/linger/TLS/DNS 缓存。
- **文档口径**：历史报告 §5 记 56 checks（2026-11-18），五维报告与当前 ctest 为 59 checks；以现行 ctest 输出为准。

## 6. 测试与验证命令

7 条 ctest，注册见 `tests/rd_net/CMakeLists.txt:43-93`：

`rd_net_socket`、`rd_net_event_loop`、`rd_net_protocol`、`rd_net_reliability`、`rd_net_cross_platform`、`rd_net_api_coverage`、`rd_net_p2_hardening`。

```bash
# 全模块（构建目录按实际替换）
ctest --test-dir .build-p204 -R 'rd_net_' --output-on-failure

# 单跑 API 覆盖
ctest --test-dir .build-p204 -R '^rd_net_api_coverage$' --output-on-failure
```

证据（五维报告 §1，HEAD `a5ae206`，本文未复跑）：7/7 通过；`rd_net_api_coverage`（二进制 `rd_net_test_api_coverage`）输出 `checks=59 failures=0`。
