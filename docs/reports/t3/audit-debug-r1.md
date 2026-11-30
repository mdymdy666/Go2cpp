# debug D 阶段审查 r1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`feat/isolated` @ `2e1c4b8`。范围：`src/debug/**`（4 文件 11,455 行）+ `include/go2cpp/debug/**`（14 头）。
> 方法：读 `debug_events` 暂存/发布、`debug_signal_dump` 锁序、`debug_breakpoints` waiting、`debug_server` Stop/订阅；grep 复核 §8.4 声称的 8 条修复；未跑测试。

## 发现清单

| ID | file:line | 缺陷 | 影响 | P |
|---|---|---|---|---|
| D-1 | `include/go2cpp/debug/debug_events.hpp:293-299`（`OnEvent` 跨实例切换）+ `:483-490`（`Staging()` 线程局部槽永久持有 `owner`）+ 无析构清理 | **线程暂存槽的 `owner` 是裸指针**：线程 T 在采集器 A 上写 1 条未满批事件 → A 销毁 → 同线程创建 B 并 `OnEvent`，`staging.owner != this` 分支执行 `staging.owner->m_buffer.PushBatch(...)`，解引用已析构的 A | **use-after-free（UB）**，可崩溃；触发条件：同一线程先后使用两个采集器实例，且 A 销毁时暂存非空（默认 batch=32，1 条即可） | **P1 → ✅ 已修（2026-11-27）** |
| D-2 | `src/debug/debug_server.cpp:1000-1010`、`src/debug/debug_event_ring.cpp:868-925` | 环形覆盖无全局 dropped 计数（原 #4，不修） | 「订阅端少事件」与「本来没发生」不可区分 | **P2** |
| D-3 | `src/debug/debug_server.cpp:905`、`:714-748` + `debug_server.hpp`（`m_detached_threads`） | 原 #2（Stop 等 detach 订阅线程）与 #6（lifecycle mutex）只有代码修复、**无测试/变异证据**（报告 §8.4 自认） | 回归无法防止；ON 构建路径未验证 | **P2（证据缺口）** |
| D-4 | `debug_events.hpp:250-253` vs `:130`/`:194`/`:241` | 类注释仍写「`OnEvent` 只做一次非阻塞 Push（内部无锁）…不加任何互斥」，实现已加 `m_push_mutex` | 文档与实现相反；读者会以为回调不会阻塞 | P3 |
| D-5 | `src/debug/debug_server.cpp:686-688`、`:1806` | HTTP 绑定失败只写 `http_last_error`，`Start()` 仍 true（原 #7，不修） | 调用方误判探针可用 | P3 |
| D-6 | `debug_events.hpp:285` 附近（`OnEvent` 追加 `staging.events.push_back`） | 暂存 vector 无上限：单线程长时间不 Flush（batch 未满不会触发）时无限增长？——实际 batch 默认 32 必触发，仅 `SetFlushBatch(SIZE_MAX)` 的测试用法可无界 | 极端配置下内存增长 | P3 |

## 已核验修复（正面，均在 HEAD）

- **#1 已修**：`Push`/`PushBatch` 加 `std::lock_guard<std::mutex> push_lock(m_push_mutex)`（`debug_events.hpp:130`、`:194`、成员 `:241`），head 的读-算-写被串行化。
- **#3 已修**：`debug_signal_dump.hpp:219` `poll_lock(state.poll_mutex)`；`:369-370` 锁序注释（poll_mutex → mutex），`Uninstall` 等待在途 dump（报告 §8.4 有变异证据）。
- **#5 已修**：`debug_breakpoints.hpp:218` `m_waiting[std::make_pair(id, task_id)]`，多 G 命中不再互相覆盖。
- **#8 已修**：`debug_events.hpp:118-125` `NormalizeCapacity`（0→1，上限 2^18），杜绝 `SIZE_MAX+1` 回绕成 0 后取模除零。

## 结论

**P0=0，P1=1（D-1，已修），P2=2（D-2/D-3），P3=3（D-4/D-5/D-6）**。D-1 在修复前为**代码级论证**（未跑 ASan）；修复后已补 ASan 红→绿与变异证据，见下节。

### D-1 修复记录（2026-11-27，C41）

- **根因确认**：`StagingSlot::owner` 是裸指针，`OnEvent` 在 `staging.owner != this` 分支直接
  `staging.owner->m_buffer.PushBatch(...)`；`StagingSlot` 是 `thread_local` 且永不析构，A 销毁后指针悬垂。
- **修复（方案 A）**：槽改存 64 位实例 ID（`m_instance_id`，构造时全局原子递增分配）+ 存活注册表
  （构造注册 / 析构注销）；切换 owner 时先 `FindLiveInstance(owner_id)`，为空则**丢弃**旧暂存并重绑，
  绝不按裸指针解引用。热路径只多一次 `uint64` 比较（无锁、零分配）；注册表只在实例切换的低频分支加锁。
- **ASan 证据**：`tests/debug/asan_c41_stale_owner_repro.cpp`（独立编译，`.build-dbgasan`，
  `-fsanitize=address,undefined`）。修复前：`ERROR: AddressSanitizer: heap-use-after-free`，栈
  `EventBuffer::PushBatch` ← `DebugEventCollector::OnEvent` ← `main`，freed by `~DebugEventCollector`；
  修复后：`staged_on_a=1 / staged_on_b=1 pending_b=1 / OK`。
- **变异**：删掉析构里的 `Registry().erase(m_instance_id)`（存活校验失效）→ 再次 `heap-use-after-free`
  （`OnEvent`→`PushBatch`）→ 还原后 `OK`。
- **回归**：`tests/debug/test_debug_events.cpp` 场景 9（同一线程 A 写暂存→删 A→B.OnEvent，断言事件只进 B）；
  `.build-p204` `GO2CPP_TEST_FILTER=debug_events` all checks passed、`ctest -R debug` **6/6**；
  OnEvent 热路径 5 轮中位 6.208→5.858 ns/event（−5.6%，噪声内，<5% 预算满足）。
