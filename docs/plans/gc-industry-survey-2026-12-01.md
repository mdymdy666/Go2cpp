# 工业参照调研：Go→非 GC 这条生态位，到底有没有人做成过

> 日期 2026-12-01 ｜ 分支 `feat/isolated` ｜ 开工 HEAD `d037abdc`、落盘 HEAD `5d91f60c`（并行 PoC 提交） ｜ **只读调研，不写实现** ｜ 对照 `docs/plans/gc-memory-model-2026-12-01.md`（M1–M12）
> 抓取窗口 2026-12-01（UTC+8）；每条结论后给 URL，未取得原文的标「未验证」，不据此下结论。

## 一、项目清单

| 项目 | 定位（Go→?） | GC / 内存策略 | 维护状态（2026-12-01） | 与我们生态位相同？ |
|---|---|---|---|---|
| **TinyGo** | Go→LLVM→机器码（MCU/WASM/Linux） | `-gc=conservative`（默认）/`leaking`/`none`，逃逸分析消分配 | 活跃 | 部分：同为 Go→native，但输出机器码、不产 C++ |
| **gollvm** | Go→LLVM（libgo 运行时） | 复用 Go runtime 的并发 GC | 疑似停滞：LLVM 15 分支后无新发布（**未验证**，官方 README 抓取失败） | 否（带 GC） |
| **gccgo** | Go→GCC GIMPLE（libgo） | libgo + Go runtime GC | 维护中（gofrontend 仍在为 GCC 提交，**未逐页抓取**） | 否（带 GC） |
| **llgo（goplus）** | Go 语法→LLVM IR，ABI 对接 C/Python | 默认 **bdwgc**；`-tags nogc` 可关 | 活跃（v0.9.3，2024-07-26） | 最接近：同为 Go→LLVM，但仍默认上 GC |
| **xyproto/go2cpp** | Go→C++20 源码 | 无内存模型，直接映射值语义/容器 | 低活跃（v0.4.0，2024-07-02 最后发布） | **最接近同名生态位**，但自述只支持简单样例 |
| **GopherJS** | Go→JavaScript | 宿主 JS 引擎 GC | 原仓库停滞；第三方 fork 续命（**未验证**） | 否（GC 由宿主提供） |
| **yaegi（Traefik）** | Go 解释器（非转译） | 宿主 Go 的 GC | 活跃（v2） | 否 |
| **c2go（rsc）** | C→Go（**反向**） | 目标语言有 GC | **UNMAINTAINED**（README 原文） | 反向对照，仅证明「翻译器可不做内存模型」 |
| **elliotchance/c2go** | C→Go（通用版） | 同上 | 已归档（**未验证**，仅列名） | 反向对照 |
| **Swift ARC** | 语言级自动引用计数 | ARC + `weak`/`unowned`，**环不回收** | 活跃 | 机制参照（M4/M9） |
| **Objective-C ARC** | 同上（Apple 平台） | ARC + zeroing weak | 活跃 | 机制参照（M4/M9） |
| **Rust** | 所有权/借用 + `Rc`/`Weak` | 编译期检查，必要时显式 RC | 活跃 | 机制参照（M3/M4/M9） |
| **Cyclone** | C 方言，region + 受限别名 | **region**（`rnew`/`rmalloc`）+ RC | 已停止（多年无更新，**未验证**） | 机制参照（M5） |
| **Pony** | actor 语言，引用能力 | 每 actor 的 ORCA 并发 GC | 活跃（**未验证**，教程页抓取失败） | 否（仍有 GC，但把数据竞争消进类型系统） |
| **C++/WinRT** | COM 引用计数投影 | `AddRef`/`Release` + `weak_ref`，弱引用 pay-for-play | 活跃（文档更新 2026-09-19） | 机制参照（M4/M9） |
| **Boehm GC（bdwgc）** | C/C++ 保守 GC，替换 malloc | 保守 mark-sweep | 活跃（8.2.8） | **对照物，禁止进产物** |

## 二、逐项分析
### 2.1 TinyGo：把 GC 做成编译期旋钮，承认逃逸分析消不掉全部分配

