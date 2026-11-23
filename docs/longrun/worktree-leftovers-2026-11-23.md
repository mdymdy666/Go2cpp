# 工作树遗留清单（2026-11-23 22:55）

> 共 **24 项**未提交修改。这些改动已在工作树构建中，且 **Linux 全量 ctest 371/371 通过**（说明无害/有益），
> 但**未验证归属**（可能是多个 agent 的修复残留）。**不擅自提交/回滚**，仅归档供审查。

| 文件 | 最后提交 | 最后提交信息 | diff 行数 |
|---|---|---|---|
| ` M include/go2cpp/bufio/reader.hpp` | `7954f17` 2026-11-18 | fix(bufio): C-1 ReadLine oversize recovery - Disca | 1 file changed, 12 insertions(+), 3 deletions(-) |
| ` M include/go2cpp/go/crypto_rand.hpp` | `7d6d338` 2026-11-13 | docs(doxygen): 第 3 层 brief 收尾——完全无注释的公开函数 894 -> 3 | 1 file changed, 1 insertion(+), 1 deletion(-) |
| ` M include/go2cpp/tools/time.hpp` | `22601a1` 2026-11-13 | fix(tools/bento): P2-10 两处 UB + FormatFloat 动态缓冲；P | 1 file changed, 1 insertion(+), 1 deletion(-) |
| ` M src/bento/net/congestion.cpp` | `d4aa1d5` 2026-11-12 | fix(bento): congestion 异常样本过滤——Windows 调度暂停不再把 pac | 1 file changed, 8 insertions(+), 4 deletions(-) |
| ` M src/debug/debug_event_ring.cpp` | `dd5eead` 2026-11-20 | fix(debug,p2p,storage,bento): last 7 namespace-sco | 1 file changed, 1 insertion(+) |
| ` M src/distributed/coordinator_snapshot.cpp` | `37995af` 2026-11-13 | fix(distributed): 快照/WAL 的 open 补 O_BINARY——修 Wind | 1 file changed, 4 insertions(+), 2 deletions(-) |
| ` M src/distributed/metadata_store.cpp` | `d9cde7f` 2026-11-15 | fix(distributed): P2-08 ④ WAL 回滚失败即置不可写 | 1 file changed, 3 insertions(+), 2 deletions(-) |
| ` M src/json/parser.cpp` | `5f7e549` 2026-11-18 | feat(json): scalar-array fast path (elements via C | 1 file changed, 5 insertions(+), 4 deletions(-) |
| ` M src/media/signaling.cpp` | `e6cf397` 2026-11-14 | fix(media/network): backlog P2 第 2 批 7 条——P2-03 剩  | 1 file changed, 2 insertions(+), 2 deletions(-) |
| ` M src/network/byte_array.cpp` | `17a43cc` 2026-11-07 | feat(fiber): Windows 后端用原生 CreateFiber/SwitchToFib | 1 file changed, 2 insertions(+), 2 deletions(-) |
| ` M src/network/socket.cpp` | `7662b40` 2026-11-20 | fix(network,concurrency): go_api UDP Accept degrad | 1 file changed, 1 insertion(+) |
| ` M src/p2p/turn_rfc.cpp` | `1c79311` 2026-11-13 | test(webrtc): G11 收尾补测——441/5 元组/IPv6 三缺口全补（254+24 | 1 file changed, 3 insertions(+), 1 deletion(-) |
| ` M src/p2p/turn_server.cpp` | `b06acb3` 2026-11-20 | fix(concurrency,p2p): reentrant notify_all levels  | 1 file changed, 3 insertions(+), 1 deletion(-) |
| ` M src/relay/splice_pipe.cpp` | `84257bb` 2026-11-18 | fix(relay): P2 - QueueHasRoom saturating check, Sp | 1 file changed, 4 insertions(+), 1 deletion(-) |
| ` M src/storage/sstable.cpp` | `000bf76` 2026-11-12 | perf(kv): Get 随机命中 +11.4%（1454.5 -> 1306.2 ns），指令  | 1 file changed, 2 insertions(+), 1 deletion(-) |
| ` M src/storage/wal.cpp` | `8136cac` 2026-11-20 | refactor(compiler-layer): wave2 migration - 11 bar | 1 file changed, 4 insertions(+), 2 deletions(-) |
| ` M tests/bufio/test_bufio.cpp` | `7954f17` 2026-11-18 | fix(bufio): C-1 ReadLine oversize recovery - Disca | 1 file changed, 4 insertions(+), 2 deletions(-) |
| ` M tests/bufio/test_bufio_stress.cpp` | `c30b9b5` 2026-11-20 | test(win-assume): 7 Windows environment-assumption | 1 file changed, 4 insertions(+), 2 deletions(-) |
| ` M tests/concurrency/test_context.cpp` | `17a43cc` 2026-11-07 | feat(fiber): Windows 后端用原生 CreateFiber/SwitchToFib | 1 file changed, 24 insertions(+), 24 deletions(-) |
| ` M tests/config/test_config_watch.cpp` | `852ba73` 2026-11-12 | fix(tests): config_watch 快照为空时早退——修 Windows 0xC000 | 1 file changed, 4 insertions(+), 1 deletion(-) |
| ` M tests/json/test_k_inline_vector.cpp` | `fe74564` 2026-11-08 | test(json): 迁移残留修复（extened->go2cpp、kDecimalType 路径 | 1 file changed, 4 insertions(+) |
| ` M tests/math/test_math.cpp` | `33b2fea` 2026-11-22 | perf(bench): P1 items - bench2 Exp/Log real input  | 1 file changed, 1 insertion(+), 1 deletion(-) |
| ` M tests/math/test_rand.cpp` | `147a41f` 2026-11-18 | fix(math): P3 disposition - Seed bit-pattern contr | 1 file changed, 3 insertions(+), 3 deletions(-) |
| ` M tests/p2p/mock_nat.hpp` | `cde1a27` 2026-11-11 | fix(p2p): 测试辅助头 mock_nat.hpp 迁移到 platform 层（拆门前置）+ | 1 file changed, 1 insertion(+), 1 deletion(-) |

## 处置建议

1. **逐项核查**：`git diff <file>` 看改动是否属于某次已知修复；
2. **可验证后提交**：有明确归属 + ctest 通过的，按逻辑单元单独提交；
3. **无归属且无价值**：`git checkout -- <file>` 丢弃（先备份 diff）；
4. **禁止** `git add -A` / 裸 commit 一次性提交全部。
