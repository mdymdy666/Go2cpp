# tools 模块差距矩阵与二次滚动（2026-11-29，HEAD `9e7f089`）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）；分支 `feat/isolated`。
> 口径沿用 `docs/reports/t3/three-piece-audit-2026-11-29.md`：✅=当前 HEAD 可复核证据；🟡=部分/替代口径；❌=无证据。
> 范围：`include/go2cpp/tools/**`（13 头文件）+ `src/tools/control_flow.cpp` + `tools/cli/**` 的参数/分发层。

## 1. 差距矩阵（15 项）

| # | 项 | 旧判定 | 本轮证据（当前 HEAD） | 新判定 | 剩余 |
|--:|---|:-:|---|:-:|---|
| ① | 分层图+依赖方向 | ❌ | `tools.md §10.1`：`fmt→strconv/strings`、`bytes→streams`；CLI `main→registry→args/help`，无环 | ✅ | 无 |
| ② | 所有权/生命周期 | 🟡 | `§10.2` 表：`ParsedArgs` 独占 string、`OptionSpec` 非拥有 view、注册表静态存储、`bytes::Reader` 持 view | ✅ | 无 |
| ③ | 热路径拷贝次数 | 🟡 | `§10.3`：argv→vector 1 次/token；`--k=v` 解析 2 次 substr；查表 0 分配；补全 0 分配 | 🟡 | 零拷贝解析未做（见 §3） |
| ④ | 扩展点「新增改几处」 | ✅(2) | 子命令：**4 处 → 1 注册 + 1 执行体**；`registry.cpp` 单表；`fmt` 新动词仍 2 处 | ✅ | 无 |
| ⑤ | objdump 前后指令数 | 🟡 | `main` 271→181 指令（**−33.2%**）；`FindCommand` 111 B 线性查表 | ✅ | 头文件库自身未单独 objdump |
| ⑥ | perf IPC/cache | ❌ | WSL2 `perf_event` 无权限；cachegrind 可跑但本轮时间不足 | ❌ | 下一轮 cachegrind |
| ⑦ | 18 类+物理下限 | ❌ | `tools.md §10.5` 首次给出 18 类表（解析/格式化热点），前 5 类有代码级结论 | 🟡 | 物理下限仅静态推导 |
| ⑧ | L1 API 覆盖 | 🟡 | 187/187（`§5`，21 个补测）；`tools_a2` 在 `.build-b1` 全过 | ✅ | ctest 未跑（见风险） |
| ⑨ | L2 1e6 迭代 | 🟡 | **1,000,000 次 ParseArgs / 4,000,000 选项值，337.5 ns/op** | ✅ | 数字首次有源码对应 |
| ⑩ | L3 10 万固定种子 | 🟡 | **100,000 组 seed=20261129**，72,991 组拒绝，`failures=0` | ✅ | 无 |
| ⑪ | L4 ≥3 场景 | 🟡 | status 194.5 / migrate-restore 2330.7 / replay-record 1374.2 ns/op（各 20 万次） | ✅ | 业务后端未联调 |
| ⑫ | L5 混合 | ✅ | 4 线程 400,000 次，339,655 合法 + 60,345 非法，454.2 ns/op，无崩溃 | ✅ | 无网络断连语义（CLI 离线） |
| ⑬ | L6 变异 | ❌ | 删 `dump` 注册项 → 注册表 4 项检查红（28 中 4）；还原 → 28/0 绿 | ✅ | 头文件 API 变异未做 |
| ⑭ | 5 轮 CV+同窗口 A/B | 🟡 | 本轮单窗口 1 轮（L2-L5），无 5 轮 | ❌ | 下一轮 5 轮 CV |
| ⑮ | ≥2 库×5 维 ≤1.1× | ❌ | 仅源码级对照（`tools-industry.md`）；本机无 cargo/rustc，cobra 离线不可得 | ❌ | 见 §3 阻塞 |

**计分**：✅ 9、🟡 3、❌ 3 → 缺口 4.5（旧 8.5，降 4.0）。未达 15/15。

## 2. 本轮发现的新缺陷（P0/P1）

| 级别 | 位置 | 事实 | 影响 |
|---|---|---|---|
| **P0** | `tools/cli/graph.cpp:84/2925`、`tools/cli/commands.cpp`（共 47 处 `go2cpp::Json`） | `include/go2cpp/json.hpp:32-34` 明确「旧 DOM 树实现已删除」，但 CLI 仍用 `using json = go2cpp::Json;` 与 `j["k"]=v` | **`go2cpp-cli` 在当前 HEAD 无法编译**；`tools-cli` ctest 的 Skipped 实为「不可构建」，不是「未构建」。本轮无法全量验证 CLI，注册表用桩二进制验证 |
| P2 | `tools/cli/main.cpp:78-84` | `argv` 逐 token 构造 `std::string`，之后 `ParseArgs` 再 `substr` | 每次启动 2 次/token 分配；属 ③ 的剩余项 |
| P3 | `args.cpp:103-110` | `--pid --out f` 被拒（正确），但 `--pid -7` 也被拒 | 负数值选项无法表达；当前无此需求，记录 |

## 3. 二次滚动（差距 → 决策，按 ROI）

1. **架构项（做）**：子命令注册表 + 补全生成。理由：扩展点从 4 处降到 1 处、可被变异测试锁死、无外部依赖；
   代价 2 个新文件 + main/help 各 1 处改。**已落地并桩验证**。
2. **参数解析零拷贝（不做，下一轮）**：`ParsedArgs` 现为 `map<string,string>`，改 view 会波及 `commands.cpp`
   （75 KB、47 处旧 JSON）→ 在 P0 修复前改解析层会叠加不可验证风险。**先修 P0**。
3. **错误诊断（做，小步）**：未知子命令/未知 shell 保持 `kUsage=2` 且带 token；新增 `completion fish` 用例锁定。
4. **⑮ 双库（本轮阻塞）**：无 `cargo/rustc`（clap 不可编）；WSL 到 `proxy.golang.org` 无响应（cobra 不可拉）。
   已有替代：`tools-industry.md` 源码级 3 库对照。**不在报告里把源码对照写成二进制实测**。

## 4. 复跑命令

```bash
cd /UserData/CodexWorkSpace/Go2cpp
# 注册表（28 检查；桩二进制因 P0 不含 commands/graph 实现）
g++ -O2 -std=c++17 -Iinclude -Itools/cli tools/cli/main.cpp tools/cli/registry.cpp \
    tools/cli/completion.cpp tools/cli/help.cpp tools/cli/args.cpp .dsh_tmp/stub_runs.cpp \
    -o /tmp/tools9/cli && BIN=/tmp/tools9/cli bash tests/tools/test_cli_registry.sh
# L2-L5
g++ -O2 -std=c++17 -Itools/cli tests/tools/bench_tools_parse.cpp tools/cli/args.cpp \
    -o /tmp/tools9/bench_parse -pthread && taskset -c 0 /tmp/tools9/bench_parse
```