TinyGo 不隐藏问题，直接把取舍暴露成三个 `-gc` 档位。官方构建选项原文（2026-12-01 抓取，jsDelivr 镜像 tinygo-site 仓库 `content/docs/reference/usage/important-options.md`）：

> `-gc=none` — "Do not use a memory manager at all. This will cause a link error at every place in the program that tries to allocate memory. The primary use case for this is finding such locations."
> `-gc=leaking` — "Only allocate memory, never free it. This is the simplest allocator possible and uses very few resources while being very portable. ... Larger programs will likely need a real garbage collector."
> `-gc=conservative` — "Simple conservative mark/sweep garbage collector. ... the performance of the collector is highly unpredictable as any allocation may trigger a garbage collection cycle."

其堆分配文档进一步承认，即使有逃逸分析，取局部变量地址、`string`↔`[]byte`、闭包捕获、map、goroutine 启动仍会堆分配；`-print-allocs=.` 就是让人看清这些点。
证据：<https://cdn.jsdelivr.net/gh/tinygo-org/tinygo-site@master/content/docs/reference/usage/important-options.md>、<https://cdn.jsdelivr.net/gh/tinygo-org/tinygo-site@master/content/docs/concepts/compiler-internals/heap-allocation.md>（规范站 <https://tinygo.org/docs/reference/usage/important-options/>，本轮直连超时）。
**机制**：escape analysis 消分配 + 剩余分配交给保守 GC；`leaking` 是「接受泄漏换零回收成本」，`none` 是「编译期/链接期拒绝分配」。
**对我们的意义**：`-gc=none` 证明了「分配点可静态定位并拒绝」是工业上成立的做法（我们 M12 的拒绝策略同源）；`leaking` 则证明「不回收」也能交付产品，但代价是长跑必炸——我们不做这个取舍，我们做「按形态选所有权」。
### 2.2 llgo（goplus）：默认上 Boehm，提供 `nogc` 开关

llgo README 原文（2026-12-01 抓取，pkg.go.dev v0.9.3 页面）：

> "By default, LLGo implements `gc` based on [bdwgc] (also known as [libgc]). However, you can disable gc by specifying the `nogc` tag. For example: `llgo run -tags nogc .`"

依赖清单里直接写 `bdwgc/libgc 8.0+` 为必需依赖。
证据：<https://pkg.go.dev/github.com/goplus/llgo@v0.9.3>（2026-12-01 抓取）。
**机制**：不做逃逸分类，整语言统一挂保守 GC；`nogc` 只是关掉回收器（分配仍在，语义靠「不回收」兜底）。
**对我们的意义**：这是「最像我们的 Go→LLVM 项目」给出的工业答案——**上 GC**。它反证了：把 Go 语义完整搬到 LLVM 而不做静态分类，默认解就是 Boehm。我们选择的是它没走的那条路。
### 2.3 xyproto/go2cpp：唯一同名 Go→C++20，但没有内存模型

README 自述（2026-12-01 抓取，pkg.go.dev）：

> "Only works with simple code samples, for now."
> "Very few functions from the Go standard library are implemented. The ideal would be to be able to compile the official Go standard library."

TODO 清单里 `chan`/`defer`/`interface`/`go`/`select`/`goto` 全部未完成；输出示例是 `std::tuple`、`std::unordered_map`、`auto`，**没有一处提到指针所有权、循环引用或 GC**。
证据：<https://pkg.go.dev/github.com/xyproto/go2cpp>（2026-12-01 抓取；GitHub 主页 <https://github.com/xyproto/go2cpp> 本轮 fetch 失败）。
**机制**：无机制——只做语法映射，凡涉及逃逸/共享的 Go 特性基本不在支持范围。
**对我们的意义**：同名项目存在，但生态位是「语法 demo 转译器」，不是「可交付的 Go 程序编译」。它不能替代我们的方案，也说明这块地确实空着。
### 2.4 Swift ARC：无 GC 的工业标杆，代价是环必须人工标注

Swift 官方书原文（2026-12-01 抓取）：

