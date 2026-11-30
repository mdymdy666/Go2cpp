# logging 二次滚动（③ 滚动决策）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 2026-11-29，HEAD `966fc43`。输入：`logging-industry.md`（①）、`logging-gap.md`（②）、
> `three-piece-audit-2026-11-29.md` 的 15 项口径。目标：把「缺 6.5 项」拆成本轮可交付的
> 最小闭环，**只做能出数字的部分**，其余明确落 backlog。

## 1. 滚动结论

| 决策 | 内容 | 理由 |
|---|---|---|
| **做** | ④ `AsyncSink`（异步批量写 + 有界队列 + 溢出策略 + Flush 屏障 + 析构 drain） | 唯一真缺的架构件；spdlog `async_logger` 对应物；直接支撑 ⑫ L5（慢 Sink）与 ⑮（vs spdlog 异步档） |
| **做** | ⑤ 的 objdump 指令数（`PatternFormatter::FormatTo` / `FileSink::Write` / `Submit`） | 全项目 0 份；GCC 13.3 一行脚本可复跑 |
| **做** | ⑥ cachegrind Ir/D1/LL（1e6 条） | WSL2 无 perf（`paranoid=2`），cachegrind 是唯一 L1 级替代 |
| **做** | ⑮ spdlog 1.12 + glog 0.6 × 5 维（吞吐/CPU/RSS/指令/正确性） | 两库本机已装；口径写清差异（glog 走文件、spdlog 走计数 Sink） |
| **做** | ⑦ 18 类**前 5 类**物理下限 + 其余定性 | 全做工作量 M；先给可复制的表 |
| **做** | ⑫ L5 慢 Sink + 队列满 + 多线程；⑬ 变异改实现 | AsyncSink 测试天然覆盖 |
| **做** | ① 分层图、③ 拷贝计数（写进 `module/logging.md §11`） | 文档缺件，S |
| **不做** | `SinkRegistry`（④ 的 0.5） | 与 `LoggerManager` 配置面耦合，本轮改会扩大 API；落 backlog |
| **不做** | ⑦ 后 13 类物理下限、D-01 跨进程 rename、信号处理器 | 超出本轮 60 min；D-01 需 fork 编排 |

## 2. ④ 开发设计：`AsyncSink`

### 2.1 接口（`include/go2cpp/logging/log.hpp`）

```cpp
class AsyncSink final : public LogSink {
public:
    enum class OverflowPolicy : std::uint8_t { kBlock, kDropNewest };
    struct Config {
        std::size_t capacity_bytes{1u << 20};   // 0 = 无界
        std::size_t batch_bytes{64 * 1024};
        std::chrono::milliseconds flush_interval{50};
        OverflowPolicy overflow{OverflowPolicy::kBlock};
    };
    AsyncSink(LogSink::ptr inner, Config config);
    ~AsyncSink() override;                       // drain + join，不丢尾部
    void Write(const LogRecord&, std::string_view) override;  // 只入队
    void Flush() override;                       // 屏障：返回即已写到底层
    bool Reopen() override;                      // 先 Flush 再转发
    std::uint64_t dropped() const noexcept;
    std::uint64_t batches() const noexcept;      // 实际 Write 调用次数
    std::uint64_t flushes() const noexcept;
    std::size_t pending_bytes() const noexcept;
};
```

### 2.2 状态机与不变量

- 生产路径：`Write` 在 `m_mutex` 内追加到 `m_buffer`（一次 `append`），
  达 `batch_bytes` 才移入 `m_batches` 并 `notify`；**持锁不做 IO**。
- 消费线程：`m_work_cv.wait_for(flush_interval)`；唤醒后把 buffer 与已排队批次
  **合并成一次** `inner->Write`（≤ `capacity_bytes`，避免无限拼接）。
- 容量：`capacity_bytes` 统计「buffer + 待写批次」；`kBlock` 用 `m_space_cv` 等空间，
  `kDropNewest` 直接丢并 `dropped_++`；退出时唤醒所有等待者。
- `Flush` 屏障：当前 buffer 入队并附 flush 标记，等到 `m_flushes_done >= target` 才返回；
  消费线程在锁外 `inner->Flush()`，避免与 `Write` 并发。
- 析构：置 `stopping`、buffer 入队、join；消费线程 drain 完才退出，**不丢尾部**。
- 记录上下文：批量后只保留**最后一条**的 `level`/`timestamp_ms`（与 `BufferedSink`
  的 `WriteRaw` 限制一致）；需要完整 `LogRecord` 的 Sink 不要包 AsyncSink（文档写明）。
- 统计字段全为原子；`pending_bytes` 用 `m_mutex` 读。

### 2.3 失败模式

| 模式 | 行为 |
|---|---|
| 队列满 + kBlock | 生产者阻塞；消费者每写一批 `notify_all`；不会丢 |
| 队列满 + kDropNewest | 丢新记录 + `dropped_++`，生产者零阻塞 |
| 底层 Sink 抛异常 | 不允许穿过消费线程（`std::terminate`）；消费循环 `try/catch(...)` 计入 `write_errors`（新增计数） |
| 析构时仍有数据 | drain 后 join；尾部 flush |
| `Reopen` 与写并发 | `m_io_mutex` 串行化所有底层调用（Write/Flush/Reopen） |

## 3. ⑤ 测量计划（本轮）

| 项 | 方法 | 产物 |
|---|---|---|
| objdump | `bench/logging/bench_probe.cpp` 直编 `-O2`，`objdump -d --no-show-raw-insn` 数 `FormatTo`/`FileSink::Write`/`Submit` 指令条数 + `nm -C -S` 体积 | `logging.md §11.3` |
| L1/L2 | `valgrind --tool=cachegrind --cache-sim=yes` 跑 1e6 条 `Submit`；Ir/D1/LL 每行 | `logging.md §11.4` |
| L3 | `test_logging_a2.cpp` 10 万固定种子重跑 | checks/seed |
| L4 | 3 场景：文件轮转 / 多线程 / 慢 Sink 异步 | 通过/失败 |
| L5 | 8 线程 × 2 万 + 2 ms 慢 Sink + 队列满；磁盘满用 `/dev/full` 模拟 | 丢弃/延迟数字 |
| L6 | 改实现（去掉 `m_pending_bytes` 更新）→ 测试红 → 还原绿 | 命令+输出 |
| ⑮ | `bench/logging/bench_logging_vs.cpp`：go2cpp / spdlog / glog，1e6×5 轮，taskset -c 2 | 5 维表 + 比值 |

## 4. 验收门槛

1. `test_logging_async` 全绿（≥40 checks），既有 4 个 logging 测试不回归；
2. `AsyncSink` 生产路径（慢 Sink 2 ms）< 100 ns/条；同步路径 ≥ 1.9 ms/条；
3. 变异红→绿闭环；
4. `logging.md` 新增 §11，矩阵 logging 行更新；
5. 所有数字带命令、轮数、loadavg、HEAD。
