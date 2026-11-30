# math 模块工业级验收（大任务 3 · 模块 math）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 模块：`go2cpp::math`（`src/math/math.cpp` 223 行）+ `go2cpp::rand`（`src/math/rand.cpp` 427 行）
> 真树：`/UserData/CodexWorkSpace/Go2cpp`（分支 `feat/isolated`，HEAD `f558473`；不是 `E:\CodexWorkspace\Go2Cpp` 旧副本）
> 验证日期：2026-11-18；构建目录：`.build-p204`（Release `-O3 -DNDEBUG`，`BUILD_SHARED_LIBS=ON`）
> 构建命令：`cmake --build .build-p204 --target go2cpp_math_test go2cpp_rand_test -j8`
> 测试结果：`go2cpp_math_test` exit=0（failures=0）；`go2cpp_rand_test` exit=0（failures=0）

> **时效（2026-11-26）**：本文为 2026-11-18 / `f558473` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-core-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 0. 结论速览

| # | 维度 | 结论 | 关键证据 |
|---|---|---|---|
| 1 | 代码正确性 | 无 P0/P1；7 项 P2/P3（性能 2、平台语义 2、防御性 3） | §1；`src/math/math.cpp:99`、`src/math/rand.cpp:194` |
| 2 | 默认配置 | 零开关、零运行时配置，开箱即用 | §2；`.build-p204/CMakeCache.txt` |
| 3 | 扩展性 | 中：新增 API 改 2 处；换 libm 后端改 27 处（集中在单文件） | §3 |
| 4 | 性能 | sqrt 402 / exp 231 / log 258 Mops/s，5 轮 CV≤2.8% | §4；taskset 绑核实测 |
| 5 | public API 覆盖 | **90/90 = 100%**（本轮补 14 条 span 断言） | §5；`tests/math/test_rand.cpp:639` |
| 6 | 安全审计 | 6 项：4 项无问题、2 项已记录（P3），无 P0/P1 | §6 |
| 7 | 用法/文档 | 用法可编译；`docs/modules/math.md` 缺失；`infra-usage.md` 基线过期已修 | §7 |
| 8 | 结论 | 达标（正确性/测试/安全）；文档缺口 1 项、未做项 4 条 | §8 |

## 1. 代码正确性缺陷清单

审查范围：`src/math/math.cpp`(223) + `src/math/rand.cpp`(427) + `include/go2cpp/math/{math,rand}.hpp`(756)。
逐项检查：整数溢出 / 除零 / 边界值（±0、±Inf、NaN、次正规数）/ 浮点比较 / 错误路径 / 并发 / 资源。

### 1.1 缺陷清单

| # | file:line | 缺陷 | 影响 | 建议 | P |
|---|---|---|---|---|---|
| 1 | `src/math/math.cpp:99-117`、`131-146` | `Max`/`Min` 为 out-of-line 符号，内部多次调 `std::isinf/isnan/signbit`；代码注释自述 7.5ns vs `std::fmax` 2.2ns | 热路径 3.4× 开销 | 把 `Max`/`Min`/`Abs`/`IsNaN` 定义移入 hpp 并标 `inline`（src 只读，本轮未改） | P2 |
| 2 | `src/math/math.cpp:148-173`、`175-221` | 26 个一元函数全部 out-of-line 转发 libm；跨 `libgo2cpp_math.so` 调用无法内联 | 相对直接 libm 约 1.4×（`cmake/Go2CppLto.cmake:6-25` 已有实测） | 对 `go2cpp_math` 开 LTO，或头文件 inline 转发 | P2 |
| 3 | `include/go2cpp/math/rand.hpp:141-142` | `span(pointer,size)` 不校验 `nullptr` / 越界，文档把责任推给调用方 | `data=nullptr,size>0` 时 `operator[]` 为 UB | Debug 构建加 `assert(data != nullptr || size == 0)` | P3 |
| 4 | `include/go2cpp/math/rand.hpp:176-178` | `Rand::Int()` 恒等于 `Int63()`；Go 在 32 位平台返回 `Int31()` 范围 | 32 位平台与 Go 语义不一致（本仓库默认 64 位，无实际影响） | 用 `sizeof(intptr_t)==4` 分支或文档标注仅 64 位对齐 | P3 |
| 5 | `src/math/rand.cpp:352-355` | 全局 `Seed(int64_t)` 用 `static_cast<uint64_t>` 保留位模式；Go 1.19 及更早按 int64 有符号语义播种 | 负种子序列与旧版 Go 不同（Go 1.20+ 已 deprecated，无调用方） | 文档标注；需要严格对齐时按 Go 的 `int64` 语义另写 | P3 |
| 6 | `src/math/rand.cpp:296-310` | `Perm(n)` 对 `n > vector::max_size` 抛 `length_error`、内存不足抛 `bad_alloc`；Go 为 OOM panic | 异常类型未归一，调用方需 catch 两种 | 文档列出可能异常；或统一转 `std::invalid_argument` | P3 |
| 7 | `src/math/rand.cpp:93-102` | `GlobalMutex`/`GlobalRand` 为函数内静态对象；其他静态对象析构期调用 rand 全局函数存在静态析构顺序风险 | 理论 UAF；模块内无可触发路径 | 改为 `new` 泄漏式单例或 `atexit` 顺序保护 | P3 |

