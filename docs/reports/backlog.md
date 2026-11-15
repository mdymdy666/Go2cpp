# 可执行 backlog 汇总（P2/P3 与待核项）

> 真树：`/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）。
> 任务给定基线：HEAD `6337f71`；**实际核对时 HEAD `1c71ae1`**（仅 1 个 docs-only 提交：L86 记录
> 第十六轮 120/121、清空 checkpoint §13 前 2 项）。本报告行号以 `1c71ae1` 为准；10-progress
> 只在末尾追加，前文行号未变。
> 性质：**只读汇总**，未改代码、未构建、未跑测试、未 commit；本次唯一写入文件为本报告。
> 来源目录：`docs/longrun/`（10-progress.md、90-checkpoint.md）、`docs/`（30-module-matrix.md）、
> `docs/reports/`（doxygen-audit.md、api-coverage.md、doc-staleness.md）。表内来源列均写「文件:行」。

## 0. 汇总

| 分组 | 条数 | 说明 |
|---|---:|---|
| P1（必须修） | 2 | 最新台账明确「未修」且影响正确性 |
| P2（应修） | 17 | 各模块 A4「转 backlog」、API 覆盖率最低项、未接线功能 |
| P3（可选） | 10 | 文档债、Doxygen 口径外、性能基线重测 |
| 待核项（缺证据，不是缺陷） | 27 | E-4 的 15 个待核格 + 12 条证据/口径缺口 |
| **合计** | **56** | E-4 的 22 个代码模块全覆盖；另含 API 观察名单的 config/reflect、待核的 mcp/replay-service 与文档域 |

**已闭环、不再列入**（避免重复计数）：E-3 的 13 条「必须改」已由 `ec5472c` 全部处理（`10-progress.md:1708-1710`）；
logging P1-1 已修（`7989199`，`:946`）；kv P1-2/P1-3 已修（`15b2c90`/`b429843`，`:971-975`）；
media P2-2（G4 接线）/P2-4（WSAStartup 错误码）已修（`:1394-1396`）；ctest 统计已实测统一为 364/87/40（`:1709-1710`）；
§13 前 2 项（第十六轮 Windows、E-4 矩阵提交）已清空（`90-checkpoint.md:311-315`）。


> **更新（2026-11-15）**：P2-04 已 closed（独立审查报告 `docs/reports/p2-04-review.md`）。
> P2 第 1/2 批（`dda27d7`/`e6cf397`）与 P2-11（`e07398f`）已修，逐条状态在 F7 统一回写本表。

---

## 1. P1（必须修）

排序：影响面 × 严重度。

| ID | 模块 | 优先级 | 一句话描述 | 来源 | 建议动作 | 预估工作量 |
|---|---|---|---|---|---|---|
| P1-01 | tunnel | P1 | 握手错误分支不可达：token 错时 fatal 判定缺失，客户端无限重连；上次修复补 fatal 后稳定 core dump（2/2）已回滚 | `90-checkpoint.md:177`、`90-checkpoint.md:75`、`10-progress.md:790`、`10-progress.md:809-811` | 先 gdb/ASan 定位 `Emit` 首次执行路径与 `hello_ack` 状态，再补 fatal 判定；以 Linux `5,500,413 checks / 0` 为不回退基线 | M |
| P1-02 | bento | P1 | Karn 反向：TLP 未置 `ever_retransmitted`，`Acknowledge` 仍用 `first_send_ms` 采样，PTO/2 污染 srtt | `90-checkpoint.md:73`、`90-checkpoint.md:182` | TLP 路径同步置位重传标记；Acknowledge 改用实际发送时间戳；补「TLP 后 RTT 不被污染」回归用例 | M |

> 口径提示：`90-checkpoint.md:189` 称「A4 全部收敛（16/16）、剩余不再是 P1 阻塞」，但同文 `:177`/`:182`
> 明确 tunnel P1-1、bento Karn 反向「记 backlog」；`30-module-matrix.md:149-150` 已记录该口径矛盾。
> 本表按逐条事实列 P1。

---

## 2. P2（应修）

排序：模块重要性 × 工作量（同模块内先小后大）。

| ID | 模块 | 优先级 | 一句话描述 | 来源 | 建议动作 | 预估工作量 |
|---|---|---|---|---|---|---|
| P2-01 | media | P2 | `UdpRtpTransport` 已接 G7+G13，但未接 pipeline/audio，媒体链路未闭环 | `90-checkpoint.md:314`、`10-progress.md:1839` | 把 `OnFrame` 输出接到 pipeline/audio；补一条 RTP 进、音频帧出的端到端用例 | M |
| P2-02 | media | P2 | SRTP `Clear` 用 `std::fill`（析构可被 DSE 消除）；`Protect` 不校验参数 seq 与头内 seq（注释称会认证失败，实为认证通过+解密垃圾） | `10-progress.md:1400-1402` | 改用 volatile wipe（仿 `dtls_srtp.cpp:55-63`）；`Protect` 校验 seq 一致并补负例 | S |
| P2-03 | media | P2 | 安全/加载面 4 条：fingerprint 非空即跳过校验、`LoadLibraryA` 裸名、扩展符号静默降级、G6 与 signaling 指纹格式不一致 | `10-progress.md:1403-1404`、`10-progress.md:1252-1253` | fingerprint 非空必须校验；DLL 用绝对路径/白名单；符号缺失报错；统一指纹格式（恰好 103 字符） | M |
| P2-04 | p2p | P2 | **✅ closed（2026-11-15）**：8 条旧 + 3 条新逐条判定——9 条已修（`dda27d7`/`2465baf`/`fe7b91e`），选路不约束改记「设计选择」，Request/RecvFrom 调度点已在 Recv 线程；审查中抓到 STUN 来源校验回归（Symmetric 误判，3/3）并修服务器（`75dd351`） | `docs/reports/p2-04-review.md` | — | 已闭环 |
| P2-05 | rpc | P2 | **🟡 部分闭环（2026-11-15）**：Wait 超时误报已修（两条等待路径判超时前复查 `state->done`，rpc protocol 142/stream 1457/rpc 121 全绿）；时序用例与变异**未做**（竞态窗口不可确定性构造，需注入假 Transport）；重复 call_id 无代码证据、trace 版本/args 映射未动 | `docs/reports/p2-05-rpc.md` | 下一轮补假 Transport 时序用例 | 1 轮 |
| P2-06 | tunnel | P2 | 7 条 P2：Host 模式 502 缺口、接收线程同步 Send、重复 stream id、raw 未 TrackInflight、raw 无空闲超时、Host 路由 0 覆盖 | `10-progress.md:790` | 先修 Host 模式 502 与 raw 空闲超时（用户可见/资源泄漏），其余按条补测试 | L |
| P2-07 | concurrency | P2 | **✅ closed（2026-11-15）**：Channel 无观察者期间变化漏看已修（`m_change_pending` 补推 + 用例 + 变异绿-红-绿）；`notify_all` TLS vector OOM 明确不修（OOM 不可恢复 + 热路径 try/catch 代价，记 P3）| `docs/reports/p2-07-close.md` | — | 已闭环 |
| P2-08 | distributed | P2 | **🟡 部分闭环（2026-11-15）**：⑤ owner 进程唯一化已修（instance+pid+nonce，新增 `Registration::owner()` + 同 instance 两注册用例 + 变异红）；④ 回滚失败留半条 WAL **已修**（m_wal_broken + /dev/full 注入 + 变异）；⑥ 注册路径落盘失败回滚**已修**（/proc 注入 + 变异）；**剩** lease_session 单次 Renew 失败即 MarkLost（下一轮）；①大端 P3、②注释 P3、③根因已由 `bf1881b` 修 | `docs/reports/p2-08-distributed.md` | 下一轮做 ④/⑥ | 2 轮 |
| P2-09 | debug | P2 | **🟡 部分闭环（2026-11-15）**：Windows rename 覆盖语义已修（`MoveFileExA`）+ `test_debug_cli` 纳入 Windows + `test_main` 解绑，Linux/Windows 双平台 `debug_cli` 全绿、变异 Windows 分支→rc=1 红；**EventRing 竞态与其余 6 条未做**（需 shared ownership 重构） | `docs/reports/p2-09-debug.md` | 下一轮处理 EventRing | 1 轮 |
| P2-10 | tools | P2 | 4 条 P2：precision int 累加 UB、`FormatFloat` 固定 char[512]、`1<<(size-1)` 移位 UB、`FromUnix` 注释错误 | `10-progress.md:1326-1327` | 两处 UB 先修并补 UBSan 用例；FormatFloat 改动态缓冲；注释同步 | S |
| P2-11 | app | P2 | 10 条 P2 全仍存在 + 新 2 条：`FailConnection` 先 `Publish(kError)` 后 `CloseInternal`，kError 回调里写帧会递归；`FlushLocked` 的 `ok=false` 分支 `WriteFrame(rst)` 后仍用旧 stream | `10-progress.md:1343-1346` | 先置 `m_failing/m_closed` 再 Publish；`ok=false` 分支重查 stream；其余 10 条按条补 | L |
| P2-12 | io | P2 | 4 条低优先级 P2：`supports_zero_interest`、Windows 65536 槽表、`m_init_error` 非原子、非 Linux/Win 后端为空 | `10-progress.md:1452-1453` | 按条修；Windows 槽表需要上限或动态扩容 | M |
| P2-13 | platform | P2 | **✅ closed（2026-11-15）**：4 条已修（CreateSocket errno `bf1881b`、ftruncate errno `bf1881b`/`b44d0b4`、SetCloExec fastfail 范围收窄 `b44d0b4`、WaitFd `dda27d7`）+ dirent ANSI 判定不适用（已重构为 std::filesystem）+ `int` 垫片明确不修（设计债，记 P3） | `docs/reports/p2-13-close.md` | — | 已闭环 |
| P2-14 | network | P2 | `address_resolve.cpp:58` 端口范围不校验，`99999` 静默截断为 `34463` | `10-progress.md:752` | Resolve 前校验 0–65535 并返回明确错误；补边界用例 | S |
| P2-15 | bento | P2 | `omni_server_m1` Windows `TestHttpConcurrentClients` failures=2（966 的 `failures==0` 也失败=确有请求失败）；带日志版本 180s 未完成；强候选是 WSAPoll 整体失败被当后端故障 | `10-progress.md:98-102`、`10-progress.md:166-169`、`30-module-matrix.md:82` | 先按 WSAENOTSOCK(10038)/WSAEINVAL(10022) 打点定位；把并发用例拆小以拿到明细 | M |
| P2-16 | tunnel | P2 | **🟡 部分闭环（2026-11-15）**：补 `MuxSession` 端到端测试（`tests/tunnel/test_mux_session.cpp`，62 checks / 5 场景 / 变异验证红-绿）；新增约 20 个 API 引用，按 143 API 清单估算覆盖率 47.55%→**约 61%**（**未重扫**：api-coverage 扫描器未入库，见 `p2-16-mux-tests.md`） | `tests/tunnel/test_mux_session.cpp`、`cmake/Go2CppTunnel.cmake` | 重建扫描器后复核 60%+ | 1 轮 |
| P2-17 | meta | P2 | P2 明细缺失导致无法执行：台账只写计数（kv P2×6、bento P2×4、logging P2×6），未列条目 | `10-progress.md:787`、`10-progress.md:826`、`10-progress.md:829` | 从各轮 A4 审查记录补明细，或对三模块各做 1 轮只读复审产出条目 | M |

---

## 3. P3（可选）

| ID | 模块 | 优先级 | 一句话描述 | 来源 | 建议动作 | 预估工作量 |
|---|---|---|---|---|---|---|
| P3-01 | doxygen | P3 | 第 3 层收口后仍有 1324 个「有 `//` 注释但无 `@brief` 指令」的函数（口径外），另 1 个按口径必须补的是新增的 `TurnAllocationKeyHash::operator()` | `10-progress.md:1789-1795` | 明确「有注释无 brief」是否豁免；不豁免则按目录分批补 | M |
| P3-02 | doxygen | P3 | 结构错误仍有 106（1110→106）；全库 `@param` 齐全 21.1%、`@return` 16.4%（审计基线，本轮未全量补） | `30-module-matrix.md:158`、`doxygen-audit.md:118-120`、`10-progress.md:1674` | 先清 106 条结构警告；param/return 按模块分批（storage/rd_net 已达标，优先 network/concurrency/os） | L |
| P3-03 | api | P3 | API 覆盖率 50%–65% 观察名单：config 58.13%、reflect 58.46%、logging 60.36%、network 62.14%、app 63.76% | `api-coverage.md:109-117` | 按各模块「未引用样本」清单补测试 | M |
| P3-04 | docs | P3 | `docs/INDEX.md` 篇数统计过时：77 篇/58/50/37/3/8 实为 80/66/130/37/16/11 | `doc-staleness.md:46-50` | 改为脚本生成，或一次性更新 4 处 | S |
| P3-05 | docs | P3 | `docs/INDEX.md` 盘点基准停在 `HEAD eaf5889`（2026-11-03），落后 4 天以上 | `doc-staleness.md:49` | 更新基准 HEAD/日期，或改为「统计实时生成」 | S |
| P3-06 | docs | P3 | `docs/plans/todo.md` 标题停在 2026-11-08（自述 J2/W12/W13 已过时）；`phase2-plan.md:98` 写死测试数 175 | `doc-staleness.md:52-53` | 标「历史快照，现行见 docs/longrun/」；测试数标注采集 HEAD 或删除 | S |
| P3-07 | docs | P3 | 失效引用 9 条：`docs/optimizations/numbers.md`（3 处）、`docs/modules/dependency-graph.md`、`cuttable.md`、`os-final-report.md`、`state-machines/Scheduler.md`+`FdSlot.md`、4 个不存在的 reports、`include/douyin_home_page.hpp`、`cmake/Go2CppPlatform.cmake` | `doc-staleness.md:62-70` | 删除或改指实际文件；计划类文件标注「计划产出未生成」 | M |
| P3-08 | docs | P3 | `docs/network.md`、`docs/sse.md` 自述「已并入 modules，保留作历史」，形成双写 | `doc-staleness.md:71` | 移入 `docs/history/` 或在 INDEX 状态列标「历史」 | S |
| P3-09 | media | P3 | `docs/modules/media-audio.md` §7/§8 性能数据仍是 G15 前基线（未重测） | `90-checkpoint.md:281`、`10-progress.md:1655` | G15 后同窗口重测并回写 | M |
| P3-10 | bento | P3 | 端到端 CV 106%，报告声明不可作基准（纯通道 CV 1.95%） | `30-module-matrix.md:82`、`90-checkpoint.md:42` | 绑核重测端到端，或明确「不作 A3 门禁」并写口径 | M |

