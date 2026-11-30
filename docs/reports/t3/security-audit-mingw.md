# MinGW × MSVC 跨编译器安全审计（T3 子线 1）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 仓库：`/UserData/CodexWorkSpace/Go2cpp`（WSL 真树，非 `E:\CodexWorkspace\Go2Cpp` 旧副本）；分支 `feat/isolated`；基线 `b71c7d8`（2026-11-22 复核）。
- 方法：**只读审计**（未改 `src/`、`include/`、`cmake/`、`tests/`）。MinGW 用交叉工具链 `x86_64-w64-mingw32-g++-posix (GCC) 13-posix` 在 `/tmp/sec-build` 独立配置并实测；MSVC 无实机（本会话无 `cl.exe`），MSVC 列均为**静态核查 cmake + 该编译器默认行为**，已标注。
- 规模：`src/`+`include/` 共 720 个 TU/头；`memcpy|memmove` 458 处；`thread_local` 声明 51 处；`new (std::nothrow)` 39 处。

## 1. 越界与整数溢出

| 项 | MinGW 状态 | MSVC 状态 | 证据 | 风险 | 建议 |
|---|---|---|---|---|---|
| 大小减法/指针差 | 抽查 12 处，10 处有上界/夹取；2 处依赖调用方前置检查 | 同源同风险 | 安全例：`writer.hpp:560` 的 `m_n-count` 由 `:575` 的 `result.count > m_n` 兜底；`stun_message.cpp:664-667` 显式 `min` 夹取（注释记为历史修复）；`deflate_reader.hpp:1010-1038`、`os/shm.cpp:566-598`、`tunnel/mux.cpp:788-824`、`metadata_store.cpp:221`、`websocket.cpp:580`、`crypto.cpp:294`、`srtp.cpp:109`、`orm.hpp:682` 均先算 `first/count` 再拷贝 | 低 | 保持；建议为其补边界单元测试 |
| 整数乘法/截断 | 无 32 位乘法硬化 | 无 `/RTCc` 等 | `media/frame.hpp:81-99`：`ComputeStride()` 返回 `int`，`width*4` 为 int 乘法，`PlaneBytes()` 可产出巨大/负值；`codec.cpp:206,211` 用 `row*height` 分配并按 `uint32_t` 截断 `payload_bytes`。media 默认 OFF（`Go2CppMedia.cmake`），且 `VideoFrame::Valid()` 仅查 `width/height>0` | P3 | 对 `width/height` 加上限（如 ≤16384）并在 size_t 域做乘法 |
| FORTIFY | **无效**：实测 `-D_FORTIFY_SOURCE=2` 后无 `__USE_FORTIFY_LEVEL` 宏，`objdump -dr` 仍调用 `memcpy`（无 `__memcpy_chk`）；全构建 0/196 TU 定义 FORTIFY | `/GS` 默认开（见第 2 项），无 `/sdl` | 预处理 `-E -dM` 只出 `_FORTIFY_SOURCE 2`；cmake 全树 grep `FORTIFY_SOURCE` = 0 处 | 中 | 不依赖 FORTIFY；MinGW 侧以边界测试 + ASan 兜底，MSVC 侧可加 `/sdl` |

## 2. 栈保护

