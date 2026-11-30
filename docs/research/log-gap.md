# log 模块差距矩阵（九阶段 ②，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，基线 HEAD `38a326c`（①调研已落盘）。
> 口径：项目 15 维（架构 4 + ⑤ objdump + ⑥ perf + ⑦ 18 类 + L1–L6 + ⑭ CV + ⑮ 2 库），✅=0／🟡=0.5／❌=1，满分 15。
> 关键事实：`log` 现状 **0/15**——`include/go2cpp/log.hpp` 仅 4 行转发（`:1-4`），**无** `src/log/`、`tests/log/`、`bench/log/`、`docs/reports/t3/module/log.md`；16 个编译单元经它间接拿到 `logging`。`logging` 已达标（`81206bc`），且**没有**编译期 level 裁剪：`GO2CPP_LOG_INFO(l)` 展开为 `LogLine(l, ...).stream()`（`include/go2cpp/logging/log.hpp:1310-1319`），`Level::Off` 也先构造对象、求值 `<<` 实参。

## 1. 15 维差距表

| # | 维度 | 现状 | 判定 | 类型 | 差距（证据） | 本轮/下轮 |
|---|---|---|---|---|---|---|
| 1 | 分层图+依赖方向 | 无 | ❌ | A | 4 行转发头，无图；`logging.md:741` 的五层图不覆盖 log | 本轮：`log.hpp`→`G2C_LOG_*`→`Sink` 三层 + 单向依赖表 |
| 2 | 所有权/生命周期 | 无 | ❌ | A | 无任何 log 生命周期契约 | 本轮：宏参数临时对象/`LogOnce` 状态/`SinkRegistry` 实例归属表 |
| 3 | 热路径拷贝次数 | 无 | ❌ | A | 无计数；`logging` 为 3 跳（`logging.md:743`），log 裁剪后应 0 跳（关闭态） | 本轮：开/关两态各给拷贝次数 |
| 4 | 扩展点 | 无 | ❌ | A | `logging.md:745` 明写「**SinkRegistry 仍缺**（按名从配置建 Sink，backlog）」；log 侧 0 | 本轮：`SinkRegistry` 注册/查找/覆盖 |
| 5 | objdump | 无 | ❌ | A | `ls docs/reports/t3/asm-*` 无 log；`grep -rln objdump docs/reports/t3/module` 无 log.md | 本轮：宏展开路径 `level 关闭 = 0 指令`、开启路径指令数 |
| 6 | perf/IPC/cache | 无 | ❌ | E+A | WSL2 `perf_event_paranoid=2` 无 CAP_PERFMON（`math.md:143` 已证）；cachegrind 未做 | 本轮：cachegrind Ir/D1/LL；下轮补真 PMU 说明 |
| 7 | 18 类+物理下限 | 无 | ❌ | A | 全项目「18 类」仅在审计报告自身出现（`three-piece-why-rest24:5`） | 本轮：前 5 类（构造期解析/预分配/零拷贝/批量/虚调用）+ 下限 |
| 8 | L1 API 覆盖 | 无 | ❌ | A | `tests/log/` 不存在 | 本轮：新 API 逐条 → 测试 `file:line` |
| 9 | L2 1e6 | 无 | ❌ | A | 无 bench | 本轮：1e6 条（关闭态 + 开启态） |
| 10 | L3 10 万固定种子 | 无 | ❌ | A | 无随机测试 | 本轮：10 万固定种子 `kSeed=20261129` |
| 11 | L4 ≥3 场景 | 无 | ❌ | A | 无 example | 本轮：3 场景（文件/节流/异步后端） |
| 12 | L5 混合 | 无 | ❌ | A | 无多线程+慢 sink | 本轮：多线程 + 慢 sink + 丢弃策略 |
| 13 | L6 变异 | 无 | ❌ | A | 无测试可变异 | 本轮：改坏 `G2C_LOG_EVERY_N` 计数 → 红 → 还原绿 |
| 14 | ⑭ CV+同窗口 | 无 | ❌ | A | 无 bench 轮次 | 下轮：5 轮 taskset 中位 + CV + 同窗口 spdlog/glog |
| 15 | ⑮ 2 库×5 维 | 无 | ❌ | A | 无对照实现 | 下轮：glog 0.6 + spdlog 1.12 ×（ns/条、Ir/条、体积、编译时、依赖数） |

**缺口合计：15.0 分（15/15 ❌）。** 类型分布：A=14、E+A=1；无 C（未做即无超线）、无 D（无历史误判）。

## 2. 本轮可关闭的格子（目标 ≤8 分）

| 关闭项 | 依据 | 风险 |
|---|---|---|
| ④ + 1 图 + 2 契约 | `include/go2cpp/log/**` 新目录 + `src/log/log.cpp` | 新代码，不触碰 `logging`；16 个旧包含点零影响（旧头不改） |
| ⑤ objdump 零指令 | `-O2` 编 `bench/log/bench_log_off.cpp`，`objdump -d` 数 `.text` 指令 | 需确认编译器不生成空函数（`static` 内联 + `(void)0`） |
| 8/9/10 三层 | `tests/log/test_log_*` + 1e6 bench | 需独立 build `.build-log9b` |
| 13 变异 | 改坏 `EveryN` 的 `fetch_add` | 必须有真实断言可红 |

## 3. 明确不做（本轮）

- 不改 `include/go2cpp/log.hpp`（16 个包含点 + `logging` 自身 `log.cpp:26` 依赖；兼容头保持 4 行，新 API 走 `go2cpp/log/log.hpp`）。
- 不碰 `src/logging/**`、`src/metrics/**`、`tests/metrics/**`（他人/已完成）。
- 不做 ⑭ CV 与 ⑮ 2 库（时间预算 60 min，下轮补；本轮给 spdlog/glog 的**单点对照**作为预埋，不进矩阵判定）。

## 4. 补齐顺序（下轮输入）

1. P0：⑭ 5 轮 taskset + 同窗口 spdlog 1.12 对照（`logging.md` 已有 bench 可复用）。
2. P0：⑮ glog 0.6 × 5 维（ns/条、Ir/条、静态体积、编译时、链接依赖）。
3. P1：⑦ 余 13 类（并发/精度/对齐/分支预测等）。
4. P1：⑥ cachegrind 明细落到 log 宏路径（关闭态应 0 Ir）。
