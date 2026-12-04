# H55 多用户 × 多场景轰炸 · 第二批报告（2026-12-04）

真树 `/UserData/CodexWorkSpace/Go2cpp`（非 E: 旧副本）｜`feat/isolated` 开工 `250a60f4`、验证时 HEAD `03b9e3e3`｜隔离实例 `30197`（`VACUUM INTO` 副本 + `cp -al data/media`）｜固定二进制 `/var/tmp/douyin-h55/douyin-h55-bin`（源自 `.build-gmp` 16:27，md5 `25f8a6ca935a14df49d82bbdce590641`；A 线仍在构建，复制后锁死）｜脚本 `user/modules/app/douyin/scripts/verify_multi_user_20_scenarios_batch2.py`
口径：`checks=195 failures=0`（3 点各 20/20 场景），`observes=2`；5 用户状态每点都用；封禁只在 30197 副本（user09）。正文 95 行：「≤60 行」与「3 张 20 行矩阵 + P0/P1/P2 + 回归」数学冲突，按 H53 先例以矩阵优先。

## 1. 点赞 / 收藏 / 关注（20 场景）

| # | 用户状态 | 场景 | 期望 / 结果 |
|---|---|---|---|
| 1 | 游客 | 匿名详情三态与计数 | 200，liked/favorited/author_following=false ✅ |
| 2 | 游客 | 匿名点赞/收藏/关注 | 三个写接口均 401 ✅ |
| 3 | user01 | 点赞 user03 视频 225 | 200，like_count 0→1，详情 liked=true ✅ |
| 4 | user01 | 已赞连点 5 次 | 仍 1，DB 1 行（幂等）✅ |
| 5 | user01 | 取消赞 + 重复取消 | 1→0，重复仍 0 ✅ |
| 6 | user01 | 收藏 + 重复 + 收藏列表 | created 幂等，favorite_count=1 ✅ |
| 7 | user01 | 取消收藏 + 重复取消 | removed=true→false，计数 0 ✅ |
| 8 | user01 | 关注 user03 + 重复关注 | following=true 幂等，粉丝数 +1，is_following=true ✅ |
| 9 | user01 | 关注后 feed 卡片「已关注」 | card.author_following=true，计数与详情一致 ✅ |
| 10 | user01 | 取关 + 重复取关 | 粉丝 -1，is_following=false，removed=false ✅ |
| 11 | user01 | 点赞/收藏/关注不存在资源 | 404 / 404 / 404 user_not_found ✅ |
| 12 | user02 | 私密视频点赞/收藏 | 他人 404；作者本人 200（新构建 P1-3 已修）✅ |
| 13 | banned | user09 点赞/收藏/关注/读 | 全部 403 account_banned ✅ |
| 14 | user01 | 对已下架视频点赞/收藏 | 404；admin 恢复后 200 ✅ |
| 15 | user01 | 对已删除视频点赞/收藏 | 404；恢复后无点赞明细 ✅ |
| 16 | user01 | 关注自己 / 冒用 follower id | 400 invalid_follow_pair / 403 forbidden ✅ |
| 17 | user02 | 并发 20 次点赞 195 | 全 200，count 只 +1，DB 1 行 ✅ |
| 18 | user01 | 点赞后视频被删再恢复 | 删除期 404，恢复后计数/明细保留 ✅ |
| 19 | user01 | 详情/feed/个人页三处一致 | like/favorite 三处相等，「喜欢」列表含该视频 ✅ |
| 20 | user02 | 取消 user01 的赞/关注 | 只影响自己，user01 的赞与关注关系不动 ✅ |

## 2. 草稿箱（20 场景）

| # | 用户状态 | 场景 | 期望 / 结果 |
|---|---|---|---|
| 1 | 游客 | 草稿箱 / 存稿 / 发布 | 均 401 ✅ |
| 2 | user01 | 存草稿 | 201，status=draft，标题/作者回显 ✅ |
| 3 | user01 | 草稿箱列表 | count=items，含两条新建草稿，带 transcode_status ✅ |
| 4 | user01 | 空/纯空格/1 字标题 + 6 标签 | 400 invalid_title ×3、400 invalid_tags ✅ |
| 5 | user01 | 标题 100 / 101 字 | 201 / 400 invalid_title ✅ |
| 6 | user01 | 草稿 ID 不存在 | GET 404、发布 404 ✅ |
| 7 | user01 | 继续发布（`#/publish?draft=ID` 等价） | 200 published，草稿箱消失，作品列表出现 ✅ |
| 8 | user01 | 重复发布同一草稿 | 409 invalid_state（连点两次稳定 409）✅ |
| 9 | user01 | 删除草稿 | 200 prev_status=draft，列表消失，回收站可见，再删 409 ✅ |
| 10 | user01 | 草稿列表分页 | limit=1 返回 1 条且 count=1；limit=1000 夹到 ≤100 ✅ |
| 11 | user01 | 个人页作品数 vs 草稿箱 | stats.videos=28 / 公开 3 / 草稿 2 → OBSERVE P2-1 ✅ |
| 12 | user02 | 读/发布 user01 草稿 | 草稿箱不含；publish 403 forbidden ✅ |
| 13 | user02 | 他人/游客读草稿详情 | 均 404（作者 200），不泄露 ✅ |
| 14 | user01 | 草稿媒体文件不存在 | 可存/可发布 200，feed 过滤掉（P2-3 无转码校验）✅ |
| 15 | user01 | 重复上传同文件 | 同 Idempotency-Key → 200 idempotent 同 id；新 key → 新草稿 ✅ |
| 16 | user01 | 上传转码中切页再回来 | status 200、草稿仍在、详情 200、feed 不含；最终 done/failed ✅ |
| 17 | user01 | 草稿重复提交（连点发布） | 200 → 409，只 1 条 published ✅ |
| 18 | banned | user09 草稿箱/存稿/发布 | 全部 403 account_banned ✅ |
| 19 | user03 | 本人草稿全流程 + 删 user01 草稿 | 201→列表→发布 200；删他人 403 ✅ |
| 20 | user01 | 发布后草稿消失且视频出现 | 草稿箱无、详情 200、feed 可检索 ✅ |

