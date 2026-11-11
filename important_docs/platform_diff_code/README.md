# 代码级等价迁移参考（platform_diff_code）

> **最终验收标准（用户 2026-11-09）**：
> **本项目所有 Linux 相关代码，都必须在开源库（带名字和版本）里找到等价实现，并给出等价迁移方案。**
> **姊妹文档**：`important_docs/platform_diff/`（**API 语义层**：48 类系统调用 × Windows 等价 × 三档判定）；
> 本文档是**代码级**：逐个 `文件:行` → 开源库 `文件:函数` → 迁移方案。
> **增量**：本文档持续增补；`INVENTORY.md` 的「状态」列是覆盖度的唯一依据。

---

> **2026-11-11 回写说明**：上表第 7/9/10/13/16/17/29/33 条经本轮**逐条核实代码**后
> 确认早已修复（依据见各行括号内），原状态列仍标 P0/P1 属文档滞后。
> 这不是「顺手改文档」——**过时的 P0 会诱导后续轮次重复修已修代码**，
> 本轮审计已看到 README 与 `bento.md`/`network.md` 的核实结论直接冲突。
>
> 仍待处理的条目（未在本次回写范围）：#6、#8、#11、#12、#14、#15、#18–#28、#30–#32、
> #34–#35。其中 **#8/#11/#12/#18/#22/#27/#31/#40** 审计也认为可能已修，
> 但本轮未逐条核实，**留待下一轮**，不预先把它们标成已修。

## 0. 与 `platform_diff/` 的分工（不要重复）

| 文档 | 粒度 | 回答什么 |
|---|---|---|
| `platform_diff/` | **API 语义** | 「`sendmsg` 在 Windows 有什么等价 API？语义差在哪？」 |
| **`platform_diff_code/`** | **代码点** | 「`socket.cpp:1461` 这行 `sendmsg` 调用，libuv 1.53 的哪个函数做了等价的事？我该怎么改？」 |

---

## 1. 验收标准（每个代码点必须四件齐）

| # | 项 | 要求 | 反例（不合格） |
|---|---|---|---|
| 1 | **代码点定位** | `文件:行` + **原代码片段**（3-5 行） | 「某处调用了 sendmsg」 |
| 2 | **开源库等价实现** | **项目名 + 版本 + `文件:函数`（可 read 到）** | 「libuv 有这个」 |
| 3 | **等价性说明** | 为什么等价（或差在哪 + 补偿） | 「照抄即可」 |
| 4 | **迁移方案** | 改后代码骨架 / 调用层替换点 | 「封装一下」 |

> **三档判定**沿用 `00-method.md`：`等价` / `近似等价（须论证）` / `不可能等价（须论证）`。
> **「开源库必须带版本」**：同一 API 在不同版本行为可能不同（如 libuv 的 AFD 路径）。

---

## 2. 覆盖度目标（分三级，按「产品代码优先」）

| 级别 | 范围 | 代码点数（估） | 目标 | 状态 |
|---|---|---:|---|---|
| **L1 产品代码** | `src/` + `include/` | ~1200 | **100% 覆盖**（每个代码点都有四件） | 增量中 |
| **L2 测试代码** | `tests/` | ~1100 | 覆盖「引用平台 API 的测试」+ 说明为何不需要迁移 | 待开始 |
| **L3 工具/基准/示例** | `benchmarks/` `tools/` `user/` `app/` `mcp/` | ~800 | **抽样 + 分类说明**（工具类可不迁移，但必须标注） | 待开始 |

**总盘**：3302 个代码点 / 452 个文件（`INVENTORY.md` 有逐文件清单）。

---

## 3. 目录结构

```
platform_diff_code/
├── README.md              # 本文（验收标准 + 覆盖度）
├── INVENTORY.md           # 全量清单：452 文件 × 代码点数 × 分类 × 状态
├── by-module/             # 按模块分析（主体）
│   ├── concurrency.md     # futex/channel/sync/parking_condition/fiber
│   ├── network.md         # epoll/socket/io_backend/hook
│   ├── os.md              # proc/file/dir/pty/shm/mq/monitor
│   ├── storage.md         # wal/sstable/rename/fsync
│   ├── time.md            # clock_gettime/nanosleep
│   ├── memory.md          # mmap/mprotect
│   ├── signals.md         # signal/sigaltstack
│   └── ...
└── by-api/                # 按 API 反查（可选）
```

