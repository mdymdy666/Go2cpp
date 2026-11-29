# 其余 24 模块「逐维度不达标原因」归因（2026-11-29）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（`git rev-parse --show-toplevel` + `git log -1` 核对；**不是** `E:\CodexWorkspace\Go2Cpp`），分支 `feat/isolated`，写作 HEAD `9e328d7f`（08:33）。只读分析：未构建、未跑 bench、未改代码/测试。
> 输入：`docs/reports/t3/three-piece-audit-2026-11-29.md`（32×15 矩阵，口径 ✅=0／🟡=0.5／❌=1）。范围：32 − 最差 8（concurrency/io/error/reflect/tools/encoding/compress/hash）= **24 模块**。
> 总量：**缺口 158.5 分 = 210 个未达标格（❌ 107 + 🟡 103）**。platform、rd_net 缺口 8 分与最差 8 同分，因前 8 按「短板性质」挑选而留在本范围（审计报告 `:87` 亦列为「次差」）。
> 类型口径：**A** 完全没做｜**B** 证据不足（规模/覆盖不够）｜**C** 做了但不合格（超线）｜**D** 标准理解偏差／历史误判｜**E** 工具·环境·授权限制。
> 证据规则：优先 `file:line` 与命令输出；「报告自述未做」只用于定位，不算已做证据；未回代码核的标「未核」。

## 1. 跨模块共性根因（7 条，按影响面降序）

1. **第二件（⑤⑥⑦）整体缺位，不是个别模块偷懒**：24 模块 ⑤ 未达标 24/24、⑥ 24/24、⑦ 24/24。证据：`ls docs/reports/t3/asm-*.md` → **NONE**；`find docs/reports -name "asm-*.md"` 24 份**全部**为 2026-11-07（22 天前，`ls -l`）；24 份模块报告中 `objdump` 仅 `rpc.md:365` 出现 1 次且注明「2026-11-01 历史构建，本轮未复测」。
2. **⑦ 18 类从未立项**：`grep -rl "18 类" docs/reports/t3/` 只命中审计报告**自身**，24 模块报告 0 命中 → 全项目不存在「18 类对照表 + 物理下限」这一交付物，属 A 类而非写漏。
3. **⑥ 是硬环境限制 + 未做替代**：`math.md:143/299`、`path.md:128/259`、`net.md:98`、`bufio.md:181`、`tools.md:150` 均明写 WSL2 `perf_event_paranoid=2`、无 `CAP_PERFMON`；全仓 `cachegrind` 只 6 个文件命中，24 模块仅 app/json/network 拿到 🟡 → 21 个 ❌ 是 E（无权限）与 A（未用 cachegrind 兜底）叠加。
4. **① 不是「没文档」，是文档类型错位**：`docs/modules/` 有 container/debug/distributed/json/logging/metrics/network/rpc/storage/tunnel 等文档，但内容是 API/默认值/用法；platform/math/path/frame/net 连同名文档都没有（只有 portability/frame-codec 等旁支）→ 无一份「分层图 + 依赖方向」。rpc 仅有 CMake 目标依赖清单（`rpc.md:38-40`）故记 🟡。
5. **② 把「生命周期」当「所有权」**：24 模块 20 个 🟡 全部来自 8 节模板第 6 项「安全审计：生命周期」，无一份所有权/借用契约表（storage 的 mmap 归属、p2p 的会话归属最接近，仍记 🟡）→ 典型 D 类历史误判。
6. **⑬/⑭ 被「只读授权 + 时间预算」系统性压掉**：`bento.md:685/756`、`bufio.md:182`、`config.md:358`、`network.md:503/530`、`os.md:140/163`、`platform.md:198`、`tunnel.md:804` 明写「src 只读／时间预算，未变异」；⑭ 的 4 个 ❌ 全是 CV 超线（rd_net 16.6%、os 未做、path 35–40%、metrics 未做）。
7. **⑮ 只有 p2p 做到 2 库×5 维**：24 模块报告工业库关键词命中仅 bento 18／media 13／network 8／json 3，其余 0；5 个 🟡（bento/network/media/storage/tunnel）都是「单库」→ 缺第 2 库是 A/D 叠加。

