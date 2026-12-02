# 直播第二阶段补充：真实推流（MediaMTX）落地实测（2026-12-02）

> 前置：`douyin-live-phase2-2026-12-01.md` 判定「路线 A 阻塞于拿不到 MediaMTX」。
> 真树 `/UserData/CodexWorkSpace/Go2cpp` @ `ccebb643`（feat/isolated）；本轮全程 Windows 下载 → WSL 运行，未常驻公网。

## 一、下载结果（Windows 侧 Python urllib，单 URL 超时 60s）

- `https://github.com/bluenviron/mediamtx/releases/download/v1.15.5/mediamtx_v1.15.5_linux_amd64.tar.gz` → **HTTP 200，23,695,207 B，12.2s**（首个候选即命中；v1.14.0/v1.13.0/v1.12.0/v1.11.3 与 gitee 镜像未再尝试）。
- 二进制：WSL `/tmp/mediamtx/mediamtx`，**47,961,311 B**，ELF 64-bit static，`--version` → `v1.15.5`；tar 内另有 mediamtx.yml/LICENSE。
- 未提交 tar/二进制；Windows `.dsh_tmp` 已清理，WSL `/tmp/mediamtx` 随后随实例重启被清空（tmpfs 默认不保留），复跑需按本节重新下载。

## 二、启动与推流（仅 127.0.0.1）

- 配置要点：`rtsp: no`、`webrtc: no`、`srt: no`；`rtmpAddress: 127.0.0.1:1935`；`hlsAddress: 127.0.0.1:8888`；`hlsAllowOrigins: ['*']`；`hlsVariant: mpegts`；`hlsSegmentDuration: 1s`；`hlsAlwaysRemux: yes`；`paths: all_others`（RTMP URL 的 `live/demo` 整段是 path，只配 `live` 会报 `path 'live/demo' is not configured`）。
- 启动：`setsid nohup /tmp/mediamtx/mediamtx /tmp/mediamtx/mediamtx.yml >/tmp/mediamtx/mediamtx.log 2>&1 &`；探活 `curl -s -o /dev/null -w '%{http_code}' http://127.0.0.1:8888/` → **404**（预期）。
- 推流：`ffmpeg -re -stream_loop 2 -i user/modules/app/douyin/data/media/videos/v001.mp4 -c copy -f flv rtmp://127.0.0.1:1935/live/demo`（源 8.37s，播 3 遍约 25s）。

## 三、HLS 验证数字（实测）

- `index.m3u8`（master）首次可读 **16.43s**；`main_stream.m3u8` 出现首个 `#EXTINF` **16.45s**；首片时长 **8.28s**（源 GOP≈8.3s，切片受 IDR 间隔约束）。
- `index.m3u8` 前 8 行：`#EXTM3U` / `#EXT-X-VERSION:3` / `#EXT-X-INDEPENDENT-SEGMENTS` / `#EXT-X-STREAM-INF:BANDWIDTH=1777526,...FRAME-RATE=30.000` / `main_stream.m3u8`。
- `main_stream.m3u8` 前 8 行：

```text
#EXTM3U
#EXT-X-VERSION:3
#EXT-X-ALLOW-CACHE:NO
#EXT-X-TARGETDURATION:8
#EXT-X-MEDIA-SEQUENCE:0
#EXT-X-PROGRAM-DATE-TIME:2026-12-02T08:07:48.476+08:00
#EXTINF:8.28351,
12e547f318eb_main_seg0.ts
```

- `ffprobe` 拉 HLS：`codec_name=h264`、`1280x720`，成功；ffmpeg 推流退出码 0。

## 四、限制与下一步

- 限制：外部二进制（不入库、不保留，复跑重下）；进程按需启停、不常驻公网；内置 HLS 为 master+子 playlist 结构，前端 hls.js 直接加载 `http://127.0.0.1:8888/live/demo/index.m3u8` 即可。
- 延迟：首片 16.4s 主因 GOP 8.3s + RTMP 握手/切片；HLS 起播需 3 片，端到端约 16–25s，未达 <10s 目标。
- 下一步（U13）：前端接 hls.js 播 master playlist；若需低延迟，改 `hlsVariant: lowLatency` + 缩短 GOP（如 1–2s）后重测。
- 未做：前端页面接入（本轮只验证媒体服务器链路）、systemd/常驻化、公网暴露。
