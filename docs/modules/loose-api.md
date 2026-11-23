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
| 状态 | ✅ `platform` 3 个已落地；`tunnel` 15 / `relay` 2 / `frame` 2 已补 `= nullptr` + 警告块 + `TODO(loose-api)`（**行为不变**）；`bento` **结构上不适用**（见 §3） |
| 标记数 | `grep -rh 'TODO(loose-api):' include/go2cpp/ \| wc -l` → **22**（platform 3 + tunnel 15 + relay 2 + frame 2） |
| 最后更新 | 2026-11-23 |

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

> **`tunnel` / `relay` / `frame` 不需要 `std::nullptr_t` 转发**：这些模块
> **没有**旧 `int*` / `std::string*` 重载，`Foo(args, nullptr)` 只匹配
> `ErrorPtr*`，不存在歧义。别照搬平台层的转发重载。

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

## 2. 已实现清单

### 2.1 `go2cpp::platform`（示范模块，3 个）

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

**验证**：`grep -rh 'TODO(loose-api):' include/go2cpp/platform/ | wc -l` → **3**。
测试：`tests/platform/test_platform.cpp`（`TestLooseApi*` 三组用例），覆盖
严格失败码、宽松 `nullptr` 无诊断、宽松传有效 `err` 与严格逐字一致、成功清空、
旧 `int*` 形态兼容；独立工程与根 ctest 都会跑（见 `tests/platform/CMakeLists.txt`）。

### 2.2 `go2cpp::tunnel`（本批新增，15 个）

> 本批只补**调用形态**：`ErrorPtr* err = nullptr`、`⚠️ Loose API` 警告块、
> `// TODO(loose-api):` 标记。**未改任何实现**——既有实现全部已用
> `if (err != nullptr)` 守卫（`src/tunnel/protocol.cpp` 的 `Fail()` helper、
> `mux.cpp` / `server.cpp` / `client.cpp` 的失败分支），所以省略 `err` 的行为
> 就是「不写错误对象」。
>
> 签名列省略了参数名以便阅读；完整声明见 `include/go2cpp/tunnel/*.hpp`。

