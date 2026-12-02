# 抖音 F21 后全量回归报告（U31，2026-12-02）

- 基线：`feat/isolated` 开工 HEAD `75c6dec1`、收尾 `282db01b`（父 agent 仅加 1 行 docs 台账，未触产品/脚本）；F21=`b1709c92` 仅改 `verify_live.py`，产品二进制未重编（`.build-p204/.../douyin`，mtime 16:37:21）。
- 隔离：sqlite backup 真库 → `/tmp/douyin-u31`（49 用户 / 97 视频 / 61 published）+ media overlay（videos 硬链接、其余软链）+ `/tmp/douyin-u31/config.ini`，服务 30110（workers=8）；静态资源自仓库 `static/`。
- 30080（pid 19773）全程未停、未连；参数 `F16_BIN=.build-p204`、`F20_BIN=.build-p204`、`F14_BASE=http://127.0.0.1:30110`、`R6_DB=/tmp/douyin-u31/douyin.db`（与 BASE 同副本）；e2e/live/viewers/dm/r6/ux3 指 30110。
- 串行 21 个脚本，每脚本后 `ss -ltn`；未 `pkill -x douyin/mediamtx`。

## 逐脚本结果

| 脚本 | 隔离/端口 | checks | failures | exit |
|---|---|---|---|---|
| e2e_flow | 30110 副本 | 0* | 0 | 0 |
| ui_matrix | 30092 自起 | 109 | 0 | 0 |
| verify_live | 30110 副本 | 10 | 0 | 0 |
| verify_live_report | 30089 自起 | 17 | 0 | 0 |
| verify_live_viewers | 30110 副本 | 15 | 0 | 0 |
| verify_live_list | 30088 自起 | 17 | 0 | 0 |
| verify_live_hide | 30090 自起 | 21 | 0 | 0 |
| verify_u7_fix | 30091 自起 | 14 | 0 | 0 |
| verify_u8_fix | 30093 自起 | 4 | 0 | 0 |
| verify_u9_fix | 30094 自起 | 23 | 0 | 0 |
| verify_u10_fix | 30096 自起 | 12 | 0 | 0 |
| verify_f6 | 30086 自起 | 17 | 0 | 0 |
| verify_f13 | 30099 自起 | 12 | 0 | 0 |
| verify_f14 | 30110 副本 | 21 | 0 | 0* |
| verify_f16 | 30096 自起（p204） | 22 | 0 | 0 |
| verify_f20 | 30103 自起（p204） | 12 | 0 | 0 |
| verify_dm | 30110 副本 | 16 | 0 | 0 |
| verify_r6 | 30110 副本（同 R6_DB） | 16 | 0 | 0 |
| verify_publish_guard | 30101 自起 | 17 | 0 | 0 |
| verify_play_count | 30102 自起 | 11 | 0 | 0 |
| verify_ux3 | 30110 副本 | 29 | 0 | 0 |

**合计：checks=415，failures=0，21/21 exit=0。** `*` e2e 无 checks 汇总（10 步全通过，`CONSOLE_ERRORS 0 / PAGE_ERRORS 0 / HTTP_ERRORS 0`）；f14 首轮见下，21/0 为间隔后单跑。

## 与 U30（415/1）对比

| 指标 | U30 | U31 |
|---|---|---|
| checks | 415 | 415 |
| failures | 1（B1 固定 1.2s 时序） | 0 |
| exit=0 | 20/21 | 21/21 |

## 失败定位（首轮 f14）与 B1

- 断言原文：`FAIL X2 验收流程未抛异常 | TimeoutError: Page.wait_for_function: Timeout 20000ms exceeded.`（`verify_f14.py:168` login 等待 `#/feed`）。
- 定位：前序 30110 脚本密集登录累计触发固定窗口限流（`server/auth.h:39 login_limit_per_minute=5`，超限 429）；等待 30s 后单跑 `checks=21 failures=0`，非产品回归。
- B1 实测：`PASS B1 占位视频自动播放 | elapsed=4.7s paused=False rs=4 currentTime=0.11`——F21 轮询在 8s 上限内捕获冷负载起播，U30 同负载为 `paused=True`。

## 未跑项
- 无脚本跳过。f14 首轮限流失败已重跑；其余 20 个脚本均首轮 exit=0。

## 收尾

- 30110 已停（端口释放），`ss -ltn` 仅剩 30080；30080 `/healthz` 200、未停；mediamtx/常驻 ffmpeg 未动；报告未 commit。
