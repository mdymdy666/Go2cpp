# Task 100 · 偏差清单（deviations）

> 原则（用户 2026-11-30）：**接口级 100% 等价**（签名/类型/行为契约）；**底层实现差异暂不完成**
> （GC/抢占/反射/cgo/unsafe），但必须**显式记录**，不允许静默给出错误行为。
> 本文件随 Phase C/D 增补；每条差异都给出「Go 语义 / Go2Cpp 现状 / 生成策略」。

## 1. nil channel（Phase C 重点）

| 项 | 内容 |
|---|---|
| Go 语义 | nil channel 上的 send/recv **永久阻塞**；select 中 nil 分支**永不就绪**（等价于该分支不存在） |
| Go2Cpp 现状 | `go::Chan` 默认构造即 nil（`m_channel == nullptr`）；`Send`/`Recv` 在 nil 上**立即返回 false**，不阻塞（`include/go2cpp/go/chan.go.hpp` 语义边界第 1 条） |
| 差异性质 | 可观察行为不同：Go 挂起，C++ 继续执行——**必须显式失败**，不能静默继续 |
| 生成策略 | 对**非 make 直接产生**的 chan 操作（变量/参数/字段），在 send/recv/select 前插入守卫：`if (!ch.Valid()) { throw std::logic_error("nil channel: Go 语义为永久阻塞（见 task100-deviations）"); }`；`make` 产生的 chan 静态非 nil，不插入守卫 |
| 状态 | **Phase C 第三刀已实现 throw 守卫**：`ch <- v`、`v := <-ch`、`<-ch` 语句前插入 `if (!ch.Valid()) { throw std::runtime_error(...); }`；`make` 直接产生的 chan 变量静态标记 nonNil 并跳过守卫，函数参数/闭包捕获的 chan 生成守卫。**select 的 nil 分支已实现**：「1 个非 default 分支 + default」形态生成 `if (ch.Valid()) { select(...) } else { default 分支 }`（Go 中 nil 分支永不就绪，等价于只走 default）；其它含 nil 分支的形态显式 `unsupported`。表达式位置的 `<-ch` 仍未覆盖（后续补）。 |

## 2. GC / 所有权

- Go 依赖 GC；C++ 无 GC。当前生成代码只用**值语义 + `go::Chan` 内部 `shared_ptr`**，不生成指针/引用/接口/切片。
- `*T`、接口、切片、map 在 IR 层直接拒绝（`unsupported` + `file:line`），不产生「近似但错误」的代码。
- 影响：无法转译依赖共享可变对象图的项目；Phase C/D 不解决，属于后续「所有权模型」大任务。

## 3. 抢占式调度

- Go 是抢占式调度；Go2Cpp 是 Fiber 协作式，只在阻塞点（chan/sync/time 调用）让出。
- 纯 CPU 循环的 goroutine 可能饿死其他 goroutine；接口级等价不承诺调度公平性与时序。
- 生成代码在 `time.Sleep`、chan 收发、`sync.WaitGroup.Wait` 处走运行时（会 yield），与 Go 的可观察结果一致（顺序不保证）。

## 4. 反射 / 接口 / 泛型 / cgo / unsafe

| 特性 | 处理 |
|---|---|
| `reflect` | loader 直接拒绝（`unsupported: reflect 反射`） |
| `unsafe` | loader 直接拒绝（`unsupported: unsafe`） |
| `cgo` / `import "C"` | loader 直接拒绝（`CgoFiles` 或 import "C"） |
| 汇编 `.s` | loader 直接拒绝（`SFiles`） |
| 接口 / 泛型 / 方法 | IR 拒绝；无映射计划（接口需 type erasure，泛型需模板实例化） |

## 5. sync 语义细节

| API | Go | Go2Cpp | 生成策略 |
|---|---|---|---|
| `sync.Mutex.Lock` | 阻塞直到获得 | 调度器关闭时抛 `std::logic_error` | 直接映射 `go::Mutex::Lock` |
| `sync.WaitGroup.Wait` | 阻塞 | 同上，抛 `std::logic_error` | 直接映射 |
| `sync.Once.Do` | f panic 后**仍标记完成** | `Do` 用 `std::call_once`（异常不标记）；`DoNoThrow` 才是 Go 语义 | **已实现**：`once.Do(func(){...})` 生成 `once.DoNoThrow([&captures]() {...})`（lower.go exprStmt），异常被吞以保 Go 语义 |
| `sync.Cond` | 绑定 Mutex | 已有 `go::Cond` | Phase C 第二刀映射 |
| 拷贝 | 零值可复制 | Mutex/WaitGroup/Once 均 delete 拷贝构造 | **go func 捕获必须按引用**（本轮修复：`[&x]`） |

