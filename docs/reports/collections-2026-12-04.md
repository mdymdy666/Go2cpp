# 视频合集最小可用（H48，2026-12-04）

## 本轮结论
**完成**——`collections`/`collection_videos` 2 张表、5 条 API（列表/创建/详情/加视频/删视频）与 4 处前端入口已交付；隔离实例 30198 上 `checks=53 failures=0`；代码在 `7c7470d1`；30080 未重启（新表/新路由需重启生效）。

## 核心判断
**合集与话题/收藏的边界（为什么合集不是收藏）**
- 收藏是「单视频布尔 + 私有」：`favorites` 有 `UNIQUE(user_id, video_id)`、`folder` 固定默认、只出现在本人「收藏」tab；它回答「我是否留存了这条」，没有标题/描述/顺序，也不能公开陈列。
- 话题是平台侧反向聚合：`tags/video_tags` 由视频内容属性推导，一个视频天然可属多个话题；它不是用户组织行为，话题页是发现入口而不是个人策展。
- 合集是用户显式命名、有序、可公开的二次分发容器：`collections` 有 title/description/cover，`collection_videos` 以 `(collection_id, video_id)` 主键去重、`position` 定序；同一视频可进多个合集。复用收藏会破坏其既有唯一语义与「仅自己可见」，故新建两张表。

## 本轮拆解
| 任务 | 负责 | 状态 |
|---|---|---|
| schema 2 表 2 索引 + DAO（懒建兜底）+ 5 条 API（400/401/403/404/422 分支） | H48 | 完成 |
| 前端：我的合集/合集详情/加入合集弹窗/他人主页只读区 + 样式 | H48 | 完成 |
| `verify_collections.py` + 变异 + 5 项回归 + 报告 | H48 | 完成 |

## 验收（我亲自跑）
- `BASE=http://127.0.0.1:30198 python3 user/modules/app/douyin/scripts/verify_collections.py` → `checks=53 failures=0`（建合集→加 2 视频→详情顺序→重复加入不重复→列表 `video_count=2`/封面回退→删除与重加→权限→页面渲染）。
- 回归（30198 干净快照、同一二进制）：`verify_comments_real` `69/0`、`verify_danmaku` `31/0`、`verify_creator_stats` `30/0`、`ui_matrix --base 30198` `109/0`、`e2e_flow` `CONSOLE/PAGE/HTTP_ERRORS 0/0/0`。
- 变异：`store/dao.cpp` 的 `INSERT OR IGNORE INTO collection_videos` 改成 `INSERT INTO`（去掉去重）→ `checks=48 failures=2`（`重复加入 200 且 added=false | status=400 added=None`、`重复加入后 video_count 仍为 2 | count=None`，随后 UI 等弹窗关闭超时）；还原 → `checks=53 failures=0`。
- 30198 环境：`/var/tmp/douyin-h48`（`VACUUM INTO` 快照 + `cp -al data/media`），二进制 `.build-h48/user/modules/app/douyin/douyin`，`DOUYIN_ADMIN_USERS=user01`（`ui_matrix` 管理员场景需要）。

## 打回 / 返工
无

## 踩坑 / 发现
- 预期「合集 = 收藏加个名字」，实际 `favorites` 的 `UNIQUE(user_id, video_id)` 让同一视频无法进第二个合集，且私有语义与公开陈列冲突，只能新建表。
- 预期 30198 静态文件热更即可，实际 config 的 `static_dir` 指向 `/var/tmp/douyin-h48/static` 副本；改前端后必须重新 `cp -a`，否则页面测的是旧 JS。
- 预期回归可并行，实际 30198 登录限流（5 次/分钟）会把 `verify_creator_stats` 打成 429；必须串行。`e2e_flow` 会写 E2E 评论污染 `verify_comments_real` 的「无占位评论」断言，故 comments 必须在 e2e 之前跑（本轮首跑就因此 69/5，换干净快照后 69/0）。
- 预期 Router 注册顺序会影响 `/api/collections/:id` 与列表，实际段数不同不会误命中；真正要守的是每个写接口的 owner 校验（已加 403）。

## 风险 / 下一步
| 风险 | 影响 | 缓解 |
|---|---|---|
| 30080 未重启 | 新 API 404，合集入口报错；他人主页合集区为空 | 父 agent 重启后跑验收 |
| 无「删除合集」接口 | 只能移出视频，空合集残留 | 下轮补 `DELETE /api/collections/:id` |
| 只展示 published 视频 | 作者把视频转私密后计数下降 | 与详情一致，属预期 |

下一步：父 agent 重启 30080 后执行 `BASE=http://127.0.0.1:30080 python3 user/modules/app/douyin/scripts/verify_collections.py`，期望 `checks=53 failures=0`。

## 验收自检（大任务 1 口径）
- [x] `verify_collections.py` → `checks=53 failures=0`
- [x] `verify_comments_real` `69/0` · `verify_danmaku` `31/0` · `verify_creator_stats` `30/0`
- [x] `ui_matrix` → `checks=109 failures=0`
- [x] `e2e_flow.py` → `CONSOLE/PAGE/HTTP_ERRORS 0/0/0`