## 2. rpc：逐 15 项（缺口 4 分 = 2❌ + 4🟡，24 模块中最接近达标）

| 项 | 判定 | 类型 | 证据（file:line / 命令） | 为什么不达标（根因） | 补什么（量） |
|---|---|---|---|---|---|
| ① 分层图 | 🟡 | B | `rpc.md:38-40` 只有 CMake 目标依赖（frame/reflect/log/platform，不依赖 network），无图/方向 | 依赖以目标清单散落，未画「传输→协议→注册表→服务」分层 | 1 图 + 方向表（S） |
| ② 所有权 | ✅ | — | `rpc.md:20` Transport 3 纯虚 + 3 钩子，新传输=1 类+0 核心改动 | 达标 | — |
| ③ 拷贝次数 | 🟡（偏宽，严格应 ❌） | B | 全文「拷贝/复制」仅 1 处（`rpc.md:757` 安全审计「逐字节复制合法」）；`tests/rpc/bench_rpc.cpp` 只测 ns/op | 协议半包重组+CRC32 每请求至少 1 次 payload 拷贝，从未量化 | 解码打点 + 零拷贝论证（M） |
| ④ 扩展点 | ✅ | — | `rpc.md:22` public_methods=68、逐条 0 删除 | 达标 | — |
| ⑤ objdump | 🟡 | D | `rpc.md:365`「objdump 表=2026-11-01 历史构建，本轮未复测」；`ls docs/reports/asm-*.md` 无 rpc | 把 3 周前归档当现行证据 | 当前 HEAD `objdump -d` 编解码前后（M） |
| ⑥ perf/IPC | ❌ | E | `grep -ci "perf stat\|cachegrind\|callgrind" rpc.md` = **0**；`:223` 自认「只有单轮分位，没有 CV/多轮统计」 | WSL2 无 perf_event + 未用 cachegrind 兜底 | cachegrind Ir/D1/LL（M） |
| ⑦ 18 类+下限 | 🟡 | D | `:169/:171` 只有「序列化下限」「TCP echo 网络下限」2 个局部下限；全项目「18 类」0 命中 | 局部下限替代 18 类系统对照 | 18 类 + 物理下限（L） |
| ⑧ L1 | ✅ | — | `rpc.md:23` 2,730,775 checks / 0 failures | 达标 | — |
| ⑨ L2 1e6 | ✅ | — | `rpc.md:21` 1e6 延迟 p50 108.9 µs / p99 234.4 µs | 达标 | — |
| ⑩ L3 10 万 | ✅ | — | 矩阵判 ✅（报告逐条未核，标「未核」） | 达标（未核） | — |
| ⑪ L4 场景 | ✅ | — | `rpc.md:23` examples/rpc 4 场景（unary/错误/取消/流式） | 达标 | — |
| ⑫ L5 混合 | ✅ | — | 矩阵判 ✅（`tests/rpc/rpc_a2_stress.hpp` 存在，未核） | 达标（未核） | — |
| ⑬ L6 变异 | ✅ | — | `rpc.md:518` 删 `JoinReader` → 182 checks/1 failure → 还原绿 | 达标 | — |
| ⑭ CV+同窗口 | ✅ | — | `rpc.md:194` 5 轮 taskset 中位 83.2 ns（86.5/82.4/85.5/80.2/83.2） | 达标 | — |
| ⑮ 2 库×5 维 | ❌ | A | 全文 grpc/brpc/folly 等关键词 grep = **0**；`tests/rpc/` 9 文件无对照实现 | 从未引入第 2 库对照 | gRPC/brpc unary+流式 5 维（L） |

