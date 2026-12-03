# 上下文进度 / 恢复入口（2026-12-03 20:4x）

> 用途：用户要求「等待这轮任务结束、记录上下文进度、取消定时任务、等待下一次恢复工作流」。
> 下次恢复时**先读本文件**，再按「恢复入口」执行。

## 一、项目与运行环境（快照）

| 项 | 值 |
|---|---|
| 真树 | `/UserData/CodexWorkSpace/Go2cpp`（WSL2；不是 `E:\CodexWorkspace\Go2Cpp` 旧副本） |
| 分支 / HEAD | `feat/isolated` / 见 `git log -1`（本文件提交时约 `82293abb` 之后） |
| 生产服务 | 30080（GMP 二进制，`/tmp/douyin-pub.ini`，`GO2CPP_DEBUG_HTTP_PORT=39115`）；2026-12-03 20:10 重启到含 sweep 优化的二进制（pid 789510 起） |
| 公网入口 | `https://8.148.80.173:30001` → SSH 隧道 → 本机 30081（TLS 代理）→ 30080 |
| TLS 代理 | `/tmp/douyin-tls/tls_proxy.py`（`/whip/`、`/whep/` → 8889；`/hls/` → 8888；其余 → 30080） |
| MediaMTX | `/tmp/mediamtx/mediamtx.yml`；RTMP 1935、HLS 8888、WebRTC 8889、**TCP ICE 127.0.0.1:30003**、`webrtcAdditionalHosts: [127.0.0.1, 8.148.80.173]` |
| 隧道 | 30001 → 30081；**30003 → 30003（TCP ICE）**；两者都用 `ssh -R 0.0.0.0:...` + `ServerAliveInterval=20` |
| 注意 | 服务器 30002 被既有 `relayd`（`/opt/jinshan/relayd`）占用、30000 有 `turnserver`——**未动他人进程** |

## 二、本轮已完成（直播性能专项）

| commit | 内容 | 关键数字 |
|---|---|---|
| `f6bc5be7` | H32 直播性能基线（`scripts/bench_live.py` 834 行 + 报告） | A 2143ms / B 214ms / C N=50 P50 2965ms + rooms P99 194–199ms / D 0.5–1.0ms / E 101 节点 |
| `905abedf` | H34 入站 A/B（`--ingest rtmp\|whip\|both`） | RTMP 1889/2045ms vs WHIP 2050/2045ms——**1.3s 差异不成立**；EXT-X-GAP 非主因 |
| `7aba4cbd` | `/api/live/rooms` sweep 无锁快路径 | 50 并发 30s：P99 **51.79ms**（原 194–199ms）、rps 1789、0 错误 |
| `7cf7ae1e` | H33 观众端 **WHEP 优先**（失败回退 HLS） | `verify_whep 18/0`、**`pair_delta=2030ms`**（WHEP 领先 HLS） |
| `eb3a52e9` | 720p 采集 + HLS 缓冲收紧 | `maxBufferLength 6s`、`liveSyncDurationCount 2`、`backBufferLength 0` |
| `3c65e7a4` | 公网 WHEP 端到端收流验证 | 201 + connected + 1280×720 + 首帧 1495ms |

## 三、进行中（H36 `5f9d3420`，等其提交）

1. 指标 5：弹幕 DOM 上限 **120 条**（超出移除、保持滚动位置）+ 切 tab 回来回归；
2. 指标 3：**100 并发观众**（隔离 30196 + `live/bench100`，记录 P50/P99 与线程数）；
3. 指标 1：**WHEP 绝对延迟**（帧号条码法，10 次中位，目标 <1s）；
4. **画质提升**（追加）：屏幕共享 **1920×1080 上限** + `setParameters` **maxBitrate 4.5Mbps** + `degradationPreference='maintain-resolution'` + 屏幕共享 `contentHint='detail'`；
   验收：HLS master `RESOLUTION`/`AVERAGE-BANDWIDTH` 提升、截图肉眼对比、变异（去 setParameters）带宽下降。

