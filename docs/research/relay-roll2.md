# relay 二次滚动（阶段③，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，基线 HEAD `7e027e5`。输入：`relay-gap.md` + `three-piece-why-rest24:78` + `relay.md`（196 行）。
> 目的：把「15 维差距」压成**可执行的最小集合**，明确本轮做什么/不做什么、依赖与回退。

## 1. 上一轮遗留复核（逐条回代码，非只读报告）

| 遗留 | 复核结论 | 证据 |
|---|---|---|
| `relay_lease_90s` 异常（`relay.md:55`） | **本轮不复测**：需 90 s 真实等待 + 90 s 用例，占预算 1/3；已有 `test_lease_clockjump.cpp` 覆盖时序。列入下轮 | `test_lease_90s.cpp` 165 行 |
| `test_relay_review.cpp` 未注册 ctest（`relay.md:169`） | 已修：`cmake/Go2CppRelayPipe.cmake:66-73` 有 `relay_review` + TIMEOUT 600 | 文件已改 |
| SplicePipe 零拷贝 | 已实现：`src/relay/splice_pipe.cpp:344-348` EOF→`shutdown(SHUT_WR)`；`splice(2)` 全程不落用户态 | 代码已核 |
| RelayPipe 半关闭 | **缺**：`relay_pipe.hpp:82` 明写「正常 EOF 不关闭任何 Stream」，socket 对端收不到 FIN | 代码已核 |
| 连接池 | **缺**：`grep -rn "Pool" include/go2cpp/relay src/relay` 0 命中 | 已核 |
| `bench/relay/` | 不存在；`tests/relay/bench_relay.cpp` 只构建不注册 | `ls bench/` 无 relay |

## 2. 本轮执行顺序（依赖决定串行）

```
①调研(9c25b3d) → ②gap(7e027e5) → ③本文件
  → ④-a 半关闭状态机（RelayPipe + Stream 契约扩展）
  → ④-b ConnPool（header-only，独立类，不接 tunnel）
  → ⑤三件套①：架构图/所有权表/拷贝计数/objdump/L1-L6/变异
  → ⑨报告 + relay.md + 矩阵 relay 行
```

- **为什么 ④-a 先于 ④-b**：半关闭改 `relay_pipe.hpp` 公共契约（`Stream` 加虚函数），连接池是新头文件、无依赖；先改公共头需全量重编，放前面避免二次全量。
- **为什么 ConnPool 不接 tunnel**：`src/tunnel/**` 不在本 agent 所有权（`AGENTS.md` §4），接入属 Follow-up；库内提供 + 单测即可验收。
- **为什么不做 bench/relay 新目录**：新增 CMake 注册需改 `cmake/Go2CppRelayPipe.cmake`（非所有权）；本轮用 `tests/relay/` 内新测试单文件直编，bench 数字复用 `bench_relay.cpp` 并补 1e6 固定负载。

## 3. 三项架构改动的边界（写死）

| 项 | 改什么 | 不改什么 | 回退 |
|---|---|---|---|
| 半关闭 | `Stream::ShutdownWrite()` 默认 `false`；`RelayPipe` EOF 后调用目的端；`PipeStats::half_closes` | 不改 `SplicePipe`（已达标）；不改 `Run` 返回值语义 | 默认实现返回 false，旧 Stream 行为不变 |
| 连接池 | 新增 `include/go2cpp/relay/conn_pool.hpp`（header-only，模板 Factory） | 不进 `go2cpp_relay_pipe` 库、不接 tunnel、不改 CMake | 删头文件即回退 |
| 零拷贝 | 只补文档与基准，不加代码 | 不改 `SplicePipe` 数据面 | — |

## 4. 预算与停止条件

- 预算：≤60 分钟 / ≤60 次工具调用；每 15 分钟至少 1 commit（本文件为第 3 个）。
- 停止条件：④-a/④-b 编译通过 + 新测试直编绿 + ⑤ 至少 4 项证据落盘；未完成项写入 `relay.md §11`，不虚报。
- 已知不可达：⑥ 真 PMU（E 类，环境无权限）、⑮ 同机 frp/HAProxy（无源码；用文献值 + 标注）。
