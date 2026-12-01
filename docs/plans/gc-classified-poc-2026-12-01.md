# GC 分类内存模型 PoC（线 B · 阶段 3：六类最小场景）

> 分支 `feat/isolated` ｜ 开工 HEAD `0b01501d` ｜ PoC commit `5d91f60c` ｜ 规范：`docs/plans/gc-memory-model-2026-12-01.md`（A2 分类表 + §3.3 变量级策略 + §4 M9 三级策略）
> 产物：`tools/go2cpp-transpile/gc_model.go`（分类分派）、`testdata/mem_m*`（六类 + M4 只读/双写回归）、`run_golden.sh`（278 checks）、`scripts/gc_classified.sh`（分配/LSan）
> 本文所有数字由 `scripts/gc_classified.sh` 产出、可原样复跑；快照 2026-12-01，loadavg 0.73。

## 1. 结论

- **不再全量 shared_ptr**：M1/M2 栈值、M3 `unique_ptr`（move 进字段）、M4 才 `shared_ptr`、M5 `pmr` arena、M9 生成期拒绝，五条分派全部落地并有 golden 断言。
- **六类分配**：M1=0、M2=0、M3=2（`-O0` 策略值；`-O2` 被编译器消除为 1）、M4=2、M5=1（arena 首块 1088B）、M9 生成期拒绝（0 产物）。
- **安全**：M1–M5 的 ASan/LSan 全部 **0 报告**；M9 刻意泄漏对照 `cycle_leak` 被 LSan 检出 80B/2 objects（单独标注，不算失败）。
- **回归**：`run_golden.sh` 218 → 259 → **278 checks / 0 failures**（阶段 4 补 `mem_m4_ro`/`mem_m4_shared` 两用例 + 7 条断言，共 +19）；旧 259 全过（gc_ptrs 仍全 M4，产物形态与旧 shared_ptr 模型一致）。

## 2. 六类分配次数表

| 类 | 用例 | 生成策略 | new@-O0 | new@-O2 | go run diff | LSan |
|---|---|---|---|---|---|---|
| M1 | `mem_m1` | 栈上值 `std::int64_t x = 42` | **0** | 0 | 空 | 0 报告 |
| M2 | `mem_m2` | 栈上复合值 `Point p = Point{1,2}` | **0** | 0 | 空 | 0 报告 |
| M3 | `mem_m3` | `unique_ptr` + `std::move` 进 `unique_ptr` 字段 | **2** | 1 | 空 | 0 报告 |
| M4 | `mem_m4` | 写捕获 `shared_ptr<int64>`；只读捕获值拷贝 | **2** | 2 | 空 | 0 报告 |
| M4-RO | `mem_m4_ro` | 只读捕获值拷贝 `[base]`，产物 0 个 `shared_ptr` | **0** | 0 | 空 | 0 报告 |
| M4-SH | `mem_m4_shared` | 两个闭包写同一变量：`make_shared` 1 次 + 3 个 `std::function` 环境 | **4** | 4 | 空 | 0 报告 |
| M5 | `mem_m5` | `monotonic_buffer_resource` 线性分配 | **1** | 1 | 空 | 0 报告 |
| M9 | `mem_m9` | 生成期 `unsupported: 循环引用 M9`，不落盘 | — | — | 不适用（负向） | 不适用 |

口径：`operator new` 全局计数桩（复用 D1 的 `testdata/gc_alloc/new_counter.cpp`）；`-O0` 给策略定义值（`unique_ptr` 分配不会被消除），`-O2` 给优化后实际值。M4 的 2 = 写捕获 `make_shared` 1 + `std::function` 闭包环境 1（只读捕获 0，SBO 内联）。M5 的 1 = arena 首块（1088B），5 次 `new_object` 不再单独分配。

## 3. 核心判断

### 3.1 M4 只读捕获为什么值拷贝

`-gcflags=-m` 对 `makeAdder(base int)` 的输出是 `capturing by value: base (addr=false assign=false)`：闭包只需要快照，不存在「第二个持有者观察到写入」的语义。因此 C++ 生成 `[base]` 值捕获——0 分配、0 原子 RC；升级 `shared_ptr` 只会多 1 次 `make_shared` 且语义上无收益。判定按「闭包内是否对变量赋值」分流（与 `assign` 位一致）：写捕获才装箱 `shared_ptr`。变异验证：把写捕获改回值拷贝后，`gc M4 write-capture shared` 断言即红。

回归固化（阶段 4，2026-12-01）：`mem_m4_ro` 用 `-gcflags='-m -m -l'` 固化 `main capturing by value: base (addr=false assign=false)`，产物是 `[base]`、`grep -c shared_ptr` = **0**、operator new 计数 **0**（-O0/-O2 同，ASan/LSan 0 报告）；
`mem_m4_shared` 用两个闭包写同一 `x`，`-m` 固化 `capturing by ref: x (addr=false assign=true)`，产物是 `make_shared<int64>(0)` 一次装箱 + 2 个写 lambda/1 个读 lambda 各捕获 shared_ptr 拷贝，new=**4**、输出与 `go run` 一致（ASan/LSan 0 报告）。

