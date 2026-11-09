# Loose API 清单（Error 宽松 API 约定）

> ## ⚠️ 警告（新增宽松接口请原样照抄到 doc 注释）
>
> **传 `nullptr` 会吞掉错误**——失败时只返回 `false`/空值且**无原因**（连 errno
> 都可能已被覆盖）。只在「确实不关心失败」时用（best-effort 清理 / 关闭 /
> 关闭时 flush），**业务路径必须用严格 API**（传 `&err` 并检查 `err->Code()`）。
>
> 需要「失败可诊断」时**必须**走严格形态；宽松形态不是「省事版」，是
> **显式放弃诊断**的契约。

| 项目 | 内容 |
|---|---|
| 需求 | `important_docs/WORKING-NOTES.md` §8 `TODO-1 · Error 宽松 API 约定`（用户 2026-11-10 提出） |
| 示范模块 | `go2cpp::platform`（`D-2` 暂定，见 `WORKING-NOTES §9`） |
| 状态 | ✅ 示范模块已落地（3 个接口）；其余模块按 §5 迁移 |
| 最后更新 | 2026-11-10 |

---

## 1. 约定

底层接口统一用 `go2cpp::error::ErrorPtr*` 作为错误出口：

```cpp
// 严格形态：err 必须非空，失败时必须检查。
bool DoSomething(..., go2cpp::error::ErrorPtr* err);

// 宽松形态：省略 err（默认 nullptr）或显式传 nullptr，失败只返回 false。
bool DoSomething(..., go2cpp::error::ErrorPtr* err = nullptr);
```

**严格 / 宽松是同一个函数声明的两种调用形态**，不是两个实现：

- 严格：调用方传 `&err`，失败时 `*err` 非空，`Code()` 是已归一的公共错误码；
- 宽松：调用方省略 `err` 或传 `nullptr`，失败时**不构造错误对象**（不分配、
  不格式化系统错误文本、不打日志），只返回 `false`；
- **实现只有一份**：宽松形态在 `err == nullptr` 时**短路**，平台逻辑（`int*`
  旧核心）不复制。禁止写两套分支——两套必然漂移。

### 1.1 为什么不是「两个同名重载」

C++ **不能**用默认参数制造重载：`bool f(..., ErrorPtr* err);` 与
`bool f(..., ErrorPtr* err = nullptr);` 是**同一个签名**，同时声明即重定义。
所以本约定落地为「一条声明 + 两种用法」，并在注释里同时写清严格契约与
`⚠️ Loose API` 警告。

### 1.2 显式传 `nullptr` 为什么要 `std::nullptr_t` 转发

平台层保留了旧 `int* error` 形态（不破坏已有调用方）。此时
`Foo(args, nullptr)` 同时匹配 `ErrorPtr*` 与 `int*`，会产生**重载歧义**。
加一个精确匹配的 `std::nullptr_t` 转发重载后：

| 写法 | 选中 | 语义 |
|---|---|---|
| `Foo(args, &error_ptr)` | `ErrorPtr*` | 严格（失败可诊断） |
| `Foo(args)` | `ErrorPtr* err = nullptr` | 宽松（省略 = 忽略） |
| `Foo(args, nullptr)` | `std::nullptr_t` 转发 | 宽松（**显式**忽略） |
| `Foo(args, &int_code)` | 旧 `int*` | 兼容旧调用方（平台裸码） |

旧 `int*` 形参的默认值**已移除**：原先 `Foo(args)`（2 参）走旧形态，现在走
`ErrorPtr` 宽松形态，**返回值与失败行为不变**，只是错误出口换成了新约定。

### 1.3 实现要求（review checklist）

1. 头文件 `#include "go2cpp/error/error.hpp"`；参数类型用 `go2cpp::error::ErrorPtr*`；
2. 旧形态（`int* error` / `std::string* err`）**保留**，不删、不改语义；
3. `ErrorPtr` 入口内部**只调用旧核心**，不复制平台分支；
4. 失败分支 `if (err != nullptr) *err = detail::MakeSystemError(...)`，
   `err == nullptr` 时**不得**构造错误对象；
5. 成功时 `err->reset()`（释放调用方可能持有的旧错误），并在注释中写明；
6. 每个宽松入口上方加 `// TODO(loose-api):`，并登记到本文件 §2；
7. 测试必须覆盖：严格失败码 / 宽松 `nullptr`（返回 false、不崩溃、
   **stderr 无输出**）/ 宽松传有效 `err`（与严格错误码一致）/ 成功清空。

---

## 2. 已实现清单（`go2cpp::platform`，示范模块）

