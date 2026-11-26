# Go2Cpp 项目完整交接文档（99-handoff-full）

> 生成：2026-11-26 18:00（Asia/Shanghai）｜真树 `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
> 分支 `feat/isolated`｜HEAD 见 `git log -1`（本文件生成时 `05c2ca9` 之后）
> 用途：**项目全览 + 模块问题 + 当前工作 + 进度 + 问题 + 交接建议**（给接手的人/agent）

---

## 一、项目全览

### 1.1 定位
**Go2Cpp**：用 **C++17/20** 实现 **Go 运行时语义**（goroutine/scheduler/fiber/channel/select/GC 风格内存/标准库子集）+
**网络/传输/分布式基础设施**（tunnel/rpc/p2p/relay/distributed/storage），目标是在 C++ 里获得「类 Go 的并发编程体验 + 三平台可用」。

### 1.2 模块结构（67 个 `go2cpp_*` 库目标）
| 层 | 模块 |
|---|---|
| **核心运行时**（closure 32） | `runtime`、`concurrency`（scheduler/fiber/channel/context/sync/future/io/**select/channel_base/fiber_channel**）、`context`、`error`、`log`、`config`、`reflect`、`os`、`math`、`rand`、`path`、`container`（**KInline 9 容器**）、`compress`、`encoding`、`hash`、`json`、`platform`、`tools` |
| **网络**（closure 16） | `network`、`tunnel`（含 **Windows Schannel**）、`rpc`、`p2p`（TURN/ICE）、`relay`、`relay_pipe`、`storage`、`kv`、`leveldb`、`cache`、`bufio`、`metrics`、`debug` |
| **分布式**（closure 18） | `distributed`（**新代码已暂停**）、`bento`（app/net/media/frame）、`go_api`、`monitor`、`rd_net` |

### 1.3 规模与平台
- **代码**：`include/go2cpp/**` 421 个公共头、**3,978 个公开符号**（API 冻结基线）；67 个库目标；~1500 个测试 exe。
- **三平台**：**Linux g++ 13.3**（主开发）、**MinGW GCC 13.2**、**MSVC 19.44**（**性能基线**）。
- **构建**：Linux `.build-p204`（Ninja/Release）；MinGW `E:\CodexWorkspace\Go2Cpp-sync\build-mingw13b`；MSVC `build-msvc`；
  ASan `.build-asan`/`.build-p1core-asan`；TSan 由 `tests/concurrency/run_tsan.sh` 独立构建。
- **CMake 关键开关**：`GO2CPP_CORE_ONLY`（裁剪预设）、`GO2CPP_MODULE_<X>`（模块开关，**数据组 8 模块已修复生效**）、`GO2CPP_BUILD_TESTS`、`GO2CPP_WITH_TLS`。

---

## 二、验收状态（T3，有条件通过）

- **判定：有条件通过**（`docs/reports/t3/acceptance-2026-11-24.md` §8/§9/§9.8）；**用户未点头前不宣称通过/冻结**；API **v0.9.0-rc1 候选**（未冻结）。
- **全量 ctest**：**373 = 370 通过 + 3 已知 Skipped（`tools-migration`/`tools-cli`/`tools-replay`）+ 0 失败**（§9.8）。
- **三平台正确性**：Linux **370/371**（1 个 relay flaky）、MinGW **255/259（98.5%）**、MSVC **271/275（98.5%）**；fail 全为跑法/flaky，**0 稳定产品缺陷**。
- **性能**：MSVC 基线（`05-PERF.md` §15 绝对线：hub≤250ns、lease≤35ns、fast cap0≤150ns、fiber cap0≤300ns、spsc≤20ns）；
  **MinGW 性能已关闭**（04 §10）；Linux vs MSVC 16 项（§14）。
- **豁免**（有理由记录）：通过率 100%（跑法类已归零）、0 warning（MSVC C4324 106 条 alignas 性能设计）、MinGW ≤10%。

---

## 三、模块问题（T3 四份巡检报告汇总）

### 3.1 四份报告与结论
| 报告 | commit | 结论 |
|---|---|---|
| **高可用**（横切） | `eb34527` | 80 项（10 维 × 8 组）：**PASS 54 / RISK 21 / FAIL 5** |
| **核心组** | `b122aef` | 稳定中偏强 / 性能强 / 扩展强 / **可用中**——**未达工业级冻结门槛** |
| **数据组** | `c06eba8` | 正确性 B+ / 性能 A- / 扩展 B / 安全 B / 文档 B- |
| **网络组** | `842bdce`+`5aed867` | 正确性 B / 扩展 A− / **性能疑回归（tunnel 1401 vs 1951 MiB/s，未归因）** |

### 3.2 P0/P1/P2 与修复状态

**P0（4 项，已全部修复）**：`0a88070`
1. `tunnel/server.cpp:2058/3448` **Stop/析构 UAF** → 修：`WaitWorkers` 超时 ERROR + 析构阻塞到 `active==0`（**ASan 红→绿**）；
2. `rpc/server.cpp:936-941` **Stop Join 无超时 → 永久挂** → 修：5s 总预算 + 超时 detach + 保活列表 + `shared_ptr<ServiceRegistry>`（**5001ms 测试**）；
3. `tunnel/rpc accept` 无退避（**EMFILE 100% CPU**）→ 修：1–100ms 指数退避 + 限频 ERROR + `go2cpp_tunnel_accept_errors_total`（**无 EMFILE 注入单测，残余风险**）；
4. `distributed/transport.cpp:485` detach 无 try/catch（**terminate**）→ 修：try/catch 回滚 + `max_connections` 默认 1024（**测试通过**）。

**P1（核心组 4 项，已全部修复）**：`2816db6`
5. `fiber_channel.hpp` 拷贝抛 → **接收者永久 park** → 修：临时 T + TrySelect 提交 + nothrow move（**红→绿，3 failures 变异**）；
6. `channel.cpp` Select disarm 可抛 → **UAF** → 修：disarm 全 `noexcept`（锁集预分配复用，**编译期变异红→绿**）；
7. `run_tsan.sh` 无 CI race 门禁 → 修：新增 3 个 TSan 测试、只构建插桩库、默认 `TSAN_DEBUG_DUMP=OFF`、失败非零退出（**7/7 CLEAN**）；
8. `context-channel.md` 行号越界 → 修：**全部符号化**（`SelectValue:111`/`SelectProbe:422`/`SelectResult:737`）。

**P1（数据组 1 项，已修复）**：`ff1cf42` + `cce914a`
9. **KInline `erase(first,last)` 崩溃**（ASan SEGV + UBSan null load）→ 修：内联段按固定下标 + 哈希段按稳定节点指针（**红→绿，376,940 checks / 0 报告，+242 行测试**）。

**P2（已修复）**：`ff1cf42`
10. move-only V 契约不符 → `static_assert(is_copy_constructible)`；
11. Migrate 栈数组 → `::operator new` 裸块（N=65536 × 131,073 元素验证）；
12. `GO2CPP_MODULE_*` 对 8 数据模块不生效 → 全部 `if (...)` 包裹 + `if (TARGET go2cpp_metrics)` 守卫（**METRICS=OFF 配置成功、目标消失**）；
13. 缺 `json/container/storage.md` → **已新建**；`container.hpp` 聚合 KInline。

**P2（已修复）**：`d450429`
14. **单模块 OFF 的 Tests 守卫**——`FULL_MODULES` 改扫全清单 + `Go2CppCoreTests` 加 `if (TARGET ...)`（**红→绿证据**）。

**仍记录在案的 P1/P2（未修/等决策）**：
- **Windows TLS E2E 未验证**（C1，`tls_schannel.hpp` 1,322 行零自动化测试；**需 Windows 实机**）；
- **明文 token**（C3，`tunnel/client.cpp:575-583`；**依赖 C1**）；
- **relay_stop flaky**（10 次 3 红；`[srv] ok` 101 vs `size=100` 矛盾未解；已按 B 接受）；
- **tunnel 吞吐疑回归**（1401 vs 1951 MiB/s，**未归因**）；
- **`TSAN_DEBUG_DUMP=ON` 的 9 个既有 race**（`sync.cpp:2704` 锁外读 `m_waiters.size()`）；
- **全项目无熔断器**（仅拒绝式保护）。

### 3.3 强项（巡检确认）
`relay_pipe` 有界队列 + watchdog、`storage` WAL、`p2p` TURN `max_allocations`、`http` 读写预算、`tunnel` 准入/drain、
`KInline` 零 STL 容器依赖 + 三档性能（大档 deque 1.04 / string 1.11）、`FiberChannel` cap0 **119.2ns vs 基线 146.5（-18.6%）**。

---

## 四、现在的主要工作

**T3 四维加固**（用户 2026-11-26 指令：**优先保证存量模块：稳定/高性能/高扩展/高可用**；分布式新代码暂停）：
1. **稳定**：全量 ctest 保持零失败（373=370+3 Skipped）；relay flaky 记录在案；
2. **高可用**（**已修 4 个 P0 + 2 个 P1**）：见 §3.2；
3. **高性能**：KInline/FiberChannel 已达标；**tunnel 吞吐疑回归待归因**；
4. **高扩展**：裁剪开关已修（数据组 8 模块 + 单模块 Tests 守卫）；**B4 拆 runtime 等用户点头**（2–3 周）。

---

## 五、进度（commit 时间线，自 2026-11-24）

| 日期 | 内容 | commit |
|---|---|---|
| 11-24 | 验收报告（有条件通过） | `0ecc57e` |
| 11-24 | API v0.9.0-rc1 冻结候选 | `e1d67e1` |
| 11-24/25 | Channel 族重命名三步（`Channel`→`ContextChannel`、`FastChannel`→`Channel`）+ 文档 | `3de03b7`/`803731d`/`6a17fac` |
| 11-25 | Channel 重命名验证（10 PASS/1 FAIL→已修） | `df64686`/`913a15c`/`74d17fb` |
| 11-25 | Select 全局唯一（抽取 + Channel 复用） | `3940ed5`/`5a9b8f1` |
| 11-25 | C++17 CRTP 契约 | `b67fd76` |
| 11-25 | FiberChannel（-18.6% cap0） | `86b7d75`/`7441cb6`/`0aab5e6` |
| 11-25 | 分布式调研 12 场景 | `6ba007d` |
| 11-25 | KInline 三批（a9a223a/9cbb8d6/2089811） | — |
| 11-25 | 验收报告 §9 | `c37ac65` |
| 11-26 | 全量 ctest §9.8 | `10b6231` |
| 11-26 | 分布式 FencingGuard 回滚 | `d39f660` |
| 11-26 | T3 四份巡检报告 | `eb34527`/`b122aef`/`c06eba8`/`842bdce`/`5aed867` |
| 11-26 | 数据组 P1/P2 修复 | `ff1cf42` + `cce914a` |
| 11-26 | 高可用 P0-1..4 + P1-5 修复 | `0a88070` |
| 11-26 | 核心组 P1-1..4 修复 | `2816db6` |
| 11-26 | 单模块 OFF 的 Tests 守卫 | `d450429` |
| 11-26 | 自我循环交接文档 | `0d0b09a` |

---

## 六、问题与风险（接手必读）

### 6.1 未完成（按优先级）
1. **C1 Windows TLS E2E**（需 Windows 实机；沙箱无法创建 CAPI 密钥容器）——`tls_schannel.hpp` 已实现、**零自动化测试、E2E 未验证**；
2. **C3 明文 token**（依赖 C1）；
3. **API v1.0.0 冻结**（等用户点头；当前 v0.9.0-rc1；基线 `symbols_dedup=3978`，`scripts/api_surface_scan.py` 可复现）；
4. **B4 模块复用中间层**（拆 runtime → sched/net/dist，2–3 周；等用户 go/no-go）；
5. **D 全部**（Go API 全量覆盖 28.37%——**常用集 818/818 已 100%**；子线 B 未开发）。

### 6.2 残余风险（记录在案）
- `relay_stop` flaky（10 次 3 红，根因未完全定位）；
- tunnel 吞吐疑回归（1401 vs 1951 MiB/s，未归因）；
- `TSAN_DEBUG_DUMP=ON` 的 9 个既有 race（`sync.cpp:2704`）；
- `P0-3` 无 EMFILE 注入单测（仅代码审查 + 回归）；
- `P0-1` 病态永卡回调会让析构阻塞（已注释，优于 UAF）；
- `P0-2` 保活泄漏是有意（handler 无 deadline 时）；
- 全项目无熔断器。

### 6.3 用户偏好（必须遵守）
- **不把失败写成通过**；**提交指名文件**（禁 `git add -A`/裸 commit）；**每轮 6-8 行汇报**；**简体中文**；
- **distributed 新代码暂停**（FencingGuard 已 revert）；
- **KInline 保持零 STL 容器依赖 + 禁止为性能牺牲语义**；
- **资源约束**：同时 ≤3 个 agent（文件不冲突）、禁 MSBuild 全量、bench n=5、每轮 kill 进程（0 残留）；
- **路径陷阱**：`write` 写 `/UserData/...` 会落 `E:\UserData\...`，**必须写 `.dsh_tmp` 再 `wsl cp`**。

---

## 七、交接建议

1. **先读**：本文件 → `docs/reports/t3/acceptance-2026-11-24.md`（§8/§9/§9.8）→ 四份巡检报告 → `docs/longrun/10-progress.md`；
2. **先验证**：`git log -1` + `git status`（应干净）+ `ninja -C .build-p204 go2cpp_tests -j4`（0 error）+
   `ctest --test-dir .build-p204 -R 'select|fast_channel|fiber_channel|kinline'`（应全绿）；
3. **优先做**（等用户决策或自行判断）：C1 实机 E2E（若有实机）→ tunnel 吞吐归因 → API 冻结（用户点头）→ B4（2–3 周）；
4. **定时任务**：旧任务 `schedule-9b4f5361` 已 **paused**（父 agent 手动停）；**需要恢复时**：`schedule_edit(id, active=true)` 或 `schedule_create` 重建；
5. **不要**：重开分布式新代码、把 relay flaky 当产品缺陷深挖（已按 B 接受）、在未验证时宣称 C1 通过。
