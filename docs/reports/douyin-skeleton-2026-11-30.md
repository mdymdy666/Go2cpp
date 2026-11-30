# 抖音（短视频平台）骨架 + 种子数据 · 交付报告

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 日期：2026-11-30
- 真树：`/UserData/CodexWorkSpace/Go2cpp`（分支 `feat/isolated`，基线 HEAD `a371760`）
- 需求依据：`docs/plans/douyin-requirements-2026-11-30.md`（10 业务方面 + S1–S11 + 数据契约）
- 骨架 commit：`acbf21f feat(douyin): add skeleton schema, DAO, router and seed data`
- 本轮范围：**目录骨架 + 数据层 + 种子数据**（不做 UI、不接 HTTP 监听）

## 1. 结论

完成（骨架 + 数据）。`user/modules/app/douyin/` 建立 8 个目录；9 张表 schema、
C++ DAO、13 条路由/handler、ffmpeg 媒体管线、reset/seed/verify 三个脚本全部落盘；
独立构建 `.build-douyin` 通过；种子数据 30 用户 / 60 视频全部有 AAC 音轨与 1–5 个标签，
ffprobe 逐条验证 PASS。UI 与 HTTP 监听按计划留给下一轮（README 已写接入步骤）。

## 2. 交付物

| 路径 | 说明 |
|---|---|
| `main.cpp` | `--config` 加载 INI、打开 DB、应用 schema、注册路由、`--check` 验收 |
| `config.ini` | host=127.0.0.1 / port=30080 / data_dir / schema_path |
| `model/models.h` | User/Video/Tag/Comment/Notification + 手写 JSON 转义与序列化 |
| `store/schema.sql` | 9 表 + 11 索引 + `user_version=1` |
| `store/database.{h,cpp}` | `go2cpp::storage::DB` 打开、WAL、schema 装载 |
| `store/dao.{h,cpp}` | 用户/视频/Feed/标签/评论查询 + 幂等点赞/关注 + 9 表计数 |
| `server/http_types.{h,cpp}` | 路由层 DTO（独立构建不拖入 io/scheduler 全栈） |
| `server/router.h` | 方法 + `:param` 匹配 + 路由表 |
| `server/handlers.{h,cpp}` | 13 条 JSON API（healthz/readyz/stats/users/tags/videos/feed/comments/like/follow/routes） |
| `media/media_pipeline.{h,cpp}` | ffmpeg 合成片、抽帧封面、ffprobe 探测 |
| `static/index.html` | 占位页（说明 UI 下一轮） |
| `scripts/reset_data.sh` | 备份到 `data/backup-<ts>/` 后清空 |
| `scripts/seed_data.py` | 30 用户/60 视频/互动/标签 + 媒体生成（固定随机种子 20261130） |
| `scripts/verify_seed.py` | SQL 计数 + 逐视频 ffprobe 验收 |
| `CMakeLists.txt` | 独立工程（仓库顶层 CMake 未改，见「限制」） |
| `data/douyin.db` + `data/seed_manifest.json` | 入库（媒体不入库，可由脚本复现） |

## 3. 数据契约

9 张表：`users` / `videos` / `tags` / `video_tags` / `likes` / `comments` /
`follows` / `favorites` / `notifications`。关键约束：

- `users.username`、`users.nickname` UNIQUE；`likes/follows/favorites`
  均有 `UNIQUE(...)` 幂等键；
- `videos.has_audio` + `audio_codec` 是「有声」的机器可查字段；
- 时间统一 Unix 秒；媒体路径相对 `data/`；
- `video_tags` 1–5 个由 seed 脚本与 `verify_seed.py` 双重保证。

## 4. 验收证据（可复跑）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -S user/modules/app/douyin -B .build-douyin -DCMAKE_BUILD_TYPE=Release
cmake --build .build-douyin -j"$(nproc)"        # => [100%] Built target douyin
./.build-douyin/douyin --config user/modules/app/douyin/config.ini --check
cd user/modules/app/douyin && python3 scripts/verify_seed.py
```

实测（2026-11-30，commit `acbf21f` 之后）：

```
PASS users=30 => 30
PASS videos=60 => 60
PASS 60 视频全部 AAC 音轨 => 60
PASS tags>=20 => 24
PASS 视频标签数 1..5 => 越界 0
结果: PASS

