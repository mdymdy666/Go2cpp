# Go2Cpp 抖音（短视频平台）骨架 + HTTP + Web UI

2026-11-30 交付：**骨架 + 种子数据 + HTTP 接线 + 暗色移动端 UI**。
需求基线见 `docs/plans/douyin-requirements-2026-11-30.md`；后端为 C++20 +
`go2cpp::storage::DB`（SQLite）+ `go2cpp::bento::HttpServer`，前端为纯
HTML/CSS/JS（无框架），种子媒体为 Pexels 真实实拍素材（9 个源裁剪 60 段，manifest 见 `data/media/REAL-SOURCES.json`）。

## 目录结构

```
user/modules/app/douyin/
  main.cpp              # 入口：--config / --data-dir / --check / --serve
  config.ini            # host=127.0.0.1 / port=30080 / data_dir / schema_path / static_dir
  CMakeLists.txt        # 子目录模式（由 user/modules/app/CMakeLists.txt 的 add_subdirectory 引入）
  model/models.h        # User/Video/Tag/Comment/Notification + 手写 JSON
  store/schema.sql      # 9 张表 + 索引 + user_version=1
  store/database.{h,cpp}# go2cpp::storage::DB 打开 / WAL / schema 装载
  store/dao.{h,cpp}     # 查询 + 幂等点赞/关注 + 用户聚合 + 通知分页
  server/http_types.*   # 路由层 DTO（Request/Response/UrlDecode）
  server/router.h       # 方法 + `:param` 路径匹配
  server/handlers.*     # 15 条 API handler
  server/bento_adapter.{h,cpp} # bento::HttpServer ↔ Router / 静态文件适配
  media/media_pipeline.*# ffmpeg 合成/抽帧/ffprobe（供上传转码复用）
  static/index.html     # Web UI 外壳（底部五栏导航）
  static/styles.css     # 暗色抖音风格、卡片圆角、骨架屏/空态/错误态
  static/app.js         # hash 路由 + 6 个页面 + fetch/无限滚动/表单校验
  static/screenshots/   # headless 截图（scripts/screenshot_ui.py 生成）
  scripts/reset_data.sh # 备份 data/backup-<ts>/ 后清空 data/
  scripts/seed_data.py  # 30 用户 + 60 有声视频 + 互动 + 标签
  scripts/verify_seed.py# SQL 计数 + ffprobe 逐视频验收
  scripts/smoke_http.sh # curl 冒烟（15 条路由 / 静态 / Range / 幂等点赞）
  scripts/screenshot_ui.py # Playwright headless 冒烟 + 截图（绝不弹窗）
  data/                 # douyin.db + media/（媒体不入库，可复现）
```

## 构建

`douyin` 已注册为 `user/modules/app` 的子目录（`add_subdirectory(douyin)`），
不能再用 `cmake -S user/modules/app/douyin` 单独配置。HTTP 需要顶层打开 Bento：

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -S . -B .build-douyin-full \
  -DCMAKE_BUILD_TYPE=Release \
  -DGO2CPP_WITH_BENTO=ON \
  -DGO2CPP_BUILD_TESTS=OFF
cmake --build .build-douyin-full --target douyin -j"$(nproc)"
```

产物：`.build-douyin-full/user/modules/app/douyin/douyin`。

说明：`user/modules/app` 在顶层 CMakeLists 第 188 行被引入，早于
`Go2CppStorage.cmake`（第 238 行），因此 `go2cpp_storage` 目标在 douyin 目录
里通常不存在。`douyin/CMakeLists.txt` 沿用原独立构建方式直接编
`src/storage/db.cpp` + `go2cpp_log`，不依赖 `GO2CPP_WITH_SQLITE` 开关；若未来
顶层调整顺序、`TARGET go2cpp_storage` 存在则自动改链该目标。

未打开 Bento 时仍可构建骨架（`--check` 可用），CMake 明确打印
`douyin: bento http 未启用，跳过`，`--serve` 会返回 1 并提示重建。

## 启动方式

```bash
cd /UserData/CodexWorkSpace/Go2cpp
# 数据验收（SQL 计数 + 音轨标记；不监听端口）
./.build-douyin-full/user/modules/app/douyin/douyin \
  --config user/modules/app/douyin/config.ini --check

# HTTP 服务：127.0.0.1:30080（Ctrl-C / SIGTERM 优雅退出）
./.build-douyin-full/user/modules/app/douyin/douyin \
  --serve --config user/modules/app/douyin/config.ini
