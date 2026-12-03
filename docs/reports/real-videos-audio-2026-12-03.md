# 有声真实素材替换（H6b，2026-12-03）

## 本轮结论
**完成（有条件）**——`published=60` 中 `with_audio=60`（目标 ≥50），55 条无声 Mixkit 已全部替换为带 aac 音轨的实拍视频；但最终来源为 B 站公开视频，画面带字幕/花字且版权归 UP 主（见「风险」）。

## 来源尝试与结论
| 源 | 结果 | 原因（实测） |
|---|---|---|
| Pexels CDN | 不可用 | `25/30/24/50/60fps` × `hd/uhd/sd`、`/download/video/<id>/` 端点全部 `ffprobe` 无音轨 |
| Coverr | 不可用 | `360p/720p/1080p`（含 `?download=true`）均无音轨 |
| Mixkit | 不可用 | H6 已证 55/55 无音轨；本轮复核 720p 仍无 |
| archive.org | 不可达 | WSL/Windows `curl -4`、Python urllib、web_fetch 全超时 |
| Wikimedia Commons | 不可达 | API/upload 域名 TLS 握手超时 |
| Pixabay | 不可用 | 页面/API/CDN 被 Cloudflare 403（`Just a moment`），API 无 key |
| 本地历史素材 | 部分可用 | 3963 个文件有音轨，但 ≥10s 仅 37 个；与现有 60 条去重后仅 6 条不重复 |
| **B 站公开视频** | **采用** | 6 个分区排行榜 238 条 10–120s 候选，转码 58 条、去重选 55 条，全部 aac |

## 替换与现状
- 替换 `55` 条（id `195–249`）：`media/videos/rv001–rv055.mp4`，封面 `media/covers/rv001–rv055.jpg`。
- 有声 `60/60`（5 条基线 + 55 条新）；无声 `0`；不新增行；基线 `170/171/181/187/194` 未动。
- DB 先备份（sqlite backup API）：`data/douyin.db.bak-before-h6b-20261203T154343`。
- 标题按实际时长重写为 `实拍素材 NN · X 秒`（NN 两位补零，与 H6 格式一致）。

## 时长与画质
- 时长 `10.17–114.66s`，`duration_ms>=10000` = `60/60`；最短 `10170ms`、最长 `114660ms`。
- 时长分布：`10–20s` 27 条、`20–40s` 13 条、`40–80s` 18 条、`80–120s` 2 条。
- 分辨率：横屏 `1280x720` 11 条、竖屏 `720x1280` 49 条（含 `720x960` 3 条）；封面统一 `640x360` 居中裁剪。
- 转码：`libx264 -preset medium -crf 23 -pix_fmt yuv420p -c:a aac -b:a 128k -movflags +faststart`。
- 剔除 3 条不合格（手机翻拍、纯文字卡、卡通游戏），用备选 `rv056–rv058` 顶替。

## 去重
- 首帧 160x90 → 8x8x8 直方图；欧氏距离 `<0.08` 且亮度差 `<20` 判重（首帧过黑时取 1s 帧）。
- 最终 60 条两两 `1770` 对：`dups=0`；视频/封面缺失 `0`。
- 与替换前 60 条（含 5 条基线）比对时，55 条新素材最小距离 `0.0938 > 0.08`。

## 风险
| 风险 | 影响 | 缓解 |
|---|---|---|
| B 站视频版权归 UP 主 | 高 | 仅本地演示；对外发布前须换授权素材 |
| 画面带字幕/花字/水印 | 中 | 已剔除 3 条纯文字卡/动画；余下为实拍+花字 |
| 竖屏占 49/60，与基线横屏混排 | 低 | DB 如实记录宽高；封面 16:9 裁剪，UI 不变形 |

## 复验命令
- DB：`select count(*),sum(has_audio),sum(duration_ms>=10000) from videos where status='published'` → `60|60|60`
- 音轨：`ffprobe -v error -select_streams a -show_entries stream=codec_name,channels -of compact data/media/videos/rv001.mp4` → `aac|2`
- Feed：`curl -s 127.0.0.1:30080/api/feed` → `20` 条，`has_audio` 全 `true`
