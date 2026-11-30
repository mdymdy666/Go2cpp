# app 二次滚动（阶段③，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树 `/UserData/CodexWorkSpace/Go2cpp` @ `33cccee`（② 提交后），分支 feat/isolated。
- 目的：逐条复核 ② 的判定，把「凭印象」的条目压成可复现证据，并锁定 ④ 的三项改造顺序与验收。
- 复核方法：只读代码 + `grep`/`ls`；不改源码。

## 1. 六条复核

| # | ② 原判定 | 复核结论 | 证据 | 处理 |
|---|---|---|---|---|
| 1 | ⑩ L3 🟡（规模/种子分散） | **修正为 ✅** | `tests/app/app_test_a2.cpp:56 kRandomSeed=0xA2C0FFEE2026`，`:181 std::mt19937_64 rng(kRandomSeed)`，`:341` 打印 seed/ops；1e6 KV 消息即 L2/L3 同源固定种子 | 矩阵 ⑩ 改 ✅ |
| 2 | ③ 每请求 ≥7 次堆分配 | **修正口径：≥5 次「确定」分配** | `std::function`（libstdc++ SBO 16B）与 `Next` lambda 是否堆分配取决于捕获大小（`[&middlewares, index, &request, &response, &tail]` = 4 引用 = 32B → 会分配）；不计入「确定」；确定项：`Request` 深拷贝 ×2（`:934`/`:1062`）、`candidates` vector（`:846`）、`SnapshotMiddlewares` vector（`:990`）、`PathParams` map 节点（参数路由） | ⑤ 用 malloc 计数实测，不用估算 |
| 3 | ④ 新增内置中间件 4 处 | **修正为 4 处 → 注册表后 2 处**（工厂实现 + 注册行），不是 1 处 | hpp 工厂声明 1、Config 字段 1、cpp 工厂实现 1、`Create` 装配 1（`gateway.cpp:1561-1570`）；注册表把「声明+Config 字段+装配」压成 1 行注册，工厂实现仍必须写 | 同步修正 `app-industry.md` §4 表 |
| 4 | ⑤ 无 `asm-app.md` | **确认** | `ls docs/reports/t3/asm-app.md` → No such file | ⑤ 本轮产出 |
| 5 | ② 所有权未文档化 | **确认**；但已有防循环证据 | `gateway.cpp:819 const std::weak_ptr<RouteEntry> weak_entry = entry` + `:821` 回调 `weak_entry.lock()`；`RouteEntry` 由 `Impl::routes` 独占 `shared_ptr`，handler 持 weak → 无环 | ⑤ 写所有权表 6 行 |
| 6 | ⑮ 无 Express/Gin 对照 | **确认**（但非 0 文档级证据） | `grep -i "gin\|express" docs/reports/t3/module/app.md` 仅命中 `logging` 单词中的 `gin`，无框架对照 | ⑤ Gin 真源码对照；Express 无 node 记未做 |

## 2. 决策：④ 改造顺序与验收（一项一 commit）

| 序 | 改造 | 验收 |
|---|---|---|
| A | 路由索引：静态路由 `method × path` 哈希 O(1)；参数路由按段数桶；通配按 prefix 长度降序；Custom 线性。注册期维护，读锁下零拷贝查询 | `app_test_gateway` 全绿（含 404/优先级/热更新覆盖）；`app_gateway` 压测 checks 不降；L1 1e6 路由匹配 bench 有数 |
| B | 中间件注册表：`MiddlewareRegistry` + `Config::middleware_names`；内置 3 件注册 3 行 | 新增内置件处数 4→2（文档 + `grep -c` 证）；顺序仍为 日志→限流→鉴权；`app_test_gateway:587` 洋葱顺序不变 |
| C | 配置事务性热重载：`LoadConfig(json, ReloadMode)`，`replace` 模式先构建后原子交换，失败保留旧表；`config_version` 计数 | 新测试：非法配置 replace 后旧路由仍 200；合法 replace 后旧路由 404；版本号 +1 |

风险与回滚：
- 索引与 `routes` 必须同锁维护（写锁改两者，读锁查索引）——读多写少，符合现有 `shared_mutex`。
- 若索引引入行为差异（同类内 priority/order、同名覆盖），以 `app_test_gateway` + 新增 12 条断言兜底；单 commit 可 revert（A 与 B/C 独立）。
- 不动 `Request`/`Response` 公共头（`network/http.hpp` 属他人模块），Dispatch 改按值仅在 `gateway.cpp` 内部。

## 3. 不做的复核项

- ⑥ 真 PMU：`perf_event_paranoid=2` 已多次实测无权限（E 类），本轮继续用 callgrind + objdump 指令数。
- Express 原生基准：WSL2 无 node；安装需网络且超预算 → 只用 Gin 真源码树 + 同规模合成表，报告写明「1 库×5 维」而非 2 库。