---

## 4. 待核项（缺证据，不是缺陷）

### 4.1 E-4 模块矩阵的 15 个待核格

`30-module-matrix.md:96-105` 统计：A1 5 + A2 1 + A3 1 + A4 7 + API 1 = 15 格。

| ID | 模块 | 优先级 | 一句话描述 | 来源 | 建议动作 | 预估工作量 |
|---|---|---|---|---|---|---|
| K-01 | io | 待核 | A1：无独立 exe，聚合 `go2cpp_tests` rc=1 且明细未录 | `30-module-matrix.md:76`、`30-module-matrix.md:99` | 从 run15/run16 结果中提取 io 用例明细并回写 | S |
| K-02 | tools | 待核 | A1：无独立 exe，聚合 `go2cpp_tests` 明细未录 | `30-module-matrix.md:87` | 同上 | S |
| K-03 | bento | 待核 | A1：run15 无 bento 命名 exe | `30-module-matrix.md:82` | 核对 bento 目标名与 run15 覆盖范围 | S |
| K-04 | rd_net | 待核 | A1：run15 无独立 exe | `30-module-matrix.md:90` | 确认 rd_net 用例所属 exe 与结果 | S |
| K-05 | error | 待核 | A1：run15 无独立 exe | `30-module-matrix.md:94` | 同上 | S |
| K-06 | bento | 待核 | A2：仅「link_server A2 ✅」声明，无四类数字 | `30-module-matrix.md:82`、`30-module-matrix.md:100` | 补四类数字，或明确 bento 不纳入 A2 | M |
| K-07 | os | 待核 | A3：1.093× 仅见 checkpoint §10，原始报告 2/5 达标（pipe 1.802×、spawn 1.533×、mq RSS 2.23×） | `30-module-matrix.md:81`、`30-module-matrix.md:147-148` | 回写原始报告或绑核重测 | M |
| K-08 | os | 待核 | A4：§9 矩阵无 os 行；「16/16」第 16 个模块身份无法核对 | `30-module-matrix.md:81`、`30-module-matrix.md:138-139` | 核对 os 是否审过 A4；明确第 16 个模块（security?） | S |
| K-09 | path | 待核 | A4：无审查记录 | `30-module-matrix.md:89`、`:102` | 补 A4 只读审查或标「底座不适用」 | M |
| K-10 | rd_net | 待核 | A4：无审查记录 | `30-module-matrix.md:90` | 同上 | M |
| K-11 | relay | 待核 | A4：无审查记录 | `30-module-matrix.md:91` | 同上 | M |
| K-12 | frame | 待核 | A4：无审查记录 | `30-module-matrix.md:92` | 同上 | M |
| K-13 | json | 待核 | A4：无审查记录 | `30-module-matrix.md:93` | 同上 | M |
| K-14 | error | 待核 | A4：无审查记录 | `30-module-matrix.md:94` | 同上 | M |
| K-15 | io | 待核 | API：`io.hpp` 在顶层，并入 root 81.63%，无 io 单列 | `30-module-matrix.md:76`、`:103` | 单独统计 io 覆盖率 | S |

