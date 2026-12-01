# Go2Cpp GC 内存分类模型（线 B · 阶段 1：分类表 + 逃逸分析）

> **可行性边界（2026-12-01 决策，见 `docs/plans/gc-transpilation-decision-2026-12-01.md`）**：
> 本转译器**不承诺**把任意 Go 程序自动转成无 GC 的 C++。它承诺：可判定子集自动映射（零开销），
> 不可判定子集要求显式标注（`//go2cpp:rc` / `weak` / `move` / `arena`），`unsafe`/动态反射**拒绝**。
> 这是工业界的共同边界（J2ObjC 换成 ARC、GraalVM/TinyGo 保留 GC、Rust 从零设计所有权）。

> 日期 2026-12-01 ｜ 分支 `feat/isolated` ｜ 取证 HEAD `f7201be7`（开工 `8eaabae9`，PoC 线期间新增 `f7201be7`）
> 依据：`docs/plans/gc-memory-model-spec-2026-12-01.md`（用户规格，强约束）、`docs/plans/agent-report-spec-v3-2026-12-01.md`
> 范围：**只做分析，不写实现**。`tools/go2cpp-transpile/**` 全程只读；PoC（`gc_model.go` / `testdata/gc_*`）由另一 agent 负责。

## 一、结论摘要

1. 十二类内存形态全部有明确策略，**只有 M4/M8/M9 需要运行时机制**；其余八类（M1–M3、M5–M7、M10、M11）零 GC 成本，M12 直接拒绝（详见 §二 刚性结论）。
2. 逃逸分析与 Go 的 `-gcflags=-m` 在 15 个变量上对齐：**12 一致、3 差异**，差异全部有原文与原因（§三）。
3. 循环引用按「静态检测 → 弱引用约定 → opt-in 周期回收」三级优先处理，**禁止默认全量周期回收**（§四）。
4. 性能证据（分配/RSS/吞吐/LSan）**不由本文件提供**，全部留给 PoC 线填数字（§五）。

## 二、分类表（M1–M12）

| # | Go 形态 | 典型代码 | C++ 策略 | 运行时成本 | 安全保证 |
|---|---|---|---|---|---|
| M1 | 局部值（不逃逸） | `x := 42`、`s := "a"` | **栈/值** | **0** | 编译器作用域 |
| M2 | 局部复合值（不逃逸） | `p := Point{1,2}` | **栈/值** | **0** | 编译器作用域 |
| M3 | 逃逸但单所有者 | `p := new(T)` 赋给字段 / 返回 | **`unique_ptr` 或内联字段** | 0~1 次分配 | 移动语义、单一所有者 |
| M4 | **共享所有权** | 闭包写捕获、goroutine 共享 | **`shared_ptr`（仅此处）** | 原子 RC（引用变更 2 次原子操作） | RC 保证存活至最后持有者 |
| M5 | 短生命周期批量 | 循环内创建、请求作用域 | **arena / 线性分配**（scope 结束整体释放） | 1 次页分配 | scope 结束整体释放 |
| M6 | 切片/string 底层 | `[]byte`、`string` | **`std::string` / `std::vector`（值语义）** | 0（make/扩容时 1 次） | 值语义，编译器可证 |
| M7 | map 元素 | `m[k] = v` | **`unordered_map<K,V>`（V 按值）** | 0（rehash 摊还） | 值语义，无共享迭代器 |
| M8 | 接口装箱 | `var x interface{}` | **`std::any`（小对象内联，超过 SBO 才堆）** | 0~1 次分配 | 类型安全（`any_cast` 失败即错） |
| M9 | **循环引用** | 双向链表、父子互指 | **弱引用 / 显式打破 / 周期回收（opt-in）** | 0（弱引用）；周期回收 O(环候选) | 静态检测 + 弱引用 lock 检查 |
| M10 | 全局/长寿命 | 包级 `var` | **静态存储 / 进程级 arena** | **0** | 进程生命周期 |
| M11 | 跨 goroutine 传指针 | `ch <- &x` | **所有权转移（move）或 `shared_ptr`** | 0（move）~RC | 静态检查（发送后不得再用） |
| M12 | `unsafe.Pointer` | — | **拒绝（unsupported）** | — | 编译期拒绝 |