> 说明：`src/math` 与 `include/go2cpp/math` 在 T3 审查轮为只读，以上均记录不修；**大任务 4 收尾轮已处置 #5/#6/#7**，逐条结论与变异证据见 §1.3。

### 1.2 边界/溢出/除零/浮点比较逐项结论

| 检查点 | 结论 | 证据 |
|---|---|---|
| 整数溢出 | 无问题。`Int63n` 拒绝阈值 `(2^63-1)-(2^63 % n)` 全程 `uint64_t`，`n ≤ 2^63-1`；`Int31n` 同理用 `uint32_t`，cast 回有符号前已 ≤ `INT32_MAX` | `src/math/rand.cpp:194-232` |
| 除零 / 取模零 | 无问题。全模块无除法；`% n` 前有 `n <= 0` 抛异常保护；`Intn` 先分流到 `Int31n`/`Int63n` | `src/math/rand.cpp:195`、`216`、`235` |
| 边界值 | 覆盖 ±0 / ±Inf / NaN / 次正规数：`Modf(±Inf)={±Inf,NaN}`、`Frexp(±0)={±0,0}`、`Int63n(1)=0`、`Perm(0)` 返回空 | `src/math/math.cpp:183-219`；`src/math/rand.cpp:296` |
| 浮点比较 | 无缺陷。`x == 0.0 && x == y` 仅用于 ±0 判别（正确且必要）；`Float64` 的 `value != 1.0` 是重采样判据（`(2^63-1)/2^63` 会舍入到 1.0，必须重采样） | `src/math/math.cpp:112`、`141`；`src/math/rand.cpp:245-254` |
| NaN 传播顺序 | 与 Go 一致：先 `±Inf` 后 NaN（`Max(+Inf,NaN)=+Inf`、`Max(x,NaN)=NaN`）；`Modf(NaN)={NaN,NaN}` | `src/math/math.cpp:99-146`、`188-191` |
| 拒绝采样终止性 | 无死循环：阈值恒 > 0（`max ≥ 2^63-un ≥ 1`），拒绝概率 < 0.5 | `src/math/rand.cpp:194-213` |

### 1.3 P3 处置结论（大任务 4 收尾，HEAD 0f77fb1）

> 本节只处置 §1.1 的 #5/#6/#7 三条 P3；#1/#2（性能）不在本轮范围，#3/#4 经核对已在 HEAD
> 修复（`rand.hpp:141-147` 的 `span` 运行期检查、`rand.cpp:186-193` 的 `Int()` 32 位分支）。
> 验证环境：独立 build `.build-t4-mathp3`（Release），命令
> `ctest --test-dir .build-t4-mathp3 -R 'math|rand'` → **4/4 tests passed**
> （go2cpp_math_test / go2cpp_rand_test / go_api_crypto_rand / distributed_random）。

| # | 缺陷 | 处置 | 实现（file:line） | 测试证据 | 变异（改坏→红→还原绿） |
|---|---|---|---|---|---|
| 5 | 全局 `Seed(int64_t)` 有符号播种语义未写明 | **修（写进契约 + 回归测试）**：实现按 uint64 位模式播种**保持不变**（改变会让已对拍向量全变；Go 1.20+ 已 deprecated），把「不取绝对值 / 不取模 / 按二进制补码位模式」写进文档并加测试锁行为 | `include/go2cpp/math/rand.hpp:345-357` | `tests/math/test_rand.cpp:393`（`RunP3FixChecks`）：`Seed(-1)≡Rand(0xFFFF…FF)`、`Seed(INT64_MIN)≡Rand(0x8000…00)`、`Seed(-1)≠Seed(1)`、全局/本地负种子同序列 | 在 `Rand::Seed` 开头加「负数取负」→ 红 1 条 `FAILED: Seed(-1) differs from Seed(1)`；还原 → `failures=0` |
| 6 | `Perm(n)` 对 `n > max_size` 抛 `length_error`，异常类型不归一 | **修**：分配前按 `vector<int64_t>::max_size()` 显式拒绝，抛 `invalid_argument`；真实 OOM 的 `bad_alloc` **保留**并在 `@throws` 写明（资源错误 ≠ 参数错误，对应 Go 的 OOM panic） | `src/math/rand.cpp:329-340`；`rand.hpp` 的 `Rand::Perm` / 全局 `Perm` 两处 `@throws` | `Perm(INT64_MAX)` 本地/全局均抛 `invalid_argument`；`Perm(8)` 正常；`Perm(-1)` 仍抛 | 删除 max_size 前置检查 → 红 2 条 `FAILED: Perm(INT64_MAX) throws std::invalid_argument`（本地/全局）；还原 → 绿 |
| 7 | `GlobalMutex`/`GlobalRand` 为函数内静态对象，退出期析构顺序风险 | **修**：改为 `new` 后不 delete 的泄漏式单例（与 `bufio`/`compress` 哨兵同口径，见 `src/bufio/bufio.cpp:69`）；锁与生成器在含退出期在内的整个进程生命周期有效 | `src/math/rand.cpp:92-112` | `test_rand.cpp:368` 的 `RunExitProbe`：`atexit` 注册**早于**首次全局调用（退出链逆序 ⇒ 回调排在 `GlobalRand` 析构之后），退出期 `Uint64/Seed/Perm` 全部成功，输出 `[rand][exit-probe] ok` | **无法构造决定性变异（实测）**：改回静态对象后同一探针仍 `ok`——`Rand` 平凡析构、glibc `pthread_mutex_destroy` 对默认 mutex 近乎 no-op，析构后再调用静默通过。故以「泄漏式实现 + 退出期探针 + 代码审查」作替代证据 |

