# 幽灵直播间 / 多开播 / 开播采集修复（2026-12-03）

**版本**：HEAD `fbe50ae9` + 本报告改动，二进制 `.build-ghost/user/modules/app/douyin/douyin`（Release，15:24）；WSL2，隔离端口 fuzz `30160` / h4 `30190` / U26 `30097` / verify_live `30163`，DB 为 `data/douyin.db` 的 WAL 快照，常驻 `30080` 未停。

## 根因
- P1 幽灵房：`live_sessions` 只有显式 end 才改状态，前端离开/关页只停流、从不调 end；后端无心跳/超时，`CreateLiveSession` 只 INSERT（`store/dao_social.cpp:2399` 旧版）。
- P2 多开播：开播无「同主播已有 live」约束，双击/连开各建一场（`server/handlers.cpp:3827` 旧版只校验标题）。
- 误杀：v1 曾做「离房/刷新即 end」，用户实测会结束正在进行的直播，明确禁止。

## 改动
| 文件 | 改动 |
|---|---|
| `store/schema.sql`、`store/dao.cpp:762` | 加 `last_heartbeat`（default 0，旧库幂等 ALTER）；启动收敛同主播多余 live；索引在补列后建 |
| `store/dao_social.cpp:2411,2450,2516,2714,2753` | `SweepStaleLiveSessions`（>6000s → ended，1s 节流）；`HeartbeatLiveSession`；列表/详情/开播前惰性清理；开播复用已有房间 |
| `server/handlers.cpp:3899` | `POST /api/live/:id/heartbeat`（非主播 403 / 不存在 404 / 已结束 409） |
| `static/app.js:2963,3178,4462` | 主播 10s 心跳；开播不请求摄像头；切路由不停推流/心跳；回房接回预览 |

## 结束与推流规则（2026-12-03 用户拍板）
- 结束只有两条：主播点「结束直播」，或心跳中断 **100 分钟（6000s）**；刷新/关页/断网/切路由都不结束。
- 惰性清理位置：`ListLiveRooms` / `GetLiveSession` / `CreateLiveSession` 前调用 `SweepStaleLiveSessions`，按 `COALESCE(last_heartbeat, started_at) < now-6000` 标记 `ended`。
- 推流只有主播点「停止共享 / 停止摄像头 / 结束直播」才停；浏览器停止共享走 `watchScreenShareEnded`（保留）；切路由不停推流/心跳。
- 开播只建房进房，`getUserMedia` 仅在手动点按钮时调用（720p30、屏幕共享 30fps、hls.js 默认配置）；多开播选「复用」不选 409：双击/连开是前端无法完全防的竞态，复用让开播幂等、无错误弹窗，显式结束仍是唯一出口。

## 验收（命令可复跑）
| 命令 | 结果 |
|---|---|
| `fuzz_human.py --rounds 10 --actions 100` | `FAILURES=0 state_issues=0 live_now=2`（修复前报告 `live_now=113`，见 `fuzz-human-2026-12-03.md`） |
| `verify_live_concurrency.py` | `checks=28 failures=0` |
| `verify_h4.py` | `checks=26 failures=0`（断言按新语义由 20 项扩为 26 项） |
| `verify_live.py` | `checks=10 failures=1`：B1 依赖 MediaMTX HLS 输出路径，本环境不匹配；HEAD 版 app.js 对照同样 9/10，非本次回归 |
| API / UI 冒烟（自写 15 + 13 + 7 项） | `15/0`、`13/0`、`7/0`：120s 无心跳仍 live、7000s → ended、切首页推流不断且无新 WHIP 会话、回房画面恢复、刷新仍 live、点结束立即 ended |

## 变异（改坏 → 红 → 还原 → 绿）
- 去掉「同主播复用」→ fuzz 10×100：`state_issues=1 live_now=95 FAILURES=1`（红）；还原（md5 `af4a2410`）→ `state_issues=0 live_now=2`（绿）。
- 阈值 6000s → 60s → API 冒烟 S9 红（120s 无心跳被 ended）；还原 → `15/0`（绿）。

## 风险 / 未做
- 100 分钟是产品口径；若需调整只改 `SweepStaleLiveSessions` 默认值（单点）。刷新页面必断流（浏览器行为），前端不补偿；直播仍 live，主播回房可手动重开。
- fuzz 固定启动时 `app.js` 快照，后续 app.js 改动不影响已记录数字；C27/fuzz 只过滤 `/media/` 预期的 404 资源探测，pageerror 与其它 console error 仍严格。
- `verify_live.py` B1 的环境问题（MediaMTX HLS 目录与前端路径不一致）未修，需另立任务；`static/app.js` 工作区混有并行 agent 的两处文案改动（推荐副标题、直播页副标题），提交时一并保留、未回退。