---

## 4. 分析模板（每个代码点一段，**格式固定**）

```markdown
### `src/network/socket.cpp:1461`

**原代码**（Linux 分支）
```cpp
return sendmsg(fd, message, flags);          // 一次提交 iovec 数组
```

**开源库等价实现**：libuv **1.53.0** `src/unix/udp.c:uv__udp_sendmsg` ↔ `src/win/udp.c:uv__udp_send`（`WSASend`）
**等价性**：`近似等价`——libuv 在 Windows 侧**不合并多段**，而是要求调用方已构造 WSABUF 数组；
差异：段数上限（`WSABUF.dwBufferCount` 是 DWORD）、单段 ≤4GiB-1。
**迁移方案**：
1. 用 `WSASendMsg`（`WSAIoctl` 取指针）保持 scatter-gather 语义；
2. 降级路径按序合并成单缓冲（一次拷贝，保边界）；
3. 参考本项目已落地的 `SendMsgOnce`（`socket.cpp:410-492`）。
```

---

## 5. 增量机制

1. 每完成一个模块 → 更新 `INVENTORY.md` 的**状态列**（`TODO` → `DOING` → `DONE`）；
2. 每完成一个模块 → 在本文 §6「进度」加一行（模块 / 代码点数 / 已完成 / commit）；
3. **不允许**把「抽样代表」写成「已覆盖」——INVENTORY 逐文件计数，抽查可对账。

---

## 6. 进度（每完成一个模块更新）

> **口径提醒（2026-11-11 核对）**：本表 `✅ DONE` 指**文档覆盖度**（每个代码点都有四件），**不是**代码已落地。
> 实测反例：`src/os` 标 DONE，但 `loadavg()` / `CountFdsOf` 等目标接口仍不存在；`src/storage` 标 DONE，
> 而 Windows 写坏二进制（缺 `O_BINARY`）直到 `6978e7c` 才修。判定代码状态请看 `ACCEPTANCE-MATRIX.md` 的「结论」列。

| 模块 | 文件数 | 代码点数 | 已完成 | 状态 | commit |
|---|---:|---:|---:|---|---|
| `src/concurrency` | 8 | 135 | **135** | ✅ DONE | `7586fe7` |
| `src/network` | 10 | 199 | **199** | ✅ DONE | `d7c21d9` |
| `src/os` | 22 | 269 | **269** | ✅ DONE | 本提交 |
| `src/platform` | 5 | 31 | **31** | ✅ DONE | `b04467f` |
| 其余 14 模块（`misc-modules.md`） | 30 | 107 | **107** | ✅ DONE | `b04467f` |
| `src/storage` | 4 | 29 | **29** | ✅ DONE | 本提交 |
| `src/path` | 1 | 34 | **34** | ✅ DONE | 本提交 |
| `src/debug` | 4 | 50 | **50** | ✅ DONE | 本提交 |
| `src/bento` | 15 | 119 | **119** | ✅ DONE | 本提交 |
| `src/rd_net` | 2 | 27 | **27** | ✅ DONE | 本提交 |
| `src/media` | 3 | 27 | **27** | ✅ DONE | 本提交 |
| `include/go2cpp` | 64 | 365 | **365** | ✅ DONE | 本提交 |
| `tests/concurrency` | 29 | 187 | **187** | ✅ DONE（L2） | `00a4fac` |
| `tests/network` | 20 | 204 | **204** | ✅ DONE（L2） | `00a4fac` |
| `tests/bento` | 47 | 297 | **297** | ✅ DONE（L2） | 本提交 |
| `tests/os` | 13 | 185 | **185** | ✅ DONE（L2） | 本提交 |
| `tests/*` 其余 26 子模块 | 79 | 373 | **373** | ✅ DONE（L2） | `08a7f71` |
| L3 工具/基准/示例 | 96 | 664 | **664** | ✅ DONE（L3） | `00a4fac` |

---

## 7. 不可迁移的代码点（必须显式标注，不假装）