| 接口 | 模块 | 严格版签名 | 宽松版签名 | 忽略错误的后果 | 允许的场景 | 状态 |
|---|---|---|---|---|---|---|
| `EncodeHello` | tunnel | `bool EncodeHello(const Hello&, std::vector<std::uint8_t>*, ErrorPtr*)` | 同左，`err = nullptr` | 注册包编不出来被静默：客户端表现为「一直重连」，日志无线索 | **无**（仅探测/测试代码）；编码失败是参数错误 | ✅ 已标记（**不推荐宽松调用**） |
| `DecodeHello` | tunnel | `bool DecodeHello(const std::uint8_t*, std::size_t, Hello*, ErrorPtr*)` | 同左，`err = nullptr` | 无法区分「版本不符」与「长度越界」；畸形 HELLO 静默失败 | 已决定断开整条连接、不需区分畸形种类 | ✅ 已标记 |
| `EncodeHelloAck` | tunnel | `bool EncodeHelloAck(const HelloAck&, std::vector<std::uint8_t>*, ErrorPtr*)` | 同左，`err = nullptr` | ACK 编码失败被静默：客户端一直等 ACK 到超时，服务端无日志 | **无**；编码失败是参数错误 | ✅ 已标记（**不推荐宽松调用**） |
| `DecodeHelloAck` | tunnel | `bool DecodeHelloAck(const std::uint8_t*, std::size_t, HelloAck*, ErrorPtr*)` | 同左，`err = nullptr` | 无法区分「status 非法」与「长度越界」；客户端只能盲目重连 | 已决定断开连接、不需区分畸形种类 | ✅ 已标记 |
| `EncodeOpen` | tunnel | `bool EncodeOpen(const Open&, std::vector<std::uint8_t>*, ErrorPtr*)` | 同左，`err = nullptr` | 打开流失败被静默：浏览器连接挂住直到超时，服务端无 OPEN 记录 | **无**（仅探测/测试代码） | ✅ 已标记（**不推荐宽松调用**） |
| `DecodeOpen` | tunnel | `bool DecodeOpen(const std::uint8_t*, std::size_t, Open*, ErrorPtr*)` | 同左，`err = nullptr` | 畸形 OPEN 静默失败：客户端无法定位是 peer_ip 超长还是长度不足 | 已决定断开连接、不需分类 | ✅ 已标记 |
| `EncodeData` | tunnel | `bool EncodeData(std::uint32_t, const std::uint8_t*, std::size_t, std::vector<std::uint8_t>*, ErrorPtr*)` | 同左，`err = nullptr` | `length` 超限被静默：该段数据**静默丢失**（丢数据比报错更糟） | **无**；业务路径禁止 | ✅ 已标记（**不推荐宽松调用**） |
| `DecodeData` | tunnel | `bool DecodeData(const std::uint8_t*, std::size_t, DataFrame*, ErrorPtr*)` | 同左，`err = nullptr` | 畸形 DATA 静默失败：流被关闭但不知道是长度不足还是别的原因 | 已决定断开连接、不需分类 | ✅ 已标记 |
| `EncodeClose` | tunnel | `bool EncodeClose(const Close&, std::vector<std::uint8_t>*, ErrorPtr*)` | 同左，`err = nullptr` | CLOSE 发不出被静默：对端可能继续发流直到空闲超时 | **无**（仅探测/测试代码） | ✅ 已标记（**不推荐宽松调用**） |
| `DecodeClose` | tunnel | `bool DecodeClose(const std::uint8_t*, std::size_t, Close*, ErrorPtr*)` | 同左，`err = nullptr` | 畸形 CLOSE 静默失败：关闭原因（`code`）丢失，无法统计断连类型 | 已决定断开连接、不需分类 | ✅ 已标记 |
| `EncodeGoAway` | tunnel | `bool EncodeGoAway(const GoAway&, std::vector<std::uint8_t>*, ErrorPtr*)` | 同左，`err = nullptr` | 优雅关闭通知发不出被静默：对端继续发新流，drain 超时 | **无**；编码失败是参数错误 | ✅ 已标记（**不推荐宽松调用**） |
| `DecodeGoAway` | tunnel | `bool DecodeGoAway(const std::uint8_t*, std::size_t, GoAway*, ErrorPtr*)` | 同左，`err = nullptr` | 畸形 GOAWAY 静默失败：客户端不知道服务端为何 drain，只能重连 | 已决定断开连接、不需分类 | ✅ 已标记 |
| `MuxSession::Start` | tunnel | `bool Start(OnOpen, ErrorPtr*)` | 同左，`err = nullptr` | 无法区分「已启动」「空连接」「线程创建失败」；后者会让会话**永久不工作** | **无**（仅测试夹具只断言 false 时） | ✅ 已标记（**不推荐宽松调用**） |
| `TunnelServer::Start` | tunnel | `bool Start(ErrorPtr*)` | 同左，`err = nullptr` | 无法区分控制端口/公网端口监听失败与线程失败；服务起不来且无日志，不可运维 | **无**；启动失败是唯一失败出口 | ✅ 已标记（**不推荐宽松调用**） |
| `TunnelClient::Start` | tunnel | `bool Start(ErrorPtr*)` | 同左，`err = nullptr` | 无法区分「已启动」与「线程创建失败」；后者意味着客户端**永不重连** | **无**（仅测试夹具只断言 false 时） | ✅ 已标记（**不推荐宽松调用**） |

### 2.3 `go2cpp::relay`（本批新增，2 个）

> 这两个 `Run(ctx, err)` 是**非虚成员函数**（`RelayPipe` / `SplicePipe` 均为
> `final`），加默认参数不影响 ABI、不影响既有覆写（没有虚函数）。
>
> 注意 `Run(ErrorPtr* err)` 的**一参便捷重载**没有默认参数、也不是宽松形态：
> `Run(&err)` 选它（等价 `Run(Background(), &err)`），`Run(ctx)` 才走宽松。

