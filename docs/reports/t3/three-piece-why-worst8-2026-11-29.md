# 最差 8 模块 × 15 项：逐项「为什么不达标」归因

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（`git rev-parse --show-toplevel` 核对），分支 `feat/isolated`，开工 HEAD `9e328d7f`（`docs(t3): audit finds zero of thirty-two…`）；开工 `git status --short` 有 4 个他人未提交改动，未触碰。**只读**：未构建、未跑测试/bench、未改代码/测试/矩阵，`src/concurrency/**`、`src/io/**` 仅读取。 输入：`docs/reports/t3/three-piece-audit-2026-11-29.md`（结论 0/32）+ skill `project-rules` §7 的 15 项定义。类型：A 完全没做｜B 证据不足｜C 做了不合格｜D 标准理解偏差｜E 工具/环境限制。缺口计分：`✅`=0、`🟡`=0.5、`❌`=1，沿审计表。
> 硬口径：**不把「报告里写了」当证据**；证据必须落到 `tests/`、`src/`、`benchmarks/`、`cmake/` 或 asm 归档；只有运行输出才有的数字标「仅报告记录，无原始日志 → 未核」。

## 0. 跨模块共性根因（反复出现的 6 条）

1. **D 类误判贯穿 8/8**：用「模板里有这一节」当证据——②用 8 节模板的「生命周期」段充当所有权/借用表；⑤用 2026-11-01 的 `asm-*.md` 历史归档充当当前 HEAD 前后对比；⑭用「报告里有 CV」充当性能回归（缺同窗口 A/B）；⑮用「有单库对照」充当 2 库×5 维×≤1.1×。这是审计表 🟡 集中在 ②⑤⑭⑮ 的直接原因。
2. **E 类把第二件整层挡死**：WSL2 无 `perf_event`，`perf stat`/PMU IPC 不可得（`error.md:90`、`io.md:60`、`tools.md:150` 三处自认）；⑥ 8/8 无真 IPC，只有 1 份 cachegrind 局部模拟（`docs/reports/t3/l1-evidence-2026-11-28.md`，且只覆盖 json/network/concurrency 各一条）。
3. **A 类集中在第一件的架构三小项**：①分层图 7/8 完全无图（concurrency 仅 1 行依赖方向，`concurrency.md:50`）；③拷贝次数 6/8 无量化（全项目仅 storage/platform 有）；⑦18 类对照表在 8 个模块报告 `grep '18 类'` **全 0**，全库仅 `docs/modules/fiber.md`、`docs/fiber_guide.md` 提概念，无任何模块级对照表文件。
4. **B 类源于「规模口径混用」**：1e6「数据量/ops 目标」被当「1e6 迭代」（io 的 5,134,258 checks 来自 `test_io_a2` 的 1e6 wait_storm+1e6 registration，可算 L2；但 hash 的 1 GiB 单轮被记 L2 只能 🟡）；10 万「深链层数」被当「10 万随机」（error ⑩）。
5. **C 类超线未判**：io 5 轮 CV **6.06%**（`io-c-verdict-2026-11-28.md`，靠 best-of-10 4.15% 降级）、encoding 3 轮 CV **11–22%**（`encoding.md:87`）、concurrency FastChannel 3 轮 CV **15.2%**（`concurrency.md:209`）——三处都仍以「有 CV」入账。
6. **⑬变异两套标准**：真做且有靶点的只有 compress（`deflate_reader.hpp:987` 红 1）、hash（`sha256.cpp:547`）；encoding 报告称红 13（`encoding.md:228`）但仓库无补丁/日志，**未核**；其余 5 个用「metrics/math 已变异」替代（`error.md:211`、`reflect.md:205`、`tools.md:266`）——替代证据不覆盖本模块实现。

## 1. concurrency（缺口 9；未达标 13 项）