## 3. 权限边界（管理端 + 本人资源，20 场景）

| # | 用户状态 | 场景 | 期望 / 结果 |
|---|---|---|---|
| 1 | admin(user01) | GET /api/admin/users | 200，total/count/items，行含 status/video_count/follower_count ✅ |
| 2 | user02 | 非 admin / 游客访问 admin | 403 forbidden / 401 ✅ |
| 3 | admin | 封禁 user02 | 200 banned，DB 变更，审计 ban_user ✅ |
| 4 | banned | 封禁后旧 token 写/读 | 403 account_banned（读也拦）✅ |
| 5 | admin | 重复封禁 | 两次均 200，DB 仍 banned，审计累加 2 条 ✅ |
| 6 | admin | 解封 + 旧 token | 200 active；旧 token 401；重登后写操作 200 ✅ |
| 7 | admin | 封不存在/自己/非法 id | 404 user_not_found / 400 cannot_ban_self / 404 ✅ |
| 8 | admin | 下架 user02 视频 196 | 200；匿名/作者详情 404；feed 无；非 admin 下架 403 ✅ |
| 9 | admin | 恢复 196 | 200；详情 200；feed 恢复 ✅ |
| 10 | admin | 下架不存在视频 | 404 video_not_found ✅ |
| 11 | admin | 审核队列 / 理由 | admin 200；user02 403 forbidden_admin；游客 401 ✅ |
| 12 | user01 | 改他人资料（body 注入 user_id=2） | 只改 token 本人，user02 昵称不变 ✅ |
| 13 | user01 | 删/恢复 user03 视频 | 删 403；恢复 user03 删的视频 403（无越权）✅ |
| 14 | user02 | 看 user02↔user03 私信 | user01 读 peer2/peer3 均不含 secret；user02 自己可见 ✅ |
| 15 | admin | 用 user02 的 draft id 发布 | 403 forbidden（身份不豁免作者校验）✅ |
| 16 | banned | 封禁后内容/评论处理 | 196 详情/feed 仍可见、评论仍可读 → OBSERVE P1-1 ✅ |
| 17 | admin | 审计日志 | ban/unban/take_down/restore 四类 action 均存在 ✅ |
| 18 | banned | 封禁 token 调 admin 写接口 | 403 account_banned（先于权限判断）✅ |
| 19 | admin | 非法 id | admin/user/video 非法 id 均 404/400，无 500 ✅ |
| 20 | admin | stats + 审核动作不存在 | 200 结构完整；approve 999999 → 404 review_not_found ✅ |

## 4. 缺陷清单（只报告不改；A 线在改 `handlers.cpp`/`dao.*`）

- **P0：无**（无越权成功、无封禁绕过、无重复计数/负计数）。
- **P1-1 封禁不处理内容**：`user02` 被封后其视频 196 详情仍 200、仍在 feed，评论仍可读；后端只做 token 闸门（`server/handlers.cpp:1827` BanGate），`Dao::ListFeed` 不查 `users.status`。若产品语义是「封禁=内容隐藏」则为 P1，需产品确认。
- **P2-1 `stats.videos` 口径含草稿/已删**：`Dao::GetUserStats`（`store/dao.cpp`）`COUNT(*) FROM videos WHERE author_id=?` 不过滤 status，个人页 stats=28、公开列表=3、草稿=2，三处对不上（B-S11）。
- **P2-2 删除草稿进回收站 7 天**：`DELETE /api/videos/:id` 对 draft 走 `SoftDeleteVideo`（`store/dao_social.cpp:1024`），草稿「删除」实为可恢复软删，与「草稿箱删掉即消失」的常见预期不同。
- **P2-3 publish 不校验转码/文件存在**：幽灵媒体路径的草稿 `POST /:id/publish` 仍 200，只靠 feed 的 `DropUnplayableVideos` 兜底；若从个人页/深链进入会看到不可播作品。
- **P2-4 收藏通知复用 `like` 类型**：`Dao::AddFavorite` 写 `AddNotification(..., "like", ...)`（`store/dao_social.cpp:517` 附近），消息中心无法把「赞」与「收藏」分开计数。

## 5. 回归 / 变异 / 复跑

- 回归：`ui_matrix checks=109 failures=0`（`U8_BIN=.build-gmp`，自起 30092）；`e2e CONSOLE/PAGE/HTTP_ERRORS=0/0/0`（30080）；H53 `verify_multi_user_20_scenarios` 当前版 `117/0`、HEAD 版 `110/0`（均 30197 同一固定二进制）。
- 变异：A-S04 幂等断言 `after == before` 改 `after == before + 5` → `FAIL 计数只 +1 | before=1 after=1 rows=1`，`checks=2 failures=1`；还原 → `checks=2 failures=0`。
- 复跑：`BASE=http://127.0.0.1:30197 DOUYIN_DB=/var/tmp/douyin-h55/data/douyin.db python3 user/modules/app/douyin/scripts/verify_multi_user_20_scenarios_batch2.py` → `checks=195 failures=0`。
- 版本备注：30197 首启用 16:00 二进制时 A-S12 观察到「作者点赞自己私密视频 404」（P1-3）；换 16:27 构建（md5 `25f8a6ca`）后为 200，故最终口径以固定副本为准。
