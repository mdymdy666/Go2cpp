# json 九阶段差距矩阵（②，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 /UserData/CodexWorkSpace/Go2cpp，HEAD 8c7ec50（① 提交后）。口径：15 项 × 现状/目标/差距/动作/量/验收；✅ 已达标、🟡 半缺、❌ 全缺。
> 输入：three-piece-audit-2026-11-29.md:45（json 5.5/8）、three-piece-why-rest24-2026-11-29.md:86、module/json.md（2026-11-18 巡检）。

## 1. 15 项差距

| 项 | 现状 | 目标 | 差距 | 本轮动作 | 量 | 验收 |
|---|---|---|---|---|---|---|
| ① 分层图 | ❌ 只有 API 用法（docs/modules/json.md），无图 | 分层图 + 依赖方向表 | 全缺 | docs/modules/json.md 增「分层与依赖」节（仅读权限外？本轮写 reports 侧）| S | 图覆盖 config/scanner/parser/DOM/writer/SAX 六层 + 箭头方向 |
| ② 所有权 | 🟡 只有生命周期审计 | 所有权/借用契约表 | 契约未成表 | 本轮补契约表：Document 拥有 arena；Text::Borrow 借用输入；Value 句柄弱引用；SAX view 仅回调内有效 | S | 表 6 行，每行 owner/borrower/寿命 |
| ③ 拷贝次数 | 🟡 未量化 | parse/dump 热路径拷贝计数 | 0 计数 | 打点 + 论证：无转义 string 零拷贝（Borrow）、转义 1 次入池、键视图借用、dump 1 次输出 | M | 表 4 路径 × 拷贝数，与 file:line 对应 |
| ④ 扩展点 | ✅ 2–4 处 | ≤ 3 处 | 0 | 复核 config.hpp:143-159 / parser.hpp:1408 | — | 无新增跨 .cpp 改动 |
| ⑤ objdump | 🟡 无 asm-json | parse/dump 前后指令数 | 全缺 | objdump -d 统计 Parse 入口/Write 入口指令数 + 关键函数尺寸 | M | 两路径指令数 + 函数字节数，落 asm-json.md |
| ⑥ perf/IPC | 🟡 有 cachegrind（l1-evidence:18） | Ir/D1/LL + IPC | 缺 dump 路径 | cachegrind 跑 parse/dump，取 Ir/D1/LL，IPC 用 Ir/指令估算 | M | 两路径 3 指标 + 说明（无 PMU） |
| ⑦ 18 类+下限 | ❌ 全缺 | 18 类对照 + 物理下限 | 全缺 | 建 18 类表（DOM/SAX/NDJSON/转义/数字/错误/深嵌套/并发…），先做前 5 类 + 物理下限公式 | L | 表 18 行（本轮前 5 行实测）+ 下限公式 |
| ⑧ L1 | ✅ 19/19 ctest、1,008,438 checks | 全过 | 0 | 复跑 json 测试 | — | ctest 19/19 |
| ⑨ L2 1e6 | ✅ 1e6 小对象 0.037 s | 1e6 | 0 | 复跑 | — | 1e6 parse 成功 |
| ⑩ L3 10 万 | ✅ cross-check 100,000/100,000 diffs=0 | 10 万固定种子 | 0 | 复跑 | — | diffs=0 |
| ⑪ L4 场景 | ✅ 4 场景（examples/minimal/json + test_scenarios） | ≥3 | 0 | 复跑 | — | 场景输出一致 |
| ⑫ L5 混合 | 🟡 混合弱 | parse+dump+SAX+NDJSON 混合负载 | 缺并发混合 | 新增混合压测（4 线程 parse/dump + NDJSON） | M | 混合 test 通过 + 耗时 |
| ⑬ L6 变异 | ✅ 已有（parser.cpp:94 红 10 → 绿） | 本轮再变异 1 处 | 0 | 变异 WriteString 转义分支 | S | 红→绿输出 |
| ⑭ CV+同窗口 | ✅ 5 轮 CV 2.66%/4.53% | CV≤5% + 同窗口 | 0 | 本轮 5 轮同窗口 ABBA | — | 两库交替 5 轮 |
| ⑮ 2 库×5 维 | ❌ 只有单库零散对照 | 2 库（RapidJSON/simdjson）× 5 维 | 缺 5 维矩阵 | 补矩阵：吞吐 ns/op、CV、峰值 RSS、Ir、正确性（round-trip/cross-check） | L | 2×2×5 表 + 每格数字 |

## 2. 本轮（阶段 1–4 + ⑤）执行子集

1. ① 调研：docs/research/json-industry.md ✅（8c7ec50）。
2. ② 本文件 ✅。
3. ③ 二次滚动：docs/research/json-roll2.md（逐项回代码核，修 D 类误判）。
4. ④ 开发（1 项 1 commit）：dump WriteString SSE2 批量（目标 ≤1.1×）；SAX 字符串 SSE2 扫描（NDJSON）。
5. ⑤：架构自检 6 项 + objdump 两路径 + L1/L2 + L3/L4 复跑 + L5 混合 + L6 变异 + 18 类前 5 + 2 库×5 维。
6. 报告：docs/reports/t3/module/json.md 追加「九阶段」节；矩阵仅 json 行。

## 3. 风险

- dump 1.292× 若优化后仍 >1.1×：用「物理下限」论证（输出字节数 = 输入量级，memcpy 下限 + 转义字节），并给优化前后比值。
- simdjson 只支持 parse（无 dump），2 库×5 维中 dump 列只有 RapidJSON；以「simdjson parse + RapidJSON parse/dump」补齐并在表注说明。
- WSL2 无 PMU（perf_event_paranoid=2）：⑥ 用 cachegrind 模拟，标注非真 PMU。
