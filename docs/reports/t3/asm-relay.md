# relay 反汇编证据（asm-relay，阶段⑤，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `cc7483d`+（半关闭+ConnPool 后）。
> 构建：独立 `.build-rly9`，`cmake -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON -G Ninja`，`libgo2cpp_relay_pipe.so.0.9.0`（GCC 13.3，`-O3` Release + 内联）。
> 命令：`objdump -d --demangle .build-rly9/libgo2cpp_relay_pipe.so > /tmp/rly9_dis.txt`，按函数块统计指令行（`^ +[0-9a-f]+:`）。

## 1. 转发热路径静态指令数

| 函数 | 指令数 | 说明 |
|---|--:|---|
| `Direction::ReaderLoop` | 1017 | 队列模式读线程：Read → 构造 chunk → Push，含 stall/EOF/abort 分支 |
| `Direction::WriteChunk` | 634 | 单 chunk 写满：deadline 检查、Begin/EndWrite、短写循环、统计 |
| `Direction::DirectLoop` | 639 | 直通模式：Read → Write 单线程，无队列/无 chunk 分配 |
| `SplicePipe::State::Loop` | 984 | `splice(2)` 双向循环：poll + splice + EOF→`SHUT_WR` |
| `Stream::ShutdownWrite`（默认） | 5 | 半关闭默认实现（返回 false），不内联时 5 条 |

- **读法**：`ReaderLoop` 比 `DirectLoop` 多 378 条（+59%），差额即「chunk 分配 + 队列 Push/Pop + 条件变量」的代码膨胀；这与 direct 模式少 1 次拷贝、少 1 次线程接力的设计一致。
- `SplicePipe::State::Loop` 单函数覆盖两个方向（`Loop(int,int,int)` 参数区分方向），984 条含 `poll` 错误分支与 `EAGAIN` 处理；数据面只有 `splice` 系统调用，无 memcpy。
- 本文件**只有静态指令数**：未做「优化前后同一函数」对比（无基线二进制），也未做真 PMU IPC（WSL2 `perf_event_paranoid=2`，无 `CAP_PERFMON`，E 类）。⑥ 仍记 ❌。

## 2. 与阶段③拷贝计数的对应

| 路径 | 用户态 memcpy 次数（每 chunk） | 证据 |
|---|--:|---|
| `RelayPipe` 队列模式 | 2 | `ReaderLoop` 构造 `std::vector` chunk（1）+ `Write` 从 chunk 写（2） |
| `RelayPipe` `direct=true` | 1 | `DirectLoop` 读缓冲直接作为写输入（`relay_pipe.cpp:603-606`） |
| `SplicePipe` | **0** | 数据留在内核 pipe 页，`splice` 只搬长度（`splice_pipe.cpp:344-348`） |

## 3. 结论

- 零拷贝只在 `SplicePipe` 成立；`RelayPipe` 的 direct 模式把 2 次降为 1 次，队列模式 2 次。这是设计取舍（队列提供背压与慢 peer 隔离），已在 `relay_pipe.hpp:25-41` 文档化。
- objdump 静态计数**不能**替代动态 IPC；本文件按审计⑤口径给出「当前 HEAD 的指令数」，⑥ 的 PMU 缺口仍需 E 类豁免或 cachegrind 兜底（下轮）。
