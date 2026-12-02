# 直播第二阶段：MediaMTX 真实推流 + 低延迟优化实测（2026-12-02）

> 前置：`douyin-live-phase2-2026-12-01.md` 判定「路线 A 阻塞于拿不到 MediaMTX」。
> 真树 `/UserData/CodexWorkSpace/Go2cpp` @ `6f21fd9b`（feat/isolated）；全程 Windows 下载 → WSL 运行，仅 127.0.0.1，未常驻公网。

## 一、下载与启动（U15/U16）

- `https://github.com/bluenviron/mediamtx/releases/download/v1.15.5/mediamtx_v1.15.5_linux_amd64.tar.gz` → HTTP 200，`23,695,207 B`；二进制 `47,961,311 B`，`--version` → `v1.15.5`。
- 二进制不入库；放 WSL `/tmp/mediamtx/`（WSL 实例重启会清空 `/tmp`，复跑按本节重下；本轮另有持久副本 `/var/tmp/u17/mediamtx.bin`）。
- 启动：`setsid nohup /tmp/mediamtx/mediamtx /tmp/mediamtx/mediamtx.yml >/tmp/mediamtx/mediamtx.log 2>&1 &`；探活 `curl -s -o /dev/null -w '%{http_code}' http://127.0.0.1:8888/` → 404（预期）。
- 配置：`rtsp: no`、`webrtc: no`、`srt: no`；`rtmpAddress: 127.0.0.1:1935`；`hlsAddress: 127.0.0.1:8888`；`hlsAllowOrigins: ['*']`；`paths: all_others`（RTMP 的 `live/demo` 整段是 path）。

## 二、U16 基线（`-c copy` + mpegts）

- 推流：`ffmpeg -re -stream_loop -1 -i v001.mp4 -c copy -f flv rtmp://127.0.0.1:1935/live/demo`（源 8.37s、GOP≈8.3s）。
- `index.m3u8` 首可读 **16.43s**；子 playlist 首个 `#EXTINF` **16.45s**；首片 **8.28s**；页面起播 **0.62s**；端到端 **18–19s**；`verify_hls_mediamtx.py` → `checks=15 failures=0`。

## 三、低延迟优化（U17，2026-12-02）

### 3.1 改法

- 推流改重编码：`ffmpeg -re -stream_loop -1 -i v001.mp4 -c:v libx264 -preset ultrafast -tune zerolatency -g 30 -keyint_min 30 -sc_threshold 0 -b:v 1500k -c:a aac -f flv rtmp://127.0.0.1:1935/live/demo`（30fps → GOP 1s）。
- `mediamtx.yml`：`hlsVariant: lowLatency` + `hlsSegmentDuration: 1s` + `hlsPartDuration: 200ms`（fMP4 + parts）。
- 脚本 `verify_hls_mediamtx.py` 同步改推流命令/配置/延迟输出；断言 `currentTime>0.5`、无 pageerror；延迟 ≥10s 只打 `known_issue` 不 fail。

### 3.2 实测（3 轮中位，固定「推流开始→打开页面」20s）

| 指标 | 中位 | 单轮 |
|---|---|---|
| master 可读 | `2.13s` | 2.13/2.13/2.13 |
| 子 playlist 首个 `#EXTINF` | `2.13s`（gap 占位） | 同上 |
| 真实首片可拉 | `8.17s` | 8.17/8.17/8.17 |
| 页面起播 `currentTime>0.5` | `253ms` | 253/255/245 |
| 端到端（playingDate） | `4.72s` | 4.41/4.72/4.79 |
| ffmpeg CPU | `36.6%` | 36.7/36.5/36.6 |

- 端到端方法：页面 `currentTime>0.5` 时读 hls.js 实例的 `playingDate`（当前画面对应的 `EXT-X-PROGRAM-DATE-TIME`），`Date.now() - playingDate` 即估算；无实例时回退「首片+起播」并在输出标注。
- 最终验收：`checks=16 failures=0`，`LATENCY_MS 4661`；页面 hls.js 仍为 `lowLatencyMode:false, liveSyncDurationCount:2`（U21 已改，见第四节）。
- 3 轮均 `no pageerror`、无 HTTP≥400；截图 `.dsh_tmp/u17-shots/live-hls-lowlatency.png`。