| 接口 | 模块 | 严格版签名 | 宽松版签名 | 忽略错误的后果 | 允许的场景 | 状态 |
|---|---|---|---|---|---|---|
| `SplicePipe::Run` | relay | `bool Run(const ContextPtr& ctx, ErrorPtr* err)` | `bool Run(const ContextPtr& ctx, ErrorPtr* err = nullptr)` | 无法区分「对端重置」「本端写失败」「已调用过 Run」「平台不支持 splice」；`timeouts` 统计之外无原因 | 连接拆除 / 进程退出时的 best-effort 转发收尾（只关心跑完没） | ✅ 已标记 |
| `RelayPipe::Run` | relay | `bool Run(const ContextPtr& ctx, ErrorPtr* err)` | `bool Run(const ContextPtr& ctx, ErrorPtr* err = nullptr)` | 无法区分「对端重置」「本端写失败」「重复调用」「取消」；`false` 后无法决定重试还是放弃 | 连接拆除 / 进程退出时的 best-effort 转发收尾 | ✅ 已标记 |

实现侧同样**未改**：`src/relay/splice_pipe.cpp`、`src/relay/relay_pipe.cpp` 的
所有失败分支都已在 `if (err != nullptr)` 内写 `*err`，且成功路径会清空 `*err`。

### 2.4 `go2cpp::frame`（本批新增，2 个；`err` 类型不同）

> **形态差异（重要）**：本模块的 `err` 是 `frame::Error*`（`ErrorCode` + 文本的
> **值类型**），**不是** `go2cpp::error::ErrorPtr`。本清单收录它是为了统一
> 「可空诊断出口」的调用纪律；宽松形态只是**省略诊断出口**，不涉及错误对象
> 分配。`ErrorCode` 是模块私有的 9 值枚举（`kBadMagic` / `kChecksumMismatch` …），
> 不进公共 `error::ErrorCode` 映射。
>
> 实现已支持 `nullptr`：`FrameCodec::SetError()` 第一行就是
> `if (err == nullptr) return;`。

| 接口 | 模块 | 严格版签名 | 宽松版签名 | 忽略错误的后果 | 允许的场景 | 状态 |
|---|---|---|---|---|---|---|
| `FrameCodec::Encode` | frame | `bool Encode(const Frame&, std::vector<std::uint8_t>*, Error* err) const` | `bool Encode(const Frame&, std::vector<std::uint8_t>*, Error* err = nullptr) const` | 无法区分 `kPayloadTooLarge` / `kInvalidSpec` / `kInvalidArgument`；编码 bug 难定位（帧发不出去但无原因） | **仅**测试里只关心「能不能编码」 | ✅ 已标记（**不推荐宽松调用**） |
| `FrameCodec::Feed` | frame | `bool Feed(const std::uint8_t*, std::size_t, std::vector<Frame>*, std::size_t*, Error* err)` | `bool Feed(..., Error* err = nullptr)` | 无法区分 `kBadMagic` / `kBadVersion` / `kChecksumMismatch` / `kLengthExceeded`；断连原因丢失 | 接收循环已决定「畸形即断开整条连接」、且连接级日志另记原因 | ✅ 已标记 |

### 2.5 宽松理由分类与计划（本次收编）

> §2.1–2.4 的「允许的场景」列回答了每个接口**为什么**允许宽松；本节按类别
> 汇总，并给出**计划**。源码里每个宽松入口上方的 `TODO(loose-api)` 都指向
> 本文件 §2，不存在「TODO 无人认领」。

| 类别 | 接口（模块） | 为什么宽松 | 计划 |
|---|---|---|---|
| 解码（tunnel 6 个 + frame 1 个） | `DecodeHello`/`DecodeHelloAck`/`DecodeOpen`/`DecodeData`/`DecodeClose`/`DecodeGoAway`、`FrameCodec::Feed` | 调用方已决定「畸形即断开整条连接」，不需要区分畸形种类 | 保持；排障/统计路径必须传 `err`；不新增业务路径的省略调用 |
| 编码（tunnel 6 个 + frame 1 个） | `EncodeHello`/`EncodeHelloAck`/`EncodeOpen`/`EncodeData`/`EncodeClose`/`EncodeGoAway`、`FrameCodec::Encode` | 仅探测/测试代码；编码失败即参数错误，结果本就要丢弃 | 保持「技术上允许、文档标不推荐」；业务路径必须严格 |
| 生命周期 `Start`（tunnel 3 个） | `MuxSession::Start`/`TunnelServer::Start`/`TunnelClient::Start` | 仅测试夹具在「只断言 false」时省略 | 不推荐；运维/启动路径必须严格（失败要有原因） |
| 收尾（relay 2 个） | `SplicePipe::Run`/`RelayPipe::Run` | 连接拆除/进程退出时只关心跑完没 | 保持；需要重试或诊断时必须严格 |
| 平台（platform 3 个） | `AtomicRename`/`DeleteFileIfExists`/`SetReuseAddr` | best-effort 清理/选项设置，失败可继续 | 保持；WAL/SST/配置提交路径禁止宽松 |