> 审计报告 `:71` 写「rpc 缺 5 项」与 `:49` 表内缺口 4 分自相矛盾；本文件以表为准（4 分 = 6 个未达标格：2 全缺 + 4 半缺）。缺口 4 分下「最接近达标」成立，但 ③ 按严格口径应降 ❌（全文 0 次拷贝计数），实际短板比 4 分更重。

## 3. network：逐 15 项（缺口 5 分 = 2❌ + 6🟡）

| 项 | 判定 | 类型 | 证据（file:line / 命令） | 为什么不达标（根因） | 补什么（量） |
|---|---|---|---|---|---|
| ① 分层图 | ❌ | A | `grep -n "分层" network.md` = 0；`:89-91` 只有 Transport 注入点/现有实现 | http1/http2/socket 三套实现，无「应用→HTTP→帧→传输→IO 后端」图 | 画图 + 方向表（S） |
| ② 所有权 | 🟡 | D | `:489` 只有生命周期审计（FileBody 禁拷贝/移动置空 fd），无所有权表 | 把生命周期当所有权 | 所有权/借用表（S） |
| ③ 拷贝次数 | 🟡 | B | 全文「拷贝」2 处（`:354` CONTINUATION O(n²)、`:489` FileBody 禁拷贝），无热路径计数 | HTTP 路径 copy 未量化 | 计数 + 零拷贝论证（M） |
| ④ 扩展点 | ✅ | — | `:18` IO 后端/HTTP2 Transport 新增 = 1 文件 + 0–1 处注册 | 达标（HTTP/1 无 Transport 缝另记债） | — |
| ⑤ objdump | 🟡 | D | 无 `asm-network.md`；`grep -rln objdump docs/reports/t3` 命中 rpc/security-audit 等，无 network 专属前后对比；`asm-http-e2e.md` 为 11-07 端到端 | 用旁支归档替代本模块前后对比 | 当前 HEAD objdump（M） |
| ⑥ perf/IPC | 🟡 | C | `l1-evidence-2026-11-28.md` 有 network cachegrind（L1-sim），无真 PMU/IPC | 模拟数据替代真 IPC | 明细落到 network 路径 + 标注模拟（S） |
| ⑦ 18 类+下限 | ❌ | A | 全项目「18 类」grep 仅审计报告自身 | 未建立 | 18 类表（L） |
| ⑧ L1 | ✅ | — | `:19` 43/43（矩阵；报告逐条未核） | 达标（未核） | — |
| ⑨ L2 1e6 | ✅ | — | `:513` test_io_a2 wait_storm 1e6 + registration 1e6，checks 5,000,012 | 达标 | — |
| ⑩ L3 10 万 | ✅ | — | `:514` 10 万步 seed `0x10A20FFEE` + 12 万决策 seed `0x5EED2026A2` | 达标 | — |
| ⑪ L4 场景 | ✅ | — | `:515` IPv4/IPv6/大包/UDP 边界/错误族 | 达标 | — |
| ⑫ L5 混合 | 🟡 | B | `:516`「混合+变异」沿用历史变异；`:530` 明确本轮未重放 2 条历史变异 | 混合覆盖靠历史记录 | 重放 2 条变异（S） |
| ⑬ L6 变异 | ✅ | — | `:370-378` D1/D2/D3/D8 修复 + 变异红绿 | 达标 | — |
| ⑭ CV+同窗口 | ✅ | — | `:19` 5 轮 N1 1.0647×，CV 2.68%/2.58%，同窗口 nginx 交替 | 达标 | — |
| ⑮ 2 库×5 维 | 🟡 | D | `:121-132` 仅 nginx 单库×5 维（1.0647× 已达标） | 单库当 2 库 | 第 2 库 Envoy/Apache（M/L） |

> network 缺 5 分 = 8 个未达标格；比 rpc 多出的 1 分来自 ①（A 类完全没做）与 ⑥⑦⑫（三个半格）。⑮ 只差第 2 库，补齐即 4 分。

## 4. 其余 22 模块（按缺口降序；未达标项编号同 15 项表）