**变异矩阵实录**（`/tmp` 副本编译，真树构建不受影响）：

| 变异 | 结果 |
|---|---|
| 基线（补丁后） | `exit=0 failures=0`，probe `ok` |
| M1 `Rand::Seed` 负数取负 | `exit=1 failures=1`（`Seed(-1) differs from Seed(1)`） |
| M2 删除 `Perm` max_size 检查 | `exit=1 failures=2`（本地/全局 `Perm(INT64_MAX)` 不再抛 `invalid_argument`） |
| M3 恢复函数内静态对象（P3-7） | `exit=0 failures=0`，probe 仍 `ok` → **不可判红**（原因见上表） |


## 2. 默认配置

| 项 | 默认值 | 证据 |
|---|---|---|
| 库形态 | 共享库 `BUILD_SHARED_LIBS=ON`（`libgo2cpp_math.so`/`libgo2cpp_rand.so`） | `.build-p204/CMakeCache.txt`；`cmake/Go2CppModules.cmake:312`、`315` |
| 优化 | `CMAKE_BUILD_TYPE=Release` → `-O3 -DNDEBUG` | `.build-p204/CMakeCache.txt` |
| 模块开关 | **无**（两个 target 恒定构建，无 option） | `cmake/Go2CppModules.cmake:310-316` |
| 运行时配置 | **无**（纯函数 + `noexcept`；不读 environment/Config） | `include/go2cpp/math/math.hpp`、`rand.hpp` 全文 |
| 全局 PRNG 种子 | `random_device` 两字 + 高精度时钟 + 栈地址异或；`random_device` 抛异常时回退时钟 | `src/math/rand.cpp:81-99` |
| 示例构建 | `GO2CPP_BUILD_EXAMPLES=OFF`（默认不构建 `examples/`） | `.build-p204/CMakeCache.txt` |

**开箱能做什么**：sqrt/exp/log/三角/双曲/取整/位转换/PRNG/正态/指数分布全部可用；除 `Int63n`/`Int31n`/`Intn`/`Perm`/`Shuffle` 的参数校验抛 `invalid_argument` 外均为 `noexcept`。
**不能做什么（有意）**：Gamma/Erf/J0 等特殊函数、FMA/汇编加速、跨平台逐位复现（只保证与系统 libm 一致）、加密安全随机（`go2cpp::rand` 非 CSPRNG，仓库另有 `go_api_crypto_rand` target）。

## 3. 扩展性

| 扩展动作 | 需改动处数 | 位置 |
|---|---|---|
| 新增一个初等函数 | 2 | `math.hpp` 声明 1 行 + `math.cpp` 转发 1 行 |
| 新增一个随机分布（仅实例） | 2 | `rand.hpp` 方法声明 + `rand.cpp` 实现 |
| 新增一个随机分布（同时暴露全局函数） | 3 | 上两处 + `rand.cpp` 全局转调 1 处（同锁） |
| 新增随机源后端（替换 xoshiro） | 2 | `Rand::Seed` + `Rand::Uint64` 两个函数体 |
| 替换数学后端（musl/SLEEF） | 27 | `math.cpp` 26 个转发函数体 + `cmake/Go2CppModules.cmake:312` 链接（集中在单文件，无跨模块扩散） |
| 新增 `span` 元素类型 | 0 | 模板 `span<T>` 已泛化（`rand.hpp:134`） |

**结论：中**（常规扩展 2–3 处，且集中在单文件，无需改核心或调用方）。建议：新增分布时把「实例方法 + 全局转调」的重复样板模板化，可把 3 处降到 2 处。

## 4. 性能分析与安全优化

### 4.1 基线（5 轮 taskset 绑核，取中位）

```bash
for i in 1 2 3 4 5; do taskset -c 2 ./.build-p204/go2cpp_math_test | grep "\[math\]\[bench\]"; done
taskset -c 3 ./.build-p204/go2cpp_rand_test | grep "\[rand\]\[bench\]"
```

环境：AMD Ryzen 9 8945HX（12 硬线程），g++ 13.3.0，`-O3`，单线程绑核 `taskset -c 2`。

| 操作 | 5 轮 Mops/s | 中位 | CV |
|---|---|---|---|
| sqrt | 382.25 / 387.34 / 402.06 / 403.16 / 407.20 | **402.06** | 2.8% |
| exp | 224.52 / 225.10 / 231.35 / 234.04 / 236.54 | **231.35** | 2.3% |
| log | 252.40 / 255.13 / 257.85 / 260.90 / 265.63 | **257.85** | 2.0% |

rand（单轮，同一构建）：`global Intn(1000)` 93.22 Mops/s / 10.73 ns；`local Rand Intn(1000)` 153.55 Mops/s / 6.51 ns；`global Uint64` 155.51 Mops/s / 6.43 ns。

### 4.2 热点分析
- `sqrt` 402 Mops/s ≈ 2.5ns/次，接近 `sqrtsd` + 调用开销；`exp`/`log` 的 231/258 Mops/s 由系统 libm 决定。
- 全模块 out-of-line + 共享库 → 每次调用经 PLT；`cmake/Go2CppLto.cmake:6-25` 已用实测记录「LTO 后 math 差距 1.4× 消失」，并给出 `BUILD_SHARED_LIBS=OFF` + LTO 的组合开关。
- `Max`/`Min` 的自实现比 `std::fmax` 慢 3.4×（`src/math/math.cpp:101-103` 注释：7.5ns vs 2.2ns，主因 5 次 PLT 调用）。