**计划**：形态与登记已由 `2274cc9`（platform 3 个）、`570d4a8`（tunnel/relay/frame 19 个）
和 `aa10aa9`（同批核对）完成，**本批无代码行为变更**；下一批按 §3.3 先做 `os` / `network` 的
`ErrorPtr` 迁移，再评估 `tunnel::net` 的文本错误出口；`bento` 按 §3.2 不做。
**验收口径**：`grep -rn 'TODO(loose-api)' src/ include/ | wc -l` = 22，且每条
都能在本文件 §2 找到对应行。

---

## 3. 候选但未做（TODO）

### 3.1 已完成（本批）

| 模块 | 结果 | 验证 |
|---|---|---|
| `tunnel` | ✅ **已完成**：15 个接口补 `= nullptr` + `⚠️ Loose API` + `TODO(loose-api)` | `grep -rh 'TODO(loose-api):' include/go2cpp/tunnel/ \| wc -l` → 15 |
| `relay` | ✅ **已完成**：2 个 `Run(ctx, err)` 同上（便捷重载 `Run(ErrorPtr*)` 保持不变） | 同上 → 2 |
| `frame` | ✅ **已完成**：2 个（`err` 是 `frame::Error*`，形态见 §2.4） | 同上 → 2 |

**本批未做的事（留待下一批评估）**：只补了**形态**与**文档**，没有放宽任何
调用纪律、没有改测试、没有把现有调用点改成省略 `err`。§2.2/§2.4 表格「状态」
列标了 **不推荐宽松调用** 的 **10 个**接口（3 个 `Start` + 6 个 tunnel
`Encode*` + 1 个 `frame::FrameCodec::Encode`）**只是在技术上允许省略**，不代表
推荐——它们失败时必须能看到原因。

### 3.2 不适用（结构上无法加 `= nullptr`）

| 模块 | 现状 | 为什么不适合 | 结论 |
|---|---|---|---|
| `bento` | 错误以**返回值** `bento::error::ErrorPtr`（`shared_ptr<const Error>`，自有体系）传递，如 `ErrorPtr LoadFromString(...)`；另有 `SessionError` 值枚举 | **没有 `ErrorPtr* err` 出参**——错误是返回的 `shared_ptr`，要「忽略」就是丢弃返回值（已有 `[[nodiscard]]` 语义之外的显式选择），不存在可省略的**参数**；且 `bento::error` 是独立错误体系，与 `go2cpp::error::ErrorPtr` 不是同一类型，强行引入 `= nullptr` 出口会制造第二套错误传递约定 | **不做**（保持返回值形态；新接口按 §5 用 `Result<T>`） |

### 3.3 其它仍待做