| 模块 | 缺口/项数 | 未达标项 | 主类型 | 主要原因（证据） | 优先级 |
|---|--:|---|---|---|---|
| platform | 8 / 9 | 1❌2🟡4❌5❌6❌7❌11❌13🟡15❌ | A+C | ④ 新增平台改 **8 文件/67 处**（`platform.md:16` 已核）超线；无 `asm-platform`；`tests/platform` 无 bench（bench=0）；⑪ 无 L4 场景；P1 Windows 截断未修 | P2（④ 需分支抽象，L） |
| rd_net | 8 / 10 | 1❌2🟡3❌4🟡5🟡6❌7❌10🟡14❌15❌ | B+C | ⑭ CV **16.6%**（`rd_net.md:18/:73` 已核，5.0ms 套件过短）；⑩ 无 10 万随机；无 perf（`:74` 静态分析）；无独立微基准（`:169` 自述无 bench 目标） | P2（先重设计 bench） |
| container | 7.5 / 10 | 1❌2🟡3🟡5🟡6❌7❌11🟡13❌14🟡15❌ | A+D | ⑬ 未变异（`container.md:231`）；list CV **17.45%**、ring **37.70%** 自认超线；`tests/container` 无 bench（bench=0）；无 asm | P1（变异 S + bench M） |
| debug | 7.5 / 10 | 1❌2🟡3❌4🟡5🟡6❌7🟡10❌14🟡15❌ | A+B | ⑩ 无 10 万随机；⑥ 无 perf；`asm-debug-replay.md` 为 11-07 旧档；CV 1.28% 好但无同窗口 A/B（`debug.md:26`） | P2 |
| distributed | 7.5 / 10 | 1❌2🟡3🟡4🟡5🟡6❌7❌8🟡9❌15❌ | A+B | ⑨ **无 1e6**（`distributed.md:334` 仅 10 万步）；A 类 ①⑦⑮；存储后端改 **10 处**（`:19`）超 1；`asm-distributed.md` 旧档 | P2（补 1e6，M） |
| math | 7.5 / 10 | 1❌2🟡3❌4🟡5🟡6❌7❌10🟡12🟡15❌ | A+E | ⑥ perf 无权限已实测（`math.md:143/299`）；无 asm；⑩ 固定种子 42 序列非 10 万随机；`tests/math` 无 bench（bench=0）；CV≤2.8%（`:18`） | P1（E 可绕：cachegrind） |
| os | 7.5 / 9 | 1❌2🟡3❌5🟡6❌7❌8🟡14❌15❌ | A+C | ⑧ API 覆盖 86.9%；⑭ 未做 5 轮 CV（`os.md:65`）；shm 2×P2 未修；`asm-os.md` 旧档 | P1（API 覆盖 S/M） |
| path | 7.5 / 9 | 1❌2🟡3❌4🟡5🟡6❌7❌14❌15❌ | C+E | ⑭ CV **35–40%**（`path.md:111`）硬不达标；⑥ perf 无权限（`:128/:259`）；无 bench 目标（bench=0） | P2（CV 需重设计） |
| config | 7 / 8 | 1❌2🟡3❌5❌6❌7❌14🟡15❌ | A+D | 仅测试内微基准、无独立 bench/CV（`config.md:33`）；无 asm；`tests/config` 无 bench（bench=0）；变异落在测试内共用解析路径（`:358`） | P1（独立 bench S/M） |
| frame | 7 / 9 | 1❌2🟡3🟡5🟡6❌7❌13❌14🟡15❌ | A+D | ⑬ src 只读未真变异（`frame.md:241`）；`asm-frame.md` 11-07 旧档（2 处 objdump）；2,046,242 checks 但无 CV 同窗口 | P1（变异 S） |
| net | 7 / 9 | 1❌2🟡3🟡4🟡5❌6❌7❌14🟡15❌ | A+B | ⑤ 无 `asm-net`；⑥ 未跑 perf（`net.md:98`，容器无 root）；sim 收发 CV 6.5% 超线；`tests/net` 无 bench 文件 | P2 |
| relay | 7 / 9 | 1❌2🟡3🟡4🟡5❌6❌7❌14🟡15❌ | A+B | 无 `asm-relay`；⑥ 无 perf；⑭ 只有中位无同窗口 A/B；`relay_lease_90s` 异常（`relay.md:55`） | P2 |
| bento | 6.5 / 9 | 1❌2🟡3🟡4🟡5❌6❌7❌14🟡15🟡 | A+D | ④ 扩展点 **66 处**超线；⑮ 仅 nginx 单库，帧 **2.61×**、CV **10.25%**（`bento.md:218`；HTTP 1.0158× 胜但帧不达标）；`tests/bento` bench=8 但无 Ir | P1（④ 抽象 L） |
| bufio | 6.5 / 9 | 1❌2🟡3🟡5🟡6❌7❌10🟡14🟡15❌ | A+E | ⑬ 未做（`bufio.md:182` 明写时间预算）；⑩ 10 万行无随机种子；⑥ 未跑 perf（`:181`）；`asm-bufio.md` 11-07 旧档 | P1（变异+seed，S） |
| logging | 6.5 / 9 | 1❌2🟡3🟡5🟡6❌7❌10🟡14🟡15❌ | A+B | ⑩ 10 万条无随机种子；无 asm；⑭ 只有中位无同窗口 A/B（`logging.md:279` 有变异）；⑥ 无 perf | P2 |
| metrics | 6.5 / 9 | 1❌2🟡3🟡4🟡5🟡6❌7🟡14❌15❌ | A+C | ⑭ **无 5 轮 CV**（`metrics.md:249-252` 有 1e6/10 万/变异但 CV ❌）；⑦ 纯拼接下限（`:66`）非 18 类；`tests/metrics` 无 bench=0 | P1（CV S） |
| storage | 6.5 / 9 | 1🟡4❌5🟡6❌7❌10❌11🟡14🟡15🟡 | C+D | ④ 切后端改 **106 处**（`storage.md:107`）最差；⑩ 无随机；⑭ 原始 CV 5.31–7.98% 靠 best-of-N 降级；⑮ 单库 | P2（106 处重构 L） |
| app | 6 / 8 | 1❌2🟡3❌4🟡5🟡6🟡7❌15❌ | A+B | ⑥ 仅 873 Ir/帧 callgrind（`app.md:158`，无真 PMU）；⑮ vs framecodec **1.947×** 超 1.1×；无 asm-app；CV 1.8/1.1% 仅两轮 | P1（第 2 库 M/L） |
| tunnel | 6 / 9 | 1🟡3🟡4❌5🟡6❌7❌11🟡14🟡15🟡 | C+A | ④ 新增通道 **23 处/7 文件**（`tunnel.md:114`）超线；⑪ 混合 0 覆盖后补（`:286`）；`asm-tunnel.md` 旧档；CV 15.4% 共享噪声 | P2（23 处抽象 L） |
| json | 5.5 / 8 | 1❌2🟡3🟡5🟡6🟡7❌12🟡15❌ | A+D | ⑥ 有 cachegrind Ir/D1/LL（`l1-evidence:18`）；⑤ 无 `asm-json`；⑮ vs simdjson **1.85× 慢**（`bench-json-vs-industry:11`）；⑫ 混合弱 | **P0**（补 ①⑤⑦⑮） |
| media | 5.5 / 8 | 1❌2🟡3🟡4🟡5🟡6❌7❌15🟡 | A+D | ⑮ SRTP 1027ns CV1.5%/OpenSSL **0.739×**（`media.md:19`）但 DTLS/视频仅 1 库；`asm-media-audio.md` 旧档；⑥ 无 perf | P1 |
| p2p | 5 / 6 | 1❌3🟡4🟡5❌6❌7❌ | A | 唯一 ⑮✅（coturn+aiortc 2 库×5 维，`p2p.md:749`）；但 ①⑤⑥⑦ 全 A、③④ 弱；无 `asm-p2p`；⑥ 无 perf | **P0**（补 ①③④⑤⑥⑦，M+M+L） |