| 项 | MinGW 状态 | MSVC 状态 | 证据 | 风险 | 建议 |
|---|---|---|---|---|---|
| canary | **全树未启用**；且 6 个并发热库 + storage/kv/leveldb/migration **显式关闭** | 未显式写 `/GS`；MSVC x64 **默认 `/GS` 开**（静态推断，未实机） | GCC 13 `-Q --help=common`：`-fstack-protector* [disabled]`；`Go2CppModules.cmake:135,154-155` 追加 `-fno-stack-protector`；`Go2CppStorage.cmake:73`、`Go2CppKv.cmake:60`、`Go2CppLevelDb.cmake:97`、`Go2CppMigration.cmake:27` 同。实测项目 flags 下 196 TU 中 **12** 个含 `-fno-stack-protector`，其余无任何保护选项 | P2 | 对**解析边界 TU**（network/p2p/tunnel/media/relay）启用 `-fstack-protector-strong`；热路径保留关闭（已有 ASan/边界测试依据） |
| `__stack_chk_fail` 链接 | **正常**：加 `-fstack-protector-strong` 后引用 3 处、链接成功；动态导入 `libssp-0.dll`；`-Wl,-Bstatic -lssp` 后 `__stack_chk_fail` 静态进 exe（`objdump -t` 5 个符号） | 由 CRT 提供 | 实测：默认 `stack_chk_refs=0`，strong `=3`；`objdump -p` 的 `DLL Name: libssp-0.dll` | 中 | 若启用，必须同时 `-Wl,-Bstatic -lssp -Wl,-Bdynamic`（否则新增 DLL 分发依赖） |
| 产物复核 | `fiber.cpp.obj`、`io_backend.cpp.obj` 的 `__stack_chk_fail` 引用均为 **0** | 未实机 | `objdump -dr /tmp/sec-build/CMakeFiles/go2cpp_fiber.dir/src/concurrency/fiber.cpp.obj \| grep -c stack_chk_fail` → 0 | — | 与上条同一修复项 |

## 3. TLS 与线程安全

| 项 | MinGW 状态 | MSVC 状态 | 证据 | 风险 | 建议 |
|---|---|---|---|---|---|
| 非平凡 `thread_local` | **仍有 1 处裸对象**：`io_backend.cpp:45 thread_local std::string t_last_backend_create_error;`（写入中文错误消息，>15B 即堆分配；线程退出析构走 emutls 回调顺序，项目已实测 0xC0000374） | 无 emutls 问题，同代码在 MSVC 下安全 | 51 处声明全量分类：唯一非平凡裸对象是 `io_backend.cpp:45`；`context.cpp:1339`、`channel.hpp:1164`、`fiber.cpp:4488` 等均已改为「平凡 TLS 指针 + 惰性 new」，注释明确（`context.cpp:1337-1341`、`channel.hpp:1156-1163`、`context_backend_win32.cpp:53-60`） | P1 | 改为 `static thread_local std::string*` + 惰性 `new (std::nothrow)`，或改用进程级 `std::mutex` 保护的 map；**必须修** |
| Win32 TLS 泄漏 | `TlsAlloc` 只调一次（`context_backend_win32.cpp:66`），每线程 `new TlsState`（约 32B）故意不释放，析构不参与 C++ 回调 | 不适用 | `context_backend_win32.cpp:53-60` 注释「状态对象故意泄漏（进程生命周期）」；`TlsAlloc` 无 `TlsFree` | 低 | 可接受（线程数有限；若未来长时间频繁建线程再改为池化） |

## 4. 异常安全

| 项 | MinGW 状态 | MSVC 状态 | 证据 | 风险 | 建议 |
|---|---|---|---|---|---|
| C++ 异常 × SEH | **已知硬限制**：`CreateFiber/SwitchToFiber` 后端下「跨 fiber 的 C++ 异常 → 0xC0000005」「非创建线程首次 resume → 0xC0000005」；asm 后端注释同 | `/EHsc` 已启用（`CMakeLists.txt:27-31`），SEH 语义正常；同受 fiber 边界限制 | `context_backend_win32_asm.cpp:10-14` 明确记录三类崩溃；`fiber.cpp:2267,2527,2793` 记录 0xC0000005 判别；`test_fiber.cpp:458` 设计为「异常停在 Fiber 边界内，父 Fiber 用显式结果处理」 | 中（已知设计约束，非回归） | 在公共 API 文档声明「异常不得跨 fiber 边界」；`fiber.cpp` 已有多处 `catch(...)`（385/419/581/647/889…）兜底 |
| `noexcept` 契约 | 未发现显式 `throw` 位于 `noexcept` 函数体；析构函数体 `throw` 近似扫描 0 处 | 同源 | `context.cpp:1343-1352` 的 `noexcept` 工厂内 `new` 用 `try/catch(...)` 兜底；`channel.hpp:233` 注释「刻意不加 noexcept」 | 低 | 保持；新增 slot/热路径函数沿用「nothrow + 兜底」模板 |
| nothrow 空指针 | `base64.cpp:246-249`、`rpc/client.cpp:309-312`（及 `rpc/server.cpp` 同型多处）：`new (std::nothrow)` 后**未检查 nullptr** 就直接解引用 | 同风险 | `if (scratch_slot == nullptr) scratch_slot = new (std::nothrow) std::string(); std::string& scratch = *scratch_slot;` | P2 | 加 `if (slot == nullptr) return ...` 或回退到局部对象 |

