# D 阶段批次 4 汇总（encoding / error / frame / hash / json / math）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 日期：2026-11-27。真树 `/UserData/CodexWorkSpace/Go2cpp`（非 E: 旧副本），`feat/isolated` @ `9b78edb`。
> 产物：18 份审查报告（`audit-<module>-r{1,2,3}.md`，各 ≤40 行）+ 本汇总。代码/测试**零改动**，未提交。
> 方法：r1 缺陷猎手（逐文件抽样 + cppcheck 全模块）→ r2 标准对照（`docs/reports/t3/module/<m>.md` 8 节 + 安全 6 项）→ r3 对抗性（造反例、复核「已修」）。
> **限制（如实）**：delegation depth=0，18 份为同一 agent 三种方法，非 3 个独立 agent；未做 ASan/UBSan；未改代码故无变异。

## 收敛表（每轮 P1 数）

| 模块 | r1 | r2 | r3 | 判定 |
|---|---:|---:|---:|---|
| encoding | 0 | 0 | 0 | ✅ 收敛（P2×2、P3×5；D1 实际已修） |
| error | 0 | 0 | 0 | ✅ 收敛（P2×1、P3×2；两条历史 P1 已修） |
| frame | 0 | 0 | 0 | ✅ 收敛（P2×3、P3×4；F-2 仍在） |
| hash | 0 | 0 | 0 | ✅ 收敛（P2×0/1 待证、P3×4） |
| json | 0 | 0 | 0 | ⚠️ **有条件收敛**（恢复模式 P2 状态三方矛盾） |
| math | 0 | 0 | 0 | ✅ 收敛（P2×2 仅性能、P3×5；报告行号失效） |

## 关键发现（带 file:line）

1. **encoding D1（历史 P1）已修**：`src/encoding/csv.cpp:251/283/303` 全部使用 `m_comma`，仅 writer 默认 `:337` 写 `','`；`module/encoding.md §1/§8` 仍称「P1 未修」→ 报告过期。仍存：孤立 `\r`（`:296-305`，P2）、base64 填充后错误偏移 `CorruptAt(2)`（`base64.cpp:278-283`，P2）。
2. **error 两条历史 P1 均真修复**：`error.hpp:792-795` 泄漏式单例（C-01）、`:993-1026` 迭代深 Join（C-02，commit `4c17691`，1M 层 6.23 ms）；`code.hpp:254-258/192-196` 已加 Win32/Winsock 范围校验（C-04）。残留 `error.hpp:922-928` 截断后递归（P2）。运行时：`error_p1_regression_test` 10,493 checks、atexit/global-dtor 探针均 OK。
3. **frame F-2 仍可逃逸**：`frame_codec.cpp:153-158/209-216` 只捕 `bad_alloc`；`out->resize()` 超 `max_size()` 抛 `length_error` 直接穿透（P2）。F-1 半包延迟（`:321-333`）、F-5 死桥接（`error_bridge.hpp:1-174`）维持。
4. **hash 两条 P2 已修**：`hash.hpp:284-291` `CheckSumBuffer` 运行期抛 `SumBufferTooSmall`（替代 assert）；CRC 临时表由既有二进制自检 `P2 guards` 覆盖。`all checks passed`，md5 923 / sha1 2560 MiB/s，`hw-vs-table 1e7 OK`；`Finish` 非幂等为 P3（`sha256.cpp:552-563`）。
5. **json 恢复模式无法判定**：`parser.hpp:170-181` 的 `IsRecoverableFailure` 含 `kTrailingComma`，但 `try_recover` 要求 `recovery.active`（`:1779-1786`）；`module/json.md §8.1` 仍列 D1/D2 为 P2，§8.5 处置表**未列**，任务书却称「已修」→ 三方矛盾。默认路径 20/20 二进制通过；`kCollect/kSkipValue` 无用例。
6. **math 报告行号失效（新发现）**：报告称 `math.cpp` 223 行，HEAD 实测 **111 行**、`rand.cpp` 427 vs 456、头 756 vs 1,050；§1.1 `math.cpp:131-146`、§1.2 `:183-219` **不可达**。`Int31n` 拒绝采样无死循环（`rand.cpp:234-251`）；3 个测试二进制全绿。

## 报告与代码矛盾

| 模块 | 矛盾 | 判定 |
|---|---|---|
| encoding | §1/§8 称 D1 P1 未修，`csv.cpp:251/283/303` 已修 | 报告过期 |
| error | §1/§6/§8 称 C-01/C-02/C-04 未修，代码+测试已修 | 3 条状态过期 |
| frame | §8/§10 一致；§11 的 2,046,242 checks 与本轮 117,792 规模口径未标注 | 文档可读性 P3 |
| hash | §1 #1/#2 称 P2 未修，`hash.hpp:284` 与二进制自检已闭环 | 报告过期 |
| json | 任务书「已修」vs §8.1 P2 vs §8.5 未列 | 三方矛盾（未判定） |
| math | §1/§1.2 行号超出文件实际行数 | 基线失效 |

## 动态证据（本轮新跑）

- encoding：`go2cpp_encoding_test` → `all checks passed`（hex 202.30 MiB/s，stress 173,015,130 B）。
- frame：`117,792 checks / 0 failures`（4.08 Mframes/s）+ extra `395/0`。
- error：9 个二进制全绿（68,799 / 10,493 / 39 / 40 / 26 / 11 / 68 / 58 checks）。
- json：20 个 `go2cpp_json_test_*` 全过（pass=20 fail=0）。
- math：math/rand/distributed_random 三二进制 `failures=0`。
- hash：`.build-p204/go2cpp_hash_test` → `all checks passed`（构建对应 HEAD 未证）。
- cppcheck 六模块：仅 json `document.hpp`/`k_inline_vector.hpp` 告警，逐条判为误报（trivially copyable / 内联槽未构造）或 P3。

## 未做 / 风险

- 未跑 ASan/UBSan/TSan；frame F-2、json 恢复模式、math MinGW 均缺动态证据。
- 未做变异（只读约束，无源码改动）；hash 测试二进制未重编，HEAD 对应性未证。
- 未逐 API 重放 6 份 §5 覆盖矩阵；未复核 frame `error_bridge` 死代码 grep、json `row_view` throw、math P3 #5/#6/#7 处置。
- D-1「3 个独立 agent」由父 agent 另派复核。

## 下一步（一个具体动作）

父 agent 派**可写** agent：① 给 `frame_codec.cpp` 两个 `catch` 补 `std::length_error`（F-2，最小改动）；② 用 `ParserConfig{.error_policy=kCollect}` 跑 `{"a":[1,],"b":2}`，判定 json D1/D2 是否已修并把结论写回 `module/json.md §8.5`。
