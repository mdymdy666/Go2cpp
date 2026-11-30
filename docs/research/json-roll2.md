# json 二次滚动：逐项回代码复核（③，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 /UserData/CodexWorkSpace/Go2cpp，HEAD 507ac1d。目的：把 rest24 的「未达标」按代码重判类型（A 没做/B 证据不足/C 超线/D 口径偏差/E 环境），修正文档误判。
> 只读：src/json、include/go2cpp/json、tests/json、docs/reports/t3。未改代码。

## 1. 逐项复核（8 个未达标项）

| 项 | rest24 判定 | 复核证据（file:line） | 重判 | 说明 |
|---|---|---|---|---|
| ① 分层图 | ❌ A | docs/modules/json.md 仅 API/用法；无分层节 | ❌ A 成立 | 本轮补图（写 reports 侧，docs/modules 非本 agent 可写）|
| ② 所有权 | 🟡 D | document.hpp:252-265 SetAllocator（借用、必须活得久）；document.hpp:568-611 五池单 arena；core/text.hpp:55-81 Text::Borrow/view | 🟡 B（文档缺，不是实现缺）| 实现已有明确 owner/borrower，只缺契约表；本轮补表 |
| ③ 拷贝次数 | 🟡 B | parser.hpp:676-691 无转义直接 Text::Borrow（0 拷贝）；parser.cpp:111 ParseStringSlow 写 strings_ 池（1 次）；sax.hpp:ParseStringToken 无转义返回输入视图；writer.cpp WriteString 直接 append 到输出 | 🟡 B 成立（可量化）| 本轮补 4 路径计数表；dump 输出本身就是 1 次必要拷贝 |
| ④ 扩展点 | ✅ | config.hpp:143-159 三 Policy；parser.hpp:1408 using Parser；新增配置 2-4 处 | ✅ 维持 | 无需动作 |
| ⑤ objdump | 🟡 D（旧档） | ls docs/reports/t3/asm-json.md → 不存在；全仓 objdump json 0 命中 | ❌ A（不是旧档，是根本没有）| rest24 判 🟡 偏宽；本轮补 asm-json.md |
| ⑥ perf/IPC | 🟡 C | l1-evidence-2026-11-28.md:18-20 有 json 总 Ir 5,698/op（44,063 parse + 20,000 serialize 合计），未分 parse/dump | 🟡 B（有数据但粒度粗）| 本轮 cachegrind 分路径 |
| ⑦ 18 类+下限 | ❌ A | grep "18 类" 全仓仅审计报告自身 | ❌ A 成立 | 本轮建表（前 5 类实测）|
| ⑫ L5 混合 | 🟡 | tests/json/test_scenarios.cpp 已有 4 线程 + 慢流 + 截断（b-phase-gap-matrix:25）；但混合 parse+dump+SAX+NDJSON 未同轮 | 🟡 成立（场景已有，混合缺）| 本轮补混合压测 |
| ⑮ 2 库×5 维 | ❌ A | tests/bench/bench_json_vs_industry.cpp（RapidJSON parse+dump，含 5 轮/CV）；tests/bench/bench_json_vs_simdjson.cpp（simdjson parse）| ❌ 口径偏差：2 库存在、5 维未成矩阵 → D | rest24 判「只有单库」不准确；本轮补 5 维矩阵 |

## 2. 重判汇总

- 8 项 → **A 类 3**（①⑤⑦）、**B 类 3**（②③⑥）、**D 类 1**（⑮）、**🟡 场景 1**（⑫）。rest24 记 A+D 为主，实际 B 类占 3/8：多数是「有实现/有数据，缺证据组织」，不是从零开发。
- 对工作量影响：②③⑥⑮ 是「写表/补跑」，S；①⑤⑦ 是「新建交付物」，M。dump 1.292× 独立于这 8 项，仍是唯一数值超线。

## 3. 二次滚动决策

1. **先修数值**：dump WriteString 逐字节 push_back → SSE2 批量扫描 + 整段 append（writer.cpp，非公共头）。目标 ≤1.1×；若物理下限仍超，给下限论证。
2. **再补证据**：objdump 两路径、cachegrind 分路径、18 类表、2 库×5 维、混合压测。
3. **不动 parse**：parse 0.328×/0.697× 已领先，改它只增加回归风险。

## 4. 未核项

- ⑤ 的「前后对比」需在改动前后各跑一次 objdump；本轮以「改前 = HEAD 507ac1d、改后 = dump 优化 commit」两组数字给出。
- ⑥ IPC 无真 PMU，用 Ir + 分支数（cachegrind --branch-sim=yes）近似，报告标注「模拟」。
