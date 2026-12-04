# douyin 首页 feed 能力演示（多用户视角）

- **录制日期**：2026-12-04（H60 高清重录版）
- **真树**：`/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`
- **被测实例**：`http://127.0.0.1:30080`（本地实例，未重启）
- **录制方式**：Playwright `chromium` **headless** + `record_video_dir` 屏幕录制，全部状态变化来自真实
  `click` / `type` / `mouse.wheel` 事件；**未使用** `page.evaluate` 改写 DOM 或伪造计数
  （evaluate 仅用于读取播放器 `readyState`/`currentTime` 做自检）。
- **起止页面**：`#/feed`（游客）→ `#/video/247`（user02 登录态）
- **时长**：00:36.63（36.63 秒）
- **分辨率**：**1920 × 1080**（viewport 1920×1080 + `device_scale_factor=2` 超采样录制）
- **码率**：**4,024,670 bps（约 4.02 Mbps）**（旧版 1280×800 约 0.63 Mbps）
- **文件大小**：18,443,867 字节（约 17.59 MiB）
- **编码**：H.264（`libx264`，preset `slow`，两遍 ABR 4 Mbps，`yuv420p`，30 fps，
  `+faststart`，无音轨）
- **视频文件**：`docs/demos/douyin-feed.mp4`
- **抽帧**：`docs/demos/douyin-feed-frame-1.png`（00:03，游客 feed）、
  `docs/demos/douyin-feed-frame-2.png`（00:15，user01 登录成功后的推荐流）

## 展示的能力

1. **首页 feed 真实浏览**：推荐流卡片渲染（封面/时长/作者/标签/点赞数）、鼠标滚轮无限滚动加载。
2. **视频详情与播放**：点击卡片进入 `#/video/:id`，HTML5 视频自动播放（`readyState=4`，播放进度真实推进），
   支持返回列表并复用列表状态。
3. **真实登录**：游客态「登录」入口 → 账号密码表单 → `user01` 登录成功，顶部入口变为
   `@山野小食光`，登录态存 `sessionStorage`。
4. **点赞**：真实点击 ♥，计数 `0 → 1`，按钮点亮（`action-btn liked`），服务端返回真实计数覆盖乐观值。
5. **关注**：真实点击作者「关注」，按钮变为「已关注」，写关注关系。
6. **多用户隔离**：退出 `user01`、登录 `user02`（`@背包客阿远`）后，看**同一个视频 247**：
   ♥ 计数仍为 1（user01 的点赞），但 user02 的 ♥ **未点亮**；关注按钮为「关注」而非「已关注」
   —— 证明点赞/关注状态按账号隔离，服务端按 Bearer token 区分用户。
7. **账号切换**：个人主页「退出登录」→ 游客态 → 登录另一账号，全程真实 UI 操作。

## 操作步骤（逐条，含时间戳）

| 时间 | 用户视角 | 操作 |
|---|---|---|
| 00:00.4 | 游客 | 打开 `http://127.0.0.1:30080/#/feed`，等待 `.feed-grid` 渲染（16 张卡片） |
| 00:02.9 | 游客 | 鼠标滚轮向下滚动第 1 次（看到第二屏卡片） |
| 00:04.1 | 游客 | 鼠标滚轮向下滚动第 2 次 |
| 00:05.9 | 游客 | 点击第 3 张视频卡进入详情页，视频自动播放（进度 1.05s 推进） |
| 00:10.4 | 游客 | 点击详情页左上「返回」回到 feed |
| 00:11.3 | 游客 → **user01** | 点击顶部「登录」，打开登录页（**视角切换点**，切换前停留约 1s） |
| 00:14.5 | user01 | 真实输入 `user01` / `Passw0rd!` 并提交，登录成功，顶部变 `@山野小食光` |
| 00:15.7 | user01 | 进入视频 `247`（《实拍素材 58 · 69 秒》，作者 25 咖啡因依赖） |
| 00:21.0 | user01 | 点击 ♥ 点赞：计数 `0 → 1`，按钮点亮 |
| 00:22.5 | user01 | 点击作者「关注」：按钮由「关注」变为「已关注」 |
| 00:24.7 | user01 | 返回 feed，停留约 1s（切换前停顿） |
| 00:25.7 | user01 | 点击顶部 `@山野小食光` 进入个人主页 |
| 00:27.0 | user01 → 游客 | 点击「退出登录」，回到游客态 feed |
| 00:27.9 | 游客 → **user02** | 再次点击「登录」，打开登录页（**视角切换点**，切换前停留约 1s） |
| 00:31.1 | user02 | 真实输入 `user02` / `Passw0rd!` 并登录，顶部变 `@背包客阿远` |
| 00:32.2 | user02 | 进入**同一个视频 247** |
| 00:35.1 | user02 | 停留在详情页：♥ 计数显示 `1`（来自 user01）但**未点亮**，关注按钮为「关注」 |
| 00:37.3 | user02 | 录制结束（末帧停留约 2s 便于核验） |

## 多用户隔离证据（逐项可核验）

| 状态 | user01（山野小食光） | user02（背包客阿远） |
|---|---|---|
| 顶部登录入口 | `@山野小食光` | `@背包客阿远` |
| 视频 247 点赞按钮 class | `action-btn liked` | `action-btn`（未点亮） |
| 视频 247 点赞计数 | `1`（0 → 1） | `1`（服务端真实计数，非 user02 的点赞） |
| 视频 247 关注按钮 | 「已关注」 | 「关注」 |
| 点赞接口归属 | `POST /api/videos/247/like`（user01 token） | 未调用；仅 `GET /api/videos/247`（user02 token） |