## 5. 内存泄漏 / 双重释放

| 项 | MinGW 状态 | MSVC 状态 | 证据 | 风险 | 建议 |
|---|---|---|---|---|---|
| nothrow 缓存所有权 | 39 处 `new (std::nothrow)`，线程缓存对象**故意常驻**（进程生命周期），关键处有注释；OOM 未检查见上 | 同源 | `logging/log.cpp:55` 有 nullptr 检查；`channel.hpp:1156-1163`、`fiber.cpp:208`、`context.cpp:1337-1341` 明写「故意不释放」；`debug_event_ring.cpp:111` 同 | 低 | 接受；仅补 OOM 检查 |
| `malloc/free` | 4 处：`storage/arena.cpp:67-76,97-105`，`malloc/realloc` 失败均 `std::abort()`（明确失败语义），free 在析构 `:24-26` | 同源 | `arena.cpp` 全量阅读；无裸 `free` 不配对 | 低 | 保持 |
| `new[]/delete[]` | `memtable.cpp:47` `new Slot[]` ↔ `:55 ~MemTable delete[]`；jitter_buffer/json 用 `unique_ptr<T[]>` | 同源 | `memtable.cpp:55`；`jitter_buffer.cpp:77-80,466`；`document.hpp:589` | 低 | 保持 |
| HANDLE | 获取点仅 3 类：`wake_event.cpp:60/84`（`CreateEventW` + 输家关闭）、`steady_clock.cpp:88-120`（`ScopedSleepTimer` RAII）、`event_loop.cpp:846`（复用 WakeEvent）；**无**生产 `CreateFile/OpenProcess/CreatePipe` | 同源 | `wake_event.cpp:48,60,84`；`steady_clock.cpp:109-120`；全树 `CreateFile / OpenProcess / CreatePipe` 仅注释/文档 | 低 | 保持 |
| SOCKET | 23 处 `closesocket`；`Socket::~Socket`（`socket.cpp:809`）、`SocketStream`（`:2258`）、`rd_net SocketGuard`（`:1203`）、`DatagramSocket::Close`（`:1844`）覆盖 | 同源 | `closesocket` 全局清单；无裸 `SOCKET` 成员未关路径 | 低 | 保持 |

## 6. 安全相关构建选项

| 项 | MinGW 状态 | MSVC 状态 | 证据 | 风险 | 建议 |
|---|---|---|---|---|---|
| `-fstack-clash-protection` | 未设；但 Windows ABI 对大栈帧默认调 `___chkstk_ms`（实测 `Big()` 反汇编 `mov $0x40008,%eax; call; sub %rax,%rsp`） | MSVC 由 `/GS` + `__chkstk` 覆盖 | GCC 13 支持该选项（实测编译成功）；项目 0 处设置 | 低 | 显式加 `-fstack-clash-protection` 无害，可加 |
| `-fcf-protection`（CET） | 未设（默认 none）；实测 `-fcf-protection=full` 生成 `endbr64`（3 处），但 PE 无 `.note.gnu.property` 标记 | MSVC 用 `/guard:cf`（CFG），未设 | `-Q --help=common` 默认 none；`objdump -h` 无 note | P2 | MinGW 加 `-fcf-protection=full` 需验证 Windows 加载器是否启用（当前无标记，收益不确定）；MSVC 建议加 `/guard:cf` |
| `/guard:cf`（MSVC CFG） | — | **未启用** | `CMakeLists.txt:27-31` 的 MSVC 分支只有 `/EHsc /utf-8 /DNOMINMAX /DWIN32_LEAN_AND_MEAN /D_CRT_SECURE_NO_WARNINGS`；全树 grep `guard:cf` = 0 | P2 | 给 MSVC 加 `/guard:cf`（静态库链接进 exe 时生效；需 `dumpbin /headers` 验证 `Guard CF` 位） |
| `/DYNAMICBASE`、`/NXCOMPAT` | **默认已开**：实测 exe `DllCharacteristics 0x160` = `HIGH_ENTROPY_VA(0x20)+DYNAMIC_BASE(0x40)+NX_COMPAT(0x100)` | 未显式写，MSVC 链接器默认开（静态推断） | `objdump -p probe.exe` 两次（默认/strong 链接）均为 0x160 | 低 | 保持；可在 cmake 显式声明以防未来被覆盖 |
| `-D_FORTIFY_SOURCE=2` | 未设，且实测无效（见第 1 项） | 无对应；`/GS /sdl` 是替代 | 196 TU 中 0 个含 FORTIFY | 中 | 见第 1 项 |

