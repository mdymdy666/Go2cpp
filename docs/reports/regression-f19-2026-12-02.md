# 抖音 F19 全量回归复核报告（U29，2026-12-02）

- 基线：`feat/isolated` HEAD `e0a8d3cb`（开工 `2a7c808e`，跑测期间父 agent 追加 1 个 docs 提交）；被测二进制 `.build-p204/user/modules/app/douyin/douyin`（mtime 16:37:21 > `dao_social.cpp` 16:37:18，确认为 F19 新产物）；`git diff 356ad6f7..HEAD -- static server` 为空，F19 只改 `dao_social.cpp` 与 5 个脚本。
- 隔离：sqlite backup 真库 → `/tmp/douyin-u29`（49 用户）+ media overlay（videos 硬链接、其余软链）+ `/tmp/u29.ini`，服务 30110；e2e/live/f14/dm/r6/ux3 均指该副本；r6 的 `BASE` 与 `R6_DB` 同副本（B1/B2 不再假红）。30080 常驻（pid 19773）全程未停、未连。
- 特殊二进制：f16 用 `F16_BIN=.build-p204`（默认指向 15:54 的 `.build-f16-douyin`，会漏测 F19 去重）；f14 用 `F14_BASE=30110` 走新二进制（脚本默认 BIN 为 15:39 旧构建；F19 diff 不含 f14 覆盖路径，仍如实记录）。
- 串行执行 20 个脚本，每脚本后 `ss -ltn`；未执行 `pkill -x douyin/mediamtx`。

## 逐脚本结果

| 脚本 | 隔离/端口 | checks | failures | exit |
|---|---|---|---|---|
| e2e_flow.py | 30110 副本 | 0* | 0 | 0 |
| ui_matrix.py | 30092 自起 | 109 | 0 | 0 |
| verify_live.py | 30110 副本 | 10 | 0 | 0 |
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
| verify_f16.py | 30096 自起（新二进制） | 22 | 0 | 0 |
| verify_dm.py | 30110 副本 | 16 | 0 | 0 |
| verify_r6.py | 30110 副本（同 `R6_DB`） | 16 | 0 | 0 |
| verify_publish_guard.py | 30101 自起 | 17 | 0 | 0 |
| verify_play_count.py | 30102 自起 | 11 | 0 | 0 |
| verify_ux3.py | 30110 副本 | 29 | 0 | 0 |

**合计：checks=403，failures=0，20/20 exit=0。** `*` e2e 无 checks 汇总：10 步流程通过，`CONSOLE_ERRORS 0 / PAGE_ERRORS 0 / HTTP_ERRORS 0`（与 U28 同口径按 0* 计）。

## 与 U28（355/6）对比

| 指标 | U28 | U29 | 差异 |
|---|---|---|---|
| checks | 355 | 403 | +48 |
| failures | 6 | 0 | -6 |
| 失败脚本数 | 5（u7/u9/f6/f13/r6） | 0 | 清零 |

- checks 增量 +48 全部来自 F19 的脚本扩展：u7 11→14、u9 2→23、f6 7→17、f13 1→12、r6 13→16；其余 15 个脚本 checks 数与 U28 完全一致。
- 6 个失败点逐条复核（断言原文取自 U29 日志）：
  1. u7 B3 → PASS：`hash=#/messages toast=该通知未关联作品`（新文案）。
  2. u7 E → PASS：动态选 published `#1`，`E2 播放数本地 +1 11130 -> 11131`。
  3. f6 X1 → PASS：动态选 `#1`，17 checks 全过，无 `#player` 超时。
  4. f13 X1 → PASS：动态选 `#1`，12 checks 全过，无 `[data-action=report]` 超时。
  5. u9 A → PASS：`A1 disabled=True`、`A2 placeholder='登录后参与互动'`、`A3 send=0 login_link=1`、`A4 toast=''`。
  6. r6 B1/B2 → PASS：`B1 before=3 after=4 new_count=1`、`B2 elapsed=3.41s`；B3/B4 第二轮同理，`B5 ids=16->16 rows=16->16`（300s 窗口内合并不新增）。
- 新退化：未发现。F16 `A9/A10 count=1` 与 r6 `B5` 共同确认「窗口内合并、窗口外重新通知」；其余 20 脚本 0 failures，UI/直播/消息/发布/播放全绿。

## 未跑项

- 无脚本被跳过。e2e 不输出 checks summary（按 10 步 + 0 错误验收）；u9 的 B–F、u7 的 E、f6/f13 的后续用例本次均已完整执行（U28 因异常中断未跑到）。

## 收尾

- 30110 已停（pid 24516 退出），`ss -ltn` 仅剩 30080；mediamtx/常驻 ffmpeg 未动；全程未 `pkill -x`；`/tmp/douyin-u29` 保留作复核证据；报告未 commit。
