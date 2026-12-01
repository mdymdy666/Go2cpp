> **状态：已退役（2026-12-01）**
> 本目录是 Go→C++ 转译器的历史实验，**不再开发**。
> 原因：工业界无「GC→非 GC」完备实现；大型 Go 程序不放弃 GC；转译价值主张不成立。
> 详见 `docs/plans/transpiler-retired-2026-12-01.md`。
> 现有 278 golden checks（退役时实测）保留可跑（`bash run_golden.sh`），仅作历史记录。

# go2cpp-transpile（大任务 100 · P1 第二刀）

把**单个 Go 包**转译为 Go2Cpp 运行时上的 C++20 代码。前端是 `go list -json -deps` +
`go/parser` + `go/types`，中间是 Typed IR，后端逐节点 lowering 成 C++；**不是文本替换**。

> 基线：Go2Cpp `739ecfe`（分支 `feat/isolated`）、Go 1.27.1、g++ 13.3.0。
> P0 依据：`docs/plans/task100-transpile-recommendations-2026-11-30.md` §3、
> `docs/research/go-syntax-2026-11-30.md` #8/#9/#18。
> 第一刀（`c917fa2`…`739ecfe`）做 goroutine + channel；第二刀（`d13eaef`）做
> **select 的 send / recv / default 三件**。其余范围外语法一律 `unsupported`。

## 1. 用法

```bash
cd /UserData/CodexWorkSpace/Go2cpp/tools/go2cpp-transpile
go build -o /tmp/go2cpp-transpile .          # GOROOT 自带依赖，无需外网

/tmp/go2cpp-transpile <src-dir> -o <out-dir>
# 例：
/tmp/go2cpp-transpile testdata/select_doc -o /tmp/select-out
```

成功时输出 3 个文件：

| 文件 | 内容 |
|---|---|
| `<pkg>.hpp` | 函数声明、`namespace g2c_<pkg>`、`namespace go = go2cpp::go` |
| `<pkg>.cpp` | 函数定义、`detail::go_spawn`、`int main()` 包装（仅 `package main`） |
| `CMakeLists.txt` | C++20 工程模板；`GO2CPP_ROOT` 必填，`GO2CPP_BUILD_DIR` 可选（设置后链接运行时） |

范围外输入统一报：

```
go2cpp-transpile: main.go:3: unsupported: defer 语句（P1 未实现）
```

退出码 1，**不创建输出目录、不落盘任何半成品**。

## 2. 架构（5 个文件）

```
main.go    CLI 解析：<src-dir> -o <out-dir>
loader.go  go list -json -deps ./... -> 单包判定 + 文件集 + parser + go/types
ir.go      Typed IR：Package/Func/Stmt/Expr（每个表达式带 types.Type 与 file:line）
lower.go   三条 lowering（goroutine / channel / select）+ 基础语句/表达式 -> C++ 行
emit.go    .hpp/.cpp/CMakeLists.txt 组装与落盘
```

关键位置：

- `loader.go:49` `LoadProject`：多包/cgo/import/reflect/unsafe 在解析期拒绝；
- `ir.go:274` `BuildIR`：包级 var/const/type、方法、泛型、命名返回值拒绝；
- `ir.go:472` `selectStmt`：`case ch<-v` / `case <-ch` / `case v := <-ch` /
  `case v,ok := <-ch` / `default` 转 IR；空 select 拒绝；
- `ir.go:797` `collectCaptures`：按值捕获外层变量；写捕获直接拒绝；
- `lower.go:598` `selectStmt`：生成 `go::Select({...})` + `switch (r.index)`；
- `lower.go:653` `selectRecvBindings`：`Value<T>().value_or(T{})` 与 `.ok`；
- `lower.go:747` `call`：`make(chan T, N)` -> `go::Chan<T>::Make(N)`；
- `lower.go:262` `assign`：`v, ok := <-ch` -> 一次 `Recv()` 后拆 `.first/.second`；
- `lower.go:518` `rangeStmt`：`for v := range ch` -> `for(;;){ auto r=ch.Recv(); ... }`；
- `emit.go:13` `EmitPackage`：内容全部生成成功后才 `MkdirAll`/`WriteFile`。

## 3. 已支持（第一刀 + 第二刀）

