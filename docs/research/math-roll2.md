# math 二次滚动（阶段③，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp` @ `37ed83a`（feat/isolated）。
> 输入：① `docs/research/math-industry.md`、② `math-gap.md`、`docs/reports/t3/module/math.md` §9、
> 当前 HEAD 的 bench2 实测。目的：把①调研结论收敛为「本轮做什么、不做什么」，避免重复上一轮。

## 1. 上一轮结论复审（R1 → R2）

| R1 结论（math.md） | R1 证据 | R2 复核（当前 HEAD） | 判定 |
|---|---|---|---|
| Sqrt 1.01×「已超」→ 本轮复测 1.00× | 本轮 bench2 `Sqrt 2.124/2.125 ns=1.00x` | 相对**阈值 ≤1.1×** 达标（余量 8%）；相对 **1.0×** 差 1%，在 CV≈2% 噪声带内。1.00–1.01× 是同一 `sqrtsd` 指令 + 调用边界，非算法差 | 达标；需 objdump 物理下限作证 |
| Max/Min 1.7× → inline 后 0.54×/0.56× | `math.hpp:529/558` 位实现 | 已 inline 且特殊值走整数位比较；单元素层面无可再压空间（0.54× 已快于 ref 近 2×） | 成立；增量只在**批量** |
| Exp/Log 1.4× → inline 后 0.98×/0.97× | `math.hpp:602/612` | 转发即 libm 本体，自写多项式只会更慢（musl 表版 0.5 ULP 对 Go 的 1 ULP 契约无收益） | 成立；不做自写标量 |
| 10 万随机位模式已做 | `test_math_b4.cpp`（§9 ②） | 该文件**未注册**到 CMake（`cmake/Go2CppCoreTests.cmake:97` 只注册 `test_math.cpp`），CI 不跑 → ⑩ 判 🟡 成立 | 需迁入注册目标或注明 |
| 5 轮 CV≤2.8% | math.md §4.1 | 有 5 轮中位与 CV，但无同窗口 A/B（⑭ 仍 ✅ 按审计口径） | 保持 |
| 无 asm 归档 | 全仓无 `asm-math` | ⑤ 缺口确认 | 本轮补 |

## 2. 本轮新发现（回代码/实测）

1. **Sqrt 的 1.00×（历史 1.01×）不是缺陷**：musl `src/math/sqrt.c` 与 glibc `sysdeps/x86_64/fpu/e_sqrt.c` 都是
   `sqrtsd`，Eigen `psqrt` 也映射到同一指令；`math.hpp:591` 的 `std::sqrt` 在 `-O3` 下应编成
   `sqrtsd`（需 objdump 确认是否附带 errno 分支）。结论：≤1.0× 不可通过算法达成，只能靠
   `-fno-math-errno` 去分支；若 objdump 已是单指令，则记为**物理下限**，不列为缺陷。
2. **Max/Min 的剩余空间在批量**：单元素 0.54×/0.56× 已到「2 条位比较 + 分支」下限；业务侧
   1e6 级数组归约仍逐元素调用，SSE2（2 宽）/AVX2（4 宽）可把吞吐提到 2–6×，且语义可逐位复制。
3. **`MaxArray/MinArray` 是新增架构层**：标量语义 → 向量内核 → 标量回退 三层分派，符合
   Eigen `MathFunctions.h`（标量 functor）＋`GenericPacketMathFunctions.h`（packet 实现）的分层；
   不改现有标量 API，风险可控。
4. **⑮ 第二库有现成对象**：本机 `go1.27.1`（`/usr/local/go/bin/go`）可直接跑 Go 标准库
   `math` 的 5 个函数基准（Sqrt/Exp/Log/Max/Min），与 glibc libm 构成 2 库×5 维；无需 sudo
   安装 musl。
5. **`Max`/`Min` 的 ±0 路径**：`math.hpp:537-546` 用 `(bx|by)&absMask==0` 判双零、`bx&by`/`bx|by`
   取符号，已覆盖 `Max(+0,-0)=+0`、`Min(-0,+0)=-0`；向量版必须逐条复刻这三步（不能直接用
   `maxpd` 处理 ±0，它对相等返回第二操作数，符号可能错）。

## 3. 滚动决策（按 ROI）

| 候选 | 预期收益 | 风险 | 决策 |
|---|---|---|---|
| `MaxArray`/`MinArray`（SSE2 + AVX2 + 标量回退） | 1e6 元素 2–6× | 中：特殊值语义必须逐位一致，需 1e5 随机对拍 | **做**（阶段④唯一开发项） |
| `SqrtArray` 批量 | 2–4×（`sqrtpd` 4 宽） | 低，但时间不够 | 不做（`sqrtsd` 单元素已是 1 条指令；批量可下轮） |
| Exp/Log 自写多项式 | <0（libm 已最优） | 高（ULP 契约） | 不做 |
| fdlibm 多项式 fma 化 | ~5%，且仅 MinGW 分支启用 | 中（逐位结果变化，Linux 无法验证收益） | 不做（记入 math.md「未做」） |
| 10 万随机位模式迁入 `test_math.cpp` | 补 ⑩，进 CI | 低 | 做（若预算允许） |
| objdump + Go math 对照 | 补 ⑤⑮ | 低 | 做（阶段⑤） |

## 4. 结论

- 阶段④ 只做 `MaxArray`/`MinArray`：新增批量 API + SSE2/AVX2 内核 + 标量回退，语义与
  `Max`/`Min` 逐位一致（含 +Inf 优先 NaN、±0 符号、NaN 传播）。
- 阶段⑤ 用 objdump 证明 Sqrt 是 `sqrtsd` 物理下限；⑮ 用 Go 1.27.1 `math` 对照 5 函数。
- **不重复**：Max/Min 标量重写、Exp/Log 多项式、musl 表实现、LTO（已由 `cmake/Go2CppLto.cmake` 覆盖）。