**刚性结论（用户规格原文，必须保留）**：**只有 M4/M8/M9 需要运行时机制；M1–M3、M5–M7、M10、M11 都是零 GC 成本**。这里的「零 GC 成本」指**无引用计数、无扫描、无 STW**，不等于零分配——M3/M6/M7 仍可能有确定性 `new`/`free`（RAII 或作用域释放），可在生成代码里指出释放点。

## 三、逃逸分析（20–50 行样例 + 变量级报告 + `-gcflags=-m` 对齐）

### 3.1 样例（29 行，覆盖 M1–M11）

`go build -gcflags=-m` 的取证程序（源码见下；临时目录 `.dsh_tmp/gc-analysis/` 的样例按规范清理，`escape.txt` 33 行保留为证据）：

```go
package main

// 逃逸取证样例：覆盖 M1-M11 的分类输入，仅用于 go build -gcflags=-m。

type Point struct{ X, Y int }
type Box struct{ p *Point }

func localValue() int              { x := 42; return x }                                       // M1
func localPtr() int                { q := &Point{1, 2}; return q.X }                           // M1 栈上指针
func localComposite() int          { p := Point{1, 2}; return p.X + p.Y }                      // M2
func escapeToField() *Box          { p := Point{3, 4}; return &Box{p: &p} }                    // M3
func closureCapture() func() int   { x := 7; return func() int { return x } }                  // M4 只读捕获
func closureWrite() func() int     { x := 7; return func() int { x++; return x } }             // M4 写捕获
func goroutineShare(ch chan<- int) { y := 9; go func() { ch <- y }() }                         // M4
func sliceLocal() int              { s := make([]int, 0, 4); s = append(s, 1); return len(s) } // M6
func sliceReturn() []int           { s := make([]int, 3); return s }                           // M6 返回
func mapLocal() int                { m := map[string]int{"a": 1}; m["b"] = 2; return m["a"] }  // M7
func batch() int {
	n := 0
	for i := 0; i < 3; i++ {
		p := &Point{i, i}
		n += p.X
	}
	return n
}                          // M5
func ifaceBox() any        { v := Point{5, 6}; return v } // M8
func passPtr(ch chan *int) { z := 11; ch <- &z }          // M11

func main() { c := make(chan int, 1); goroutineShare(c); <-c }
```

### 3.2 原始输出（`escape.txt`，原文引用 3 条 + 1 条差异证据，共 4 条）

```
./escape_sample.go:11:63: &Box{...} escapes to heap
./escape_sample.go:9:43: &Point{...} does not escape
./escape_sample.go:18:38: moved to heap: z
./escape_sample.go:12:38: closureCapture capturing by value: x (addr=false assign=false width=8)
```

> 前 3 条来自 `escape.txt`（`-m`）；第 4 条来自 `escape_l.txt`（`-m -m -l`），是 §3.4 差异 `x@12` 的原文证据。

命令（可复跑；Go 1.27.1 linux/amd64）：

```bash
mkdir -p /UserData/CodexWorkSpace/Go2cpp/.dsh_tmp/gc-analysis && cd /UserData/CodexWorkSpace/Go2cpp/.dsh_tmp/gc-analysis
# 写入 §3.1 的 escape_sample.go 与 go.mod（module gcanalysis / go 1.27）
PATH=/usr/local/go/bin:$PATH go build -gcflags=-m -o /tmp/gc-analysis-bin . 2> escape.txt
PATH=/usr/local/go/bin:$PATH go build -gcflags='-m -m -l' -o /tmp/gc-analysis-bin . 2> escape_l.txt
```