| 类别 | 支持项 | 生成形式 |
|---|---|---|
| 包 | 单包、多文件同包、`package main` 或库包 | 一个 `.hpp/.cpp` |
| 函数 | 无 receiver、无泛型、无命名返回值；0/1/N 个返回值 | `void` / `T` / `std::tuple<...>` |
| 基础类型 | bool、int/int8/16/32/64、uint/uint8/16/32/64、float32/64、string | `bool`、`std::int64_t` …、`std::string` |
| 语句 | `var`、`:=`、赋值/复合赋值、`if/else`、`for`、`range chan`、`return`、`break/continue` | 直译 |
| 表达式 | 标识符、字面量、二元/一元、括号、函数调用、数值类型转换 | 直译 + 全括号 |
| goroutine | `go func(){...}()` | `detail::go_spawn([捕获]() mutable { ... });` |
| channel | `make(chan T, N)`、`ch <- v`、`<-ch`、`v, ok := <-ch`、`close(ch)`、`for v := range ch` | `go::Chan<T>::Make(N)`、`Send/Recv/Close` |
| **select** | `case ch <- v` / `case <-ch` / `case v := <-ch` / `case v, ok := <-ch` / `default` | `go::Select({ch.SendCase(v), ch.RecvCase(), go::DefaultCase()})` + `switch (r.index)` |
| 内建 | `println`/`print`（stderr）、`len(ch)`/`cap(ch)` | `std::cerr`、`Len()/Cap()` |
| main | 有 goroutine 时把 `go_main` 作为 Fiber 任务运行并等待 | `sched.spawn(...)` + `wait_for(2s)` + `shutdown_for(2s)` |

select 生成的形态（`testdata/select_doc` 实测）：

```cpp
auto __sel1 = go::Select({(ch).RecvCase(), go::DefaultCase()});
switch (__sel1.index) {
  case 0: {
    std::int64_t v = __sel1.Value<std::int64_t>().value_or(std::int64_t{});
    // ... case 体
    break;
  }
  default: {
    // ... default 体
    break;
  }
}
```

## 4. 未支持（显式报错，不静默生成）

- **语言**：`defer`、`switch`/`type switch`、标签/`goto`、`panic/recover`、`init`、空 `select {}`；
- **select 范围外**：`case <-time.After(d)`（`go::AfterCase` 已具备，但需要 `import "time"`
  映射，P1 仍拒绝任何 import）、`ctx.Done()`、`case` 中带副作用的复杂通信表达式；
- **类型**：struct/interface/指针/slice/map/array/func 值/泛型/命名类型；方法（receiver）；
- **包**：多包、任何 `import`（含 `fmt`/`errors`/`time` 等标准库）、包级 `var/const/type`；
- **并发**：`go f(args)`（只支持 func 字面量）、带参数/返回值的 func 字面量、nil channel 字面量；
- **语义**：命名返回值、`:=` 重声明、闭包写外层变量、非 channel 的 `range`、
  三 clause `for` 里的 `continue`（本轮 lowering 成 while，continue 会跳过 post，故拒绝）。

## 5. 语义差异 / 限制（必须知道）

1. **`int` 映射为 `std::int64_t`**：Go 在 amd64 上 `int` 是 64 位，C++ `int` 是 32 位；为保语义用 `int64_t`。
2. **闭包按值捕获**：Go 是引用捕获；本轮只允许只读捕获，写捕获在 IR 阶段拒绝。`Chan` 句柄复制共享底层通道，因此 `Send/Close` 不受影响。
3. **`println` 映射到 `std::cerr`**：Go 的 `println` 写 stderr；输出比对时比较 stderr。
4. **`main` 包装**：有 goroutine 时 `go_main` 在 Scheduler 的 Fiber 中运行，主线程 `wait_for(2s)` 后 `shutdown_for(2s)`；超时（死锁）不会无限挂住，但会静默返回。
5. **nil channel**：本轮没有 `nil` 字面量；`var ch chan T` 会生成 `go::Chan<T>{}`（Go2Cpp 的 nil 语义是 Send/Recv 立即返回 false）。**select 差异**：Go 的 nil channel case 永不就绪，而 Go2Cpp 的 `RecvCase/SendCase` 对 nil 会立即返回 `kNil` 被当作选中；P1 只在有效 channel 上验证 select，勿在 select 中混用未初始化 channel。
6. **select 随机公平**：多个分支同时就绪时 Go 随机选一个；`go::Select` 底层同样按随机起点扫描。golden 用例（`select_doc`）刻意构造成「同一时刻只有一个就绪分支」，所以输出确定、可与 `go run` 逐字节 diff。
7. **select 关闭通道**：接收分支选中已关闭通道时，`Value<T>().value_or(T{})` 给零值、`.ok == false`，等价 Go 的 `v, ok := <-ch`（ok=false）。
8. **无 goroutine 的 main 里阻塞**：对满缓冲 channel 的 `Send` 会打 `[Channel] WARN` 并卡住线程（第一刀已知限制）；select 的 probe 走 `TrySend/TryRecv` 不 park，因此 select 本身不触发该问题。
9. **C++ 命名**：生成代码在 `namespace g2c_<pkg>`；`main` 改名 `go_main`；C++ 关键字/`__` 前缀/生成名（`detail`、`g_sched` 等）会加 `_` 后缀。select 临时变量为 `__selN`。
10. **CMake 链接**：`GO2CPP_BUILD_DIR` 下 `libgo2cpp_*.so` 全量 GLOB 链接；本轮验证借用仓库既有 `.build-fix-a`（只读），正式工程应使用独立构建目录。
11. **未做格式化**：暂未接 `clang-format`；生成代码是稳定的两空格缩进。

