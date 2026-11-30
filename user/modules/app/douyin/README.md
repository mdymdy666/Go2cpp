# Go2Cpp 抖音（短视频平台）骨架

本轮（2026-11-30）交付 **骨架 + 种子数据**，不含 UI。需求基线见
`docs/plans/douyin-requirements-2026-11-30.md`；技术栈为 C++20 +
`go2cpp::storage::DB`（SQLite 封装）+ 自包含路由层，媒体由 ffmpeg lavfi 合成。

## 目录结构

```
user/modules/app/douyin/
  main.cpp              # 入口：--config 加载、打开 DB、注册路由、--check 验收
  config.ini            # host/port/data_dir/schema_path/static_dir
  CMakeLists.txt        # 独立构建（不改仓库顶层 CMakeLists）
  model/models.h        # User/Video/Tag/Comment/Notification + 手写 JSON
  store/schema.sql      # 9 张表 + 索引 + user_version=1
  store/database.{h,cpp}# go2cpp::storage::DB 打开 / WAL / schema 装载
  store/dao.{h,cpp}     # 查询 + 幂等点赞/关注
  server/http_types.*   # 路由层 DTO（Request/Response/UrlDecode）
  server/router.h       # 方法 + `:param` 路径匹配
  server/handlers.*     # 13 条 API handler
  media/media_pipeline.*# ffmpeg 合成/抽帧/ffprobe（供上传转码复用）
  static/index.html     # 前端占位页（UI 下一轮）
  scripts/reset_data.sh # 备份 data/backup-<ts>/ 后清空 data/
  scripts/seed_data.py  # 30 用户 + 60 有声视频 + 互动 + 标签
  scripts/verify_seed.py# SQL 计数 + ffprobe 逐视频验收
  data/                 # douyin.db + media/（media 不入库，可复现）
```

## 构建与启动

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -S user/modules/app/douyin -B .build-douyin -DCMAKE_BUILD_TYPE=Release
cmake --build .build-douyin -j"$(nproc)"

# 数据验收（SQL + 音轨标记；不监听端口）
./.build-douyin/douyin --config user/modules/app/douyin/config.ini --check
```

**本轮不监听 HTTP**：`server/` 的路由/handler 与 DAO 已可编译、`--check`
可跑，但 `go2cpp_bento_http` 的接入需要在共享文件
`user/modules/app/CMakeLists.txt` 注册目标（文件所有权限制本轮不改），
所以 `main` 明确打印「HTTP 监听未启用」而不是假装在服务。

### 接入 HTTP（下一轮，约 20 行）

1. 在 `user/modules/app/CMakeLists.txt` 增加 `add_subdirectory(douyin)` 与
   `target_link_libraries(douyin PRIVATE go2cpp_runtime go2cpp_bento_http)`；
2. 新增 `server/bento_adapter.cpp`：把 `bento::HttpServer` 收到的
   `go2cpp::http::Request` 拷入 `douyin::http::Request`（method/target/body），
   调 `Router::Dispatch`，再把 DTO 写回 `go2cpp::http::Response`；
3. `main` 用 `HttpServer::Listen(config.host, config.port)` + `Start()`，
   静态目录指向 `static/`。

## 数据生成（可复现）

```bash
cd user/modules/app/douyin
bash scripts/reset_data.sh      # 备份 data/ 到 data/backup-<ts>/ 后清空
python3 scripts/seed_data.py    # 生成 DB + 60 个 mp4/封面/头像（约 1.5 分钟）
python3 scripts/verify_seed.py  # SQL + ffprobe 验收，PASS/FAIL
```

种子随机种子固定为 `20261130`（`scripts/seed_data.py` 顶部 `RNG_SEED`），
重跑得到同一批互动数据；媒体编码结果可能因 ffmpeg 版本略有差异。

## API 清单（13 条，均返回 JSON）

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/healthz` | 进程存活 |
| GET | `/readyz` | 数据就绪（users/videos>0） |
| GET | `/api/stats` | 9 张表计数 |
| GET | `/api/users?limit&offset` | 用户列表 |
| GET | `/api/users/:id` | 用户详情 |
| GET | `/api/tags?limit` | 标签库（按视频数倒序） |
| GET | `/api/videos?limit&before_id` | 视频列表（id 游标） |
| GET | `/api/feed?limit&before_id` | published 视频流（created_at 倒序） |
| GET | `/api/videos/:id` | 视频详情（含标签） |
| GET | `/api/videos/:id/comments?limit` | 评论（含二级回复） |
| POST | `/api/videos/:id/like?user_id=` | 幂等点赞，计数上限 500 |
| POST | `/api/users/:id/follow?followee_id=` | 幂等关注 |
| GET | `/api/routes` | 路由表文本 |

## 数据契约（9 张表）

`users` / `videos` / `tags` / `video_tags` / `likes` / `comments` /
`follows` / `favorites` / `notifications`，字段与索引见 `store/schema.sql`。
时间统一 Unix 秒；媒体路径相对 `data/`；`videos.has_audio` 与
`audio_codec` 是「有声」的机器可查标记。

### 种子规模（`--check` 实测）

30 用户（`user01`..`user30`，昵称唯一）、60 视频（30 个作者、24 个标签、
173 条视频-标签关系、每个 1–5 标签）、988 条点赞明细、1454 条评论、
225 条关注、509 条收藏、101 条通知。

### 两点如实说明

1. **点赞明细 ≤ 30/视频**：`likes` 有 `UNIQUE(user_id, video_id)`（幂等要求），
   而用户只有 30 个，所以明细行数最多 30；`videos.like_count` 是业务计数
   （0–500，模拟历史/端外数据），两者不必相等。评论/收藏同理。
2. **密码哈希是演示态**：`password_hash` 为 `sha256$<salt>$<hex>`，不是
   bcrypt/argon2（仓库无该依赖）。生产接入前必须替换，README 与报告均标注。

## 媒体真实性

- `ffmpeg 6.1.1` 可用；60 个视频由 `testsrc2`（彩条/测试图，640×360 或
  360×640）+ `sine` 正弦波（220–660 Hz）+ 文字水印编码为 H.264 + AAC mp4；
- 每个视频抽第 1 秒为 jpg 封面；30 个头像为 256×256 PNG（纯色 + 编号）；
- **均为程序合成素材，不是真实拍摄内容**；但都是真实编码、可播放、
  含 AAC 音轨的 mp4，`verify_seed.py` 用 ffprobe 逐条验证。

## 调试约定（硬性）

- **所有 UI 调试/测试/截图必须 headless**：Playwright `headless: true`、
  Chromium `--headless=new`、Puppeteer `headless: "new"`；**不得弹窗、不得抢焦点**；
- 服务端口用 **30000+**（本项目默认 `30080`），绑定 `127.0.0.1`，不要 `0.0.0.0`；
- 禁止 `xdg-open` / `start chrome` 等任何会打开有头浏览器的调用；
- 截图/录像/交互断言全部在 headless 下完成，测试结束清理进程（0 残留）。

## 已知限制

- HTTP 监听未接线（见上）；静态占位页已就位；
- 无登录/鉴权、无限流、无 WS 通知（S2/S9 属后续轮次）；
- `data/media/` 不入库（约 90 MB），由 seed 脚本复现；`data/douyin.db` 入库。