### 4.2 其他待核项

| ID | 模块 | 优先级 | 一句话描述 | 来源 | 建议动作 | 预估工作量 |
|---|---|---|---|---|---|---|
| K-16 | 矩阵 | 待核 | run15 精确被测 HEAD 已在 L86 补为 `1c79311`，但矩阵仍标「精确 hash 对应待核」 | `30-module-matrix.md:143-144`、`10-progress.md:1857` | 回写矩阵 §3.3-4 | S |
| K-17 | api | 待核 | 覆盖率快照基于 `a70dd8b` 工作区（另 96 个未提交头文件），非纯 HEAD | `30-module-matrix.md:145-146`、`api-coverage.md:4` | 在 HEAD 重扫或明确标注快照口径 | S |
| K-18 | kv | 待核 | L43 报出的 P0-N1：`WriteLocked` 按字节而非槽数判上限，WAL 已写但 ApplyBatch 失败 → 原子性破坏、Open 永久失败；后续台账无修复记录 | `10-progress.md:954-958` | 核实现状；若未修升 P1（影响数据可用性） | M |
| K-19 | kv | 待核 | L44 记录的 4 个深 P1：Tls 槽位泄漏（127 线程后永久未注册）、`next_slot_` 回绕 UAF、`retired_` 无上限、Watch 重开 UAF（`watch.cpp:492` 裸 `KV*`）；后续无闭环记录 | `10-progress.md:962-963`、`10-progress.md:979-980` | 逐项核代码/测试；未修则升 P1/P2 | M |
| K-20 | 多模块 | 待核 | 历史 P0/P1 无闭环记录：network WSAPoll 快照内并发 close→WSAEINVAL、p2p `transport.cpp` `int m_fd` 截断 SOCKET、os mq 2 条 P1、logging 滚动 rename 失败仍 remove 当前文件 | `90-checkpoint.md:65-68`、`90-checkpoint.md:71-76`、`10-progress.md:218-222`、`10-progress.md:829` | 逐项核实现状；未修按影响升 P1/P2 | L |
| K-21 | meta | 待核 | P2 只有计数无明细：kv×6、bento×4、logging×6；rpc 一处写 5 条、§9 写 4 条 | `10-progress.md:787`、`90-checkpoint.md:181-182`、`90-checkpoint.md:179` | 补明细或重审；与 P2-17 合并执行 | M |
| K-22 | doxygen | 待核 | 「142 个 TODO」在 `doxygen-audit.md` 中无法溯源（该文件 grep 0 命中；全库 docs 也无此记录）；「约 300 个无 brief」与「512→1」的口径需对齐 | `doxygen-audit.md:12`、`90-checkpoint.md:271`、`10-progress.md:1789-1791` | 向报告作者确认口径；以 doxy 实测数字为准重写摘要 | S |
| K-23 | mcp | 待核 | E-3 U3：`docs/modules/mcp.md` 的符号校验需按顶层 `mcp/` 目录重跑（首次只扫 `include/`、`src/`） | `doc-staleness.md:83` | 按 `mcp/` 重跑符号校验后再定结论 | S |
| K-24 | replay | 待核 | E-3 U4：`ReplayOptions::drop_wake_at`/`stop_at_seq` 在 `include/`、`src/` 0 命中，可能是设计草案或改名 | `doc-staleness.md:84` | 确认设计状态/改名，更新文档 | S |
| K-25 | docs | 待核 | E-3 U5：`docs/modules/*.md` 66 篇中约 180 条「未实现/尚未落地」表述需逐篇对照代码 | `doc-staleness.md:85` | 逐篇核对，不批量判定 | L |
| K-26 | docs | 待核 | E-3 U1/U2：ctest 294/81/21 与 230/80/20 来源无法判定；L81 已实测 364/87/40，但 stale 报告未回写 | `doc-staleness.md:81-82`、`10-progress.md:1709-1710` | 回写 doc-staleness §4，关闭 U1/U2 | S |
| K-27 | docs | 待核 | `docs_consistency` 的「288/288 passed」历史声明未核实 | `90-checkpoint.md:282` | 重跑或标注历史/失效 | S |

