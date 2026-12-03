# 直播推流断流检测与自动恢复（H42）— 2026-12-04

真树 `/UserData/CodexWorkSpace/Go2cpp` @ `e9696fb5`（feat/isolated；本 H42 提交见 `git log`）；不是 `E:\CodexWorkspace\Go2Cpp` 旧副本。
验证环境：30196 + `/var/tmp/douyin-h42` DB 副本、推流 path `live/h42`；复用已就绪 MediaMTX（8888/8889/1935），未重启、未碰 30080 生产实例与 `live/demo`。

## 1. 结论

用户报的「主播 UI 仍显示 LIVE、MediaMTX 已无 publisher」是**前端状态监听缺陷**：`connectionstatechange` 在第一次 `connected`（`settled=true`）后直接 `return`，后续 `disconnected`/`failed` 全部被忽略 —— 不提示、不重连、不降级。本轮补上「断流检测 + 自动恢复 + 心跳兜底 + 明确降级」，并实测确认 **MediaMTX 接受同一 publisher 的 ICE restart POST（201）**，无需改 `overridePublisher`、无需重启 MediaMTX。

## 2. 根因（改前 `static/app.js:3074-3082`）

```js
pc.addEventListener('connectionstatechange', () => {
  if (settled || !state.liveCamera || state.liveCamera.pc !== pc) return;  // ← connected 后永久 return
  if (pc.connectionState === 'connected') { finishSettled(true); markWhipLive(pc, opts); }
  else if (pc.connectionState === 'failed') { failOnce(); }
});
```

`finishSettled(true)` 把 `settled` 置真后，`disconnected`/`failed` 再也进不来；`failOnce()` 里的 `finishSettled(false)` 也因 `settled` 已真而返回 false。于是：

- 主播 badge 永远 `LIVE · 摄像头推流中（WHIP）`；
- 没有任何重连或提示；
- MediaMTX 侧 publisher 消失（日志 `[WebRTC] session closed: peer connection closed`），观众端「暂无画面」。

## 3. MediaMTX WHIP 语义实测（决定恢复手段）

临时探测脚本（headless Chrome + fake camera + 真实 `http://127.0.0.1:8889/live/h42probe/whip`）：

| 动作 | HTTP | 结果 |
|---|---|---|
| 初始 WHIP POST | `201` + SDP answer | `connected`，`210ms` |
| 同一 PC `restartIce()` + `createOffer({iceRestart:true})` + POST 同一 URL | `201` + 新 answer | `connected` |
| `close()` 后新建 PC + 新 POST | `201` + answer | `connected`，`129ms` |

结论：`paths.all_others.overridePublisher: no` 只约束「另一个 publisher 抢占已发布 path」，**不阻止同一 WHIP URL 的重协商 POST**。因此首选 ICE restart，失败再重建 PC；全程不改配置、不重启 MediaMTX。

## 4. 改动

- `static/app.js`
  - 抽出 `configureWhipPublisher(pc, stream, mode)`（H264 偏好、contentHint、4.5Mbps/30fps、`__whipParams`），初次推流与重建 PC 共用，避免恢复后协商出 VP8 导致 HLS 黑屏。
  - `startWhipPublish` 新增恢复状态机：`connected` 后继续监听；`disconnected` 宽限 3s；`failed`/异常 `closed` 立即恢复；恢复 = ICE restart + 重 POST 同一 WHIP URL → 失败重建 PC（复用同一 MediaStream 轨道）；最多 3 次，退避 `1s/2s/4s`（`RECOVER_BACKOFF_MS`）；成功 badge 回 `LIVE` + toast「推流已自动恢复」；3 次全失败 → `failCameraPublish(..., '推流已断开，请重新点击开播')` + badge「推流已断开 · 请重新开播」。
  - 10s 心跳（`PUBLISH_HEARTBEAT_MS`）：`livePublishState==='live'` 且 `pc.connectionState!=='connected'` 时走同一恢复路径，防事件丢失。
  - `failCameraPublish` 支持 `options.badgeText/placeholderText`（降级文案不再用含糊的「连接失败」）。
  - render 时把 `recovering` 视为推流中并显示「推流中断，正在恢复…（n/3）」，避免弹幕轮询重渲染把状态刷回「等待主播画面」。
  - 测试钩子 `window.__forcePcFail(dispatchEvent=true)`：遮蔽实例 `connectionState='failed'` 并派发事件；`false` 时不派发，用于验证心跳兜底。
  - `__liveDiag()` 增加 `recoverAttempt` / `recovery`。
