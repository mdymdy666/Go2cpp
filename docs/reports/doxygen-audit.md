# Doxygen 无警告 / 公开 API 注释完整性 — 易用性验收 E-2（文档）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

| 项 | 值 |
|---|---|
| 仓库（真树） | `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本） |
| 检查基线 HEAD | `245c6b5`（`feat(webrtc): G7+G9 RTCP 复合包 + SRTCP + NACK 与 RTCP + RTT 调度`） |
| 落盘时 HEAD | `aba1257`（并行 agent 提交验收报告）；`git diff --name-only 245c6b5..aba1257 -- include/` **为空**，公开头文件未变化，本报告结论对当前 HEAD 仍成立 |
| 检查日期 | 2026-11-13 |
| 检查范围 | `include/go2cpp/**` 下 **428 个公开头文件**（排除 `**/detail/**`、`**/internal/**`；`*.hpp` + `*.h`） |
| 工具链 | doxygen 1.9.8、clang/clang++ 18.1.3、g++ 可用 |
| 仓库内 Doxyfile | **无**（`find . -name 'Doxyfile*' -not -path './.git/*'` 输出为空） |
| 验收判定 | **不通过**：Doxygen 默认配置即有 **3818 条警告**；公开函数 `@brief` 覆盖率 **67.6%**，`@param` 齐全率 **21.1%**，`@return` 覆盖率 **16.4%** |

## 1. 环境探测

```bash
$ which doxygen clang clang++ g++
/usr/bin/doxygen
/usr/bin/clang
/usr/bin/clang++
/usr/bin/g++

$ doxygen --version
1.9.8

$ clang --version | head -1
Ubuntu clang version 18.1.3 (1ubuntu1)
```

- `doxygen` 可用（主检查手段）；
- `clang -Wdocumentation` 可用（交叉验证手段）；
- 项目**没有** Doxyfile，按任务要求当场生成最小配置，**配置、输出、日志全部放 `/tmp/doxy-audit/`，仓库内零新增文件**（本报告除外）。

## 2. 检查方式与警告数（总表）

| 检查方式 | 配置 / 命令 | 警告数 | 缺注释的 API 样例（10 个，详见 §4） | 结论 |
|---|---|---|---|---|
| **doxygen 1.9.8 默认** | `WARN_IF_UNDOCUMENTED=YES`、`WARN_NO_PARAMDOC=NO`、`EXTRACT_ALL=NO`、`GENERATE_HTML=YES`；`doxygen Doxyfile2` | **3818** | `StreamTable::Find`、`LinkServer::OnPeerConnected`、`TypeCaster::Cast`、`DoneSignal::wait_for`、`Fiber::resume_result`、`FastSpscChannel::Capacity`、`StatsRecorder::RecordHit`、`DebugScheduler::Dump`、`ReloadAttempt::MarkSuccess`、`ReplayWindow::Reset` | **不通过** |
| **doxygen 严格模式** | 上述配置 + `WARN_NO_PARAMDOC=YES`；`doxygen Doxyfile3` | **10997** | 同上（另暴露 4353 处缺 `@return`、2943 处缺 `@param`） | **不通过** |
| **clang 18.1.3 交叉验证** | `clang++ -std=c++20 -fsyntax-only -Wdocumentation -Iinclude <每个公开头文件>` | **1191**（202/428 文件有警告） | 801 处重复 `@brief`、210 处 `@param` 名不存在、89 处 `@return` 误用（void 函数 53 + 构造函数 36） | **不通过** |
| **doxygen XML 静态核对** | `GENERATE_XML=YES`，解析 2041 个 XML 文件（compound 定义）计算覆盖率 | —（无警告概念，给出比例） | 见 §3、§4 | **不通过** |

> 警告数均为实测计数，未做任何估算；原始日志：`/tmp/doxy-audit/warn2.txt`（4053 行，3818 条 warning）、`/tmp/doxy-audit/warn3.txt`（11232 行，10997 条 warning）、`/tmp/doxy-audit/clang.json`。

### 2.1 方法论注意（影响数字可信度）

**doxygen 在没有任何 `GENERATE_*` 输出格式时会提前结束解析。** 首次运行（未启用 HTML/XML）只得到 3621 行警告；启用 `GENERATE_HTML=YES` 完整解析后为 3818 条。本报告的权威数字取自**启用输出格式后的完整运行**，避免少报。

所用最小 Doxyfile（`/tmp/doxy-audit/Doxyfile2`，与仓库无关）：

```ini
PROJECT_NAME           = go2cpp
OUTPUT_DIRECTORY       = /tmp/doxy-audit/out2
INPUT                  = /UserData/CodexWorkSpace/Go2cpp/include/go2cpp
RECURSIVE              = YES
FILE_PATTERNS          = *.hpp *.h
EXCLUDE_PATTERNS       = */detail/* */internal/*
WARN_LOGFILE           = /tmp/doxy-audit/warn2.txt
GENERATE_HTML          = YES
GENERATE_LATEX         = NO
EXTRACT_ALL            = NO
EXTRACT_PRIVATE        = NO
WARN_IF_UNDOCUMENTED   = YES
WARN_NO_PARAMDOC       = NO
```

### 2.2 默认配置警告构成（3818 条）

| 类别 | 条数 | 说明 |
|---|---|---|
| `Member ... is not documented` | 3518 | 函数/变量/typedef/enum 等成员完全无注释 |
| `The following parameter(s) ... are not documented` | 117 | 有文档块但缺部分 `@param`（默认配置下即会报） |
| `Compound ... is not documented` | 78 | 类/结构体/命名空间完全无注释（含嵌套 `Config`/`Stats` 等） |
| HTML 标签结构错误 | 24 | `found </tt> tag without matching <tt>`、`</strong>` 嵌套层级错 |
| `\ref` 链接无法解析 | 19 | `explicit link request to '...' could not be resolved` |
| 未知命令 | 11 | `Found unknown command '\t'`/`'\r'`（`json/parser.hpp` 等） |
| 其它文档错误 | 49 | `@param` 名不存在、`@return` 用在 void 函数、`end of comment block while expecting command` 等 |
| `\file` 参数歧义 | 2 | `core/timer.hpp`、`scheduler/scheduler.hpp` 与同名文件冲突 |

### 2.3 严格模式警告构成（10997 条）

| 类别 | 条数 | 相对默认新增 |
|---|---|---|
| `return type of member ... is not documented` | 4353 | +4353（全部新增：缺 `@return`） |
| `Member ... is not documented` | 3518 | 0 |
| `parameters of member ... are not documented` / `The following parameter ...` | 2943 | +2826（缺整个 `@param` 列表） |
| `Compound ... is not documented` | 78 | 0 |
| 其它（HTML/链接/命令/`\file`/`@param` 名错） | 105 | 0 |
| **合计** | **10997** | **+7179** |

### 2.4 前 10 条警告原文（默认配置）

```text
include/go2cpp/concurrency/core/timer.hpp:2: warning: the name 'core/timer.hpp' supplied as the argument in the \file statement matches the following input files:
include/go2cpp/concurrency/scheduler/scheduler.hpp:2: warning: the name 'scheduler/scheduler.hpp' supplied as the argument in the \file statement matches the following input files:
include/go2cpp/concurrency/context.hpp:376: warning: Compound go2cpp::ContextRollback is not documented.
include/go2cpp/concurrency/context.hpp:401: warning: Compound go2cpp::ContextRollback::Savepoint is not documented.
include/go2cpp/json/kstd/k_inline_vector.hpp:83: warning: Compound go2cpp::KInlineVector is not documented.
include/go2cpp/tools/k_inline_vector.hpp:84: warning: Compound go2cpp::KInlineVector is not documented.
include/go2cpp/bento/net/bandwidth.hpp:45: warning: Compound go2cpp::bento::BandwidthEstimator::Config is not documented.
include/go2cpp/bento/net/channel.hpp:91: warning: Compound go2cpp::bento::RttEstimator::Config is not documented.
include/go2cpp/bento/net/channel.hpp:165: warning: Compound go2cpp::bento::StreamReassembler::Config is not documented.
include/go2cpp/bento/net/channel.hpp:178: warning: Compound go2cpp::bento::StreamReassembler::Stats is not documented.
```

## 3. 公开 API 注释覆盖率

**口径**：doxygen XML（`GENERATE_XML=YES`）解析后按 `location@file` 过滤 `detail/internal`、按 `memberdef@prot=public` 统计；「有注释」= `briefdescription` 非空（`@brief` 或文档块首段摘要），「任一文档」= brief 或 detailed 非空。**该口径偏宽松**（把「无 `@brief` 关键字但有首段摘要」也算通过），因此严格按显式 `@brief` 统计时覆盖率只会**更低**。

| 指标 | 有注释 / 总数 | 覆盖率 | 说明 |
|---|---|---|---|
| 公开函数 `@brief` | 6041 / 8943 | **67.6%** | 含构造/析构/运算符/`=delete`/`=default` |
| 公开函数「任一文档」 | 6112 / 8943 | 68.3% | 2831 个函数**没有任何注释** |
| **业务函数**（排除构造、析构、`=delete`、`=default`、`operator=`）`@brief` | 5755 / 7324 | **78.6%** | |
| 业务函数「任一文档」 | 5780 / 7324 | 78.9% | **1544 个业务函数完全无注释** |
| 公开类/结构体 `@brief` | 1195 / 1336 | **89.4%** | |
| 公开类/结构体「任一文档」 | 1217 / 1336 | 91.1% | |
| `@param` 齐全（全体有参函数） | 902 / 4265 | **21.1%** | 3363 个有参函数缺至少一个 `@param` |
| `@param` 齐全（业务函数） | 774 / 3798 | 20.4% | |
| `@return` 有文档（需返回值的函数） | 1026 / 6239 | **16.4%** | 5213 个非 void 函数无 `@return` |

### 3.1 抽样 30 个公开 API（有 `@brief` 的业务函数，固定随机种子 `20261113`）

| 检查项 | 结果 |
|---|---|
| 样本数 | 30（其中 **18 个有参数**、12 个无参数） |
| 有参样本 `@param` 齐全 | **2 / 18 = 11.1%**（16 个缺至少一个参数文档） |
| 需要 `@return` 的样本 | 24 个 |
| 其中写了 `@return` | **5 / 24 = 20.8%** |
| 参数与返回均齐全 | **3 / 30 = 10.0%** |

缺 `@param` 的 16 个样本（真实 API）：

```text
container/list.hpp:353            MoveBefore(T *e, T *mark)                                缺 e, mark
bento/net/omni_server.hpp:540     AsSse(std::string_view path, Handler handler)            缺 path, handler
network/http2/hpack.hpp:183       Get(std::size_t relative_index)                          缺 relative_index
concurrency/fast_channel.hpp:269  TryRecv(T *out)                                          缺 out
bento/net/file_transfer.hpp:392   MakeAck(std::uint32_t reason)                            缺 reason
bento/net/crypto.hpp:158          SecurityErrorMessage(OpenStatus error)                   缺 error
bento/net/session_control.hpp:261 Grant(PeerId peer_id, ControlMode mode, ...)             缺 peer_id, mode
logging/log.hpp:85                ParseLevel(std::string_view text, Level *level)          缺 text, level
media/jitter_buffer.hpp:516       SetTargetDelay(std::int64_t delay_ns)                    缺 delay_ns
app/frame.hpp:289                 Append(const void *data, std::size_t size)               缺 data, size
media/audio.hpp:1057              Run(std::size_t frames)                                  缺 frames
reflect/json.hpp:134              WriteJsonValue(const T &value, Buffer *out)              缺 value, out
encoding/binary.hpp:165           Int16(const std::uint8_t *src, ByteOrder order)          缺 src, order
tools/strings.hpp:392             LastIndex(std::string_view text, std::string_view substr) 缺 text, substr
relay/splice_pipe.hpp:122         Run(ErrorPtr *err)                                       缺 err
hash/sha1.hpp:104                 Sum(std::uint8_t *out)                                   缺 out
```

### 3.2 目录维度（业务函数，`@brief` / `@param`）

| 模块 | 业务函数数 | `@brief` 覆盖率 | `@param` 齐全率 |
|---|---|---|---|
| `network` | 592 | **49.2%** | 12.2% |
| `concurrency` | 582 | **45.9%** | 16.7% |
| `os` | 499 | 65.1% | 9.3% |
| `storage` | 268 | 56.7% | **3.5%** |
| `rd_net` | 95 | 58.9% | **0.0%** |
| `cache` | 129 | 69.0% | 13.3% |
| `debug` | 310 | 72.6% | 8.5% |
| `bento` | 1083 | 87.4% | 19.6% |
| `media` | 614 | 88.9% | 30.2% |
| `tools` | 346 | 84.7% | **4.9%** |
| `math` | 79 | 92.4% | **1.9%** |
| `json` | 189 | 88.9% | 70.8% |
| `rpc` | 101 | 100.0% | 72.0% |
| `platform` | 62 | 100.0% | 80.4% |

> 完整 35 个目录的数据见 `/tmp/doxy-audit/stats2.json` 的 `by_dir` 字段。

## 4. 缺注释的 API 样例（10 个，均为「完全没有任何注释」的公开业务函数）

| # | 位置（`include/go2cpp/`） | API | 现象 |
|---|---|---|---|
| 1 | `app/stream_table.hpp:294` | `StreamTable::Find(std::uint32_t id) const noexcept` | 流表查找公开接口，无 brief、无说明 |
| 2 | `bento/net/link_server.hpp:290` | `LinkServer::OnPeerConnected(ConnectHandler handler)` | 公开事件注册接口，无注释 |
| 3 | `bento/reflect/reflect.hpp:59` | `TypeCaster::Cast(const From &from, To &to)` | 反射类型转换核心，无注释 |
| 4 | `concurrency/context.hpp:109` | `DoneSignal::wait_for(ContextDuration timeout) const` | 取消信号等待，无注释（所在类 `DoneSignal` 也无文档） |
| 5 | `concurrency/fiber.hpp:370` | `Fiber::resume_result() noexcept` | 协程恢复结果，无注释（所在类 `Fiber` 也无文档） |
| 6 | `concurrency/fast_channel.hpp:258` | `FastSpscChannel::Capacity() noexcept` | 无锁通道容量，无注释 |
| 7 | `cache/cache.hpp:105` | `StatsRecorder::RecordHit() noexcept` | 缓存统计入口，无注释 |
| 8 | `debug/debug_scheduler.hpp:201` | `DebugScheduler::Dump(const DumpOptions &options={}) const` | 调度器诊断转储，无注释 |
| 9 | `config/so_reloader.hpp:259` | `SoReloader::ReloadAttempt::MarkSuccess() noexcept` | 热更新状态机迁移点，无注释 |
| 10 | `bento/net/crypto.hpp:248` | `ReplayWindow::Reset() noexcept` | 安全相关：重放窗口重置，无注释 |

补充（公开**类**完全无文档，doxygen 报 `Compound ... is not documented`）：

```text
go2cpp::Context                    go2cpp::DoneSignal            go2cpp::Fiber
go2cpp::ContextKey                 go2cpp::ContextRollback        go2cpp::FiberLocalCache
go2cpp::ContextRollback::Savepoint go2cpp::DoneSignal::BorrowTag  go2cpp::FutureWaitBackend
```

## 5. 主要缺口类别

1. **并发/网络/OS/存储模块整体欠注释**：`network` 49.2%、`concurrency` 45.9%、`storage` 56.7%、`rd_net` 58.9%（业务函数 `@brief` 覆盖率），显著低于 `rpc`/`encoding`/`platform`（100%）。
2. **参数文档系统性缺失**：全库 `@param` 齐全率 21.1%；`rd_net` 0.0%、`math` 1.9%、`storage` 3.5%、`tools` 4.9%、`os` 9.3%。抽样 30 个「有 `@brief`」的 API 中 18 个有参数，其中 **16 个缺 `@param`**，说明「只写一句 brief、不写参数语义」是普遍模式。
3. **返回值文档几乎缺失**：6239 个需要 `@return` 的函数中仅 16.4% 有；严格模式一次新增 4353 条 `return type of member ... is not documented`。
4. **构造/析构/特殊成员无注释**：3518 条 `Member ... is not documented` 中大量是 `~X()`、`X(const X&)=delete`、`operator=` 等（doxygen 仍按成员逐个报）。
5. **文档结构错误（非「没写」而是「写错」）**：clang 交叉验证 1191 条中 801 条 `duplicated command '@brief'`、210 条 `parameter 'X' not found in the function declaration`、89 条 `@return` 用在 void 函数/构造函数、16 条命令缺参数；doxygen 侧另有 24 条 HTML 标签不闭合、19 条失效 `\ref`、11 条未知命令、2 条 `\file` 歧义。这类问题会让 Doxygen 渲染结果出错或链接失效。
6. **`\file` 注释重名**：`concurrency/core/timer.hpp` 与 `core/timer.hpp`、`concurrency/scheduler/scheduler.hpp` 与 `scheduler/scheduler.hpp` 的 `\file` 参数只写了后缀，doxygen 无法唯一匹配。

## 6. 结论

**不通过。**

- 「Doxygen 无警告」不成立：默认配置 **3818 条警告**，严格配置 **10997 条**，clang `-Wdocumentation` **1191 条**（202/428 个公开头文件命中）。
- 「公开 API 注释完整」不成立：公开函数 `@brief` 覆盖 **67.6%**（业务函数 78.6%），公开类 **89.4%**，`@param` 齐全 **21.1%**，`@return` **16.4%**；抽样 30 个有 `@brief` 的 API（18 个有参数）中仅 **2 个**参数齐全（11.1%）、**3 个**参数与返回值均齐全（10.0%），需要返回值文档的 24 个中仅 5 个写了 `@return`（20.8%）。
- 缺口集中在 `network`/`concurrency`/`os`/`storage`/`rd_net`，且「极少写参数与返回值语义」是全局性问题，不只是个别文件遗漏。
- 另有 801 处重复 `@brief`、210 处参数名不匹配等**文档结构错误**，属于「写了但写错」，同样会产生 Doxygen 警告并影响生成文档的可用性。

**建议（不改变本验收结论）**：若要达到「Doxygen 无警告」，至少需要：补齐 `network`/`concurrency`/`os`/`storage` 四个模块的函数级 `@brief`；为所有有参公开函数补 `@param`（含单位/方向/可空性）；为 6239 个非 void 函数补 `@return`；统一 `\file` 参数为完整相对路径；修复重复 `@brief` 与标签闭合；对 `=delete`/`=default`/析构函数可用 `EXCLUDE_SYMBOLS` 或 `\cond` 显式排除，避免无意义警告。

## 7. 局限与未覆盖项（如实说明）

- 仅检查任务指定的 `include/go2cpp/` 公开头文件；未检查 `src/` 实现文件、`tests/`、示例与 README 的注释质量。
- clang 交叉验证中 **16 / 428** 个头文件因缺少平台宏/依赖无法独立编译（412 个成功），这 16 个文件的 `-Wdocumentation` 结果未计入 1191；其 doxygen 结果仍计入 3818/10997。
- 覆盖率口径为 doxygen `briefdescription` 非空，**包含「无 `@brief` 关键字但有首段文字摘要」**的情况；因此若严格要求显式 `@brief`，数字只会更低，不会更高。
- doxygen 的 `Compound ... is not documented` 警告数（78）与 XML 统计「类无 brief」（1336−1195=141）口径不同：后者包含「有 detailed 但无 brief」的类及嵌套类型；报告以 doxygen 实际警告数为准，XML 数字仅作覆盖率参考。
- 未人工浏览 2041 个生成的 HTML 页面做渲染检查；「文档可用性」结论仅基于警告数、结构与覆盖率，不含视觉验收。
- 固定随机种子 `20261113` 的 30 个样本可复现；样本量有限，个别比例（如 2/18）有抽样误差，故同时给出全量统计（§3 表）作为主证据。

## 附录 A：复现命令

```bash
cd /UserData/CodexWorkSpace/Go2cpp

# 1) 环境
which doxygen clang clang++ g++ && doxygen --version && clang --version | head -1

# 2) 仓库内无 Doxyfile（输出应为空）
find . -name 'Doxyfile*' -not -path './.git/*'

# 3) 最小 Doxyfile 在 /tmp/doxy-audit/Doxyfile2（内容见 §2.1），运行：
mkdir -p /tmp/doxy-audit/out2
cd /tmp/doxy-audit && doxygen Doxyfile2 2>&1 | grep -i 'warning' | tee /tmp/doxy_warn.txt
grep -c 'warning:' /tmp/doxy-audit/warn2.txt          # → 3818

# 4) 严格模式（WARN_NO_PARAMDOC=YES）
cd /tmp/doxy-audit && doxygen Doxyfile3 2>&1 | tail -3
grep -c 'warning:' /tmp/doxy-audit/warn3.txt          # → 10997

# 5) clang 交叉验证（脚本批量跑 428 个公开头文件）
python3 /tmp/doxy-audit/clang_audit.py                # → doc_warnings 1191

# 6) 覆盖率（doxygen XML）
cd /tmp/doxy-audit && doxygen Doxyfile4 && python3 analyze2.py
```

> 所有中间产物（`Doxyfile*`、`warn*.txt`、`xmlout/`、`stats*.json`、分析脚本）均在 `/tmp/doxy-audit/`，未写入仓库；本报告是唯一写入 `docs/reports/` 的文件。