> 优先级：**P0** = 缺口 ≤5.5 且无架构债阻塞（json/media/p2p，补齐 1–2 个维度即可进入「最接近」组）；**P1** = 缺口 6–7.5 且补做成本 S/M（container/debug 之外 10 个）；**P2** = 缺口 ≥8 或修复需重构/重设计（platform、rd_net、path、distributed、storage 等）。

## 5. 分维度分布与 A/B/C/D/E 归因汇总

| 维度 | ① | ② | ③ | ④ | ⑤ | ⑥ | ⑦ | ⑧ | ⑨ | ⑩ | ⑪ | ⑫ | ⑬ | ⑭ | ⑮ | 合计 |
|---|--:|--:|--:|--:|--:|--:|--:|--:|--:|--:|--:|--:|--:|--:|--:|--:|
| ❌ | 21 | 0 | 7 | 3 | 6 | 21 | 21 | 0 | 1 | 2 | 1 | 0 | 2 | 4 | 18 | **107** |
| 🟡 | 3 | 20 | 15 | 12 | 18 | 3 | 3 | 2 | 0 | 4 | 3 | 3 | 1 | 11 | 5 | **103** |

| 类型 | 项数 | 占比 | 落点（维度×数量） |
|---|--:|--:|---|
| A 完全没做 | **73** | 34.8% | ①21 ③7 ⑤6 ⑦21 ⑮18 |
| B 证据不足 | **46** | 21.9% | ①3 ③15 ④12 ⑧2 ⑨1 ⑩6 ⑪4 ⑫3 |
| C 做了但不合格 | **10** | 4.8% | ④3（platform/storage/tunnel 超线）⑥3（cachegrind 替代）⑭4（CV 超线） |
| D 标准理解偏差 | **57** | 27.1% | ②20（生命周期≠所有权）⑤18（旧档当现行）⑦3（局部下限）⑭11（替代口径）⑮5（单库当 2 库） |
| E 工具/环境/授权 | **24** | 11.4% | ⑥21（WSL2 无 perf_event）⑬3（src 只读/预算） |