```

- 端口固定 **30080**，绑定 **127.0.0.1**（可在 `config.ini` 改 host/port）；
- 静态目录、数据目录均相对 `config.ini` 所在目录解析，可从仓库根启动；
- `data/media/` 通过 `/media/**` 挂出，`http::StaticFiles` 支持 Range（视频拖动）。

## HTTP 路由（38 条，v3/v4 新增见文末）

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/healthz` | 进程存活 |
| GET | `/readyz` | 数据就绪（users/videos>0） |
| GET | `/api/stats` | 9 张表计数 |
| GET | `/api/users?limit&offset` | 用户列表 |
| GET | `/api/users/:id` | 用户详情 |
| GET | `/api/users/:id/stats` | **UI 补充**：作品/获赞/粉丝/关注 |
| GET | `/api/tags?limit` | 标签库（按视频数倒序） |
| GET | `/api/videos?limit&before_id` | 视频列表（id 游标） |
| GET | `/api/feed?tab=recommend\|following&limit&cursor&exclude` | 推荐（按 A/B 变体：`control` 时间序 / `treatment` 热度×时效衰减×新作者加权）/ 关注（需登录，时间倒序）；`exclude` 去重，`next_cursor` 游标；登录态以 token 用户为 `viewer_id` 双向过滤拉黑作者，响应含 `ab_variant` |
| GET | `/api/search?q&type=video\|user\|tag&sort=time\|hot\|duration&limit&offset` | 服务端搜索；空结果带 `suggestions`；`browse=1` 返回热门视频 |
| GET | `/api/search/hot?limit&date` | 热搜榜（published 播放量/视频数聚合，默认前 10；`date=YYYY-MM-DD` 当日） |
| GET | `/api/search/suggest?q&limit` | 联想（标签/用户/标题前缀，≤10 条，q≥2 字节） |
| GET | `/api/videos/:id` | 视频详情（含标签）；`visibility=followers` 仅作者本人/已关注者可见，其余 404 |
| GET | `/api/videos/:id/comments?limit` | 评论（含二级回复；每条含 `parent_id` / `parent_user` / `parent_content_preview`，前端按 `parent_id` 分组嵌套） |
| POST | `/api/videos/:id/like?user_id=` | 幂等点赞，计数上限 500 |
| POST | `/api/users/:id/follow?followee_id=` | 幂等关注 |
| GET | `/api/notifications?user_id&limit&before_id` | **UI 补充**：通知列表 + 未读数 |
| GET | `/api/routes` | 路由表文本（15 条） |

静态映射：

| 路径 | 目录 | 说明 |
|---|---|---|
| `/`、`/index.html` | `static/` | Web UI 入口 |
| `/static/**` | `static/` | CSS/JS/截图，`sendfile` + ETag |
| `/media/**` | `data/media/` | 封面/头像/视频，支持 `Range` |

`GET /api/routes` 可直接核对 15 条路由；未命中 API 且不是静态文件时返回
`404 {"error":"not_found"}`。

## Web UI（6 个页面，v3 新增 6 个见文末）

hash 路由，无需构建步骤；底部导航：首页 / 搜索 / 发布 / 消息 / 我。

| 路由 | 页面 | 能力 |
|---|---|---|
| `#/feed` | 首页 Feed | 视频卡片（封面/标题/作者/点赞/标签）、IntersectionObserver 无限滚动、骨架屏 |
| `#/video/:id` | 视频详情 | `<video controls>` 播放（封面 poster）、点赞、评论列表、关注、收藏/分享入口 |
| `#/publish` | 发布页 | 文件选择/拖入 + 本地预览、标题 2–30 字、≤5 标签校验；**演示模式**（未接上传） |
| `#/profile/:id` | 个人主页 | 头像/昵称/简介、作品数/获赞/粉丝/关注、作品网格 |
| `#/search?q=` | 搜索页 | 输入框（160ms 防抖）、热门标签云、按标题/作者/标签本地过滤 60 条视频 |
| `#/messages` | 消息页 | 通知列表（赞/评论/回复/关注/系统/审核）、未读行高亮、底部红点 |

三态（强制）：

- **loading**：每页骨架屏（shimmer）；
- **empty**：空态图标 + 引导文案（如无视频、无搜索结果、无通知）；
- **error**：`⚠` + 错误信息 + 重试按钮（`data-action="retry"` 重新拉取）。

UI 数据均来自真实 API；以下写操作尚无接口，按钮会明确提示 **演示模式**：
上传/转码、发表评论、收藏、通知已读、编辑资料。点赞与关注是真实写入
（幂等，可重复调用）。

## 数据契约与种子规模

`users` / `videos` / `tags` / `video_tags` / `likes` / `comments` /
`follows` / `favorites` / `notifications` 共 9 张表，字段与索引见
`store/schema.sql`。时间统一 Unix 秒；媒体路径相对 `data/`。

30 用户（`user01`..`user30`）、60 视频（30 作者、24 标签、173 条视频-标签、
每视频 1–5 标签）、988 点赞明细、1454 评论、225 关注、509 收藏、101 通知。
`--check` 实测：30 用户 / 60 视频 / 60 条 AAC 音轨 / 标签数 1..5 无越界。

两点如实说明：

1. **点赞明细 ≤ 30/视频**：`likes` 有 `UNIQUE(user_id, video_id)`，用户只有 30 个；
   `videos.like_count` 是业务计数（0–500），与明细行数不必相等。
2. **密码哈希是演示态**：`sha256$<salt>$<hex>`，不是 bcrypt/argon2。

## 数据生成（可复现）

```bash
cd user/modules/app/douyin
bash scripts/reset_data.sh      # 备份 data/ 到 data/backup-<ts>/ 后清空
python3 scripts/seed_data.py    # 生成 DB + 60 个 mp4/封面/头像（约 1.5 分钟）
python3 scripts/verify_seed.py  # SQL + ffprobe 验收，PASS/FAIL
```

种子随机种子固定为 `20261130`；重跑得到同一批互动数据，媒体编码可能因
ffmpeg 版本略有差异。

## headless 测试（强制）

**所有 UI 调试/测试/截图必须 headless**：Playwright `headless=True` 或
Chromium `--headless=new`；**不得弹窗、不得抢焦点、不得 `xdg-open`**。

```bash
cd /UserData/CodexWorkSpace/Go2cpp

# 1) 启动服务（后台；测试结束 kill）
./.build-douyin-full/user/modules/app/douyin/douyin \
  --serve --config user/modules/app/douyin/config.ini > /tmp/douyin-serve.log 2>&1 &
SERVER_PID=$!
trap 'kill "$SERVER_PID" 2>/dev/null || true' EXIT
sleep 1

# 2) curl 冒烟：15 条路由 / 静态 / Range / 幂等点赞
bash user/modules/app/douyin/scripts/smoke_http.sh

# 3) Playwright headless：6 页交互断言 + 截图 → static/screenshots/
python3 user/modules/app/douyin/scripts/screenshot_ui.py

# 4) 清理（trap 已覆盖；手动确认）
kill "$SERVER_PID" 2>/dev/null || true
```

Playwright 依赖（WSL 已在本机验证）：

```bash
python3 -m pip install playwright
python3 -m playwright install chromium
```

截图（`static/screenshots/`，390×844 移动端 + 1280×900 桌面）：

`01-feed-mobile.png`、`02-video-mobile.png`、`03-profile-mobile.png`、
`04-search-mobile.png`、`05-search-results-mobile.png`、
`06-messages-mobile.png`、`07-publish-mobile.png`、`08-feed-desktop.png`。

2026-11-30 实测：`FEED_CARDS 8 -> 16`（无限滚动）、`SEARCH_RESULTS 猫 = 5`、
`NOTIFS 5 / UNREAD 4`、发布校验通过、`CONSOLE_ERRORS 0 / PAGE_ERRORS 0 /
HTTP_ERRORS 0`。

## 并发模型（P1 并发优化，2026-11-30）

### 线程与连接

- HTTP：bento `Blocking` 模型，`workers=64` 个 OS 线程（`config.ini`），一条连接由
  一个 worker 串行处理；accept 待处理队列 `max_queued_connections=128`。
- SQLite：主连接 1 条（写请求 + 启动期 schema/校验）+ 读连接池 8 条
  （`store/database_pool.{h,cpp}`），每条连接独立 `sqlite3*`。

### 锁粒度

| 路径 | 锁 | 说明 |
|---|---|---|
| `GET`/`HEAD`（读） | **无全局锁** | 从池借连接（RAII `Lease`），只有池空闲队列的互斥；WAL 多读并发 |
| `POST`/`PUT`/`PATCH`/`DELETE`（写） | `GlobalDbMutex` | WAL 单写者；单条写事务 <1 ms，串行代价可忽略 |
| 转码队列回写 | `GlobalDbMutex` | 与写请求互斥，避免独立连接撞 `SQLITE_BUSY` |

读路径的连接绑定：`HandleRequest` 先按 method 分流——读请求 `pool->Acquire()` 后用
`DatabasePool::Scope` 把该连接对应的 `Dao` 绑到 thread_local，`Api::dao()` 命中绑定
就用池连接，否则回退主连接；Dispatcher 返回后 `Scope` 析构解绑、`Lease` 归还。
池满时请求在 `condition_variable` 上等待，不忙等。

### 连接参数（`store/database.cpp`）

- `journal_mode=WAL`：多读 + 单写并发（读事务不阻塞写事务）；
- `busy_timeout=5000`：写锁冲突时最多等 5 s；
- `synchronous=NORMAL`：WAL 下崩溃最多丢最后一个事务，不损坏数据库，省掉每次提交的 fsync；
- `cache_size=-512`：每连接页缓存 512 KiB（8 连接约 4 MiB），控制 RSS；
- `foreign_keys=ON`。

### 为什么不是单连接 + 全局锁

改造前 `server/bento_adapter.cpp` 的 `HandleRequest` 对所有请求（含 GET）持
`GlobalDbMutex`，读也被串行化；60 s 压测 P99 **774.6 ms**。SQLite 的并发单位是
**连接**，因此把读请求分流到连接池，写请求保持单写者。

## 调试约定（硬性）

- **所有 UI 调试/测试/截图必须 headless**：Playwright `headless: true`、
  Chromium `--headless=new`、Puppeteer `headless: "new"`；
- 服务端口用 **30000+**（本项目默认 `30080`），绑定 `127.0.0.1`，不要 `0.0.0.0`；
- 禁止 `xdg-open` / `start chrome` 等任何会打开有头浏览器的调用；
- 测试结束必须 kill 启动的服务进程（0 残留）。

## 视频时长策略（2026-11-30）

真实抖音的时长分层（2026-11-30 调研）：

- 普通用户短视频 **15–60 秒**；创作者长视频 **1–15 分钟**（部分账号 30 分钟）；
- **PC 创作平台**上传最长 **60 分钟**；
- 开放平台的上传/分片上传接口本身不校验时长，业务侧需自行限制：
  [上传视频](https://developer.open-douyin.com/docs/resource/zh-CN/dop/develop/openapi/video-management/douyin/create-video/upload-video)、
  [分片上传](https://developer.open-douyin.com/docs/resource/zh-CN/dop/develop/openapi/video-management/douyin/create-video/video-part-upload)。

本实现的简化规则（对应用户策略「默认短视频，最长 60 分钟，超过拒绝上传」）：

| 能力 | 规则 | 位置 |
|---|---|---|
| 短视频 | `duration_ms <= 60_000` → `kind="short"` | `SHORT_VIDEO_MAX_MS`（`model/models.h`） |
| 长视频 | `60_000 < duration_ms <= 3_600_000` → `kind="long"` | `MAX_VIDEO_DURATION_MS` |
| 超限 | `duration_ms > 3_600_000` → **400 `video_too_long`**，文案「视频最长 60 分钟，当前 X 分钟」 | `POST /api/videos`、分片合并 `POST /api/videos/upload/:upload_id/complete` |
| 落库 | `videos.kind TEXT NOT NULL DEFAULT 'short'`；启动时 `EnsureAccountSchema` 幂等 `ALTER TABLE` 并按 `duration_ms` 回填 | `store/dao.cpp` |
| 转码后 | 用产物真实时长重新归类（容器头与转码结果不一致时以转码为准） | `store/dao_transcode.cpp` |
| 前端 | 选文件后读 `video.duration`：>60 秒显示「长视频」，>60 分钟显示「超出上限」并禁用上传/发布；提示「短视频 ≤60 秒；长视频 1–60 分钟；超过 60 分钟不能上传」 | `static/app.js` |
| 展示 | Feed 卡片、详情标题、主页作品封面给 `long` 加「长视频」徽标；`short` 不标 | `static/app.js` / `static/styles.css` |
| 种子 | 既有种子 5.2–40.1 秒全部 `kind='short'`；`scripts/migrate_video_kind.py --check` 可复核 | `scripts/migrate_video_kind.py` |

实现取舍：

- 时长以**服务端 `ffprobe`** 为准；前端 `video.duration` 只做交互提示（可伪造），
  上传入口在入库/入队前探测，超限请求不会产生 `videos` 行、也不会占用转码队列。
- probe 只读容器头（约几十毫秒），发生在 DB 写之前，不持有 `GlobalDbMutex`；
  代价是每个上传请求多一次 `ffprobe` 进程（本地实测对 21 MiB / 61 分钟文件无压力）。
- `kind` 只是展示标签，不改变转码/播放流程；**没有**做长视频白名单、裁剪工具或
  前端本地转码，与真实抖音的「部分账号可发 30 分钟」差异如实保留。

验证（本机 127.0.0.1:30080，`scripts/migrate_video_kind.py` 可复跑）：

```bash
# 61 分钟（ffmpeg 生成 21 MiB 低码率）→ 400 video_too_long
curl -s -X POST http://127.0.0.1:30080/api/videos -H "Authorization: Bearer $TOKEN" \
  -H 'Idempotency-Key: dur-long61' -F 'title=超长视频' -F 'tags=测试' \
  -F 'video=@/tmp/long61min.mp4;type=video/mp4'
# 实测：HTTP 400 {"error":"video_too_long","detail":"视频最长 60 分钟，当前 61 分钟"}

# 61 秒 → 202 + kind=long；30 秒 → 202 + kind=short
# 实测：{"kind":"long","video":{...,"duration_ms":61000,"kind":"long"}}
#       {"kind":"short","video":{...,"duration_ms":30000,"kind":"short"}}

python3 scripts/migrate_video_kind.py --check   # mismatch=0 才通过
```

headless 验证（Playwright，`headless=True`）：上传页选 61 分钟文件 →
`#videoMeta` 显示「时长 61:00 | 超出上限」且 `#publishSubmit` 禁用；改选 61 秒 →
显示「长视频」且按钮可用；Feed 与详情 `#/video/64` 均显示「长视频」徽标，
console/page error 均为 0。

全链路回归：`python3 scripts/e2e_flow.py` → `CONSOLE_ERRORS 0 /
PAGE_ERRORS 0 / HTTP_ERRORS 0`（上传 8.4 秒素材仍归 `short`，发布/评论/收藏/
通知链路不受影响）。变异验证：把上限临时改为 1 分钟后 61 秒视频返回 400
`video_too_long`，还原 60 分钟后同一文件返回 202 + `kind="long"`。

## 已知限制

- 上传/转码、发表评论、收藏、通知已读、编辑资料：**v2 已接线**（见文末「v2 补全」）；
- 搜索：v4 已改为服务端 `/api/search`（视频/用户/标签 + 热搜/联想/排序），不再前端过滤；
- 登录/鉴权：**v2 已接入 HMAC token**（见文末）；点赞只增不减（无取消接口）；
- `videos` 播放依赖浏览器 H.264 支持；Playwright Chromium 本机可播放；
- `data/douyin.db` 会因冒烟点赞（幂等）产生一次 `like_count +1`；
- 无 WebSocket 实时通知、无限流（S2/S9 属后续轮次）；
- 视频时长：>60 分钟直接拒绝上传，无长视频白名单/在线裁剪；服务端每个上传多一次 `ffprobe`。

---

## v2 补全：登录鉴权 / 上传发布 / 评论 / 收藏 / 通知已读 / 资料编辑

> 覆盖上文「演示模式 / 固定 user_id=1」的旧描述；实现见 commit `6543643`。

### 新增 API（写接口需 `Authorization: Bearer <token>`）

| 方法 | 路径 | 说明 | 稳健性 |
|---|---|---|---|
| POST | `/api/auth/register` | 手机号（6–20 位）或邮箱 + 密码 + 昵称 → token | 5/min/IP；昵称/账号唯一 409 |
| POST | `/api/auth/login` | 账号 + 密码 → HMAC token（uid\|exp\|nonce，24 h） | 5/min/IP；**5 次错锁 15 min** |
| POST | `/api/auth/logout` | 吊销当前 token | 登出后旧 token 401 |
| GET | `/api/auth/me` | 当前登录用户 | 401 |
| POST | `/api/videos` | multipart 上传（title/description/tags/video[/cover]） | `Idempotency-Key` 必填；10/h/用户；魔数校验 |
| POST | `/api/videos/draft` | JSON 存草稿（不上 Feed） | 登录 |
| POST | `/api/videos/:id/publish` | 草稿 → 审核通过 → published | 仅作者；非法状态 409 |
| POST | `/api/videos/:id/comments` | 评论/回复（`reply_to`） | 30/min/用户；60 s 同内容去重；敏感词 422 |
| POST/DELETE | `/api/videos/:id/favorite` | 收藏/取消（幂等） | 重复请求计数只 +1 / -1 |
| GET | `/api/users/me/favorites` | 我的收藏分页 | 401 |
| GET | `/api/notifications` | 通知列表 + `unread`（未登录可带 `user_id` 只读） | — |
| POST | `/api/notifications/:id/read` | 单条已读（只能自己的） | 非本人 404 |
| POST | `/api/notifications/read-all` | 全部已读 | 返回 updated |
| PATCH | `/api/users/me` | 昵称（2–20，唯一）/头像/简介（≤200） | 重名 409 |

写接口未登录统一 **401**；点赞/关注改为 token 鉴权，关注只能用自己的账号（越权 403）。

### 上传与转码边界（S6.2 / S6.3，2026-11-30 更新）

- **传输层（框架限制）**：bento `RequestHandler` 只提供完整 `Request::body`
  （`max_body_bytes=32 MiB`），**没有** body chunk / stream 回调。因此单请求 500 MB
  流式接收不可行；实测单片 100 MB `POST /api/videos` 被服务端 `Connection reset`。
- **替代方案：分片上传**。客户端按 ≤8 MiB 切片，`POST /api/videos/uploads` 建会话，
  `PUT /api/videos/uploads/:id/parts/:index` 逐片落盘（`data/tmp/uploads/<id>/`），
  `POST .../complete` 按序用 **64 KiB 缓冲**拼接（不整文件进内存），总上限 500 MiB；
  `DELETE .../:id` 取消并清理。实测 **115,215,602 B（≈110 MiB）** 上传成功：
  上传 0.39 s + 合并 0.20 s + 转码 2.51 s，服务端 RSS 31,884→44,644 KB（+12.4 MiB）。
- **解析层**：`server/stream_multipart.*` 是增量 `Feed()` 解析器（内存只留 boundary
  窗口，文件字节立即写盘）；bento 将来提供 chunk 回调时可直接复用。
- **异步转码队列**：上传返回 **202 + task_id**；`media/transcode_queue.*` 为 4 worker、
  等待上限 16 的有界队列，满 → **503 + Retry-After: 5**。完成后写回
  `videos.video_path/cover_path` 与 `video_uploads.transcode_status=done`（保持 draft，
  由用户手动发布）。`GET /api/videos/:id/status` 返回 state/progress/task_id；
  `GET /api/transcode/queue` 暴露 accepted/done/failed/rejected。
- **幂等**：同一 `Idempotency-Key` 命中 `idempotency_keys` 表返回原视频；队列层再按
  `(scope,key)` 去重，重复提交返回原 task_id，不重复转码。
- 上传文件魔数必须是 ISO BMFF（`ftyp`），单片与分片合并路径都校验（S9.3）。
- 进度是**阶段式**（queued 0 → running 10 → done 100），ffmpeg 逐帧进度未接入。

### 前端（headless 验证）

- `#/login`：登录/注册表单 + 错误提示；token 存 `localStorage`；顶栏显示 `@昵称`。
- `#/publish`：真实 multipart 上传 → 草稿 → 「发布到 Feed」；loading/成功/失败三态。
- 详情页：发评论/回复、收藏按钮（★ 已收藏）、comment_count 刷新。
- 个人主页：作品/收藏双 Tab（收藏仅自己可见）、编辑资料内联表单、退出登录。
- 消息页：点击单条标记已读、「全部已读」、红点实时更新。

### 测试命令（全部 headless，端口 30080，绑 127.0.0.1）

```bash
# 1) 构建（只构建 douyin target）
cd /UserData/CodexWorkSpace/Go2cpp
cmake -S . -B .build-p204 -DCMAKE_BUILD_TYPE=Release
ninja -C .build-p204 douyin

# 2) 启动（独立终端；SIGTERM 优雅退出）
cd user/modules/app/douyin
/UserData/CodexWorkSpace/Go2cpp/.build-p204/user/modules/app/douyin/douyin --config config.ini --serve

# 3) 全链路 E2E（注册→登录→上传→发布→Feed→评论→收藏→通知→登出）
python3 user/modules/app/douyin/scripts/e2e_flow.py
# 期望：CONSOLE_ERRORS 0 / PAGE_ERRORS 0 / HTTP_ERRORS 0；
#       static/screenshots/09-login.png … 12-favorites.png 刷新

# 4) 旧 UI 冒烟（可选，需未被锁定的账号；旧脚本的点赞/消息步骤现在要求登录）
python3 user/modules/app/douyin/scripts/screenshot_ui.py
```

### 本轮未实现（如实标注）

- JWT 刷新/改密/找回密码/注销冷静期；多端会话管理（只吊销当前 token）。
- 多分辨率转码 + HLS（当前单档 640×360）；分片上传**无断点续传**（会话丢失需重传）。
- 定时发布、人工审核队列、编辑/删除已发布视频、举报/拉黑/青少年模式。
- 推荐/关注双 Tab、热搜、私信 WS、@提及、自建收藏夹、头像裁剪多尺寸。
- ffmpeg 逐帧进度、转码失败自动重试/退避、任务持久化（重启后排队任务丢失）。
- kill -9 恢复、对象存储/CDN、结构化日志与 /metrics、限流令牌桶（仍为固定窗口）。
- IP 维度用 `X-Forwarded-For` 首值，缺省 127.0.0.1（bento 请求 DTO 无 peer 地址）。

### 流式/队列/压测实测（S6.2 / S6.3 / S10，2026-11-30）

```bash
# 0) 构建（Release）
ninja -C .build-p204 douyin

# 1) 压测模式启动（DOUYIN_RATE_LIMIT=0 只放行限流，不改其他行为）
cd user/modules/app/douyin
DOUYIN_RATE_LIMIT=0 /UserData/CodexWorkSpace/Go2cpp/.build-p204/user/modules/app/douyin/douyin \
  --config config.ini --serve &
SERVER_PID=$!

# 2) 100MB 分片上传验收（RSS 采样 + 单片对照）
SERVER_PID=$SERVER_PID python3 scripts/upload_100mb.py --file /tmp/douyin_100mb.mp4

# 3) 60s 压测（1000 Feed 并发 / 10 上传每秒 / 50 评论每秒）
SERVER_PID=$SERVER_PID python3 scripts/bench_douyin.py --duration 60

# 4) 1000 同时连接突发（记录 bento accept 队列上限 128 的拒绝率）
python3 scripts/bench_douyin.py --burst
```

Sanitizer 构建（独立目录，互不覆盖）：

```bash
cmake -S . -B .build-douyin-tsan -DCMAKE_BUILD_TYPE=RelWithDebInfo -DGO2CPP_WITH_BENTO=ON \
  -DCMAKE_CXX_FLAGS="-fsanitize=thread -fno-omit-frame-pointer -g" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=thread"
cmake --build .build-douyin-tsan --target douyin -j 12

cmake -S . -B .build-douyin-asan -DCMAKE_BUILD_TYPE=RelWithDebInfo -DGO2CPP_WITH_BENTO=ON \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,leak -fno-omit-frame-pointer -g" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,leak"
cmake --build .build-douyin-asan --target douyin -j 12
```

实测结果：

- **100MB 分片上传**：`upload_100mb.py --skip-single` → `VERDICT PASS`，
  115,215,602 B、14×8 MiB 分片，RSS 增长 12,760 KB（阈值 50 MB）。
- **单片 100MB**：`SINGLE_100MB exception=URLError ... Connection reset by peer`
  （bento `max_body_bytes=32 MiB`，如实记录框架限制）。
- **60s 压测（P1 并发改造后）**：
  - `FEED qps=4258.7 p50=54.9ms p99=71.4ms errors=0 total=256366 statuses={"200": 256366}`
  - `COMMENT qps=11.2 p50=51.6ms p99=66.3ms errors=0 total=676 statuses={"201": 676}`
  - `UPLOAD qps=5.9 p50=50.4ms p99=68.8ms errors=0 total=355 statuses={"202": 355}`
  - `RSS baseline_kb=14208 peak_kb=85976 growth_kb=71768 samples=300`
  - `VERDICT FAIL p99_ms=71.4 error_rate=0.000 mem_ok=False`
  - 对照改造前：FEED QPS 1159.5 → **4258.7（+267%）**、P99 774.6 → **71.4 ms（-90.8%）**、
    错误率 0%；评论 197 → 676 条（0 错误）；上传 158 → 355（全部 202，无 503 背压）。
  - **RSS 未达标（如实记录）**：+71,768 KB（14,208 → 85,976 KB），相对 10% 阈值不达标。
    增长集中在压测前段的**一次性扩容**（fiber 栈池每连接 128 KiB + glibc arena +
    64 worker 线程栈）；同配置第二次 45 s 压测 `growth_kb=4520`（mem_ok=True），
    说明稳态后不再增长，但冷启动峰值仍超阈值。已试缓解：`workers=16`
    时 RSS 峰值 53.7 MB，但 P99 长尾升到 1.03 s（accept 队列排队），不划算；
    框架侧 `fiber_stack_size` 调优属 `src/**` 只读路径，未做。
- **旧记录（改造前，对照）**：FEED `qps=1159.5 p50=171.6ms p99=774.6ms`、
  `RSS growth_kb=68340`、`VERDICT FAIL p99_ms=774.6 mem_ok=False`。

- **TSan**：`-fsanitize=thread` 构建（WSL 需 `setarch -R` 规避 ASLR 映射冲突）下
  跑 10 s 并发（100 Feed 客户端 / 16 在途 + 上传 + 评论）：Feed QPS 547、P99 52 ms、
  0 错误；`/tmp/tsan_report*` **未生成**、stderr 无 `WARNING: ThreadSanitizer` → **0 报告**。
  构建基于 commit `919174e` 的代码；后续修复（全局 DB 锁、去 probe）未重跑 TSan。

- **LSan**：`-fsanitize=address,leak` 构建跑 10 s 并发后 SIGTERM，退出时
  `LeakSanitizer: 72,672 byte(s) leaked in 333 allocation(s)`；逐栈检查**全部帧在
  go2cpp 框架**（`fiber.cpp` 栈池、`io.cpp` 节点缓存、`scheduler` worker、
  `http_server.cpp` accept loop），**douyin 代码 0 帧**。框架属只读路径（`src/**`），
  已上报父 agent，本轮不修；douyin 自身未发现泄漏。

## 种子媒体（Pexels 真实素材）

`data/media/videos/v001.mp4 … v060.mp4` 全部由 **Pexels 实拍视频**裁剪而来
（城市/美食/人物/实验室/海浪/瀑布/日落/代码 9 个源；5–40 s；1280×720；AAC 音轨），
不再是早期版本的 ffmpeg `testsrc2` 彩条合成片。复现步骤：

1. Windows 侧运行 `python user/modules/app/douyin/scripts/fetch_pexels_videos.py --out .dsh_tmp/pexels`；
2. 把素材复制到 WSL `/tmp/pexels/`，运行 `python3 scripts/import_real_videos.py`；
3. `python3 scripts/verify_seed.py` 应 PASS（30 用户 / 60 视频 / 24 标签、AAC 60/60、时长 60/60）。

每个片段对应的源 id、起止时间、裁剪缩放与许可见
`data/media/REAL-SOURCES.json`（Pexels License：免费商用、无需署名、可修改）。


## v3 补全（B 轮）：消息 / 内容安全 / 编辑删除（2026-11-30）

> 本节接口均已用 curl 集成测试 + Playwright headless 验证（证据见本节末尾）。

### 编辑 / 删除 / 回收站（2.6）

| 方法 | 路径 | 说明 | 约束 |
|---|---|---|---|
| PATCH | `/api/videos/:id` | 改标题 / 标签（`{title?, tags?: string[]}`） | 仅作者；标题 2–100；标签 1–5 |
| DELETE | `/api/videos/:id` | 软删 → `status='deleted'`，写 `video_deletions` | 仅作者；7 天回收站（`purge_at=+604800`） |
| POST | `/api/videos/:id/restore` | 回收站恢复（恢复删除前状态） | 仅作者；过期 409 |
| GET | `/api/users/me/recycle-bin` | 回收站列表 | 登录 |

### 私信 / 免打扰 / 降级（6.3–6.5）

| 方法 | 路径 | 说明 |
|---|---|---|
| POST | `/api/messages` | `{to_user_id, content}`；1–500 字；拉黑关系 403 |
| GET | `/api/messages/conversations` | 会话列表（最后一条 + 未读） |
| GET | `/api/messages/:user_id` | 对话分页（`limit`/`before_id`，默认标记已读；`mark_read=0` 关闭） |
| POST | `/api/messages/:user_id/read` | 标记与某人的私信已读 |
| GET/PUT | `/api/users/me/notifications` | 免打扰设置（`dnd_enabled`/`dnd_start`/`dnd_end`，HH:MM，支持跨夜） |

- **6.5 降级**：当前**无 WS 推送通道**；前端已实现 **30 s 轮询**（`refreshUnread` 全局 30 s + 私信页 `startDmPolling` 30 s），WS 接入后可直接替换。结论：轮询降级已实现，WS 未接入。
- **6.4 推送**：只有存储 + 查询（`push_channel: "none"`）；夜间抑制逻辑等推送通道接入后生效。

### 内容安全（9.2–9.5）

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/api/admin/whoami` | 管理员身份探测 |
| GET | `/api/admin/review/queue?status=pending\|approved\|rejected\|all` | 人审队列（视频/评论统一 `review_items`） |
| GET | `/api/admin/review/reasons` | 驳回原因模板 |
| POST | `/api/admin/review/:id/approve` | 通过（视频→published；评论解除隐藏） |
| POST | `/api/admin/review/:id/reject` | 驳回（`{reason}`；视频→rejected；评论→隐藏） |
| POST | `/api/reports` | 举报（`target_type=video\|comment\|user`；`reason=porn\|violence\|infringement\|spam`），返回回执 `R-<id>` + 24h SLA |
| GET | `/api/reports/:id` | 回执查询（举报人/管理员） |
| GET | `/api/admin/reports?status=pending\|handled\|dismissed\|all` | 举报列表（管理员） |
| POST | `/api/admin/reports/:id/handle` | 处理（`action=remove\|warn\|dismiss`，`note`），通知举报人 |
| POST/DELETE | `/api/users/:id/block` | 拉黑/取消（幂等） |
| GET | `/api/users/me/blocks` | 黑名单列表 |
| GET/PUT | `/api/users/me/teen-mode` | 青少年模式（`enabled` + `daily_limit_minutes` 0–180） |

- **9.4 拉黑生效范围**：视频详情、评论列表、发评论、私信，以及 **feed/search 列表**。`Dao::ListFeed(limit, before_id, viewer_id)` 在 DAO 层用 `user_blocks` 双向过滤（我拉黑的作者 + 拉黑我的作者）；viewer_id=0（匿名）不过滤。登录态下 feed 的推荐/关注、搜索的视频/用户/标签/热搜/联想均传入当前用户。

- **30 天到期物理删除**：`scripts/purge_deleted.py --days 30 [--dry-run]` 删除
  `status='deleted' AND deleted_at < now-30d` 的视频，并按外键顺序清理
  评论/点赞/收藏/标签映射/通知/转码/回收站/审核/举报；可挂 cron/systemd timer。
- **管理员**：`DOUYIN_ADMIN_USERS`（逗号分隔，**默认无管理员**；安全默认，需显式配置），`security::IsAdminUsername()`
  为唯一判定入口；`EnsureAccountSchema()` 启动时同步 `users.is_admin`。

### 本轮收口（A/B/C 遗留，2026-11-30）

| 需求 | 状态 | 落点 |
|---|---|---|
| 3.3 推荐 / 3.5 降级 | 本轮实现（A/B 按变体排序，降级响应带 `ab_variant`） | `server/handlers.cpp` Feed 路由 |
| 9.4 拉黑 | 本轮实现（feed/search 双向过滤） | `Dao::ListFeed(viewer_id)` |
| 7.5 可见性 | 本轮实现（followers 档详情拦截未关注者） | `Dao::GetVideoVisibility` + `GET /api/videos/:id` |
| 10.4 运营 | 本轮实现（管理员白名单可配置） | `server/security.cpp` `IsAdminUsername` |

- **9.5 青少年模式**：只存储 + 内容过滤占位（开启后评论列表过滤敏感词评论）；未做真实时长计时/内容分级。
- **9.2 管理员**：环境变量 `DOUYIN_ADMIN_USERS`（逗号分隔），**默认无管理员**（安全默认）；非管理员 403。
- **9.3 举报**：同一举报人对同一目标仅保留一条 pending（重复举报返回已有回执）；24h 由 `due_at` 记录，未做后台超时告警。

### 前端（新增 6 个路由）

| 路由 | 页面 | 能力 |
|---|---|---|
| `#/messages` | 消息 | 「通知 / 私信」双 Tab；会话列表（最后一条 + 未读）；对话页（30 s 轮询 + 发送） |
| `#/video/:id` | 详情 | 作者操作条（编辑标题/标签、删除、恢复）；视频「举报」；评论行「举报」 |
| `#/profile/:id` | 主页 | 「拉黑 / 取消拉黑」；自己：回收站、通知设置、审核后台入口 |
| `#/recycle` | 回收站 | 软删视频 7 天内恢复 |
| `#/notify-settings` | 通知设置 | 免打扰（开关 + 时间）、青少年模式（开关 + 时长）、黑名单 |
| `#/admin/review` | 审核后台 | 人审队列（通过 / 驳回 + 原因模板）、举报处理（下架 / 警告 / 驳回）；非管理员显示无权限 |

### 验证证据（2026-11-30，HEAD `e91000d` + 工作区）

- 集成测试：`python3 .dsh_tmp/test_social.py` → **passed=51 failed=0**（私信 / 举报回执 / 拉黑双向 / 审核通过驳回 / 编辑删除恢复 / 免打扰 / 青少年 / 越权 403）。
- Playwright headless：`static/screenshots/16-messages.png`、`17-report.png`、`18-admin-review.png`；**CONSOLE_ERRORS 0 / PAGE_ERRORS 0 / HTTP_5XX 0**。

### 本轮未实现（如实标注）

> 原第 1 条「feed/search 的拉黑过滤」已在本轮收口中实现（见上 9.4），不再列未实现。

1. WS 推送通道（6.5 只用 30 s 轮询降级）。
2. 免打扰的实际推送抑制（无推送通道，仅存储 + 查询）。
3. 青少年模式的真实时长限制 / 内容分级（占位）。
4. 管理员操作审计日志（10.5 归其他 agent；本轮审核/举报处理未写 `audit_logs`）。
5. 举报下架的视频作者可从回收站恢复（未区分「管理员下架」与「作者删除」）。

## 本轮（C）新增：账号安全 / 注销 / 隐私 / 运营（20 条）

| 方法 | 路径 | 说明 | 权限/边界 |
|---|---|---|---|
| PUT | `/api/auth/password` | 旧密码 + 新密码改密；**改密后全部旧 token 401** | 登录；6–72 字符；新旧不能相同 |
| POST | `/api/auth/logout-all` | 全端登出（token 版本递增） | 登录 |
| POST | `/api/auth/delete-account` | 注销 `{password}` → `status='deleted'` + `deleted_at`，30 天冷静期，登录 403 `account_deleted` | 登录；需密码确认 |
| GET/PUT | `/api/users/me/privacy` | `likes_visible`（7.3）/ `default_visibility`（7.5） | 登录 |
| PUT | `/api/videos/:id/pin` | `{pinned}` 置顶/取消，≤3（第 4 个 409 `pin_limit`） | 作者本人 |
| PUT | `/api/videos/:id/visibility` | `public` / `followers` / `private` | 作者本人 |
| GET | `/api/users/:id/videos` | 主页作品：置顶优先 + 三档可见性过滤 | 匿名/登录 |
| GET | `/api/users/:id/likes` | 喜欢 Tab；非本人且 `likes_visible=0` → 403 `likes_private` | 匿名/登录 |
| GET | `/api/users/:id/followers` / `following` | 粉丝/关注列表（`limit`/`before_id`） | 匿名 |
| DELETE | `/api/users/me/followers/:id` | 移除粉丝 | 登录 |
| GET | `/api/admin/users` | 后台用户分页（`limit`/`offset`/`q`，含作品/粉丝数） | 管理员 |
| POST | `/api/admin/users/:id/ban` | `{banned, reason}` 封禁/解封（写审计） | 管理员 |
| GET | `/api/admin/videos` | 后台视频分页（`filter=published\|taken_down`） | 管理员 |
| POST | `/api/admin/videos/:id/take-down` | `{taken_down}` 下架/恢复（写审计） | 管理员 |
| GET | `/api/admin/stats` | DAU/播放/互动率/次日留存 + 近 7 天序列（SQL 聚合） | 管理员 |
| GET | `/api/admin/audit` | 审计日志（who/when/what） | 管理员 |
| POST | `/api/events` | 埋点 `{event,target,ts}` → `analytics_events` | 匿名/登录；event 白名单 |
| GET | `/api/ab/variant` | `feed_rank_v1` 按 user_id FNV-1a 分桶 → `control`/`treatment`；`/api/feed` 用同一分桶决定排序 | 匿名/登录 |

> 管理员白名单：`DOUYIN_ADMIN_USERS`（逗号分隔，**默认无管理员**，需显式配置），由
> `Dao::EnsureAccountSchema()` 启动时同步 `users.is_admin`；接口层 `AdminCheck` 与
> `Dao::IsAdmin` 共用 `douyin::IsAdminUsername()`，未命中统一 403；
> 同一函数补齐本轮列（`users.deleted_at/last_login_*/likes_visible/default_visibility/is_admin`、
> `videos.visibility/pinned_at/taken_down`）与 `audit_logs`/`analytics_events` 表——**不改** `store/schema.sql`
> （多 agent 共用该文件）。改密/全端登出的 token 版本表在内存中，重启后旧 token 会复活（与现有吊销记录同一边界）。
> 登录成功额外返回 `last_login_at` / `last_login_ip` / `unusual_login {new_ip,inactive_days,first_login}`。

## v4 补全（A 轮）：Feed 推荐/关注 + 服务端搜索（2026-11-30）

> 覆盖「搜索为前端过滤」的旧描述；实现见本轮提交（基于 `bd46f44`）。

### Feed（需求 3.1–3.5）

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/api/feed?tab=recommend\|following&limit&cursor&exclude` | 推荐 / 关注双 Tab；`following` 需 `Authorization: Bearer`（匿名 401）；`cursor` 为排名绝对下标；`exclude=id1,id2` 跳过已看；响应含 `next_cursor` / `has_more` / `total` / `degraded` / `ab_variant`；登录态双向过滤拉黑作者（DAO `ListFeed(viewer_id)`） |