| 项目 | 现状 | 类型 | 证据 | 根因 | 修复路径 |
|---|---|---|---|---|---|
| ①分层图 | 仅 1 行依赖方向 | D | `docs/reports/t3/module/concurrency.md:50`；报告无 mermaid/依赖图 | 一句方向文字当分层图 | 画 6 库依赖图（S，无依赖） |
| ②所有权 | 模板「生命周期」段 | D | 同上 §1–§8；`include/go2cpp/concurrency/channel.hpp` 无借用契约注释 | 模板项当所有权表 | Channel/Future 所有权+有效期表（S） |
| ③拷贝次数 | 无量化 | A | 报告 `grep '拷贝 [0-9]'`=0（`docs/reports/t3/module/concurrency.md`） | 从未统计热路径拷贝 | Channel 入口→出口计数（M） |
| ④扩展点 | 上下文后端改 5 处 | C | `concurrency.md:135-146`（Select 0 处、后端 5 处、唤醒策略 18 点） | 后端无注册表 | backend registry 收敛到 ≤1 处（M，改 CMake） |
| ⑤objdump | 只有历史归档 | D | `docs/reports/2026-11-01-asm-concurrency-review.md`（2026-11-01，6 行含 objdump，非当前 HEAD 前后） | 把历史当当前 | 当前 HEAD 编 bench，前后 `objdump -d`（S，需 build） |
| ⑥perf/IPC | 局部 cachegrind | E | `docs/reports/t3/l1-evidence-2026-11-28.md:27` 仅 FastChannel 一条；无 IPC | WSL2 无 `perf_event` | cachegrind 扩到 channel/fiber switch（M） |
| ⑦18 类+下限 | 0 | A | `grep -c '18 类' concurrency.md`=0；全库无对照表 | 从未建表 | fiber switch/channel 18 类 + 2 次切换下限（M） |
| ⑧L1 | 有 checks 无汇总 | B | `tests/concurrency/test_context_opt.cpp:623` 打印 checks；报告无 API 覆盖数 | 只跑不汇总 | 汇总 API 数+checks 进报告（S） |
| ⑨L2 | stress 有 1e6，bench 1e5 | B | `tests/concurrency/stress_matrix.cpp:195`（1e6 ops）；`concurrency.md:172`（n=100000） | ops 目标≠迭代证据 | 固定 1e6 迭代并记 checks（S） |
| ⑩L3 | 固定种子有、规模未报 | B | `tests/concurrency/test_context_opt.cpp:220`（seed 20261030） | 随机规模未单列 | 补 10 万固定种子用例（S） |
| ⑪L4 | ✅ | — | `tests/concurrency/` 99 条目（`concurrency.md:328`） | — | — |
| ⑫L5 | ✅ | — | `tests/concurrency/stress_matrix.cpp` 并发/慢消费者场景 | — | — |
| ⑬L6 变异 | 自认未做 | D | `concurrency.md:670`「未做变异验证」；无变异脚本 | 只做静态审查 | 改坏 `TryRecv` 计数→红→还原（S） |
| ⑭CV+同窗 | 4.6% / 15.2%，无 A/B | C | `concurrency.md:183-209`（fiber 5 轮 4.6%、FastChannel 3 轮 15.2%） | 3 轮当 5 轮、无同窗 | 固定 worker 5 轮双窗口（M） |
| ⑮2 库×5 维 | 仅 Go 1 库 | E | `tests/concurrency/bench_future_go/main.go`；无 folly 对照 | 无第二工业库 | vs Go channel + folly（L，需依赖） |

## 2. io（缺口 9；未达标 10 项）

