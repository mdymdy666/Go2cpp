# SIMD / 并行计算加速专题（跨平台）

> 用户 2026-11-12 提问：SIMD 是否需要专门开调研专题，完成并行计算的跨平台处理加速。
> 结论：**需要，但不是「纯调研」——是「调研 + 抽象层设计 + 首批落地」的工程专题**。

## 1. 为什么必须开专题（而不是零散改）

| 风险 | 说明 |
|---|---|
| **碎片化** | 11 个模块各写 `#ifdef __AVX2__` → 无法统一测试、无法统一回落、无法统一指令集检测 |
| **跨平台** | MSVC **没有** `target_clones`/`target` 属性；GCC/Clang 有；ARM（Mac/手机）只有 NEON；x86-64 基线只有 SSE2 |
| **正确性** | SIMD 路径必须与标量路径**逐位等价**（ParseInt/itoa 都是语义敏感） |
| **收益判定** | 必须同窗口 A/B + CV<5% + 指令数，零散改无法积累基线 |

## 2. 专题三阶段（对齐 08-gap-plan 的形式）

### 阶段 1：调研（读源码，不写代码）
对象（≥3 个工业库 + 编译器特性）：
1. **simdjson**：运行时 dispatch（`haswell`/`westmere`/`fallback` 多版本 + `SIMDJSON_PUSH_DISABLE_WARNINGS`），
   重点看它如何在单个 TU 内做多版本与 `__builtin_cpu_supports` 缓存；
2. **Google Highway**：可移植 SIMD 抽象（`hwy::ScalableTag`、foreach_target），重点看它的「一次编写、多目标编译」；
3. **xxHash / Blosc**：小内核（hash/memcpy）的 SIMD 组织方式与 bench 方法；
4. 编译器：GCC/Clang `target_clones`、`__attribute__((target))`、MSVC 的 `/arch:AVX2` 与**函数级**替代方案
   （MSVC 无 target 属性 → 必须走「多编译单元 + 运行时函数指针」）；
5. 跨平台：ARM NEON（`<arm_neon.h>`）与 x86 的语义差异（无 gather、lane 宽度不同）。

产出：`important_docs/simd/01-overview.md`（分层方案对比 + 选型建议 + 不可照搬处）。

### 阶段 2：抽象层设计（先设计后写码）
- `include/go2cpp/simd/`：
  - `capability.hpp`：一次性 CPU 检测（SSE2/SSE4.2/AVX2/AVX-512F/NEON），缓存结果；
  - `dispatch.hpp`：多版本函数注册（MSVC：函数指针表；GCC/Clang：`target_clones`）；
  - `scalar.hpp`：所有内核的标量参考实现（正确性基准）；
  - `io.hpp`：`parse_digits` / `format_digits` / `memcpy_small` / `find_byte` / `hash64` 等内核接口。
- 验收：抽象层自身有单测（能力检测 + 回落 + 与标量逐位等价）。

### 阶段 3：首批落地（3 个已识别热点）
| 接入点 | 现状 | 目标 |
|---|---|---|
| tools ParseInt | 3.38× strtol | ≤1.1× |
| tools Sprintf 整数 | 1.542× snprintf | ≤1.1× |
| kv bloom/prefix 比较 | Get 1849.6 ns（热点待 perf 确认） | 收益 ≥5% 才保留 |

## 3. 验收标准（每项）
1. 同窗口 A/B：5 轮中位 + CV<5%（`taskset -c 2`）；
2. 指令数（objdump）前后对比；
3. 正确性：全量测试 + 随机 10 万对拍标量路径（逐位）；
4. 跨平台：x86-64（SSE2 基线 + AVX2 分发）、Windows MSVC 构建通过、ARM NEON 分支至少编译通过
   （无 ARM 硬件则用 qemu 或交叉编译验证）；
5. 收益 <5% 或 CV>5% → 回滚并记录。

## 4. 与当前并行任务的关系
- 正在跑的 3 个优化 agent（tools/kv/logging）先按「直接写 intrinsics + 运行时回落」出**点优化数据**；
- 专题阶段 2 的抽象层落地后，把它们的实现收敛进 `go2cpp/simd/`，删除散落 `#ifdef`；
- 点优化数据作为抽象层的**验收基线**（抽象层不得比点优化慢 >2%）。

## 5. SIMDVector<T> 默认布局（用户 2026-11-12 明确约定）

**`SIMDVector<T>` 默认采用 SoA**：把 `T` 的每个成员拆成独立 `MemoryPool<field_type>`，
每 pool 连续存放、按 lane 宽度对齐：

```cpp
struct Point { int x; int y; };
SIMDVector<Point> v;      // 内部不是 Point[]（AoS），而是：
// MemoryPool<decltype(Point::x)> xs;   // 连续 int
// MemoryPool<decltype(Point::y)> ys;   // 连续 int
```

- **批量操作**（`a+b`、`map`、`reduce`）按 pool 逐个走 SIMD 循环——同字段连续访存，
  cache line 利用率高，这正是「架构带来的内存缓存加速」；
- **单元素访问** `v[i]` 返回构造出的 `T`（gather 各 pool）——慢路径，必须给出与批量的耗时比；
- **必须给** AoS vs SoA 的同窗口 A/B（5 轮中位 CV<5%）+ cache-miss（perf）；
- **必须写清**「什么时候不该 SoA」：元素少、随机单元素访问多、字段常被同时读写、
  以及 AoS→SoA 的转换成本如何摊。
