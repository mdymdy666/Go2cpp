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

## 五、前端接入（U16 实测，2026-12-02）

> 前置：前端 commit `ed436d13`（feat/isolated）；全部只连 `127.0.0.1`，未做公网验证。

### 5.1 前端改动（`user/modules/app/douyin/static/app.js`）

- 房间页支持 `#/live/<id>?hls=1&hls_url=<encodeURIComponent(master)>`：
  - 无 `hls_url`：仍播本地切片 `media/live/demo.m3u8`（U13 行为，向后兼容）；
  - 有 `hls_url`：hls.js 加载该 master playlist；只放行 `http(s)://` 与 `/` 开头的同源路径，非法值静默回退本地切片；
  - video 带 `data-hls-origin=mediamtx|local`，徽标区分「HLS 演示流（MediaMTX 推流）/（本地切片）」；
  - 失败路径不变：`fallbackLiveToMp4` 降级 MP4 + toast。
- 示例（本机 30080 副本）：`http://127.0.0.1:30080/#/live/1?hls=1&hls_url=http%3A%2F%2F127.0.0.1%3A8888%2Flive%2Fdemo%2Findex.m3u8`

### 5.2 验收脚本（新增 `user/modules/app/douyin/scripts/verify_hls_mediamtx.py`）

- 前置：MediaMTX v1.15.5 放到 `/tmp/mediamtx/mediamtx`（下载见第一节；脚本自动写 mediamtx.yml）。
- 一键：`cd user/modules/app/douyin && python3 scripts/verify_hls_mediamtx.py`
- 流程：起 MediaMTX → 起 30098 隔离服务（DB 副本 + media 软链）→ ffmpeg `-re -stream_loop -1 -c copy -f flv rtmp://127.0.0.1:1935/live/demo` → Playwright 注册/开播/打开 `?hls=1&hls_url=...` → 断言 → 收尾 kill + 删 `/tmp/mediamtx` 与 `data/media/live`。
- 实测输出（最终绿）：`checks=15 failures=0`，截图 `.dsh_tmp/u16-shots/live-hls-mediamtx.png`。

### 5.3 实测数字

| 项 | 实测 |
|---|---|
| 推流开始 → master+子 playlist+首片可拉 | `18.26s` |
| 打开页面 → `currentTime>0.5` 且 `readyState>=2` | `0.62s` |
| video 状态 | `currentTime=2.52s`、`readyState=4`、`buffered=8.39s`、`src=blob:`(MSE) |
| 浏览器实拉 MediaMTX | master ×2、ts ×1（`1,840,520 B`） |
| 本地切片不回归 `verify_hls.py` | `checks=12 failures=0` |
| 全链路 `e2e_flow.py`（30080 副本） | `CONSOLE/PAGE/HTTP=0`，exit 0 |
| 变异（去掉 hls_url 分支） | `checks=15 failures=7`（hls_url/hlsOrigin/blob/badge/切片/HTTP 404 全红） |

- 延迟判断：首片受源 GOP≈8.3s 约束（mpegts 首片 8.28s），端到端约 18–19s；页面起播快是因为切片已在滚动，hls.js 直接拉最近片段，不额外等待。
- 未做（诚实边界）：低延迟 `lowLatency` variant / 缩短 GOP、公网部署、常驻 systemd；本轮仅 127.0.0.1 本机验证。

### 5.4 踩坑（预期 vs 实际）

- 预期「Playwright 全局加 `X-Forwarded-For` 不影响 HLS」，实际 hls.js 的跨源 XHR 也带上该头，触发 preflight；MediaMTX 的 `Access-Control-Allow-Headers` 不含 `x-forwarded-for`，报 CORS 失败并降级 MP4。改为只对本服务同源请求注入 XFF（`context.route`）。
- 预期「`-stream_loop 2`（约 25s）够覆盖浏览器流程」，实际推流到首片 18.26s 后窗口偏紧；验收脚本改用 `-stream_loop -1` 循环推流，结束时 kill。
- 预期「`/tmp` 的 MediaMTX 可跨调用保留」，实际 WSL 实例重启会清空 `/tmp`（本轮 08:19 再次发生），复跑必须重新部署。
