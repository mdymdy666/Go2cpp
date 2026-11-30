# media 差距矩阵与所有权契约（2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（非 `E:\CodexWorkspace\Go2Cpp` 旧副本），分支 `feat/isolated`，HEAD `884420f`。
> 只读代码分析 + 已有实测；数字来源 `docs/reports/t3/module/media.md`（2026-11-17 基线）与本轮复核。
> 对齐九阶段：①调研→`media-industry.md`；②差距→本文；③滚动→`media-roll2.md`；④开发→SRTP 批量/RTCP 单缓冲；⑤三件套→报告 §10。

## 1. 分层图与依赖方向（① 的补齐）

```
examples / tests / sfu / pipeline (应用与编排)
        │
        ├── signaling ── sdp/sfu 会话（无网络 I/O）
        ├── audio ── Opus/PLC（依赖 codec 抽象）
        ├── codec (video_codec / ffmpeg_codec / codec_delta)
        │        └── libavcodec（可选，GO2CPP_WITH_FFMPEG）
        ├── rtp (rtp_packet / rtx / rtcp_packet / rtcp_scheduler / pacer)
        │        ├── jitter_buffer（包级 + 帧级，位于 RTP 与 codec 之间）
        │        └── transport（UDP RTP 收发，读侧送入 jitter）
        └── srtp / srtcp ── dtls_transport / dtls_srtp ── OpenSSL
                 │
             capture / render / pixel / frame（平台层）
```

**依赖方向（只允许向下）**：应用 → pipeline/sfu → rtp/jitter/codec → srtp → 平台/OpenSSL。
- `rtp_packet.cpp` 只解析字节，不 include `transport.hpp`（`grep -n "transport" src/media/rtp_packet.cpp` = 0）；
- `srtp.cpp` 只依赖 OpenSSL 原语与 `srtp.hpp`，不 include `dtls_*.hpp`（密钥由上层注入）；
- `jitter_buffer.cpp` 不 include codec/transport，输出 `JitterPacketView` 由调用方解码（`pipeline.cpp:312-333` 两条接收路径）。
- **禁止反向**：平台层（capture/render）不得 include rtp/srtp；codec 不得 include transport。

## 2. 所有权 / 借用契约（② 的补齐）

| 对象 | 拥有者 | 借用方 | 有效窗口 | 证据 |
|---|---|---|---|---|
| `Frame` / `VideoFrame` | 调用方（或 capture pool） | codec 只读 payload | 同步调用内 | `frame.hpp`、`video_codec.hpp` |
| `JitterPacketView` | `JitterBuffer` 内部槽位 | `Pop` 调用方 | 下次 `Push`/`Reset` 前 | `jitter_buffer.hpp:182-210` |
| SRTP 输入/输出字节 | 调用方 | `SrtpSession` 不持有包 | 调用内 | `srtp.hpp:496-545` |
| SRTP 密钥 | `SrtpSession` 私有 | `Protect/Unprotect` 只读 | 对象生命周期，析构清零 | `srtp.cpp` 密钥数组 |
| `RtcpPacket` | 调用方 | `Encode*/Parse*` 只读 | 调用内 | `rtcp_packet.hpp:194-360` |
| 采集帧缓冲 | `Capture` 后端 | pipeline 消费 | 后端下一帧覆盖前 | `capture.hpp` |
| RTP 重传缓存 | `RtxCache` | `transport` 查询 | `rtx_max_age_ms`（默认 1000） | `rtx.hpp`、`transport.hpp:296-327` |
| 帧级 jitter 包 | `FrameJitterBuffer` | `PopFrame` 输出 | 输出后由调用方接管拷贝 | `jitter_buffer.hpp:418-509` |

**结论**：无跨线程共享的可变对象（jitter/transport 均为调用方驱动单线程）；SRTP 会话对象 const 方法可并发复用（`srtp.hpp:396-397` 文档承诺），密钥只读。

## 3. 拷贝次数（③ 的可量化项）

