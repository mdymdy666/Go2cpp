> **已合并至 [docs/modules/config.md](../modules/config.md))**：INI 语法、强类型 `ConfigVar`、两阶段热加载、编辑锁协议与参数范围见该文 §2–§9；其中 `fiber_stack_size`（默认 2048、下限 2048）与 `fiber_bin_capacity`（默认 128）两处旧值已被修正，本文保留为历史快照。

# Go2Cpp 配置与热更新

根目录的 `go2cpp.ini` 是可复制的默认模板。解析器支持 `[section]`、`key = value`、
`#` 和 `;` 注释，不依赖 YAML。调用 `LoadRuntimeConfig` 后必须通过统一校验，校验
失败应记录错误并停止启动调度器。

配置文件使用简单的 `section`、`key = value` 格式。值在启动加载和热更新时都会
进行类型与范围校验；被拒绝的变量保留旧值，不会将非法参数传给调度器。配置规范
要求允许热更新的每个键都能独立解析和校验，不能假设同一文件中的其他键会同时写完。
配置文件被非原子写入时，任何一个键都不得依赖另一个键的中间状态。配置中心会先
预检本次文件中所有已注册变量，再以两阶段事务写入；任一字段失败时整批回滚，成功
后才统一触发变量监听器和提交监听器。跨键约束应放在预检器或显式事务中完成，不能
在单个变量监听器里读取并发布半套业务状态。

调度器参数的正式范围如下：

| 参数 | 默认值 | 允许范围 | 说明 |
| --- | ---: | --- | --- |
| `processor_count` | `0` | `0` 或 `1..32` | P 数量；0 使用硬件并发数。 |
| `min_workers` | `0` | `0` 或 `1..32` | 常驻基础 M 数量；0 使用 `processor_count`（受 `max_workers` 封顶）。 |
| `max_workers` | `0` | `0` 或 `1..32` | 最大 M 数量；0 按 P 和阻塞区策略计算。 |
| `local_queue_limit` | `256` | `1..1048576` | 每个 P 的本地队列容量。 |
| `fiber_stack_size` | `0` | `0` 或 `16384..67108864` 字节 | Fiber 初始栈；0 使用后端默认值。 |
| `task_affinity_budget` | `4` | `0..1048576` | 同类任务优先留在最近 P 的次数预算。 |
| `fiber_bin_capacity` | `32` | `0..4096` | 每个 M 缓存的已完成 Fiber 数量。 |
| `idle_wait_ms` | `10` | `1..86400000` | 空闲 M 等待新任务的周期。 |
| `idle_worker_timeout_ms` | `250` | `1..86400000` | 补充 M 的阻塞结束复查周期；阻塞区结束会主动唤醒补充 M。 |
| `sysmon_interval_ms` | `10` | `1..86400000` | sysmon 检查周期。 |
| `long_syscall_threshold_ms` | `50` | `1..86400000` | 已声明阻塞区的长调用阈值。 |

`allow_worker_oversubscription`、`enable_sysmon`、`pin_workers_to_cpu` 和
`collect_metrics` 接受 `true/false`、`yes/no`、`on/off` 或 `1/0`。其中
`collect_metrics=false` 只关闭累计指标，不改变调度语义；`fiber_bin_capacity`
只影响对象复用，不改变 Fiber 生命周期和执行顺序。

`processor_count`、`min_workers`、`max_workers`、`local_queue_limit` 和 Fiber
栈/队列参数属于启动期结构配置，不是独立的热更新参数；它们之间的调度约束只能在
创建 Scheduler 时一起校验。

### `processor_count` 超配（P > 核数）的实测数据

`processor_count` 允许**大于硬件并发数**。实测（`benchmarks/gmp_vs_thread_epoll_benchmark`，
s4 形态：64 连接、每请求 5ms 真实 CPU 计算、12 核机器）：

| P | QPS | P50 | P99.9 | 每请求 CPU |
|---|---:|---:|---:|---:|
| 12（= 核数） | 3,094 | 20.15ms | 45.63ms | 2,562µs |
| **24（= 2×核数）** | 5,845 | 10.97ms | **35.00ms** | 1,992µs |
| 48 | 6,024 | **8.53ms** | 43.65ms | 1,941µs |
| 96 | **6,318** | 8.56ms | 40.95ms | 1,816µs |

**结论**：
- **默认（0 = 核数）在 CPU 密集 + IO 混合负载下是次优的**，QPS 只有 P=24 的 53%；
- **P = 2 × 核数** 是 QPS 与 P99.9 的平衡点；P 更大时 QPS 收益递减（+8%），
  但虚拟内存线性增长（每 P 有自己的栈缓存：P=96 时约 6.9GB vsz）；
- 代价：**P99.9 在 P=48/96 时反而变差**（43.65/40.95ms vs P=24 的 35.00ms），
  说明 P 过多会引入长尾抖动。

