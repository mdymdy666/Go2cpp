# 阶段二：跨平台收尾与全量验收（自动驾驶计划）

> **主线**：对跨平台任务**极其高质量**的收尾。
> **启动**：2026-11-10 13:50（用户指令）。
> **定时**：`schedule-73c82977` 每 30 分钟一轮。

---

## 0. 硬约束（来自 `PROJECT_RULES.md` + 本任务要求）

| # | 约束 |
|---|---|
| 1 | **不许声称未经验证的事**——每个结论必须有命令 + 输出 + commit hash |
| 2 | **压测单样本 100 ms – 1 s**，**5 轮 CV < 5%**，绑核 + 低负载门禁 |
| 3 | **真实场景 ≥5 个**，**覆盖全部待验证功能**，不得遗漏 |
| 4 | **复用优先**——先检索开源，再自己写 |
| 5 | **变更记录到 `AI_COLLAB.md`** |
| 6 | 提交**指名文件**，禁止 `git add -A` / 裸 commit |
| 7 | 子 agent 独立 build 目录、不 commit、共享头文件同一时刻只 1 个 |

---

## 1. 摸底盘结果（2026-11-10 13:50 实测）

### 1.1 测试接线（`tests/` 37 目录 / 457 cpp）

| 状态 | 目录 |
|---|---|
| ✅ **已接线 31 个** | `bench`/`bento`/`bufio`/`cache`/`compress`/`concurrency`/`config`/`container`/`debug`/`encoding`/`error`/`frame`/`hash`/`json`/`logging`/`math`/`metrics`/`net`/`network`/`os`/`p2p`/`path`/`platform`/`rd_net`/`reflect`/`relay`/`replay`/`resilience`/`storage`/`tools`/`windows` |
| ❌ **未接线 6 个** | `app` **12 cpp**、`distributed` **14**、`go_api` **7**、`media` **15**、`rpc` **5**、`tunnel` **2** |

### 1.2 上层接口（`ErrorPtr` 覆盖率）

| 模块 | `ErrorPtr` | 自有码 | `Result<` | 判定 |
|---|---:|---:|---:|---|
| `os` | **0** | 15 | **105** | ⚠️ 用 `Result<>` + 自有码，**未接 `ErrorPtr`** |
| `network` | 1 | 0 | 0 | ⚠️ 几乎裸用 |
| `storage` | 0 | 0 | 29 | ⚠️ 用 `Result<>` |
| `app` | 0 | 0 | 20 | ⚠️ 用 `Result<>` |
| `distributed` | 0 | 0 | 22 | ⚠️ 用 `Result<>` |
| `media` | 0 | 0 | 0 | ❌ **无统一错误类型** |
| `rpc` | 0 | 0 | 0 | ❌ **无** |
| `p2p` | 0 | 0 | 0 | ❌ **无** |
| `relay` | **15** | 0 | 0 | ✅ |
| `tunnel` | **39** | 0 | 0 | ✅ |

### 1.3 能力位（`supports_*`）

**只有 3 处**：`supports_zero_interest` / `supports_one_shot`（`io_backend.hpp`）/ `supports_kernel_probe`（`monitor.hpp`）。
**其余模块（`os`/`storage`/`media`/`rpc`/`p2p`）没有能力位**。

### 1.4 性能文档

**完全没有**——`docs/` 下 0 个 `*perf*` / `*bench*` 文件。

### 1.5 高强度测试

**没有框架**——现有测试是单元/功能级，**无压测 / 随机 / 混乱场景**。

---

## 2. 任务队列

### 任务 1.1 · Linux 遗留测试全检查 + 修

| 子项 | 状态 |
|---|---|
| 1.1.1 **6 个未接线目录接入根 ctest** | ⏳ |
| 1.1.2 **每个目录的用例实际跑一遍**，记录通过/失败 | ⏳ |
| 1.1.3 **失败的修**（真 bug 修代码，环境问题标注） | ⏳ |
| 1.1.4 **全开配置**（`BENTO=ON`+`BENCHMARKS=ON`）全量跑 | ⏳ |