## 录制实现要点

- 每个操作之间 `wait_for_timeout(1000~2200)`，用户视角切换前额外停留，总时长 36.63s（要求 20–60s）。
  时间轴与 H57 版（36.68s）基本一致，**操作流程未变**：游客 → user01 → user02。
- 录屏：`browser.new_context(viewport={"width":1920,"height":1080}, device_scale_factor=2,
  record_video_dir="/var/tmp/demo-recv/raw", record_video_size={"width":1920,"height":1080})`；
  `context.close()` 后 Playwright 落盘 webm（VP9，15,345,027 字节），再用两遍 ABR 4 Mbps 转 mp4。
- **为什么用 `device_scale_factor=2` + 高质量编码，而不是简单提高分辨率**：单纯把 viewport
  调到 1920×1080 只是让 CSS 布局变大，字号/线宽仍是 1x 像素，屏幕录制出来依然发虚；
  `device_scale_factor=2` 让页面按 3840×2160 设备像素渲染，再由 screencast 缩到 1920×1080，
  等于 2x 超采样（SSAA），文字与图标边缘有真实灰度过渡，这是「看起来清晰」的关键。
  编码端：测过 `-crf 18`，在这种大面积纯色、静态的 UI 内容上只出 1.95 Mbps（低于验收线
  3 Mbps，且 x264 认为已「视觉无损」），因此改为 preset slow + 两遍 ABR 4 Mbps；
  实测 SSIM（对齐源 webm）0.99869，高于 CRF18 的 0.99753，码率 4.02 Mbps，文件仅 17.6 MiB。
- **为什么用 headless + `record_video` 而不是桌面录屏**：WSL2 无 X 服务器/Xvfb，桌面录屏不可用；
  headless Chromium 的 `record_video` 直接合成页面帧，分辨率/帧率稳定、无窗口边框与通知干扰，
  且同一脚本能精确控制操作节奏（视频时间轴与脚本步骤一一对应，便于按时间戳核验）。
- 复跑命令：

  ```bash
  cd /UserData/CodexWorkSpace/Go2cpp
  python3 scripts/record_demo_feed_hd.py
  ```

  前置条件：`127.0.0.1:30080` 已有 douyin 实例在运行；目标视频对 user01 **未点赞、未关注作者**，
  否则重复点赞会变成取消点赞。`scripts/record_demo_feed.py`（H57，1280×800）保留未动。
  仅重转码/重抽帧（不重录）时：

  ```bash
  python3 scripts/record_demo_feed_hd.py --from-webm <webm> \
    --metrics-json /var/tmp/demo-recv/metrics-hd.json
  ```

## 复现与验收命令

```bash
ffprobe -v error -show_entries stream=width,height,bit_rate,avg_frame_rate \
  -show_entries format=duration,size,bit_rate -of default=nw=1 docs/demos/douyin-feed.mp4
ffmpeg -ss 3  -i docs/demos/douyin-feed.mp4 -frames:v 1 docs/demos/douyin-feed-frame-1.png
ffmpeg -ss 15 -i docs/demos/douyin-feed.mp4 -frames:v 1 docs/demos/douyin-feed-frame-2.png
```

实测输出：`width=1920`、`height=1080`、`bit_rate=4024670`、`avg_frame_rate=30/1`、
`duration=36.633333`、`size=18443867`；脚本自检 `checks=12 failures=0`。

## 已知限制

- 本段只覆盖 feed 浏览、登录、点赞、关注与多用户隔离；**直播（开播/WHIP/WHEP/弹幕）不在本段**，
  按计划单独录制。
- 录制会真实写入被点赞视频 247 的 `like_count` 与 user01 对作者 25 的关注关系（演示所需的真实状态
  变化），未直接修改数据库文件。录制后 247 对 user01 已是「已点赞、已关注」，**再次重录必须换一个
  user01 未点赞的视频**（脚本里改 `TARGET_VIDEO`）。
- 1920×1080 下 feed 为居中定宽布局，左右为背景留白（页面自身响应式行为，非录制裁切）。
- 头部搜索框/消息等入口未操作（非本段展示范围）。

## H61 独立复核（2026-12-04，未重录）

H60 的 `4f1a0be8` 已在本轮开工前提交（mp4/两帧/md/脚本齐全，父 agent 在 `345f3c17` 已验收）。
本轮**未再次录制**：视频 247 已对 user01 点赞/关注，重录会二次写入生产数据，且当前产物的
可测指标已全部达标。独立复核结果：

- `ffprobe`：**1920×1080 / 4,024,670 bps / 36.63s / 18,443,867 B / 30 fps / h264**，与 H60 一致。
- 3s、15s 两帧可从当前 mp4 重抽，解码像素 MD5 与提交的 PNG 一致；`read_image` 目检
  顶部导航、卡片标题、评论正文均清晰；18.4s「0 点赞」→ 21.3s「1 点赞 + 已关注」→
  35.2s user02「计数 1 但 ♥ 未点亮、按钮仍为关注」均可见。
- 独立检查 **18 项全过：`checks=18 failures=0`**（分辨率/码率/fps/编码/时长/大小/两帧/
  像素一致/点赞 0→1/关注/隔离/双账号登录/feed 卡片/pageerror/时间轴/脚本自检）。
- 强制 CRF18 对照（同一 webm）：**1,953,834 bps / 8.96 MB**；再加 `-tune grain` 仍仅
  **2,743,712 bps**，均低于 3 Mbps 验收线。两遍 ABR 4 Mbps 的 SSIM 为 **0.998705**，
  CRF18 为 **0.997552**——ABR 版本同时满足码率与保真度，故保留。