- `static/index.html`：`app.js?v=20261203w` → `v=20261203x`。
- 新增 `scripts/verify_publish_recovery.py`（headless 主播 fake camera + 断流/恢复/降级/观众四组断言）。

## 5. 恢复状态机

| 触发 | 动作 | 上限 |
|---|---|---|
| `connected` | 清宽限、心跳继续、`recoverAttempts=0` | - |
| `disconnected` | badge「推流中断，等待恢复…」，宽限 3s；期间回 `connected` 则不动作 | 3s |
| `failed` / 异常 `closed`（`state.liveCamera` 仍指向该 PC） | 立即恢复 | - |
| 心跳 10s 检查非 connected | 走同一恢复路径 | 每 10s |
| 单次恢复 | `restartIce` + `createOffer({iceRestart:true})` + `waitIceGathering` + POST 同一 WHIP URL；非 2xx/未 connected → 重建 PC | 每次 |
| 全部失败 | `failCameraPublish` + badge「推流已断开 · 请重新开播」，释放 PC/轨道 | 3 次 |

## 6. 观众端

- WHEP 侧既有逻辑（`app.js` `startLiveWhep`）：`failed`/`disconnected` → `whepFallback()` 销毁 PC 并回退 HLS；HLS fatal 后 2s 重试（G0b），推流恢复后 playlist 200 即可续播。
- 未改观众端：WHEP 失败只回退一次、不无限重连；HLS 的 2s 重试只在「房间仍在直播且我是观众」时运行，属于预期自愈路径。
- 实测：推流恢复后新开观众页 `__whepState=connected`（`178ms`）、`video.currentTime` 持续增长。

## 7. 验收（自跑）

- `python3 scripts/verify_publish_recovery.py` → **`checks=23 failures=0`**（2026-12-04，HEAD `e9696fb5` + 本工作区改动）。关键 PASS：
  - 初始推流 `publishState=live`、`pcState=connected`、MediaMTX HLS 200；
  - `__forcePcFail()` → `__liveRecovery=recovered`、`publishState=live`、badge 回 LIVE、`toast=推流已自动恢复`、恢复 `1.26s`；
  - 事件丢失（不派发事件）→ 心跳 `reason=heartbeat:failed` → 恢复成功；
  - 断网 + `__forcePcFail()` → `attempts=3`、`publishState=failed`、badge「推流已断开 · 请重新开播」、`liveCamera` 释放；
  - 推流恢复后观众 WHEP `connected` 且 `currentTime>1`。
- 变异：删掉 `onConnectionState` 的 `failed/closed` 与 `disconnected` 分支 → **`checks=23 failures=1`**（「断流后 6s 内自动恢复（事件驱动）」红，`elapsed=7.08s`，只剩 10s 心跳兜底）；还原 → **`23/0`**。
- 回归（同一工作区，HEAD `e9696fb5`）：
  - `ui_matrix.py` → **`checks=109 failures=0 known_issues=0`**（shots=10）；
  - `verify_tab_isolation.py` → **`checks=26 failures=0`**；
  - `e2e_flow.py`（`BASE=http://127.0.0.1:30198`，独立 DB `/var/tmp/douyin-h42-e2e`）→ **`CONSOLE/PAGE/HTTP = 0/0/0`**；
  - `verify_whep.py` → **`checks=18 failures=0`**（`pair_delta=2031ms`）。

## 8. 风险与回滚

- 恢复最坏耗时：3 次 ×（退避 1/2/4s + 单次协商 ≤ 3s gather + ≤ 5s POST + ≤ 8s connected），约 20~25s 后才降级；期间 badge 明确显示恢复进度。
- 重建 PC 会让 MediaMTX `live/h42` 的 publisher 短暂消失（实测新 POST 129ms 即 connected），观众端 HLS 可能短暂 404，由既有 2s 重试自愈。
- ICE restart 若未来被 MediaMTX 版本收紧（返回非 2xx），代码自动降级重建 PC；仍失败则显式提示，不会假装 LIVE。
- 回滚：`git revert <本提交>` 即可，无数据迁移、无配置变更。
