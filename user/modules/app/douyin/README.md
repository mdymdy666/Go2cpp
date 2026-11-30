# Go2Cpp 抖音（短视频平台）骨架 + HTTP + Web UI

2026-11-30 交付：**骨架 + 种子数据 + HTTP 接线 + 暗色移动端 UI**。
需求基线见 `docs/plans/douyin-requirements-2026-11-30.md`；后端为 C++20 +
`go2cpp::storage::DB`（SQLite）+ `go2cpp::bento::HttpServer`，前端为纯
HTML/CSS/JS（无框架），媒体由 ffmpeg lavfi 合成。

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

## HTTP 路由（15 条）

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
| GET | `/api/feed?limit&before_id` | published 视频流（created_at 倒序） |
| GET | `/api/videos/:id` | 视频详情（含标签） |
| GET | `/api/videos/:id/comments?limit` | 评论（含二级回复） |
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

## Web UI（6 个页面）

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

## 调试约定（硬性）

- **所有 UI 调试/测试/截图必须 headless**：Playwright `headless: true`、
  Chromium `--headless=new`、Puppeteer `headless: "new"`；
- 服务端口用 **30000+**（本项目默认 `30080`），绑定 `127.0.0.1`，不要 `0.0.0.0`；
- 禁止 `xdg-open` / `start chrome` 等任何会打开有头浏览器的调用；
- 测试结束必须 kill 启动的服务进程（0 残留）。

## 已知限制

- 上传/转码、发表评论、收藏、通知已读、编辑资料**接口未接线**（UI 明示演示模式）；
- 搜索为前端在 `/api/videos?limit=60` 上过滤（无 `/api/search`，60 条规模足够）；
- 无登录/鉴权：UI 固定以 `user_id=1` 演示；点赞只增不减（后端幂等，无取消接口）；
- `videos` 播放依赖浏览器 H.264 支持；Playwright Chromium 本机可播放；
- `data/douyin.db` 会因冒烟点赞（幂等）产生一次 `like_count +1`；
- 无 WebSocket 实时通知、无限流（S2/S9 属后续轮次）。