| 项目 | 现状 | 类型 | 证据 | 根因 | 修复路径 |
|---|---|---|---|---|---|
| ①分层图 | 无 | A | `docs/reports/t3/module/io.md` 无 mermaid/依赖图（§3 仅扩展性 4 行） | 未画 | epoll→回调→用户 buffer 图（S） |
| ②所有权 | 模板「生命周期」段 | D | `io.md` §6 安全审计「生命周期」一条；`include/go2cpp/io.hpp` 无 FdSlot 所有权表 | 模板项当所有权 | FdSlot/token 所有权表（S） |
| ③拷贝次数 | 无 | A | `io.md` `grep '拷贝 [0-9]'`=0 | 未统计 | wait→回调→读缓冲计数（S） |
| ④扩展点 | 新增后端 2 处 | ✅ | `io.md:15`；`include/go2cpp/io_backend.hpp` | — | — |
| ⑤objdump | 无 asm 文件 | A | `docs/reports/asm-io.md` 不存在（`find docs -name 'asm-io*'` 0） | 从未做 | wait 路径前后 objdump（M） |
| ⑥perf | 无 | E | `io.md:60` 自认「WSL2 无 perf_event」 | 环境 | cachegrind 替代（M） |
| ⑦18 类 | 0 | A | `grep -c '18 类' io.md`=0 | 未建 | epoll_wait 每事件 syscall 下限（M） |
| ⑧L1 | 有矩阵无数字汇总 | B | `io.md` §5 API 矩阵；无 API 数/checks 汇总 | 只列不汇总 | 汇总 100% 覆盖数（S） |
| ⑨L2 | 1e6×2 | ✅ | `tests/network/test_io_a2.cpp`（1e6 wait_storm+1e6 registration，`docs/reports/t3/b-phase-gap-matrix.md:31`） | — | — |
| ⑩L3 | 10 万 seed | ✅ | 同上 seed `0x10A20FFEE` | — | — |
| ⑪L4 | ✅ | — | `test_io_a2.cpp` 4 场景（`b-phase-gap-matrix.md:31`） | — | — |
| ⑫L5 | ✅ | — | 8 连接/3 慢端/20 轮（同上） | — | — |
| ⑬L6 变异 | 无记录 | A | `io.md` 全文无变异段；`docs/30-module-matrix.md:76` 称「变异 1,000,001 红」但无补丁/日志 → **未核** | 断言未落产物 | 改坏 notify_close 只唤醒队头（S） |
| ⑭CV+同窗 | 5 轮 6.06% 超线 | C | `docs/reports/t3/io-c-verdict-2026-11-28.md:13`（best-of-10 4.15% 替代）；`perf_io=bench_io.cpp` 已注册 `cmake/Go2CppTests.cmake:2159` | 首轮 −8% 冷启动未预热 | 预热 1 轮+固定 worker 重跑 5 轮（M） |
| ⑮2 库 | 仅 coost 1 库 | E | `benchmarks/io_coost_fair_benchmark.cpp`（cmake:1711 已注册）；无第二库 | 无第二工业库 | 加 libuv/asio 对照（L） |

## 3. error（缺口 8.5；未达标 10 项）