> 严格版签名 = 不写默认参数时的声明；宽松版 = 同一声明省略 `err`（或传
> `nullptr`，由 `std::nullptr_t` 转发）。实现在
> `src/platform/atomic_file.cpp`、`src/platform/socket_option.cpp`；错误码映射
> 在 `src/platform/error_support.hpp`（模块内部，不对外暴露）。

| 接口 | 模块 | 严格版签名 | 宽松版签名 | 忽略错误的后果 | 允许的场景 |
|---|---|---|---|---|---|
| `AtomicRename` | platform | `bool AtomicRename(const std::string& from, const std::string& to, error::ErrorPtr* err)` | `bool AtomicRename(const std::string& from, const std::string& to, error::ErrorPtr* err = nullptr)` + `(..., std::nullptr_t)` 转发 | 改名失败被静默：目标路径可能不存在或仍是旧内容，临时文件残留（`EXDEV`/权限/占用） | best-effort 清理后改名、测试夹具收尾；**禁止**用于 WAL/SST/配置文件提交 |
| `DeleteFileIfExists` | platform | `bool DeleteFileIfExists(const std::string& path, error::ErrorPtr* err)` | `bool DeleteFileIfExists(const std::string& path, error::ErrorPtr* err = nullptr)` + `(..., std::nullptr_t)` 转发 | 删除失败被静默：临时/轮转文件残留、磁盘占用上涨；Windows 上「文件被打开」的失败会被吞掉 | 退出时清理缓存/临时文件、日志轮转兜底删除 |
| `SetReuseAddr` | platform | `bool SetReuseAddr(int fd, error::ErrorPtr* err)` | `bool SetReuseAddr(int fd, error::ErrorPtr* err = nullptr)` + `(..., std::nullptr_t)` 转发 | 选项没设上：重启可能 `EADDRINUSE`；Windows 上 `SO_EXCLUSIVEADDRUSE` 防护缺失（端口劫持风险） | 监听 socket 的 best-effort 选项设置（现有 `(void)SetReuseAddr(fd)` 调用点） |

**公共错误码映射**（`src/platform/error_support.hpp`）：`ENOENT`/`ERROR_FILE_NOT_FOUND`
→ `kNotFound`；`EACCES`/`EPERM`/`ERROR_ACCESS_DENIED` → `kPermissionDenied`；
`EBADF`/`ENOTSOCK`/`WSAENOTSOCK` → `kInvalidArgument`；`ENOSPC` → `kResourceExhausted`；
`ENOSYS`/`ENOTSUP`/`ERROR_NOT_SUPPORTED` → `kPlatformUnsupported`（走
`PlatformAbilityError`，可用 `LogPlatformAbilityAndShouldContinue()` 决定降级）；
未知码 → `kIOError`（不猜测）。

**验证**（本清单的 grep 验收，条数必须 == 接口数 3）：

```bash
grep -rh 'TODO(loose-api):' include/go2cpp/platform/ | wc -l   # → 3
```

测试：`tests/platform/test_platform.cpp`（`TestLooseApi*` 三组用例），覆盖
严格失败码、宽松 `nullptr` 无诊断、宽松传有效 `err` 与严格逐字一致、成功清空、
旧 `int*` 形态兼容；独立工程与根 ctest 都会跑（见 `tests/platform/CMakeLists.txt`）。

---

## 3. 候选但未做（TODO）

| 模块 | 现状 | 缺口 | 处理顺序 |
|---|---|---|---|
| `tunnel` / `relay` / `frame` / `bento` | 已有 `bool f(..., ErrorPtr* err)` | 缺 `= nullptr` 默认值、缺 `⚠️ Loose API` 警告块、缺 `// TODO(loose-api):` 标记、未登记清单 | 下一批：先补注释与标记（行为不变），再逐个评估是否真的允许忽略 |
| `os` | `OsError` / `ProcErrorCode` / `Result<T>` | 无 `ErrorPtr` 形态；`OsError` 是自己的词表 | 先做 `OsError` → `ErrorCode` 桥接，再给 `ErrorPtr` 形态 |
| `network` | `int error` + `ok()` + `Result` | 无 `ErrorPtr` 形态；错误域混用 `errno`/WSA | 与 `os` 同批，先统一错误码映射 |
| `platform::WakeEvent::Open` | `bool Open(std::string* err = nullptr)` | 只有文本错误，无 `ErrorCode`；补宽松形态前必须先有错误码映射 | 等 `error_support.hpp` 的映射扩展到 eventfd/CreateEventW |
| `platform::FutexWaitWord` | 返回 `FutexWaitOutcome` 枚举 | 不是 bool/`ErrorPtr`；枚举本身就是结果（唤醒/值变/超时/非法） | **不做**：没有需要忽略的「错误出口」 |
| `platform::LastErrorCode` / `SteadyNanos` / `SleepNanos` | 返回 `int`/`int64`/`void` | 不报告失败（`SleepNanos` 契约是「返回即睡满」） | **不做**：无错误出口可宽松化 |

