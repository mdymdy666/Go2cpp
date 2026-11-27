# B 阶段前置盘点：31 模块 × 4 类测试缺口矩阵

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本），分支 `feat/isolated`，HEAD `24028c0`。本盘点**只读**：未构建、未跑测试、未改代码。
> 标准：`docs/longrun/00-master-plan.md:30-36` —— ①≥1e6 压测 ②≥10 万固定种子随机 ③≥3 真实场景 ④混合（并发+慢+断连+部分失败）+ 变异。
> 判定：有数字 + `file:line` = ✅；有但规模/要素不足 = 🟡；无 = ❌。证据简写：`M/<m>.md` = `docs/reports/t3/module/<m>.md`；`TA:` = `docs/reports/acceptance/task1-acceptance.md`；`A2:` = `docs/reports/acceptance/a2-gaps.md`。
> **口径更新**：`a2-gaps.md`（2026-11-13）之后 app 已补 `tests/app/app_test_a2.cpp`（①②④ + 变异靶），本表按当前树判 app=4/4，a2-gaps 的 app 1/4 已过期。

## 1. 逐模块矩阵（31 行）

| # | 模块 | ①压测 | ②随机 | ③场景 | ④混合+变异 | 证据（file:line / 报告节） | 缺什么 |
|---:|---|---|---|---|---|---|---|
| 1 | app | ✅ | ✅ | ✅ | ✅ | 复验 HEAD `46fa9f2`：`ctest -R '^app_'` **13/13 passed 7.01s**；`app_test_a2` **checks=214597 failures=0**（① 1e6 KV messages=1000000 / 757056 ops/s）；② seed `0xA2C0FFEE2026` ops=100000；④ 4 发送+慢消费+断连 failed_sends=4；变异 §11 L6 | — |
| 2 | bento | 🟡 | ❌ | 🟡 | ❌ | `M/bento.md:301-330` 58 个 ctest 但无四类矩阵；① 仅 20 万×256B UDP bench | ①1e6、②随机、③真实场景、④混合+变异 |
| 3 | bufio | 🟡 | ❌ | ✅ | ❌ | `M/bufio.md:159`(10 万行扫描 635 MiB/s)、`:156-161`(6 组场景)、`:182`(变异未做)；252,778 checks | ①1e6、②10 万随机、④混合+变异 |
| 4 | compress | 🟡 | 🟡 | 🟡 | ❌ | `M/compress.md:123`(1,506 checks/2 场景)、`:143`；`tests/compress/test_random.cpp:211`(1e6 字节池 seed 505) | ①1e6 迭代、②用例数、③第 3 场景、④混合+变异 |
| 5 | concurrency | ✅ | ✅ | ✅ | ✅ | 复验 HEAD `46fa9f2`：14 项并发 ctest **14/14 12.60s**（fast_channel/fiber_select/select_lockorder/channel_concurrency/channel_thread_stress/future_audit/sync_cancel_stress/fiber_cross_platform/scheduler_smoke/timer_stress/scheduler_queue_latency/park_wake_pair/concurrency_combinations/concurrency_fuzz）；`go2cpp_fast_channel_test` **checks=400361/0**；A2 filter all checks passed（mixed 4402 收发/4 关闭失败/10 慢读）；① `test_channel.cpp:982` 1e6；变异 TA:77（2 个，历史记录，本轮未重放） | — |
| 6 | config | ✅ | ❌ | ✅ | ❌ | `M/config.md:70`(1e6 watch 微基准)、`:137`(5 场景)、`:336`(变异)；无 10 万随机 | ②10 万随机、④混合 |
| 7 | container | ✅ | ❌ | ❌ | ❌ | `M/container.md:79`(1M 场景)、`:165`(L6 变异未做)；376,940 checks | ②随机、③真实场景、④混合+变异 |
| 8 | debug | ✅ | ✅ | ✅ | ✅ | 复验 HEAD `46fa9f2`：`ctest -R '(park_wake_pair\|resource_history\|debug_record_correctness\|debug_module_demo)'` **5/5 0.78s**；`GO2CPP_TEST_FILTER=debug_a2 ./go2cpp_tests` all checks passed（无汇总数字）；① `test_debug_events.cpp:268` kOps=1e6；② `test_diagnostic.cpp:227` mt19937_64(20261020)；④ 变异见报告 §8 表 | — |
| 9 | distributed | ✅ | ✅ | ✅ | ✅ | 复验 HEAD `46fa9f2`：`ctest -R '^distributed_'` **14/14 13.47s**；`go2cpp_distributed_scenarios_test` A2 **700000 ops / 0 失败**；① `stress_dist.cpp:53` 默认 1e6；③ 7 场景+2 多进程场景；④ 变异 p1_join_rollback（§8.1） | — |
| 10 | encoding | ❌ | 🟡 | 🟡 | ❌ | `M/encoding.md:73`(64 MiB 伪随机 3 轮)、`:216`(缺 5 轮基准/变异) | ①1e6、③第 2-3 场景、④混合+变异 |
| 11 | error | ❌ | ❌ | ❌ | ❌ | `M/error.md:200`(变异未做)；全文无压测/随机/场景/混合记录（`30-module-matrix` B=⏳） | 4 类全缺 |
| 12 | frame | ✅ | ✅ | ✅ | ❌ | `M/frame.md:234`(1e6 帧/117,792 checks)、`:65`(5 真实场景)；**B1 2026-11-27**：`tests/frame/test_frame_codec.cpp:711` 随机 5,000→**100,000 帧**固定种子 20261101，checks **2,046,242**；④ 混合+变异未做（降级） | ④混合+变异 |
| 13 | hash | ✅ | ✅ | ✅ | ❌ | `M/hash.md:144`(1 GiB 压测)、`:125`(6 场景)；**B1 2026-11-27**：`tests/hash/test_hash_random.cpp` SHA-256 流式随机 20,000→**100,000 轮**（固定种子 `0x5eed5eed5eed5eed`），全绿；④ 混合+变异未做（降级） | ④混合+变异 |
| 14 | json | 🟡 | ✅ | 🟡 | ❌ | `M/json.md:170`(100 万随机位模式)、`:275`(变异 3)；无 1e6 迭代压测、19 测试非场景（30-matrix 记缺①） | ①1e6、③真实场景、④混合 |
| 15 | logging | ✅ | ✅ | ✅ | ✅ | 复验 HEAD `46fa9f2`：`ctest -R '^go2cpp_log_'` **6/6 6.67s**；`go2cpp_log_rotate_test` **1e6 行 / 190.84 MB/s PASS**；② `test_logging_a2.cpp:99` kDefaultSeed 10 万；④ 慢 Sink+reopen 16 次；变异 D-05/D-06 | — |
| 16 | math | ✅ | ✅ | 🟡 | ❌ | `tests/math/test_math.cpp:1183-1185`(1e7 迭代)、`M/math.md:280`(32 处随机各 10 万)、`:298`(变异未做) | ③第 2-3 场景、④混合+变异 |
| 17 | media | ✅ | ✅ | ✅ | ❌ | `A2:35`(1e6 帧/1e7 采样/10 万包 seed/8 场景)；④ 无混合，`media_test_a2_mixed` 仅 60 checks 未含四要素 | ④混合+变异 |
| 18 | metrics | 🟡 | ❌ | ❌ | ❌ | `M/metrics.md:240`(20 万系列)、`tests/metrics/bench_prometheus.cpp:6`(`--series=1000000` 默认未跑) | ①1e6 实测、②随机、③场景、④混合+变异 |
| 19 | net | ✅ | ✅ | 🟡 | ❌ | `tests/net/test_fec_controller.cpp:655`(1e6)、`M/net.md:90`(10 万 trace+seed)、`:195`(4 项用法非真实场景) | ③真实场景、④混合+变异 |
| 20 | network | ✅ | ✅ | ✅ | ✅ | `tests/network/test_io_a2.cpp:90-91`(1e6×2)；`TA:76`(12 万 seed `0x5EED2026A2`/3 场景/160 轮慢读+close+变异 2) | — |
| 21 | os | ✅ | ❌ | ✅ | ❌ | `M/os.md:74`(1,189,900 ops/134 checks)、`:95`(5 场景)；无随机类 | ②10 万随机、④混合+变异 |
| 22 | p2p | ✅ | ✅ | ✅ | ✅ | 复验 HEAD `46fa9f2`：`ctest -R '^(p2p_test_\|go2cpp_p2p_)'` **12/12 43.65s**；`go2cpp_p2p_cross_test` **checks=1034190 failures=0**；① `bench_p2p_fixed_tax.cpp:88` 默认 1e7 包；② `a2_p2p_stress.hpp:1588` 10 万；④ 黑洞 601ms；变异见报告 §420 表 | — |
| 23 | path | ✅ | ✅ | ❌ | ❌ | `M/path.md:58`(20 万随机属性+1 万 Go 对拍)、`:95-130`(100 万次基准) | ③真实场景、④混合+变异 |
| 24 | platform | ✅ | ✅ | ✅ | ✅ | `tests/platform/test_platform_a2_stress.hpp:206` B1：iterations 100,000→**125,000** → **1,100,000 原语**/0.98 s，A2 checks **1,176,384**/0 fails；`TA:75`(10 万 seed/3 场景/8 线程+变异 3) | — |
| 25 | rd_net | ✅ | ✅ | ❌ | ❌ | `M/rd_net.md:40`(1e6 次随机压测)、`:14-15`(2 P1 未修) | ③真实场景、④混合+变异 |
| 26 | reflect | ❌ | ❌ | 🟡 | ❌ | `M/reflect.md:189`(5,000 fuzz<10 万/5,139 checks)、`:191`(变异替代) | ①1e6、②10 万、④混合+变异 |
| 27 | relay | ✅ | ✅ | ✅ | ❌ | `M/relay.md:113`(1e8 压测/40 轮随机)、`:83`(7 场景)；**B1 2026-11-27**：`tests/relay/test_relay_pipe.cpp:403` TestRandomized 增 **100,000 随机 PipeConfig**（50,134 归一化，全绿）；④ 混合+变异未做（降级） | ④混合+变异 |
| 28 | rpc | ✅ | ✅ | ✅ | ✅ | 复验 HEAD `46fa9f2`：`ctest -R '^go2cpp_rpc_'` **6/6 79.55s**；`go2cpp_rpc_test` **166 checks/0**、`go2cpp_rpc_protocol_test` **206 checks/0**；① `test_rpc.cpp:569` 1e6 延迟样本；② `rpc_a2_stress.hpp:126` Rng 10 万；④ 变异 D1 | — |
| 29 | storage | ✅ | ✅ | ✅ | ✅ | 复验 HEAD `46fa9f2`：`ctest -R '^go2cpp_(kv\|storage\|queue\|watch\|memcache)_'` **10/10 57.15s**；`go2cpp_kv_test` **2438133 checks, 0 failures**；① `test_db.cpp:10` 1e6 CRUD；② `kv_stress_a2.hpp` 10 万 seed；④ 6 写+2 慢读+磁盘满；变异 M1 | — |
| 30 | tools | ✅ | ✅ | ✅ | ✅ | `tests/tools/test_tools_a2.cpp:428` B1：六类基数 1.65× → **total=1,188,001 次**/94 ms；`TA:88`(10 万 mismatch=0/3 场景/变异 2) | — |
| 31 | tunnel | ✅ | ✅ | ✅ | ✅ | `M/tunnel.md:172,210`(100 万 DATA 帧/10 万 seed)；**B1 2026-11-27**：`tests/tunnel/test_tunnel.cpp:1961` `TestA2Mixed` 接入 main（6 并发+慢客户端+中途断连+404 部分失败），`go2cpp_tunnel_test` checks **5,501,141**/0 fails（+244） | — |