### 4.3 安全优化（与性能相关的安全项）
| 项 | 结论 | 证据 |
|---|---|---|
| 整数溢出 | 无（阈值全程无符号且在范围内） | `rand.cpp:194-232` |
| 越界 | `span` 无校验（P3），其余无裸指针算术 | `rand.hpp:141` |
| UB | 位转换走 `memcpy`，无 union/别名/未初始化读 | `math.hpp:225-243` |
| 超时/fd 泄漏 | 无 fd、无阻塞 IO | 全模块纯计算 |
| 随机性强度 | **非 CSPRNG**，头注释已声明不可用于安全用途（xoshiro 可预测） | `rand.cpp:1-14`、`rand.hpp:1-60` |

### 4.4 优化建议（按 ROI）
1. **已做**：无（`src` 只读）。
2. **待做（高 ROI）**：`Max`/`Min`/`Abs`/`IsNaN` inline 进 hpp，预计 `Max` 7.5→2.2ns。
3. **待做（中 ROI）**：`go2cpp_math` 开 LTO 或 `BUILD_SHARED_LIBS=OFF`（`cmake/Go2CppLto.cmake:87-93` 已有开关，实测消 1.4×）。
4. **不做**：FMA/汇编（收益小、可移植性差）；特殊函数（无调用场景）。
5. **未做**：`perf stat`/`callgrind` —— WSL2 内 `perf_event_paranoid=2`，无 CAP_PERFMON，无法采集硬件事件（实测报错原文见 `/tmp` 之外未保留，命令为 `perf stat ./go2cpp_math_test`）；热点结论引用 `Go2CppLto.cmake` 既有实测与代码注释。

## 5. public API 100% 测试覆盖矩阵

口径：`scripts/scan_public_api.py` 只统计 class 的 `public:` 段并输出 tests-only 候选（本模块主要为自由函数/常量，脚本的 `public_methods` 不覆盖它们），因此用**等价规则**：两个头文件的全部 public 符号（常量/类/自由函数），逐个在 `tests/math/*.cpp` 中找**首个直接引用**（单词边界匹配，非间接路径）。

- public 符号总数：**90**（`math.hpp` 71 + `rand.hpp` 19）
- 已覆盖：**90**；覆盖率 **100.0%**
- 补测前：89/90（`span` 的 `data/size/empty/begin/end` 只有间接使用、无直接断言）
- 本轮补测：`tests/math/test_rand.cpp:639-682` 新增 `RunSpanChecks()`（14 条断言，`main` 调用），覆盖 `span()` 默认构造 / C 数组 / `std::array` / `std::vector` / 指针+长度 / `data()` / `size()` / `empty()` / `operator[]` 读写 / `begin()/end()` 遍历；`go2cpp_rand_test` 复跑 failures=0。