| 项目 | 现状 | 类型 | 证据 | 根因 | 修复路径 |
|---|---|---|---|---|---|
| ①分层图 | 无 | A | `docs/reports/t3/module/error.md` 无依赖图 | 未画 | error/code/registry 三层图（S） |
| ②所有权 | 模板段 | D | `error.md` §3 仅「2–3 处」扩展性；`include/go2cpp/error/error.hpp` 无 ErrorPtr 所有权表 | 模板项当证据 | ErrorPtr/Wrapped 链所有权表（S） |
| ③拷贝次数 | 无 | A | `error.md` 无「N 次拷贝」 | 未统计 | Wrap/Unwrap 路径计数（S） |
| ④扩展点 | 2–3 处 | ✅ | `error.md:16`；`error.hpp:184`、`registry.hpp:425` | — | — |
| ⑤objdump | 无 | A | `docs/reports/asm-error.md` 不存在 | 从未做 | 单 TU 前后 objdump（S） |
| ⑥perf | 无 | E | `error.md:90`「perf stat 受限，未取指令数」 | 环境 | cachegrind Ir（M） |
| ⑦18 类 | 0 | A | `grep -c '18 类' error.md`=0 | 未建 | Message 展平 18 类+下限（M） |
| ⑧L1 | 76/76 | ✅ | `error.md:189` | — | — |
| ⑨L2 | 1e6 Wrap | ✅ | `tests/error/test_error_b4.cpp:125`（kWrapIterations=1000000） | — | — |
| ⑩L3 | 10 万深链≠随机 | D | `error.md` §4 只有 10 万层链；随机在 `test_error_b4.cpp:164`（10 万 seed 0xB4E7702026）但审计按 🟡 | 规模当随机 | 把 b4 随机段提为主口径（S） |
| ⑪L4 | ✅ | — | `tests/error/` 多场景用例 | — | — |
| ⑫L5 | ✅ | — | `test_error_b4.cpp` 混合段（`error.md:211`） | — | — |
| ⑬L6 变异 | 未做 | D | `error.md:200`「未做 L6」；`:214`「由 metrics/math 承担」 | 替代证据跨模块 | 改坏 `FromWin32Error` 映射（S，需授权 include/） |
| ⑭CV+同窗 | 3.0%/2.3%，首轮 15% | B | `error.md:86-87`（5 轮 taskset -c 0）；无同窗口 A/B | 首轮冷启动未剔除即入账 | 预热+双窗口（S） |
| ⑮2 库 | 无 | E | 无 vs Go errors/absl Status 的 bench 文件 | 无第二库 | 加 2 库×5 维（L） |

## 4. reflect（缺口 8.5；未达标 9 项）

| 项目 | 现状 | 类型 | 证据 | 根因 | 修复路径 |
|---|---|---|---|---|---|
| ①分层图 | 无 | A | `docs/reports/t3/module/reflect.md` 无图 | 未画 | codec/field/buffer 三层图（S） |
| ②所有权 | 模板段 | D | `reflect.md` §10 安全审计生命周期一条 | 模板项当证据 | FieldOps 生命周期表（S） |
| ③拷贝次数 | 无 | A | `reflect.md` 无量化 | 未统计 | encode/decode 拷贝计数（M） |
| ④扩展点 | 2 处 | ✅ | `reflect.md:27`（`field.hpp:81-100` + `:213`） | — | — |
| ⑤objdump | 归档仅 1 行提及 | D | `docs/reports/asm-reflect.md` `grep -ci objdump`=1，无前后两组 | 归档当证据 | 编 bench 前后 objdump（M） |
| ⑥perf | 无 | E | 无 cachegrind/perf 记录 | 环境 | cachegrind Ir（M） |
| ⑦18 类 | 0 | A | `grep -c '18 类' reflect.md`=0 | 未建 | varint 编解码 18 类（M） |
| ⑧L1 | 逐 API 矩阵 | ✅ | `reflect.md` §9 | — | — |
| ⑨L2 | 1e6 | ✅ | `tests/reflect/test_reflect_crossplatform.cpp:1300` | — | — |
| ⑩L3 | 1e6 固定种子 | ✅ | 同上 `:1296` | — | — |
| ⑪L4 | ✅ | — | `tests/reflect/` 场景用例 | — | — |
| ⑫L5 | ✅ | — | `test_reflect_b4.cpp` 混合（`reflect.md:202`） | — | — |
| ⑬L6 变异 | 未做 | D | `reflect.md:191`「src 只读，无可变异」；`:205` 由 metrics/math 承担 | 只读约束 | 改坏 field offset（S，需授权 src） |
| ⑭CV+同窗 | 无 CV 数字 | B | `tests/bench/bench_reflect.cpp` 存在（samples=5 输出 CV），但报告无运行数字 | 有 bench 未跑 | 跑 5 轮记 CV+A/B（S） |
| ⑮2 库 | 仅 protobuf 1 库 | E | `tests/bench/bench_tools_industry.cpp`（含 reflect JSON vs protobuf；cmake 内注释「不进 CMake」） | 无平坦缓冲对照 | 加 flatbuffers 2 库×5 维（L） |

