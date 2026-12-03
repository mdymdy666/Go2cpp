# 本地实时 HLS + C27 console error 修复（H9）

- 日期：2026-12-03｜分支 `feat/isolated`｜基线 HEAD `46133a92`（修复改动未提交）
- 环境：WSL2 真树 `/UserData/CodexWorkSpace/Go2cpp`；常驻 30080 未停；MediaMTX 常驻配置未改。

## 根因

1. **本地旧文件**：`static/app.js` 的 `cameraHlsSrc()` 在本地返回 `/media/live/live/demo/index.m3u8`，读的是 MediaMTX `hlsDirectory` 落盘副本；MediaMTX 只在启动/切流时写 playlist。实测旧文件 `Last-Modified: Thu, 03 Dec 2026 06:21:32 GMT`（落后约 1h），而 8888 的 `index.m3u8` 持续改写 `#EXT-X-MEDIA-SEQUENCE`。
2. **C27**：`.build-p204` 旧二进制（13:24）不含 H5（`ce0908e1`）新增的 `POST /api/live/:id/heartbeat`（`server/handlers.cpp:3899`），新前端每 10s 发心跳；旧后端返回 404，Chromium 记 `Failed to load resource`。原过滤器只放过 `/media/` 的 404，故 C27 红。

## 改动（2 文件）

- `server/handlers.cpp`：新增 `ProxyHls()`（`GET/HEAD /hls/**` → `127.0.0.1:8888` 同路径；透传状态码/Content-Type/Cache-Control/ETag/Last-Modified，丢弃 hop-by-hop 与长度头，上游 5s 超时，失败 503）与 4 条路由（`/hls/:a/:b/:c`、`:d` 的 GET/HEAD）。
- `static/app.js`：`cameraHlsSrc()` 统一返回 `/hls/live/demo/index.m3u8`（本地与公网同源）。
- 未改 MediaMTX 常驻配置；备选方案 B（`hlsVariant: mpegts` 让 playlist 落盘刷新）需重启 MediaMTX 且延迟更高，不采用。

## 验收数字（我亲自跑）

| 命令 | 修复前 | 修复后 |
|---|---|---|
| `python3 scripts/verify_live_concurrency.py` | `28 checks / 1 failure`（C27） | `28/0` |
| `python3 scripts/verify_live_e2e.py`（隔离实例 30098 + `live/h9`） | - | `35/0` |
| `python3 scripts/verify_h4.py` | - | `26/0` |
| `python3 scripts/verify_live.py` | 未跑（见未做） | - |

- 实时性（隔离实例 30098，隔离 path `live/h9`）：`/hls/live/h9/video1_stream.m3u8` 的 `#EXT-X-MEDIA-SEQUENCE` = `26` → `+2s 28` → `+4s 30`，与 8888 同刻 `26` 对齐；还原变异后 `36/36` 一致。
- 实时性（常驻 30080，真实 `live/demo` 只读观测）：`/hls/live/demo/index.m3u8` = `200`（`Content-Type: application/vnd.apple.mpegurl`，master 2560x1600@60）；子 playlist sequence `175` → `+2s 175` → `+4s 176`，每一步都与 8888 同值；旧静态 `/media/live/live/demo/index.m3u8` 仍 `Last-Modified 06:21:32Z`。
- 变异：注释 4 条 `/hls` 路由 → 重编重启 → `30098 /hls/live/h9/index.m3u8 = 404`（8888 同刻 `200`，旧静态 `/media/live/live/demo/index.m3u8` 仍 `200`）；还原重编 → `200`。

## 未做 / 风险

- `verify_live.py`（10/0）未跑：该脚本点「摄像头开播」且不传 `?whip_url=`，前端在 http 本地写死 `8889/live/demo/whip`，会向 `live/demo` 发布；而 `live/demo` 当前有真实直播（MediaMTX 15:43:01 WebRTC 会话，2560x1600@60），父 agent 2026-12-03 裁决 (b)：禁止向 live/demo 发布，跳过。e2e 隔离 path 已覆盖开播→WHIP→观众 HLS→结束链路。
- 反代为 handler 内整段读入再回写：bento `RequestHandler` 只接受完整 `Response`（`include/go2cpp/bento/net/http_server.hpp:178`），无 chunked 写出接口；HLS 分片 KB~MB 级，本机回环观众端起播 `0.03–0.17s`（e2e evidence）。
- 回滚：`git revert` 本次 commit（2 文件）；或把 `cameraHlsSrc()` 改回 `media/live/live/demo/index.m3u8` 并移除 `/hls` 路由。
