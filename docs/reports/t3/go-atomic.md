# T3 · Go `sync/atomic` 94 符号导出

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（非 E: 旧副本），分支 `feat/isolated`；开工 HEAD `912bd70`，覆盖率基线/验证 `6c205df`，最终复跑 `94d4eb8`（tunnel 提交，不改 Go API 脚本）。未 commit。

## 1. 符号：94 = 39 func + 8 type + 47 method
来源 `go doc -all sync/atomic`（Go 1.27.1）与 `scripts/go_api_coverage.py` 的 AST 清单，两者一致。
- 39 func：`Add/And/Or/Load/Store/Swap/CompareAndSwap` × {Int32,Int64,Uint32,Uint64,Uintptr}，另 6 个 `unsafe.Pointer` 版（Load/Store/Swap/CAS）。
- 8 type：`Bool Int32 Int64 Uint32 Uint64 Uintptr Pointer[T] Value`；47 method：整型/布尔 4+3（Load/Store/Swap/CAS + Add/And/Or）、Pointer 4、Value 4。

## 2. 实现（`include/go2cpp/go/sync_atomic.hpp`，新增）
- **主路径 `std::atomic_ref<T>` + `memory_order_seq_cst`**（C++20）：Go 的函数式 API 操作普通变量指针，`atomic_ref` 是「对非原子对象做原子访问」的标准设施。
- 项目基线 C++17：`go_api_atomic` 目标单独 `cxx_std_20`；C++17 下自动回退 `__atomic_*`（GCC/Clang）或 `_Interlocked*`（MSVC），两条路径均固定 seq_cst。
- 类型方法全部委托同名包级函数（同 `type.go`）：`Bool` 用 uint32 存储、`Pointer[T]` 内部 `void*`、`Value` 用 mutex + `std::any`；`Value` 的类型一致性按 `value.go`（不一致抛 `std::invalid_argument`，文本同 Go panic）。

## 3. 对照的 Go 源码（逐个符号核对）
| 文件 | 核对内容 |
|---|---|
| `sync/atomic/doc.go` | 包语义（Swap/CAS/Add/Load/Store）、seq_cst 内存模型、32 位平台 25 个签名 |
| `sync/atomic/doc_64.go` | Int64/Uint64 的 14 个函数签名 |
| `sync/atomic/type.go` | 8 类型定义与方法委托（Bool.b32 / Pointer=unsafe.Pointer / Int64.align64） |
| `sync/atomic/value.go` | 类型一致性 panic、空值返回 nil、CAS 的 `i != old` 值比较 |
| `internal/runtime/atomic/atomic_amd64.s` | Xadd=`LOCK XADD`、Cas=`LOCK CMPXCHG`、Xchg=`XCHG`；And/Or 见 `atomic_andor_generic.go` 的 CAS 循环 |

## 4. 测试（`tests/go_api/test_sync_atomic.cpp`，新增）
- **195 checks / 0 failures**：94 符号逐个行为断言 + 8 类型/别名/返回类型 static_assert；含 int32 溢出回绕、uint64 回绕、CAS 命中/未命中、Swap 返回旧值。
- 与 Go 对拍：期望值由 Go 1.27.1 `sync/atomic` 实际执行生成（临时 oracle 程序，已删除）。
- 并发：8 线程 × 125000 `AddInt64` = **1,000,000**（精确）；另 `Int64::Add` 100 万、CAS 抢锁 8000 次唯一进入、Store→Load happens-before。
- 双标准：C++20（atomic_ref 主路径）与 C++17（`__atomic_*` 回退）各 195/0；变异 `AddInt32` 返回旧值、`SwapInt32` 返回新值均红，还原绿。
- 构建：`.build-atomic`（`GO2CPP_WITH_GO_API=ON`）0 error；`ctest -R go_api_atomic` 1/1 passed。

## 5. 覆盖率（`scripts/go_api_coverage.py`，Go 1.27.1）
| 口径 | 加 atomic 前（6c205df） | 加 atomic 后 | 变化 |
|---|---:|---:|---:|
| `sync/atomic` | 0/94 = 0.0% | **94/94 = 100.0%** | +94 |
| API 全量 | 848/3320 = 25.54% | **942/3320 = 28.37%** | +2.83pp |
| 核心 func/type/method | 720/2517 = 28.61% | **814/2517 = 32.34%** | +3.73pp |
| 有实现的包 / Top20 加权 | 37/52、672/1759 | **38/52、672/1759** | +1 包、0（不在 Top20） |

> 开工基线（912bd70）是 677/3320 = 20.39%；期间父 agent 的 A1 别名把基线推到 848/3320，+94 是 atomic 的净贡献。
> **限制**：官方脚本 `PKG_MAP["sync/atomic"]`/`TEST_MAP["sync/atomic"]` 仍为空列表；上表用脚本临时副本（只改这两行映射）复算，真仓库脚本未改。父 agent 补两行后官方复跑即显示 94/94。