## 5. tools（缺口 8.5；未达标 13 项）

| 项目 | 现状 | 类型 | 证据 | 根因 | 修复路径 |
|---|---|---|---|---|---|
| ①分层图 | 无 | A | `docs/reports/t3/module/tools.md` 无图 | 未画 | fmt/strconv/bytes 依赖图（S） |
| ②所有权 | 模板段 | D | `tools.md` §6 审计生命周期一条 | 模板项当证据 | Buffer/stream 所有权表（S） |
| ③拷贝次数 | 无量化 | B | `tools.md:17` 只有扩展性；无拷贝计数 | 未统计 | Sprintf/Split 拷贝计数（S） |
| ④扩展点 | 0/2 处 | ✅ | `tools.md:17`；`streams.hpp:201-300`、`fmt.hpp:572` | — | — |
| ⑤objdump | 归档仅 1 行提及 | D | `docs/reports/asm-tools.md` `grep -ci objdump`=1 | 归档当证据 | 前后 objdump（S） |
| ⑥perf | 无 | E | `tools.md:150`「未跑 perf stat/callgrind，WSL2 无权限」 | 环境 | cachegrind（M） |
| ⑦18 类 | 0 | A | `grep -c '18 类' tools.md`=0 | 未建 | Atoi/Split 18 类（M） |
| ⑧L1 | API 21 缺口 | C | `tools.md:165`（21 个真实缺口） | 只补测未闭缺口 | 补 21 个 API 用例（M） |
| ⑨L2 | 1,188,001 次无源码对应 | B | `tools.md:264`；`grep -rn 1188001 tests/`=0 → **仅报告记录，未核** | 数字无原始输出 | 重跑并留日志（S） |
| ⑩L3 | 10 万固定种子 | B | `tests/tools/test_fmt.cpp:243`（seed 20261015）、`:270` 10 万 | 未标随机形态 | 明确随机域+种子表（S） |
| ⑪L4 | 场景薄 | B | `tools.md` §7 仅 fmt/strconv/bytes 示例 | 无真实业务场景 | 补 3 场景（M） |
| ⑫L5 | ✅ | — | `tests/tools/` 混合用例 | — | — |
| ⑬L6 变异 | 未做 | D | `tools.md:266`「本模块未做」 | 依赖他人变异 | 改坏 `Atoi` 边界（S） |
| ⑭CV+同窗 | 5 轮 CV 有、无 A/B | B | `tools.md:137` 表格；无同窗口 | 单窗口 | 双窗口 A/B（M） |
| ⑮2 库 | 混合 bench 非 5 维 | C | `tests/bench/bench_tools_industry.cpp`（zlib+protobuf 混测，手工编译） | 无 5 维/1.1× 口径 | 2 库×5 维×1.1×（L） |

## 6. encoding（缺口 8.5；未达标 11 项）

