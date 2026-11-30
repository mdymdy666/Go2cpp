# T1.3 性能热点汇总（大任务 3，2026-11-17）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 历史报告：文中 `Channel` 为旧名（现 `ContextChannel`），`FastChannel` 现名 `Channel`。

> 目标（用户）：「性能接近汇编的物理下限」。本汇总覆盖 4 个热点 + 与历史/工业对照，
> 给出「已到下限 / 接近 / 有空间 / 不做」的明确判定，避免无收益优化。

## 1. 四热点总表

| 热点 | 指标 | 本轮（5 轮中位） | 历史对照 | 与下限距离 | 判定 |
|---|---|---:|---|---|---|
| **channel SPSC 单线程** | ns/op | **1.05** | — | ≈3–4 CPU 周期（ring 指针更新），**已到物理下限** | ✅ 无需优化 |
| channel FastChannel 单线程 | ns/op | **4.60** | SPSC 的 4.4× | 多生产者 CAS/原子 head-tail 的必要成本 | 🟡 候选「无竞争快路径」（M，需并发证明） |
| channel SPSC 双线程 | ns/op | 27.00 | — | 跨核 cache line 迁移，不可消除 | ✅ 硬件成本 |
| **fiber 切换** | ns/switch | **189.9** | 2026-10-21：~500（**2.6× 改善**） | 「纯 resume/suspend 100–200 ns」区间上沿 | 🟡 剩 <50ns 空间，风险高 → 不做 |
| 线程切换 | ns/switch | 28,105 | ~28.6 µs（持平） | OS 调度器成本 | ✅ 不可优化 |
| **network N1 静态文件** | go2cpp/nginx 比值 | **1.065** | 2026-11-14：1.114（未达标） | 目标 ≤1.10 | ✅ 本轮达标（原因未归因，待低负载复核） |
| network 解析 | ns/请求 | 306.82 | 2026-11-14：276 | — | ✅ 负载差异，待复核 |
| **JSON 反序列化** | ns/op | **138.22** | 2026-11-05：873.1（**6.3× 改善**） | simdjson ~100 ns 量级 | ✅ 合理区间 |
| JSON 序列化 | ns/op | 231.95 | 261.8（1.13×） | 非瓶颈 | ✅ 记录 |

## 2. 结论

1. **4 个热点全部有「5 轮中位 + CV<5% + 绑核 + 历史/工业对照」证据**（报告：
   t1-asm-limit-channel / switch / network / json）；
2. **已到物理下限**：channel SPSC 单线程（1.05 ns）、线程切换（28 µs 是 OS 成本）；
3. **接近下限**：fiber 切换 190 ns（2.6× 改善后剩 <50ns 且风险高——不做）；
4. **达标但原因未归因**：network N1 1.065（改善 4.9pp，需低负载复核）；
5. **唯一有明确优化空间**：FastChannel 单线程 4.6 ns（无竞争快速路径，M，需 select/close 并发证明）；
6. **不做**：channel 架构级全无锁化（前人评估放弃，`channel.hpp:1192-1196`）。

## 3. 未做（如实）

- 四个热点的 **objdump 逐指令对比**未做（历史只在 metrics-ledger M01b 留过 kWouldBlock 反汇编证据）；
  如需「汇编级物理下限」的更强证据，下一轮可补 resumed/suspend、Parser::Parse、TrySend 的 objdump 片段；
- 工业对照仅 network 有 nginx（1.24.0 同机）；channel/JSON 的「工业对照」为历史数字（Go chan /
  nlohmann），非同窗口复跑。
