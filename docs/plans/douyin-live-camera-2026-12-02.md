# 抖音直播真实摄像头（U25）

## 结论

方案 A 本地链路跑通：主播浏览器 `getUserMedia` → `RTCPeerConnection` → WHIP
（`POST /live/demo/whip`，application/sdp）→ MediaMTX → HLS 分片落 douyin 静态
目录 → 观众 `?hls=1` 用 hls.js 播放。10 项检查全过（`checks=10 failures=0`）。

**公网限制**：MediaMTX 的 WHIP 信令只监听 `127.0.0.1:8889`，ICE 媒体走 UDP
`8189`；当前公网只通过 SSH 反向隧道暴露 TCP 30001，公网页面点「摄像头开播」
会卡在 whitelist/ICE，**必须补 TURN（coturn）或公网 UDP 端口映射**后才能用。
因此真实摄像头需用户按文末清单在本机复验，公网页当前只适合观看 HLS。

## 端口与配置

| 组件 | 地址 | 说明 |
|---|---|---|
| douyin | `127.0.0.1:30080` | 静态目录 `static/`、`/media/**` → `data/media` |
| MediaMTX RTMP | `127.0.0.1:1935` | 备用推流入口 |
| MediaMTX HLS | `127.0.0.1:8888` | playlist 源（同步器从这里抓） |
| MediaMTX WHIP/WebRTC | `127.0.0.1:8889` + UDP 8189 | 浏览器推流 |
| 测试配置 | `/tmp/mediamtx/mediamtx.u25.yml` | `webrtcAllowOrigins: ['*']`、`hlsDirectory` |

`hlsDirectory` = `user/modules/app/douyin/data/media/live`，path `live/demo`，
分片落在 `data/media/live/live/demo/`。**MediaMTX v1.15.5 只写分片、不写
playlist**；`scripts/verify_camera.py` 内含 playlist 同步线程（150ms 从 8888
原子写入静态目录），演示环境需常驻：`python3 scripts/verify_camera.py --sync-only`。

## 命令

```bash
cd user/modules/app/douyin
python3 scripts/verify_camera.py            # 起 MediaMTX + 3 端并发验收（含截图）
python3 scripts/verify_camera.py --sync-only # 只跑 playlist 同步（常驻演示）
python3 scripts/e2e_flow.py                 # 回归（需 30080 已启动）
```

## 实现要点

- 主播按钮仅对「本人 + 直播中」显示；`getUserMedia` 失败/拒绝 toast
  「未检测到摄像头或权限被拒」，保留 MP4 占位流（不静默）。
- WHIP 视频**限制为 H264**（`setCodecPreferences`）：MediaMTX 会跳过 VP8。
- 音频暂不进 WHIP：MediaMTX 的 MPEG-TS HLS 只支持 AAC，浏览器只给 Opus，
  带音频会让 muxer 报错并丢视频；先保证画面，音频需 ffmpeg 转码桥。
- 观众默认播 `media/live/live/demo/index.m3u8`，失败回退
  `media/live/demo.m3u8`，再失败降级 `media/videos/v001.mp4`。
- 3 端并发（user01 主播 / user02 观众 / 游客）在线数一致、无 JS 错误、
  结束直播后三端同步「直播已结束」。

## 回退方案 B

若 A 的公网场景必须带音频/公网推流：浏览器 `MediaRecorder` 录 webm 分片 →
`POST /api/live/:id/upload_chunk` → 服务端 `ffmpeg -re` 转 RTMP 推 MediaMTX →
HLS。需要改 `server/handlers.cpp` + `store/**`，本任务未实施。

## 真实摄像头复查清单（必做）
1. 在开发机浏览器打开 `http://127.0.0.1:30080/#/live/12`（或新建直播间）。
2. 用 `user01 / Passw0rd!` 登录，进自己的直播间，点「摄像头开播」，允许权限。
3. 期望：本地画面出现（`videoWidth>0`），另一浏览器打开
   `.../#/live/12?hls=1` 能看到同一画面；公网页因缺 TURN 不作为本机验收目标。

## 公网摄像头限制（2026-12-02 15:5x 用户实测）

- 现象：公网 `http://8.148.80.173:30001` 点「摄像头开播」→ toast「未检测到摄像头或权限被拒」。
- 根因：浏览器安全上下文——`navigator.mediaDevices` 只在 **HTTPS 或 localhost** 暴露；纯 HTTP 公网下为 `undefined`，与是否有摄像头无关。
- 结论：
  - 本机 `http://127.0.0.1:30080` 可正常用摄像头（已验收 `verify_camera.py 10/0`）；
  - 公网要用摄像头，必须 HTTP**S**（自签或 CA 证书）+ 反代，且 WHIP/ICE 需要 UDP 端口（或 TURN）；当前公网入口只有 TCP 隧道，不具备条件。
- 已要求 F14 修正提示文案：非安全上下文时提示「需 HTTPS 或 127.0.0.1」，不再误报「未检测到摄像头」。
- 待用户决策：是否加 HTTPS 端口 + UDP 端口（需授权）。

## 公网 HTTPS + WebRTC（2026-12-02 18:2x）

- 问题：公网 `http://` 下浏览器禁止 `getUserMedia`（安全上下文），用户点「摄像头开播」失败。
- 方案（复用已授权的 30001 端口，不新增端口）：本地起 **TLS 探测代理**（`/tmp/douyin-tls/tls_proxy.py`）——
  首字节 `0x16` 视为 TLS 握手（自签证书 SAN=8.148.80.173），否则按明文 HTTP 转发到 douyin 30080；
  SSH 隧道从 `30001→30080` 改为 `30001→30081`（代理）。
- 自签证书：`openssl req -x509 ... -addext subjectAltName=IP:8.148.80.173,DNS:localhost,IP:127.0.0.1`（365 天）。
- MediaMTX 同步开 WebRTC：`webrtc: yes`、`webrtcAddress: 127.0.0.1:8889`、`webrtcAllowOrigins: ['*']`、
  `webrtcLocalUDPAddress: 127.0.0.1:8189`、`webrtcAdditionalHosts: [127.0.0.1]`。
- 实测：`http://8.148.80.173:30001/healthz` = 200、`https://.../healthz` = 200（同一端口双协议）；
  `http://127.0.0.1:8889/live/demo/whip` GET = 405（端点存在，POST SDP 才对）；Windows→WSL 的 8889/30080 均可达。
- 浏览器注意：自签证书会提示「不安全」→ 高级 → 继续前往；之后页面为安全上下文，摄像头可用。
- 已知：WHIP 目标默认 `http://127.0.0.1:8889`（Windows 浏览器经 WSL2 localhost 转发到本机 MediaMTX）；
  HTTPS 页面访问 `127.0.0.1` 属 Chrome 允许的「潜在可信源」，不会被混合内容拦截。