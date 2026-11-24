# concurrency 可运行示例

对应文档：[`docs/modules/concurrency-usage.md`](../../docs/modules/concurrency-usage.md)、
[`docs/modules/context-channel.md`](../../docs/modules/context-channel.md)、
[`docs/modules/scheduler.md`](../../docs/modules/scheduler.md)、
[`docs/modules/sync.md`](../../docs/modules/sync.md)、
[`docs/modules/fiber.md`](../../docs/modules/fiber.md)、
[`docs/modules/timer.md`](../../docs/modules/timer.md)。

本目录补足 `examples/bounded_queue` 只覆盖 Channel 背压的不足，用**一个可执行文件**
把 concurrency 模块的五条主线串起来，全部走公开头文件、真实调度器与真实等待：

1. `Scheduler` + `Fiber` + 无缓冲 `Channel` 的 ping-pong（park/wake 路径）；
2. `Channel` + `Select`（`RecvCase` 有值分支、`AfterCase` 超时分支）；
3. `sync::Mutex` + `sync::WaitGroup` + `FiberLocal`（受管 G 的互斥与执行体局部值）；
4. `Future`/`Promise` + `Context` 取消（异步结果与可取消等待）；
5. `FastSpscChannel` 单线程快路径（固定容量、FIFO、无丢失）。

## 编译运行

```bash
# 默认使用 .build-t3-concurrency（任务 3 独立构建目录）
examples/concurrency/build_and_run.sh

# 指定其他 Release 构建目录
BUILD_DIR=.build-bench examples/concurrency/build_and_run.sh
```

脚本用 `g++ -std=c++17 -O2` 直接链接构建目录下的 `libgo2cpp_*`，
**不修改任何 CMake 文件，也不注册 ctest**。全部通过时退出码 0，任何断言失败退出码 1。

## 预期输出（节选）

```text
[1] Scheduler + Fiber + 无缓冲 Channel ping-pong
  [PASS] 两个 Fiber 在 10s 内完成 20000 次握手
  elapsed=... ms  ns/switch=...
[2] Channel + Select（RecvCase / AfterCase）
  [PASS] 两个就绪通道中选中一个（随机起点，不固定优先级）
  ...
[5] FastSpscChannel 单线程 TrySend/TryRecv
  [PASS] 1000 次 TrySend/TryRecv 顺序与值都正确

concurrency demo: ALL PASS
```

## 与其他示例/测试的关系

- `examples/bounded_queue`：Channel 容量与背压的专项示例，仍是背压场景的首选；
- `tests/concurrency/`：完整正确性/压测/基准集合（`test_*`、`stress_*`、`bench_*`）；
- 本示例：最小可运行闭环，适合新同学先跑通「提交任务 → 通道交接 → Select →
  同步原语 → Future/Context」。