| API | 声明 | 测试 | 状态 |
|---|---|---|---|
| `Pi` | math.hpp:15 | test_math.cpp:138 | ✅ |
| `E` | math.hpp:60 | test_math.cpp:140 | ✅ |
| `Sqrt2` | math.hpp:60 | test_math.cpp:463 | ✅ |
| `SqrtE` | math.hpp:99 | test_math.cpp:464 | ✅ |
| `SqrtPi` | math.hpp:101 | test_math.cpp:465 | ✅ |
| `Ln2` | math.hpp:103 | test_math.cpp:466 | ✅ |
| `Log2E` | math.hpp:105 | test_math.cpp:467 | ✅ |
| `Ln10` | math.hpp:107 | test_math.cpp:468 | ✅ |
| `Log10E` | math.hpp:109 | test_math.cpp:469 | ✅ |
| `MaxFloat64` | math.hpp:60 | test_math.cpp:470 | ✅ |
| `SmallestNonzeroFloat64` | math.hpp:60 | test_math.cpp:471 | ✅ |
| `MaxFloat32` | math.hpp:116 | test_math.cpp:472 | ✅ |
| `SmallestNonzeroFloat32` | math.hpp:118 | test_math.cpp:473 | ✅ |
| `MaxInt8` | math.hpp:61 | test_math.cpp:479 | ✅ |
| `MinInt8` | math.hpp:122 | test_math.cpp:480 | ✅ |
| `MaxInt16` | math.hpp:132 | test_math.cpp:481 | ✅ |
| `MinInt16` | math.hpp:134 | test_math.cpp:482 | ✅ |
| `MaxInt32` | math.hpp:136 | test_math.cpp:483 | ✅ |
| `MinInt32` | math.hpp:138 | test_math.cpp:484 | ✅ |
| `MaxInt64` | math.hpp:140 | test_math.cpp:485 | ✅ |
| `MinInt64` | math.hpp:125 | test_math.cpp:486 | ✅ |
| `MaxUint8` | math.hpp:145 | test_math.cpp:487 | ✅ |
| `MaxUint16` | math.hpp:147 | test_math.cpp:488 | ✅ |
| `MaxUint32` | math.hpp:149 | test_math.cpp:489 | ✅ |
| `MaxUint64` | math.hpp:61 | test_math.cpp:490 | ✅ |
| `MaxInt` | math.hpp:61 | test_math.cpp:491 | ✅ |
| `MinInt` | math.hpp:157 | test_math.cpp:492 | ✅ |
| `Inf` | math.hpp:15 | test_math.cpp:13 | ✅ |
| `NaN` | math.hpp:19 | test_math.cpp:101 | ✅ |
| `IsNaN` | math.hpp:24 | test_math.cpp:638 | ✅ |
| `IsInf` | math.hpp:24 | test_math.cpp:641 | ✅ |
| `Signbit` | math.hpp:14 | test_math.cpp:646 | ✅ |
| `Copysign` | math.hpp:14 | test_math.cpp:448 | ✅ |
| `Float32bits` | math.hpp:63 | test_math.cpp:475 | ✅ |
| `Float32frombits` | math.hpp:219 | test_math.cpp:535 | ✅ |
| `Float64bits` | math.hpp:63 | test_math.cpp:518 | ✅ |
| `Float64frombits` | math.hpp:220 | test_math.cpp:526 | ✅ |
| `Abs` | math.hpp:12 | test_math.cpp:415 | ✅ |
| `Max` | math.hpp:19 | test_math.cpp:13 | ✅ |
| `Min` | math.hpp:19 | test_math.cpp:13 | ✅ |
| `Floor` | math.hpp:12 | test_math.cpp:416 | ✅ |
| `Ceil` | math.hpp:12 | test_math.cpp:417 | ✅ |
| `Round` | math.hpp:12 | test_math.cpp:418 | ✅ |
| `Trunc` | math.hpp:12 | test_math.cpp:419 | ✅ |
| `Mod` | math.hpp:12 | test_math.cpp:444 | ✅ |
| `Pow` | math.hpp:12 | test_math.cpp:445 | ✅ |
| `Sqrt` | math.hpp:12 | test_math.cpp:420 | ✅ |
| `Cbrt` | math.hpp:13 | test_math.cpp:421 | ✅ |
| `Hypot` | math.hpp:13 | test_math.cpp:446 | ✅ |
| `Exp` | math.hpp:13 | test_math.cpp:422 | ✅ |
| `Exp2` | math.hpp:13 | test_math.cpp:423 | ✅ |
| `Log` | math.hpp:13 | test_math.cpp:424 | ✅ |
| `Log2` | math.hpp:13 | test_math.cpp:425 | ✅ |
| `Log10` | math.hpp:13 | test_math.cpp:426 | ✅ |
| `Sin` | math.hpp:13 | test_math.cpp:427 | ✅ |
| `Cos` | math.hpp:13 | test_math.cpp:428 | ✅ |
| `Tan` | math.hpp:13 | test_math.cpp:429 | ✅ |
| `Asin` | math.hpp:13 | test_math.cpp:430 | ✅ |
| `Acos` | math.hpp:13 | test_math.cpp:431 | ✅ |
| `Atan` | math.hpp:14 | test_math.cpp:432 | ✅ |
| `Atan2` | math.hpp:14 | test_math.cpp:447 | ✅ |
| `Sinh` | math.hpp:14 | test_math.cpp:433 | ✅ |
| `Cosh` | math.hpp:14 | test_math.cpp:434 | ✅ |
| `Tanh` | math.hpp:14 | test_math.cpp:435 | ✅ |
| `Modf` | math.hpp:21 | test_math.cpp:13 | ✅ |
| `ModfResult` | math.hpp:354 | test_math.cpp:295 | ✅ |
| `Frexp` | math.hpp:23 | test_math.cpp:340 | ✅ |
| `FrexpResult` | math.hpp:380 | test_math.cpp:340 | ✅ |
| `Ldexp` | math.hpp:64 | test_math.cpp:357 | ✅ |
| `Rand` | rand.hpp:25 | test_rand.cpp:72 | ✅ |
| `Seed` | rand.hpp:31 | test_rand.cpp:230 | ✅ |
| `Uint64` | rand.hpp:12 | test_rand.cpp:6 | ✅ |
| `Uint32` | rand.hpp:42 | test_rand.cpp:8 | ✅ |
| `Int63` | rand.hpp:42 | test_rand.cpp:181 | ✅ |
| `Int31` | rand.hpp:220 | test_rand.cpp:450 | ✅ |
| `Int63n` | rand.hpp:50 | test_rand.cpp:8 | ✅ |
| `Int31n` | rand.hpp:233 | test_rand.cpp:450 | ✅ |
| `Intn` | rand.hpp:25 | test_rand.cpp:8 | ✅ |
| `Float64` | rand.hpp:44 | test_math.cpp:548 | ✅ |
| `Float32` | rand.hpp:248 | test_math.cpp:552 | ✅ |
| `NormFloat64` | rand.hpp:53 | test_rand.cpp:450 | ✅ |
| `ExpFloat64` | rand.hpp:53 | test_rand.cpp:450 | ✅ |
| `Perm` | rand.hpp:48 | test_rand.cpp:8 | ✅ |
| `Read` | rand.hpp:45 | test_rand.cpp:581 | ✅ |
| `Shuffle` | rand.hpp:38 | test_rand.cpp:340 | ✅ |
| `data` | rand.hpp:118 | test_rand.cpp:638 | ✅ |
| `size` | rand.hpp:118 | test_math.cpp:174 | ✅ |
| `empty` | rand.hpp:162 | test_rand.cpp:109 | ✅ |
| `begin` | rand.hpp:129 | test_rand.cpp:594 | ✅ |
| `end` | rand.hpp:129 | test_rand.cpp:594 | ✅ |