---

## 5. 建议的下一批 5 项（ROI 最高）

| 顺序 | ID | 为什么先做 | 验收口径 |
|---|---|---|---|
| 1 | P1-01 | 唯一未决 P1，用户可见（token 错→无限重连）；且已有回滚现场，定位路径明确 | Linux tunnel 仍 5,500,413/0；新增「token 错→fatal 退出」用例；Windows 单跑 5/5 无 core |
| 2 | P2-02 | 安全面、改动最小（S），可当天闭环 | 新增 2 个负例：wipe 后内存不含密钥（volatile）；seq 不一致返回错误而非「认证通过+解密垃圾」 |
| 3 | P2-10 | 两处 UB 已定位到行，UBSan 可零成本验证 | UBSan 零报告；Go 对拍逐位一致；变异用例命中 |
| 4 | P2-14 | 单文件小改（S），消除静默截断 | `Resolve(99999)` 返回明确错误；0/65535/65536 边界用例 |
| 5 | P1-02 | 正确性（RTT 估计污染重传/超时策略），改动可控 | 新增「TLP 后的 ACK 不进入 srtt 采样」用例；bento 全量不回归 |

> 若只做 3 项：按 1 → 2 → 4；P2-10 可与 P2-14 同批（同属「小修小验」）。

---

