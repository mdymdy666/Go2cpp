# logging 工业实现调研：spdlog / glog / Rust tracing

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 2026-11-29，真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `966fc43`。
> 本机已装 **spdlog 1.12.0**、**glog 0.6.0**（`file:line` 按本机头文件实测）；Rust tracing 未装，
> 给「文件:符号」+ 上游 URL。目的：为九阶段 ① 回答「抄什么 / 不抄什么」，直接喂 ② 差距矩阵与 ④ 开发。

## 1. spdlog 1.12（同步 + 异步 logger，header-only）

| 关注点 | 文件:函数（本机） | 上游 URL | 抄什么 | 不抄什么 |
|---|---|---|---|---|
| 模式编译 | `/usr/include/spdlog/pattern_formatter-inl.h:1390 compile_pattern_` | <https://github.com/gabime/spdlog/blob/v1.x/include/spdlog/pattern_formatter-inl.h> | **构造期一次**把 pattern 编成 `vector<unique_ptr<flag_formatter>>`，热路径不再解析 | 未知 flag 直接抛异常；本模块保留原文 + `HasError()` 更适合配置热更新 |
| 模式渲染 | 同文件 `format_`（`:1032/:1087` 两处构造调用） | 同上 | 每 flag 直接写 `memory_buf_t`，无 ostringstream | 每 flag 一次堆分配 + `scoped_padder` 模板膨胀；本模块用 `Item::ptr` + 512 B 栈缓冲已等价且更省 |
| 异步提交 | `/usr/include/spdlog/async_logger-inl.h:27 sink_it_` | <https://github.com/gabime/spdlog/blob/v1.x/include/spdlog/async_logger-inl.h> | 生产线程**只入队**；`sink_it_` 不碰 IO | 消息把 fmt 参数打包到后端再格式化（本模块 record 已是 `std::string`，只搬文本） |
| 后端消费 | 同文件 `:53 backend_sink_it_` | 同上 | 消费线程统一走 `sink->log(msg)`；`flush_` 用队列屏障 | 每 logger 各持 shared_ptr<thread_pool>，配置热更新时要换池 |
| 队列/溢出 | `/usr/include/spdlog/details/thread_pool-inl.h:108 process_next_msg_` | <https://github.com/gabime/spdlog/blob/v1.x/include/spdlog/details/thread_pool-inl.h> | 有界环 + 两种策略（`block` / `overrun_oldest`）+ 丢弃计数 | 固定容量环要求消息 POD/池化；本模块文本长度不定，用 byte 配额更直接 |
| 批量 | 同文件 `:116` 循环 pop 后逐条 `backend_sink_it_` | 同上 | 后台线程一次唤醒可消费多条 | spdlog **不合并写**；本模块可把多条拼一次 `Write`（减少 syscall） |

## 2. glog 0.6（同步、进程级全局）

| 关注点 | 文件:函数（上游 0.6.0） | 上游 URL | 抄什么 | 不抄什么 |
|---|---|---|---|---|
| 消息收尾 | `src/logging.cc LogMessage::Finish()` | <https://github.com/google/glog/blob/v0.6.0/src/logging.cc> | 级别判定 + `DFATAL` 在 NDEBUG 下降级为 ERROR | 每级别一组全局宏/全局 destination 单例 |
| 文件写 | `src/logging.cc LogFileObject::Write()` | 同上 | 文件头写启动标记（host/pid/版本）+ 按 `max_bytes` 滚动 + 归档计数 | 每写一次都走进程级 `Mutex` + 全局 `LogDestination` 表 |
| 目的地分发 | `src/logging.cc LogDestination::LogToAllLogfiles()` / `Logger::Write()` | 同上 | 多目的地逐个 `send`，单目的地失败不影响其他 | 目的地集合编译期固定（stderr/文件/syslog），自定义 sink 需继承 `LogSink` 且仍受全局锁 |
| 崩溃可观测 | `InstallFailureSignalHandler`（`src/logging.cc`） | 同上 | 信号处理器落盘 + 栈回溯（本模块无，列 backlog） | 信号处理器里再进日志锁（异步信号不安全） |
| 刷新 | `FLAGS_logbufsecs` + 后台 flush 线程 | 同上 | 定时刷盘与显式 `Flush` 分离 | 默认 30 s 才刷，崩溃丢窗口大；本模块 `Flush` 语义更强（屏障） |

## 3. Rust tracing / tracing-subscriber（分层 + writer 抽象）

| 关注点 | 文件:符号（上游 master） | 上游 URL | 抄什么 | 不抄什么 |
|---|---|---|---|---|
| 事件入口 | `tracing-subscriber/src/fmt/mod.rs Subscriber::on_event` / `Layer::on_event` | <https://github.com/tokio-rs/tracing/blob/master/tracing-subscriber/src/fmt/mod.rs> | **Layer 组合**：过滤/格式化/输出是独立层，可任意叠加 | 每层 `dyn Layer` 虚调用 + 每事件重建 `FmtContext`，对 23 ns/条 太重 |
| 字段格式化 | `tracing-subscriber/src/fmt/format/mod.rs Format::format_event` / `DefaultFields::format_fields` | <https://github.com/tokio-rs/tracing/blob/master/tracing-subscriber/src/fmt/format/mod.rs> | 字段 visitor 一次遍历、未知字段按名输出 | 每个字段都走 `fmt::Write` + `write!` 宏展开 |
| 输出端抽象 | `tracing-subscriber/src/fmt/writer.rs MakeWriter` / `MutexGuardWriter` | <https://github.com/tokio-rs/tracing/blob/master/tracing-subscriber/src/fmt/writer.rs> | **writer 工厂**而非 writer 实例：测试可注入 `Vec<u8>`，生产换文件/网络 | 每事件取一次 writer 锁；本模块 `LogSink` 实例语义更省 |
| 调用点缓存 | `tracing-core/src/dispatcher.rs Dispatch::event` + callsite `Interest` | <https://github.com/tokio-rs/tracing/blob/master/tracing-core/src/dispatcher.rs> | **callsite 静态缓存**：`enabled!` 判断在宏展开处，未启用不构造 record | 全局 dispatcher + scoped 切换，C++ 侧用 `Logger::Enabled(level)` 即可 |

## 4. 结论：可抄清单（按落地优先级）

1. **异步队列 + 有界 byte 配额 + 溢出策略 + 丢弃计数**（spdlog）→ 本模块唯一真缺的架构件，
   ④ 本轮实现 `AsyncSink`；消费线程合并多条为一次 `Write`，比 spdlog 更进一步。
2. **Flush 屏障**（spdlog `flush_` 队列消息）→ `AsyncSink::Flush` 必须「返回即已落盘」，
   析构必须 drain，不能静默丢尾部。
3. **writer/sink 工厂注册**（tracing `MakeWriter`）→ 落为 backlog（`SinkRegistry`），
   本轮不做，避免与 `LoggerManager` 配置面一起扩大。
4. **不抄**：fmt 依赖、每 flag 堆对象、全局单例 destination、每事件 `dyn` 分层、
   信号处理器内加锁。理由是 23.24 ns/条 已在同一量级，引入上述结构只会增开销与依赖。
