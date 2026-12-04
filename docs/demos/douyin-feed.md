# douyin 首页 feed 能力演示（多用户视角）

- **录制日期**：2026-12-04
- **真树**：`/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`
- **被测实例**：`http://127.0.0.1:30080`（本地实例，未重启）
- **录制方式**：Playwright `chromium` **headless** + `record_video_dir` 屏幕录制，全部状态变化来自真实
  `click` / `type` / `mouse.wheel` 事件；**未使用** `page.evaluate` 改写 DOM 或伪造计数
  （evaluate 仅用于读取播放器 `readyState`/`currentTime` 做自检）。
- **起止页面**：`#/feed`（游客）→ `#/video/249`（user02 登录态）
- **时长**：00:36.68（36.68 秒）
- **分辨率**：1280 × 800
- **文件大小**：2,879,151 字节（约 2.75 MiB）
- **编码**：H.264（`libx264`，`yuv420p`，`+faststart`，无音轨）
- **视频文件**：`docs/demos/douyin-feed.mp4`
- **抽帧**：`docs/demos/douyin-feed-frame-1.png`（00:03，游客 feed）、
  `docs/demos/douyin-feed-frame-2.png`（00:15，user01 视频详情）

## 展示的能力

1. **首页 feed 真实浏览**：推荐流卡片渲染（封面/时长/作者/标签/点赞数）、鼠标滚轮无限滚动加载。
2. **视频详情与播放**：点击卡片进入 `#/video/:id`，HTML5 视频自动播放（`readyState=4`，播放进度真实推进），
   支持返回列表并复用列表状态。
3. **真实登录**：游客态「登录」入口 → 账号密码表单 → `user01` 登录成功，顶部入口变为
   `@山野小食光`，登录态存 `sessionStorage`。
4. **点赞**：真实点击 ♥，计数 `0 → 1`，按钮点亮（`action-btn liked`），服务端返回真实计数覆盖乐观值。
5. **关注**：真实点击作者「关注」，按钮变为「已关注」，写关注关系。
6. **多用户隔离**：退出 `user01`、登录 `user02`（`@背包客阿远`）后，看**同一个视频**：
   ♥ 计数仍为 1（user01 的点赞），但 user02 的 ♥ **未点亮**；关注按钮为「关注」而非「已关注」
   —— 证明点赞/关注状态按账号隔离，服务端按 Bearer token 区分用户。
7. **账号切换**：个人主页「退出登录」→ 游客态 → 登录另一账号，全程真实 UI 操作。

## 操作步骤（逐条，含时间戳）

| 时间 | 用户视角 | 操作 |
|---|---|---|
| 00:00.4 | 游客 | 打开 `http://127.0.0.1:30080/#/feed`，等待 `.feed-grid` 渲染 |
| 00:02.7 | 游客 | 鼠标滚轮向下滚动第 1 次（看到第二屏卡片） |
| 00:04.0 | 游客 | 鼠标滚轮向下滚动第 2 次 |
| 00:05.7 | 游客 | 点击第 3 张视频卡进入详情页，视频自动播放（进度 1.08s 推进） |
| 00:10.1 | 游客 | 点击详情页左上「返回」回到 feed |
| 00:11.1 | 游客 → **user01** | 点击顶部「登录」，打开登录页（**视角切换点**，切换前停留约 1s） |
| 00:14.2 | user01 | 真实输入 `user01` / `Passw0rd!` 并提交，登录成功，顶部变 `@山野小食光` |
| 00:15.3 | user01 | 进入视频 `249`（《实拍素材 60 · 71 秒》，作者 27 老电影修复师） |
| 00:20.6 | user01 | 点击 ♥ 点赞：计数 `0 → 1`，按钮点亮 |
| 00:22.1 | user01 | 点击作者「关注」：按钮由「关注」变为「已关注」 |
| 00:24.3 | user01 | 返回 feed，停留约 1s（切换前停顿） |
| 00:25.3 | user01 | 点击顶部 `@山野小食光` 进入个人主页 |
| 00:26.6 | user01 → 游客 | 点击「退出登录」，回到游客态 feed |
| 00:27.5 | 游客 → **user02** | 再次点击「登录」，打开登录页（**视角切换点**，切换前停留约 1s） |
| 00:30.7 | user02 | 真实输入 `user02` / `Passw0rd!` 并登录，顶部变 `@背包客阿远` |
| 00:31.7 | user02 | 进入**同一个视频 249** |
| 00:34.5 | user02 | 停留在详情页：♥ 计数显示 `1`（来自 user01）但**未点亮**，关注按钮为「关注」 |
| 00:36.7 | user02 | 录制结束（末帧停留约 2s 便于核验） |

## 多用户隔离证据（逐项可核验）

| 状态 | user01（山野小食光） | user02（背包客阿远） |
|---|---|---|
| 顶部登录入口 | `@山野小食光` | `@背包客阿远` |
| 视频 249 点赞按钮 class | `action-btn liked` | `action-btn`（未点亮） |
| 视频 249 点赞计数 | `1` | `1`（服务端真实计数，非 user02 的点赞） |
| 视频 249 关注按钮 | 「已关注」 | 「关注」 |
| 点赞接口归属 | `POST /api/videos/249/like`（user01 token） | 未调用；仅 `GET /api/videos/249`（user02 token） |

## 录制实现要点

- 每个操作之间 `wait_for_timeout(1000~2200)`，用户视角切换前额外停留，总时长 36.68s（要求 20–60s）。
- 录屏：`browser.new_context(record_video_dir="/var/tmp/demo-recv/raw",
  record_video_size={"width":1280,"height":800}, viewport=1280×800)`；`context.close()` 后
  Playwright 落盘 webm，再用 `/usr/bin/ffmpeg -c:v libx264 -pix_fmt yuv420p -movflags +faststart`
  转 mp4（webm 8,150,796 字节 → mp4 2,879,151 字节）。
- **为什么用 headless + `record_video` 而不是桌面录屏**：WSL2 无 X 服务器/Xvfb，桌面录屏不可用；
  headless Chromium 的 `record_video` 直接合成页面帧，分辨率/帧率稳定、无窗口边框与通知干扰，
  且同一脚本能精确控制操作节奏（视频时间轴与脚本步骤一一对应，便于按时间戳核验）。
- 复跑命令：

  ```bash
  cd /UserData/CodexWorkSpace/Go2cpp
  python3 scripts/record_demo_feed.py
  ```

  前置条件：`127.0.0.1:30080` 已有 douyin 实例在运行；视频 `249` 在录制前对 user01/user02
  均为「未点赞、未关注作者 27」，否则重复点赞会变成取消点赞，需先换目标视频。

## 复现与验收命令

```bash
ffprobe -v error -show_entries format=duration,size -show_entries stream=width,height \
  -of default=nw=1 docs/demos/douyin-feed.mp4
ffmpeg -ss 3  -i docs/demos/douyin-feed.mp4 -frames:v 1 docs/demos/douyin-feed-frame-1.png
ffmpeg -ss 15 -i docs/demos/douyin-feed.mp4 -frames:v 1 docs/demos/douyin-feed-frame-2.png
```

## 已知限制

- 本段只覆盖 feed 浏览、登录、点赞、关注与多用户隔离；**直播（开播/WHIP/WHEP/弹幕）不在本段**，
  按计划单独录制。
- 录制会真实写入被点赞视频的 `like_count` 与 user01 的关注关系（演示所需的真实状态变化），
  未直接修改数据库文件。
- 头部搜索框/消息等入口未操作（非本段展示范围）。
