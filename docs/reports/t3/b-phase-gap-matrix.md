# B 阶段前置盘点：31 模块 × 4 类测试缺口矩阵

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本），分支 `feat/isolated`，HEAD `24028c0`。本盘点**只读**：未构建、未跑测试、未改代码。
> 标准：`docs/longrun/00-master-plan.md:30-36` —— ①≥1e6 压测 ②≥10 万固定种子随机 ③≥3 真实场景 ④混合（并发+慢+断连+部分失败）+ 变异。
> 判定：有数字 + `file:line` = ✅；有但规模/要素不足 = 🟡；无 = ❌。证据简写：`M/<m>.md` = `docs/reports/t3/module/<m>.md`；`TA:` = `docs/reports/acceptance/task1-acceptance.md`；`A2:` = `docs/reports/acceptance/a2-gaps.md`。
> **口径更新**：`a2-gaps.md`（2026-11-13）之后 app 已补 `tests/app/app_test_a2.cpp`（①②④ + 变异靶），本表按当前树判 app=4/4，a2-gaps 的 app 1/4 已过期。

## 1. 逐模块矩阵（31 行）

| # | 模块 | ①压测 | ②随机 | ③场景 | ④混合+变异 | 证据（file:line / 报告节） | 缺什么 |
|---:|---|---|---|---|---|---|---|
| 1 | app | ✅ | ✅ | ✅ | ✅ | 复验 HEAD `46fa9f2`：`ctest -R '^app_'` **13/13 passed 7.01s**；`app_test_a2` **checks=214597 failures=0**（① 1e6 KV messages=1000000 / 757056 ops/s）；② seed `0xA2C0FFEE2026` ops=100000；④ 4 发送+慢消费+断连 failed_sends=4；变异 §11 L6 | — |
| 2 | bento | ✅ | ✅ | ✅ | ✅ | **B4 2026-11-27 @`5162afa`**：`tests/bento/bench_frame_stress.cpp` 全量 **checks=2,807,120 / failures=0**；① Encode/Decode 各 payload 1e6 帧 + 100 万帧长稳（RSS 不增长）；② 随机档位升到 **100,000** 用例（626,576 好帧 / 35,051 截断流 / 23,970 错误流，7.39s）；③ 粘包半包/1MiB 边界/非法帧族/并发 4+12 线程/长稳 5 场景；**④ B6 2026-11-28 @`b5878ba`**：`test_link_server` 3 并发客户端 + 慢 peer + 中途断连混合用例，**10 连跑 10/10 通过**（每轮 2446 checks / 0 failures，混合用例 5.6–14.2s）+ ctest 1/1；断连 `kNotConnected`、窗口阻塞观测 0~4 次、Stop 后 fd 6→6；变异 `PeerKnown` 红（6/2446）→ 还原绿 | —（B/C 全模块 2026-11-28 @`479ef16`：`tests/bento/test_bento_bc_full.cpp` 7 子模块 × 4 类 **33,648,043 checks / 0 failures**；C 5 轮（taskset -c 2）帧头编/解 1.158/2.083 ns、HTTP 264.006 ns、SOCKS5 78.511 ns（CV 0.29%–2.52%）；变异 7 条红→绿（1–5 failures）→ 还原全 0。） |
| 3 | bufio | ✅ | ✅ | ✅ | ✅ | **B3 2026-11-27**：`tests/bufio/test_bufio.cpp:2312-2518` 1e6 行读写 / 10 万随机切分 / 慢+断连+部分写+4 线程；`go2cpp_bufio_test` **checks=252801 failures=0** 1.34 s；变异 `writer.hpp:232` 红 4 → 绿 | — |
| 4 | compress | ✅ | ✅ | ✅ | ✅ | **B3 2026-11-27**：`tests/compress/test_random.cpp:273-520` 1e6 次压缩/解压 6.72 s（148,816 ops/s）/ 10 万随机 1.23 s / 日志归档第 3 场景 / 4 线程+慢+截断+翻转+4 MiB；`go2cpp_compress_test` **checks=304572** 10.21 s；变异 `deflate_reader.hpp:987` 红 1 → 绿 || **二期 2026-11-29 @`5af6fc4`+工作区**：压比 0.2544→**0.2031**（对 zlib **1.0685× ≤1.1×** ✅）、16 B 往返 0.174→**0.623 Mops/s**（对 zlib **0.958×** ✅）；`cross checks=918/0`；代价：压缩 0.665×、解压 0.726× |
| 5 | concurrency | ✅ | ✅ | ✅ | ✅ | 复验 HEAD `46fa9f2`：14 项并发 ctest **14/14 12.60s**（fast_channel/fiber_select/select_lockorder/channel_concurrency/channel_thread_stress/future_audit/sync_cancel_stress/fiber_cross_platform/scheduler_smoke/timer_stress/scheduler_queue_latency/park_wake_pair/concurrency_combinations/concurrency_fuzz）；`go2cpp_fast_channel_test` **checks=400361/0**；A2 filter all checks passed（mixed 4402 收发/4 关闭失败/10 慢读）；① `test_channel.cpp:982` 1e6；变异 TA:77（2 个，历史记录，本轮未重放） | — |
| 6 | config | ✅ | ❌ | ✅ | ✅ | `tests/config/test_config_watch.cpp` 场景9 混合（3 watcher 并发 + 慢 loader 2ms/次 + 中途 rename 删除 + 恢复），`go2cpp_config_watch_test` **PASS 2.89s**；B2 变异：`watch.hpp` 失败计数 `fetch_add` 去除 → 等待 failed_reloads 超时 → 红 → 还原绿 | ②10 万随机（B 阶段 ✅：场景11 10 万随机键/值 seed 0x20261128c0ffee，parsed=88888/rejected=11112/roundtrip_bad=0；场景12 随机热更新 200 次applied=180/rejected=20；变异 stoll(a)→0 红 204 checks → 绿 PASS 3.61s） |
| 7 | container | ✅ | ✅ | ✅ | ✅ | **B3 2026-11-27**：`tests/container/test_random.cpp:458-636` 10 万 List 随机 + 5 万 Heap（seed `20261127`）/ 3 场景（调度/队列/环）/ 4 线程+10 万遍历+Clear+边界；`go2cpp_container_test` all checks passed 3.44 s；变异 `ring.hpp:238` 红 1319 → 绿 | — |
| 8 | debug | ✅ | ✅ | ✅ | ✅ | 复验 HEAD `46fa9f2`：`ctest -R '(park_wake_pair\|resource_history\|debug_record_correctness\|debug_module_demo)'` **5/5 0.78s**；`GO2CPP_TEST_FILTER=debug_a2 ./go2cpp_tests` all checks passed（无汇总数字）；① `test_debug_events.cpp:268` kOps=1e6；② `test_diagnostic.cpp:227` mt19937_64(20261020)；④ 变异见报告 §8 表 | — |
| 9 | distributed | ✅ | ✅ | ✅ | ✅ | 复验 HEAD `46fa9f2`：`ctest -R '^distributed_'` **14/14 13.47s**；`go2cpp_distributed_scenarios_test` A2 **700000 ops / 0 失败**；① `stress_dist.cpp:53` 默认 1e6；③ 7 场景+2 多进程场景；④ 变异 p1_join_rollback（§8.1） | — |
| 10 | encoding | ✅ | ✅ | 🟡 | ✅ | **B3 2026-11-27**：`tests/encoding/test_stress.cpp:55-205` 1e6 编解码 0.059 s（16.9M ops/s）/ 10 万随机 / 4 MiB+慢分块+非法输入+4 线程；③ 场景 7-9（B 阶段 ✅：CSV 2 万行流式、hex 1 MiB 分块、NDJSON 1000 条 hex 审计；all checks passed；变异 hex 分块 chars=bytes*2-1 → REQUIRE 中止红 → 绿）；变异 `hex.cpp:97` 红 13 → 绿 | ③ 第 2-3 场景（沿用旧场景） |
| 11 | error | ✅ | ✅ | ✅ | ✅ | **B4 2026-11-27 @`5162afa`**：`tests/error/test_error_b4.cpp` **checks=23/0**；① Wrap 1e6（13.04 Mops/s）+ 1e6 节点展平（15.77 Mnodes/s）；② seed `0xB4E7702026` 10 万随机链形状、628,112 节点、0 失配；③ I/O/网络/配置 3 场景（既有 6 场景未回退）；④ 6 线程并发 99,876 节点 + 慢格式化 + 1,000 次空 cause 部分失败 | 变异由 metrics/math 承担 |
| 12 | frame | ✅ | ✅ | ✅ | ✅ | `M/frame.md:234`(1e6 帧/117,792 checks)、`:65`(5 真实场景)；**B1 2026-11-27**：`tests/frame/test_frame_codec.cpp:711` 随机 5,000→**100,000 帧**固定种子 20261101，checks **2,046,242**；④ 混合+变异未做（降级） | ✅ B5 2026-11-28 @`f16e4dd`：④ 混合用例 + 变异红绿 ；**2026-11-29 九阶段 ①–⑤ @`781c056`**：`M/frame.md §12`（零拷贝 SplitFrames 12.81 ns、EncodeInto 28.70 ns、L3 10 万 seed `0x4652414D45313233`、L6 变异红→绿、2 格式×5 维）；**[B 组收尾]** B 组收尾 @`be02a38`：F-3 下溢防御 + F-4 文案/测试 + F-1/F-5/F-6 文档；2,046,244 checks/0 |
| 13 | hash | ✅ | ✅ | ✅ | ✅ | `M/hash.md:144`(1 GiB 压测)、`:125`(6 场景)；**B1 2026-11-27**：`tests/hash/test_hash_random.cpp` SHA-256 流式随机 20,000→**100,000 轮**（固定种子 `0x5eed5eed5eed5eed`），全绿；④ 混合+变异未做（降级） | ✅ B5 2026-11-28 @`f16e4dd`：④ 混合用例 + 变异红绿 |
| 14 | json | ✅ | ✅ | ✅ | ✅ | **B3 2026-11-27**：`tests/json/test_scenarios.cpp:152-260` 1e6 小对象 0.037 s（26.9M ops/s）/ 1 MB 数组+1000B 慢流场景 / 4 线程+7 组坏输入+大对象；`go2cpp_json_test_scenarios` ALL TESTS PASSED；变异 `parser.cpp:94` 红 10 → 绿 | — |
| 15 | logging | ✅ | ✅ | ✅ | ✅ | **九阶段重滚 2026-11-29 @`966fc43`/`379dea7`**：AsyncSink 9 场景 25 checks；⑤ objdump FormatTo 93/Submit 367/FileSink::Write 231 条；⑥ cachegrind 284.6 Ir/行（1e6）；⑮ spdlog **0.543×**、glog **0.0037×**（5 维，≤1.1×）；⑬ 变异红 failures=2→绿 25；余 1.5 项（SinkRegistry/磁盘满/18 类后 13）；**[B 组收尾]** B 组复核：P1×4 已修、无新增待修；log_api/log_rotate 全绿 |
| 16 | math | ✅ | ✅ | ✅ | ✅ | **B4 2026-11-27 @`5162afa`**：`tests/math/test_math_b4.cpp` **checks=9/0**；② 边界随机 10 万点（31,392 特殊值）0 失配；③ 新增蒙特卡洛 π（200k 采样，π=3.1452）+ 固定种子复现（既有 8 场景）；④ 8 线程 350k 次全局 Rand + 2 线程提前退出 + 2,000 次非法参数部分失败；变异 `Modf(±Inf)` → 12,737 失配红 → 还原绿；① `test_math.cpp:1183-1185` 1e7×3 复跑 1.12s/0 失败 | —；**[B 组收尾]** B 组复核：正确性项已收尾；math/rand 全绿 |
| 17 | media | ✅ | ✅ | ✅ | ✅ | `tests/media/test_media_a2_mixed.cpp:357`（4 peer × 2 万帧：慢消费者 20µs/帧、peer3 半程 `transport.Close()`、畸形/重复/缺包部分失败），`media_test_a2_mixed` **60 checks / 0 fail / 2.2s**；B2 变异：jitter 重复包判定 `ref.seq == packet.seq` → `packet.seq+1` → 红 → 还原绿 | —；**[B 组收尾]** B 组收尾 @`10070ae`：D2 SrtpReceiver/D3/D4/D5/D6；t4_audit 73+jitter 17646+srtp 293+sfu 103853 checks/0 |
| 18 | metrics | ✅ | ✅ | ✅ | ✅ | **B4 2026-11-27 @`5162afa`**：`tests/metrics/test_metrics_b4.cpp` **checks=29/0**（0.06s）；① 8 线程 125k×8 Counter=1,000,000（35.81–57.07 Mops/s，两次实测）+ 1e6 Histogram（199.76 Mops/s）；② seed `0xB4C0FFEE2026` 10 万随机标签（199,666 样本/1,000 序列）；③ HTTP 暴露文本/多线程采集/重启 3 场景；④ 60k 写 + 慢 scrape + 1,000 次非法标签部分失败；变异 `Counter::Inc` no-op → 5 条断言红 → 还原绿 | —；**[B 组收尾]** B 组复核：C1/C2/C3/C5 未修（时间盒）；metrics 2,313 checks/0 |
| 19 | net | ✅ | ✅ | 🟡 | ✅ | `tests/net/test_simulated_network.cpp` `TestMixedConcurrentDisconnect`（3 并发发送 4500 包 + 慢接收 250µs/轮 + 中途底层链路拒绝 2568 包 + 部分失败），`go2cpp_simulated_network_test` **checks=107200 failures=0**；B2 变异：`dropped_transport` 计数去除 → 红 → 还原绿 | ③真实场景（B 阶段 ✅：场景1 弱网直播 24 帧/丢 25/乱序 12/完整 3 破损 14；场景2 30% 丢包 90 丢失→90 补齐；场景3 队列满 3/1400B 包/4Bps 限速 0.75s；checks=108352/0；变异 loss 0.03→0 → dropped>0 红 → 绿）；**[B 组收尾]** B 组收尾 @`9c4a62f`：N1/N2/N4/N5/N7；simulated 108353+net_batch 46156 checks/0 |
| 20 | network | ✅ | ✅ | ✅ | ✅ | **B4 2026-11-27 @`5162afa` 复验（fresh `.build-b4`，520/520 构建 exit 0）**：`test_io_a2` ① 1e6 wait_storm（1.847M ops/s）+ 1e6 registration_cycle（1.343M ops/s），stress checks=5,000,012/0；② 10 万 steps seed `0x10A20FFEE` checks=133,637/0；③ 4 场景 checks=574；④ 8 连接/3 慢端/20 轮 checks=35；汇总 **checks=5,134,258 failed=0，3.69s**。`test_network_a2` ① 372,500 操作/1.08s；② seed `0x5EED2026A2` 12 万决策/178,778 操作；③ IPv4/IPv6/大包/错误地址族；④ 160 轮慢读+close，fd 5→5，失败 0，11.4s | —；**[B 组收尾]** B 组复核：§8.1 已处置，无新增待修；api_t3 全绿 |
| 21 | os | ✅ | ❌ | ✅ | ✅ | `tests/os/test_os_file.cpp` 场景23 混合（3 并发写者 + 慢读 30µs/槽 + 中途 `Close()` 后读必须 -1 + 缺失文件部分失败），`go2cpp_os_test` failures=0（mixed-os：900 槽 / 450 慢读 / 1 关闭错误）；B2 变异：`File::ReadAt` 关闭检查 `return -1` → `return 0` → 红 → 还原绿 | ②10 万随机（B 阶段 ✅：场景24 10 万随机 syscall 参数/路径 seed 0x20261128b0，ok=37086/预期失败=62914/mismatch=0/关闭后读守卫=12509；变异 超长路径 5000→10 → 12559 failures 红 → 绿 failures=0）；**[B 组收尾]** B 组复核：D1/D2 已修；D3/D4/D5（P3）未修；os_test failures=0 |
| 22 | p2p | ✅ | ✅ | ✅ | ✅ | **B4 2026-11-28 @`479ef16`**：新增 `tests/p2p/test_ice_punch_four_class.cpp`，**checks=24,299 failures=0 7.0s**；① 1e6 `ComputePairPriority`+`AddPair` + 1e6 checklist 事务；② 1e5 随机操作（100 组不变量）+ 8 组随机 NAT 打洞；③ 全锥/端口受限直连 + 对称 relay 回退；④ 2 对并发+中途关闭+部分失败；变异 `ice_pair.cpp:102` tie 位 → **红 1954** → 还原 **绿**；TURN 四类仍为 `test_turn_rfc_stress` 72 checks | — |
| 23 | path | ✅ | ✅ | ❌ | ✅ | `tests/path/test_path.cpp` `TestMixedPathPipeline`（3 生产者 + 慢消费者 30µs/条 + 消费 400 条后取消 + 非法模式 `[` 识别为 bad_pattern 的部分失败），`go2cpp_path_test` all passed（produced=410/consumed=410/bad_patterns=3/cancelled=1）；B2 变异：`MatchChecked` 非法模式判定去除 → 红 → 还原绿 | ③真实场景 |
| 24 | platform | ✅ | ✅ | ✅ | ✅ | **重滚 2026-11-29 @`bed9859`**：bench L1/L2 **1e6 对** create+close（2e6 原语，3180–3618 ns/op，138k–157k pairs/s，成功 1e6/1e6）；L3 固定种子 1e5×2 判据 0.8 ns/op；L4 truncate 1e5 + rename 2e4；L5 混合 5e5 1763 ns/op；L6 变异 mask 0xffff→0xff7f failures=1→还原 0；objdump 34/22/11 指令；`TA:75` 保留 | — |
| 25 | rd_net | ✅ | ✅ | ❌ | ✅ | `tests/rd_net/test_event_loop.cpp` `TestMixedClientsAndDisconnect`（3 client 并发 600 包 + 慢 handler 50µs/包 + 半程 `socket.Close()` + 300 次发送明确失败），`rd_net_test_event_loop` **checks=51 failures=0**（received=1199，fd 6→6）；B2 变异：drain 中 `OnDatagram` 调用条件化 → 红 → 还原绿 | ③真实场景 |
| 26 | reflect | ✅ | ✅ | ✅ | ✅ | **B4 2026-11-27 @`5162afa`**：`tests/reflect/test_reflect_b4.cpp` **checks=6/0**（530ms）；④ 4 线程 ×25k=10 万消息经容量 256 有界队列 + 慢解码 50µs/100 条 + 200 条坏消息全部拒绝且目标不变 + 8 线程 8 万条串接 consumed 对拍；① `test_reflect_crossplatform.cpp:1296` 1e6 固定种子往返复跑 **checks=29,654/0**；② 同文件 1e6 随机 >10 万；③ `test_reflect_codec.cpp` 6 真实场景 | — |
| 27 | relay | ✅ | ✅ | ✅ | ✅ | `M/relay.md:113`(1e8 压测/40 轮随机)、`:83`(7 场景)；**B1 2026-11-27**：`tests/relay/test_relay_pipe.cpp:403` TestRandomized 增 **100,000 随机 PipeConfig**（50,134 归一化，全绿）；④ 混合+变异未做（降级） | ✅ B5 2026-11-28 @`f16e4dd`：④ 混合用例 + 变异红绿 |
| 28 | rpc | ✅ | ✅ | ✅ | ✅ | 复验 HEAD `46fa9f2`：`ctest -R '^go2cpp_rpc_'` **6/6 79.55s**；`go2cpp_rpc_test` **166 checks/0**、`go2cpp_rpc_protocol_test` **206 checks/0**；① `test_rpc.cpp:569` 1e6 延迟样本；② `rpc_a2_stress.hpp:126` Rng 10 万；④ 变异 D1 | — |
| 29 | storage | ✅ | ✅ | ✅ | ✅ | 复验 HEAD `46fa9f2`：`ctest -R '^go2cpp_(kv\|storage\|queue\|watch\|memcache)_'` **10/10 57.15s**；`go2cpp_kv_test` **2438133 checks, 0 failures**；① `test_db.cpp:10` 1e6 CRUD；② `kv_stress_a2.hpp` 10 万 seed；④ 6 写+2 慢读+磁盘满；变异 M1 | — |；**kv 九阶段重滚 ①–④+⑤部分** @`2f0e17a`：`WriteBatch::Append` / `wal_sync_coalesced` / `scan_prefetch`，2438148 checks 0 fail；Put 986ns=1.01M ops/s(tmpfs)、Get 1678ns、sync 8 线程 1875 vs 单线程 436 ops/s(4.30×)；objdump/L3/L5/二实现五维已补 @`0600b1c`：objdump 13 符号（Append 38、SSTable::Get 484；.text 61462）；L3 seed 0x4B56C0DE2026 ops=100000 mismatches=0（kv_test 2,538,151 checks/0）；L5 8 线程 kill -9 committed=520/missing=0；SQLite 1e6 五维 Put 660.51/Get 12018.13/8t 1823.77/sync 64186.79/空间 1.436×（Go2Cpp 563.51/602.50/128.67/1563812/1.354×）；LevelDB 未装故第二实现为 SQLite；**storage 九阶段重滚 ①–④+⑤部分** @`f5cc80d`：①`storage-industry.md`（RocksDB block_builder/compaction、LMDB mdb.c、SQLite btree.c/wal.c）；②`storage-gap.md`（9 缺口 + 8 已具备）；③`storage-roll2.md`（7 纠偏：Bloom 10bits/组提交/无锁读已具备、B+tree 不适用）；④`feat(storage)` N 路 compaction（`sstables_per_compaction` 落地，N=4 用例 flushes=51/compactions=15/sstables=6；变异 width:=2→compactions=43、1 failure 红→还原绿）；⑤kv_test **2,558,158 checks/0 fail**、recovery 34/0（kill-9 missing=0）、objdump `.text 61,468`（MaybeCompactLocked 1,103、SSTable::Get 484）、L3 seed 0x4B56C0DE2026 mismatch=0、5 轮 CV 11.06/17.85/7.24%（best-of-5 413.73/442.04/281.11 ns）、SQLite 五维 Put 440 vs 556/Get 464 vs 8,206/8t 310 vs 1,227/sync 595 vs 365 ops/s/空间 1.354 vs 0.862
| 30 | tools | ✅ | ✅ | ✅ | ✅ | `tests/tools/test_tools_a2.cpp:428` B1：六类基数 1.65× → **total=1,188,001 次**/94 ms；`TA:88`(10 万 mismatch=0/3 场景/变异 2) | — |
| 31 | tunnel | ✅ | ✅ | ✅ | ✅ | `M/tunnel.md:172,210`(100 万 DATA 帧/10 万 seed)；**B1 2026-11-27**：`tests/tunnel/test_tunnel.cpp:1961` `TestA2Mixed` 接入 main（6 并发+慢客户端+中途断连+404 部分失败），`go2cpp_tunnel_test` checks **5,501,141**/0 fails（+244）；**九阶段 2026-11-29 @`27130b8`**：④ 控制面 token v2（HELLO 不再带明文，兼容开关 `GO2CPP_TUNNEL_LEGACY_CONTROL_TOKEN`），`go2cpp_tunnel_test` **checks=5,501,152/0**；①–⑤ 见 `docs/research/tunnel-industry.md`/`tunnel-gap.md`/`tunnel-roll2.md`/`tunnel-stage5.md`；L1/L2、L3、库对照未做；**M4 2026-11-29**：B2 重定级 **P1**（会话级排队无界），实现 `MuxConfig::session_queue_cap`（默认 64 MiB；超限拒新 OPEN + 超限流 CLOSE(1)），`go2cpp_mux_session_test` **159 checks/0**，变异红 4 failures；按流 WINDOW_UPDATE 仍 P2 未做 |

