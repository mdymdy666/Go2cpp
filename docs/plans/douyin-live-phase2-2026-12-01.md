# 直播第二阶段：真实推流可行性评估（2026-12-01）

> 前置：L1 MVP 已完成（房间/弹幕/开播状态/占位 mp4 流，`90a9a0ff`/`a7f41e5f`）。
> 本文回答：真实推流（RTMP → 媒体服务器 → HLS）在当前环境能不能落地、怎么落地。

## 一、环境实测

| 项 | 结果 |
|---|---|
| ffmpeg / ffprobe | ✅ `/usr/bin/ffmpeg` 6.1.1-3ubuntu5 |
| MediaMTX / SRS | ❌ 未安装（`which mediamtx srs` 无输出） |
| sudo | ❌ 需要密码（`sudo -n true` → `a password is required`） |
| WSL 访问 GitHub | ❌ `curl https://github.com` → `000`（DNS 被劫持，已知） |
| Windows 侧下载 MediaMTX | ⏳ 试过 GitHub API，240s 无响应（超时，已取消） |
| ffmpeg HLS 切片 | ✅ 实测 `-f hls` 产出 `stream.m3u8` + `stream0.ts`（8.33s，`#EXT-X-ENDLIST`） |

## 二、两条路线

### 路线 A：真实推流（RTMP → MediaMTX → HLS）

1. 获取 MediaMTX linux amd64 二进制：WSL 直连不可行，需 Windows 侧下载后 `cp` 进 WSL（本次 API 超时，未完成）；
2. 启动 `mediamtx`（RTMP 1935、HLS 8888）；
3. 推流：`ffmpeg -re -i v001.mp4 -c copy -f flv rtmp://127.0.0.1:1935/live/demo`；
4. 播放：`http://127.0.0.1:8888/live/demo/index.m3u8`；
5. 前端：Chromium/Edge 不原生支持 HLS，需要 hls.js（可从 jsDelivr 镜像取，同 R1 抓取方式）；Safari 原生支持；
6. 验收：`ffprobe` 拉流成功 + 页面播放 10s 无错误 + 延迟（目标 <10s）。

**成本**：外部二进制导入 + 常驻进程（用户要求公网不常驻，需按需启停）+ 前端 hls.js 接入。

### 路线 B：本地 HLS 演示（无推流端）

1. `ffmpeg -re -i v001.mp4 -c copy -f hls ...` 持续生成切片（实测可行）；
2. 前端 hls.js 播放本地 m3u8；
3. 局限：没有主播推流端，只能演示「HLS 播放链路」，不算真实直播。

## 三、结论与建议

- **当前环境（本轮）无法完成真实推流**：缺媒体服务器 + 无 sudo + WSL GitHub 不可达；这不是代码问题。
- 建议顺序：① 先用路线 B 把 HLS 播放链路验证（成本低、无外部进程）；② 若用户允许「从 Windows 导入 MediaMTX 二进制」，再做路线 A，且只在本地/按需启动，不常驻公网。
- 不做：自研 RTMP 服务器（工程量远大于引入 MediaMTX，且与「零第三方」无关——媒体服务器是外部工具）。

## 四、本轮已做

- 实测 ffmpeg HLS 切片：`/tmp/hls/stream.m3u8` + `stream0.ts`（8.33s）；
- 未做：MediaMTX 导入（API 超时）、hls.js 接入、真实推流验收。