## 6. 口径、矛盾与引用错位（如实记录）

1. **§13 指向的 L55–L85 已错位**：`90-checkpoint.md:315` 写「各模块 P2/P3 已逐条记录在 `10-progress.md`（L55-L85）」，
   但当前 `10-progress.md:55-85` 实为 L02 轮末（link_server 背压、omni 计数、WebRTC v1 文档），
   真正的 P2/P3 落在 `:787-790`、`:1170-1453`、`:1789-1839`。本报告按**实际落点**引用；建议修正该引用。
2. **A4「16/16」与 §9 的 15 行不一致**：`90-checkpoint.md:189` 写 16/16，矩阵只有 15 行；第 16 个模块
   身份（security?）无法核对 → 已列 K-08（`30-module-matrix.md:138-139` 同结论）。
3. **P1=0 与逐条 P1 并存**：§9 判 tunnel/bento 收敛但括号写「P1 未修、记 backlog」；本报告把这两条
   放进 P1，把「是否算收敛」留给口径负责人裁定（`30-module-matrix.md:149-150`）。
4. **Doxygen 的「142 TODO」无法溯源**：任务简报提到「142 个 TODO + 约 300 个无 brief」，但
   `doxygen-audit.md` 无 142、无 TODO 计数；该报告实际口径是 3818 警告（默认）/10997（严格）/1191（clang），
   `@param` 21.1%（业务函数 20.4%）、`@return` 16.4%（全体需返回值函数）、业务函数 `@brief` 78.6%。「约 300 无 brief」仅见
   `90-checkpoint.md:271`（时为「在修」），而 `10-progress.md:1789-1791` 记第 3 层已「512→1」。
   → 已列 K-22，本报告不采用 142 这个数字。