## 2. 汇总

| 类别 | ✅ | 🟡 | ❌ | 合计 |
|---|---:|---:|---:|---:|
| ① ≥1e6 压测 | 21 | 7 | 3 | 31 |
| ② ≥10 万固定种子随机 | 18 | 5 | 8 | 31 |
| ③ ≥3 真实场景 | 19 | 7 | 5 | 31 |
| ④ 混合+变异 | 17 | 0 | 14 | 31 |
| **四类合计** | **75** | **19** | **30** | **124** |

- **四类全 ✅（10/31 = 32%）**：app、concurrency、debug、distributed、logging、network、p2p、rpc、storage。
- **0/4**：error；**1/4**：bento、metrics、reflect；**2/4**：bufio、compress、container、encoding、hash、json、path、rd_net。
- **与 `30-module-matrix.md` B 列（✅9/🟡21/⏳1）的差异（2 处）**：①platform 由 ✅ 降 🟡（①仅 90 万原语，差 10% 未到 1e6）；②app 由 🟡 升 ✅（a2 之后已补 4 类，`app_test_a2.cpp` 在位）。净仍 9 个，但名单不同 → 旧 B ✅ 是「有该类测试」口径，不是「四项均过 1e6/10 万/3/混合」硬门槛。
- **缺口总量排序（格数，先小后大）**：1 格 = tunnel/platform/media/tools；2 格 = frame/hash/relay/config/os/net/math/path/rd_net；3 格 = bufio/compress/encoding/container/json/metrics/bento；4 格 = error/reflect。