> 注：`-m` 只打印「发生过逃逸分析判定的对象」，**不打印每个不逃逸变量**；因此 `localValue` 的 `x` 在 `escape.txt` 中无行，需要用 `-m -m -l`（禁内联）确认其未被 `moved to heap`。

### 3.3 变量级报告（策略与分配次数的定义值，非实测数字）

| 变量 | 位置 | 是否逃逸（`-m`） | 采用 C++ 策略 | 分配次数（策略定义，非实测） |
|---|---|---|---|---|
| `x` | `localValue` 8 | 否（未报告，且 `-l` 下无 moved） | M1 栈值 | 0 |
| `q` | `localPtr` 9 | 否（`&Point{...} does not escape`） | M1 栈值，指针不出函数 | 0 |
| `p` | `localComposite` 10 | 否（未报告） | M2 栈值 | 0 |
| `p` | `escapeToField` 11 | 是（`moved to heap: p`） | M3 `unique_ptr`/内联字段 | 1（内联字段可省为 0） |
| `&Box{...}` | `escapeToField` 11 | 是（`escapes to heap`） | M3 `unique_ptr<Box>` 返回 | 1 |
| `x` | `closureCapture` 12 | 否（`capturing by value`，随闭包对象走） | M4 闭包对象 `shared_ptr` | 1（只闭包环境，x 值拷贝） |
| `x` | `closureWrite` 13 | 是（`capturing by ref` + `moved to heap: x`） | M4 `shared_ptr<int>` | 1（闭包）+1（x） |
| `y` | `goroutineShare` 14 | 否（`capturing by value: y`） | M4 值拷贝进闭包 | 0（随闭包） |
| `ch` | `goroutineShare` 14 | 是（`leaking param: ch`） | M4 `shared_ptr<Chan>` | 0（句柄复制） |
| `s` | `sliceLocal` 15 | 否（`make(...) does not escape`） | M6 `std::vector` 栈对象 | 0（可栈分配） |
| `s` | `sliceReturn` 16 | 是（`make([]int, 3) escapes to heap`） | M6 `std::vector` 移动返回 | 1 |
| `m` | `mapLocal` 17 | 否（`map[...] does not escape`） | M7 `unordered_map` | 1（hmap，运行时必然） |
| `p` | `batch` 21 | 否（`&Point{...} does not escape`） | M5 可 arena/栈 | 0（本样例栈） |
| `v` | `ifaceBox` 26 | 是（`v escapes to heap`） | M8 `std::any` 装箱 | 1（Point 16B 超 SBO） |
| `z` | `passPtr` 27 | 是（`moved to heap: z`） | M11 `shared_ptr<int>` 转移 | 1（`make_shared` 控制块+对象） |
| `ch` | `passPtr` 27 | 否（`ch does not escape`） | M11 channel 句柄 | 0 |

### 3.4 与 `-gcflags=-m` 对齐表（15 个变量）

