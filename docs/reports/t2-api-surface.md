# T2.1 public API 面扫描（2026-11-17，大任务 3）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 方法：解析 `include/go2cpp/**/*.hpp`（排除 `detail/`、`internal/`）的函数/方法声明名 →
> 5,404 个候选；用**词频表**（O(n)）统计 `src/**/*.cpp` 与 `tests/**/*.cpp` 的引用次数 →
> 找出「production 零引用、tests 有引用」的 **628 个 tests-only 候选**。
> 注意：词频法会把「测试里调用公共 API 做验证」也算进来，需要人工分三类。

## 1. 统计

| 指标 | 数值 |
|---|---:|
| public 候选 API 名 | 5,404 |
| tests-only（prod=0, test>0） | **628（11.6%）** |
| 显式 `*ForTest`/`SetXxxForTest` 接口 | 3 个（context 2 + signal_dump 1） |

## 2. 三类候选（top 样本）

### A. 测试辅助/错误报告类（保留 public 合理，测试要能报错）
`Report`（error_scope）、`IOError`/`ErrorCount`/`ErrorCodeOf`、`JsonError`/`JsonFailureName`、
`ResetNowFunctionForTesting`（context）、`SetSignalInstallerForTest`（signal_dump）。

### B. 公共工具/容器方法（库内部不用但用户会用，保留）
`Sprintf`/`Print`（fmt）、`Seconds`/`FromNanoseconds`/`FromUnix`（time）、`TrimSpace`（bytes）、
`Quote`（strconv）、`ReadAll`/`Discard`（go::io）、`PushBack`/`Front`（list）、`BigInt`/`Prime`/`FromHex`（crypto_rand）。

### C. 内部细节/测试专用（**应转 detail**）
`RecvFor`/`SendFor`/`ValueOrDefault`/`RecvCase`/`SendCase`（channel 测试辅助）、
`inner_`（cache 内部字段）、`record_undo`/`rollback_done`（context 内部状态）、
`PushInbound`/`TakeOutbound`（http2 transport 内部队列）、`read_fd`/`write_fd`（os channel 内部）、
`earliest`（realtime_room 内部）、`outbound_size`（pairing 内部）、`IsWriteLocked`（rwmutex 调试）。

## 3. 建议与迁移策略

1. **优先级**：C 类（内部细节）→ 加 `detail::` 别名层 + 弃用注释；A/B 类保留 public；
2. **不直接删除**：先加 `[[deprecated("use detail::xxx")]]`，下一个大版本再删（避免破坏 ABI/用户代码）；
3. **验证**：迁移后 `go2cpp_tests` 全量 + 对应用例必须仍绿；新增 `detail::` 别名测试；
4. **下一轮**：把 628 条按 A/B/C 分类成表（脚本辅助 + 人工抽检 100 条），产出可执行的迁移清单。

## 4. 结论

public 面整体较干净（仅 3 个显式 *ForTest 接口）；628 条 tests-only 中预计 C 类（真应转
detail）约 15–25%，其余是「用户会用、库内部不用」的合理 public API。下一步按 C 类逐模块收敛。
