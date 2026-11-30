# math D 阶段审查 r1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`9b78edb`。范围：`src/math/{math.cpp,exp_log.cpp,rand.cpp}`（885 行）+ `include/go2cpp/math/{math,rand}.hpp`（1,050 行）。
> 方法：读 `math.cpp` 全量、`rand.cpp` 的 Int31n/Intn 边界、`exp_log.cpp` Log 尾段；cppcheck 0 命中；运行 3 个既有二进制。

## 发现清单

| ID | file:line | 缺陷 | 影响 | P |
|---|---|---|---|---|
| M-1 | `src/math/math.cpp:99-146`（报告行号，HEAD 仅 111 行，**行号已失效**） | `Max`/`Min` out-of-line 且多次 `std::isinf/isnan/signbit`，报告自述 7.5 ns vs `std::fmax` 2.2 ns | 热路径约 3.4× 开销 | P2（性能，非正确性） |
| M-2 | `src/math/math.cpp:148-221`（同上失效） | 26 个一元函数 out-of-line 转发 libm，跨 DSO 不能内联 | 相对直接 libm 约 1.4×（`cmake/Go2CppLto.cmake:6-25`） | P2（性能） |
| M-3 | `include/go2cpp/math/rand.hpp:141-142` | `span(pointer,size)` 不校验 `nullptr`/越界，责任推给调用方 | `data=nullptr,size>0` 时 `operator[]` UB | P3 |
| M-4 | `include/go2cpp/math/rand.hpp:176-178` | `Rand::Int()` 恒等 `Int63()`；Go 32 位平台返回 `Int31()` 范围 | 32 位语义不一致（默认 64 位无影响） | P3 |
| M-5 | `src/math/rand.cpp:93-102` | 全局 `GlobalMutex/GlobalRand` 函数内静态，析构期调用有静态顺序风险（报告 #7，称已在 `0f77fb1` 修） | 理论 UAF；本轮**未复核是否改泄漏单例** | P3 |
| M-6 | `src/math/rand.cpp:234-251` | `Int31n(n<=0)` 抛 `std::invalid_argument`（Go panic）；`Intn` 先分流 `Int31n/Int63n`（`rand.cpp:253`） | 异常契约与 Go 不同，需调用方 catch | P3 |
| M-7 | `src/math/rand.cpp:296-310`（报告行号） | `Perm(n)` 可抛 `length_error`/`bad_alloc`，异常类型未归一 | 调用方需 catch 两种 | P3 |

> 说明：M-1/M-2/M-7 的行号引自 `module/math.md §1.1`，与 HEAD 文件长度矛盾（见 r2），本轮只做代码无关的性能定性。

## 已核验（正面）

- `Int31n` 拒绝采样：`max_value=(2^31-1)-(2^31 % n)`，阈值恒 >0，拒绝概率 <0.5（`rand.cpp:242-250`）；`n` 为 2 的幂时走掩码快路径（`:238-240`）。
- 特殊值：`math.hpp:12-15` 声明 `Sqrt(-0)==-0`、`Log(±0)==-Inf` 等 IEEE 行为由 libm 保证；`NaN/IsNaN/IsInf` 位级判断（`math.hpp:182-221`）。
- MinGW 例外：`Exp/Log` 走 `detail::FdlibmExp/FdlibmLog`（`math.hpp:20-21`、`src/math/exp_log.cpp`），Linux 直接 libm。
- 动态：`go2cpp_math_test` → `failures=0`（Sqrt 2.613 ns/op，CV 8.0%）；`go2cpp_rand_test` → `failures=0`（131.37 Mops/s）；`go2cpp_distributed_random_test` → `all cases passed`。

## 结论

**P0=0，P1=0，P2=2（均为性能，非正确性），P3=5**。边界处理未发现新缺陷；历史 P3 #5/#6/#7 的处置未逐条复核。