## 2. 汇总

| 类别 | ✅ | 🟡 | ❌ | 合计 |
|---|---:|---:|---:|---:|
| ① ≥1e6 压测 | 21 | 7 | 3 | 31 |
| ② ≥10 万固定种子随机 | 18 | 5 | 8 | 31 |
| ③ ≥3 真实场景 | 19 | 7 | 5 | 31 |
| ④ 混合+变异 | 11 | 0 | 20 | 31 |
| **四类合计** | **69** | **19** | **36** | **124** |

- **四类全 ✅（9/31 = 29%）**：app、concurrency、debug、distributed、logging、network、p2p、rpc、storage。
- **0/4**：error；**1/4**：bento、metrics、reflect；**2/4**：bufio、compress、container、encoding、hash、json、path、rd_net。
- **与 `30-module-matrix.md` B 列（✅9/🟡21/⏳1）的差异（2 处）**：①platform 由 ✅ 降 🟡（①仅 90 万原语，差 10% 未到 1e6）；②app 由 🟡 升 ✅（a2 之后已补 4 类，`app_test_a2.cpp` 在位）。净仍 9 个，但名单不同 → 旧 B ✅ 是「有该类测试」口径，不是「四项均过 1e6/10 万/3/混合」硬门槛。
- **缺口总量排序（格数，先小后大）**：1 格 = tunnel/platform/media/tools；2 格 = frame/hash/relay/config/os/net/math/path/rd_net；3 格 = bufio/compress/encoding/container/json/metrics/bento；4 格 = error/reflect。