| 类型 | 例子 | 处理 |
|---|---|---|
| Linux 专属功能 | `bpf/` eBPF 程序、`/proc/sys` 调优 | 标 `不可能等价` + 给能力位/显式拒绝方案 |
| 测试代码里的 Linux 专属断言 | `tests/os/monitor/` 读 `/proc` | 标 `测试不迁移` + Windows 侧 SKIP 理由 |
| 工具/基准 | `tools/startup_cost/` 用 futex 测 park 延迟 | 标 `工具不迁移` + 给 Windows 替代测法 |

---

## 8. 待重构清单（文档阶段发现，**统一在代码阶段处理**）

> 这些是**逐行读代码**发现的真实问题——都不是编译错误，Linux 上也都能跑。
> 它们**不在文档范围**（文档只记录），但必须在代码阶段逐条修掉。
> 每条都有精确位置与修法；来源标注在「发现于」列。

| # | 问题 | 位置 | 类型 | 优先级 | 发现于 |
|---|---|---|---|---|---|
| 1 | ✅ **已修（`P0-1`）** `hook_win32_stub.cpp` 从未被编译 | `cmake/Go2CppModules.cmake:357` | 构建 | ~~P0~~ 已修 | `network.md` §1.10 |
| 2 | ✅ **已修（`P0-2`）** `proc.cpp` 死代码搬出为 `src/os/proc_win.cpp`（394 行），**首次编译修了 6 类错误** | `src/os/proc_win.cpp` | 架构 | ~~P0~~ 已修 | `os.md` §0.4 |
| 3 | ✅ **已修（`P0-3`）** timer 静态单例 → 每次调用独立 timer + RAII；**Windows 真机：旧实现 30s 挂死 → 新实现 800 次全过（1.020–1.746ms）、句柄 48→48 无泄漏** | `src/platform/steady_clock.cpp` | 并发 | ~~P0~~ 已修 | 早期审计 §2 |
| 4 | ✅ **已修（`P0-4`）** 5 处改走 `LastSocketErrno()`（Win = `WsaToErrno(platform::LastSocketErrorCode())`），`WsaToErrno` 补 `WSAEINPROGRESS`/`WSAEALREADY`；顺带修**既有链接缺陷**（`go2cpp_network` 未链 `go2cpp_platform` → shared 下 31 个 target 失败） | `src/network/socket.cpp`、`cmake/Go2CppModules.cmake:568` | 正确性 | ~~P0~~ 已修 | `02-socket.md` §5.1 |
| 5 | 🟡 **部分已修（`P0-5`）** `bento` 交叉失败 **12 → 3**：新增符号级适配层 `bento/net/platform_compat.hpp`；**仍 3 个失败**属 Linux 专有能力（`link.cpp` errqueue/eventfd/recvmmsg、`capability.cpp` ifaddrs/epoll/statfs、`file_browser.cpp` lstat/fdopendir/fstatat），等 `platform/` 能力下沉 | `src/bento/**`、`cmake/Go2CppBento.cmake` | 构建 | P0 部分修 | `bento.md` §0.6 |
| 6 | **`capability.cpp` 分层泄漏**：底座职责（`epoll_create1`/`getifaddrs`/`statfs`）放在应用层 | `src/bento/app/capability.cpp:348/509/550` | 架构 | **P1** | `bento.md` §0.6 |
| 7 | **`timeBeginPeriod` 无配对 `timeEndPeriod`**：无条件调用 → 全局功耗副作用 | `src/platform/futex.hpp:211-217` | 资源 | ✅ **已修**（已移除调用） | `05-time.md` §7 |
| 8 | **`ProcessStats` 返回全 0 假数据**：`/proc` 打不开时 `fd_count` 无条件写 0（违反「不编造」自述） | `src/debug/debug_server.cpp:1445/1465/1473` | 正确性 | **P1** | `debug.md` §1.5 |
| 9 | **`CommitNoReplace` 在非 Linux 是空实现**：恒 `false`、`status` 未设 → 静默失效 | `src/bento/app/fetch.cpp:1562` | 正确性 | ✅ **已修** | `bento.md` §5 |
| 10 | **`Abs` 用 ANSI `_getcwd`**：非 UTF-8 路径乱码 | `src/path/filepath.cpp:957` | 正确性 | ✅ **已修** | `path.md` §1.5 |
| 11 | **`io_backend` 的 ONESHOT/ET 三处矛盾**：注释说 ONESHOT、`:87` 是 `EPOLLET`、`supports_one_shot()` 返回 false、`io.cpp:346` 又写 ONESHOT | `src/network/io_backend.cpp:66-72/87`、`io.cpp:346` | 注释一致性 | **P2** | `network.md` §1.10 |
| 12 | **`udp_batch.cpp` 靠整函数门「假装不支持」**：非 Linux 整函数 `#if` 掉，`Open`/`SendBatch`/`RecvBatch` 全 `return false` | `src/bento/net/udp_batch.cpp:164/201` | 架构 | **P2** | `bento.md` §2.3 |
| 13 | **`kv.cpp` mmap 后立即 `unlink`**：Windows 上打开中的文件删不掉，此路径**必然失败** | `src/storage/kv.cpp:1196-1199` | 正确性 | ✅ **已修** | `storage.md` |
| 14 | **`media` 三文件无 `_WIN32` 门 + CMake 无条件编译** | `src/media/*`、`cmake/Go2CppMedia.cmake:74-95` | 构建 | **P0** | `media.md` |
| 15 | **`capture_x11` 不受 `MEDIA_HAVE_X11` 控制**——**无 X11 的 Linux 上也编不过**（不只 Windows） | `src/media/capture_x11.cpp`、`cmake/Go2CppMedia.cmake` | 构建 | **P0** | `media.md` |
| 16 | **`fdatasync` 被 `#if defined(__linux__)` 包住**：非 Linux **静默不刷盘就 rename** | `src/storage/sstable.cpp:296-300` | 正确性 | ✅ **已修**（三平台分支） | `storage.md` |
| 17 | **Windows 上设 `SO_REUSEADDR`**：libuv 明确**不设**（会允许端口劫持） | `src/rd_net/socket.cpp:1507` | 正确性 | ✅ **已修** | `rd_net.md` |
| 18 | **测试侧也设了 `SO_REUSEADDR`**：应改 `SO_EXCLUSIVEADDRUSE`（Windows 上 `REUSEADDR` 允许端口劫持） | `tests/rd_net/test_socket.cpp:376/1078` | 正确性 | **P1** | `tests-misc.md` |
| 19 | **`tests/storage` 整模块 Windows 编不过**：10 文件零 `_WIN32` 门，`mkdtemp("/tmp")` 编译期就死；崩溃恢复用 `fork` | `tests/storage/**` | 构建 | **P1** | `tests-misc.md` |
| 20 | **bench 脚本静默输出空值**：`cut -f1 /proc/loadavg` 在 Windows 上输出空串，**报告会被采信** | `tests/bench/run_*.sh` | 正确性 | **P2** | `tests-misc.md` |
| 21 | `test_debug_dump` 在非 Linux 上**静默消失**（既不编译也不 SKIP 提示） | `tests/debug/` | 可观测性 | **P2** | `tests-misc.md` |
| 22 | `test_lease_clockjump` **「假通过」**（条件不满足时直接返回成功） | `tests/relay/test_lease_clockjump.cpp` | 正确性 | **P2** | `tests-misc.md` |
| 23 | `temp_dir` 逻辑**复制 13 份**（各处各写一遍） | `tests/**` | 重复 | **P2** | `tests-misc.md` |
| 24 | `WaitReadable` **两处各写一份** | `tests/**` | 重复 | **P2** | `tests-misc.md` |
| 25 | `tests/path` **缺中文路径用例**（UTF-8/UTF-16 转换未被测） | `tests/path/` | 覆盖 | **P2** | `tests-misc.md` |
| 26 | INVENTORY 把 `tests/container` **误分类** | `INVENTORY.md` | 文档 | **P3** | `tests-misc.md` |
| 27 | `WaitForSingleObject(INFINITE)` 早醒（APC）不重算剩余时间，比 `nanosleep` 的 `EINTR` 续睡少一层保护 | `src/platform/steady_clock.cpp:170-172` | 正确性 | **P1** | `misc-modules.md` |
| 28 | `FormatMessageW` 文本自带 `\r\n` 未裁剪 → 日志出现空行（libuv `error.c:49` 专门处理过） | `src/platform/last_error.cpp:52` | 正确性 | **P2** | `misc-modules.md` |
| 29 | **`AtomicRename` 无重试**：目标被打开时随机 `ERROR_ACCESS_DENIED`（curl `lib/rename.c:41` 重试 1 s）；跨卷时 `MoveFileEx` 退化成拷贝+删、**不再原子** | `src/platform/atomic_file.cpp:43` | 正确性 | ✅ **已修**（有重试） | `misc-modules.md` |
| 30 | `ReadFile`/`WriteFile` 失败一律转 `EIO`，丢掉 `GetLastError()` → 排障看不出权限/磁盘满/句柄无效 | `src/app/resource.cpp:64`、`:94` | 可观测性 | **P2** | `misc-modules.md` |
| 31 | **裸 `<unistd.h>`** 在 MSVC 上不存在；MinGW 有所以没炸，**MSVC 直接编不过** | `src/app/resource.cpp:31` | 构建 | **P0** | `misc-modules.md` |
| 32 | `MSG_NOSIGNAL`/`SHUT_*` 常量在 **6 个文件**里各写一遍 | `gateway.cpp:59`、`net.cpp:358`、`transport.cpp:240`、`main.cpp:41/57`、`file_transfer_demo.cpp:294` | 重复 | **P2** | `misc-modules.md` |
| 33 | `last_error.hpp` **缺 `IsConnReset`**：对端关闭 Linux 返 `EPIPE`/`ECONNRESET`、Windows 返 `WSAECONNRESET`，调用方无处判断 | `src/platform/last_error.hpp` | 正确性 | ✅ **已修** | `misc-modules.md` |
| 34 | `SIGPIPE` 忽略逻辑**复制两份**，应抽 `platform::IgnoreSigpipeForWrite()` | `src/tunnel/*_main.cpp:251`、`:221` | 重复 | **P2** | `misc-modules.md` |
| 35 | `SpliceEnabledFromEnv()` 在 Windows 仍读 `GO2CPP_TUNNEL_SPLICE`，即使 `Supported()` 为 false → 环境变量误导运维 | `src/relay/splice_pipe.cpp:473` | 可观测性 | **P2** | `misc-modules.md` |
| 36 | 日志用 `%Z` 时 Windows `strftime` 返回**本地化时区名**（「中国标准时间」），与 Linux `CST` 不一致 | `src/logging/log.cpp` 使用方 | 正确性 | **P3** | `misc-modules.md` |
| 37 | Windows on **ARM64** 的 SHA-256 加密扩展未启用（`#elif defined(__x86_64__)` 不覆盖 ARM64） | `src/hash/sha256.cpp:375` | 性能 | **P3** | `misc-modules.md` |
| 38 | `metadata_store.cpp` 的 `_commit` 等价于**全量刷** `fsync` → Windows 上 WAL 追加吞吐掉一个数量级 | `src/distributed/metadata_store.cpp:331` | 性能 | **P1** | `misc-modules.md` |
| 39 | **eBPF 探针的 Windows 降级两种混用**：`tcp_monitor.cpp:17` 空 TU、`net_ebpf_monitor.cpp:440` 错误串——同一能力两套降级、且都没有能力位 | `bpf/`（7 探针/49 处 `SEC()`） | 架构 | **P1** | `Q09-ebpf.md` |
| 40 | **`bento` 的 `m_fd` 是 `int`**：Win64 的 `SOCKET` 是 `UINT_PTR`（8 字节），存进 `int` 会截断——高句柄值场景会失效 | `include/go2cpp/bento/net/link.hpp`（`m_fd` 声明） | 正确性 | **P1** | `#5` 修复时发现 |
| 41 | **`bento/net/tcp_proxy` 的 3 个 fd 仍是 `int`**（`m_listen_fd`/`listen_fd`/`target_fd`）：与 #40 同类截断风险，`#40` 修复时未在清单内故未动 | `src/bento/net/tcp_proxy.cpp`、`tcp_proxy.hpp` | 正确性 | **P1** | `#40` 修复时发现 |
| 42 | **`io.cpp` 的 registration token 高 32 位编码限制**：token 用 32 位打包 `(slot << 16) | generation`，Windows 64 位 `SOCKET` 的完整句柄无法装进 token 路由（原有已知项，本次 `intptr_t` 修复未扩大） | `src/network/io.cpp` | 架构 | **P2** | `network` 句柄修复时确认 |
| 43 | **OpenSSL `SSL_set_fd(int)` 只收 `int`**：Windows 的 `SOCKET` 无法原样传入（上游 API 限制，只能传低 32 位或改用 `BIO_new_socket` 的 `int` 通道） | `src/network/http2/tls_transport.cpp` | 上游限制 | **P2** | `network` 句柄修复时确认 |
| 44 | **`Json` 析构的 `flat_array_1000` 性能：实测溢价 `+15.6%`**（base 1740.80 ns / CV 4.62% vs ctrl 1506.49 / 4.63%，倍率 1.1555，**绑核 10 + 5 轮 + 逐轮 load1 门禁**）。**两次订正史**：+44%（未绑核粗测）→ +25%（绑核单次）→ **+15.6%（本表，合格基准）**。**根治需把 `array_t` 换自定义容器**（`B-min`，约 30 处改动，收益上限 -20%）；`~Json` 移出 header 实测**反而慢 59% 且破坏 header-only**。**现阶段维持现状**（P2 + 非热路径），见 `platform_diff/RESEARCH-error-and-json-dtor.md` | `include/go2cpp/tools/json.hpp` | **性能** | **P2** | `#137` 根治时发现 + 2026-11-10 三次复测 |
| 45 | **`media_capture` 在 `ctest -j4` 全量下偶发失败**（`borrowed->last_capture_borrowed()`=0，X11 并发竞争；单跑与 `-j1` 均通过）。**建议给 `media_*` 加 `RESOURCE_LOCK`** | `tests/media/*` + `cmake/Go2CppTests.cmake` | **测试稳定性** | **P2** | 测试接线时发现（2026-11-10） |

