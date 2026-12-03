# 抖音 H1 人类态模糊测试报告（2026-12-03）

**被测版本**：HEAD `8e516267`；`static/app.js` `c81e9035…`（启动时快照；运行期间工作树仍被并行修改，快照保证 10 轮同版本）。
**环境**：隔离服务 `127.0.0.1:30160`；DB `/var/tmp/douyin-h1/douyin.db`（SQLite backup API 一致快照）；media overlay（videos 硬链、replays 独立）；`DOUYIN_RATE_LIMIT=0`；摄像头/麦克风未授权（避免向常驻 MediaMTX 8889 推流、不影响 30080）。
**规模**：`python3 scripts/fuzz_human.py --rounds 10 --actions 100` → 10 轮 × 100 行为 = 1000 次；固定前缀 38（覆盖任务清单全部场景）+ 62 加权随机；复合动作（10 连刷、20 连发、连开 3 播）使实际点击/输入 >2000 次。

## 结论

- **运行期硬错误 0**：`pageerror 0`、`console.error 0`、`HTTP 5xx 0`、白屏 0、`video.error 0`、导航失败 0（10 轮逐轮均为 `errors=0`）。
- **状态类缺陷 3 组**（`FAILURES=3`）：P1×1、P2×1、P3×1（P3 由代码路径确认、错误探针未触发，标「疑似」）。
- 预期内 4xx 共 139 次：超长弹幕 400×72、给自己发私信 400×32、坏深链 404×35；均有 toast/errorView，不列缺陷。

## 逐轮数字

| 轮 | 行为 | errors | 4xx | state | 秒 |
|---:|---:|---:|---:|---:|---:|
| 1 | 100 | 0 | 15 | 4 | 83.2 |
| 2 | 100 | 0 | 6 | 5 | 68.3 |
| 3 | 100 | 0 | 22 | 5 | 86.9 |
| 4 | 100 | 0 | 19 | 5 | 72.7 |
| 5 | 100 | 0 | 9 | 7 | 81.4 |
| 6 | 100 | 0 | 6 | 7 | 75.7 |
| 7 | 100 | 0 | 20 | 7 | 74.3 |
| 8 | 100 | 0 | 14 | 4 | 77.1 |
| 9 | 100 | 0 | 16 | 6 | 79.0 |
| 10 | 100 | 0 | 12 | 3 | 83.9 |

## 缺陷清单

| 编号 | 严重度 | 现象 | 触发行为序列 | 复现步骤 | 截图 |
|---|---|---|---|---|---|
| FZ-01 | P1 | 主播离房/关页后房间永久 `live`，10 轮堆积 113 个幽灵房 | `live_start_exit`（前缀每轮） | 见 1 | `shots/r1-state1.png` |
| FZ-02 | P2 | 同一主播可同时保留 85 个 `live` 场次（同名） | `live_start_three` / `live_start_double_click` | 见 2 | `shots/r1-state2.png` |
| FZ-03 | P3 疑似 | 切账号后推荐流沿用上一账号的「已看」去重 | `account_switch` → `feed_open` | 见 3 | 无（代码证据） |

### 1）FZ-01 幽灵直播间（已确认，P1）

1. `user01` 登录 → `#/live` → 标题填「人类态测试直播」→ 点「开始直播」；
2. 进入 `#/live/<id>` 后立刻点底部「首页」（模拟不看直播直接跳出/关页）；
3. `GET /api/live/rooms` 中该房间仍是 `status=live`，`#/live` 列表常驻 LIVE，10 分钟不消失；
4. 10 轮后 DB `live_sessions` 35→175、`live_now=113`；API `live=100`（上限）、`max_per_host=85`。
- 根因：`store/dao_social.cpp:2399 CreateLiveSession` 只 INSERT；`server/handlers.cpp:3853 /api/live/:id/end` 只有显式结束才改状态；前端离开房间只 `stopCameraPublish()`（`static/app.js:4341 render()`），从不调用 end。
- 影响：直播 tab 被同一标题的幽灵房淹没，观众点进去无画面；主播无法批量收口。

### 2）FZ-02 同一主播多直播间（已确认连开 / 疑似双击，P2）

1. `user01` 登录 → `#/live` → 连做 3 次「填同名标题→开始直播→返回列表」；
2. API 返回同一 `host_id` 的 3+ 条 `status=live`；列表出现 3 张同名同主播卡；
3. 结束其中 1 个，其余仍 `live`；实测 `max_per_host` 4→85。
- `live_start_double_click` 同 tick 两次 click 建 2 场（19 轮中 17 轮命中）；真实慢网双击可达，标「疑似」。
- 根因：`CreateLiveSession` 无「同一 host 已有 live」约束；`live-start` handler（`static/app.js:4782`）无 disabled/在途防重。

### 3）FZ-03 已看列表跨账号共享（疑似，P3）

1. `user01` 登录刷 feed（写入 `localStorage.douyin_seen_v1`）→ 设置退出 → `user02` 登录 → 打开 feed；
2. 请求 `/api/feed?exclude=` 仍带 user01 已看过的 id，新账号首屏被上一账号历史过滤。
- 根因：`static/app.js:468 SEEN_KEY` 为设备级 key；`setAuth`（:184）/`clearAuth`/`logout`（:3933）均不清 `seen`，仅「换一批」按钮调用 `clearSeen`。

## 覆盖（0 运行期错误的证据）

10 轮共执行 41 类行为，累计次数（节选）：feed 滚动 55、10 连刷 22、切 tab 44、进详情 25、点赞 17、双击赞 37、空评论 31、举报 18；直播 开播 40、连开 3 播 20、双击开播 19、开播即退 17、结束 41、20 连发弹幕 24、举报弹幕 27、举报直播 20、退出重进 32、观众弹幕窗 48、游客看播 10；账号 登录/切账号/登出 18/18/19；消息 25、搜索 36、发布 28、主页 32、设置 15、坏深链 7。
数据增量：评论 +32、直播弹幕 +264、举报 +35、私信 +38，证明行为真实落库，不是空跑。

## 未做与限制

- 未做真实上传/转码（避免 10 轮 × ffmpeg 污染副本），发布页只做点击/输入/标签边界；未测摄像头 WHIP 成功推流（无权限环境，避免污染共享 MediaMTX）。
- 关闭限流（`DOUYIN_RATE_LIMIT=0`），限流本身不在本次目标；`#/messages?dm=1` 自聊 400 属测试构造。
- 运行期间有其他 agent 并行改 `app.js`/`handlers.cpp`；本报告结论只对 `app.js c81e9035` 快照负责。

## 复跑

```
cd /UserData/CodexWorkSpace/Go2cpp/user/modules/app/douyin
python3 scripts/fuzz_human.py --rounds 10 --actions 100
```
明细 `/var/tmp/douyin-h1/summary.json`；截图 `/var/tmp/douyin-h1/shots/r1-state*.png`（不提交）；结束会停 30160 并打印 `port_free=True`。
