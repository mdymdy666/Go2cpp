# 抖音直播：能力盘点与 MVP 计划（2026-12-01）

> 用户指令：先固定原有部分不出 bug，再完成直播模块。
> 本文回答两件事：① 直播涉及的 7 类能力我们现在有多少；② 第一阶段 MVP 做什么、不做什么。

## 一、能力盘点（2026-12-01 代码实测）

| # | 能力 | 现状 | 证据 / 说明 |
|---|---|---|---|
| 1 | RTMP 推流 | **无** | `grep -rlE '\bRTMP\b' src include` 0 命中 |
| 2 | SRT 协议 | **无** | 仅有 `src/media/srtp.cpp`（SRTP 加密，不是 SRT 传输），`\bSRT\b` 0 命中 |
| 3 | 媒体服务器（SRS/MediaMTX） | **无** | 未安装、仓库无相关配置；当前媒体只 `popen` ffprobe/ffmpeg 做转码 |
| 4 | HLS / LL-HLS 切片 | **无代码** | ffmpeg 具备该能力（外部工具），但应用侧 0 行 HLS 逻辑 |
| 5 | 房间 / 弹幕 | **可复用改造** | 无 `live_*` 表；但私信/通知已有「表 + 2s 轮询」范式（`verify_dm.py` 16/0） |
| 6 | 礼物 / 支付 | **无** | 无支付渠道、无钱包/流水表 |
| 7 | 内容审核 | **有底子** | review/reports/admin 后台可复用；直播**流**审核（截图/鉴黄）无 |
| 8 | 连麦 WebRTC | **底子有、未接** | `include/go2cpp/{p2p,relay,tunnel}` + `src/media/{dtls_srtp,srtp,rtcp_scheduler}`；无信令/房间，示例未接 |

**结论**：真实直播（推流 → 媒体服务器 → HLS 播放）目前具备度为 **0**；可复用资产集中在「轮询消息」「审核后台」「媒体加密/传输底层」。因此第一阶段不做真实推流。

## 二、第一阶段 MVP（L1，本轮范围）

**目标**：用户能「进直播间、看占位流、发弹幕、看到别人的弹幕、主播开关播」。用已有视频文件循环播放模拟直播流，不接 RTMP/SRT/HLS。

| 项 | 内容 |
|---|---|
| 数据表 | `live_sessions(id, host_id, title, status, started_at, ended_at, viewer_count)`、`live_messages(id, session_id, user_id, content, created_at)` |
| 后端 | `POST /api/live/rooms`（开播）、`POST /api/live/:id/end`、`GET /api/live/rooms`（在线列表）、`GET /api/live/:id`、`GET /api/live/:id/messages`、`POST /api/live/:id/messages` |
| 前端 | `#/live/:id` 页：占位播放器（`<video loop>` 用 `data/media/videos/v001.mp4`）、主播信息、弹幕列表 + 输入框、结束态提示；feed/主页加入口 |
| 弹幕 | 2s 轮询（复用私信范式），仅页面可见时轮询；发送后立即本地追加 |
| 审核 | 复用现有举报/审核后台：直播弹幕可被举报（最小：复用 `reports` 表 target_type=live_message） |
| 验收 | `scripts/verify_live.py`：开播 → 另一账号进直播间 → 发弹幕 → 对方 5s 内看到 → 结束直播 → 页面显示「直播已结束」；变异红绿 |

**不做（第一阶段）**：真实推流（RTMP/SRT）、HLS 切片、礼物/支付、连麦、直播流内容审核、回放。

## 三、第二阶段（真实推流，待 MVP 验收后评估）

1. 外部媒体服务器：MediaMTX 或 SRS（apt/二进制安装，不违反零依赖——与 ffmpeg 同为外部工具）；
2. 推流：ffmpeg `-re -i file -c copy -f flv rtmp://...`；
3. 播放：MediaMTX 输出 HLS（`/live/<id>/index.m3u8`），前端 `<video>` 直接播 HLS（Safari/Edge）或 hls.js；
4. 验收：`ffprobe` 拉流成功 + 页面播放 10s 无错误 + 延迟测量（目标 <10s）；
5. 风险：服务器需常驻媒体进程（用户要求公网不常驻，需按需启动/关闭）。

## 四、礼物 / 支付 / 连麦（不做，理由）

- 礼物/支付：无支付渠道与合规主体，演示环境不做假支付；
- 连麦：需要信令服务器 + WebRTC 房间 + TURN（30000 coturn 用户明确不要动），成本远高于 MVP；
- 直播流审核：需要抽帧 + 鉴黄模型，演示环境不做。

## 五、验收口径

- 第一阶段：`verify_live.py` 全绿 + `e2e_flow.py` 0 错误 + 原有 5 个验证脚本不回归；
- 第二阶段：HLS 播放 + 延迟数字，另立文档。

## 六、实现状态（2026-12-01 21:55 更新）

| 项 | 状态 | commit | 验收 |
|---|---|---|---|
| L1 房间/弹幕/开播状态/占位流 | ✅ 已实现 | `90a9a0ff`/`a7f41e5f` | `verify_live.py` → `checks=10 failures=0` |
| L2 在线人数后端（60s last_seen 窗口） | ✅ 已实现 | `5def9452` | `verify_live_viewers.py` → `checks=15 failures=0` |
| L3 在线人数前端展示 + join | ✅ 已实现 | `8b637335` + `2c2e56ed` | `verify_live_viewers_ui.py` → `checks=14 failures=0` |
| L4 在线观众列表 + 进场提示 | ✅ 已实现 | `78eb2447` + `59f664ab` | `verify_live_list.py` → `checks=17 failures=0` |
| L5 弹幕举报闭环 | ✅ 已实现 | `289e2413` + `41316f8a` | `verify_live_report.py` → `checks=17 failures=0`（含后台展示） |
| L6 弹幕下架（hidden 表 + 过滤） | ✅ 已实现 | `0be1247e` + `72c1ea06` | `verify_live_hide.py` → `checks=21 failures=0` |
| 真实推流（RTMP/HLS） | ⛔ 环境阻塞 | - | 见 `douyin-live-phase2-2026-12-01.md`：无 MediaMTX/SRS、无免密 sudo、WSL GitHub 不可达 |

> 注：在线人数是「近 60s 活跃 distinct user_id」的近似值，不是真实并发；页面文案为「在线 N」。