## 6. context

| API | Go | Go2Cpp | 生成策略 |
|---|---|---|---|
| `context.Background()` | `Context` | `go::Background()` 返回 `ContextPtr` | 直接映射 |
| `WithCancel` | `(ctx, cancel)` 两返回值 | `go::WithCancel(parent)` 返回 `CancelContext{context, cancel}` | 结构化绑定 `auto [ctx, cancel] = ...` |
| `ctx.Done()` | `<-chan struct{}` | `go::Done(ctx)` 返回 `DoneSignal`（非 chan） | `<-ctx.Done()` → `go::WaitDone(ctx)`；select 中用 `go::DoneCase(ctx)` |
| `ctx.Err()` | `error` | `go::Err(ctx)` 返回 `error` | 直接映射（error 的 lowering 待 Phase C 第二刀） |
| `ctx.Value(k)` | `any` | `go::Value(ctx, key)` 返回 `std::any` | 暂不支持（any 无 C++ 值语义映射） |

> 状态：`WithCancel`/`Done`/`Err` 已在 Phase C 第二刀实现——生成 `auto [ctx, cancel] = go::WithCancel(...)`、`<-ctx.Done()` → `go::WaitDone(ctx)`、`select` 的 `<-ctx.Done()` → `go::DoneCase(ctx)`；`WithTimeout`/`WithValue` 已登记映射但未在 golden 覆盖。

## 7. time

| API | Go | Go2Cpp | 生成策略 |
|---|---|---|---|
| `time.Sleep(d)` | 阻塞 d | `go::Sleep(d)` | 直接映射 |
| `time.Second` 等 | `Duration` 常量 | `go::Second` 等 | 常量映射 |
| `time.After(d)` | `<-chan Time` | `After(d)` 返回 `Timer::Ptr`；`AfterChan(d)` 返回 `Chan<Time>` | 映射到 `AfterChan(d)`（纯通道语义） |
| `time.Tick(d)` | `<-chan Time`（不可停止） | `Tick(d)` 返回 `Ticker::Ptr`，`.C()` 是通道 | 暂不支持（临时 `Ticker::Ptr` 会析构，需变量持有；Phase C 第二刀用临时变量命名） |
| `time.Now()` | `Time` | `go::Now()` | 直接映射（Time 的格式化待后续） |

## 8. 本轮明确不做（不阻塞）

- 接口级 `error` 链（`errors.Is/As/Wrap`）的 lowering；
- `sync.Cond`、`sync.Map`、`atomic`；
- 方法调用（含标准库类型的方法以外的用户方法）；
- 多返回值赋值的通用 lowering（当前只做 `ctx, cancel := ...` 与 chan comma-ok）；
- select 的 nil 分支过滤（当前用 throw 守卫）。


## 9. GC 所有权模型 PoC（2026-12-01 追加，线 B）

| 项 | 内容 |
|---|---|
| Go 语义 | `*T` 可自由复制/传参/返回/存字段；对象只要可达就存活，环由 GC 回收 |
| Go2Cpp 现状 | 主流程 `cppType` 对 `*T` 除 `*strings.Reader` 外一律拒绝（`lower.go:1578-1584`）；`&T{}` 会生成非法 C++，struct 字段 `*T` 在 `emit.go:84-87` 被静默回退为 `int64_t` |
| PoC 现状 | 新增 `-gc-model` 旁路（`gc_model.go`），把 `*T` 映射为 `std::shared_ptr<T>`；只支持单包 + `&T{}` / 传参 / 返回 / 字段读写；未接入主流程 |
| 循环引用 | 显式检测并拒绝：生成前对 struct 指针字段建图 DFS，命中环报 `unsupported: 循环引用 A -> B -> A`，不落盘（负向用例 `testdata/gc_cycle`）。不引入弱引用/cycle collector |
| 其它差异 | `&x`（非字面量）、`*p`、方法、闭包、goroutine、map/slice 元素指针均 `unsupported`；`std::shared_ptr` 的原子计数开销与 Go GC 不同，接口级等价不承诺性能与时序 |
| 状态 | PoC 已通过 golden（`checks=218 failures=0`），方案对比见 `docs/plans/transpiler-gc-ownership-2026-12-01.md`；接入主流程需先解决 `interface{}`/goroutine 捕获/容器的所有权交叉 |
