# 抖音 UI 全功能多场景覆盖报告（U8，2026-12-02）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（不是 E:\CodexWorkspace\Go2Cpp 旧副本）· 分支 `feat/isolated` · 基线 `246e4fe2`
> 脚本 `user/modules/app/douyin/scripts/ui_matrix.py`（headless Playwright）· 口径 `docs/longrun/ui-coverage-standard-2026-12-02.md`（四维 + 断言基线）

## 一、结论（可复跑）

| 项 | 值 |
|---|---|
| 命令 | `cd user/modules/app/douyin && python3 scripts/ui_matrix.py` |
| 结果 | `checks=105 failures=0 known_issues=5`，退出码 `0` |
| 覆盖 | 18 个页面/弹窗 × 4 角色 × 3 设备 × 3 场景 + 7 组交互链路 |
| 截图 | `.dsh_tmp/u8-shots/` 9 张（≤20），路径均存在 |
| e2e 复核 | 30080 副本 `CONSOLE_ERRORS 0 / PAGE_ERRORS 0 / HTTP_ERRORS 0` |

服务隔离：`30092` + `/var/tmp/douyin-u8` DB 快照 + 改名二进制 `douyin-u8`；脚本自起自停，只按 pid 文件/config 路径校验后 kill（**未使用 `pkill -x douyin`**）。

## 二、覆盖矩阵（页面 × 场景，正常/边界/异常三列是 check 数）

| 页面 | 正常 | 边界 | 异常 | checks | 角色 | 设备 |
|---|---|---|---|---|---|---|
| feed | 3 | 3 | 1 | 7 | guest | desktop/mobile/narrow |
| login | 1 | 1 | 1 | 3 | guest | desktop |
| video/:id | 3 | 1 | 1 | 5 | guest/user01/user02 | desktop/mobile |
| publish | 1 | 4 | 0 | 5 | guest/user01 | desktop/narrow |
| search | 3 | 1 | 1 | 5 | guest | desktop/mobile |
| messages | 5 | 2 | 0 | 7 | guest/user01 | desktop/mobile |
| settings | 3 | 4 | 0 | 7 | guest/user01 | desktop/mobile |
| notify-settings | 2 | 1 | 0 | 3 | guest/user01 | desktop |
| recycle | 2 | 1 | 0 | 3 | guest/user01 | desktop |
| history | 3 | 2 | 0 | 5 | guest/user01 | desktop/mobile |
| topic/:t | 1 | 1 | 1 | 3 | guest | desktop/mobile |
| relations/:id | 3 | 1 | 1 | 5 | guest/user01 | desktop |
| profile/:id | 3 | 2 | 1 | 6 | guest/user01/user02 | desktop/mobile |
| live | 2 | 1 | 1 | 4 | guest/user01 | desktop |
| live/:id | 6 | 3 | 1 | 10 | user01/user02/admin | desktop |
| admin | 2 | 1 | 1 | 4 | guest/user02/admin | desktop |
| admin/review | 2 | 1 | 1 | 4 | guest/user02/admin | desktop |
| 举报弹窗 | 2 | 2 | 1 | 5 | guest/user01 | desktop |

| 交互组 | checks | 覆盖点 |
|---|---|---|
| multitab | 2 | 同账号双标签复用登录态、独立路由 |
| polling | 4 | 消息 4s 轮询、切后台暂停、回前台恢复、离开停止 |
| upload | 4 | 真实 mp4 上传转码、发布 Feed、刷新后仍在 |
| duplicate | 1 | 60s 同内容评论去重 |
| back | 1 | feed 滚动位置返回恢复 |
| notify-jump | 1 | 通知按 video/actor 目标跳转 |
| register-409 | 1 | 重复注册提示「已注册」 |

> 口径：`异常` 只计显式 error 场景，「未登录访问」按 normal 记；`publish` 的 2 条超限提示为 XFAIL（P2-1），计入 `known_issues` 不计 failures。

## 三、断言基线落实（每页每次导航）

| 断言 | 实现 | 结果 |
|---|---|---|
| 无 `pageerror` | `Monitor` 监听 + 每场景断言 | 105 checks 全过 |
| 无 console error | 白名单 favicon/媒体 404；预期 401/409 显式放行 | 全过 |
| 无意外 4xx/5xx | `response` 监听；404/401/409 预期场景显式标注 | 全过 |
| 无横向溢出 | `scrollWidth <= innerWidth + 1`（3 种设备宽度） | 全过 |
| 关键文案存在 | 每页 1+ 语义锚点（标题/按钮/空态） | 全过 |
| 状态可恢复 | 隐私/免打扰/主题/详情页 reload、feed 返回滚动 | 全过 |

## 四、问题清单（P0–P3）

### P0 / P1

无。

### P2-1 上传文件校验的具体原因被通用文案覆盖