> "ARC automatically frees up the memory used by class instances when those instances are no longer needed."
> "the reference counts don't drop to zero, and the instances aren't deallocated by ARC ... causing a memory leak in your app."
> "Use a weak reference when the other instance has a shorter lifetime ... use an unowned reference when the other instance has the same lifetime or a longer lifetime."
> "ARC automatically sets a weak reference to `nil` when the instance that it refers to is deallocated."

证据：<https://cdn.jsdelivr.net/gh/swiftlang/swift-book@main/TSPL.docc/LanguageGuide/AutomaticReferenceCounting.md>（规范站 <https://docs.swift.org/swift-book/documentation/the-swift-programming-language/automaticreferencecounting/>，直连只返回空壳，2026-12-01）。
**机制**：编译期插入 retain/release；环靠 `weak`/`unowned` **由程序员显式打破**；零化弱引用 = 我们的 `weak_ptr::lock()` 语义。
**对我们的意义**：M9 的三级策略（静态检测 → weak → opt-in 回收）与 Swift 的「weak/unowned 必须由人标注」完全同构，只是我们把「标注」前移到编译期环检测，并要求环上至少一条边标注，否则拒绝生成——比 Swift 更严（Swift 是运行期泄漏，我们是编译期报错）。
### 2.5 Cyclone：region 是 M5 的直接先例

Cyclone 官方 wiki 原文（2026-12-01 抓取）：

> "Objects within regions can be created using the following analogous expressions: `rnew(region) expr`, `rmalloc(region, sizeof(type))` ..."
> "The Cyclone library has a global variable `Core::heap_region` which is a handle for the heap region."
> "The only way to create an object in a stack region is declaring it as a local variable."

证据：<http://cyclone.thelanguage.org/wiki/Region%20Allocation/>（2026-12-01 抓取）。
**机制**：显式 region 句柄 + `rnew`/`rmalloc` 把对象分配进指定 region，region 整体释放；配合「受限别名」指针限定（`@fat`/`@thin`/`@notnull`）。
**对我们的意义**：M5「短生命周期批量 → arena/线性分配，scope 结束整体释放」正是 Cyclone 的 region 模型。差别：Cyclone 要求程序员写 `rnew`，我们要求转译器从逃逸/作用域**自动**判定，只在无法判定时才要求标注。Cyclone 已停止维护，不能直接复用实现，只能借模型。
### 2.6 Rust：M3/M4/M9 的机制原型

Rust Book 第 15 章原文（2026-12-01 抓取）：

> "`Rc<T>` keeps track of the number of references to a value to determine whether or not the value is still in use. If there are zero references to a value, the value can be cleaned up ..." ／ "This function is named `strong_count` rather than `count` because the `Rc<T>` type also has a `weak_count` ..."

证据：<https://doc.rust-lang.org/book/ch15-04-rc.html>（2026-12-01 抓取）。
**机制**：默认所有权/借用（零运行时，编译期拒绝）；需要多所有者时显式 `Rc`/`Arc`；打破环用 `Weak` + `upgrade`。
**对我们的意义**：M3（`unique_ptr`）对应 `Box`/move 语义；M4（`shared_ptr`）对应 `Rc`/`Arc`；M9 对应 `Weak`。**关键差异**：Rust 由程序员选类型，我们由编译器按逃逸结果选类型——这是「转译器」相对「语言设计」的天然优势，也是我们必须在分类正确性上更保守的原因（选错不能靠用户改代码修）。
### 2.7 C++/WinRT：弱引用 pay-for-play，正好印证 M9 的成本观

微软官方文档原文（2026-12-01 抓取，页脚 Last updated 2026-09-19）：

> "In general, they're good for breaking cyclic references."
> "It's pay-for-play, in that it doesn't cost you anything unless your object is actually queried for IWeakReferenceSource."
> "Creating a weak reference doesn't affect the reference count on the object itself; it just causes a control block to be allocated."

并用 `if (auto strong_this{ weak_this.get() })` 演示「提升失败即对象已死」。
证据：<https://learn.microsoft.com/en-us/windows/apps/develop/cpp-winrt/weak-references>（2026-12-01 抓取）。
**机制**：COM 引用计数 + `IWeakReferenceSource`/`weak_ref`；弱引用能力按类型可选（`no_weak_ref` 可关）。
**对我们的意义**：直接支撑 M9「弱引用 0 成本、周期回收 opt-in」的分层——弱引用只在真的成环时才付控制块成本，没环的类型不付。我们把这一点做成默认：无环 → 不生成 `weak_ptr`。
### 2.8 Boehm GC：工业界的「兜底解」，也是我们明确放弃的解