| 项目 | 现状 | 类型 | 证据 | 根因 | 修复路径 |
|---|---|---|---|---|---|
| ①分层图 | 无 | A | `docs/reports/t3/module/encoding.md` 无图 | 未画 | binary/base64/hex/csv 依赖图（S） |
| ②所有权 | 模板段 | D | `encoding.md` §6 审计生命周期一条 | 模板项当证据 | span/输出缓冲所有权表（S） |
| ③拷贝次数 | 无量化 | B | `encoding.md` §4 只有吞吐 | 未统计 | 编码往返拷贝计数（S） |
| ④扩展点 | 2–3 处 + CSV P1 | C | `encoding.md:17`、`:64`（CSV 分隔符 1 语义+3 硬编码，当前失效，`csv.cpp:251/283/303`） | 扩展点已被 P1 破坏 | 修 CSV 硬编码（M） |
| ⑤objdump | 无归档 | A | `docs/reports/asm-encoding.md` 不存在 | 从未做 | 前后 objdump（M） |
| ⑥perf | 无 | E | 无 cachegrind/perf | 环境 | cachegrind（M） |
| ⑦18 类 | 0 | A | `grep -c '18 类' encoding.md`=0 | 未建 | base64/hex 18 类（M） |
| ⑧L1 | ✅ | — | `encoding.md` §5 API 矩阵 | — | — |
| ⑨L2 | 1e6 | ✅ | `tests/encoding/test_stress.cpp:58`（kIterations=1000000） | — | — |
| ⑩L3 | 10 万 seed | ✅ | 同上 `:90`（20261127） | — | — |
| ⑪L4 | 场景薄 | B | `encoding.md:227` 4 MiB+分块慢流=2 个 | 真实场景 <3 | 补 CSV 审计/日志场景（M） |
| ⑫L5 | ✅ | — | `test_stress.cpp:121` 4 线程混合 | — | — |
| ⑬L6 变异 | 报告称红 13，无产物 | D | `encoding.md:228`（`hex.cpp:97` 改 `if(false)`→13 红）；仓库无补丁/日志 → **未核** | 记录未留证 | 重做变异并留 patch+日志（S） |
| ⑭CV+同窗 | 3 轮 11–22% | C | `encoding.md:87`（全 3 轮 CV 11–22%，剔除首轮 <7%）；`tests/bench/bench_encoding.cpp` 存在 | 3 轮当 5 轮 | 5 轮+预热（S） |
| ⑮2 库 | 无 | E | 无 vs Go encoding/base64 的 bench 文件 | 无第二库 | 加 Go+OpenSSL（L） |

## 7. compress（缺口 8；未达标 10 项）

| 项目 | 现状 | 类型 | 证据 | 根因 | 修复路径 |
|---|---|---|---|---|---|
| ①分层图 | 无 | A | `docs/reports/t3/module/compress.md` 无图 | 未画 | flate/zlib/gzip 三层图（S） |
| ②所有权 | 模板段 | D | `compress.md` §6 审计生命周期一条 | 模板项当证据 | Writer/Reader 所有权表（S） |
| ③拷贝次数 | 无量化 | B | `compress.md` §4 只有吞吐/热点 | 未统计 | 输入→窗口→输出计数（S） |
| ④扩展点 | 新增格式 5 处 | C | `compress.md:16`（`deflate_writer.hpp:206-210`、`deflate_reader.hpp:193`） | 无格式注册表 | 格式表收敛（M） |
| ⑤objdump | 归档 5 行提及、无前后 | D | `docs/reports/asm-compress.md` `grep -ci objdump`=5，无两组指令数 | 归档当证据 | 前后 objdump（M） |
| ⑥perf | 无 | E | 无 cachegrind/perf | 环境 | cachegrind（M） |
| ⑦18 类 | 0 | A | `grep -c '18 类' compress.md`=0 | 未建 | DEFLATE 18 类（M） |
| ⑧L1 | ✅ | — | `compress.md` §5 API 矩阵 | — | — |
| ⑨L2 | 1e6 | ✅ | `tests/compress/test_random.cpp:273` | — | — |
| ⑩L3 | 10 万 seed | ✅ | 同上 `:316`（20261127） | — | — |
| ⑪L4 | 场景薄 | B | `compress.md` §B 3 格式轮换；真实文件场景缺 | 场景 <3 | 补 gzip 文件/流场景（M） |
| ⑫L5 | ✅ | — | `test_random.cpp:359` 4 线程+慢消费者+截断 | — | — |
| ⑬L6 变异 | 红 1 | ✅ | `src/compress/deflate_reader.hpp:987`（CRC/ISIZE 改 `if(false)`→flip 红） | — | — |
| ⑭CV+同窗 | 未跑 5 轮 | A | `compress.md:63`「5 轮基线未做：无 bench 目标」；`grep bench_compress cmake`=0 | 无 bench 目标 | 先建 bench target+注册（M） |
| ⑮2 库 | 无 2 库对照 | E | `tests/compress/test_interop.cpp` 仅 gzip CLI/Python 互操作；`bench_gzip_crc.cpp` 单库 zlib（cmake:2148） | 无 zstd 对照 | vs zlib/zstd 2 库×5 维（L） |