### 3.3 变异（`-g 30` 改回 `-c copy`，GOP 8.3s）

| 指标 | 重编码（GOP 1s） | `-c copy`（GOP 8.3s） |
|---|---|---|
| master 可读 | `2.13s` | `16.42s` |
| 真实首片 | `8.17s` | `71.28s` |
| 页面起播 | `253ms` | `357ms` |
| 端到端 | `4.72s` | `20.85s` |
| ffmpeg CPU | `36.6%` | `1.5%` |

变异后脚本已还原（`md5 3724cff4…` 与正版一致）。

### 3.4 限制与判断

- 瓶颈①：真实首片 `8.17s` 是 MediaMTX LL-HLS 启动行为——`hlsSegmentCount` 默认 7 且 **LL-HLS 强制 ≥7 段**（日志 `Low-Latency HLS requires at least 7 segments`），前 7 段为 `gap.mp4` 占位（GET 404），第 8 段（seg7）才可拉；与 GOP 无关，调小 segmentCount 不可行。
- 瓶颈②：稳态 `4.72s` 中 hls.js 自报 `hls.latency≈2.2s`，来自 `lowLatencyMode:false + liveSyncDurationCount:2`；前端开关见第四节。
- 判断：**稳态可压到 <10s（4.72s，较 U16 的 18–19s 降约 4 倍）**；「开播→观众首帧」仍需 8.2s（LL-HLS 启动成本），两个口径不能相加当达标。真实直播中主播先推流、观众后进入，观众侧即 4.72s。
- 未做：公网部署、systemd 常驻、多码率。

## 四、前端 LL 开关（U21，`b3ee9d0d`）

- 改法：`startLiveHls()` 在 `hls_url`（MediaMTX LL-HLS）时用 `{ lowLatencyMode: true, liveSyncDurationCount: 1, maxLiveSyncPlaybackRate: 1.5 }`；本地切片分支保持 `{ false, 2 }`，并写 `data-hls-latency-mode=ll|default`。
- 断言：`verify_hls_mediamtx.py` 增加 LL 配置、追赶上限、currentTime 前进、无 stalled 四项，`checks=16 → 20`。

| 指标（3 轮） | 改前（非 LL） | 改后（LL） | 变化 |
|---|---|---|---|
| `LATENCY_MS` 中位 | 4169（4195/4169/2591） | 1710（1710/3518/1559） | -59% |
| hls.js 自报 `latency` | 2.217s | 1.254s | -43% |
| `waiting` / `stalled` | 1 / 0 | 1 / 0 | 无退化 |
| currentTime 1.5s 前进 | 1.51s | 1.50–1.52s | 稳定 |

- `waiting` 只出现在起播瞬间（384–496ms），起播 253 vs 256ms 持平；LL 后单轮波动仍大（1559–3518ms）。
- 变异：LL 分支 `lowLatencyMode` 改回 false（`liveSyncDurationCount` 仍 1）→ `FAIL LL 模式生效`、`checks=20 failures=1`、延迟 3077ms；还原 → `checks=20 failures=0`。延迟数字与 LL 最差轮重叠，不能单独判红，配置断言才是硬判据。
- 限制：收益主要来自 `liveSyncDurationCount 2→1`；「开播→观众首帧」仍受 8.2s 首片约束；单轮波动大，中位可信、单轮不作结论；未测公网抖动。

## 五、前端接入（U16）与踩坑

- 房间页 `#/live/<id>?hls=1&hls_url=<master>`：hls_url 只放行 http(s)/同源路径，非法值静默回退本地切片；失败回退 MP4；`data-hls-origin=mediamtx|local` 区分徽标。
- 回归：`verify_hls.py` → `checks=12 failures=0`；`e2e_flow.py` → CONSOLE/PAGE/HTTP=0。
- 踩坑：① Playwright 全局 XFF 让 hls.js 跨源请求带 `x-forwarded-for` 触发 preflight（MediaMTX CORS 不含该头）→ 只对本服务同源请求注入；② `-stream_loop 2` 窗口不足 → 改 `-stream_loop -1`；③ `/tmp` 随 WSL 实例重启清空 → 复跑先重下二进制。