### 任务 1.2 · Windows 性能数据 + 分平台文档

| 子项 | 状态 |
|---|---|
| 1.2.1 **建分平台性能文档骨架**：`docs/perf/README.md` + `linux.md` + `windows.md` | ⏳ |
| 1.2.2 **Linux 基线**：跑现有 benchmark，按「100ms–1s / 5 轮 / CV<5% / 绑核」记录 | ⏳ |
| 1.2.3 **Windows 数据**：**K1 已解除**（MSVC 14.44 + VS2022 可用，构建已通过）。性能数据待测 | 🔄 |
| 1.2.4 **性能文档与 `#44` 等已有数据对齐** | ⏳ |

### 任务 1.3 · 上层接口规范化（Error / 日志 / 能力对齐）

| 子项 | 状态 |
|---|---|
| 1.3.1 **`os` 的 `Result<>`/`OsError` → `ErrorPtr` 桥接**（105 处 `Result<>`） | ⏳ |
| 1.3.2 **`storage`/`app`/`distributed` 的 `Result<>` → `ErrorPtr` 桥接** | ⏳ |
| 1.3.3 **`media`/`rpc`/`p2p` 补统一错误类型** | ⏳ |
| 1.3.4 **能力位补全**：为依赖系统调用的模块加 `supports_*()` | ⏳ |
| 1.3.5 **日志规范化**（统一入口、错误必带上下文） | ⏳ |


### 任务 1.4 · `json` 性能深挖（用户 2026-11-10 直接提问触发）

**问题**：「为什么 Json 还退化了，之前做的 SIMD 优化在哪？」

**已查清（R3）**：
| 位置 | 内容 | 状态 |
|---|---|---|
| `json/parser.hpp:312-317` | **SSE2 SIMD**（`_mm_loadu_si128` 一次 16 字节） | ✅ **在用** |
| `json/scan.cpp:75-182` | **AVX2**（一次 32 字节） | ❌ **死代码**——`#if defined(__AVX2__)` 包住，**CMake 无 `-mavx2`** |
| `json/scan.hpp` | `ScanAvx2` 声明 | ❌ **无任何调用方** |
| `tools/json.hpp:1165` | `ParseJson` = `json::Parser`（SIMD）+ **`Json::detail_from_value`（转树）** | 慢在**转树** |

**根因**：`Json` 是 `std::vector<Json>` + **`std::map<std::string, Json>`**——每节点一次堆分配 + 红黑树；
`Document`（arena + 扁平池）快，但 `ParseJson` **必须转成 `Json`**（API 契约）。

**候选方案**（按性价比排序）：
| # | 方案 | 收益 | 代价 |
|---|---|---|---|
| **4** | **新增 `ParseJsonView`（返回 `Document`，不转 `Json`）** | **跳过转树，可能 2-3×** | **小**（新增 API，不改现有） |
| **1** | 给 `ScanAvx2` 开 `-mavx2` + 接进 `Parser` | 可能 -20~30% | 中（改 `Parser` 用 `ScanResult`） |
| **2** | **`object_t` 从 `std::map` 换 `flat_map`** | **红黑树是大头**，可能 -30% | 中（改 `Json` 定义） |
| **3** | `array_t`/`object_t` 换 arena 分配（`#44` 的 `B-min`） | 可能 -40% | 大 |

**本轮先做方案 4**（低风险、收益最确定）。

### 任务 2.1 · 文档全量对齐 + 代码纠错

| 子项 | 状态 |
|---|---|
| 2.1.1 **逐模块核对**：文档说「已修」的，代码**实际是否改了** | ⏳ |
| 2.1.2 **代码逻辑纠错**（文档指出的问题，代码是否真修） | ⏳ |
| 2.1.3 **文档修正**（代码已改但文档没更的） | ⏳ |

### 任务 2.2 · 高强度测试（**≥5 场景 + 高数据量**）