- 位置：`static/app.js:3251`（`syncPublishButtons()` 在 `!state.publishFile` 时无条件覆盖 `#publishNotice`），覆盖 `static/app.js:3311`（非视频）与 `static/app.js:3317`（>30MB）。
- 复现：user01 登录 → `#/publish` → 选 `.txt` 或 35MB `.mp4` → 期望「请选择视频文件（video/*）」/「文件超过 30 MB」，实际统一显示「请先选择视频文件（短视频 ≤60 秒…）」。
- 证据：XFAIL `[publish][user01][desktop][error] 非视频文件被拒绝` / `35MB 文件超限提示`；截图 `09-publish-notice-covered.png`。
- 影响：真实失败原因不可见（按钮仍禁用，功能未阻断），定 P2。

### P3-1 未登录点「举报」，提示 toast 被导航清掉

- 位置：`static/app.js:2769`（`toast('请先登录')`）→ 立刻 `location.hash='#/login'` → `static/app.js:3541`（`render()` 的 `clearToast()`）。
- 复现：游客打开 `#/video/<id>` → 点「⚑ 举报」→ 用户只看到跳转登录页，「请先登录」不可见。
- 证据：XFAIL `[report-modal][guest][desktop][error] 未登录提示 toast 可见`；跳转本身通过（`url_tail=login`），仅文案丢失，定 P3。

### P3-2 直播间在线数缺单位

- 位置：`static/app.js:2194`（`return \`在线 ${count}\``）。
- 复现：`#/live` 开播 → user02 进入 → 主播端头部显示「在线 2」（无「人」）。
- 证据：PASS `[live/:id][user01][desktop][boundary] 在线数随观众进入增长 | viewers=在线 2`（纯文案，定 P3）。

## 五、变异记录（两次改坏 → 红 → 还原 → 绿）

| # | 改坏点 | 红（输出摘要） | 还原 |
|---|---|---|---|
| A | 断掉 401 预期放行（`Monitor.problems` 不再豁免 `status of 401`） | `checks=3 failures=1`：`FAIL [login][guest][desktop][error] … console=…status of 401` | `checks=3 failures=0` |
| B | 横向溢出阈值反向（`sw <= iw + 1` → `sw <= iw - 1`） | `checks=7 failures=3`：feed 三设备全部 `overflow scrollWidth=…` | `checks=7 failures=0` |

命令：临时变异脚本 `/var/tmp/u8_mutate2.py`（改坏→跑子集→还原→复跑）；日志 `/tmp/u8_mut_A_red.log`、`/tmp/u8_mut_B_red.log`。

## 六、未覆盖项与理由

- **Tab 焦点/焦点陷阱与深浅色视觉回归**：只断言 Esc/Enter 与 `data-theme` 切换，未做 Tab 遍历、focus trap、逐页像素对比。
- **私信双向真实会话**：覆盖私信 tab、会话列表、`?dm=` 深链，未构造 user01↔user02 互发（会与 4s 轮询数据耦合，稳定性差）。
- **视频/评论下架后的 Feed 联动**：后台「下架内容」只在直播弹幕链路验证；视频下架会污染主数据（Feed 顺序/计数），留待隔离更彻底的批次。
- **>60 分钟长视频上传**：素材库无长视频（v001.mp4 为秒级），只验证前端时长文案与标题/标签校验。
- **并发多用户竞态**（除直播链路）：属后端并发测试范围，UI 侧只覆盖单用户重复提交。

## 七、复跑方法

```bash
cd /UserData/CodexWorkSpace/Go2cpp/user/modules/app/douyin
python3 scripts/ui_matrix.py                 # 自起 30092 隔离服务，重建 DB 快照
# 期望：checks=105 failures=0 known_issues=5，exit 0
```

e2e 复核（30080 副本；服务不存在时按 `/var/tmp/u8_e2e_svc.sh` 同样的 config 起）：

```bash
cd /UserData/CodexWorkSpace/Go2cpp/user/modules/app/douyin && python3 scripts/e2e_flow.py
# 期望：CONSOLE_ERRORS 0 / PAGE_ERRORS 0 / HTTP_ERRORS 0
```


## 八、修复状态（2026-12-02 01:05 复核）

| 问题 | 状态 | 提交 | 验证 |
|---|---|---|---|
| P2-1 上传校验原因被覆盖 | ✅ 已修 | `1dbb15c6` | `verify_u8_fix.py` A（「请选择视频文件（video/*）」）/ B（「文件超过 30 MB」）；`ui_matrix` 109/0/0 |
| P3-1 未登录举报 toast 不可见 | ✅ 已修 | `3c0e5164` | C：登录页 body 含「请先登录」；`loginNotice` 消费一次即清 |
| P3-2 在线数缺单位 | ✅ 已修 | `401dfc19` | D：「在线 1 人」；`ui_matrix.py` 同步加「人」断言 |
