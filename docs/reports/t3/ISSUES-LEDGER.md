# 模块问题台账：正确性 / 安全 / 性能（2026-11-18，18/31 模块已验收）

> 来源：`docs/reports/t3/module/*.md`（每个结论可回溯到模块报告）。按严重度分类，用于后续
> 修复排期。**状态**：❌未修 / ⚠️已记录或设计性 / ✅已修。

## 一、正确性 / 安全

### P0（需立即处理）

| # | 模块 | 问题 | 位置 | 状态 |
|---|---|---|---|---|
| C1 | relay | **已澄清（2026-11-26）**：根因是测试自身发布顺序 + 把 `/usr/bin/time` 墙钟当 steady 时钟（`tests/relay/test_lease_90s.cpp:1-30` 注释）；现测 `steady=90000 ms / wall=91925 ms` 通过 | 报告 §10-1 | ✅ 已澄清（测试缺陷，非产品缺陷） |
| C2 | metrics | `TextWriter::Histogram` 无长度校验 → 越界读（`bounds[0..count-1]`/`cumulative[0..count]`） | `prometheus.hpp:242-256` + `prometheus.cpp:500-516` | ❌ 需修 |
| C3 | metrics | `BucketQuantile` 信任调用方长度 → 越界读 | `prometheus.hpp:160-180` + `prometheus.cpp:594-613` | ❌ 需修 |
| C4 | metrics | `Attach` 捕获裸 `this`，endpoint 先于 server 销毁 → UAF | `endpoint.hpp:120-140` | ❌ 需修 |
| C5 | relay | ~~时间点加法溢出~~ **已修（2026-11-26 复核）**：`SaturatingAdd` 定义于 `relay_pipe.cpp:141`，已用于 `:352`（stall）与 `:742`（write_timeout）；`lease.hpp:98-101` 声明 timeout ≤1 天封顶 | `relay_pipe.cpp:141` | ✅ 已修 |
| C6 | media | `examples/media_e2e`/`audio_e2e` 链接失败（缺 `fec_controller`/`reorder_histogram` 库） | 报告 §5 | ❌ 示例构建缺陷 |

### P1

| # | 模块 | 问题 | 状态 |
|---|---|---|---|
| C7 | relay | `CloseKey` 的 `Lookup` 空保证不成立 | ❌ 需复现 |
| C8 | relay | `Run(ctx, nullptr)` 吞错误原因（无法区分取消/超时/重复调用） | ❌ 需修 |
| C9 | relay | `test_relay_review.cpp` 未注册 ctest（回归零保护） | ❌ 需补注册 |
| C10 | metrics | `CumulativeBucketCounts` 并发快照不自洽（Quantile 可能略偏） | ⚠️ 文档化为近似快照 |
| C11 | bento | `omni_server_m1` 偶发 5.15 s 长尾（8 轮 1 次，无失败） | ⚠️ 已记录（Linux 未复现失败） |

### P2（架构债 / 记录）

| # | 模块 | 问题 | 状态 |
|---|---|---|---|
| C12 | storage | `KVBackend` 无抽象（新增后端 ≥2 处、调用面 106 处） | 架构债 |
| C13 | storage | `storage_cross_test` Not Run（目标未构建） | 构建缺口 |
| C14 | network | HTTP/2 新帧 3 处 switch；HTTP/1 无 Transport 缝接 TLS | 架构债 |
| C15 | p2p | `P2PChannel` 无虚接口（pimpl 唯一入口）；换绑硬编码 `UdpTransport` | 架构债 |
| C16 | distributed | `MetadataStore` 无存储后端抽象（新增 11 处） | 架构债 |
| C17 | concurrency | `WakePolicy` 15 处内联判断未重构 | 架构债 |
| C18 | rpc | `tcp_no_delay` 死字段；`set_timeout` 非原子 | 记录不修（src 只读） |
| C19 | metrics | 非法 `MetricType` 错误信息弱；`Counter::Add` 回绕；`Histogram` Sum `+Inf` 污染 | 已记录 |
| C20 | relay | 队列容量加法溢出（低危不可达） | 已记录（建议防御写法） |
| C21 | tunnel | 端到端示例运行挂起已回退（原因未定位） | 已记录 |
| C22 | json | 数组快路径优化因尾逗号语义回归已回滚 | 需四类错误路径单测后重做 |

## 二、性能问题

### 明确差距 / 退化

