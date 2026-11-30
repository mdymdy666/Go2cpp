# math 模块工业调研（阶段①，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（分支 `feat/isolated`，HEAD `37ed83a`）。
> 范围：musl libm / glibc libm / Eigen 的初等函数与批量 API；对照本模块
> `include/go2cpp/math/math.hpp`（26 个 libm 转发 + Max/Min 位实现）与
> `src/math/exp_log.cpp`（MinGW 用 fdlibm 移植）。
> 目的：回答「Max/Min/Sqrt/Exp/Log/Pow 还能从哪里学、学什么、不学什么」。

## 1. musl libm（表驱动，<0.8 ULP）

| 文件:函数 | 要点 | URL |
|---|---|---|
| `src/math/exp.c:exp` | ARM optimized-routines 血统：`x = k*ln2/N + r`（N=128），`2^(k/N)` 查 129 项表 + 多项式；无慢路径；误差 <0.5 ULP | https://git.musl-libc.org/cgit/musl/tree/src/math/exp.c |
| `src/math/log.c:log` | `log(x)=k*ln2+log(m)`，m∈[√2/2,√2)，129 项 log 表 + 多项式；次正规先 ×2^54；误差 <0.8 ULP | https://git.musl-libc.org/cgit/musl/tree/src/math/log.c |
| `src/math/sqrt.c:sqrt` | x86_64 上直接 `sqrtsd`（内联汇编），无软件多项式 | https://git.musl-libc.org/cgit/musl/tree/src/math/sqrt.c |

**抄**：①「参数归约 → 表/多项式 → 2^k 缩放」的三段式（这是把误差压到 <1 ULP 的通用骨架）；② log 的次正规放大与边界短路顺序；③ sqrt 无软件路径这一事实——为 ⑤ 的 Sqrt 1.01× 物理下限提供依据。
**不抄**：表驱动本身（2×1KB 静态表 + 128 项初始化）。Linux 侧 glibc libm 已快于 musl 表版（历史实测 Exp 0.98×/Log 0.97×），引入表只增加 DSO 体积；Go 只要求 1 ULP，musl 的 0.5 ULP 是富余精度。

## 2. glibc libm（fdlibm 血统，<1 ULP）

| 文件:函数 | 要点 | URL |
|---|---|---|
| `sysdeps/ieee754/dbl-64/e_exp.c:__ieee754_exp` | fdlibm 移植：`k=round(x/ln2)`、`r=x-k*ln2`、`P1..P5` Horner 5 项、`2^k` 位拼接缩放；溢出/下溢分支；<1 ULP | https://sourceware.org/git/?p=glibc.git;a=blob_plain;f=sysdeps/ieee754/dbl-64/e_exp.c;hb=HEAD |
| `sysdeps/ieee754/dbl-64/e_log.c:__ieee754_log` | `m=x-1∈[-0.29,0.41]`，`log(1+m)` 多项式 + `k*ln2`；<1 ULP | https://sourceware.org/git/?p=glibc.git;a=blob_plain;f=sysdeps/ieee754/dbl-64/e_log.c;hb=HEAD |
| `sysdeps/ieee754/dbl-64/e_pow.c:__ieee754_pow` | 高精度 log2/exp2 双路径 + 特殊值表（y 整数、x<0、±0/±Inf/NaN），约 500 行 | https://sourceware.org/git/?p=glibc.git;a=blob_plain;f=sysdeps/ieee754/dbl-64/e_pow.c;hb=HEAD |
| `sysdeps/x86_64/fpu/e_sqrt.c:__ieee754_sqrt` | 直接 `sqrtsd`，无软件回退 | https://sourceware.org/git/?p=glibc.git;a=blob_plain;f=sysdeps/x86_64/fpu/e_sqrt.c;hb=HEAD |

**抄**：① fdlibm 的「特殊值先短路 → 归约 → 多项式 → 缩放」骨架（我们 `src/math/exp_log.cpp` 已是同源移植，MinGW 用它替代慢 9.4× 的 x87 libmingwex）；② `e_pow` 的整数指数/负数底数分支表（作为 `Pow` 语义对齐的检查清单）；③ exp 的 P1–P5 系数与 `2^k` 构造（`math.hpp` 的 `detail::FdlibmExp` 已用）。
**不抄**：① `__exp1`/`__log1` 的高精度补偿慢路径（多精度百余行，收益 <0.5 ULP）；② glibc 的 ifunc/CPU 派发（本模块标量层只转发，向量化走新增批量 API）。

## 3. Eigen（批量/向量化）

| 文件:函数 | 要点 | URL |
|---|---|---|
| `Eigen/src/Core/MathFunctions.h`：`numext::exp/log/sqrt/pow`、`scalar_exp_op`/`scalar_sqrt_op` | 标量 functor 派发层：统一 `std::exp` 与自定义 impl；sqrt 走 `numext::sqrt` | https://gitlab.com/libeigen/eigen/-/blob/master/Eigen/src/Core/MathFunctions.h |
| `Eigen/src/Core/arch/Default/GenericPacketMathFunctions.h`：`pexp`/`plog`/`psqrt`/`pmax`/`pmin` | packet（4/8 double）批量：Cephes 系数多项式（`pexp` ~2 ULP）；`pmax/pmin` 映射 `maxpd`/`vmaxpd` | https://gitlab.com/libeigen/eigen/-/blob/master/Eigen/src/Core/arch/Default/GenericPacketMathFunctions.h |
| `Eigen/src/Core/arch/AVX/MathFunctions.h`：`pexp`/`plog` 特化 | AVX 专用 Estrin 求值 + 指数位拼接 | https://gitlab.com/libeigen/eigen/-/blob/master/Eigen/src/Core/arch/AVX/MathFunctions.h |

**抄**：①「按 packet 宽度分派 + 标量回退」的批量 API 形状（本轮 `MaxArray`/`MinArray` 采用同一形状）；② 特殊值「先算掩码再 blend」的向量写法（不引入分支）；③ `pmax/pmin` 的指令选择（SSE2 `maxpd` → AVX2 `vmaxpd`）。
**不抄**：① Eigen 表达式模板/`ArrayBase` 全栈（本模块是纯计算 API，不引入模板元编程依赖）；② Cephes 多项式（~2 ULP，不能替换与 libm 逐位一致的标量语义；批量路径若用需另立精度契约）；③ `numext` 兼容层（我们已有 `platform/compiler.hpp`）。

## 4. 对本模块的三条结论

1. **Sqrt 无算法优化空间**：musl/glibc/Eigen 都落到 `sqrtsd`；1.01× = 同一指令 + 调用边界噪声（CV≈2%），物理下限即 libm 的 `sqrtsd`。要压到 ≤1.0× 只能确认 `-O3` 已把 `std::sqrt` 编成单条 `sqrtsd`（objdump 验证，阶段⑤）。
2. **Exp/Log 标量继续用 libm**：glibc fdlibm 多项式已在 MinGW 路径使用；Linux 上 libm 的表版/ifunc 快于任何自写多项式（0.97–0.98× 已持平），自写只会更慢。
3. **架构增量在批量 API**：Max/Min 位语义已 inline 到 0.54×/0.56×；把同一语义做成 `MaxArray`/`MinArray` 的 SSE2/AVX2 路径（Eigen 的 packet 形状）是本模块唯一还有 2–6× 空间的方向，也是 ④ 的开发项。
