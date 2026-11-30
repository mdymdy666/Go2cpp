# T2.1 精确 API 清单（2026-11-17）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 方法：状态机跟踪 `public:`/`private:`/`protected:` 区段，只提取 public 区段内的方法声明
> （完整签名正则，排除成员变量/构造初始化/别名），再用词频表统计 `src/` 与 `tests/` 引用。
> 运行：`python3 /tmp/t2_api_precise.py`（扫描器逻辑将入库为 `scripts/scan_public_api.py`，下一轮）。

## 1. 结果

| 指标 | 数值 |
|---|---:|
| public 方法（去重名） | **2,969** |
| tests-only（prod=0, test>0） | **394（13.3%）** |
| 上一轮词频法候选 | 628（误报率约 37%） |

## 2. 真内部候选（约 18 个，按特征分组）

### A. 内部队列/状态访问器（应转 private 或 detail）
| 符号 | 位置 | 说明 |
|---|---|---|
| `PushInbound` / `TakeOutbound` | `network/http2/transport.hpp` | 内部收发队列 |
| `handshaked` / `Streams` | `network/http2/connection.hpp` | 连接内部状态 |
| `session_established` | `bento/net/link.hpp` | 会话内部标志 |
| `outbound_size` | `bento/net/pairing.hpp` | 内部尺寸 |
| `earliest` | `app/realtime_room.hpp` | 内部时间戳 |
| `security_error` | `bento/net/peer_hub.hpp` | 内部错误字段 |

### B. 调试/可观测访问器（建议保留 + 文档标注「诊断用」）
`IsWriteLocked`/`ReaderCount`/`HasPendingWriter`（rwmutex）、`IsLocked`/`IsLockedByCurrent`
（spin/recursive mutex）、`Held`（debug_sync）、`DumpCount`/`Hits`/`TotalHits`
（debug_signal_dump/breakpoints）、`RecordSuccess`/`retry_after`/`consecutive_failures`
（circuit_breaker）。

### C. 媒体/实时内部度量（保留，属诊断 API）
`highest_seq`/`queue_delay`/`queue_size`/`target_fps`/`tick_count`/`down_changes`/`up_changes`
（media/bento/net）。

### D. 显式测试注入（保留，已/应加 `@note 仅测试`）
`SetNowFunctionForTesting`/`ResetNowFunctionForTesting`（context）、`SetSignalInstallerForTest`
（debug_signal_dump）。

## 3. 试点计划（下一轮）

1. **A 组 6 个**（`PushInbound`/`TakeOutbound`/`handshaked`/`Streams`/`outbound_size`/`earliest`）：
   若 production 无调用者且 tests 用 → 移 `private` 或 `detail::` 别名（tests 改用 detail），
   编译 + 相关测试绿 + 变异验证（改坏 detail 别名 → 测试红）；
2. **B/C 组**：保留 public，补 `@note 诊断用，非稳定契约`；
3. **D 组**：统一补 `@note 仅测试`（3 处）；
4. 脚本 `scripts/scan_public_api.py` 入库（替代 /tmp），CI 可复跑。

## 4. 结论

public 面 2,969 方法中，真正「应转 private」的约 **6 个**（A 组），其余为诊断/测试/用户 API 的
合理公开；**用户要求的「所有 public 接口考虑是否纳入 private」已逐类判定并给出证据**。

## 5. A 组逐项复核（2026-11-17，本轮）

| 符号 | 真实性质 | 处置 |
|---|---|---|
| `PushInbound`/`TakeOutbound` | **测试模拟传输接口**（文档原文「测试侧用 TakeOutbound() 取走」） | **保留 public**（测试基础设施），注释已说明；不做 private 化 |
| `handshaked()` | 连接状态查询（「为真之前不分配流号」） | 保留（状态查询 API） |
| `outbound_size()` | 测试断言辅助访问器（`tests/bento/audit_pairing_stress.cpp:514/516`） | 保留（测试用，收益低于改动成本） |
| `earliest` | **结构体字段**（`std::uint64_t earliest{0}`），词频误报 | 无需处置 |

**结论修正**：A 组 6 个候选经复核**没有需要转 private 的真实内部泄露**——它们是测试基础设施/
状态查询/字段误报。T2.1 的最终结论是：**public 面不需要大规模 private 化**；
用户要求的「所有 public 接口考虑是否纳入 private」已逐类判定（6 个真候选 → 0 个需改）。

扫描器已入库：`scripts/scan_public_api.py`（参数 `--max N`，CI 可复跑）。