| 模块 | 现状 | 缺口 | 处理顺序 |
|---|---|---|---|
| `os` | `OsError` / `ProcErrorCode` / `Result<T>` | 无 `ErrorPtr` 形态；`OsError` 是自己的词表 | 先做 `OsError` → `ErrorCode` 桥接，再给 `ErrorPtr` 形态 |
| `network` | `int error` + `ok()` + `Result` | 无 `ErrorPtr` 形态；错误域混用 `errno`/WSA | 与 `os` 同批，先统一错误码映射 |
| `tunnel::net` | `bool Dial(..., std::string* err)` / `Listen(..., std::string* err, int backlog)`，`err` 已有 `= nullptr` | 错误出口是**文本** `std::string`，不是 `ErrorPtr`；无法程序化判码 | 待 `net` 层接入 `ErrorPtr` 后按本清单迁移（属 `tunnel` 模块、但不是本批的 `ErrorPtr* err` 接口） |
| `platform::WakeEvent::Open` | `bool Open(std::string* err = nullptr)` | 只有文本错误，无 `ErrorCode`；补宽松形态前必须先有错误码映射 | 等 `error_support.hpp` 的映射扩展到 eventfd/CreateEventW |
| `platform::FutexWaitWord` | 返回 `FutexWaitOutcome` 枚举 | 不是 bool/`ErrorPtr`；枚举本身就是结果（唤醒/值变/超时/非法） | **不做**：没有需要忽略的「错误出口」 |
| `platform::LastErrorCode` / `SteadyNanos` / `SleepNanos` | 返回 `int`/`int64`/`void` | 不报告失败（`SleepNanos` 契约是「返回即睡满」） | **不做**：无错误出口可宽松化 |

> 备注：`os` / `network` 的接口数量大（30+），迁移必须**逐接口评估**「失败是否
> 可忽略」，不能机械地全部加 `= nullptr`——给业务路径开宽松口子比不提供更危险。
> 本批 `tunnel` / `relay` / `frame` 的 19 个接口同理：**默认参数只是形态**，
> 是否允许省略由 §2 各表的「允许的场景」列决定，不是「都能省」。

---

## 4. 变更记录

| 日期 | 变更 | 验证 |
|---|---|---|
| 2026-11-23 | **核对与收编**：`grep -rn 'TODO(loose-api)' src/ include/` → **22** 处，全部已带「§2」指针；新增 §2.5（宽松理由分类 + 计划）；`tunnel/protocol.hpp` 的 12 处 TODO 措辞统一为「已登记 docs/modules/loose-api.md §2」 | `grep` 22/22；本条 diff 仅 `docs/modules/loose-api.md` + `include/go2cpp/tunnel/protocol.hpp`（注释）；纯文本，未构建（同任务另有 tunnel.md 行号与 server_main.cpp 帮助文本修正） |
| 2026-11-10 | 建立本清单；`platform` 3 个接口落地严格/宽松双形态 + `std::nullptr_t` 转发 + 警告块 + `TODO(loose-api)` 标记；新增 `src/platform/error_support.hpp` 错误码映射；`tests/platform` 补 Loose API 用例 | `grep` 条数 3/3；`tests/platform` 独立工程 532 checks / 0 failures；根 `.build-todo1` 构建与 ctest 见交付报告 |
| 2026-11-09 | **本批**：`tunnel` 15 个、`relay` 2 个、`frame` 2 个补 `= nullptr` + `⚠️ Loose API` 警告块 + `TODO(loose-api)` 标记；**未改任何实现/`src/`**；`bento` 判定为结构上不适用并留在 §3；新增 §2.2–2.4 清单表与 §3.1/3.2 分类 | `grep -rh 'TODO(loose-api):' include/go2cpp/ \| wc -l` → **22**；`cmake -S . -B .build-loose` + `--build -j8` **exit 0**（HEAD `ccf920e`）；`ctest --test-dir .build-loose -j4`：**305 tests / 1 failed**（`go2cpp_debug_module_demo` 并行偶发——单跑复跑通过，且该 demo 不 include 本批任何头文件）；`g++ -std=c++17 -I include -fsyntax-only` 验证 17 个宽松调用可编译；`git diff --stat` 仅 `include/` + `docs/`（无 `src/`） |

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
2. **已有 `ErrorPtr*` 的旧接口**（`tunnel`/`relay`/`frame`）→ 保留（本批已补宽松形态），但**新增的兄弟接口**走 `Result<T>`；
3. **`go::Result<T>` 与 `error::ErrorPtr` 的桥接**（两套错误类型）→ 单独立项，别在本次混做。

### 5.5 反例（**不要这样写**）

```cpp
// ❌ 硬搬 Go 到 C++：调用方必须记得传一个指针，且 nullptr 语义靠约定
bool Listen(std::string_view network, std::string_view address,
            Listener* out, ErrorPtr* err = nullptr);

// ✅ C++ 的做法：返回值可解构
Result<Listener> Listen(std::string_view network, std::string_view address);
```