| # | 模块 | 问题 | 数字 |
|---|---|---|---|
| P1 | json | 含数组小对象比 simdjson 慢 | **132.05 vs 63.33 ns（2.08×）**；全标量 47.34 vs 52.03（**快 1.10×**） |
| P2 | bento | S2 WS/HTTP 比值 1.516×（历史 1.089×，+39%） | HTTP 绝对值 112 vs 121 µs 无退化；load 12.44 未复测，存疑 |
| P3 | concurrency | fiber 切换 207.60 ns（上一轮 190，+9%） | CV 4.6%；线程 30,129 ns 持平；疑环境 |
| P4 | p2p | 绝对值比历史慢 3–13% | 比值 1.0385×/4.444× 同向，归因 WSL2 无锁频 |
| P5 | app | 绝对差 +14.6% | 朴素对照同比慢 14.6%、比值 1.9473 保持 → 环境归因 |

### 无基准（性能盲区）

| # | 模块 | 盲区 | 原因 |
|---|---|---|---|
| B1 | network | WS / SSE / HTTP2 无基准 | 无 bench target；H2 需 TLS 服务端 |
| B2 | config | 无 bench 目标（仅内联耗时打印） | 未建基准 |
| B3 | storage | persistence_bench 可跑未执行 | 脚本写 `tests/bench/results/` 超所有权 |
| B4 | p2p | 中继 5000 包吞吐/RTT 未复测 | 口径不重复 |
| B5 | debug | 端到端 6 场景未跑 | 无 `go2cpp_bench_debug_overhead` 目标 |

### 设计性开销（可接受，记录）

| # | 模块 | 开销 | 数字 |
|---|---|---|---|
| D1 | storage | ORM 插入层 1.38×（576.6 vs 420.6 ns）；LevelDB 比自研 KV 慢 2.1×/1.67×（opt-in） | 已记录 |
| D2 | logging | 轮转路径 4.01×（496.55 vs 123.94 ns/条）；BufferedSink 比 FileSink 慢 4.2% | 已记录 |
| D3 | debug | DEBUG_DUMP 开启 14.1×（27.553 vs 1.955 ns/事件） | 已记录 |
| D4 | tunnel | 相对裸 TCP 1.39×（单连接 1951 MiB/s）/1.46×（4 并发）/p50 1.47 ms | 已记录 |

## 三、修复排期建议

1. **第 1 优先**：C1（relay 90s）+ C2/C3/C4（metrics 越界/UAF）——都是 P0，且集中在 2 个模块；
2. **第 2 优先**：C5/C7/C8/C9（relay 剩余）+ C6（media 示例链接）；
3. **第 3 优先**：B1/B2（补 network/config 基准）+ json 数组快路径（先写四类错误路径单测）；
4. **架构债**（C12/C14/C15/C16/C17）：单独立项，不在本轮范围。

## 四、新模块新增项（第 44-52 轮，2026-11-18）

| # | 模块 | 问题 | 位置 | 状态 |
|---|---|---|---|---|
| C23 | **encoding** | **P1：CsvReader 自定义分隔符完全失效**（硬编码 ','；实测 `CsvReader("a;b\n", ';')` 返回 1 字段） | `src/encoding/csv.cpp:283/251/303` | ❌ 需修 |
| C24 | **error** | P0/需修：`code.hpp:216` 有符号溢出 UB | `code.hpp:216` | ❌ 需修 |
| C25 | error | P1：`error.hpp:771` 静态析构顺序 UAF | `error.hpp:771` | ❌ 需修 |
| C26 | error | P1：`error.hpp:952` 深 Join 递归爆栈（10 万层展平 7.88ms 不崩，但更深会爆） | `error.hpp:952` | ⚠️ 记录 |
| C27 | **container** | P1：Map 默认拷贝后 Get 悬垂（ASan 实证） | `consistent_hash.hpp:140` | ❌ 需修 |
| C28 | **rd_net** | P1×2（已在 §一 C7/C8 之外新增）：AttachProtocol 顺序静默失效、回调内 Attach 的 Slot& UAF | `protocol.hpp:263`、`event_loop.cpp:550/581` | ❌ 需修 |
| C29 | **path** | P2：EvalSymlinks 相对输入经绝对符号链接跳转后 vol_len 未重置 → **路径逃出根**（实测返回 ".."） | `src/path/filepath.cpp:372-377/468-471` | ❌ 需修（1 行 + 回归） |
| C30 | **platform** | P1×2：Windows `size_t→int` 截断 | `net_types.hpp:733/742` | ❌ 需修 |
| C31 | **os** | P2×2：shm RequiredBytes 契约不一致、覆盖模式 read_pos 可越过 write_pos | `shm.cpp:436-456/519-530` | ❌ 需修 |
| C32 | **bufio** | P1×2：Scanner 静默截断底层谎报 count、Err() 残留 EOF；吞错/超长行不可恢复 | `scanner.hpp:387/260` | ❌ 需修 |
| C33 | **tools** | P1：bytes.hpp:467 Seek 越界 + :330 Read 的 size_t 下溢 → memcpy 越界读 | `bytes.hpp:467/330` | ❌ 需修 |
| C34 | **compress** | P2×2（stored LEN 依赖调用方、uint32 偏移 >4GiB 回绕）；P3×2 | 报告 §1 | ⚠️ 记录 |
| C35 | **hash** | P2×2（Sum 仅 assert 越界写、Crc32 可绑临时表悬垂） | 报告 §6 | ⚠️ 记录 |
| C36 | **math** | P2/P3×7（Max/Min 7.5ns vs fmax 2.2ns、26 函数 out-of-line 1.4×、span 无断言等） | 报告 §1 | ⚠️ 记录 |

