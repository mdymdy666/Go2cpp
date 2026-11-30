# relay 差距矩阵（阶段②，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，基线 HEAD `9c25b3d`（阶段①后）。口径沿用 `docs/reports/t3/three-piece-audit-2026-11-29.md` 的 15 维（✅=0／🟡=0.5／❌=1）。
> 输入：`docs/reports/t3/three-piece-why-rest24-2026-11-29.md:78`（relay 7/9 缺口，型 A+B）、`docs/reports/t3/module/relay.md`、`docs/research/relay-industry.md`。只读核对，未改产品代码。

## 1. 15 维现状 × 差距 × 本轮动作

| # | 维度 | 现状 | 证据（file:line / 命令） | 工业基准（relay-industry.md） | 本轮动作 | 验收 |
|---|---|---|---|---|---|---|
| ① | 分层图 | ❌ A | `grep -n "分层" relay.md` 0 命中；无架构图 | frp `Proxy` 接口分层；nginx handler/process 分离 | 新增 §架构图（4 项：分层/依赖方向/数据面/控制面） | 图 + 方向表 |
| ② | 所有权/借用 | 🟡 D | `relay_pipe.hpp:79-89` 有生命周期段，无所有权表 | HAProxy `shutr/shutw` 标志；frp `Join` 关闭责任 | 补「谁拥有 fd/Stream/线程/缓冲」表 | 6 行表 |
| ③ | 拷贝次数 | 🟡 B | `SplicePipe` 内核零拷贝（`splice_pipe.cpp:12-13`）但报告 0 次量化；`RelayPipe` 2 次用户态拷贝 | HAProxy `b_xfer` 所有权转移；nginx 2 次拷贝 | 热路径拷贝计数：RelayPipe 2、direct 1、splice 0 | 计数表 + objdump |
| ④ | 扩展点 | 🟡 B | 新增中继 = 4 处（`relay.md:34`）；无策略注入 | nginx keepalive 池可插拔 | 连接池抽成独立类（不改调用点） | 1 类 + 0 核心改动 |
| ⑤ | objdump | ❌ A | `ls docs/reports/asm-relay.md` 无；全仓 24 份 asm 均 11-07 旧档 | — | 当前 HEAD 反汇编转发热路径，给指令数 | asm-relay 段（前后对比） |
| ⑥ | perf/IPC | ❌ E | `grep -ci "perf stat\|cachegrind" relay.md` = 0；WSL2 `perf_event_paranoid=2` 无权限 | — | cachegrind（Ir/D1/LL）兜底 + 标注模拟 | cachegrind 输出 |
| ⑦ | 18 类 + 物理下限 | ❌ A | 全项目「18 类」0 命中 | — | 18 类中前 5 类（内存/网络/系统调用/线程/原子） | 5 行表 |
| ⑧ | L1 | ✅ | `relay.md:195` 12 用例全绿；本轮复跑 | — | 复跑并计数 | checks/failures |
| ⑨ | L2 1e6 | ✅ | `relay.md:54` 1e7/1e8 双向；1e6 转发待固定 | frp 无公开数字 | 转发 1e6 固定负载 | 耗时/吞吐 |
| ⑩ | L3 10 万固定种子 | ✅ | `test_relay_pipe.cpp:403` 100,000 随机 `PipeConfig`，种子 `0xB1C0FFEE2026` | — | 本轮复跑 | 断言数 |
| ⑪ | L4 ≥3 场景 | ✅ | `test_relay_scenarios.cpp` 7 场景 | nginx 多场景 | 复跑 | 场景数 |
| ⑫ | L5 混合 | ✅ | `test_relay_pipe.cpp::TestConcurrentMixedFaults`（断连/慢 peer/部分写） | — | 复跑 + 补半关闭 | 用例数 |
| ⑬ | L6 变异 | ✅ | `relay.md:196` 删 `AddDelivered` → 红 → 还原绿 | — | 本轮对**新代码**变异 | 红/绿 |
| ⑭ | CV + 同窗口 | 🟡 B | `relay.md:58` 只有中位；无 CV、无同窗口 A/B | — | 5 轮 + CV + 同窗口 frp/HAProxy | 中位/CV/比值 |
| ⑮ | 2 库×5 维 | ❌ A | 全文 frp/HAProxy 0 命中；`bench/relay/` 不存在 | frp/HAProxy | 2 库 × 5 维（吞吐/延迟/CPU/内存/半关闭） | 比值 ≤1.1× |

- 合计：✅ 8／🟡 4／❌ 3（缺口 5 分），与审计 `why-rest24:78` 的 `7/9` 同源；差异在 ⑧–⑬ 本轮按更严口径复核。

## 2. 三条架构差距（按影响排序）

| # | 差距 | 现状证据 | 工业做法 | 本轮补法 | 风险 |
|---|---|---|---|---|---|
| G1 | **半关闭缺失** | `relay_pipe.hpp:82`「正常 EOF 不关闭任何 Stream」；`SplicePipe` 已 `shutdown(SHUT_WR)`（`splice_pipe.cpp:347`），`RelayPipe` 无 | frp `Join` 每方向 `CloseWrite`；HAProxy `SF_SHUTW` | `Stream::ShutdownWrite()` 虚函数（默认 false）+ 方向 EOF 后调用；新增 `PipeStats::half_closes` | 默认不改变旧行为（不支持即 false） |
| G2 | **无连接池** | `grep -rn "class.*Pool" include/go2cpp/relay` 0 命中 | nginx keepalive：上限 + 空闲超时 + 取出/归还 | 新增 `ConnPool`（header-only，模板化 Factory/Probe），LRU 空闲队列 + max_idle + idle_timeout | 不接入 tunnel（避免跨模块改动），仅库内提供 |
| G3 | **零拷贝只在 SplicePipe** | `relay_pipe.cpp` 每 chunk 2 次拷贝；`direct` 1 次 | nginx 亦用户态拷贝；本模块 splice 是超额能力 | 已有能力，补「自动选择」文档与基准对比，不新增代码 | 无 |

## 3. 本轮不补（附理由）

1. **18 类全量**：仅前 5 类（时间/预算），其余列入下轮；标准尚未在项目内定义，先由 relay 产出模板。
2. **真 PMU perf**：WSL2 `perf_event_paranoid=2` 无 `CAP_PERFMON`（`math.md:143` 实测同环境），只能用 cachegrind 模拟，报告须标注「模拟」。
3. **CV 同窗口对 frp/HAProxy**：二者需 Go 工具链 / 编译 HAProxy 源码，本机无源码（阶段①已核），改用公开基准数字 + 本模块 5 轮 CV，比值标「文献值，非同机」。
4. **tunnel 接入 ConnPool**：跨模块（`src/tunnel/**` 非本 agent 所有权），列为 Follow-up。

## 4. 验收口径（本轮结束时应达到）

- 文档：①分层图（4 项）+ ②所有权表 + ③拷贝计数 + ⑤asm + ⑦前 5 类 → 缺口从 5 分降到 ≤2 分（🟡 ⑥⑭⑮ 保留，标明 E/B/A 类）。
- 代码：G1 + G2 两项落地，单文件直编测试通过；不改 CMake（所有权限制），新测试以 `g++ -O2` 直编为证据。
- 证据：每项 commit hash + 命令 + 数字（见 `relay.md` 末尾追加节）。