### 3.2 M5 arena 最小实现放弃什么

`std::pmr::monotonic_buffer_resource` 只在函数 scope 末整块释放：**放弃逐对象析构**（生成期 `checkTrivial` 拒绝含指针/string 字段的 struct）、**放弃提前 free**（对象生命周期被拉长到函数返回）、**放弃跨 scope 逃逸**（被 return/捕获/存字段的变量判 shared/unique，不走 arena）、**放弃精确容量**（5 个 Point=80B 仍占首块 1088B）。线程安全 arena 未做（PoC 单线程）。

### 3.3 M9 标注解析没做，泄漏兜底

`//go2cpp:weak` 标注解析**未实现**：`gcCheckCycles` 命中 struct 指针字段环即 `unsupported` 拒绝，不生成会泄漏的代码（`mem_m9`/`gc_cycle` 两个负向用例）。兜底顺序：① 生成期拒绝（已生效）；② 类型图覆盖不到的间接持有（`interface{}`/map 元素）仍可能泄漏——用 ASan/LSan 检出（`cycle_leak` 实测 80B 被检出）；③ A2 §4.3 的 `//go2cpp:cycle-gc` opt-in 周期回收**未实现**，当前只能靠 LSan 发现、不能自动回收。

## 4. 哪类仍可能泄漏 / 怎么兜底

| 类 | 泄漏场景 | 兜底 |
|---|---|---|
| M4 | 闭包互相捕获成环（类型图看不到闭包环境） | LSan；当前 PoC 只支持一层闭包，不构成环 |
| M5 | arena 不调析构，非 trivial 字段会泄漏 | `checkTrivial` 生成期拒绝含 `*T`/`string` 的 struct |
| M9 | 经 `interface{}`/map 间接持有的环检测不到 | 生成期拒绝直接环 + LSan 兜底；weak 标注与 cycle-gc 未做 |
| M3 | `std::move` 后原变量再被使用会变成空指针 | 分析按「move 后是否仍被引用」判定：仍引用则改判 M4 shared，不静默生成空指针 |

## 5. 复跑与变异

```bash
cd tools/go2cpp-transpile && bash run_golden.sh              # 期望 checks=278 failures=0
bash tools/go2cpp-transpile/scripts/gc_classified.sh         # 期望 checks=19 failures=0
GO2CPP_BUILD_DIR=... bash run_golden.sh                      # 可选：额外链接运行（未改）
```

变异（M1 值策略改 shared_ptr 装箱）：`varMode` 让整型值返回 `gcModeBoxed` → M1 分配 **0 → 2**（x、y 各一次装箱），M5 分配 1 → 2（total 装箱），`run_golden.sh` 红 `[FAIL] gc M1 stack value no alloc`（当时 checks=259 failures=1）；还原后回到 259/0（阶段 4 后基线为 278/0）。

阶段 4 变异（只读捕获改装箱）：`scanFuncLit` 的 reads 循环里对非指针标量也置 `sharedVars`/`boxedVars` → `mem_m4_ro` 生成 `std::shared_ptr<std::int64_t> base = make_shared(41)`，`run_golden.sh` 红 `[FAIL] gc M4-RO no shared_ptr` + `[FAIL] gc M4-RO zero alloc (new=2)`（同轮 `mem_m4` 的只读参数装箱后编译失败，`gc syntax-only/link mem_m4` 红）；还原后 278/0。

## 6. 未做项（明确记录，不写成通过）

1. `//go2cpp:weak` 标注解析（M9 策略 1 的放行分支）——PoC 范围外，环一律拒绝。
2. M11 所有权转移：返回**参数**指针按 M4 `shared_ptr` 保守处理，未做 move 语义。
3. M4 的 goroutine/channel 共享仍未做（PoC 无 goroutine 子集）；**同一作用域内两个闭包写同一变量已覆盖**（不再列为未做）：`mem_m4_shared` 用 `make_shared<int64>` 装箱一次、两个写闭包各捕获 shared_ptr 拷贝，new=4、输出与 `go run` 一致。二选一里选「生成 shared_ptr」而不是「拒绝」——拒绝会丢掉合法 Go 程序，且现有分析已能正确共享（只读捕获仍不装箱）。
4. M8 接口装箱（`std::any`）不在本轮六类范围。
5. M3 借用参数优化：函数参数 `*T` 统一 `shared_ptr`，未做 `T*` 借用（避免所有权歧义）。
6. arena 的析构回调/线程安全未做（只支持单线程 trivial struct）。
7. 多闭包**只读**同一变量未单独建例（`mem_m4_ro` 是单闭包；值拷贝语义与闭包个数无关）。
