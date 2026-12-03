# 抖音直播延迟只读分析（2026-12-03）

- 真树 `/UserData/CodexWorkSpace/Go2cpp`，开工 HEAD `04d6a2de`，分析时 HEAD `1944af8c`（分支 `feat/isolated`）。
- 严格只读：未改代码/配置/DB；测量用独立路径 `h8lat`，测后已清理。

## 1. 链路

主播浏览器 `getUserMedia`（H264，无音频）→ WHIP → MediaMTX 8889 → LL-HLS（1s seg / 200ms part，`data/media/live/live/demo`）→ 8888 → TLS 代理 30081（`/hls/`→8888、`/whip/`→8889）→ SSH 反向隧道 `8.148.80.173:30001` → 观众 hls.js（`static/app.js:3091`）。

## 2. 实测（命令 + 数字）

| 项 | 实测 | 方法 |
|---|---|---|
| T1 推流→master 200 | **2567 ms** | `ffmpeg -re -f lavfi -i testsrc2 … -f flv rtmp://127.0.0.1:1935/h8lat` + 50ms 轮询 `curl 8888/h8lat/index.m3u8` |
| T2 首个 `#EXTINF` | **2583 ms**（首个 PART 2579ms） | 轮询 `8888/h8lat/video1_stream.m3u8` |
| T3 页面→`currentTime>0` | **110 ms**（当前默认）/ **102 ms**（LL 1/1.5） | Playwright 1.64.1 + Chromium，hls.js 1.5.18 |
| T4 采集→显示 | **0.775 s**（当前 `{}`）/ **1.062 s**（LL 1/1.5） | 推流烧录 `%{localtime:%T}`+PTS，截图 `t_shot-(T_start+PTS)`，与 `hls.latency` 0.775/1.062 一致 |
| T5 请求耗时 | 本地 8888 **0.5 ms**；代理 30081 **45 ms**；公网 30001 **270–297 ms**（conn 38–53、TLS 180–198）；185KB seg **575 ms** | `curl -k -w`，3 次 |
| 媒体边缘 | **47–55 ms**（part 200ms） | 解析 PDT+parts vs now |
| 现网 part | target **1.25 s**，最大 **4 s**（241 条告警） | `/tmp/mediamtx.log` |

## 3. 四段拆分

| 段 | 数字 | 证据 |
|---|---|---|
| 采集/编码 | **<100 ms**（反推 T4-latency-edge≈0；浏览器 WHIP 估 50–150ms） | 截图 PTS vs 墙钟 |
| MediaMTX 分段 | **47–55 ms**（200ms part）；**现网 1–4 s** | edge 采样 / 日志 |
| HLS 播放缓冲 | **0.775 s**（当前默认）/ 1.06s（LL）/ 2.09s（旧 2 段） | `hls.latency` 实测 |
| 网络/代理 | 0.5ms 本地；**45 ms/req 代理**；公网 270–297ms 新连接、~100ms 复用；185KB **575 ms** | `curl -w` |

**总延迟**：本地 0.78s；公网测试流 1.1–1.4s；现网屏幕共享流 **5s+**（码率/带宽 + part 漂移）。

## 4. 瓶颈

1. **推流码率 vs 公网带宽**：现网屏幕共享 `getDisplayMedia`（`app.js:2698`）未限分辨率，实际 2560x1600@60，master `BANDWIDTH=11521791`（11.5Mbps）；公网隧道实测 **2.6Mbps**（185KB/575ms）。HLS 固定码率无法自适应，segment 下载持续落后 → 延迟累积，这是「极其严重」的主因。
2. **MediaMTX part 漂移**：浏览器 WHIP 关键帧间隔长/帧率不稳，part 从 200ms 漂到 **1–4s**（日志 241 条），再叠加。
3. **代理/隧道**：`tls_proxy.py:337-347` 每请求新建上游 TCP 并整包缓冲，本地固定 **45ms**/请求；公网每次新连接 **270–297ms**（TLS 180ms）。
4. **静态旧文件**：本地/HTTP 观众走 `cameraHlsSrc()`（`app.js:2599`）→ 30080 静态磁盘文件，实测 `Last-Modified` 为 1 小时前，播的是旧 playlist（正确性缺陷）。

## 5. 改进建议（成本/收益/风险）

| # | 建议 | 成本 | 收益 | 风险 |
|---|---|---|---|---|
| 1 | 屏幕共享限 1280x720@30 + `contentHint='motion'`（`app.js:2698`） | 小 | 码率降到 1–2Mbps，带宽可承载；part 稳定 | 低（画质下降） |
| 2 | 本地/HTTP 也走 8888 实时（改 `cameraHlsSrc` 或 30080 反代 8888） | 小 | 消除「播 1h 前旧文件」 | 低 |
| 3 | 稳定 GOP：推流端 `-g 30` / 浏览器 sender 参数 + 固定 30fps | 小 | part 1–4s→200ms（-1~3.8s） | 中（兼容） |
| 4 | TLS 代理流式转发 + 上游 keep-alive（`tls_proxy.py:337-347`） | 中 | -45ms/req，首字节 -100~200ms | 中 |
| 5 | 公网直连部署（去 SSH 隧道） | 中 | -52ms RTT、-180ms TLS | 低 |
| 6 | WHEP 拉流替代 HLS（8889 已开 `/live/demo/whep`） | 高（candidate 仅 127.0.0.1，需公网 UDP/TURN） | 0.78s→0.3–0.5s，且拥塞自适应 | 中（防火墙/兼容） |
| 7 | MediaMTX 转码/降码率（ffmpeg 中转 720p） | 中 | 带宽适配，避免累积延迟 | 低 |

## 6. 限制

- 推流用 ffmpeg RTMP（等价入站），未改 WHIP 发布页；T4 误差 ±0.1s。
- 现网 `live/demo` 为他人浏览器会话，仅只读采样；测量脚本与测试流已清理。
- 原始截图：`.dsh_tmp/cur_code.png`、`cur_ll.png`、`t4_ll.png`、`t4_default.png`（临时）。