`span` 成员直接覆盖补充（`tests/math/test_rand.cpp:639-682`，14 条断言）：
- `span()` 默认构造：`size()==0`、`empty()==true`、`begin()==end()`
- `span(T(&)[N])` C 数组构造 + `data()` 指针相等
- `span(std::array&)` / `span(std::vector&)` 构造
- `operator[]` 读 + 写回底层数组
- `begin()/end()` 范围 for 求和

## 6. 安全审计（6 项）

| # | 检查点 | 结论 | 证据 |
|---|---|---|---|
| 1 | 整数溢出/无符号回绕 | 无问题 | `rand.cpp:194-232` 阈值全程 `uint64_t`/`uint32_t`；`Rotl` 的 `64-k` 只取 k∈{7,45} |
| 2 | 数组/缓冲区越界 | 已记录（span 无校验，P3） | `rand.hpp:141`；`Read` 逐字节受 `p.size()` 约束 `rand.cpp:333` |
| 3 | 生命周期（悬垂/UAF/双释放） | 无问题 | `span` 不拥有数据（头注释已警告）；`Rand` 值语义拷贝 |
| 4 | UB（未初始化读/有符号溢出/别名/memcpy 重叠） | 无问题 | 位转换 `memcpy` `math.hpp:225-243`；无 union；无重叠 memcpy |
| 5 | 输入验证（长度/嵌套上限） | 已记录 | `Int63n`/`Int31n`/`Intn`/`Perm`/`Shuffle` 全部校验 n 并抛 `invalid_argument`（`rand.cpp:195`、`216`、`235`、`281`、`295`） |
| 6 | 错误处理（吞错/断言终止/泄漏） | 无问题 | 无 catch-all 吞错；`Seed` 的 `device()` 异常被 catch 后回退时钟属预期降级（`rand.cpp:81-92`）；无 syscall/fd |

## 7. 用法演示 + 文档时效

### 7.1 用法（tests 即示例，已随构建验证）

```cpp
#include "go2cpp/math/math.hpp"
#include "go2cpp/math/rand.hpp"

double y = go2cpp::math::Sqrt(2.0);                 // 1.4142...
double q = go2cpp::math::NaN();                     // quiet NaN
auto modf = go2cpp::math::Modf(2.75);               // modf.integral=2, modf.fractional=0.75
go2cpp::rand::Rand rng(42);                         // 可复现的私有序列
std::int64_t v = rng.Intn(100);                     // [0,100)
```

`go2cpp_math_test` 覆盖 138 处 `Check` + 73 处 `CheckNear` + 32 处随机 libm 对拍（每函数 10 万输入），`go2cpp_rand_test` 覆盖 75 处 `Check` + 分布桶统计。

### 7.2 文档时效

1. **缺失**：`docs/modules/` 下没有 `math.md`（`ls docs/modules | grep math` 为空），全仓 `docs/` 中 `go2cpp::math` 0 命中。→ 本轮未新建（所有权只含 `infra-usage.md` 与本报告；建议下一轮单独立 `docs/modules/math.md`）。
2. **过期已修**：`docs/modules/infra-usage.md` 第 5 节 15:44 版写「6 处 / 6 文件」，漏计 `src/tunnel/protocol.cpp`(2) 与 `src/debug/debug_server.cpp`(2)；本轮实测并更正为 **10 处 / 7 文件**（`scripts/check_infra_usage.sh --verbose` 可复现，见已改文本）。
3. **豁免说明**：`infra-usage.md` 第 3 节例外清单未提纯计算模块；math/rand 不写日志、不读配置、不用 `ErrorPtr` 是**零依赖设计**的必然结果，本轮已在第 3 节补一句（见改动）。

## 8. 结论

- **达标**：功能正确性（两测试 exit=0 / failures=0）；public API 覆盖 **90/90 = 100%**；安全 6 项无 P0/P1；性能基线 5 轮 CV<3%（<5% 目标）。
- **已改进**：
  1. `tests/math/test_rand.cpp:639-682` 新增 `RunSpanChecks()`（14 条断言），补 `span` 成员直接覆盖；
  2. `docs/modules/infra-usage.md` 基线数字从 15:44 版的「6 处 / 6 文件」更正为「10 处 / 7 文件」（2026-11-18 15:52 实测），并在第 3 节补纯计算模块豁免。
- **未修**：§1 的 P2-1/P2-2（性能：inline/LTO，属另一批）；P3-5/6/7 已在大任务 4 收尾轮处置（见 §1.3）。
- **未做项（含原因）**：
  1. `docs/modules/math.md` 缺失 —— 不在本轮文件所有权内，建议下轮补；
  2. rand 性能只跑 1 轮 —— 35 分钟预算内优先保覆盖矩阵；math 已 5 轮；rand 数字仅作量级参考；
  3. 变异测试（L6，改坏→红→还原）—— 需要改 `src/math`，本轮只读；
  4. `perf stat`/`callgrind` —— WSL2 `perf_event_paranoid=2` 无权限，热点引用既有 LTO 实测与代码注释。
- **建议下一轮**：建 `docs/modules/math.md`；把 `Max`/`Min` inline 进 hpp；`go2cpp_math` 开 LTO 并复测 1.4× 差距。

## 9. B4 阶段补测（2026-11-27，HEAD `5162afa`）

> 本轮只改 `tests/math/**` 与本报告；`src/math/math.cpp` 仅在变异时临时改并已还原（`git diff` 为空）。