- 推荐分数：`(like_count*2 + comment_count*3 + play_count/100) × exp(-hours/48) × (author_published<3 ? 1.5 : 1.0)`；
- 新作 30 分钟内保底曝光 `5000 × decay`（冷启动 3.4，保证刚发布作品首屏可见）；
- 降级（3.5）：排序异常 / 读失败回退 `created_at` 时间序，响应 `degraded:true`；
- 关注 Tab：`order by created_at desc`，不做 24h 去重（「除非关注作者新作」）。

### 搜索（需求 5.1–5.5）

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/api/search?q&type=video\|user\|tag&sort=time\|hot\|duration&limit&offset` | 视频（标题/简介/标签/作者昵称）、用户（昵称/用户名）、标签（名称 + 播放量聚合）；无结果 `items:[]` + `suggestions:[...]`；`browse=1`（无可选 q）返回热门视频供「随便看看」；登录态过滤双向拉黑作者/用户（热搜/联想同样过滤） |
| GET | `/api/search/hot?limit&date` | 热搜榜：published 视频按标签聚合播放量/视频数，默认前 10；`date=YYYY-MM-DD` 取当日，非法日期 400 |
| GET | `/api/search/suggest?q&limit` | 联想：标签/用户包含匹配 + 标题前缀，≤10 条，q≥2 字节 |

### 前端

- `#/feed`：推荐/关注双 Tab；已看 id 存 `localStorage.douyin_seen_v1`（24h TTL），请求自动带 `exclude` 与服务端 `cursor` 分页；
- `#/search`：热搜榜 + 热门标签 + 随便看看；输入 2 字符起联想（240ms 防抖）；视频/用户/标签三种结果；最热/最新/时长筛选；无结果空态 + 热门推荐替代。

### 验证证据

- headless：`14-search-hot.png`、`15-feed-following.png`，0 console/page/HTTP 错误；
- `scripts/e2e_flow.py`：注册→上传→发布→Feed 首位→评论→收藏→通知→登出，0 错误；
- curl：following 匿名 401 / 登录 20 条；`?q=猫` 5 条；hot 10 条；suggest `猫` 2 条。
