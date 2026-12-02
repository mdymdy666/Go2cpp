# 抖音 F20 后全量回归报告（U30，2026-12-02）

- 基线：`feat/isolated` HEAD `9e8a90cd`（开工 `47c60f05`，父 agent 追加 1 个 docs 提交）；被测二进制 `.build-p204/user/modules/app/douyin/douyin`（mtime 16:37:21）；F20 改 `static/app.js`（17:09）、`static/styles.css` + 新增 `verify_f20.py`，静态资源由服务端直接从仓库目录加载，已确认 30110 返回的 `app.js` 含 F20 标记（「站内转发」×6）。
- 隔离：sqlite backup 真库 → `/tmp/douyin-u30`（49 用户 / 97 视频 / 61 published）+ media overlay（videos 硬链接、其余软链）+ `/tmp/douyin-u30/config.ini`，服务 30110（workers=8）；e2e/live/viewers/f14/dm/r6/ux3 均指该副本；30080 常驻（pid 19773）全程未停、未连。
- 特殊参数：`F16_BIN=.build-p204`；`F14_BASE=30110`；`F20_BIN=.build-p204`；`R6_DB=/tmp/douyin-u30/douyin.db`（与 BASE 同副本）。串行执行 21 个脚本，每脚本后 `ss -ltn`；未执行 `pkill -x douyin/mediamtx`。

## 逐脚本结果（第 1 轮；第 2 轮独立 fresh 副本逐项相同）

| 脚本 | 隔离/端口 | checks | failures | exit |
|---|---|---|---|---|
| e2e_flow.py | 30110 副本 | 0* | 0 | 0 |
| ui_matrix.py | 30092 自起 | 109 | 0 | 0 |
| verify_live.py | 30110 副本 | 10 | **1** | **1** |
| verify_live_report.py | 30089 自起 | 17 | 0 | 0 |
| verify_live_viewers.py | 30110 副本 | 15 | 0 | 0 |
| verify_live_list.py | 30088 自起 | 17 | 0 | 0 |
| verify_live_hide.py | 30090 自起 | 21 | 0 | 0 |
| verify_u7_fix.py | 30091 自起 | 14 | 0 | 0 |
| verify_u8_fix.py | 30093 自起 | 4 | 0 | 0 |
| verify_u9_fix.py | 30094 自起 | 23 | 0 | 0 |
| verify_u10_fix.py | 30096 自起 | 12 | 0 | 0 |
| verify_f6.py | 30086 自起 | 17 | 0 | 0 |
| verify_f13.py | 30099 自起 | 12 | 0 | 0 |
| verify_f14.py | 30110 副本 | 21 | 0 | 0 |
| verify_f16.py | 30096 自起（p204） | 22 | 0 | 0 |
| verify_f20.py | 30103 自起（p204） | 12 | 0 | 0 |
| verify_dm.py | 30110 副本 | 16 | 0 | 0 |
| verify_r6.py | 30110 副本（同 R6_DB） | 16 | 0 | 0 |
| verify_publish_guard.py | 30101 自起 | 17 | 0 | 0 |
| verify_play_count.py | 30102 自起 | 11 | 0 | 0 |
| verify_ux3.py | 30110 副本 | 29 | 0 | 0 |

**合计：checks=415，failures=1，20/21 exit=0**（两轮相同）。`*` e2e 无 checks 汇总：注册→登录→上传→发布→Feed→评论→收藏→收藏 Tab→通知→登出 10 步通过，`CONSOLE_ERRORS 0 / PAGE_ERRORS 0 / HTTP_ERRORS 0`。

## 失败定位（verify_live B1）

- 断言原文：`FAIL B1 占位视频自动播放 | paused=True`（`verify_live.py:63`）。
- 时序实测（服务 + e2e/ui_matrix 之后）：domcontentloaded 后 1.2s 采样点 `paused=True, readyState=1`，约 2.4s 才 `paused=False, currentTime=0.26`——固定等待 1.2s 短于冷负载起播时间。
- 非 F20：F20 四笔提交只改 `static/app.js` 的详情页 `#player` 自动播放、游客点赞回跳、分享站内转发、游客历史；`git diff c6010b37 7c5c4834 -- static | grep live-video/livePage` 为空，未触碰直播页/服务端/限流。
- 复跑：轻载下单跑 `verify_live` 5 次全 `10/0`；4 次失败全部落在 e2e+ui_matrix 之后的窗口内，属测试时序/环境抖动（脚本固定 1.2s 等待过紧），建议后续把 B1 改为轮询 `paused===false`（本轮未改脚本）。

## 与 U29（403/0）对比

| 指标 | U29 | U30 | 差异 |
|---|---|---|---|
| checks | 403 | 415 | +12（verify_f20） |
| failures | 0 | 1（两轮同一 B1 抖动） | +1 环境项，非 F20 退化 |
| exit=0 | 20/20 | 20/21 | -1（同上） |

## 未跑项

- 无脚本跳过；e2e 无 checks 汇总按 0* 与 U29 同口径。

## 收尾

- 30110 已停（pid 50790 退出），`ss -ltn` 仅剩 30080（+ mediamtx 8888）；30080 未停、`/healthz` 200；mediamtx/常驻 ffmpeg 未动；全程未 `pkill -x`；报告未 commit。
