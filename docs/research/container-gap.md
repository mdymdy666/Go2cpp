# container 模块差距矩阵（九阶段 · 阶段 2）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，基线 `4cdd008`，2026-11-29。
> 输入：`docs/reports/t3/three-piece-why-rest24-2026-11-29.md`（container 行：缺口 **7.5/10**，未达标 `1❌2🟡3🟡5🟡6❌7❌11🟡13❌14🟡15❌`）、`docs/reports/t3/module/container.md`（247 行）、`docs/modules/container.md`、`include/go2cpp/container/**`、`tests/container/**`（实读）。
> 口径：✅=0 / 🟡=0.5 / ❌=1；按 15 项重算 = **5❌+4🟡 = 7.0**，与审计 7.5 的 0.5 差记在 ⑩（矩阵判 ✅ 但报告未给 10 万随机「固定种子」细节，本轮补齐后消除）。类型 A=完全没做、B=证据不足、C=做了不合格、D=口径偏差、E=环境限制。

## 1. 逐项差距（15 项）

| # | 项 | 现状证据（file:line / 报告行） | 判定 | 类型 | 本轮动作 | 验收证据 |
|---|---|---|---|---|---|---|
| 1 | 分层图 | `docs/modules/container.md` 全文是 API/默认值/用法；无「层→依赖方向」图；`container.hpp:1-48` 只做转发 | ❌ | A | 新增 `docs/research/container-arch.md`：4 层图 + 依赖方向表 | 图 + 方向表 + `file:line` |
| 2 | 所有权 | `container.md` §6 只审「生命周期」（D1 Map 拷贝 UAF），无所有权/借用表 | 🟡 | D | 同上文档 §2：逐容器所有权/借用契约表 | 表内 10 容器 × 归属/可拷贝/失效点 |
| 3 | 拷贝次数 | `container.md` 全文「拷贝」仅 §1/§6 缺陷描述，无热路径计数 | 🟡 | B | 同上 §3：insert/find/erase/迭代的拷贝计数 + 迁移次数 | 计数表 + 零拷贝论证 |
| 4 | 扩展点 | `container.md:61-71` §3 扩展性：新增容器 = 1 头 + 1 include；**实测 2 处**（`container.hpp` 转发 + cmake 注册） | ✅ | — | 保持；新增 flat_map/small_vector 各 2 处，记录 | 变更行数 |
| 5 | objdump | 无 `asm-container.md`；`container.md:365` 不存在（报告仅 247 行），全仓 24 份 asm 均为 2026-11-07 | 🟡 | A/D | 本轮对 bench 二进制 `objdump -d` 数 insert/find 指令 | 指令数（前/后或裸函数） |
| 6 | perf/IPC | `container.md:79`「未跑 perf stat，WSL2 无 perf_event_open」；无 cachegrind | ❌ | E | cachegrind 兜底（若 `valgrind` 可用）或 `objdump`+计时替代 | Ir/D1/LL 或写明不可用 |
| 7 | 18 类 | 全项目「18 类」0 命中（three-piece §1-2） | ❌ | A | 本轮至少建前 5 类：顺序/关联/哈希/适配器/内联容器 | 5 类对照表 + 物理下限 |
| 8 | L1 | `container.md:8` 主测试 42 段全过；`go2cpp_kinline_test` 另算 | ✅ | — | 跑 ctest 记录 checks | checks/failures |
| 9 | L2 1e6 | `container.md:74` heap 1M push+pop 78.77 ms；list/ring 1M | ✅ | — | 新 flat_map/small_vector 1e6 insert/find | ns/op + 中位/CV |
| 10 | L3 10 万 | `test_random.cpp:458` 10 万次 seed `20261127` List 对拍 + 5 万 Heap；报告未逐条 | ✅(未核) | B | 新增 flat_map 10 万步 seed 对拍 std::unordered_map | failures=0 |
| 11 | L4 场景 | `container.md:236` B3 3 场景（调度/队列/环）；主测试另 6 场景 | 🟡 | B | 新增 3 真实场景：KV 缓存 / 去重统计 / 词频 top-k | 场景 × 断言 |
| 12 | L5 混合 | `test_random.cpp:567` 4 线程 List 增删 + 10 万慢遍历 + Clear | ✅ | — | 新增 flat_map 混合：扩容 + 迭代中删 + 并发读 | 无崩溃/无泄漏/值正确 |
| 13 | L6 变异 | `container.md:231` 自述未做；但 `:240` B3 有 `ring.hpp:238` 变异红/绿（历史） | ❌ | D/A | 本轮真变异：flat_map probe/erase 各 1 处 → 红 → 还原绿 | 红输出 + 还原绿 |
| 14 | CV+同窗口 | `container.md:74` list CV **17.45%**、ring Next **37.70%** 超线；无同窗口 A/B | 🟡 | C | 新 bench 5 轮 taskset + 同窗口 std/boost 交替 | 中位/CV/比值 |
| 15 | 2 库×5 维 | 全文 folly/absl/boost 关键词 0；`tests/container` 无 bench | ❌ | A | 本机 boost 两实现（`unordered_flat_map`/`container::flat_map`）+ std，5 维 | 2 库 × 5 维表 + ≤1.1× |

## 2. 结构性缺口（代码层，非报告层）

| 缺口 | 证据 | 影响 | 本轮决策 |
|---|---|---|---|
| 无开放寻址哈希容器 | `grep -rn flat_map include` = 0 | 写多读多场景只有 KInline（链式桶）与 `consistent_hash`（分片），无 Robin Hood/SwissTable 级实现 | **新增 `flat_map.hpp`**（SwissTable 简化版） |
| 无 SSO 序列容器 | `k_inline_vector.hpp` 是 Go 风格 `KInlineVector`，无 `small_vector<T,N>` std 风格 API | 小规模高频 vector 场景仍堆分配 | **新增 `small_vector.hpp`** |
| 迭代器非零开销 | `k_inline_*.hpp` 迭代器带容器指针 + 下标（可接受），但无编译期证明 | 无法证明「迭代器 = 裸指针」 | 新容器迭代器 `static_assert` + 指针别名验证 |
| 无独立 bench 目标 | `ls bench/container` 不存在；`go2cpp_kinline_bench` 源文件缺失 | ⑨⑭⑮ 无数据源 | 新建 `bench/container/` 独立编译脚本（不改共享 cmake） |

## 3. 本轮范围与不做项

**做**（阶段 4 一项一 commit）：flat_map（开放寻址 + ctrl/H2/group + 迭代器双指针）、small_vector（union SSO + move 迁移）、迭代器零开销（static_assert + bench 验证）、bench/objdump/变异/报告/矩阵。
**不做**（理由）：① 改 `cmake/Go2CppTests.cmake` 注册新测试目标——共享文件，未授权；改用已注册的 `test_scenarios.cpp`/`test_stress.cpp` + `container_test_main.cpp` 挂载新用例。② 修 D1/D2 历史缺陷——`src/container` 可写但属另一缺陷批次，本轮不混入（避免 1 项 1 commit 失焦），在报告 §1 保留 P1。③ `perf stat`——WSL2 无权限（E 类），用 objdump + cachegrind/计时替代。④ 18 类全量——本轮前 5 类，其余记入后续。