## 四、五项指标现状

| # | 指标 | 目标 | 现状 |
|---|---|---|---|
| 1 | 端到端延迟 | <2s | WHEP 领先 HLS 2.03s；绝对延迟待 H36 |
| 2 | 首帧 | <1.5s | ✅ 1495ms（WebRTC 冷启动） |
| 3 | 100 并发 P99 | <200ms | ✅ 50 并发 51.79ms；100 档待 H36 |
| 4 | 接口 P99 | <50ms | ✅ 0.6–1.0ms |
| 5 | 弹幕/可见性 | 不回归 | 101 节点 → H36 加 120 上限 |

## 五、恢复入口（下次按序执行）

1. `cd /UserData/CodexWorkSpace/Go2cpp && git log -1 --oneline && git status --short`；
2. 读本文件 + `docs/longrun/task-ledger-2026-12-01.md` 最后 100 行 + `docs/reports/live-perf-baseline-2026-12-03.md` + `docs/reports/live-latency-ab-2026-12-03.md`；
3. 检查服务：`curl -sk -o /dev/null -w '%{http_code}' https://8.148.80.173:30001/healthz`（应 200）、
   `curl -s http://127.0.0.1:30080/healthz`、`pgrep -af 'tls_proxy.py 30081'`、`pgrep -af 'ssh.*3000[13]'`、`ss -ltn | grep -E '30003|8889'`；
4. 检查 H36 是否已提交：`git log --oneline -5 | grep -i h36`（若未提交，工作区可能有 `app.js` 改动，先看 `git diff --stat`）；
5. 复跑验收：`python3 user/modules/app/douyin/scripts/verify_whep.py`（18/0）、`python3 scripts/verify_live_concurrency.py`（28/0）、
   `cd user/modules/app/douyin && python3 scripts/ui_matrix.py`（109/0）、`python3 scripts/e2e_flow.py`（0/0/0）；
6. 若继续优化：优先「画质」验收（H36 追加项）与「WHEP 绝对延迟」数字；**改 MediaMTX 配置前先查有无直播**（`grep publishing /tmp/mediamtx.log | tail -1`）。

## 六、纪律与边界（不要忘）

- 不停 30080；不 `pkill -x`；不 `git add -A`；不裸 `git commit`；不碰 `.build-p204`；
- 改 MediaMTX 配置：备份 → 精确 pid 重启 → 立即验证 HLS 200；
- GitHub 推送在 Windows 侧用 `python E:\CodexWorkspace\Go2Cpp\.dsh_tmp\push_all.py`（408/502 重试）；
- 子 agent prompt 必须含「思考过程（reasoning）与所有汇报必须使用简体中文，禁止用英文思考。」

## 七、重要发现：基座有自研 WebRTC，但 douyin 直播没用它（2026-12-03 20:4x）

用户指出「项目里复刻过 WebRTC」——核实成立：

| 模块 | 内容 |
|---|---|
| `src/media/`（`go2cpp::media`） | RTP/RTCP、SRTP/SRTCP、DTLS-SRTP（`dtls_srtp.cpp`/`dtls_transport.cpp`）、RTX/NACK、TWCC/GCC/Pacer（`gcc_controller.cpp`/`pacer.cpp`）、jitter buffer、degradation、**SFU（`sfu.hpp`）**、**SDP 信令（`signaling.cpp`）**、H.264（ffmpeg/NVENC）、X11 采集、渲染 |
| `src/p2p/` | ICE 候选对（`ice_pair.cpp`）、NAT 穿透 |
| `src/net/` | FEC（`fec_controller.hpp`）、重排直方图 |
| `src/bento/net/` | `bwe_gcc.cpp`（拥塞控制） |
| 文档/示例 | `docs/modules/webrtc-media.md`、`examples/webrtc_min`、`examples/media_e2e` |

