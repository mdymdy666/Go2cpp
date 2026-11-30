# app 差距矩阵（阶段②，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树 `/UserData/CodexWorkSpace/Go2cpp` @ `2edb520`（feat/isolated），**不是** `E:\CodexWorkspace\Go2Cpp`。
  基线口径：`three-piece-why-rest24-2026-11-29.md:84`（app 6/8，`1❌2🟡3❌4🟡5🟡6🟡7❌15❌`），逐维回代码核。
- 读法：只读 `src/app/**`、`include/go2cpp/app/**`、`tests/app/**`；未改代码。行号为当前 HEAD。

## 1. 逐维矩阵（15 维，✅/🟡/❌ 沿用审计口径）

| # | 维度 | 判定 | 代码/文档证据（file:line） | 根因（A/B/C/D/E） | 本轮动作 |
|---|---|---|---|---|---|
| ① | 分层图+依赖方向 | ❌ | 无 app 分层图；`docs/modules/app-framework.md` 只有组件说明；gateway 依赖 `network/http.hpp`+`network/socket.hpp` 仅在 gateway.hpp:6-7 文字提及 | A：从未画 | ⑤ 补「连接→解析→匹配→中间件→转发」分层图 + 方向表 |
| ② | 所有权/借用契约 | 🟡 | `RouteEntry` 用 `shared_ptr` + `weak_ptr` 回调（`gateway.cpp:729/821`）已隐含所有权，但无表；`Request&`/`Response&` 借用边界未文档化 | D：把生命周期当所有权 | ⑤ 补 6 行所有权表（谁持有/谁借用/何时失效） |
| ③ | 拷贝次数 | ❌ | 每请求：`Request request = original`（`:934`）、`const std::string path = request.path()`（`:942`）、候选 routes vector（`:846-853`）、`SnapshotMiddlewares()` 整个 vector 拷贝（`:990-993`）、`PathParams` 是 `unordered_map`（`:708`）、tail `std::function`（`:945`） | A：从未量化 | ④ 路由索引 + 借用快照；⑤ 量化「每请求堆分配次数/字节」 |
| ④ | 扩展点计数 | 🟡 | 中间件：`Use` 是唯一入口（hpp:428）；内置 3 个在 `Create` 硬编码装配（cpp:1561-1570）→ 新增内置件改 **4 处**；路由类型 3 种固定（`Kind`，cpp:678）；`Matcher`/`Resolver`/`Handler` 各 1 处注入 | B：有注入点但无「改几处」账 | ④ 中间件注册表：新增内置件 **1 处**；⑤ 计数表 |
| ⑤ | objdump 指令数 | 🟡 | 无 `asm-app.md`；`app.md:158` 只有 873 Ir/帧（callgrind，非 objdump）；`Match` 路径从未反汇编 | D：旧口径替代 | ⑤ 对 `Dispatch`+`Match` 出 objdump 指令数（当前 HEAD） |
| ⑥ | perf/IPC/cachegrind | 🟡 | `app.md:158` 仅帧编解码 873 Ir/帧；WSL2 `perf_event_paranoid=2` 无 PMU；路由匹配无 Ir 数据 | E+B | ⑤ 用 callgrind/cachegrind 补路由匹配 Ir/请求 |
| ⑦ | 18 类对照+物理下限 | ❌ | 全仓「18 类」0 命中（审计已核）；app.md 仅 §9 逐 API 矩阵，无 18 类 | A | ⑤ 补 18 类表前 5 类（HTTP 解析/路由匹配/中间件链/JSON 配置/转发）+ 物理下限推导 |
| ⑧ | L1 测试量 | ✅ | `app.md:19` 13 个 ctest/100%、app_test_a2 214,597 checks；本轮复跑见 ⑤ | — | 复跑记录 |
| ⑨ | L2 1e6 | ✅ | `app.md` KV 1e6/757,056 ops/s | — | — |
| ⑩ | L3 10 万固定种子 | 🟡 | 现有 L3 用例（stream_table/realtime）有固定种子但规模/记录分散 | B | ⑤ 路由匹配 10 万固定种子（种子 42） |
| ⑪ | L4 ≥3 场景 | ✅ | test_gateway 覆盖路由/中间件/Resolver/热更新/转发/超时/502/健康（`test_gateway.cpp:414` main） | — | — |
| ⑫ | L5 混合 | ✅ | `app_test_load.cpp` 混合负载（ctest app_load，900s 超时） | — | — |
| ⑬ | L6 变异 | 🟡 | app.md 有变异记录但不在本轮 HEAD；未做「索引替换路由表」变异 | B | ⑤ 变异：索引建错（静态桶漏 method）→ 红 → 还原绿 |
| ⑭ | 5 轮 CV+同窗口 | 🟡 | app.md:18 仅两轮 CV 1.805%/1.123%，无同窗口 A/B | B | ⑤ 5 轮 taskset + 对照同窗口 |
| ⑮ | ≥2 库×5 维 | ❌ | 唯一对照是 framecodec（同库内实现）1.947×；无 Express/Gin 对照 | A | ⑤ Gin 路由树真源码对照（无 node，Express 记未做） |

## 2. 关键差距的代码级拆解（③ 拷贝次数）

每请求固定开销（静态路由命中、无参数）：

| 序 | 位置 | 分配 | 说明 |
|---|---|---|---|
| 1 | `Dispatch`:934 `Request request = original` | 1 次深拷贝 | 头部 map/vector + target/body 全拷贝；转发路径还需再拷一次（`Forward`:1062 `Request outgoing = request`） |
| 2 | `Dispatch`:942 `const std::string path = request.path()` | 1 次 string | `path()` 返回 `std::string`（`network/http.hpp:159`），只为比较 health 路径 |
| 3 | `Match`:846-853 `candidates` | 1 次 vector + N 次 shared_ptr 引用计数 | 先全表按 method 过滤 |
| 4 | `Match`:856 `stable_sort` | O(N log N) 比较 | 每次请求重排，注册期即可定序 |
| 5 | `MatchPath` Param: `SplitPath`（`:66`） | 1 次 vector<string_view> | 参数路由才走 |
| 6 | `MatchPath` Param: `(*params)[name] = string(seg)` | 每参数 1 次 string + map 节点 | `PathParams=std::map`（`gateway.hpp:287`，`:708` 处每请求构造） |
| 7 | `Dispatch`:943 `SnapshotMiddlewares` | 1 次 vector + M 次 function 拷贝 | 每请求做一次读锁快照 |
| 8 | `Dispatch`:945 `std::function tail` + 每个 Next lambda | ≥1 次 | `InvokeChain` 递归构造 Next |

结论：静态路由 + 3 中间件的请求，**≥7 次堆分配、2 次 Request 深拷贝**。目标：索引替换后
降到 **≤3 次**（Request 1 次 + 响应 1 次 + 参数表 0 次），并在 ⑤ 用计数器验证。

## 3. 本轮范围与不做项

- 做：④ 路由索引（静态哈希 + 参数段数桶 + 通配前缀）、中间件注册表、配置事务性热重载；⑤ objdump/L1/L2/L3/L4/L6/18 类前 5/Gin 对照/拷贝计数。
- 不做（理由）：Express 原生基准（WSL2 无 node，安装 node 20 需网络+~30MB，超本轮预算）；真 PMU（`perf_event_paranoid=2` 无权限，仅 cachegrind 替代）；10 万随机路由表生成器（本轮用固定种子 42 的合成表，等价规模）。