| 类别 | 状态 | 证据（命令 + 数字） |
|---|---|---|
| ① 1e6 压测 | ✅ | `tests/math/test_math.cpp:1183-1185` 的 1e7 次 sqrt/exp/log 基准本轮复跑：`.build-b4/math_test` **failures=0，wall=1.12s**（含 3 组 1e7 迭代）。 |
| ② 10 万随机 | ✅ | 既有 32 处随机各 10 万次对拍（max_ulp=0）；新增固定种子边界随机 **100,000** 个位模式（含 NaN/±Inf/±0/次正规数，31,392 个特殊值），`Modf/Frexp/Ldexp/Sqrt/Abs` 不变量 **0 失配**。 |
| ③ ≥3 场景 | ✅ | 既有 `test_math.cpp` 8 个场景；本轮新增蒙特卡洛 π（200,000 采样，π=3.1452）与固定种子序列复现（seed=42，first=359）。 |
| ④ 混合+变异 | ✅ | 新增 `tests/math/test_math_b4.cpp`：8 线程并发全局 `rand::Intn/Float64`，2 线程提前退出；**350,000** 次调用、越界 0；慢观察线程每 100 次 sleep 20µs；`Intn(0)`/`Intn(-1)` **2,000** 次非法参数全部抛异常（部分失败）。实测 **checks=9 failures=0**。变异：`src/math/math.cpp` 的 `Modf(±Inf)` 小数部分改为 `0.0` → 边界断言红（**mismatches=12,737**，进程非 0 退出）；还原后绿（checks=9/failures=0）。 |

- 复跑命令：`g++ -O2 -std=c++17 -pthread -Iinclude tests/math/test_math_b4.cpp src/math/*.cpp -o .build-b4/math_b4 && ./.build-b4/math_b4`

## 测试回滚（2026-11-29）：bench2 inline 比值门禁抗噪

**C68 `go2cpp_math_test`（Test #71）**：`-j2` 全量时 bench2 的 Max/Min/Sqrt inline 比值单次测量抖动（轮间 CV 5–8%），一次超标即触发 1.20x 门禁（历史 1.35 s Failed，直接跑 failures=0）。修：`tests/math/test_math.cpp`（RunBenchmarks）新增 `repeat_inline_ratio`——每项做 3 次独立测量（每次内部 7 轮中位）后取中位，阈值 1.20x（GCC）/1.40x（MSVC）不变，等价于「允许 1 次超标」。**证据**：10 连跑 **10/10**（1.56–1.62 s，failures=0，inline ratios Max/ref≈1.00x、Min/ref≈1.01x、Sqrt/ref≈0.96x）；变异（中位返回 0）`failures=3` 红（Max/Min/Sqrt inline 三项均报）→ 还原 failures=0 绿。

## 10. 九阶段重滚（2026-11-29，HEAD `98020c9`）

> 本轮：①调研 ②差距 ③二次滚动 ④开发 ⑤三件套①（部分）。只改 `src/math/**`、
> `include/go2cpp/math/**`、`tests/math/**`、`docs/research/math-*.md` 与本报告；
> `src/json/**` 属另一 agent，未触碰（`git status` 仅见其 `src/json/writer.cpp` 修改）。

### 10.1 架构（分层 / 所有权 / 拷贝 / 扩展点）

| 层 | 位置 | 职责 |
|---|---|---|
| L1 调用方 | 任意 TU | 直接 `go2cpp::math::*`，无 DSO 边界（2026-11-18 P2 已 inline） |
| L2 语义层 | `math.hpp:529/558`（Max/Min 位实现）、`:584-631`（26 个 libm 转发） | Go 语义修正：+Inf 优先 NaN、±0 符号、Modf/Frexp 特殊值 |
| L3 批量向量层（本轮新增） | `math.hpp` 的 `MaxArray/MinArray` → `math.cpp` 的 AVX2/SSE2/标量三层 | 1e6 级数组逐元素 Max/Min，语义 = 标量逐位 |
| L4 后端 | glibc libm；`detail::FdlibmExp/Log`（`exp_log.cpp:157/237`，仅 MinGW）；`sqrtsd` | 初等函数实现 |
| 旁支 | `rand.hpp` / `rand.cpp` | xoshiro256** + splitmix64，全局锁单例 |

依赖方向 L1→L2→L4，L3 只依赖 L2；无反向依赖，无 error/runtime 依赖。

| 对象 | 所有者 | 借用方 | 失效条件 |
|---|---|---|---|
| 常量 `Pi/E/...`、`InfConstant` | 编译期（`inline constexpr`） | 全部调用方 | 永不失效 |
| `MaxArray/MinArray` 的 `x/y/out` | 调用方 | 函数只借用本次调用 | 返回即失效；`out` 可与 x/y 别名，不可部分重叠 |
| `ModfResult/FrexpResult` | 调用方（值返回） | — | — |
| rand 全局 `Rand` | `rand.cpp:92-112` 泄漏式单例 | 全局函数 | 进程退出（不析构） |
| 局部 `Rand` | 调用方 | — | 作用域结束 |

拷贝次数：标量 API **0 次堆分配、0 次拷贝**；批量 API 只写调用方 `out`，内核无分配。
扩展点：新增一个批量运算 = 声明 1 处 + 实现 1 处 + 测试 1 处；换标量 libm 后端仍 27 处
（26 转发 + `cmake/Go2CppModules.cmake:330-333` 链接 1 处），本轮未恶化。