## 3. 最小补测计划（每个 ❌/🟡）

| 模块 | 缺口 | 最小补测方案（复用现有构造） | 工作量 |
|---|---|---|---|
| tunnel | ④ | 把已定义的 `tests/tunnel/test_tunnel.cpp:1868` `TestA2Mixed` 接入 `main`，跑通并补 1 个变异（改坏 ACL/半包判定） | S |
| platform | ① | 现有 90 万原语循环常量加到 `1000000`（`tests/platform/` A2 组），复跑落数字 | S |
| tools | ① | `test_tools_a2` 72 万 → 100 万次（改常量），复跑 | S |
| media | ④ | 新建 1 个混合用例：2 路并发发送 + 慢渲染 100µs + 中途断连 + 丢包部分失败，复用 `test_transport.cpp` 双端夹具 | M |
| frame | ②④ | ②`test_frame_codec.cpp` 加 10 万随机长度/载荷（固定种子）；④复用 2 端 codec 做并发+慢+断连混合并加 1 个变异 | M |
| hash | ②④ | ②现随机扩到 10 万组（固定种子）；④流式哈希并发+慢读+中途关断+部分失败 | M |
| relay | ②④ | ②40 轮 → 10 万随机管道事件（固定种子）；④4 管道并发+慢 peer+取消+部分失败，补 1 变异 | M |
| config | ②④ | ②watch 热更新加 10 万随机变更序列（固定种子）；④并发写+慢读+文件删除+部分失败 | M |
| os | ②④ | ②A2 场景加 10 万随机 syscall 参数；④并发 fd/shm + 慢读 + 进程 kill + 部分失败 | M |
| net | ③④ | ③补 3 个真实场景（弱网直播/丢包恢复/FEC 切换）；④SimulatedNetwork 并发+慢接收+断连+部分失败 | M |
| math | ③④ | ③补 2 个真实场景（统计采样/随机分布复现）；④并发全局 Rand + 退出期 + 部分失败，补 1 变异 | M |
| path | ③④ | ③补 3 个真实场景（构建系统路径/归档解压/跨平台转换）；④并发 Glob/Walk + 慢 IO + 删除中 + 部分失败 | M |
| rd_net | ③④ | ③补 3 个场景（真实 UDP 回环/断网重连/多 socket）；④并发 attach + 慢 handler + 断连 + 部分失败 | M |
| json | ①③④ | ①1e6 文档解析压测；③3 个真实 JSON 样本场景；④并发解析+慢流+截断输入+部分失败 | L |
| bufio | ①②④ | ①1e6 行/字节扫描；②10 万随机分块长度（固定种子）；④并发读写+慢 sink+断连+短写失败 | L |
| compress | ①③④ | ①1e6 字节循环压缩；③3 个真实格式场景；④并发压缩+慢 sink+截断+部分失败 | L |
| encoding | ①③④ | ①1e6 编解码循环；③3 个协议场景（JWT/CSV/varint 流）；④并发+慢写+截断+非法输入部分失败 | L |
| container | ②③④ | ②10 万随机容器操作；③3 个真实用法场景；④并发+慢遍历+中途 clear+部分失败 | L |
| metrics | ①③④ | ①`bench_prometheus --series=1000000` 实跑落数字；②10 万随机标签；③3 场景（HTTP 暴露/多线程采集/重启）；④并发+慢 scrape+断连+部分失败 | L |
| bento | ②③④ | ②10 万随机帧/包序列；③3 个端到端场景（HTTP/WS/Link）；④并发+慢客户端+断连+部分失败+变异 | L |
| error | ①②③④ | ①1e6 Error 构造/Wrap 压测；②10 万随机链深/多 cause；③3 场景（I/O/网络/配置）；④并发+慢格式化+部分失败+变异 | L |
| reflect | ①②④ | ①1e6 编解码循环；②fuzz 5,000 → 10 万（固定种子）；④并发注册/编解码+部分失败+变异 | L |

