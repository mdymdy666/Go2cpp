# 直播第二阶段：MediaMTX 真实推流 + 低延迟优化实测（2026-12-02）

> 前置：`douyin-live-phase2-2026-12-01.md` 判定「路线 A 阻塞于拿不到 MediaMTX」。
> 真树 `/UserData/CodexWorkSpace/Go2cpp`（feat/isolated）；全程 Windows 下载 → WSL 运行，仅 127.0.0.1，未常驻公网。

## 一、下载与启动（U15/U16）

- `https://github.com/bluenviron/mediamtx/releases/download/v1.15.5/mediamtx_v1.15.5_linux_amd64.tar.gz` → HTTP 200，`23,695,207 B`；二进制 `47,961,311 B`，`--version` → `v1.15.5`；二进制不入库，放 WSL `/tmp/mediamtx/`（另有持久副本 `/var/tmp/u17/mediamtx.bin`）。
- 启动：`setsid nohup /tmp/mediamtx/mediamtx /tmp/mediamtx/mediamtx.yml >/tmp/mediamtx/mediamtx.log 2>&1 &`；探活 `curl -s -o /dev/null -w '%{http_code}' http://127.0.0.1:8888/` → 404（预期）。配置：`rtsp/webrtc/srt: no`、`rtmpAddress: 127.0.0.1:1935`、`hlsAddress: 127.0.0.1:8888`、`hlsAllowOrigins: ['*']`、`paths: all_others`（RTMP 的 `live/demo` 整段是 path）。

## 二、U16 基线（`-c copy` + mpegts）

- 推流 `ffmpeg -re -stream_loop -1 -i v001.mp4 -c copy -f flv rtmp://127.0.0.1:1935/live/demo`（源 8.37s、GOP≈8.3s）：`index.m3u8` 首可读 16.43s、首个 `#EXTINF` 16.45s、首片 8.28s、页面起播 0.62s、端到端 18–19s；`verify_hls_mediamtx.py` → `checks=15 failures=0`。

## 三、低延迟优化（U17，2026-12-02）

### 3.1 改法

- 推流改重编码 `-c:v libx264 -preset ultrafast -tune zerolatency -g 30 -keyint_min 30 -sc_threshold 0 -b:v 1500k -c:a aac -f flv`（30fps → GOP 1s）。
- `mediamtx.yml`：`hlsVariant: lowLatency` + `hlsSegmentDuration: 1s` + `hlsPartDuration: 200ms`（fMP4 + parts）。
- 脚本同步改推流命令/配置/延迟输出；断言 `currentTime>0.5`、无 pageerror；延迟 ≥10s 只打 `known_issue` 不 fail。

### 3.2 实测（3 轮中位，固定「推流开始→打开页面」20s）

| 指标 | 中位 | 单轮 |
|---|---|---|
| master / 子 playlist 首个 `#EXTINF` | 2.13s | 2.13/2.13/2.13（gap 占位） |
| 真实首片可拉 | 8.17s | 8.17/8.17/8.17 |
| 页面起播 / 端到端（playingDate） | 253ms / 4.72s | 253/255/245ms；4.41/4.72/4.79s |
| ffmpeg CPU | 36.6% | 36.7/36.5/36.6 |

- 端到端方法：页面 `currentTime>0.5` 时读 hls.js 实例的 `playingDate`（当前画面对应的 `EXT-X-PROGRAM-DATE-TIME`），`Date.now() - playingDate` 即估算；无实例时回退「首片+起播」并标注 method=fallback。
- 最终验收 `checks=16 failures=0`、`LATENCY_MS 4661`；3 轮均 no pageerror、无 HTTP≥400；截图 `.dsh_tmp/u17-shots/live-hls-lowlatency.png`。

### 3.3 变异（`-g 30` 改回 `-c copy`，GOP 8.3s；还原后 md5 `3724cff4…`）

| 指标 | 重编码（GOP 1s） | `-c copy`（GOP 8.3s） |
|---|---|---|
| master 可读 / 真实首片 | 2.13s / 8.17s | 16.42s / 71.28s |
| 页面起播 / 端到端 / ffmpeg CPU | 253ms / 4.72s / 36.6% | 357ms / 20.85s / 1.5% |

### 3.4 限制与判断

- 瓶颈①：真实首片 8.17s 是 MediaMTX LL-HLS 启动行为——`hlsSegmentCount` 默认 7 且 LL-HLS 强制 ≥7 段（日志 `Low-Latency HLS requires at least 7 segments`），前 7 段为 `gap.mp4` 占位（GET 404），第 8 段（seg7）才可拉；与 GOP 无关。
- 瓶颈②：稳态 4.72s 中 hls.js 自报 `hls.latency≈2.2s`，来自 `lowLatencyMode:false + liveSyncDurationCount:2`。
- 判断：稳态可压到 <10s（4.72s，较 U16 的 18–19s 降约 4 倍）；「开播→观众首帧」仍需 8.2s，两个口径不能相加。未做：公网部署、systemd 常驻、多码率。