## 8. hash（缺口 8；未达标 9 项）

| 项目 | 现状 | 类型 | 证据 | 根因 | 修复路径 |
|---|---|---|---|---|---|
| ①分层图 | 无 | A | `docs/reports/t3/module/hash.md` 无图 | 未画 | hash 抽象/算法/硬件路径图（S） |
| ②所有权 | 模板段 | D | `hash.md` §6 审计生命周期一条 | 模板项当证据 | Hasher 状态所有权表（S） |
| ③拷贝次数 | 无 | A | `hash.md` 无「N 次拷贝」 | 未统计 | 流式 update 拷贝计数（S） |
| ④扩展点 | 2 处 | ✅ | `hash.md:15`（`hash.hpp:278`、`crc32.hpp:157`） | — | — |
| ⑤objdump | 归档 0 objdump | A | `docs/reports/asm-reuse-hash.md` `grep -ci objdump`=**0** | 从未做 | SHA-NI/CRC 前后 objdump（M） |
| ⑥perf | 无 | E | 无 cachegrind/perf | 环境 | cachegrind（M） |
| ⑦18 类 | 0 | A | `grep -c '18 类' hash.md`=0 | 未建 | SHA-NI/PCLMUL 18 类（M） |
| ⑧L1 | ✅ | — | `hash.md` §5 API 矩阵 | — | — |
| ⑨L2 | 单轮 1 GiB | B | `hash.md:68`（1 GiB 流式单轮）；非 1e6 迭代 | 数据量当迭代 | 1e6 块迭代+checks（S） |
| ⑩L3 | 10 万 seed | ✅ | `tests/hash/test_hash_random.cpp:296`（seed 0x5eed…） | — | — |
| ⑪L4 | ✅ | — | `tests/hash/` 场景用例 | — | — |
| ⑫L5 | ✅ | — | `tests/hash/test_hash_stress.cpp` 并发/分块 | — | — |
| ⑬L6 变异 | 红 | ✅ | `src/hash/sha256.cpp:547`（尾块丢失→红） | — | — |
| ⑭CV+同窗 | 单轮无 CV | A | `hash.md:68`「未做 5 轮 CV」；无 bench 轮次源码 | 时间预算 | 1 GiB×5 轮 taskset（S） |
| ⑮2 库 | 仅 zlib 1 库 | E | `tests/hash/bench_crc32_hw.cpp`（zlib oracle+吞吐，独立编译） | 无 xxHash/OpenSSL | vs OpenSSL/xxHash 2 库×5 维（L） |

## 9. 汇总
- 未达标项：**85/120**（另 35 项 ✅）；与审计缺口 68.5 一致（❌ 52 + 🟡 33×0.5）。按主类型：**A 28｜B 16｜C 8｜D 19｜E 14**。
- 占比：A（没做）集中在 ①③⑤⑦⑭；D（误判）集中在 ②⑤⑬⑮；E（环境）集中在 ⑥⑮；C（超线）集中在 ⑭ 与 ④。
- **未核 3 处**：io ⑬（旧矩阵称变异 1,000,001 红，无产物）、tools ⑨（1,188,001 无源码/日志）、encoding ⑬（红 13 无 patch/日志）。这三处按审计判 ❌，若后续查到原始日志可各升 🟡。
- 最小闭环顺序（按性价比）：②⑤⑬（S，各模块半天内）→ ⑭（M，先修 bench 目标/预热）→ ⑥⑦（M，cachegrind+18 类表）→ ①③（M）→ ⑮（L，需外部库）。
- 未做：未构建、未跑任何测试/bench/objdump；所有审计表数字转引，未逐份核 asm 归档的「前后两组」。