5. **状态判定规则**：P2/P3 条目只要台账写「转 backlog / 仍存在 / 未修」且后续无明确「已修」记录，
   即视为待办；「各轮记录里未闭环」不等于「现在仍未修」，执行前先用一次只读核对确认（K-18/K-19/K-20 同理）。
6. **未做的事**：未读 `src/` 代码、未跑测试/基准、未核对每一行行号与代码是否仍对应；所有结论均来自
   上述 6 份文档的原文，若文档本身过时，本报告的对应条目也会过时。

## 更新（2026-11-14 17:00）：P1-01 已 closed

独立审查报告 docs/reports/p1-01-review.md：ASan+UBSan 5/5 rc=0（5,500,459 checks）、无 UAF/Leak；
**变异（恢复旧语义）5/5 core**，gdb bt = ~TunnelClient -> ~thread -> terminate（证明用例覆盖根因）；
错 token 进程级 29ms 退出 rc=3。**判定 closed**。剩余 2 条不阻塞建议：补 client_main rc=3 用例、fatal 的 notify 进锁。

## 更新（2026-11-14 19:00）：P2-11 部分、P2-04 部分

**P2-11（app）**：agent 加了 PeerMaxFramePayloadIsHonored 用例（+131 行）+ 部分实现（+88 行），但
pp_test_connection 出现 **2 failures**（	est_connection.cpp:452 refused.error != kFrameSizeError、
:457 allowed.ok() 失败）。agent 被中断（48 分钟无汇报），**改动已回滚**（未提交）。
**待下一轮**：把 SendData 的对端 max_frame_payload 校验按测试期望修好（EffectiveMaxFramePayload() 现有
实现看似正确，需查 Pipe 的 client config 与 SETTINGS 时序）。

**P2-04（p2p）**：agent 被中断但 4 文件改动通过验收（p2p 111/0），已提交 2465baf；**具体子项未逐条核对**，
本条仍不标 closed，待下一轮独立审查确认。