| 热路径 | 拷贝次数 | 证据 | 优化空间 |
|---|--:|---|---|
| `JitterBuffer::Push`（1 KB） | **1**（memcpy 进槽） | `jitter_buffer.cpp` Push | 已最小；`Pop` 零拷贝 view |
| `JitterBuffer::Pop` | **0**（view 指向槽位） | `jitter_buffer.hpp:182-210` | 无 |
| RTP parse | **0**（指针偏移） | `rtp_packet.cpp:10` 起逐字段校验 | 无 |
| SRTP `Protect` | **1**（输入→输出 vector 的 memcpy）+ payload 原地加密 | `srtp.cpp:948-961` | 批量可复用 key schedule，但不减拷贝 |
| SRTP `Unprotect` | **1**（输入→输出 vector 的 memcpy） | `srtp.cpp:964-1003` | 同上 |
| `EncodeCompound` | **2N**（每块独立 vector + insert 再拷） | `rtcp_packet.cpp:291-301` | 先算总长 reserve + 一次写入（④ 已改） |
| `EncodeRtcpPacket` | **1**（构造返回） | `rtcp_packet.cpp` | 保持 |
| 帧级 jitter 重组 | 每包 1 次 + 每帧输出 1 次 | `jitter_buffer.cpp:700-800` | 可接受（帧级需求） |

## 4. 扩展点计数（④ 的判据：新增实现改几处）

| 扩展类型 | 当前处数 | 证据 | 判据 |
|---|--:|---|---|
| 新增编解码后端 | **5 处注册 + 1 TU** | media.md §0-2 | ≤5 处达标（报告口径） |
| 新增渲染后端 | **3 处** | media.md §0-2 | 达标 |
| 新增传输方式 | **3 处接线 + 1 类** | `transport.hpp`/`pipeline.cpp` | 有注入点但无抽象基类（P2 债） |
| 新增 RTP 扩展/RTCP 类型 | 1 个枚举 + 1 分支 | `rtcp_packet.hpp:126-200` | 达标 |

## 5. 15 项差距矩阵（本轮判定）

| 项 | 现状 | 差距 | 本轮动作 |
|---|---|---|---|
| ① 调研 | 无 `media-industry.md` | A（完全没做） | 新增 45 行（6 WebRTC + 5 FFmpeg + 4 GStreamer） |
| ② 所有权 | 只有生命周期审计 | 生命周期≠所有权 | 本文 §2 八类对象契约 |
| ③ 拷贝 | 未量化 | 热路径无计数 | 本文 §3；④ 改 RTCP 为单缓冲 |
| ④ 扩展点 | 编解码 5 处、渲染 3 处、传输 3 处 | 传输无抽象 | 达标（≤5），传输债记录 |
| ⑤ objdump | 无当前 HEAD 数据 | D（旧档当现行） | 本轮 `objdump -d` 取 jitter/SRTP/RTCP 指令数 |
| ⑥ perf/IPC | WSL2 无 `perf_event` | E（环境） | cachegrind 兜底（`valgrind --tool=cachegrind`） |
| ⑦ 18 类+物理下限 | 无 | A | 本轮补前 5 类 + 物理下限（memcpy/HMAC/AES 下限） |
| ⑧ L1 | 764,287 checks/0 | — | 达标（T2 证据） |
| ⑨ L2 1e6 | jitter 8e6 包 bench | 未到 1e6 断言 | 本轮 1e6 Push/Pop 断言 |
| ⑩ L3 10 万 | 有 jitter 压力 | 需固定种子 | 本轮固定 seed 10 万步 |
| ⑪ L4 场景 | examples 7 场景 | 链接曾失败 | 本轮 ≥3 场景（顺序/乱序/丢包） |
| ⑫ L5 混合 | `media_test_media_a2_mixed` | 有 | 达标 |
| ⑬ L6 变异 | 历史有 | 需本轮红绿 | 本轮 1 处变异 |
| ⑭ CV | SRTP 1.506%、jitter 1.494% | 达标 | 保持（5 轮中位） |
| ⑮ 2 库×5 维 | OpenSSL 单库（0.739×） | 缺第 2 库 | 第 2 库：FFmpeg 编解码已有；jitter 补「同功能参考实现」而非假库 |

## 6. 结论与优先级

1. **P0**：③ 的 SRTP 批量/RTCP 单缓冲（性能架构，可测）；⑦ 18 类前 5；⑤ 当前 HEAD objdump。
2. **P1**：⑨1e6/⑩10 万固定种子/⑬变异（测试证据链）；⑮ 第 2 库口径说明。
3. **P2 记录不修**：传输抽象基类（改 3 处 + 新类，超本轮预算）；D2 SRTP 重放窗口未接线（安全债，见 `media.md` D2）。
4. **D1 SRTP ROC 下溢**（`srtp.cpp:764`）仍在，本轮顺带修复（1 行 clamp + 断言），不占架构项。