## 6. 验证（可复跑）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
GO2CPP_BUILD_DIR=/UserData/CodexWorkSpace/Go2cpp/.build-fix-a   tools/go2cpp-transpile/run_golden.sh
# 期望：checks=26 failures=0
```

覆盖：

- `testdata/mvp`（goroutine + 缓冲 chan + range + send/recv/close）；
- `testdata/chan2`（无缓冲 chan + comma-ok + 空白标识符 + bool 输出）；
- `testdata/select_doc`（select send/recv/default 命中/comma-ok/无绑定接收/关闭通道零值）；
- `testdata/neg_reflect` / `neg_cgo` / `neg_select`（空 select）/ `neg_time_after`：
  断言 exit=1、含 `unsupported` + `file:line`、无输出目录；
- 设置 `GO2CPP_BUILD_DIR` 时额外做：链接、运行、与 `go run .` 的 stderr `diff`。

单独语法门禁：

```bash
/tmp/go2cpp-transpile testdata/select_doc -o /tmp/select-out
g++ -std=c++20 -I/UserData/CodexWorkSpace/Go2cpp/include -fsyntax-only /tmp/select-out/main.cpp
```

`testdata/select_doc` 的 Go/C++ 输出（stderr 逐字节一致）：

```
recv 41
send
default-hit
recv 7 true
discard
closed 3 true
drained false
```

## 7. 下一刀（P1 第三刀建议）

> **已冻结（2026-12-01 退役）**：本节是退役前的后续计划，**不再实施**，仅作历史记录。

1. **`case <-time.After(d)`**：放开 `import "time"` 的最小映射，`time.After` -> `go::AfterCase`，
   `time.Second` -> `go::Second`（`time.go.hpp` 已具备）；
2. **`defer close(ch)`**：`go2cpp::defer`（需 `mutable` lambda 捕获）；
3. **`error`/`fmt` 最小映射**：`errors.New`/`fmt.Errorf("%w")`/`errors.Is`/`fmt.Sprintf`/`fmt.Println`，打通 P0 原始 22 行样例；
4. **包级变量与 `init`**：按包拓扑显式 `Init()`；
5. **struct/方法/接口**：先做无嵌入 struct + 值/指针 receiver；
6. **多包**：`go list` 包图 + import 解析 + 循环依赖报错（loader 已保留 `Imports` 字段）；
7. **API 冻结**：把 `Scheduler::spawn`、`Chan<T>`、`Select/SelectCase/SelectResult`、`defer`、`ErrorPtr` 写进编译门禁清单，防 README 式 API 漂移（P0 §5 风险 1）。

## 多包（Phase B）

> **已冻结（2026-12-01 退役）**：Phase B 之后的扩展计划随退役一并停止；本节只描述已实现能力。

Phase B 起支持一个 module 内的多包工程，示例见 `testdata/multipkg`。

- 输入：`go.mod` + 任意数量的项目内包（`go list -json -deps ./...` 中 `Standard=false` 且位于源目录下）；
- `module` 路径 + 包相对路径 → C++ 命名空间：`example.com/multipkg/util` → `example::com::multipkg::util`；
- 跨包函数调用 `util.Add(2, 3)` → `example::com::multipkg::util::Add(2, 3)`；
- 输出：每包 `<pkg>.hpp` + `<pkg>.cpp`，外加顶层 `CMakeLists.txt`（main 包 → executable，其余 → STATIC library，`target_link_libraries` 按拓扑序串联）。

构建与运行：

```bash
cmake -S <out> -B <out>/build -G Ninja \
  -DGO2CPP_ROOT=/UserData/CodexWorkSpace/Go2cpp \
  -DGO2CPP_BUILD_DIR=/UserData/CodexWorkSpace/Go2cpp/.build-t267
cmake --build <out>/build
./<out>/build/go2cpp_pkg_root
```

Phase B 明确不做的：

- 标准库/第三方 import 仍拒绝（见 `stdlib_map.json` 的登记表，Phase D 补 API 级映射）；
- 每包的 `detail::g_sched` 互相独立，跨包 goroutine 尚未共享调度器（Phase C 统一）；
- 不同路径的同名包会因输出文件同名被拒绝；
- 方法、字段、包级变量/常量/类型尚不支持（IR 只覆盖函数与 chan/select）。
