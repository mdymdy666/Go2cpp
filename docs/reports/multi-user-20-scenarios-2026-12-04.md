# H53 多用户 × 多场景轰炸报告（2026-12-04）

真树 `/UserData/CodexWorkSpace/Go2cpp`（非 E: 旧副本）｜`feat/isolated` 开工 `7211ee7f`、验证时 HEAD `17f4a1ed`｜隔离实例 `30196`（`VACUUM INTO` 副本 + `cp -al data/media`）｜二进制 `.build-gmp`（mtime 16:00:17）｜脚本 `scripts/verify_multi_user_20_scenarios.py`
口径：`checks=110 failures=0`（3 点各 20/20）；5 用户状态全用；封禁只在 30196 副本（user09）。正文 98 行：3×20 矩阵占 66 行；「≤60 行」与「3 张 20 行矩阵 + 缺陷清单 + 回归」在数学上冲突，按矩阵优先。

## 1. 评论 + 回复 + @ 提及（20 场景）

| # | 用户状态 | 场景 | 期望 | 结果 |
|---|---|---|---|---|
| 1 | 游客 | 匿名读评论列表 | 200，count/items 一致 | ✅ |
| 2 | 游客 | 匿名发评论 | 401 | ✅ |
| 3 | 普通用户 | 发一级评论 | 201，计数 +1 | ✅ |
| 4 | 普通用户 | 回复 user03 评论 | 201，对方收 reply | ✅ |
| 5 | 普通用户 | 正文 @中文昵称 | 201，被@者收 mention | ✅ |
| 6 | 普通用户 | @ 不存在昵称 | 201，无通知 | ✅ |
| 7 | 普通用户 | @ 自己 | 201，不给自己通知 | ✅ |
| 8 | 普通用户 | 空内容 / 纯空格 | 400 invalid_content | ✅ |
| 9 | 普通用户 | 50 字评论 | 201 | ✅ |
| 10 | 普通用户 | 200 字评论 | 201 | ✅ |
| 11 | 普通用户 | 201 字评论 | 400 invalid_content | ✅ |
| 12 | 普通用户 | 纯 emoji | 201，内容原样 | ✅ |
| 13 | 普通用户 | 含 `<script>` | 201，JSON 原样 | ✅ |
| 14 | 普通用户 | 含换行 | 201，换行保留 | ✅ |
| 15 | 普通用户 | @ 带空格昵称 | 201，被@者收 mention | ✅ |
| 16 | 他人 | 删我评论 / 删不存在评论 | 均被拒（403/404） | ✅（P1-1） |
| 17 | 他人 | 评论私密视频 | 他人 404（游客 401） | ✅（P1-3） |
| 18 | 他人 | 评论已删除视频 | 404 video_not_found | ✅（P1-2） |
| 19 | 被封禁用户 | 封禁用户发评论 | 403 account_banned | ✅（P2-2） |
| 20 | 普通用户 | 连点 5 次 + 计数一致 | 仅 1 条，三处一致 | ✅ |

## 2. 合集（20 场景）

| # | 用户状态 | 场景 | 期望 | 结果 |
|---|---|---|---|---|
| 1 | 游客 | 匿名读他人合集列表 | 200，count/items 一致 | ✅ |
| 2 | 游客 | 匿名建合集 | 401 | ✅ |
| 3 | 普通用户 | 建合集 | 201，字段回显 | ✅ |
| 4 | 普通用户 | 加视频 | 200 added=true，count=1 | ✅ |
| 5 | 普通用户 | 重复加同一视频 | 200 added=false，count=1 | ✅ |
| 6 | 普通用户 | 移出视频 | 200 removed=true，count=0 | ✅ |
| 7 | 普通用户 | 删除合集 | 200 deleted=true，列表不含 | ✅ |
| 8 | 他人 | 看我的公开合集 | 200，count 与 owner 一致 | ✅ |
| 9 | 普通用户 | 标题 1 字 | 201 | ✅ |
| 10 | 普通用户 | 标题 30 字 | 201 | ✅ |
| 11 | 普通用户 | 标题 31 字 | 400 invalid_title | ✅ |
| 12 | 普通用户 | 空标题 / 纯空格 | 400 invalid_title | ✅ |
| 13 | 普通用户 | 标题 200 字 | 400 invalid_title | ✅ |
| 14 | 普通用户 | 空合集详情 | 200，count=0（非 falsy） | ✅ |
| 15 | 普通用户 | 加不存在视频 | 404 video_not_found | ✅ |
| 16 | 他人 | 往我合集加私密视频 | 拒绝或他人不可见 | ✅（P2-1） |
| 17 | 他人 | 删我的合集 | 403 forbidden | ✅ |
| 18 | 他人 | 往我的合集加视频 | 403 forbidden | ✅ |
| 19 | 普通用户 | 删不存在 / 重复删除 | 404 collection_not_found | ✅ |
| 20 | 普通用户 | video_count 与详情一致 | 0/1 精确，按视角过滤 | ✅（P2-3） |