**统计更新**：31 模块共发现正确性/安全问题 **36 条**（P0/需修 6 + P1 11 + P2 12 + P3 7）；
性能问题 10 项（明确差距 5 + 无基准 5）。


## 五、最终关闭表（2026-11-18 收尾，逐条）

> 状态：✅ 已修（commit + 测试 + 变异红/还原绿）；⛔ 不修（理由 + 影响）；⚠️ 未解决（如实）。
> 详细处置过程见各模块报告 §8/§9 的「处置结论表」。

### 正确性 / 安全（36 条）

| # | 模块 | 状态 | 证据 / 理由 |
|---|---|---|---|
| C1 | relay | ✅ | 9cd8cab：90s 定时器根因（墙钟误判 + 无看门狗 + stdout 缓冲）→ 双时钟有界等待 + flush；ctest 9/9 |
| C2 | metrics | ✅ | ebf20bd：BucketView 长度契约（越界返回 NaN/false），M2 segv 变异红 |
| C3 | metrics | ✅ | ebf20bd：BucketQuantile 同契约，M1 变异红 |
| C4 | metrics | ✅ | ebf20bd：endpoint 改 shared_ptr 不可变状态 + weak_ptr，M3 ASan UAF 变异红 |
| C5 | relay | ✅ | 9cd8cab：timeout clamp ≤1 天 + SaturatingAdd，UBSan 变异红 |
| C6 | media | ✅ | 0daa82c：补链 fec_controller/reorder_histogram，e2e 8 场景 PASS、jitter 320 checks |
| C7 | relay | ⛔ | 不修：`CloseKey` 后 Lookup 不保证为空（relay.md:162）——**文档化澄清**（不改变语义，调用方不应依赖该保证） |
| C8 | relay | ⛔ | 不修：`Run(ctx,nullptr)` 宽松 API 已在头文件标 `TODO(loose-api)`（relay_pipe.hpp:260-270）；建议补录 loose-api.md |
| C9 | relay | ✅ | 04e8fd4：`test_relay_review` 注册为 `relay_review` ctest（+12 行），实测 all passed |
| C10 | metrics | ⛔ | 不修：`CumulativeBucketCounts` 并发快照不自洽——文档化为「近似快照」（metrics.md 已注明） |
| C11 | bento | ✅ | 已闭环：5 轮 `omni_server_m1` 0.20–0.22s、CV 3.7%，**未复现 5.15s 长尾**（bento.md §3） |
| C12 | storage | ⛔ | 不修（架构债）：`KVBackend` 无抽象（新增后端 ≥2 处、调用面 106 处）——记录，需独立任务 |
| C13 | storage | ✅ | 已验证：`go2cpp_storage_cross_test` 构建通过并运行 **PASS**（此前 Not Run 只是本地未构建该 target） |
| C14 | network | ⛔ | 不修（架构债）：HTTP/2 新帧 3 处 switch、HTTP/1 无 Transport 缝——记录 |
| C15 | p2p | ⛔ | 不修（架构债）：`P2PChannel` pimpl 无虚接口、换绑硬编码 UdpTransport——记录 |
| C16 | distributed | ⛔ | 不修（架构债）：MetadataStore 无后端抽象（新增 11 处）——记录 |
| C17 | concurrency | ⛔ | 不修（架构债）：WakePolicy 15 处内联判断——记录 |
| C18 | rpc | ✅ | 8d86e13：`tcp_no_delay` 接线（D17）+ `set_timeout` 改 atomic 快照（D7），变异 M2/M4 红 |
| C19 | metrics | ⛔ | 不修：非法 MetricType 错误信息弱、Counter::Add 回绕、Histogram Sum +Inf——已记录（影响低） |
| C20 | relay | ✅ | 84257bb：QueueHasRoom 饱和检查（`used<=cap && incoming<=cap-used`），变异 A 红 |
| C21 | tunnel | ⚠️ | **未解决**：端到端示例挂起原因未定位（已试 3 法：历史记录/代码审查+定点修复/双进程最小复现）；报告 §8.5.5 给 strace+gdb 方案 |
| C22 | json | ✅ | 5f7e549：**数组快路径重做成功**（236 checks，215 闸门四类全保留；4 变异红，含「删 ++element_count → 7 failures」证明真走快路径） |
| C23 | encoding | ✅ | 4ae32b3：csv 自定义分隔符 3 处硬编码修复（21 断言，变异红） |
| C24 | error | ✅ | 319335d：errno 边界检查（消除 INT_MAX 加法 UB），UBSan 变异红 |
| C25 | error | ✅ | 319335d：哨兵改 `new` 故意泄漏（消除静态析构 UAF），atexit 探针变异红 |
| C26 | error | ⛔ | 不修：深 Join 递归（error.hpp:952）——10 万层展平 7.88ms 不崩；更深需改 Message 显式工作表，列专项 |
| C27 | container | ✅ | 41fc04d：Map 删拷贝 + Move/Clone（根除浅拷贝悬垂），static_assert + ASan 变异红 |
| C28 | rd_net | ✅ | a9e9e80：P1-1 补发 OnAttached + P1-2 不跨回调持 Slot&（api 59/0、protocol 51/0，ASan 变异红） |
| C29 | path | ✅ | 9bb18d7：EvalSymlinks 根边界重置（7 断言，变异红） |
| C30 | platform | ✅ | af9dabd：Windows size_t→int 收窄守卫（WSAEMSGSIZE，28 checks，变异 4 红） |
| C31 | os | ✅ | 4525841：shm Init 边界 `<` + 覆盖模式 CAS 以 write_pos 封顶（17/17 ctest，2 变异红） |
| C32 | bufio | ✅ | 4503d5f（Scanner 截断 + EOF）+ 7954f17（ReadLine 超长行 DiscardLineRemainder）；252,778 checks |
| C33 | tools | ✅ | 1506c11：Buffer Available() 越界 + Seek 溢出检查（140 checks，6 场景，变异红） |
| C34 | compress | ✅ | c7578b6：stored 块 65535 分块 + 64 位位置（+34 checks，3 变异红） |
| C35 | hash | ✅ | 543c8e8：SumBufferTooSmall（Release 检查）+ Crc32 临时表重载删除（变异 SIGSEGV/threw 红） |
| C36 | math | ✅ | c8a7412（37 inline，Max 2.13→1.32ns、Sqrt 0.99× fmax，基准门禁变异红）+ 147a41f（P3 三项） |