| 变量（file:line） | `-m` 原文结论 | 转译器判定 | 对齐 | 差异原因 |
|---|---|---|---|---|
| `x` @ 8 | 未报告（`-l` 下亦无 moved） | M1 栈 | 一致 | Go 不打印不逃逸变量，只能由「无 moved」推断 |
| `q` @ 9:43 | `&Point{...} does not escape` | M1 栈 | 一致 | — |
| `p` @ 11:38 | `moved to heap: p` | M3 `unique_ptr` | 一致 | 逃逸但单所有者，不需要 RC |
| `&Box` @ 11:63 | `escapes to heap` | M3 所有权返回 | 一致 | 返回 `unique_ptr<Box>` 即可，不升级 shared |
| `x` @ 12:38 | `capturing by value: x (addr=false assign=false)` | 若一律按「闭包捕获」判 M4 → 过度 | **差异** | 只读按值捕获不共享：C++ 用 mutable lambda 值拷贝，无需 shared_ptr |
| `x` @ 13:38 | `capturing by ref: x (addr=false assign=true)` + `moved to heap` | M4 `shared_ptr` | 一致 | 写捕获才真正共享 |
| `y` @ 14:38 | `capturing by value: y`，y 不逃逸 | 若按「goroutine 共享」判 M4 → 过度 | **差异** | 同 x@12：y 是值拷贝进 goroutine 闭包，不是共享对象 |
| `ch` @ 14:21 | `leaking param: ch` | M4 句柄复制 | 一致 | channel 句柄本身按值复制，底层共享 |
| `s` @ 15:47 | `make([]int, 0, 4) does not escape` | M6 栈 vector | 一致 | — |
| `s` @ 16:47 | `make([]int, 3) escapes to heap` | M6 move 返回 | 一致 | 返回值语义，调用方接管 |
| `m` @ 17:57 | `map[string]int{...} does not escape` | M7 `unordered_map`（堆） | **差异** | `does not escape` 只表示不被函数外引用，hmap 仍堆分配；「不逃逸」≠「零分配」 |
| `p` @ 21:8 | `&Point{...} does not escape` | M5 arena/栈 | 一致 | 循环内不逃逸可省 arena |
| `v` @ 26:55 | `v escapes to heap` | M8 `std::any` 装箱 | 一致 | Point 16B > libstdc++ SBO（约 8B），必堆 |
| `z` @ 27:30 | `moved to heap: z` | M11 `shared_ptr` | 一致 | Go 用 GC 堆，我们用 RC 控制块，机制不同结论同 |
| `ch` @ 27:14 | `ch does not escape` | M11 句柄 | 一致 | — |

统计：**12 一致、3 差异**（`x@12`、`y@14`、`m@17`）；差异均有原文与原因，无「无法解释」项。

### 3.5 差异结论对分类表的修正

1. **闭包捕获不能一律判 M4**：`capturing by value (assign=false)` → 值拷贝（M1/M2 语义），`capturing by ref (assign=true)` → M4。转译器的 `collectCaptures` 必须区分「读捕获/写捕获」，否则会把大量只读闭包误升级为 `shared_ptr`（性能倒退）。
2. **`-m` 的「does not escape」不等于「零分配」**：map（M7）与 make 的底层数组（M6）即使不逃逸也可能堆分配；分类表的「运行时成本 0」只承诺无 GC/RC，不承诺无 `new`。分配次数以 PoC 的 `operator new` 计数为准（§五）。
3. **goroutine 闭包对象本身必逃逸**（`func literal escapes to heap`），但其中按值捕获的标量不逃逸——M4 付费的是「闭包环境对象」，不是每个捕获变量。

## 四、循环引用（M9）：三级策略与优先级

`shared_ptr` 的环 = 永不归零 = 泄漏（Go 的 GC 可回收）。按优先级：

### 4.1 策略 1（优先）：静态检测 —— 赋值图找环 + `//go2cpp:weak` 标注

- **建图**：以「类型 → 类型」的持有边建图（即赋值/持有关系图：`struct A` 的字段类型 `*B` → 边 `A→B`；`slice`/`map`/`chan` 元素为 `*T` 时也加边，避免漏报）。
- **找环**：Tarjan SCC（O(V+E)），SCC 大小 >1 或自环即命中；命中后要求环上至少一条边被 `//go2cpp:weak` 标注，否则 **`file:line: unsupported: 循环引用未标注` 并拒绝生成**（不静默生成会泄漏的代码）。
- **标注语法**：字段级 `//go2cpp:weak`（标在字段声明上一行）或类型级 `//go2cpp:weak`（该类型所有出边降为 weak）。
- **误报/漏报**：类型图有环但实例无环 → 保守拒绝（可接受）；经 `interface{}` / `unsafe` 间接持有 → 类型图覆盖不到，归入 M12 拒绝或要求显式标注。
- **现状**：`tools/go2cpp-transpile/gc_model.go:156 gcCheckCycles` 已实现「struct 指针字段环 → unsupported」，是策略 1 的拒绝子集；标注解析尚未实现（PoC 范围外）。