官方站原文（2026-12-01 抓取）：

> "The Boehm-Demers-Weiser conservative garbage collector can be used as a garbage collecting replacement for C malloc or C++ new. It allows you to allocate memory basically as you normally would, without explicitly deallocating memory that is no longer useful."
> "The collector uses a mark-sweep algorithm."

证据：<https://www.hboehm.info/gc/>（2026-12-01 抓取；当前稳定版 8.2.8）。
**机制**：保守扫描栈/寄存器找指针，mark-sweep；对 C/C++ 透明。
**对我们的意义**：llgo 用它，TinyGo 的 `conservative` 档也是同类；它是「不想做分类」时的通用解，但会带回 STW、扫描不确定性和与 RAII 的冲突。我们在 PoC 里只把它当**对照基线**（`gc-memory-model` §五 的表格），产物中禁止使用。
### 2.9 其余项目（本轮未取得页面原文，仅按公开信息归类，标未验证）

- **gollvm**：LLVM 版 Go 编译器，复用 libgo，因此沿用 Go 的并发 GC；官方 README 本轮 fetch 失败，维护状态**未验证**。
- **gccgo**：GCC 的 Go 前端，libgo 仍在随 GCC 更新（gofrontend 提交日志，**未逐页抓取**），带 GC，不是无 GC 方案。
- **GopherJS**：Go→JS，GC 由 JS 引擎负责，语义上不构成「非 GC」参照。
- **yaegi**：解释器，跑在宿主 Go runtime 上，与转译无关。
- **c2go（rsc）**：README 原文 "**UNMAINTAINED** ... It's now here only for historical value and reference. It is not maintained in any way."，且明说 "C2go is not a magic wand, nor even a general purpose tool."。证据：<https://pkg.go.dev/rsc.io/c2go>（2026-12-01 抓取）。反向对照：它当年只为把 Go 工具链从 C 迁到 Go，从不承诺通用翻译。
- **Pony**：actor + 引用能力 + 每 actor 的 ORCA 回收协议，属于「有 GC 但把数据竞争消进类型系统」；教程页本轮抓取失败（**未验证**），故不写入对照表。

## 三、与 M1–M12 分类的对照（只写有证据的）

| 类别 | 我们的策略 | 已验证的类似先例（证据） | 对齐度 |
|---|---|---|---|
| M1 局部值 | 栈/值 | TinyGo：指针不逃逸则不分配（heap-allocation 文档） | 高：同为逃逸分析驱动 |
| M2 复合值 | 栈/值 | 同上，结构体逃逸判定同理 | 高 |
| M3 单所有者 | `unique_ptr`/内联 | Rust `Box` + move（ch15-04：move 后原变量不可用） | 高：独占所有权语义一致 |
| M4 共享 | `shared_ptr` | Rust `Rc`（`strong_count`）、Swift ARC、WinRT `AddRef` | 高：都是 RC，差异只在原子性 |
| M5 批量 | arena/scope | Cyclone region（`rnew`/`rmalloc` + region handle） | 高：模型同源，我们自动化判定 |
| M6 切片/string | `std::string`/`vector` 值语义 | TinyGo 承认 `string`↔`[]byte` 仍分配（heap-allocation） | 中：只能证明「这里必然有分配」，无 RC 先例 |
| M7 map | `unordered_map` 按值 | TinyGo：map 创建/修改堆分配（heap-allocation） | 中：同上 |
| M8 接口装箱 | `std::any`（SBO） | TinyGo：接口值大于指针即堆分配（heap-allocation） | 中：证明装箱有成本，未证明方案 |
| M9 环 | 静态检测→weak→opt-in | Swift weak/unowned（环泄漏原文）、Rust `Weak`、WinRT `weak_ref` pay-for-play | **最高**：三家机制一致，均需显式标注 |
| M10 全局 | 静态存储/进程 arena | 无直接先例 | 低 |
| M11 跨 goroutine | move 或 `shared_ptr` | Rust `Send`/move（**未抓取，未验证**） | 低 |
| M12 unsafe | 编译期拒绝 | 无同款（Rust 是「显式 unsafe 块」的相反策略） | 无先例，属我们独有 |