| # | 场景 | 数据量 | 状态 |
|---|---|---|---|
| 1 | **高强度数据压测**（吞吐/延迟 P50/P95/P99） | 待定 | ⏳ |
| 2 | **高强度随机数据压测**（fuzz/属性测试，≥100 万） | ≥100 万 | ⏳ |
| 3 | **多场景混乱压测**（短连接风暴 + 慢连接 + OOM 同时发生） | 待定 | ⏳ |
| 4 | **GMP 真实场景**（1 秒大量短连接 + 断不掉的半包连接 + 内存不足） | 待定 | ⏳ |
| 5 | **bufio 真实场景**（高并发读写 + 部分写 + 刷盘失败） | 待定 | ⏳ |
| 6 | （备选）**跨模块联合**（network + storage + concurrency） | 待定 | ⏳ |

### 任务 2.3 · 全模块验收（**不能漏任何一个**）

| 子项 | 状态 |
|---|---|
| 2.3.1 **60 模块 / 452 文件逐个核对**：文档判定 vs 代码实际 | ⏳ |
| 2.3.2 **产出验收矩阵**（模块 × 文档判定 × 代码状态 × 测试覆盖 × 结论） | ⏳ |
| 2.3.3 **漏掉的补**（没有测试的模块补测试，没有文档的补文档） | ⏳ |

---

## 3. 卡点

| # | 卡点 | 影响 | 处理 |
|---|---|---|---|
| **K1** ✅ | ~~Windows 真机（无 MSVC 运行环境）~~ **已于 2026-11-10 证伪** | MSVC 一直在 `C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools`，此前只做 MinGW `-fsyntax-only` 从未真机构建 | **已解除**：真机构建 0 错误通过，`ctest` 178 用例（135 通过 / 43 失败），见 `WINDOWS-BRANCH-AUDIT.md` 附录 C |
| **K2** | `/tmp/refsrc/` 已丢失 | 「开源库对比」无法就地复核 | 按 `12-reference-projects.md 附录 A` 重下 |
| **K3** | `#42`/`#43` 上游 API 限制 | `io.cpp` token / `SSL_set_fd(int)` | 不修，记录 |
| **K4** | 55 个 build 目录占磁盘 | 可能影响构建 | 清理到 3-5 个 |

---

## 4. 轮次记录

| 轮 | 时间 | 内容 | commit |
|---|---|---|---|
| **R0** | 11-10 13:50 | 建定时任务 + 摸底盘 + 写本计划 | 待提交 |
| **R1** | 11-10 13:50 | 验收矩阵骨架（60 模块 × 文档判定 × 测试覆盖）+ 3 个 agent 并行（1.1 接线 / 1.2 性能 / 1.3 os 桥接） | 待提交 |
| **R2** | 11-10 14:20 | 接线完成 **239 → 267**（`255f34b`）；分平台性能文档 **936 行**（`f643b78`）；`os` 桥接 **1090 行**（`5f1c70c`）；`json` 1 MB 对标（`5841b07`） | 已提交 |
| **R3** | 11-10 14:25 | **`json` SIMD 真相查清**：`json/parser.hpp` 有 SSE2 在用；`json/scan.cpp` 的 AVX2 **是死代码**（无 `-mavx2`、无调用方）；`ParseJson` = Parser(SIMD) + **转 `Json` 树**（慢在这步） | 待提交 |

### 轮次记录 · 2026-11-10 18:00（Windows 真机构建打通）

- **K1 解除**：本机一直有 MSVC（`...2\BuildTools\VC\Tools\MSVC.44.35207`），
  此前所有「跨平台」只在 MinGW `-fsyntax-only` 层面验证过，从未真机构建。
- **构建**：`cmake -G "Visual Studio 17 2022" -A x64` + `--build --config Release`
  → **0 编译错误 / 0 链接错误**（`660f3b1`）。
- **ctest 首跑**：178 用例 / 109 通过（`660f3b1`）。
- **首个真 bug**：`FiberTrampoline` 读 `EntryContext::initial`（恒空）而非
  `thread_local g_payload`，导致所有协程路径 NULL 解引用 → **69 → 43 失败**
  （135 通过，76%，`644438f`）。
