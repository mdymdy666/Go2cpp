# 抖音全量回归报告（U28，2026-12-02）

- 基线：`feat/isolated`，HEAD `356ad6f7`（开工 `efe67340`，期间父 agent 追加 1 个 docs 提交）；二进制 `.build-p204/user/modules/app/douyin/douyin`（mtime 16:02:19）；`git diff cafcb4d1..HEAD -- server store static` 为空，F14/F16 代码在包内。
- 隔离：`_test_isolation` 同款 sqlite backup 复制真库到 `/tmp/douyin-u28`（49 用户）+ media overlay + `/tmp/u28.ini`，服务 30082；e2e/viewers/dm/r6/ux3 均指向副本。**`verify_live.py` 硬编码 30080，只能连常驻真库**（已注明，开播 session 17）；30080 未停。
- 串行执行，每脚本后 `ss -ltn` 确认端口释放；未执行 `pkill -x douyin/mediamtx`。

## 逐脚本结果

| 脚本 | 隔离/端口 | checks | failures | exit |
|---|---|---|---|---|
| e2e_flow.py | 30082 副本 | 0* | 0 | 0 |
| ui_matrix.py | 30092 自起 | 109 | 0 | 0 |
| verify_live.py | **30080 真库** | 10 | 0 | 0 |
| verify_live_report.py | 30089 自起 | 17 | 0 | 0 |
| verify_live_viewers.py | 30082 副本 | 15 | 0 | 0 |
| verify_live_list.py | 30088 自起 | 17 | 0 | 0 |
| verify_live_hide.py | 30090 自起 | 21 | 0 | 0 |
| verify_u7_fix.py | 30091 自起 | 11 | 1 | 1 |
| verify_u8_fix.py | 30093 自起 | 4 | 0 | 0 |
| verify_u9_fix.py | 30094 自起 | 2 | 1 | 1 |
| verify_u10_fix.py | 30096 自起 | 12 | 0 | 0 |
| verify_f6.py | 30086 自起 | 7 | 1 | 1 |
| verify_f13.py | 30099 自起 | 1 | 1 | 1 |
| verify_f14.py | 30098 自起 | 21 | 0 | 0 |
| verify_f16.py | 30096 自起 | 22 | 0 | 0 |
| verify_dm.py | 30082 副本 | 16 | 0 | 0 |
| verify_r6.py | 30082 副本 | 13 | 2 | 1 |
| verify_publish_guard.py | 30101 自起 | 17 | 0 | 0 |
| verify_play_count.py | 30102 自起 | 11 | 0 | 0 |
| verify_ux3.py | 30082 副本 | 29 | 0 | 0 |

**合计：checks=355，failures=6**（口径：脚本自报 `checks=`；u7/f6/f13 异常中断无汇总，按 PASS/FAIL 行计）。`*` e2e 无 checks 汇总，10 步流程通过，`CONSOLE_ERRORS 0 / PAGE_ERRORS 0 / HTTP_ERRORS 0`。

## 失败分析（断言原文 + 初判）

1. `FAIL B3 无目标通知有 toast 且不跳转 | hash=#/messages toast=`（u7）。初判：**F14 `b26af654` 把提示文案改为「该通知未关联作品」**，旧脚本仍等「没有可跳转的内容」，属断言过时，非功能退化。
2. `TimeoutError ... waiting for locator("[data-play-count]") to be visible`（u7 E）。初判：`video/103` 被 **F15 数据清理**置 `deleted`（备份 `154232` 中为 `published`），非 F14/F16/F18；脚本硬编码 103。
3. `FAIL X1 验收流程未抛异常 | TimeoutError ... waiting for locator("#player")`（f6）。初判：`video/100` 同为 F15 置 `deleted`，数据前提失效。
4. `FAIL X1 验收流程未抛异常 | ... waiting for locator("[data-action=report]")`（f13）。初判：`VIDEO_ID=100` 已 `deleted`，同上。
5. `FAIL 运行异常：Page.fill: Timeout 30000ms exceeded.` + `locator resolved to <input disabled id="liveInput">`（u9）。初判：**F14 `eade145e` 游客弹幕输入前置禁用**，旧断言 fill 后等「请先登录」toast 已不可达；属有意行为变更，非退化，脚本需更新。
6. `FAIL B1 ≤5s 未读数 +1 | before=2 after=3 elapsed=5.35s ...`、`FAIL B2 ... elapsed=5.45s ... new_count=0`（r6）。初判：**F16 通知去重**按「接收者+type+actor+video」永久去重，DB 仅 1 条 `user01→user02/video2` 评论通知；复跑 `before=3 after=3` 完全无新通知。正常二次互动不再提醒，**存在退化风险**，建议把去重限定短时间窗或仅审核通知。

## 结论

- **F14：无功能性退化**。2 个失败均为有意行为变更（文案、游客禁用）导致旧脚本断言过时；F14 自身 `verify_f14 21/0`。
- **F16：功能通过但通知去重过宽**。`verify_f16 22/0`、`verify_play_count 11/0`；r6 暴露「同一人二次评论/点赞不再通知」，建议复核去重范围。
- **F18：默认隔离基本生效**。15 个脚本自起隔离；5 个经 `BASE` 指副本；仅 `verify_live.py` 仍硬编码 30080（已注明）。

## 未跑项

- 无脚本被跳过。u7 在 E 异常后无后续用例；f6/f13 首用例即异常；u9 的 B–F 未执行（A1 前置条件被 F14 改变）。上述均在失败分析中说明。

## 收尾

- 30082/3008x/3009x/3010x 全部释放，仅剩 30080 常驻 + mediamtx + 常驻 ffmpeg；未停 30080。