统计：12 类中 **5 类有直接机制先例**（M1–M5）、**4 类有间接成本证据**（M6–M9 中的 M6/M7/M8 与 M9 的弱引用部分）、**2 类无先例**（M10/M12）、**1 类未验证**（M11）。

## 四、结论
### 4.1 该借鉴谁（机制层面）

1. **TinyGo 的「GC 是编译期旋钮」思路**：把内存策略暴露成可判定的档位，而不是运行时祈祷。我们把它推进一层——从「全局选一个 GC」变成「按形态逐类选所有权」。
2. **Swift/ObjC 的 zeroing weak**：`weak_ptr::lock()` 与 Swift「弱引用自动置 nil、访问前必须解包」是同一语义，M9 策略 2 可直接照抄这套使用规约。
3. **Rust 的 `Rc`/`Weak` 命名与分层**：强引用计数 + 弱引用不增计数 + 提升失败即失效，是 M9 最成熟的工程范式。
4. **Cyclone 的 region**：M5 的实现模型（region 句柄 + 整体释放）已验证过，我们只需把「手写 `rnew`」换成「转译器自动判定」。
5. **C++/WinRT 的 pay-for-play**：弱引用只在类型被查询时才付成本——支撑我们「无环不生成 `weak_ptr`」的默认策略。
### 4.2 该放弃谁（以及为什么）

- **放弃 gollvm/gccgo 作为参照实现**：两者都绑定 Go runtime 的 GC，架构上与我们相反；且 gollvm 疑似停滞（未验证）。可参考的只有它们的 SSA/降级流程，不是内存模型。
- **放弃 llgo 的默认路线**：它用 bdwgc 解决同一问题，等于承认「不做分类就上 GC」。我们已明确「禁止全量 GC 进产物」，这条路与规格冲突。
- **放弃 GopherJS/yaegi/Pony**：GC 由宿主或运行时提供，无法迁移到「C++ 无 GC」的目标。
- **放弃 xyproto/go2cpp 作为代码基础**：它自述只支持简单样例、标准库几乎未实现、无内存模型；抄它等于从零重写且继承其语法映射缺陷。可借鉴的只有「Go 多返回值 → `std::tuple`」这类局部映射。
- **Boehm 进产物 / Cyclone 作依赖**：前者只作 PoC 对照，后者已停止且语言不兼容，只借 region 模型。
### 4.3 有没有现成项目能直接替代我们的方案？

**没有。** 三条理由，均有证据：

1. **唯一同名的 Go→C++ 项目不成体系**：xyproto/go2cpp 自述 "Only works with simple code samples"，TODO 里 `chan`/`defer`/`interface` 全未完成，且全文无内存模型（§2.3）。
2. **所有工业级 Go→native 编译器都保留 GC 或直接泄漏**：TinyGo 三档 `-gc` 中最接近无 GC 的是 `leaking`（"never free it"）与 `none`（"link error at every place that tries to allocate"）；llgo 默认 bdwgc、`nogc` 只是关回收（§2.1/§2.2）。**没有一家做「按形态分类 + 编译期拒绝环」**。
3. **无 GC 的工业参照都不是 Go 前端**：Swift/Rust/Cyclone/C++WinRT 只提供机制（ARC/所有权/region/弱引用），不提供 Go 语义到这些机制的映射——而这层映射（逃逸分析 → M1–M12 → C++ 类型）正是我们的核心工作。
### 4.4 我们相对它们的差异、优势、劣势