> 备注：`os` / `network` 的接口数量大（30+），迁移必须**逐接口评估**「失败是否
> 可忽略」，不能机械地全部加 `= nullptr`——给业务路径开宽松口子比不提供更危险。

---

## 4. 变更记录

| 日期 | 变更 | 验证 |
|---|---|---|
| 2026-11-10 | 建立本清单；`platform` 3 个接口落地严格/宽松双形态 + `std::nullptr_t` 转发 + 警告块 + `TODO(loose-api)` 标记；新增 `src/platform/error_support.hpp` 错误码映射；`tests/platform` 补 Loose API 用例 | `grep` 条数 3/3；`tests/platform` 独立工程 532 checks / 0 failures；根 `.build-todo1` 构建与 ctest 见交付报告 |


---

## 5. 新接口的正确范式：`Result<T>` + 结构化绑定（**优先**）

> **用户 2026-11-10 指出**：C++ 里表达「Go 的 `v, err := f()`」**不应该**用
> `f(..., ErrorPtr* err)` 输出参数——那只是**改造旧接口**时的兼容手段。
> 新接口应该直接返回可解构的类型。

### 5.1 项目已有先例（不要另造）

| 位置 | 形态 | 用法 |
|---|---|---|
| `include/go2cpp/go/error.go.hpp:186` | `template <typename T> struct Result { T value{}; error err; ... }` | `auto [v, err] = f();` |
| `include/go2cpp/go/chan.go.hpp:119` | `std::pair<T, bool> Recv()` | `auto [v, ok] = ch.Recv();` |
| `include/go2cpp/go/context.go.hpp:83` | `Context::WithCancel` 返回可解构类型 | `auto [ctx, cancel] = ...;` |

### 5.2 新接口写法（**推荐**）

```cpp
// 声明：返回 Result<T>，调用方一句解构
namespace go2cpp::net {
Result<Listener> Listen(std::string_view network, std::string_view address);
}

// 调用：
auto [ln, err] = go2cpp::net::Listen("tcp4", "127.0.0.1:8080");
if (err) {
    LOG(ERROR) << "listen failed: " << err->Message();
    return;
}
// ln 有效
```

**为什么优于 `ErrorPtr*` 输出参数**：
1. **编译器强制**：漏判 `err` 时（未使用变量）`-Wunused-variable` 会警告——**比输出参数的「可以无视」更安全**；
2. **无「可空指针」歧义**：不需要 `nullptr` 语义约定；
3. **链式/`if` 初始化可用**：`if (auto [v, err] = f(); !err) { ... }`；
4. **和 Go 源码一一对应**：`go2cpp` 是 Go→C++ 转换项目，**保留多返回值形状**便于人工对照。

### 5.3 两套并存的分工（**必须写清**）

| 场景 | 用哪个 | 理由 |
|---|---|---|
| **新接口** | `Result<T>` / `std::pair<T,E>` + 结构化绑定 | 上面 4 条优势 |
| **改造旧接口**（不能改签名，如 `AtomicRename` 已有 `int*` 调用方） | `ErrorPtr* err = nullptr` 宽松重载 | 零破坏迁移；旧调用方一行不改 |
| **void 结果** | `Status`（`go/error.go.hpp` 里的 `struct Status { error err; }`） | 对应 Go 的 `func f() error` |
| **纯查询/无失败** | 直接返回值 | 不要为了统一而套 `Result` |

### 5.4 迁移建议（按优先级）

1. **新增的 `platform`/`os`/`network` 接口** → 直接 `Result<T>`（**不要**再用 `ErrorPtr*`）；
2. **已有 `ErrorPtr*` 的旧接口**（`tunnel`/`relay`/`frame`/`bento`）→ 保留，但**新增的兄弟接口**走 `Result<T>`；
3. **`go::Result<T>` 与 `error::ErrorPtr` 的桥接**（两套错误类型）→ 单独立项，别在本次混做。

### 5.5 反例（**不要这样写**）

```cpp
// ❌ 硬搬 Go 到 C++：调用方必须记得传一个指针，且 nullptr 语义靠约定
bool Listen(std::string_view network, std::string_view address,
            Listener* out, ErrorPtr* err = nullptr);

// ✅ C++ 的做法：返回值可解构
Result<Listener> Listen(std::string_view network, std::string_view address);
```