SQL users=30 videos=60 tags=24 authors=30 used_tags=24
SQL has_audio=1&aac=60 like_count∈[0,500]=60 comment_count∈[0,50]=60
媒体: 文件存在=60/60 AAC音轨=60/60 时长5-60s=60/60
结果: PASS（30 用户 / 60 视频 / 60 个含 AAC 音轨且时长合规）
```

计数：`video_tags=173`、`likes=988`、`comments=1454`、`follows=225`、
`favorites=509`、`notifications=101`。

清空脚本：`bash scripts/reset_data.sh` 输出「已备份到
`data/backup-<ts>`」+「剩余非备份条目 0 个」；随后 `seed_data.py` 重新生成
60 个媒体文件（进度 10..60/60），`verify_seed.py` 再次 PASS。

## 5. 媒体真实性

- 环境：`ffmpeg 6.1.1`（`/usr/bin/ffmpeg`、`/usr/bin/ffprobe` 可用）；
- 60 个视频全部由 lavfi **程序合成**：`testsrc2`（彩条/测试图，640×360 或
  360×640）+ `sine` 正弦波（220–660 Hz）+ `drawtext` 水印，H.264 + AAC 封装 mp4；
- 封面 = 每个视频第 1 秒抽帧 jpg；头像 = 256×256 纯色 PNG + 编号；
- **如实说明**：这是合成测试素材，不是真实拍摄内容；但均为真实编码、
  可播放、带 AAC 音轨的 mp4，ffprobe 60/60 验证通过。

## 6. 变异（本轮不适用）

本轮为新增骨架与数据，无既有行为可变异。替代证据：`--check` 在缺数据时
必须失败（`readyz`/`/api/stats` 的计数为 0；`--check` 的 5 项断言直接比数值），
以及 `verify_seed.py` 的失败路径（缺文件/无音轨/时长越界/标签越界均返回 1）。

## 7. 未做与限制（逐条理由）

| 未做 | 理由 |
|---|---|
| HTTP 监听（bento::HttpServer 接线） | `user/modules/app/CMakeLists.txt` 是共享文件，本轮文件所有权只允许写 `douyin/**`；`main` 明确打印「HTTP 监听未启用」而非假服务，README 给出 20 行接入步骤 |
| 登录/鉴权/限流/WS 通知（S2/S9） | 属后续轮次；本轮只到数据层与只读 API |
| bcrypt/argon2 密码哈希 | 仓库无该依赖；种子用 `sha256$salt$hex` 演示态，README 标注生产前必须替换 |
| 点赞明细 500/视频 | `likes` 有幂等唯一键 + 仅 30 用户，明细上限 30；`videos.like_count` 0–500 为业务计数（模拟历史/端外），两者不必相等 |
| 媒体文件入库 | 60 个 mp4 约 90 MB，入库会让仓库膨胀；`data/media/` 已 gitignore，`seed_data.py` 可 1.5 分钟复现 |
| UI 与截图测试 | 按任务「先不做 UI」；下轮按 headless 约定（Playwright `headless:true`、端口 30000+、127.0.0.1）执行 |

## 8. 风险与回滚

- 风险：`data/douyin.db` 是二进制、随 seed 时间戳变化；重复 seed 会改 DB
  （互动结构由固定随机种子决定，仅时间字段变化）。媒体未入库，clone 后需
  跑一次 seed 才能看到视频文件。
- 回滚：`git revert <commit>` 即可；不改 `src/**`、`include/**`，对核心库零影响。
- 端口 30080 目前未监听，无端口冲突风险。

## 9. 下一步（一个具体动作）

在 `user/modules/app/CMakeLists.txt` 注册 `add_subdirectory(douyin)` 并链接
`go2cpp_bento_http`，新增 `server/bento_adapter.cpp`（http::Request →
douyin::http::Request，Dispatch 后回写），然后启动 30080 端口做 headless 冒烟。
