# math 差距矩阵（阶段②，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp` @ `37ed83a`（feat/isolated），**不是** `E:\CodexWorkspace\Go2Cpp`。
> 基线：`three-piece-why-rest24-2026-11-29.md:72`（math 7.5/10，`1❌2🟡3❌4🟡5🟡6❌7❌10🟡12🟡15❌`）。
> 读法：只读 `src/math/**`、`include/go2cpp/math/**`、`tests/math/**`、`module/math.md`；行号为当前 HEAD，
> 判定口径同 `three-piece-audit-2026-11-29.md §1`。

## 1. 逐维矩阵（15 维）

| # | 维度 | 判定 | 证据（file:line / 命令+数字） | 根因 | 本轮动作 |
|---|---|---|---|---|---|
| ① | 分层图+依赖方向 | ❌ | 无 math 分层图/依赖表；`math.hpp:69-73` 只有「纯计算适配层、零依赖」一句；`module/math.md` 无图 | A：从未画 | ⑤ 补 4 层图（业务→inline 转发→libm/fdlibm→硬件；rand 旁支） |
| ② | 所有权/生命周期 | 🟡 | 无堆对象；唯一状态是 rand 全局单例（`src/math/rand.cpp:92-112` 泄漏式）与 `InfConstant`（`math.hpp:200-216`）；无所有权表 | D：把生命周期当所有权 | ⑤ 补 6 行表（谁拥有/借用/何时失效） |
| ③ | 热路径拷贝次数 | ❌ | 标量调用 0 次堆分配/0 次拷贝，但从未量化；`MaxArray` 新增指针借用边界需写明 | A：从未量化 | ③ 给「0 分配 + 指针借用」论证 |
| ④ | 扩展点计数 | 🟡 | 换 libm 后端改 27 处（26 个 inline 转发 `math.hpp:584-631` + `cmake/Go2CppModules.cmake:330-333` 链接 1 处）；本轮批量后端加 2 处（dispatch+回退） | B：无「改几处」账 | ④ 给出向量/标量后端计数 |
| ⑤ | objdump 指令数 | 🟡 | 无 `asm-math` 归档；`module/math.md:105-144` 只有 Mops/s 与 callgrind 叙述，无 objdump | D：旧口径替代 | ⑤ objdump Max/Min/Sqrt 三路径 |
| ⑥ | perf/IPC/cachegrind | ❌ | `perf_event_paranoid=2`、无 CAP_PERFMON（`module/math.md:143/299` 已实测）；无 cachegrind 兜底 | E：无权限 | 本轮若 valgrind 可用则补 sqrt 路径 Ir；否则记 E |
| ⑦ | 18 类对照+物理下限 | ❌ | 全仓「18 类」0 命中；报告 §7/§9 无对照表 | A：从未做 | ⑤ 前 5 类（Sqrt/Exp/Log/Pow/Max-Min）+ 物理下限 |
| ⑧ | L1 测试量 | ✅ | `go2cpp_math_test` failures=0；1e7 次 sqrt/exp/log（`module/math.md:302-306`） | — | 本轮复跑记录 |
| ⑨ | L2 1e6 | ✅ | 同上 1e7 > 1e6；rand 1e6 级 | — | 复跑 |
| ⑩ | L3 10 万固定种子 | 🟡 | 1e5 随机位模式在 `tests/math/test_math_b4.cpp`，但**未注册** CMake（`cmake/Go2CppCoreTests.cmake:97` 只注册 `test_math.cpp`）；CI 内固定种子 42 序列（first=359） | B：规模/注册不足 | ④ 把 1e5 位模式对拍并入 `test_math.cpp`（若预算） |
| ⑪ | L4 ≥3 场景 | ✅ | 8 场景 + 蒙特卡洛 π + 序列复现（`module/math.md:308-310`） | — | — |
| ⑫ | L5 混合 | 🟡 | 8 线程 rand 混合只在未注册的 `test_math_b4.cpp`；math 主体无并发混合 | B：未进 CI | 时间不足则本轮不做并写明 |
| ⑬ | L6 变异 | ✅ | `Modf(±Inf)` 小数改 0 → mismatches=12737 红 → 还原绿（`module/math.md:310`） | — | ④ 变异 MaxArray 内核 |
| ⑭ | 5 轮 CV+同窗口 | ✅ | 5 轮 CV 0.3–2.8%（`module/math.md §4.1`；本轮 bench2 CV 0.1–2.7%） | — | 本轮 5 轮同窗口复测 |
| ⑮ | ≥2 库×5 维 | ❌ | 只有系统 libm 单库（ref=fmax/fmin/sqrt/exp/log） | A：第二库从未引入 | ⑤ Go 1.27.1 `math` 对照 5 函数 |

## 2. 缺口聚类（A/B/C/D/E）

| 类型 | 维度 | 数量 | 本轮可消 |
|---|---|---|---|
| A 完全没做 | ①③⑦⑮ | 4 | ⑤ 全补（⑮ 用 Go math 作第二库） |
| B 证据不足 | ④⑤⑩⑫ | 4 | ④⑤ 本轮补；⑩ 若并入测试则消；⑫ 记录 |
| D 口径偏差 | ②④ | 2 | ⑤ 补表与计数后消 |
| E 环境 | ⑥ | 1 | 无 PMU；cachegrind 兜底（若 valgrind 可用） |

## 3. Sqrt 1.01× 专项判定（本轮复测）

- 当前 HEAD 实测（`.build-math9`，`taskset -c 2`，400 万次/轮×7 轮取中位）：
  **Sqrt ours=2.124 ns/op（CV 0.5%）vs libm ref=2.125 ns/op（CV 2.7%）→ ratio=1.00×**；
  历史 1.01× 在轮间噪声内。
- 阈值 **≤1.1×：达标**（余量 10%）。严格 **≤1.0×：1.00× 已等于下限**。
- 算法侧无空间：musl `sqrt.c`、glibc `sysdeps/x86_64/fpu/e_sqrt.c`、Eigen `psqrt` 全部落到
  同一条 `sqrtsd`（见 `math-industry.md §1/§2/§3`）；差异只可能来自 errno 分支/调用边界。
- ⑤ 动作：objdump 确认调用点是 `sqrtsd`（无 libm call）→ 结论记为**物理下限，不列为缺陷**；
  若发现 errno 分支则评估 `-fno-math-errno`（不改公共构建选项，仅记录建议）。

## 4. 本轮范围与验收（阶段 1–4 + ⑤部分）

- 做：①`math-industry.md`（已）②本文件 ③`math-roll2.md`（已）④`MaxArray`/`MinArray`
  （SSE2/AVX2/标量回退）⑤objdump（Max/Min/Sqrt）+ 18 类前 5 + L1/L2 复跑 + Go 2 库×5 维。
- 不做（理由）：⑥ 真 PMU（E：`perf_event_paranoid=2`）；⑫ 混合负载扩展（时间预算）；
  ⑮ musl 真库（无 sudo；以 Go 1.27.1 `math` 为第二库，5 函数同窗口）。
- 验收：`go2cpp_math_test` failures=0；`MaxArray` 1e6 元素 ≥2× 标量循环（5 轮中位）；
  objdump 命中 `sqrtsd`；Go 对照表 5 行；变异红→还原绿。
