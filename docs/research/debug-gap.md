# debug 模块九阶段差距矩阵（阶段②）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 /UserData/CodexWorkSpace/Go2cpp，分支 feat/isolated，基线 c630024。
> 证据口径：file:line 或命令输出；「缺」= 无实现/无数据，不是「未验证」。

## 1. 现状证据（盘点）

| 项 | 现状 | 证据 |
|---|---|---|
| 公开头 | 14 个：breakpoints/cli/config/dump/event_ring/events/fiber/resources/scheduler/server/signal_dump/sync/diagnostic_agent/diagnostic_protocol | include/go2cpp/debug/ |
| 实现 | 4 个 TU 共 11455 行：debug_dump.cpp 3022、debug_event_ring.cpp 2416、debug_server.cpp 2299、diagnostic_agent.cpp 3718 | wc -l src/debug/*.cpp |
| 资源表 | shared_mutex 读写；ResourceInfo 含 id/kind/address/name/created/destroyed/alive；墓碑保留 | debug_event_ring.cpp:1574-1913 |
| 资源类别 | ResourceKind 12 类（kUnknown..kIoManager），18 类口径未定义 | debug_resources.hpp:82-96 |
| 测试 | tests/debug 30 个文件；ctest 已注册 debug_* + platform_test + e2e | cmake/Go2CppTests.cmake:115-270,462-470 |
| 编译开关 | GO2CPP_DEBUG_DUMP / GO2CPP_REPLAY 派生 GO2CPP_DEBUG_RESOURCES；Release 默认 OFF | debug_resources.hpp:64-79；.build-p204/CMakeCache.txt |
| 文档 | docs/reports/t3/module/debug.md 已有 10 节 + API 覆盖矩阵 | 报告 §1-§10 |

## 2. 九阶段差距矩阵

| 阶段 | 标准 | 现状 | 差距 | 优先级 | 本轮 |
|---|---|---|---|---|---|
| ①调研 | ≤80 行，3 个上游 file:function + URL + 抄/不抄 | docs/research/debug-industry.md 68 行（a402ead） | 无 | - | 完成 |
| ②差距 | ≤100 行矩阵，逐项证据 | 本文件 | 无 | - | 完成 |
| ③滚动 | 二次滚动复核误判/新增 | 未开始 | 缺 | P0 | 本轮 |
| ④开发 | 1 项 1 commit，架构优先 | owner 检查/泄漏扫描/无锁读均缺 | 缺 3 项 | P0 | 本轮 2-3 项 |
| ⑤三件套① | 架构 4 + objdump/L1-L6 + ≥2 库×5 维 + ≤1.1× | 仅 tests/bench_debug_overhead.cpp 存在，无数据 | 缺数据/对照/指令数 | P0 | 部分 |
| ⑥自查 | 缺陷/安全/API 自查表 | 报告 §10 有安全 6 项（旧） | 缺本轮自查 | P1 | 部分 |
| ⑦三件套② | 24h 稳定性 + 回归 + 覆盖率 | 无 24h 跑 | 缺 | P2 | 不做 |
| ⑧验证 | ctest 可复跑 + 数字 | 无本轮全绿记录 | 缺 | P0 | 本轮 |
| ⑨报告 | 8 节 + example + bench | debug.md 有旧数据 | 缺本轮节 | P0 | 本轮 |

## 3. 缺 6.5 项（用户口径）逐项

| # | 缺口 | 现状 | 影响 | 本轮落点 |
|---|---|---|---|---|
| 1 | owner 检查（含零开销路径） | 只有事件字段 owner_id，资源表无 owner_gid/owner_seq | 无法回答「谁持有这把锁/这个 channel」 | 新增 API + 编译期开关 |
| 2 | 泄漏检测批量扫描 | 无 ScanLeakedResources；只有 SnapshotResources 全量拷贝 | 长跑后无法批量定位未注销资源 | 新增批量扫描 API |
| 3 | 资源表无锁读 | 读路径 shared_lock（Lookup/Find/Snapshot 全部加锁） | 高并发读有锁竞争 | 评估后本轮做「无分配读」；真无锁读降级 P1 |
| 4 | bench/debug 基准 | bench/debug 目录不存在；bench_debug_overhead.cpp 在 tests/ | 无 L1-L6 数据 | 新建 bench/debug + 驱动 |
| 5 | ≥2 库×5 维对照 | 无 ASan/LSan 对照 | overhead 无参照 | 本轮做 ASan/LSan 编译 flags 对照 |
| 6 | 报告/矩阵 debug 行 | 旧报告无本轮数据 | 验收缺证据 | 收尾更新 |
| 6.5 | L5 混合场景（半个） | test_resource_history_stress.cpp 有并发压力，无刻度 | 多线程注册/释放/泄漏无量化 | 本轮 L5 场景补齐 |

## 4. 本轮范围与顺序

1. owner 检查：GO2CPP_DEBUG_OWNER_CHECK 开关（默认 0，Release 编译期关闭）；
2. 泄漏批量扫描：ScanLeakedResources(out, max_entries)，一次 shared_lock；
3. bench/debug：L1 注册 1e6、L2 查找 1e6、L3 10 万固定种子、L4 3 场景、L5 多线程混合、L6 变异；
4. objdump：资源注册/owner 检查指令数（ON vs OFF）；
5. 对照：-fsanitize=address（ASan）与 LSan 的注册/扫描耗时 5 维。

## 5. 验收口径

- checks 全过、failures=0（ctest -R "debug|resource_history"）；
- owner OFF 时宏零符号：objdump 中 owner 检查符号不存在 / 调用点无 call；
- L1 1e6 注册 ≤ 1.1× 基线；ASan 对照给出比值与结论（debug 应显著低）；
- 每项 1 commit，报告只改 debug 行。
