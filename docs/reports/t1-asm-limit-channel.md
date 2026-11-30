# T1.3 性能热点（1）：FastChannel / SPSC 数据面（2026-11-17）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 历史报告：文中 `Channel` 为旧名（现 `ContextChannel`），`FastChannel` 现名 `Channel`。

> 目标：给 channel 热路径建立「可复跑基线 + 与物理下限的距离」证据，供后续优化对照。
> 基准：`tests/concurrency/bench_fast_channel.cpp`（CMake target `go2cpp_fast_channel_bench`）。
> 命令：`ninja -C .build-p204 go2cpp_fast_channel_bench && taskset -c 2,3 ./.build-p204/go2cpp_fast_channel_bench 200000 5`。
> 平台：WSL2 Linux，`.build-p204`（Release，`-O2`），绑核 2,3（同物理核两 SMT）。

## 1. 基线（5 轮，median/min，bad=0 全部通过）

| 场景 | median (ns/op) | min (ns/op) | 备注 |
|---|---:|---:|---|
| `spsc-cap16`（1P1C 跨线程） | 27.00 | 21.59 | 跨核缓存同步成本为主 |
| `fiber-fast-cap0`（Fiber 1P1C，无缓冲） | 146.54 | 145.58 | 无缓冲需 park/unpark |
| `fiber-fast-cap64` | 10.43 | 9.95 | |
| `fiber-fast-cap1024` | **6.53** | 6.36 | 大缓冲摊薄同步 |
| `fiber-spsc-cap64` | 8.85 | 8.54 | |
| **`spsc-try-1T`（单线程 TryRecv+TrySend）** | **1.05** | 1.04 | **接近物理下限**（≈3–4 个周期/条） |
| `fast-try-1T`（FastChannel 单线程） | 4.60 | 4.60 | 4.4× 于 SPSC |

**bad=0**：所有场景序号校验无丢失/重复/乱序（基准内建断言）。

## 2. 与「汇编物理下限」的距离

- `spsc-try-1T = 1.05 ns/op`：单线程交替 TryRecv+TrySend 的固定成本 ≈ 3–4 个 CPU 周期，
  **已接近 ring buffer 指针更新的理论下限**（每次操作 2 次 load + 2 次 store，L1 命中）。
- `fast-try-1T = 4.60 ns/op`：FastChannel 支持多生产者/多消费者（CAS + 原子 head/tail + 唤醒），
  单线程场景下这些保证是纯开销；**结论：SPSC 场景应使用 `FastSpscChannel`**（4.4× 差距）。
- `spsc-cap16 = 27 ns/op`（双线程）：跨核 cache line 迁移 + 原子操作成本，不可能靠微优化消除；
  与 Go `chan` 同口径对照脚本在 `tests/concurrency/go_channel_bench.go`（本机 Go 环境未验证，如实标注）。

## 3. 历史汇编级优化（已存在，metrics-ledger M01b）

`kWouldBlock` 曾返回单例 `ErrorPtr`（shared_ptr），每次非阻塞探测触发 2 次原子引用计数 RMW
（反汇编可见 `_Sp_counted_base::_M_release`）；2026-11-03 改为空 `ErrorPtr`，正确性由
`channel_concurrency`/`channel_thread_stress`/`select_lockorder`/`fiber_select` 全绿验证。
本轮基线是该优化后的数字（1.05 ns/op 即其效果）。

## 4. 进一步优化候选（诚实评估）

| 候选 | 预期收益 | 风险 | 结论 |
|---|---|---|---|
| FastChannel 单线程快路径（无竞争时跳过 CAS） | 4.6 → ~2 ns | 需证明「无竞争检测」语义正确 | 待评估（M） |
| SPSC 双线程批量（一次搬 N 条） | 27 → ~10 ns/条 | 改变 API 语义（批量接口已有 `TryRecvBatch`） | 已有批接口，无需改 |
| 架构级全无锁化（Send/Recv/Select/Close 全路径） | 不确定 | 前人评估后放弃（`channel.hpp:1192-1196`） | 不做（记录） |

## 5. 结论

- 单线程下限 1.05 ns/op 已接近物理极限；双线程 27 ns/op 是跨核成本；
- 最大可优化点：**FastChannel 单线程 4.6 ns**（若用户常单线程用 FastChannel）——下一轮可从
  「无竞争快速路径」入手，但需完整并发正确性证明（含 select/close 交互），风险 M；
- 本报告提供 5 轮基线数字，后续任何优化必须与之同窗口 A/B（CV<5%、绑核）。
