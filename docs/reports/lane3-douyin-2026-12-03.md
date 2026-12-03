# 线 3 · 抖音 P3 收尾与回归口径修正（2026-12-03）

**HEAD** `64feea12`（开工 `874061d3`）；提交 `0f0b2fe1`（H10 验收脚本）、`64feea12`（viewers 口径）。30160/30110/30170/30097 独立端口 + DB 副本，未动 live/demo 与 30080。

## 本轮结论
**四项验收全绿**：fuzz `state_issues=0`、H10 `31/0`、viewers `15/0`、concurrency `28/0`；P3 产品实现无需改动，缺口在验收脚本。

## 核心判断
- **是 P3 不是 P1**：只影响本机「已看」去重的跨账号/游客一致性与验收可信度，表现是推荐重复；不碰登录/播放/推流/HLS 可见性主链路，无数据泄露或越权。
- 修脚本不修 `app.js`：`1bb46c94` 的 per-uid key 已正确，首跑 `30/4` 源于 B 段快照过期 + C 段判据在确定性推荐流下不可达。
- viewers 用精确 `==3/==2` 而非 `>=`；GMP SSE 不补——全前端 `EventSource` 0 命中，弹幕/私信均轮询（`static/app.js:3291`、`static/app.js:3406`），`/api/live/:id/events` 无调用方（`server/gmp_http_server.cpp:217`）。

## 本轮拆解
| 任务 | 负责 | 状态 |
|---|---|---|
| fuzz 复跑 / H10 P3 / viewers 口径 / concurrency 回归 | 本 agent | 全部完成 |

## 验收（我亲自跑）
- `fuzz_human.py --rounds 10 --actions 100` → `runtime_failures=0 state_issues=0 FAILURES=0`（1000 行为，4xx=140 均预期内）
- `verify_h10.py` → `checks=31 failures=0`（首跑 `30/4`；变异 seenKey 全局 → `25/11`）
- `verify_live_viewers.py`（30170 副本）→ `checks=15 failures=0`（变异 `==2` → `A6` 红 `15/1`）
- `verify_live_concurrency.py` → `checks=28 failures=0`

## 打回 / 返工
无

## 踩坑 / 发现
- 预期 H10 只差产品改动，实际 `30/4`：B 段第二次加载后未重读快照；C 段「guest-only id」在推荐流确定性重合 100% 下不可达。
- 预期 viewers 直接跑，实际默认打 30080 常驻 demo；改 30170 副本 + `DOUYIN_DB` 夹具，且每跑前重启服务清 5 次/分钟登录限流。

## 风险 / 下一步
| 风险 | 影响 | 缓解 |
|---|---|---|
| 验收脚本与 H11 口径耦合；未来 SSE 需长连接 | 中/低 | 断言注明口径 commit；SSE 接入时先补路由再补 GMP |

下一步：无（线 3 收尾）；H12 Stage 2 前先跑 `verify_gmp.py` 确认 108 路由一致。

## 验收自检（大任务 1 口径）
- [x] `fuzz_human.py` → `state_issues=0`（目标 ≤1）
- [x] `verify_h10.py` → `checks=31 failures=0`（目标 ≥8/0）
- [x] `verify_live_viewers.py` → `checks=15 failures=0`
- [x] `verify_live_concurrency.py` → `checks=28 failures=0`