> A 类（73 项）决定「补不补得完」：其中 ⑤⑥⑦ 共 48 项是同一批交付物（objdump/perf/18 类），按「一次建标准、24 模块复用」做，实际工作量远小于 48 项；D 类（57 项）多为口径纠正，改报告与矩阵即可消掉一半。

## 6. 抽查验证（3 项，2026-11-29 本 HEAD）

1. `rpc.md:21` 实际为「性能」行（83.6 ns/op、1e6 延迟 108.9 µs）✓；但审计报告引用的「2,730,775 checks」实为 `:23` → 矩阵行号有 ±1 偏差，结论不变。
2. `network.md:513` 实为「1e6 压测」（wait_storm 1,000,000 + registration 1,000,000，checks 5,000,012）✓。
3. `platform.md:16` 实为「新增平台需改 8 文件/67 处分支」✓。

## 7. 未做 / 风险

- **未逐份读 24 个模块报告全文**（991~1059 行者未通读），②③④⑧–⑭ 的「为什么」按矩阵行号 + 关键词定位，未逐条回代码；标「未核」处即此限制。
- **未构建、未跑 ctest/bench/objdump/perf**；asm 归档只核了日期与 `objdump` 关键词计数，未逐份确认是否含「前/后」两组指令数（若严格只认前后对比，⑤ 的 18 个 🟡 会再降）。
- **A/B/C/D/E 是按维度主因的聚合映射**（非 210 项逐项人工判定）；边界项已在正文标注：rpc ③ 按严格口径应 ❌、③ 的 15 个 🟡 含「只提及零拷贝」。
- platform/rd_net 与最差 8 同分却留在本范围，是沿用审计报告 §4 的「次差」划分；若改按纯分数，本文件应并入 8+2 共 10 模块口径。