- 文档定位（`docs/modules/webrtc-media.md` §1）：「M0 采集 + 编码 ✅、M1 端到端闭环 ✅、**与标准 WebRTC 互通 ⚠️ 部分**——仍未与浏览器互通验证，ICE 由 `p2p` 模块另供」。
- **但当前 douyin 直播链路的服务端是 MediaMTX（Go 外部进程）+ 浏览器原生 RTCPeerConnection**；`grep -rn 'go2cpp/media' user/modules/app/douyin` → **0 行**（自研 media 栈未参与）。
- 当时取舍：MediaMTX 现成 SFU + HLS mux，几分钟打通；自研栈停在单测/回环阶段。

### 「自研 WebRTC 替换 MediaMTX」缺口清单（下次可立项）

| 缺口 | 现状 | 要做的事 | 估算 |
|---|---|---|---|
| 浏览器互通 | 未验证 | 与 Chrome 真机互通（DTLS 指纹/ICE candidate/SDP 协商） | 1 周 |
| ICE 选对 | `p2p/ice_pair` 有 | 服务端 ICE 应答 + 候选收集 | 3–5 天 |
| WHIP/WHEP 信令 | `signaling.cpp` 有 SDP | 补 HTTP 端点（POST offer / GET answer） | 3–5 天 |
| SFU 转发 | `sfu.hpp` 有 | 一路推流 → N 路转发，接 douyin 直播间 | 1 周 |
| HLS 输出 | 无 | 补 fMP4 muxer，**或放弃 HLS 只走 WebRTC**（前端去掉 hls.js） | 1–2 周 / 0 |
| 多观众扩展 | 未验证 | SFU 转发压测（100 观众） | 3–5 天 |

**结论**：整体 2–4 周；方向正确（这是「整个 douyin 跑在基座上」的最后一块外部依赖），但需要用户拍板是否启动。

## 八、收尾状态（2026-12-03 20:4x，用户要求结束本轮）

- 本轮所有已交付 commit 见第二节；H36 的收尾提交见 `git log`。
- **定时任务 `schedule-5d6b6804` 已停**（`active=false`）。
- 下次恢复：按第五节「恢复入口」六步执行；优先事项按优先级：
  1. H36 未完成项（100 并发观众 / WHEP 绝对延迟若未交）；
  2. 画质验收（主播重新共享后抓 master 的 RESOLUTION/AVERAGE-BANDWIDTH）；
  3. 「自研 WebRTC 替换 MediaMTX」是否立项（需用户拍板）。

## 九、H36 结果（`dc08828c`，2026-12-03 20:5x）

| 项 | 结果 |
|---|---|
| 弹幕 DOM | 200 条后 **120**（变异红绿 14/0） |
| 100 并发观众 | 起播 **100/100**、P50/P99 **9636/10836 ms**、Threads 10→14→13（不线性）、healthz 0 失败 |
| **rooms P99（100 并发）** | **300.1ms**（> 200ms 目标，**未达标，需下轮优化**） |
| **WHEP 绝对延迟** | 中位 **223ms**（206–252），对照 HLS 2030ms |
| 画质 | master **1920x1080 / 3.46Mbps**，sender 4.5Mbps + maintain-resolution + detail |
| 未完成 | ui_matrix（后台）、verify_whep/live_concurrency/e2e 未跑、画质变异未跑 |

### 下次优先事项（按序）
1. **100 并发 rooms P99 300ms → 目标 <200ms**：候选优化 `/hls` 反代每请求新建 TCP（改 keepalive）、
   `GET /api/live/rooms` 的 SQL/序列化、观众轮询合并（2s×3 接口 → 单接口增量）；
2. 补跑 `verify_whep 18/0`、`live_concurrency 28/0`、`ui_matrix 109/0`、`e2e 0/0/0`（H36 未跑）；
3. 画质带宽变异（去 setParameters → 带宽下降）；
4. 「自研 WebRTC 替换 MediaMTX」是否立项（见第七节）。