**选择建议**：

| 目标 | 建议 P |
|---|---|
| 均衡（推荐） | **2 × 核数** |
| 极致吞吐 | 4~8 × 核数（注意 vsz 与 P99.9） |
| 省内存 / 低并发 | 核数（默认） |
不要在运行中分别修改 `min_workers` 和 `max_workers`，
也不要用一个键的临时值去满足另一个键的校验。必须调整时，停用监听、生成完整配置
快照并按编辑锁协议一次替换，然后重新创建 Scheduler。

日志配置重点：`level` 默认 `warn`，`stdout` 默认 `false`，`directory` 默认 `log`，
`file` 默认 `go2cpp.log`。程序中的典型启动顺序是：

```cpp
go2cpp::config::RuntimeConfig config;
std::string error;
if (!go2cpp::config::LoadRuntimeConfig("go2cpp.ini", &config, &error) ||
    !config.ApplyLogging(&error)) {
    // 配置错误时不要启动业务 Scheduler
}
```

配置中心提供类似 Sylar `ConfigVar` 的强类型变量和监听器：

```cpp
auto& registry = go2cpp::config::Config::Instance();
auto workers = registry.Lookup<std::size_t>("scheduler.max_workers", 0,
                                             "最大 M 数量");
workers->AddListener([](const auto&, const auto& current) {
    // 在线刷新业务侧参数
});
registry.StartWatcher("go2cpp.ini", std::chrono::milliseconds(500));
```

新手也可以用一个调用完成首次加载、日志绑定和热更新：

```cpp
auto& config = go2cpp::config::Config::Instance();
std::string error;
if (!go2cpp::config::LoadAndWatch(config, "go2cpp.ini",
                                  std::chrono::milliseconds(500), &error)) {
    // error 中包含解析、类型转换或文件监听失败原因
}
```

配置变量的普通读取不再持有配置锁；刷新线程以不可变快照发布新值，
因此业务线程可以直接调用 `GetValue()`。监听器仍按注册顺序串行执行，但
不持有配置事务锁；监听器可以读取或提交配置，不应长时间阻塞业务线程或等待
会反向获取业务锁的外部操作。

热更新使用配置文件旁边的编辑锁文件保护写入事务。监听
`go2cpp.ini` 时，监听器会先检查 `go2cpp.ini.lock`：锁文件非空表示仍在编辑，
此期间不会读取或提交目标配置；锁文件为空或不存在才会继续读取。写入方应先写入
非空锁文件，再把完整内容写到同目录临时文件，关闭并校验后用 `rename` 原子替换
目标文件，最后将 `.lock` 截断为空文件作为提交信号：

```text
写入 go2cpp.ini.lock（任意非空内容）
写入 go2cpp.ini.tmp
关闭并校验 go2cpp.ini.tmp
rename(go2cpp.ini.tmp, go2cpp.ini)
截断 go2cpp.ini.lock 为空
```

监听器还会对配置文件做连续快照确认，并在解析或校验失败时保留旧值、下一轮继续
重试。这能避免常见的截断半文件；直接对正在监听的目标文件长时间 `truncate/write`
仍可能留下语法上完整但尚未写完的前缀，因此不能替代上述锁文件和原子替换协议。

`Config::LoadFromFile` 会先校验所有已注册变量的类型，再统一提交变更；监听器只
在值真正改变后触发。需要观察“一次文件提交完成”的插件可注册
`Config::AddCommitListener`，回调参数是本次变更变量快照，且回调执行时所有变量
已经是新值。提交回调在事务锁释放后执行，可以查询或再次提交配置；监听器异常会
被配置中心隔离，不会回滚已提交值，也不会终止监听线程。
`BindLoggingConfig` 将 `log.*` 变量绑定到 LoggerManager，
因此热加载会更新已经存在的 Logger。`BindRuntimeConfig` 可以把调度参数绑定到
一个 `RuntimeConfig` 对象；已经启动的 Scheduler 对 P/M 队列结构参数仍建议重新
创建，避免在线改变队列拓扑。

`RuntimeConfig` 由调用方持有时，必须保证它的生命周期覆盖配置监听的整个运行期；
停止配置监听后再销毁该对象。通常每个配置中心只调用一次 `BindLoggingConfig` 和
`BindRuntimeConfig`，避免重复注册监听器。不要在配置监听自己的回调中再次
调用 `StartWatcher` 或 `StopWatcher`，需要重启时应由其他管理线程执行。
`BindRuntimeConfig` 的监听器会更新目标对象字段；如果业务线程同时直接读取这些
公开字段，调用方必须用自己的互斥量或在停用 watcher 后读取。Scheduler 已启动后
不要在线修改队列拓扑、P 数量或 M 上限。
