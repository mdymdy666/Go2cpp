# container 二次滚动（九阶段 · 阶段 3）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，基线 `4cdd008`，2026-11-29。
> 依据：`docs/research/container-industry.md`（工业实现）、`docs/research/container-gap.md`（15 项差距 + 4 结构性缺口）、`docs/reports/t3/module/container.md`（首轮：只做测试侧补测，**代码 0 改动**）。
> 二次滚动的定义：首轮把「验证缺口」补成了测试，本轮改为**架构级重做**——先补代码层能力（新容器），再用新容器作为 ⑤ 三件套的证据载体；旧容器（heap/list/ring/KInline）保持语义不变，只加测试与证据。

## 1. 为什么必须二次滚动（首轮的三处失效）

1. **首轮 §8 自述「实现侧不达标（记录不修）」**：D1 `Map` 拷贝 UAF、D2 `Ring::Unlink` 取模——只记录不修，等于把 P1 留给下一轮；本轮不混入（避免失焦），但架构文档必须写出「D1/D2 的失效面」。
2. **没有可承载 ⑤ 的代码**：objdump/指令数/2 库×5 维都需要「热路径清晰、能独立编译」的容器；KInline 系列模板过重、热路径被 9 个容器共享，objdump 数不干净。
3. **⑭ CV 超线不是「测量噪声」而是设计问题**：list 17.45%、ring 37.70% 的根因是「单轮 1M 太短 + 无同窗口 A/B」；二次滚动要求 bench 5 轮 + `taskset` + 交替对照，把测量方法本身作为交付物。

## 2. 滚动决策：3 个架构项（按 ROI 排序）

| 序 | 项 | 目标 | 关键设计（与工业实现对齐） | 验收阈值 | 风险/回滚 |
|---|---|---|---|---|---|
| 1 | **`flat_map` 开放寻址** | 写多读多场景 O(1) 摊还；迭代器零开销 | 16-slot group + ctrl 字节（absl `Group`）；H2=hash 高 7 位；`probe(i)=i(i+1)/2`（absl）；load ≤ 0.8；哨兵组免边界（absl）；迭代器=ctrl+slot 双指针 | 1e6 insert+find 中位 ≤ std::unordered_map 的 **1.1×**；find 单次 ≤ 60 ns；迭代器 `sizeof=16` 且 trivially_copyable | 新文件、零调用方；出问题 `git revert` 单 commit 即可 |
| 2 | **`small_vector<T,N>` SSO** | 小规模零堆分配；溢出只 move | union 语义（folly）：inline 区 + 溢出指针；`capacity()` 双态；`reserve` 只增；`shrink_to_fit` 回迁 | N=8 时 `sizeof ≤ 64`；push 1e6 ≤ std::vector **1.1×**；N 内 **0 次堆分配**（计数 allocator 验证） | 新文件、零调用方 |
| 3 | **迭代器零开销** | 证明而非声称 | `static_assert(std::is_trivially_copyable_v<iterator>)`；`sizeof(iterator)==2*sizeof(void*)`；bench 迭代 1e6 与裸指针循环比值 ≤ 1.05× | 编译期断言 + bench 比值 | 附在前两项内，不单独 commit（避免 3 个 commit 交叉同文件） |

## 3. 本轮 ⑤ 证据计划（新容器承载）

| 证据 | 载体 | 方法 | 落盘 |
|---|---|---|---|
| 架构 4 项 | `docs/research/container-arch.md` | 4 层图 + 所有权表（10 容器）+ 拷贝计数 + 扩展点实测 | 本轮 commit |
| 架构自检 6 项 | 同上 §5 | 层数/自包含/零依赖/改动点/零分配/迭代器 6 条逐条判定 | 同上 |
| objdump | `bench/container/asm_flat_map.cpp` | `noinline` 薄封装 + `objdump -d` 数 insert/find 指令 | 本轮 |
| L1/L2 | ctest `go2cpp_container_test` + bench 1e6 | checks / ns/op / 中位 / CV | 本轮 |
| 18 类前 5 | `container-arch.md` §6 | 顺序/关联/哈希/适配器/内联 5 类 × 本实现/工业对照/物理下限 | 本轮 |
| 2 库×5 维 | `bench/container/bench_compare.cpp` | boost::unordered_flat_map（absl 同代）+ boost::container::flat_map（排序 vector）+ std 兜底；5 维=insert/find/erase/iterate/混合 | 本轮 |
| L3/L4/L5/L6 | `test_scenarios.cpp`/`test_stress.cpp` | 10 万步 seed 对拍 / 3 场景 / 扩容+迭代删+并发读 / 2 处变异 | 本轮 |

## 4. 时间盒与落盘节奏（≤60 分钟，每 15 分钟 1 commit）

- 17:54 开工 → 17:59 ①调研 commit（`18984b9`）→ 18:02 ②差距 commit（`2912796`）→ 18:06 ③本文件 → **18:20 前 flat_map + 测试 commit** → 18:30 前 small_vector + 迭代器 commit → 18:40 前 bench/objdump/变异 → 18:50 报告 + 矩阵 → 18:54 收尾。
- 若 flat_map 编译卡住 >10 分钟：降级为「小规模正确性优先，bench 用 10 万」，不放弃 commit。

## 5. 不做的项（与 gap 矩阵一致）

- 不改 `cmake/Go2CppTests.cmake`（共享文件未授权）→ 新用例挂到已注册的 `test_scenarios.cpp`/`test_stress.cpp`，bench 独立脚本编译。
- 不修 D1/D2 历史缺陷（另批）；不引第三方依赖进头文件（boost 仅 bench 侧）。
- 不追 18 类全量（本轮前 5 类，剩余记入后续迭代）。