## 四、前端 LL 开关（U21，`b3ee9d0d`）

- 改法：`startLiveHls()` 在 `hls_url`（MediaMTX LL-HLS）时用 `{ lowLatencyMode: true, liveSyncDurationCount: 1, maxLiveSyncPlaybackRate: 1.5 }`；本地切片分支保持 `{ false, 2 }`，并写 `data-hls-latency-mode=ll|default`。
- 断言：`verify_hls_mediamtx.py` 增加 LL 配置、追赶上限、currentTime 前进、无 stalled 四项，`checks=16 → 20`。

| 指标（3 轮） | 改前（非 LL） | 改后（LL） | 变化 |
|---|---|---|---|
| `LATENCY_MS` 中位 | 4169（4195/4169/2591） | 1710（1710/3518/1559） | -59% |
| hls.js 自报 `latency` | 2.217s | 1.254s | -43% |
| `waiting` / `stalled` / currentTime 1.5s 前进 | 1 / 0 / 1.51s | 1 / 0 / 1.50–1.52s | 无退化 |

- `waiting` 只出现在起播瞬间（384–496ms），起播 253 vs 256ms 持平；LL 后单轮波动仍大（1559–3518ms）。
- 变异：LL 分支 `lowLatencyMode` 改回 false（`liveSyncDurationCount` 仍 1）→ `FAIL LL 模式生效`、`checks=20 failures=1`、延迟 3077ms；还原 → `checks=20 failures=0`。延迟数字与 LL 最差轮重叠，不能单独判红，配置断言才是硬判据。
- 限制：收益主要来自 `liveSyncDurationCount 2→1`；「开播→观众首帧」仍受 8.2s 首片约束；单轮波动大，中位可信、单轮不作结论；未测公网抖动。

## 五、前端接入（U16）与踩坑

- 房间页 `#/live/<id>?hls=1&hls_url=<master>`：hls_url 只放行 http(s)/同源路径，非法值静默回退本地切片；失败回退 MP4；`data-hls-origin=mediamtx|local` 区分徽标。回归 `verify_hls.py checks=12/0`、`e2e_flow.py` CONSOLE/PAGE/HTTP=0。
- 踩坑：① Playwright 全局 XFF 让 hls.js 跨源请求带 `x-forwarded-for` 触发 preflight（MediaMTX CORS 不含该头）→ 只对本服务同源请求注入；② `-stream_loop 2` 窗口不足 → 改 `-stream_loop -1`；③ `/tmp` 随 WSL 实例重启清空 → 复跑先重下二进制。

## 六、弱网复跑（U22，`--throttle`，脚本 `7e109170`）

- 方法：`verify_hls_mediamtx.py --throttle` 在页面导航前用 CDP `Network.emulateNetworkConditions`（offline=false、latency=100ms、download=1.5Mbps=187500B/s、upload=512kbps=64000B/s）挂到该 page；默认关闭。两组各 3 轮，固定「推流开始→打开页面」20s；弱网另看 waiting/stalled、currentTime 6s 前进量、freezes、readyState。
- 数字（同环境连续轮次，`hls_latency` 为 hls.js 自报）：

| 组 | LATENCY_MS | 起播 | hls_latency | currentTime 1.5s/6s | freezes | waiting/stalled | readyState 最低 |
|---|---|---|---|---|---|---|---|
| 正常网 | 2779/3065/3476（中位 3065） | 253/257/250ms | 1.21–1.27s | 1.48–1.51 / 6.01–6.04s | 0/0/0 | 1/0 | 4 |
| 弱网 | 4857（playingDate）；14016/14117（fallback，中位 14016） | 5837/5947/5846ms | 2.87s | 0.10–0.17 / 3.47–3.52s | 4/5/4 | 2/0 | 2 |

- 结论：**弱网下 sync=1 明显劣化、不可接受**——每轮在 10.0s 处冻结约 2.5s（5×500ms 采样不变）、6s 只前进 3.5s、起播 5.8s、hls 延迟 2.87s；未永久断流（currentTime 恢复、readyState 未 <2、stalled=0）。建议慢网下前端降级 `liveSyncDurationCount=2`（只建议，不改代码）。该轮脚本断言 `checks=23 failures=2`，失败项为弱网下 `advance_1p5s>=1.0` 与 `freezes<=1` 不达标（属预期劣化标记，非功能错误）。
- 变异：同断言关掉 `--throttle` → `LATENCY_MS 1586`、freezes=0、advance 1.5/6.03s、waiting=1，弱网观察消失。
- 口径：正常网共 5 轮 2779/3065/3476/1586/3223（中位 3065）；U21 记录 1710（1710/3518/1559）。本轮 hls.js 自报 latency 与 U21 1.254s 一致，绝对值差在 playingDate 上游段（PDT/时钟），不影响组内对比；弱网 2/3 轮 PDT 缺失用 fallback 估算，不混算中位。
