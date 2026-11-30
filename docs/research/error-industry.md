# error 工业源码调研（阶段 1）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`。取证方式：**读真源码**，不是博客。
> 抓取时间 2026-11-29；anyhow/absl 为 GitHub master 原始文件（本地副本仅作阅读，任务结束删除），
> Go 与 libstdc++ 用本机安装源码。行号对应当次抓取版本，链接指向同一文件。
> 只回答三件事：**工业实现用什么结构 / 我们抄什么 / 不抄什么**。

## 1. Rust anyhow（`anyhow` crate）

| 文件:函数 | 机制（读到的源码事实） | URL |
|---|---|---|
| `src/error.rs:357 Error::context` + `:935 ContextError<C,E>` | 上下文是**任意 `C: Display` 值**，与原因组成 `ContextError { context, error }`；不是字符串前缀。vtable 换一套（`:366-377`），因此 `downcast` 能穿过 context 命中内层类型（`:861 context_chain_downcast`）。context 层**不重复捕获 backtrace**（`:379` 注释 "we already have a backtrace"）。 | https://github.com/dtolnay/anyhow/blob/master/src/error.rs |
| `src/error.rs:441 Error::chain` + `:993 ErrorImpl::chain` | `Chain` 是**迭代器**，借 `std::error::Error::source()` 逐层走；`root_cause`（`:452`）取迭代器最后一个。链本身不在 anyhow 里存数组。 | 同上 |
| `src/error.rs:464 is<E>` / `:536 downcast_ref` | 类型判定走 **vtable + `TypeId` 比较**（`:824 context_downcast`），每个节点 O(1)；不是逐层字符串匹配。 | 同上 |
| `src/error.rs:917 ErrorImpl` | `#[repr(C)] { vtable, backtrace, _object }`：类型擦除薄指针 + 静态 vtable；backtrace 只在**顶层存一份**（`:968`）。 | 同上 |

**抄**：① context 是「结构化值 + 独立 vtable 语义」，不是拼字符串；② 链用迭代器/工作表，不递归；③ 类型判定用编译期 id（`TypeId`/宏静态链）而非运行期字符串遍历；④ backtrace/重上下文只存顶层一份。
**不抄**：`unsafe` 类型擦除 + 手写 vtable（我们是 header-only 虚函数 + `shared_ptr<const Error>`，安全优先）；Rust 的 `Send+Sync+'static` 约束。

## 2. Go errors（本机 `/usr/local/go/src/errors/`）

| 文件:函数 | 机制 | URL |
|---|---|---|
| `errors/wrap.go:17 Unwrap` | 只认 `Unwrap() error`；`Join` 的错误**不**被它展开（文档明说）。 | https://github.com/golang/go/blob/master/src/errors/wrap.go |
| `errors/wrap.go:45 Is` → `:54 is` | 先**指针相等**（`err == target`，target 可比较时），再自定义 `Is(error) bool` 钩子，再按 `Unwrap() error` / `Unwrap() []error` 分支；单链用 `for` 循环（尾递归消除），多链才递归。 | 同上 |
| `errors/wrap.go:102 As` → `:121 as` | 与 Is 同构：类型可赋值 → 自定义 `As(any) bool` 钩子 → 单链循环 / 多链递归。 | 同上 |
| `errors/wrap.go:167 AsType[E]` | 泛型零反射版本；内部 `*E` 懒分配。 | 同上 |
| `errors/join.go:20 Join` + `:41 joinError` + `:61 Unwrap() []error` | 批量聚合用**协议化展开**：`Unwrap() []error` 让 Is/As/Walk 自然处理 N 个原因；`Error()`（`:45`）用 `\n` 连接。 | https://github.com/golang/go/blob/master/src/errors/join.go |

**抄**：① `Unwrap() []error` 是批量展开的第一等协议（我们的 `UnwrapAll(0)` 已是这个方向，但每层返回 `vector` 复制 `shared_ptr`）；② Is/As 的**单链循环 + 多链递归**分层；③ 身份比较与类型判定分离；④ 自定义 `Is/As` 钩子（便于业务错误等价）。
**不抄**：Go 的接口/反射与 `panic` 契约；`As` 用 `any` 输出参数（C++ 用模板 `As<T>` 更安全）。

