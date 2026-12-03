# 直播延迟 A/B：WHIP 入站 vs RTMP 入站（H34，2026-12-03）

- 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `6eea6658`；WSL2 12 vCPU/11 GiB。
- 环境/方法：MediaMTX 1.15.5 未改（8888 LL-HLS / 8889 WHIP / 1935 RTMP）；隔离实例 **30193** + `/var/tmp/douyin-h34`；path `live/ab-rtmp` / `live/ab-whip`；30080 未重启；`scripts/bench_live.py --ingest both --only-a`，两组同 720p@30、同 30193/workers=64、同 A 像素口径（`t_shot−t0−media_t`，底部白块编码 media mod 30s），各 8 样本×1s，checks=16 failures=0。

| 入站 | 采集→显示（中位） | hls.latency（中位） | 编码+分段 | 样本 | 结论 |
|---|---|---|---|---|---|
| RTMP 1935 | **1889 ms**（另轮 2045） | **2085 ms**（2088） | x264 720p；1.0 s seg / 0.2 s part | 8 | 无入站差异 |
| WHIP 8889 | **2050 ms**（另轮 2045） | **2082 ms**（2072） | 浏览器 H264 720p；1.9–2.0 s seg / 0.265 s part | 8 | 无入站差异 |
| Δ(RTMP−WHIP) | −161 ms（两轮 +0.3 / −161，±0.2 s 噪声） | −3 ms | — | — | **1.3 s 差异不成立** |

## EXT-X-GAP 证据（两组各 6 段，非 RTMP 独有）

采样前 `curl -s http://127.0.0.1:8888/live/ab-rtmp/video1_stream.m3u8`：
```
#EXT-X-PART-INF:PART-TARGET=0.20000 / #EXT-X-MEDIA-SEQUENCE:1
#EXT-X-GAP
#EXTINF:1.00000,
gap.mp4            ← 连续 6 段（采样后已滚出，GAP=0）
```
采样前 `curl -s http://127.0.0.1:8888/live/ab-whip/video1_stream.m3u8`：
```
#EXT-X-PART-INF:PART-TARGET=0.26500 / #EXT-X-MEDIA-SEQUENCE:1
#EXT-X-GAP
#EXTINF:1.91400,
gap.mp4            ← 连续 6 段（采样后仍 2 段，GAP=2）
```
原始：`/var/tmp/douyin-h34/runtime/playlist-{rtmp,whip}-{before,after}.m3u8`。**GAP 是 MediaMTX 两个入站流启动阶段的共同行为，不是 1.3 s 原因。**

## 结论：H8 与 H32 的 1.3 s 差异来自别处

H8 的 0.775 s 本轮未复现（当前 WHIP 2.05 s；`--hls-sync-count 1` 覆盖后仍 2.019 s）。候选：
1. **播放器起播策略**：H8 `1944af8c` 用 `liveSyncDurationCount: 1`（`app.js:3116`），当前 `app.js:3276` 为 **2** + `backBufferLength: 0`；当前 `hls.latency≈2.08 s≈2×TARGETDURATION(1 s)`。
2. **segment/part 边界**：MediaMTX 日志 55 条 `part duration changed`（0.231→0.264 s）；WHIP part/seg 比 RTMP 粗，但两组 A 相同。
3. **墙钟口径**：H8 用 `t_shot−(T_start+PTS)`，T_start 含推流启动（T1 2.567 s）；本轮 RTMP t0 由 `-progress out_time` 反推 PTS=0，WHIP 用页面 `epoch0`。

## 复跑

```bash
cd /UserData/CodexWorkSpace/Go2cpp
python3 scripts/bench_live.py --ingest both --only-a --latency-samples 8 \
  --runtime-dir /var/tmp/douyin-h34/runtime --data-dir /var/tmp/douyin-h34/data \
  --config /var/tmp/douyin-h34/runtime/config.ini --out-json /var/tmp/douyin-h34/ab-final.json
# 单组/对照：--ingest whip --only-a [--hls-sync-count 1]；GAP：curl -s http://127.0.0.1:8888/live/ab-{rtmp,whip}/video1_stream.m3u8 | grep -c EXT-X-GAP
```