| 维度 | 我们 | 它们 |
|---|---|---|
| 差异 | 转译期按逃逸结果**自动**选 12 类所有权 | Swift/Rust 由程序员选类型；TinyGo/llgo 全局选 GC |
| 优势 | 只有 M4/M8/M9 付运行时成本；M12 与未标注环**编译期拒绝**，不产出会泄漏的代码 | `-gc=leaking` 会泄漏；ARC 环会泄漏；Boehm 有 STW |
| 劣势 | 无成熟测试语料（TinyGo 有 corpus、Rust 有借用检查器多年打磨）；分类判错没有「用户改代码」这条退路；C++ 异常/析构与 Go `panic`/`defer` 的交互本文未覆盖 | 成熟工具链、多年生产验证 |
### 4.5 风险（给下一阶段）

1. **M9 静态环检测的误报/漏报**：类型图有环但实例无环 → 保守拒绝（可接受）；经 `interface{}`/`unsafe` 间接持有 → 检测不到 → 运行期泄漏（需 LSan 兜底）。参照 Swift：它干脆放弃检测，靠人标 `weak`；我们要求「环上必须有一条标注」，比 Swift 严，但误报会挡住合法代码。
2. **闭包读写捕获判定**：`gc-memory-model` §3.4 已记录 `capturing by value (assign=false)` 不得判 M4，否则性能倒退；这是与 TinyGo 对照后最该先写测试的一条。
3. **`std::any` SBO 实现差异**：libstdc++ 与 libc++ 的 SBO 阈值不同，M8 的分配次数不可移植，PoC 必须绑定编译器版本测量。
4. **与 TinyGo 的工程差距**：TinyGo 有 `-print-allocs` 这类「让人看见分配」的工具和 corpus 回归。我们需要等价的「分配点清单」输出，否则分类正确性无法自证。

## 五、来源清单（抓取日期均为 2026-12-01，UTC+8）

| # | URL | 用途 | 状态 |
|---|---|---|---|
| 1 | <https://cdn.jsdelivr.net/gh/tinygo-org/tinygo-site@master/content/docs/reference/usage/important-options.md> | TinyGo `-gc` 三档原文 | 已抓取 |
| 2 | <https://cdn.jsdelivr.net/gh/tinygo-org/tinygo-site@master/content/docs/concepts/compiler-internals/heap-allocation.md> | TinyGo 逃逸边界 | 已抓取 |
| 3 | <https://pkg.go.dev/github.com/goplus/llgo@v0.9.3> | llgo bdwgc/`nogc` | 已抓取 |
| 4 | <https://pkg.go.dev/github.com/xyproto/go2cpp> | go2cpp 能力边界 | 已抓取 |
| 5 | <https://cdn.jsdelivr.net/gh/swiftlang/swift-book@main/TSPL.docc/LanguageGuide/AutomaticReferenceCounting.md> | Swift ARC/weak | 已抓取 |
| 6 | <http://cyclone.thelanguage.org/wiki/Region%20Allocation/> | Cyclone region | 已抓取 |
| 7 | <https://doc.rust-lang.org/book/ch15-04-rc.html> | Rust `Rc`/`weak_count` | 已抓取 |
| 8 | <https://learn.microsoft.com/en-us/windows/apps/develop/cpp-winrt/weak-references> | C++/WinRT `weak_ref` | 已抓取 |
| 9 | <https://www.hboehm.info/gc/> | Boehm GC 定位 | 已抓取 |
| 10 | <https://pkg.go.dev/rsc.io/c2go> | c2go UNMAINTAINED | 已抓取 |
| 11 | <https://tinygo.org/docs/reference/usage/important-options/>、<https://docs.swift.org/swift-book/documentation/the-swift-programming-language/automaticreferencecounting/> | 两个规范站直连失败 | 未抓取 |
| 12 | <https://go.googlesource.com/gollvm/>、<https://go.googlesource.com/gofrontend/+log/master/libgo> | gollvm / gccgo | 未验证 |
| 13 | <https://tutorial.ponylang.io/runtime-basics/garbage-collection.html>、<https://github.com/gopherjs/gopherjs> | Pony / GopherJS | 未验证 |

## 六、验收自查

- `wc -l` ≤200；清单表 16 行 ≥8；逐项分析 9 节 ≥6；对照表 M1–M12 共 12 行；每条结论带 URL，无原文者标「未验证」。
- §4.3 明确回答「没有现成替代」；变异不适用（调研文档），替代证据为 §2.1/§2.2 官方原文引用。