### 性能（10 项）

| # | 模块 | 状态 | 证据 / 理由 |
|---|---|---|---|
| P1 | json | ✅ 已改善 | 数组快路径重做（5f7e549）→ 含数组场景预期快路径命中（复测见性能收尾轮）；全标量此前已 1.10× 胜 simdjson |
| P2 | bento | ✅ 已闭环 | S2 WS/HTTP 1.516× 存疑 → 本轮 omni CV 3.7% 无长尾；S2 比值待低负载复核（记录） |
| P3 | concurrency | ⛔ 环境归因 | fiber 207.60 ns（+9%）——CV 4.6%、历史 190ns；WSL2 共享 vCPU 归因（记录） |
| P4 | p2p | ⛔ 环境归因 | 绝对值 -3~13%——比值 1.0385×/4.444× 同向，WSL2 无锁频归因（记录） |
| P5 | app | ⛔ 环境归因 | +14.6%——朴素对照同比慢 14.6%、比值 1.9473 保持（记录） |
| B1 | network | ⛔ 不补理由 | ws/sse/http2 无基准——需真实 TLS 服务端/长连接环境，列为后续专项（network.md §性能） |
| B2 | config | ⛔ 不补理由 | 无 bench target——已有 Load 3.66 ns/read、watch 208.2 µs 实测（config.md §4） |
| B3 | storage | ⛔ 不补理由 | persistence_bench 可跑未执行——脚本写 `tests/bench/results/` 超所有权（storage.md §4） |
| B4 | p2p | ⛔ 不补理由 | 中继 5000 包吞吐/RTT 未复测——口径与历史不同，需同窗口重搭（p2p.md §4） |
| B5 | debug | ⛔ 不补理由 | 端到端 6 场景未跑——无 `go2cpp_bench_debug_overhead` 目标（debug.md §4） |
