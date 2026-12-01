# 转译器 · GC 所有权模型 PoC（线 B，2026-12-01）

> 范围：只做最小闭环，**不接 `lower.go` 主流程**；既有 205 checks 的生成路径一行不改。
> 验收：`run_golden.sh` 新增 gc 用例；生成 C++ 的 stderr 与 `go run` 逐字节一致。

## 1. 现状调研：Go 的 `*T` 在现有 lowering 里是什么状态

| 场景 | 现状 | 证据 |
|---|---|---|
| 函数参数 / 返回值 `*T` | `cppType` 只放行 `*strings.Reader`，其余 `unsupported: 指针类型` | `lower.go:1578-1584` |
| 函数内 `p := &T{}` | `&` 在 IR 不校验，lower 直出 `(&(T{...}))`（非法 C++）；`*p` 在 IR 拒绝 | `ir.go:1061-1071`、`ir.go:1102-1103` |
| 结构体字段 `*T` | `buildHeader` 对字段 `cppType` 失败时**静默回退 `std::int64_t`**（不报错） | `emit.go:81-89` |
| map / slice 元素 `*T` | `cppType` 递归到指针立即拒绝 | `lower.go:1585-1603` |
| 闭包捕获 | 仅 `go func(){...}`；捕获按引用 `[&x]`，写捕获在 IR 拒绝 | `ir.go:1006-1030`、`lower.go:915-938` |
| 命名结构体字面量 | IR 只支持位置式 `T{a, b}`，`T{X:1}` 拒绝 | `ir.go:1192-1193` |

结论：主流程没有所有权模型——指针要么在类型映射处被拒绝，要么生成非法 C++（`&T{}`、字段回退）。
PoC 因此必须独立成文件（`gc_model.go`，`-gc-model` 旁路），否则要改 `cppType`/`emit` 的全局路径，直接冲击 205 checks。

## 2. 四个方案对比

| 维度 | A. `std::shared_ptr` 纯 RC | B. arena + 短命对象 | C. 区域推断 | D. `unique_ptr` + 显式 borrow |
|---|---|---|---|---|
| 依赖 | STL，零额外依赖 | 自建 arena（几十行） | 需逃逸/区域分析器 | STL |
| 循环引用 | **漏**（计数不归零） | arena 整体释放可回收环 | 同 arena | 漏（同 A） |
| 性能 | 每次拷贝原子计数；对象逐个释放 | 分配快、批量释放；峰值高 | 零计数开销 | 零开销 |
| 可预测性 | 强（计数到 0 即释放） | 中（释放点在作用域末） | 中-弱（依赖分析精度） | 强 |
| Go 语义贴合 | 高（指针可自由复制/共享） | 低（生命周期被缩短） | 中 | 低（`unique_ptr` 不可复制） |
| PoC 实现成本 | 低（1 文件） | 中（需逃逸判定 + 返回升级） | 高 | 中-高（borrow 层改调用点） |

结论：**选 A（`std::shared_ptr`）**。Go 的 `*T` 允许 `q := p`、传参、存字段、跨 goroutine 共享，
只有共享所有权能零改调用点地表达；代价是原子计数开销 + 环泄漏（用第 4 节的静态检测兜底）。

- 放弃 B（arena）：`newCounter` 返回 `p` 时 arena 必须整体存活，生命周期要抬到调用者；否则悬垂，
  要么退化成手动 GC。PoC 的「返回」场景直接命中这个缺陷。
- 放弃 C（区域推断）：Go 指针可进 map/slice/闭包/chan，完整逃逸分析在 PoC 规模内无法保证正确性。
- 放弃 D（`unique_ptr`+borrow）：Go 里 `q := p`、传参、存字段都会 move，必须引入 borrow 注解并改
  每个调用点，违背「不碰既有生成代码」的约束。

## 3. PoC 映射规则（最小闭环）

| Go | 生成 C++ |
|---|---|
| `p := &T{...}` | `auto p = std::make_shared<T>(T{...});` |
| `func f(p *T, n int)` | `void f(std::shared_ptr<T> p, std::int64_t n)` |
| `func g() *T { ...; return p }` | `std::shared_ptr<T> g() { ...; return p; }` |
| `p.F` / `p.F += n` | `(p)->F` / `(p)->F += n` |
| `T{...}`（值） | `T{...}`（命名式按字段顺序重排，缺省补零值） |
| `&x`（非字面量） | `unsupported`（栈地址可自由复制，RC 无法无损表达） |
| `*p` | `unsupported`（PoC 只做字段访问） |

支持子集：单包、无 import；struct 字段为基础类型或 `*本包struct`；函数无 receiver/泛型/命名返回值；
语句 `:=`、赋值/复合赋值、`return`、`if/else`、`var`、`println`；无方法、闭包、goroutine、map/slice。

## 4. 循环引用：PoC 的处理

- 生成前对「struct 指针字段」建有向图并 DFS；命中环即
  `<file>:<line>: unsupported: 循环引用 Node -> Node（...）`，**不创建输出目录**。
- 负向用例 `testdata/gc_cycle`（`Node.Next *Node`）覆盖该路径。
- 不做 cycle collector 的理由：需要弱引用或标记清除，超出最小闭环；Go 的环无法靠引用计数发现。
- 后续演进：字段指针改 `weak_ptr` + 外部 owner，或按 B 方案给「已知无环」的子图用 arena 兜底。

## 5. 验证（可复跑）

```bash
cd /UserData/CodexWorkSpace/Go2cpp/tools/go2cpp-transpile
bash run_golden.sh            # 期望 checks>=210 failures=0（新增 gc 用例 13 个）
go vet ./... && go test ./...
go run ./testdata/gc_ptrs 2>/tmp/go.err
/tmp/go2cpp-transpile -gc-model testdata/gc_ptrs -o /tmp/gc-out
g++ -std=c++20 -I../../include /tmp/gc-out/gc_model.cpp -o /tmp/gc-bin
/tmp/gc-bin 2>/tmp/cpp.err && diff -u /tmp/go.err /tmp/cpp.err   # 空 diff
```

产物断言（`run_golden.sh` 末尾）：指针参数/返回是 `std::shared_ptr`、分配走 `std::make_shared`、
字段访问是 `->`、无裸 `new`。

## 6. 未接主流程的边界

- `lower.go` / `ir.go` / `emit.go` 零改动；`-gc-model` 是独立旁路，只在显式传参时生效。
- 接入主流程前必须先解决：`cppType` 统一返回 `shared_ptr` 会改所有指针位置的生成；
  `interface{}`（`std::any`）持有 `shared_ptr` 的拷贝；goroutine 的 `[&p]` 捕获与 `shared_ptr`
  生命周期交叉（`p` 离开作用域后闭包仍可能执行）；map/slice 元素指针的容器语义。
- 这些都会动现有 205 checks 的期望产物，属于下一轮（主流程接入）的范围。