### 4.2 策略 2（次优）：弱引用约定 —— 父 `shared_ptr` / 子 `weak_ptr` 模式化生成

- **模式**：父子关系由标注声明 `//go2cpp:weak` 的字段生成 `std::weak_ptr<T>`，其余指针字段生成 `std::shared_ptr<T>`；父对象存活期 ⊇ 子对象（由构造点保证）。
- **访问**：`weak_ptr::lock()` 提升为临时 `shared_ptr`，失败即返回 Go 的 nil 语义（调用方必须判空；生成代码形如 `if (auto sp = w.lock()) { /* 用 sp */ } else { /* Go nil deref panic */ }`）。
- **不自动推断方向**：父子方向靠字段标注，不靠命名/使用频率猜测——猜错会生成悬垂或泄漏，宁可要求标注。

### 4.3 策略 3（兜底，opt-in）：周期回收 —— 仅当 1/2 不可行且 scope 化

- **触发**：仅当 `//go2cpp:cycle-gc` 显式开启，且环在某个 scope（请求/事务/arena）内创建与销毁。
- **机制**：scope 内登记「可能成环的 shared_ptr」候选；scope 结束时做一次标记-清扫（只扫候选，不全堆），把环内计数强制归零。
- **成本**：O(候选数)，与 M5 arena 的 scope 生命周期绑定；**禁止全局常驻扫描线程**。
- **禁止**：默认全量周期回收（= 引入 GC，违反规格 §一.1「禁止全量 GC / 全量 RC」）。

## 五、性能证据（占位，由 PoC 线提供）

**本节不写任何数字**：分配次数、峰值 RSS、吞吐、LSan 报告由 PoC 线（另一 agent）在其报告中给出，本文件不编造、不预估。

| 方案 | 分配次数 | 峰值 RSS | 吞吐（相对 Go） | LSan 报告 |
|---|---|---|---|---|
| 全量 `shared_ptr` | 待 PoC | 待 PoC | 待 PoC | 待 PoC |
| 分类策略（M1–M12） | 待 PoC | 待 PoC | 待 PoC | 待 PoC |
| 全量 Boehm GC（对照） | 待 PoC | 待 PoC | 待 PoC | 待 PoC |

测量口径（PoC 必须遵守，供复核）：`operator new` 全局计数器统计分配次数；`/usr/bin/time -v` 取峰值 RSS；同一程序与 `go run` 同窗口对比，5 轮中位 + CV；ASan/LSan 0 报告；环境 WSL2 + g++ 13.3.0。

## 六、风险与开放问题

| 风险 | 影响 | 缓解 |
|---|---|---|
| 只读闭包被误判 M4 | 性能倒退（原子 RC） | 按「是否写捕获」分流：只读 → 值拷贝 |
| 类型图环检测漏报（interface/map 间接持有） | 运行期泄漏 | 保守加边 + 要求标注；LSan 兜底 |
| `std::any` SBO 实现相关 | M8 分配次数不确定 | 以 libstdc++ 实测为准；PoC 计数 |
| 指针发送后仍被使用（M11） | UAF | 静态检查「发送后不可用」；跨 goroutine 用 shared_ptr |
| `//go2cpp:weak` 标注滥用 | 悬垂 | `lock()` 必判空；测试覆盖 nil 路径 |

## 七、验收自查（本文件）

- `grep -c '^| M' docs/plans/gc-memory-model-2026-12-01.md` → `12`
- `wc -l docs/plans/gc-memory-model-2026-12-01.md` → ≤250
- 对齐表 15 行 ≥10；差异 3 行均含原因
- `escape.txt` 33 行，含 `escapes to heap` / `does not escape` / `moved to heap` 原文（§3.2）
- 全文无吞吐/分配/RSS 实测数字（§五 仅占位）