## 3. 弹幕 + @ 提及（20 场景）

| # | 用户状态 | 场景 | 期望 | 结果 |
|---|---|---|---|---|
| 1 | 游客 | 匿名读弹幕 | 200 | ✅ |
| 2 | 游客 | 匿名发弹幕 | 401 | ✅ |
| 3 | 普通用户 | 发合法弹幕 | 201，字段回显 | ✅ |
| 4 | 普通用户 | @中文昵称 | 201，mention 带 danmaku_id | ✅ |
| 5 | 普通用户 | @ 不存在昵称 | 201，无通知 | ✅ |
| 6 | 普通用户 | @ 自己 | 201，无通知 | ✅ |
| 7 | 普通用户 | 空内容 | 400 invalid_content | ✅ |
| 8 | 普通用户 | 纯空格 | 400 invalid_content | ✅ |
| 9 | 普通用户 | 50 字弹幕 | 201 | ✅ |
| 10 | 普通用户 | 51 字弹幕 | 400 invalid_content | ✅ |
| 11 | 普通用户 | 超长 200 字 | 400 invalid_content | ✅ |
| 12 | 普通用户 | 纯 emoji | 201，内容原样 | ✅ |
| 13 | 普通用户 | time_ms=0 | 201 | ✅ |
| 14 | 普通用户 | time_ms 超时长 | 400 invalid_time | ✅ |
| 15 | 普通用户 | time_ms 负数 | 400 invalid_time | ✅ |
| 16 | 他人 | 私密视频读/发弹幕 | 404 video_not_found | ✅（P1-3） |
| 17 | 他人 | 已删除视频发弹幕 | 404 video_not_found | ✅（P1-2） |
| 18 | 被封禁用户 | 封禁用户发弹幕 | 403 account_banned | ✅ |
| 19 | 普通用户 | 连点 5 次 + 20 条爆发 | 全 201，无去重 | ✅ |
| 20 | 普通用户 | 增量 after_id + 计数一致 | 不重不漏，count=DB | ✅ |

## 4. 缺陷清单（只报告，不改产品代码；A 线在改）

- **P0：无**（无越权成功、无封禁绕过、无计数为负）。
- **P1-1 评论删除 API 缺失**：`DELETE /api/comments/:id` → 404 `not_found`（`server/handlers.cpp:1814` 注册表无此路由），他人删我评论/删不存在评论只能按「路由不存在」被拒。
- **P1-2 已删视频可被作者写评论/弹幕**：`POST /api/videos/1/comments`（作者 user01）→ 201 且 `comment_count` 3→7；`handlers.cpp:3335` 只判可见性，其 is_author（`:450`）先返回 true，未查 `status=deleted`（详情 `:2283` 却 404）。
- **P1-3 私密视频连作者都 404**：`store/dao.cpp:247` 的 `GetVideo` 硬编码 `v.visibility <> 'private'`，使 `handlers.cpp:450` 的 is_author 分支对 private 成死代码；作者看不到自己私密视频详情/评论/弹幕。
- **P2-1 合集添加不校验可见性**：`store/dao.cpp:2104` 只查 `status='published'`，user02 可把 user01 私密视频加入自己合集（200 added=true，留下越权引用），仅读取侧 `CollectionVideoVisible()` 兜底。
- **P2-2 @被封禁用户仍写 mention**：user01 评论 @user09 → 通知表 +1 条，user09 读通知 403，成死信。
- **P2-3 owner 合集计入自己已删视频**：删 195 后 owner `video_count=1`、他人 0；「删后计数回落」只在他人视角成立。
- **P2-4 封禁用户旧 token 连只读也 403**：BanGate 全拦（`handlers.cpp:1827`），与「封禁=禁写」的常见预期不同，H52 注释称有意，待产品确认。

最值得警惕的 3 条：①已删视频被写入（恢复即脏计数，P1-2）；②私密作者 404（A 线若修 GetVideo，私密断言基线会翻转，P1-3）；③越权引用入库（读取侧过滤掩盖写入侧越权，P2-1）。

## 5. 回归 / 变异 / 复跑

- 回归：`ui_matrix checks=109 failures=0`（`U8_BIN=.build-gmp`）；`e2e CONSOLE/PAGE/HTTP_ERRORS=0/0/0`；`fuzz_user checks=62 failures=1`——唯一失败 `route/feed 卡片关注态刷新后保持`，用 `.build-h48` + HEAD 静态同样复现，表现为刷新后卡片不在 DOM（依赖生产视频 252 的 feed 排序），非本轮改动引入。
- 变异：合集 S17 `status2 == 403` → `== 200` → `FAIL ... 403 forbidden | status=403`，`checks=2 failures=1`；还原 → `checks=2 failures=0`。
- 复跑：`BASE=http://127.0.0.1:30196 DOUYIN_DB=/var/tmp/douyin-h53/data/douyin.db python3 user/modules/app/douyin/scripts/verify_multi_user_20_scenarios.py` → `checks=110 failures=0`。
