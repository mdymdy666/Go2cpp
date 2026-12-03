# 抖音多标签强制隔离（H41）— 2026-12-04

真树 `/UserData/CodexWorkSpace/Go2cpp` @ `c214db31`（feat/isolated；本 H41 提交见 `git log`）；非 E:\CodexWorkspace\Go2Cpp 旧副本。

## 1. 结论

token 改存 sessionStorage（每标签独立）+ 删除 storage 跨标签同步；账号缓存已按 user_id 分区。双标签验收改前 `checks=26 failures=11` → 改后 `26/0`；变异回退 → `11`，还原 → `0`。

## 2. 存储 key 审计（`static/app.js`，`grep -n "localStorage\|sessionStorage"`）

| key | 用途 | 账号相关 | 策略 |
|---|---|---|---|
| `douyin_token` | 登录 Bearer token | 是 | **sessionStorage**（每标签独立；新标签需重新登录） |
| `douyin_seen_v1_u<uid>` / `_guest` | Feed 已看去重 | 是 | localStorage，key 按 uid 分区（H10 已有，未再改） |
| `douyin_progress_u<uid>_<id>` / `_guest` | 播放进度 | 是 | localStorage，按 uid 分区（H10 已有，未再改） |
| `douyin_theme` | 主题 | 否 | localStorage 全局（跨标签共享，保留） |
| `douyin_speed` | 播放倍速 | 否 | localStorage 全局（跨标签共享，保留） |

改造后 `localStorage` 调用仅剩 theme/speed/progress/seen 与一次 `removeItem('douyin_token')` 迁移清理；`syncAuthAcrossTabs` 计数 `0`。

## 3. 改动

- `static/app.js`：`AUTH.token` 初始化只读 sessionStorage（删除 localStorage 回退）；`setAuth` 只写 sessionStorage 并清历史遗留的 localStorage token；删除 `syncAuthAcrossTabs`（含 H40 dirty 分支）与 `window.addEventListener('storage', ...)`（`-34/+8` 行）；`static/index.html` `v=20261203u → w`。
- `scripts/verify_tab_isolation.py`（新）：同一 context 两个 page；A=user01、B=user02，覆盖 A 点赞/关注/发弹幕/改昵称、A 退出、A/B 刷新。

## 4. 双标签验证数字（自起 30198 + `/var/tmp/douyin-h41` DB 副本，不碰真库）

- 改前（HEAD 版）：`checks=26 failures=11`——红项含 localStorage 残留 token、B 被 A 串号、A 被 B 登录踢、A 刷新变 user02、A 写操作 401×5、A 退出后 B 被踢、B 刷新变游客。
- 改后：`checks=26 failures=0`。
- 关键断言：`localStorage 不残留 token`、`B 登录后 A 仍 user01`、`A 刷新仍 user01`、`A 退出后 B 仍 user02`、`B 刷新仍 user02`、`B 点赞/关注/昵称/token 不变` 全 PASS。

## 5. 变异（红 → 还原绿）

- 变异：把 app.js 回退为 HEAD 版（token 写 localStorage + 恢复 storage 监听）→ `checks=26 failures=11`。
- 还原：`checks=26 failures=0`。

## 6. 回归

- `ui_matrix`：`checks=109 failures=0`（多标签用例改为「第二标签为独立游客」）；`e2e`（`BASE=http://127.0.0.1:30198`）：`CONSOLE/PAGE/HTTP = 0/0/0`。
- `fuzz_user`：`checks=53 failures=0`（4 条多标签用例同步到隔离语义）；`verify_whep`：`checks=18 failures=0`（404 回退的 console error 为用例预期）。

## 7. 代价与边界

- 新标签/新 window 不再继承登录态，需重新登录；刷新保留（sessionStorage 同标签保留）。这是隔离的代价，可接受。
- 同账号多标签不再互踢；退出只清本标签。未做「最近账号」只读提示（避免任何自动登录路径）；旧 localStorage token 由下一次 `setAuth/clearAuth` 清除。
