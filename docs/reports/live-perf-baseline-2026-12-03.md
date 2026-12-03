# 抖音直播性能基线（H32，2026-12-03）

- 真树 `/UserData/CodexWorkSpace/Go2cpp`｜分支 `feat/isolated`｜HEAD `96c8903c`（测量时）
- 前端 `static/app.js` sha256 `f275f659…`；`?hls=1&hls_url=/hls/live/bench/index.m3u8` 强制 HLS（避开 H33 WHEP）
- 环境：WSL2 12 vCPU/11 GiB；隔离实例 **30193** + `/var/tmp/douyin-h32`（DB 副本、media 软链），推流 path **live/bench**；30080 生产未重启，healthz 全 200
- 方法：`scripts/bench_live.py`（Playwright 1.64.1 + ffmpeg 6.1.1，640x360@30 800 kbps，LL-HLS 1 s/200 ms，GOP 1 s）
- 原始证据：`/var/tmp/douyin-h32/bench-live-result.json`、`a_latency_sample.png`

## 一、五项指标（checks=321 failures=0）

| # | 指标 | 实测 | 口径 |
|---|---|---|---|
| A | 采集→显示 | **2143 ms**（8 样本 2107–2178；hls.latency 中位 2102 ms） | `t_shot−t0−media_t`，画面进度条像素解码（H8 T4 法；±0.1 s，截图复核 2.11 s） |
| B | 首帧 | **214 ms**（170/216/214） | goto→`currentTime>0 && !paused` |
| C10 | 并发 10 | **10/10**；起播 P50 1459 / P95 1481 ms；并发期 `/api/live/rooms` P99 **199 ms**；30080 healthz 0/4 失败 | 10 context 同时 goto→`currentTime>2` |
| C50 | 并发 50 | **50/50**；起播 P50 2965 / P95 3646 ms；P99 **194 ms**；healthz 0/9 失败 | 同上 |
| D | 接口 ×50 | rooms **0.5/1.0**；`live/64` 0.5/1.0；`messages` 0.5/0.9 ms（P50/P99） | 顺序 50 次 |
| E | 弹幕 100 | 发送 **100/100**；本地回显 2608 ms（首条 65）；观众 `#liveChat` **101 节点**，3 批，DOM 跨度 1996 ms | UI 连发 + MutationObserver |

## 二、复跑（单命令自动拉起隔离实例）

```bash
cd /UserData/CodexWorkSpace/Go2cpp && python3 scripts/bench_live.py
# 冒烟参数 --concurrency 10 --api-rounds 10 --chat 10 --latency-samples 3；--no-start 复用 30193
```

## 三、与 H8 对比

| 项 | H8（`1944af8c`） | 本基线（`96c8903c`） | 说明 |
|---|---|---|---|
| 采集→显示 | 0.775 s | **2.143 s** | 同为 hls.js 默认口径；H8 是浏览器 WHIP 入站 |
| 首帧 | 110 ms | 214 ms | 本轮多 4 个房间/弹幕 API |
| 并发/接口 | 未测 | 50/50 成功；rooms P99 1.0 ms 空载 | 新增 |

**A 差异主因**：RTMP 入站时 MediaMTX playlist 前补 `#EXT-X-GAP`（5 段，`MEDIA-SEQUENCE:2`），HLS timeline 比媒体 PTS 超前 ~2.7 s，hls.js 从 edge 起播后 `hls.latency` 稳定 2.10 s；WHIP 的 WebRTC 时间戳从 0 无此 gap，与 H8 的 0.775 s 自洽。→ **RTMP 观众延迟 +~1.3 s**，需 WHIP 入站 A/B 定论（本脚本只覆盖 RTMP 入站）。

## 四、并发瓶颈与 P0（只报告，未改代码）

1. **P0 轮询放大**：`static/app.js:3647-3661` 每 2 s 发 3 个请求（messages+viewers+room），N 观众=1.5N req/s；50 观众时 rooms P99 194–199 ms（空载 1.0 ms）。建议合并 tick 或 viewers 降频 10 s。
2. **P0 反代短连接**：`server/handlers.cpp:1428`「每次请求新建连接，不复用」；part 200 ms ×50 观众≈250 conn/s。建议上游 keep-alive 池。
3. **P0 GET 带写**：`GET /api/live/rooms` 先 `SweepStaleLiveSessions()`（`store/dao_social.cpp:2415` 每 ≤1 s UPDATE+全局 mutex；调用 `dao_social.cpp:2715-2718`），读接口触发写锁，是 rooms P99 尾部（并发后首轮 49–83 ms）来源。建议挪后台定时器。
4. **P2 子查询**：`ListLiveRooms` 3 个相关子查询（`dao_social.cpp:2721-2727`）随弹幕/观众增长线性变慢。

## 五、限制

- C 为同机 headless Chromium（50 context 共享 CPU），起播含客户端解码竞争，非纯后端。
- 未覆盖公网链路、WHIP 入站、100 并发（内存/时间预算）；E 的观众端受 2 s 轮询批量，跨度含轮询粒度。