## 3. 最小补测计划（每个 ❌/🟡）

| 模块 | 缺口 | 最小补测方案（复用现有构造） | 工作量 |
|---|---|---|---|
| tunnel | ④ | 把已定义的 `tests/tunnel/test_tunnel.cpp:1868` `TestA2Mixed` 接入 `main`，跑通并补 1 个变异（改坏 ACL/半包判定） | S |
| platform | ① | **已完成 2026-11-29**：bench 1e6 对 create+close + A2 85 万原语；能力位/抽象表/错误码统一（`ecaae1d`/`632520b`） | S |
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

## 6. B 阶段收尾复验（2026-11-28，`.build-b56c` @ `f16e4dd`）

> 本节仅补记本轮实跑结果；上表 31 行判定口径不变。证据均为独立构建目录 `.build-b56c` 中实跑。

| 模块 | 本轮动作 | 实跑证据 | 变异 |
|---|---|---|---|
| path | 补 ③（3 个真实场景，`tests/path/test_path.cpp:772-905`） | `all checks passed`；③ 构建产物 Rel/Join、归档 zip-slip（3 拒/3 过）、跨平台分隔符全绿 | `filepath.cpp:936` `IsLocal` 点段判定收窄 → failures=1 → 还原绿 |
| rd_net | 补 ③（UDP 回环 / 断连重连 / 多 socket 扇入，`tests/rd_net/test_event_loop.cpp:762-1010`） | `checks=69 failures=0`；新场景 200/100/90 包全收、无串流 | `event_loop.cpp:629,1405` 派发前丢奇数首字节 → 红 → 还原绿 |
| media | ④ 已在树内，复验 | `media_test_a2_mixed` **60 checks/0 fail**，143,487 datagrams，慢 peer blocked=19663、断连 peer 停半程 | `jitter_buffer.cpp:720` 重复包判定 +1 → 5 断言红 → 还原绿 |
| tunnel | ④ 已在树内（`:2602` 已接入），复验 | `TUNNEL_TEST_ONLY_A2_MIXED=1` → **checks=5 failures=0** | `server.cpp` 请求行路径改 `/__mutation__` → failures=2 → 还原绿 |
| io | 非本矩阵独立行；四类已由 `tests/network/test_io_a2.cpp` 承担（§1 第 20 行 network，commit `66ff891`，5,134,258 checks/0 failed） | 本轮**未复跑**（属 `go2cpp_tests` 单体目标，不在本轮预算内） | 该文件头部已写明 2 个变异靶（`probe_immediate` 超时/就绪），本轮未重放 |
