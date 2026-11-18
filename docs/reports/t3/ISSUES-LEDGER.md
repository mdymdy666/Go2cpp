# 模块问题台账：正确性 / 安全 / 性能（2026-11-18，18/31 模块已验收）

> 来源：`docs/reports/t3/module/*.md`（每个结论可回溯到模块报告）。按严重度分类，用于后续
> 修复排期。**状态**：❌未修 / ⚠️已记录或设计性 / ✅已修。

## 一、正确性 / 安全

### P0（需立即处理）

| # | 模块 | 问题 | 位置 | 状态 |
|---|---|---|---|---|
| C1 | relay | `relay_lease_90s` 定时器异常：一次 88.42 s 提前结束（断言 ≥89 s），二次挂起 >40 min 被终止 | 报告 §10-1 | ❌ 需专项定位 |
| C2 | metrics | `TextWriter::Histogram` 无长度校验 → 越界读（`bounds[0..count-1]`/`cumulative[0..count]`） | `prometheus.hpp:242-256` + `prometheus.cpp:500-516` | ❌ 需修 |
| C3 | metrics | `BucketQuantile` 信任调用方长度 → 越界读 | `prometheus.hpp:160-180` + `prometheus.cpp:594-613` | ❌ 需修 |
| C4 | metrics | `Attach` 捕获裸 `this`，endpoint 先于 server 销毁 → UAF | `endpoint.hpp:120-140` | ❌ 需修 |
| C5 | relay | 时间点加法溢出（`m_stall_start + m_stall_timeout`、`Clock::now() + m_timeout`）= UB | `relay_pipe.cpp:318`、`lease.cpp:53` | ❌ 需修（clamp ≤1 天） |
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