## 3. C++ `std::error_code`（libstdc++ 13）

| 文件:函数 | 机制 | URL |
|---|---|---|
| `/usr/include/c++/13/system_error:223 class error_code` | 值语义：`{ const error_category*, int }` 两个机器字，拷贝即 memcpy 级；`error_category` 是**单例地址**。 | https://github.com/gcc-mirror/gcc/blob/master/libstdc%2B%2B-v3/include/std/system_error |
| `:449 operator==(error_code,error_code)` | 比较 **category 地址 + value**，O(1)；不做字符串、不查表。 | 同上 |
| `:106 class error_category` | `message()` 是虚函数，文本**按需生成**；category 自己管映射表。 | 同上 |

**抄**：① 错误码是 `(category, value)` 的 O(1) 可比值；② 文本惰性生成（我们的 `Message()` 已是）。
**不抄**：无原因链、无上下文——`std::error_code` 只能表达「哪类错」，不能表达「哪一步、哪条路径」，这正是我们要补的。

## 4. absl::Status（Abseil）

| 文件:函数 | 机制 | URL |
|---|---|---|
| `absl/status/status.h:648 SetPayload` / `:640 GetPayload` / `:670 ForEachPayload` | payload = `(type_url, Cord)` 键值对；同 key 覆盖；`ok` 状态忽略 SetPayload。 | https://github.com/abseil/abseil-cpp/blob/master/absl/status/status.h |
| `absl/status/internal/status_internal.cc:75 GetPayload` / `:84 SetPayload` / `:117 ForEachPayload` | 存储是**懒分配** `unique_ptr<vector<Payload>>`；Get 线性查 `FindPayloadIndexByUrl`；Set 命中则覆盖、否则 `push_back`。 | https://github.com/abseil/abseil-cpp/blob/master/absl/status/internal/status_internal.cc |
| `status.h:577 ToString(StatusToStringMode)` / `status.cc:175 ToStringSlow` | 格式化是**可配置**的：`kWithPayload` / `kWithSourceLocation` / `kWithEverything`，默认不一定带全部。 | https://github.com/abseil/abseil-cpp/blob/master/absl/status/status.cc |
| `status.h:1081-1095` + `status.cc:113 MakeStatusRepImpl` | 小状态**内联进 `uintptr_t rep_`**（OK / 小 code 零堆分配），有 message/payload 才 `new StatusRep`。 | 同上 |

**抄**：① `type_url → payload` 的开放键值上下文（业务可加 `retry_after`、`span_id`）；② 懒分配：没有 payload 的错误不付容器成本；③ 格式化模式可切换（默认简洁、诊断时全量）。
**不抄**：`absl::Cord`（分块字符串，重量级）；`ok` 状态可变 + `SetPayload` 静默忽略（我们的错误**构造后不可变**）；source location 链（我们已有 `ErrorScope` context 标签，不重复造）。

## 5. 横向结论（直接喂给差距矩阵）

| 机制 | anyhow | Go errors | std::error_code | absl::Status | 我们的现状 |
|---|---|---|---|---|---|
| 上下文（结构化） | ✅ ContextError | ❌（靠 `%w` 文本） | ❌ | ✅ payload | ❌ 只有 `Wrap(message)` 文本 |
| 批量聚合 | ❌（单链） | ✅ `Unwrap() []error` | ❌ | ❌ | ✅ `JoinError`，但 `UnwrapAll(0)` 每层复制 vector |
| 类型判定 O(1) | ✅ TypeId | ✅ 类型断言 | ✅ category+value | ✅ code | ❌ 字符串链 / 全图 BFS |
| 链展平不递归 | ✅ 迭代器 | ✅ 单链循环 | — | — | 部分：Join 已迭代，WrappedError 尾段仍递归 |
| 上下文格式化开关 | ❌ | ❌ | ❌ | ✅ mode | ❌ 全量拼接 |

**本轮要抄的四条**：context 结构化值 + 类型穿透（anyhow）、`Unwrap() []error` 批量协议（Go）、O(1) 类型判定（anyhow/std）、payload 开放键值 + 懒分配（absl）。
