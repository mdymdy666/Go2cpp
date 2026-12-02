# 直播间多用户并发真实场景验收（U26）

- 日期 2026-12-02｜真树 `/UserData/CodexWorkSpace/Go2cpp`｜分支 `feat/isolated`｜开工 HEAD `0845e025`（验收时 `6ef7bd18`）｜脚本 `user/modules/app/douyin/scripts/verify_live_concurrency.py`（只新增验收脚本，未改业务代码）

## 场景（三 context 真并发，非串行）

| 角色 | 账号 | 操作 |
|---|---|---|
| 主播 | user01 | 登录 → 开播（填标题）→ 进入 `#/live/<id>` |
| 观众 A | user02 | 登录 → 同一房间 URL → Enter 连发 5 条弹幕 |
| 游客 | 未登录 | 同一房间 URL → 只观看，不发弹幕 |

隔离服务：端口 `30097`，DB 副本 `/var/tmp/douyin-u26/douyin.db`（sqlite backup，含 WAL 一致快照），media 软链 `data/media`，二进制改名 `douyin-u26`（按 config 路径 kill，禁 `pkill -x douyin`）。未启用 HLS：默认 MP4 占位流已覆盖直播交互，且不覆盖 `data/media/live/` 现有切片；测后副本已清理。

## 断言与结果（同一轮并发）

| # | 断言 | 实测 |
|---|---|---|
| 1 | 三端「在线 N 人」一致且 ≥2 | `[2, 2, 2]`；游客 `join=0 posts=0` |
| 2 | 主播 5s 内看到观众 A 的 5 条且有序 | `1.03s`，顺序 `1-5` |
| 3 | 观众 A 看到自己 5 条 + 主播后续 1 条 | 5/5 + `U26H-*` |
| 4 | 游客只观看（看到双方 6 条、未 join/未发） | 6 条；`joins=0 posts=0` |
| 5 | 并发期间无 pageerror / console error | `0 / 0` |
| 6 | 主播结束 → 三端 5s 内「直播已结束」 | `0.05s / 2.02s / 1.60s` |
| 7 | 三端刷新重进仍已结束、无在线数/输入框 | 3/3 |
| 8 | 三 context 并发启动 / 时间线重叠 | 起始差 `0.001s`；就绪 `0.60s` < 游客 `0.72s` < 首条 `1.10s` |

结果：`checks=28 failures=0`，退出码 0；截图 3 张（见下）。
## 变异（结束广播缺失）

`U26_MUTATE=no_end_broadcast` 用 Playwright route 把观众/游客页 `GET /api/live/<id>` 伪造成 `status=live`：
`checks=28 failures=5`——C16/C17/C22/C23 结束态红（6s 超时；刷新后仍 `LIVE`），C27 附带 409 console error。
还原后 `checks=28 failures=0`，说明断言依赖真实结束广播，不是写死。

## 截图与日志

- `/var/tmp/douyin-u26/shots/u26_host_ended.png`（185,985 B）
- `/var/tmp/douyin-u26/shots/u26_viewer_ended.png`（181,279 B）
- `/var/tmp/douyin-u26/shots/u26_guest_ended.png`（179,922 B）；日志 `/var/tmp/u26-normal.log`，变异目录 `shots-no_end_broadcast/`

## 用户复查清单（3 步）

1. 打开公网页：公网入口尚未部署（`handoff-2026-12-02.md` §3.4 需授权）；本机 `http://127.0.0.1:30080` 已在跑（或按本文重启 `30097` 隔离服务）。
2. 用 `user01 / Passw0rd!` 登录 → 「直播」页填标题开播 → 复制 `#/live/<id>`。
3. 再开两个窗口：一个 `user02` 登录进同一 URL 发 5 条弹幕，一个不登录只看；确认三端在线数一致、主播端按序收到 5 条、点「结束直播」后三端 5s 内显示已结束。

## 局限

- 在线数是后端 60s 活跃窗口近似值，不是真实并发连接数（与 `static/app.js` L3 注释同口径）。
- 游客页当前仍渲染 `#liveInput`（发送会 401）；本轮只验证游客「不 join、不发」；未覆盖弱网与 >2 登录观众。