## 结论

**必须修（P1，已确认的 MinGW 运行时风险）**
1. `src/network/io_backend.cpp:45` 的裸 `thread_local std::string` —— 违反本项目已用 32 处清零的 MinGW emutls 规则，是唯一残留的非平凡 TLS 对象；改为平凡指针 + 惰性 `new`（对齐 `channel.hpp:1164` 模板），并加「故意不释放」注释。

**必须修（P2，安全基线加固）**
2. MinGW 全树无栈保护（且热路径显式关闭）：至少对**网络/协议解析边界 TU** 启用 `-fstack-protector-strong`（`network`、`p2p`、`tunnel`、`relay`、`media`），链接侧加 `-Wl,-Bstatic -lssp -Wl,-Bdynamic`，否则会新增 `libssp-0.dll` 运行期依赖（实测）。

**建议修（P2）**
3. MSVC 加 `/guard:cf`；MinGW 视 Windows 加载器验证结果决定 `-fcf-protection=full`（当前生成的 `endbr64` 无 PE 标记）。
4. `new (std::nothrow)` 的 OOM 空指针检查（`base64.cpp:246`、`rpc/client.cpp:309` 及 `rpc/server.cpp` 同型点）。
5. `media/frame.hpp` 的 `int` 尺寸乘法和 `codec.cpp` 的 `uint32_t` 截断加上限（media 默认 OFF，优先级低）。

**可接受（不修）**
- `TlsAlloc`/每线程 `TlsState` 故意泄漏（`context_backend_win32.cpp:53-60`，进程生命周期，约 24B/线程）。
- 线程缓存 `nothrow` 对象不释放（注释齐全，进程生命周期）。
- 跨 fiber C++ 异常 0xC0000005（已知设计约束；`test_fiber.cpp:458` 已按「不跨 fiber」设计，`fiber.cpp` 多处 `catch(...)` 兜底）——需在 API 文档声明。
- MinGW 无 FORTIFY（平台限制，无 `__memcpy_chk` 可用），以边界检查 + ASan 兜底。

## 附：实测命令与关键输出（MinGW GCC 13-posix，`/tmp/sec-build`）

```
$ ~/mingw-root/usr/bin/x86_64-w64-mingw32-g++-posix --version | head -1
x86_64-w64-mingw32-g++-posix (GCC) 13-posix
$ g++ -Q --help=common | grep stack-protector      → 全部 [disabled]
默认 -O2 编译 + objdump：stack_chk_refs=0
加 -fstack-protector-strong：stack_chk_refs=3，链接成功，DLL Name 含 libssp-0.dll
加 -Wl,-Bstatic -lssp：__stack_chk_fail 进入 exe（objdump -t 5 个符号）
-D_FORTIFY_SOURCE=2：无 __USE_FORTIFY_LEVEL；memcpy 仍为 memcpy（无 __memcpy_chk）
-fcf-protection=full：endbr64 ×3，无 .note.gnu.property
PE: DllCharacteristics 0x160（DYNAMICBASE|NXCOMPAT|HIGH_ENTROPY_VA）
cmake MinGW 196 TU：12 个含 -fno-stack-protector，0 个含 FORTIFY
```