### 10.2 objdump 指令数（`g++ 13.3 -O3`，probe TU，当前 HEAD）

| 函数 | 指令数 | 关键指令 | 结论 |
|---|---|---|---|
| `Sqrt`（`probe_sqrt`） | **8**（含 endbr64/nop 对齐；核心 6） | `pxor`+`ucomisd`+`ja`（负值分支）+`sqrtsd`+`ret` | `sqrtsd` 命中，1.00× 是同指令 + errno 分支 |
| `Max`（`probe_max`） | **37** | `movabs 0x7ff0…/0x7fff…` 位比较 + 分支 | 无 PLT，inline 生效 |
| `Min`（`probe_min`） | **35** | 同 Max | 同上 |
| `MaxArray`（`probe_max_array`） | 2（尾调用） | 批量实现 out-of-line | 1e6 元素摊薄后 2.6× |

`.build-math9/libgo2cpp_math.so` 含 `vmaxpd`/`vminpd` 各 2 处（AVX2 内核）、
`maxpd`/`minpd` 各 4 处（SSE2 内核）。

### 10.3 18 类前 5 类（⑦，含物理下限）

| # | 类 | 本模块 | 参考/下限 | 结论 |
|---|---|---|---|---|
| 1 | 平方根 | `Sqrt` | `sqrtsd` 单指令（musl/glibc/Eigen 一致） | 1.00×，物理下限 |
| 2 | 指数 | `Exp`/`Exp2` | glibc fdlibm 5 项多项式（`e_exp.c`） | 0.99× |
| 3 | 对数 | `Log`/`Log2`/`Log10` | glibc `e_log.c` fdlibm | 1.00× |
| 4 | 幂 | `Pow` | glibc `e_pow.c` 两阶段（log2/exp2） | 转发即 libm，未单列基准 |
| 5 | 最值 | `Max`/`Min` | `maxpd` / 位比较；批量 `vmaxpd` | 0.56×/0.53×；批量 2.6×/2.3× |

### 10.4 基准（`taskset -c 2`，7 轮中位，loadavg 0.5–0.7）

| 函数 | ours ns/op | ref（libm）ns/op | 比值 | ≤1.1× |
|---|---|---|---|---|
| Max | 0.954 | 1.702 | 0.56× | ✅ |
| Min | 0.935 | 1.751 | 0.53× | ✅ |
| Sqrt | 2.124 | 2.125 | **1.00×** | ✅（历史 1.01× 在 CV 2.7% 内） |
| Exp | 3.571 | 3.621 | 0.99× | ✅ |
| Log | 3.145 | 3.146 | 1.00× | ✅ |

批量（1e6 元素，`MaxArray`/`MinArray` vs 同语义标量循环，7 轮中位）：
Max **2.25–2.87×**、Min **1.82–2.54×**（多次运行区间），逐位 0 失配。

### 10.5 2 库 × 5 维（⑮）：glibc libm vs Go 1.27.1 `math`

| 函数 | C++ ours ns/op | Go `math` ns/op（best of 5，20M 次） | C++/Go |
|---|---|---|---|
| Sqrt | 2.124 | 1.748 | 1.22× |
| Exp | 3.571 | 4.931 | 0.72× |
| Log | 3.145 | 6.169 | 0.51× |
| Max | 0.954 | 2.440 | 0.39× |
| Min | 0.935 | 2.374 | 0.39× |

C++ 4/5 项不慢于 Go；唯一慢项 Sqrt 源于 `std::sqrt` 的 errno 负值分支（10.2），
Go 内联为无分支 `SQRTSD`。追平可改用 `__builtin_sqrt`/`_mm_sqrtsd`（Go 语义本无 errno），
本轮不改：1.00× vs libm 已达标，且影响所有调用方。

### 10.6 10 万随机 + 变异（L3/L6）

- `RunArrayChecks`（`tests/math/test_math.cpp`，已注册 CMake）：固定种子 42，
  10 万对随机位模式 + 121 特殊值组合，`max_mismatch=0 min_mismatch=0`（按位比较，
  含 NaN payload）；n=0..17 尾部与原地（out==x）0 失败。
- 变异：AVX2 `Max` 的 `+Inf` 覆盖由 `pos_inf` 改为 `qnan` → `max_mismatch=21`、
  `failures=2`、exit=1；还原 → `max_mismatch=0`、`failures=0`、与 HEAD 逐字节一致。

### 10.7 本轮未做 / 风险

- ⑥ 真 PMU 未做：`perf_event_paranoid=2`、无 CAP_PERFMON（E 类）；cachegrind 本轮未跑。
- ⑦ 只补 18 类前 5，其余 13 类未覆盖；⑫ 混合负载未扩（`test_math_b4.cpp` 仍未注册 CMake）。
- 风险：`MaxArray/MinArray` 为新增 public API（API 数 90→92），已逐位对拍；
  回滚 = revert `98020c9`，标量 API 与既有调用方不受影响。


## B 组正确性收尾复核（2026-11-30）

- §1.1 的 #3/#4 已修、#5/#6/#7 已由大任务 4 收尾（§1.3）；#1/#2 为性能项（inline 化），不属于正确性缺陷，本轮不动以免性能回退。
- 验证（本轮 Release）：`go2cpp_math_test` failures=0、`go2cpp_rand_test` 退出期探针 ok。无新增缺陷。