- **下一步**：剩余 43 = 16 个 `0xc0000409`（`/GS` 栈保护，疑 fiber 栈尺寸/
  `CreateFiber` 保留提交不匹配）+ 1 SEGFAULT + 26 个普通 `Failed`。

## 5. 暂停状态（2026-11-10 18:35，用户要求「先停止任务」）

**定时任务已暂停**（`schedule-73c82977` 状态 `paused`），不再自动推进。
恢复时把它 `active: true` 即可，本节的「下一步待办」就是恢复点。

### 当前基线（可复跑）

| 项 | 值 |
|---|---|
| HEAD | `3c3c117` |
| Windows 构建 | **通过**，0 编译错误 / 0 链接错误 |
| Windows ctest | 178 用例 / **135 通过 / 43 失败**（含 1 个 flaky：`go2cpp_primitives_cancel`） |
| Linux 基线 | `ctest -j1` 268 用例 / 0–2 失败 / 3 skipped |

复跑命令（Windows）：
```
python E:\CodexWorkspace\Go2Cpp\.dsh_tmp\win_f2.py
```
它做三件事：`robocopy /IS` 同步真树 → `cmake` VS2022 构建 → `ctest -C Release -j4`。

### 已确认的事实

1. 本机**一直有** MSVC 14.44 + VS2022 Generator —— 此前所有「跨平台」只在 MinGW
   `-fsyntax-only` 层面验证过，从未真机构建。K1 卡点（「无 MSVC 运行环境」）已作废。
2. 首个真 bug 已修：`FiberTrampoline` 读 `EntryContext::initial`（恒空）而非
   `thread_local g_payload`，导致所有协程路径 NULL 解引用 → 修后 **69 → 43 失败**。
3. `Exit code 0xC0000409` **不是崩溃**：MSVC 的 `abort()` 退出码就是它，而测试框架的
   `REQUIRE` 失败即 `abort()`。所以那 16 个是「有 REQUIRE 断言失败」。
4. 至少 `go2cpp_hash_test` 的失败根因是**环境**：同一路径、同一用户，Python 能写
   `%TEMP%`，而该 exe 用 `ofstream` 和 `fopen` **都**报 `EACCES`。路径本身合法
   （Python 用完全同名路径写成功）。疑为 Defender/ACL 拦截。

### 下一步待办（按优先级，恢复后从这里继续）

| # | 任务 | 判据 |
|---|---|---|
| 1 | 写一个**最小独立 exe**（几行 `fopen`）试写 `%TEMP%` | 它也 EACCES → 环境限制，把这批从「跨平台 bug」剔除，改到 `E:\` 下临时目录重跑；它成功 → 才是该 exe 特有 |
| 2 | 逐个看 16 个 `0xC0000409` 用例的**输出末行**（`REQUIRE failed: ...`） | 每个都要给「哪条断言 + 为什么」，不允许笼统归类 |
| 3 | 26 个 `Failed` 里的明确项：`go2cpp_platform_test`（`TempDir` 创建失败）、`go2cpp_json_test_number_contract`（Decimal 解析）、`go2cpp_io_backend_demo`（输出正常但退出码非零） | 各自定位到具体断言 |
| 4 | `go2cpp_sync_full` 的**真 SEGFAULT**（唯一一个） | 单跑拿崩溃点 |
| 5 | 旧实现删除（`tools/json.hpp`、`tools/error.hpp`、49 个死头文件、9 个死 .cpp） | `grep` = 0 |

### 未验证 / 不得声称的

- **Windows 侧性能数据**：一个都没有，仍为空白。
- **43 个失败的性质**：只有 `hash_test` 那条确认是环境，其余未逐个确认，
  不能笼统说「都是环境问题」，也不能说「都是跨平台 bug」。
- **Linux 侧回归**：本轮改动（`context_backend_win32.cpp` 只在 Windows 编译；
  `test_hash_scenarios.cpp` 改了 `TempFile::Write`）**未跑 Linux 全量回归**，
  恢复后应补一次 `ctest -j1` 确认 268 用例基线不变。