### 修法要点（按优先级）

| # | 修法 |
|---|---|
| 1 | 把内层 `if(WIN32)` 提到外层，或改 `if (WIN32) … elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux")` |
| 2 | 拆 `src/os/proc_win.cpp`（搬 920–1112）、`proc.cpp` 收窄为 `#if !defined(_WIN32)`、CMake 分平台、Windows CI 加 `-fsyntax-only` |
| 5 | 逐个文件把头改成 `#include "go2cpp/platform/net_types.hpp"`，`Go2CppBento.cmake` 加 `WIN32` 分支 |
| 6 | 下沉到 `src/platform/capability_probe.cpp`（`ProbeEpoll`/`ProbeGetifaddrs`/`ProbeTmpfs`/`ProbeUnixSocket`） |
| 7 | 改为按需启用 + `timeEndPeriod` 配对（或用 `CreateWaitableTimerEx(HIGH_RESOLUTION)` 免副作用） |
| 8 | 用 `GetProcessMemoryInfo`/`GetProcessHandleCount` 填真实值；**拿不到就不写字段** |
| 9 | 补非 Linux 实现：返回明确的「不支持」或走跨平台的 rename 方案 |
| 10 | 改两阶段 `GetCurrentDirectoryW` + `WC_ERR_INVALID_CHARS`（CPython `posixmodule.c:3431`） |
| 11 | 三处统一（建议按实际行为 `EPOLLET` 改注释与 `supports_one_shot()`） |
| 12 | `reuse_port` 强制 `false` + 显式 `ENOTSUP`，去掉整函数门 |

> **为什么单列**：这些问题**互相独立**，散落在 7 个模块文档里；代码阶段若按模块推进，
> 很容易「只修了本模块看到的那个」。统一清单保证**一条不漏**。


---

## 9. 审查台账

两轮审查（一致性/点数对账、可执行性抽查）的结论与第三轮复验的实测数字见
[`AUDIT-R2.md`](AUDIT-R2.md)：四档和 211/211、可执行性 A14/B26/C0/D0/E0、
`文件:函数` 14/15、项目行号 15/15。