> 已达标 9 个（app/concurrency/debug/distributed/logging/network/p2p/rpc/storage）**无需补测**，只需复跑并落 checks/seed 数字（各 S/4）。

## 4. 批次划分建议（5 批，31 模块，可并行 2–3 agent）

| 批次 | 模块 | 主题 | 模块数 | 预估 |
|---|---|---|---:|---:|
| B1 一键收尾 | tunnel、platform、tools、frame、hash、relay | 仅差 1–2 类、多为改常量/接入已有用例 | 6 | 7.5 人日 |
| B2 混合场景 | media、config、os、net、path、rd_net | 缺 ④ 混合，需新写并发+慢+断连+部分失败 | 6 | 12 人日 |
| B3 数据/IO 重缺口 | bufio、compress、encoding、container、json | 3 类缺口 + 需真实场景构造 | 5 | 17.5 人日 |
| B4 高成本/全缺 | bento、error、metrics、reflect、math、network | 4 类全缺或需端到端装置（network 仅复验） | 6 | 13.5 人日 |
| B5 复验归档 | app、concurrency、debug、distributed、logging、p2p、rpc、storage | 已 4/4，只复跑落数字 | 8 | 2 人日 |

- **并行建议**：B1 与 B5 可同开（互不碰文件）；B2/B3 各 1 agent；B4 先做 reflect/math（小），bento/error/metrics 需独立 build 目录。
- **共享文件冲突**：补测若需注册 ctest，一律由父 agent 统一改 `cmake/*.cmake`（本盘点**未改**任何 cmake）；子 agent 只交测试源文件。
- **build 隔离**：`.build-b1-<module>` … `.build-b5-<module>`，禁止复用他人目录。

## 5. 口径、未做与风险

- **未做**：未构建、未跑任何测试/bench；所有数字来自上列报告与 `tests/` 常量，未复跑。
- **口径差异（必须知会父 agent）**：`TA` 判「有完整四类」的 9 个（platform/network/concurrency/kv/tunnel/p2p/rpc/distributed/tools）里，platform（90 万）、network（37 万 + 另组 1e6）、concurrency（15.6 万 + 另组 1e6）、distributed（67.5 万 + 另组 1e6）、tools（72 万）按 1e6 硬门槛部分是 🟡；本表已按**测试源码实际常量**回补，故 concurrency/distributed/network 仍判 ✅（源码有 1e6 组）。
- **风险**：①`app` 4/4 依据 `app_test_a2.cpp` 与 `M/app.md:341` 的 214,597 checks，未复跑；②`tunnel` 的 `TestA2Mixed` 若接入后发现断言不足，④ 仍需重写；③media 的 `media_test_a2_mixed`（60 checks）是否覆盖四要素未核，按 a2-gaps 判缺④。
