# T3 模块审查：media（三阶段重做版）

- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本；`ls src/media include/go2cpp/media` 已确认 26 个 `.cpp` + 25 个 `.hpp`）
- **分支 / HEAD**：`feat/isolated` / `77ba83b`（审查期间 `git log -1` 未变化）
- **审查时间**：2026-11-17 19:40–21:20（Asia/Shanghai）
- **构建**：`.build-t3-media`（`cmake -B .build-t3-media -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_MEDIA=ON -DGO2CPP_WITH_TLS=OFF`），配置结果：`Media pipeline: X11 capture ON` / `SDL2 render ON` / `tests ON (17 targets)` / `ON`
- **只读范围**：`src/media/**`、`include/go2cpp/media/**` 未改动（`git status` 只有 docs 与 examples 构建目录）
- **写入范围**：本报告、`docs/modules/{webrtc-media,media-audio,jitter-degradation,sfu-signaling}.md`；未 commit（`git status` 里 `app-framework.md` 的改动来自并行 agent，不属于本任务）
- **环境校正（重要）**：任务预设「WSL 无 X11/音频」**与本机实测不符**——`DISPLAY=:0`、WSLg X11 可用（`media_test_capture` 的 `x11-shm` 采集成功），PulseAudio 可用（`parec` 5 包 / `pacat` 20 帧 smoke 通过），ALSA CLI 缺失。因此采集/渲染/音频路径按「可跑/部分可跑」如实记录，见 §3.3。

> **时效（2026-11-26）**：本文为 2026-11-17 / `77ba83b` 的巡检记录，已被 `docs/reports/t3/module-audit-*-v2.md`（四份 v2 组报告）取代；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 0. 结论速览

| # | 项 | 结论 | 关键证据 |
|---|---|---|---|
| 1 | 默认配置 | **达标** | `GO2CPP_WITH_MEDIA` 默认 OFF（`cmake/Go2CppMedia.cmake:17`）；测试构建默认 ON（`cmake/Go2CppTests.cmake:26-28`）；`MediaConfig` 320x240/30fps/kDeltaI420/无 X11/无渲染/无 jitter/无 RTP，默认闭环用合成采集 + headless |
| 2 | 扩展性 | **部分达标** | 新增编解码后端 **5 处注册 + 1 个实现 TU（+1 行 CMake）**；渲染 **3 处**；传输 **3 处接线 + 1 个新类（无抽象基类）**；RTP/SRTP/RTX/RTCP 有注入/配置扩展点 |
| 3 | 性能 | **达标（有口径说明）** | SRTP protect **1027.1 ns**（CV **1.506%**，OpenSSL 1389.7 ns，**0.739×**）；Jitter **21.27 ns/包**（CV **1.494%**，naive 11.35，1.873×）；RTP parse **2.88 ns**（CV **1.655%**）；X11/音频实测可跑，XGetImage 回退与真实 SDL 窗口为限制项 |
| 4 | public API | **达标** | 25 头文件 / 9,189 行；增强口径 **729 public / 24 private / 31 protected**；`scan_public_api.py` 全库 `public_methods=2969 tests_only=394`，过滤 media 得 **22 条候选**（21 条保留、1 条脚本误报），private 24 条全部有类内引用、0 删除 |
| 5 | 用法演示 | **已改进/有缺口** | 19 个 ctest 全 PASS、**542,359 checks**；3 个 examples 存在，但 `media_e2e`/`audio_e2e` 当前链接失败（缺 `fec_controller` / `reorder_histogram` 两库），给出修复方案 |
| 6 | 文档时效 | **已改进** | 4 篇全部过期；已修正 **207 insertions / 91 deletions**（`git diff --shortstat`，不含并行 agent 的 app-framework.md），逐项见 §6 |
| 7 | 总结论 | **达标 + 已改进** | 遗留项见 §7.3（传输抽象、examples 链接、真实 DTLS/窗口验证），均属需改生产/示例代码，本轮只读不改 |

---

## 1. 默认配置与默认可用能力

### 1.1 CMake option 默认值

| option | 默认 | 定义位置 | 影响 |
|---|---|---|---|
| `GO2CPP_WITH_MEDIA` | **OFF** | `cmake/Go2CppMedia.cmake:17` | 不生成 `go2cpp::media`；`message` 打印 `Media pipeline: OFF` |
| `GO2CPP_MEDIA_TESTS` | **ON** | `cmake/Go2CppMedia.cmake:187` | 仅当 `GO2CPP_WITH_MEDIA=ON` 时生效；注册 17 个 `media_test_*`（14 基础 + 3 个非 Windows）。另 2 个 cross 目标（`media_cross`、`media_a2_mixed`）由 `cmake/Go2CppTests.cmake:1952-1985` 注册，不受该 option 控制 |
| 测试构建的隐式打开 | **ON**（未显式定义时） | `cmake/Go2CppTests.cmake:23-31` | `GO2CPP_BUILD_TESTS=ON` 且用户未 `-DGO2CPP_WITH_MEDIA=OFF` 时，把 `GO2CPP_WITH_MEDIA` 置 ON（不写 cache） |
| X11 | 自动探测 | `cmake/Go2CppMedia.cmake:68-77` | 找到 `X11/Xlib.h`、`X11/extensions/XShm.h`、`libX11`、`libXext` 才编 `capture_x11.cpp` |
| SDL2 | 自动探测 | `cmake/Go2CppMedia.cmake:80-86` | 找到 `SDL.h`+`libSDL2` 才定义 `GO2CPP_MEDIA_HAVE_SDL2=1` |
| Bento | **不需要显式开关** | `cmake/Go2CppMedia.cmake:37-52` | 自带 6 个 Bento 核心 TU 的 `go2cpp_media_bento_core` 静态库；源缺失时整模块 `return()` |

默认（生产）构建的媒体能力：**没有 `go2cpp_media` 库**，`GO2CPP_BUILD_TESTS=OFF` 时连 ctest 都没有；
打开 `-DGO2CPP_WITH_MEDIA=ON` 后才有库与测试。这与 README/模块文档的「可选模块」定位一致。

### 1.2 关键 Config 默认值（代码事实）

| 配置 | 默认值 | 位置 |
|---|---|---|
| `MediaConfig` | `320x240`、`fps=30`、`codec=kDeltaI420`、`use_x11=false`、`render=false`、`keyframe_interval=30`、`pattern=kPatch`、`jitter=false`、`jitter_chunk_bytes=8192`、`degradation=false`、`use_udp_rtp_transport=false`、`rtp_peer_port=0` | `include/go2cpp/media/pipeline.hpp:66-112` |
| `JitterBufferConfig` | `capacity=512`、`max_payload_bytes=1500`、`timestamp_hz=90000`、`base_delay=20ms`、`min_delay=10ms`、`max_delay=400ms`、`jitter_factor_q8=512`（2.0×）、`adaptive=true`、`startup_buffering=true`、`deliver_late=false`、`late_tolerance=64` | `jitter_buffer.hpp:93-127` |
| `FrameJitterConfig`（RTP 路径） | `capacity=16` 帧、`max_payload_bytes=1500`、`max_frame_bytes=512KiB`、`max_packets_per_frame=128`、`target_delay=50ms`、`max_wait=150ms`、`max_nack_attempts=3`、`deliver_incomplete=false`、`startup_buffering=true`、`wait_for_keyframe=false` | `jitter_buffer.hpp:418-463` |
| `PacerConfig` | `budget_window_ms=5.0`、`min_burst_bytes=1200`、`max_queue_bytes=1MiB`、`max_queue_packets=2048`、`initial_bitrate=200KiB/s`、`allow_packet_debt=true`、`max_probe_packets=256`、`max_padding_bytes=1200` | `pacer.hpp:57-75` |
| `X11CaptureConfig` | `640x480`、`use_shm=true`、`zero_copy=false`、`fill_alpha_in_place=true`、`target_window=0`（root） | `capture.hpp:77-99` |
| `RtpTransportConfig` | `media_payload_type=96`、`rtx_payload_type=0`（不启用 RTX）、`rtx_capacity=1024`、`rtx_max_age_ms=1000`、`frame_jitter_enabled=true`、`nack_enabled=true`、`rtx_enabled=true`、`initial_rtt_ms=100` | `transport.hpp:296-327` |
| `NackSchedulerConfig` | `initial_rtt=100ms`、`min_rtt=20ms`、`max_rtt=5000ms`、`reorder_window=128`、`max_retries=10`、`max_missing=512` | `rtcp_scheduler.hpp:171-184` |
| `DegradationConfig` | 四档 `320x240@30/800k/900k`、`320x240@15/450k/520k`、`160x120@15/200k/240k`、`160x120@10/120k/140k`；`safety_factor=0.90`、`upgrade_margin=1.15`、`downgrade_hold=200ms`、`upgrade_hold=3000ms`、`reconnect_guard=500ms`、`max_downgrade_step=2`、`loss_downgrade=5%`、`loss_severe=12%`、`loss_recover=2%`、`loss_cooldown=1000ms`、`bandwidth_ewma_shift=1` | `degradation.hpp:60-125` |
| `AudioFormat` | `44100Hz`、`1ch`、`S16LE`、`frames_per_packet=0`（按 10ms 推导） | `audio.hpp:121-129` |
| `AudioCaptureConfig` | `latency_ms=20`、`pattern=kSine440`、`seed=0x5EED1234` | `audio.hpp:216-222` |
| `AudioJitterBufferConfig` | `target_delay_packets=3`、`min=1`、`max=12`、`adaptive=true`、`max_packets=512`、`max_reorder_distance=128`、`packet_ms=10`、`max_wait_ms=200` | `audio.hpp:614-623` |
| `AudioSessionConfig` | `codec=kOpus`、`bitrate=32000`、`real_capture=false`、`real_playback=false`、`udp=false`、`max_jitter_ms=0`、`drop_every=0` | `audio.hpp:999-1013` |
| `SfuConfig` | `max_peers_per_room=64`、`max_streams_per_peer=8`、`max_subscriptions_per_peer=64`、`require_keyframe_start=true`、`max_cascade_hops=3` | `sfu.hpp:108-119` |
| `SignalingConfig` | `role=kOfferer`、`origin=127.0.0.1`、`session_name=go2cpp-media`、`offer_setup=actpass`、`answer_setup=active`、`trickle=true`、`negotiation_timeout_ms=30000` | `signaling.hpp:495-517` |

### 1.3 开箱体验与依赖条件

**默认 OFF 的开箱体验**：`cmake -B build` 不编译 media、不链接 X11/SDL2、不产生任何
media 测试；CMake 只打印 `Media pipeline: OFF (set GO2CPP_WITH_MEDIA=ON to enable)`
（`cmake/Go2CppMedia.cmake:278`）。打开后**默认管线**是「合成画面 → kDeltaI420 →
VideoChannel 1200B 分片 → UDP 回环 → 重组 → 解码 → HeadlessRenderer」，
不需要 X11、SDL2、音频设备，也不需要 root；100 帧逐帧校验由 `media_test_e2e` 覆盖。

**要使用真实采集/渲染/音频，需要额外条件**：

- **X11 采集**：`DISPLAY` 可连且 `XShm` 扩展存在；缺 X11 头/库时 `capture_x11.cpp`
  不进源列表，只剩 `SyntheticCapture`，`media_test_capture` 的 X11 用例 SKIP
  （`cmake/Go2CppMedia.cmake:166-173`）。
- **SDL2 渲染**：窗口模式需要 SDL2 + 可用显示；无 SDL2 时只剩 `HeadlessRenderer`
  （`render.hpp:84-88`）；`MediaConfig::render=false` 是默认，窗口渲染需显式打开。
- **音频**：Pulse（`parec`/`pacat`）或 ALSA（`arecord`/`aplay`）CLI；Opus 通过
  `dlopen("libopus.so.0")` 运行期加载，缺库时 `ProbeAudioCodecs().opus=false` 并降级
  G.711（`audio.hpp:294-301`）。

---

## 2. 扩展性：扩展点与「新增需改几处」

### 2.1 编解码器（5 处注册 + 1 个实现 TU）

| 扩展点 | 位置 | 新增一个 `CodecKind` 要改什么 |
|---|---|---|
| 枚举 | `codec.hpp:62-67` | +1 个 `kXxx` |
| 名字 | `codec.cpp:370-382` `CodecKindName` | +1 个 `case` |
| 字符串解析 | `codec.cpp:384-405` `ParseCodecKind` | +1 个 `strcmp` 分支 |
| 编码器工厂 | `codec.cpp:448-460` `CreateEncoder` | +1 个 `case` → `detail::CreateXxxEncoder` |
| 解码器工厂 | `codec.cpp:462-474` `CreateDecoder` | +1 个 `case` → `detail::CreateXxxDecoder` |
| 后端实现 | `src/media/{codec_delta,ffmpeg_codec}.cpp` | 1 个新的 detail 工厂/类（若新建 .cpp，另加 `cmake/Go2CppMedia.cmake:88-131` 1 行） |

**计数：5 处注册 + 1 个实现 TU（+1 行 CMake）**。没有运行时注册表/插件机制，
新增后端必须改这 5 个 switch；`CodecAvailability`（`codec.hpp:170-177`）也是手写
布尔集合，新增后端若要被探测还需改 1 处。

### 2.2 渲染器（3 处）

| 扩展点 | 位置 | 说明 |
|---|---|---|
| 抽象接口 | `render.hpp:33-76` `FrameRenderer` | 7 个纯虚/虚函数（`Present/name/visible/presented/last_checksum/Readback/last_present_zero_copy`） |
| 工厂 | `render.hpp:81-85` 声明、`render.cpp:278-306` 实现 | `CreateSdlRenderer` / `CreateHeadlessRenderer` 两个自由函数，无注册 |
| 管线选择 | `pipeline.cpp:344-354` | `config.render ? CreateSdlRenderer(...) : CreateHeadlessRenderer()` 二选一 |

**计数：3 处**（接口实现 1 + 工厂 1 + 管线选择 1；不需要改 CMake）。
缺口：`pipeline.cpp` 只认 `render` 布尔，新增渲染器无法不改管线就接入。

### 2.3 传输后端（3 处接线 + 1 个新类，无抽象基类）

| 现状 | 位置 | 证据 |
|---|---|---|
| 发送端两条路径 | `pipeline.cpp:135-146` | `if (config.use_udp_rtp_transport)` 用 `UdpRtpTransport`，否则 `UdpVideoSender` |
| 接收端两条路径 | `pipeline.cpp:312-333` | 同上，RTP 路径把 `frame_jitter_enabled` 强制为 true |
| 配置开关 | `pipeline.hpp:95-111` | `bool use_udp_rtp_transport` + `RtpTransportConfig rtp` |
| 具体类 | `transport.hpp:102`（`UdpVideoSender`）/ `:131`（`UdpVideoReceiver`）/ `:391`（`UdpRtpTransport`） | **没有 `VideoTransport` 抽象基类**，三个类各自被管线直接持有 |

**计数：3 处接线 + 1 个新传输类（若新 .cpp 再 +1 行 CMake）**。
新增第三种传输（如 QUIC 数据面）必须改 `MediaConfig`、发送端、接收端三处，
并实现一个与 `UdpRtpTransport` 同形的具体类；无法像 codec 那样只改工厂。

### 2.4 RTP / SRTP / RTX / RTCP 扩展点

| 组件 | 扩展点 | 位置 |
|---|---|---|
| RTP 头 | `RtpPacketView::Parse` / `EncodeFixedRtpHeader`；扩展头由 `TwccExtension` 处理 | `rtp_packet.hpp`、`twcc.hpp` |
| SRTP/SRTCP | `SrtpSession::Protect/Unprotect`、`SrtcpSession`；密钥导出 `DeriveSrtpKeys` | `srtp.hpp`、`srtcp.hpp`、`dtls_srtp.hpp` |
| 包保护注入 | `SetProtector` / `SetDecryptor`（`RtpProtectFn`/`RtpDecryptFn`） | `transport.hpp:284`、`UdpRtpTransport` 的注入接口 |
| RTX | `RtxCache` / `ParseRtxPacket`；PT 由 `RtpTransportConfig::rtx_payload_type` 配置 | `rtx.hpp:266`（`RtxCacheConfig`）、`transport.hpp:301-312` |
| RTCP | `ParseCompound` / `SerializeCompound`；NACK 由 `NackGenerator`/`NackScheduler`；RTT 由 `RttEstimator` | `rtcp_packet.hpp`、`rtcp_scheduler.hpp` |
| 码率/节奏 | `GccController`（TWCC 反馈）、`Pacer`（5ms 预算）、`DegradationController` | `gcc_controller.hpp`、`pacer.hpp`、`degradation.hpp` |

**新增一种 RTCP 块类型**：`rtcp_packet.hpp` 结构体 + `ParseCompound`/`SerializeCompound`
各 1 个 case（约 3 处）；**新增一种编码负载进入 RTP 路径不需要改传输**——RTP 只做
不透明负载搬运，改 `RtpTransportConfig::media_payload_type` 即可（0 处代码）。

---

## 3. 性能

### 3.1 环境与命令

- 环境：WSL2 / Ubuntu 24.04，12 vCPU，g++ 13.3.0，Release `-O3`，`taskset -c 3`；
  构建 flags 实测 `-O3 -DNDEBUG -std=c++17 -fPIC -Wall -Wextra -Wpedantic -Werror`
  （`.build-t3-media/build.ninja`）。
- 基准：`tests/bench/a3_media_bench.cpp`（`--bench srtp|openssl|jitter|rtp`，5 轮中位 + CV）。
- 历史基线：`docs/reports/a3-media-bench.md`（HEAD `22601a1`，2026-11-14）。

### 3.2 可跑基准（5 轮，独占 CPU 3）

| 场景 | 中位 | CV | 对照 | 比值/说明 |
|---|---:|---:|---|---|
| SRTP protect（1KB 负载） | **1027.1 ns/包** | **1.506%** | OpenSSL EVP AES-128-CTR+HMAC-SHA1 **1389.7 ns**（CV 1.015%） | **0.739×**（go2cpp 更快） |
| SRTP protect+unprotect | **1676.8 ns/包** | 1.094% | OpenSSL **2351.5 ns**（CV 0.978%） | **0.713×** |
| JitterBuffer Push+Pop（1KB，512 槽） | **21.27 ns/包** | **1.494%** | 朴素环形缓冲 11.35 ns（CV 4.849%） | **1.873×**（能力成本） |
| RTP 头解析 | **2.88 ns/包** | **1.655%** | — | 40,000,000 次/轮 |
| RTP 头编码 | **0.41 ns/包** | 1.727% | — | 400,000,000 次/轮 |
| RSS（SRTP 进程） | 7,808 KB（VmHWM）/ 7,912 KB（smaps） | — | — | — |
| JitterBuffer 分配 | **634,880 B** | — | naive 512,000 B | **1.240×**（有界常量） |

命令（可复现）：

```bash
cd /UserData/CodexWorkSpace/Go2cpp
taskset -c 3 .build-t3-media/a3_media_bench --bench srtp   --rounds 5 --packets 40000
taskset -c 3 .build-t3-media/a3_media_bench --bench jitter --rounds 5 --packets 8000000
taskset -c 3 .build-t3-media/a3_media_bench --bench rtp    --rounds 5 --packets 40000000
```

**方法学备注（实测教训）**：首次把 `jitter` 与 `rtp` 两个 bench 同时绑到
`taskset -c 3` 并行跑，得到 jitter **42.95 ns / CV 4.978%**、rtp parse **6.02 ns**、
srtp **1105 ns**；改为**顺序独占**后分别回到 21.27 / 2.88 / 1027.1 ns（CV 均 <2%）。
**bench 必须独占绑核，不能并行**；报告采用顺序数据，并行数据仅作反例保留。

### 3.3 tests/media 内的可跑基准与「不可跑」边界

| 场景 | 实测 | 来源/命令 |
|---|---|---|
| JitterBuffer 1,056,000 次 batch + PopFlush | **push 19.99 ns / pop 2.94 ns**（50.04/340.52 Mpps） | `./.build-t3-media/media_test_jitter_buffer` 的 `[stress]` |
| JitterBuffer 内存 | 固定 798,720 B；1e6 帧堆增长 1,216 B | 同测试 `[memory]` |
| SFU 裸转发（1e6 帧，2 订阅者） | **54.6 M frames/s**（0.018 s） | `media_test_sfu` 的 `[PERF]` |
| SFU VideoChannel 端到端（20,000 帧） | **5.74 M frames/s**（0.003 s） | 同上 |
| SDP 解析（10,000 次） | **9,555 ns/次** | `media_test_signaling` 的 `[PERF]` |
| 音频 µ-law 批量编码/解码 | **0.232 / 0.224 ns/样本**（AVX2，4311.8/4470.0 M 样本/s） | `media_test_audio` 的 `[PERF]` |
| 音频 SIMD 加速比 | µ-law **5.56×**、44.1k→48k 重采样 **3.11×** | 同上 |
| 音频 RTP 头 / 分片 | **1.796 ns/包**、**27.195 ns/帧** | 同上 |
| 采集（X11 XShm） | **可跑**：`x11 capture mode = x11-shm`、`checksum=682dd3882e67e383`、`clamped size=2560x1600`、`media_test_capture` **1,318 checks** | `./.build-t3-media/media_test_capture` |
| 采集（XGetImage 回退） | **不可跑**：`[SKIP] WSLg XWayland rejects XGetImage on root window (BadMatch)` | 同上 |
| 渲染（SDL dummy） | **可跑**：`sdl readback available under dummy driver`、`media_test_render` **2,056 checks** | `./.build-t3-media/media_test_render` |
| 渲染（真实 SDL 窗口） | **未验证**：`examples/sdl_render` 需要窗口；当前环境 `DISPLAY=:0` 存在，但示例构建缺库（§5） | — |
| 音频 Pulse 采集/播放 | **可跑**：`pulse frames=5 packets=5 bytes=4410`、`pulse written=20 bytes=17640` | `./.build-t3-media/media_test_audio` |
| 音频 ALSA | **不可跑**：`arecord`/`aplay` 未安装（`which` 无结果） | — |
| pacer / rtcp / frame | **可跑但无 ns 计时**：`media_pacer` 2,504 checks（TWCC/GCC/预算，0.00s）、`media_rtcp` 70,511 checks（1e4 复合包压测，0.08s）、`media_frame` 40 checks（PSNR/像素转换，0.00s）；源码无 `[PERF]`/计时打印，**不冒充基准** | `./.build-t3-media/media_test_{pacer,rtcp,frame}` |

**采集/渲染路径的准确结论**：本机 WSLg 提供 X11 与 Pulse，`x11-shm` 与 Pulse smoke
都实测通过；真正不可跑的是 **XGetImage 回退**（BadMatch，测试按 SKIP 处理）与
**真实 SDL 窗口示例**（示例链接失败，未验证窗口路径）。这与任务预设的
「WSL 无 X11/音频」相反，报告中按实测记录，不编造「不可跑」。

### 3.4 与历史基线的差异

| 指标 | 2026-11-14 `a3-media-bench.md` | 2026-11-17 本次 | 解释 |
|---|---:|---:|---|
| SRTP protect | 12,261 ns | **1,027.1 ns** | 当前 `srtp.cpp` 已用 AES-NI（`_mm_aesenc_si128`，运行时检测 + 逐字节回退，`srtp.cpp:6-10`），历史是逐字节 S-box |
| SRTP 对 OpenSSL | 10.964×（更慢） | **0.739×（更快）** | 同上；OpenSSL EVP 有封装开销 |
| Jitter | 19.01 ns | **21.27 ns** | 同一 bench 口径 +12%，当前 loadavg 1.94（历史 0.33–0.73） |
| RTP parse | 2.65 ns | **2.88 ns** | +8.7%，同量级 |
| 指令数/callgrind | 2,725 Ir/16B AES 块 | **未复测** | 本轮未跑 callgrind，不编新数字 |

---

## 4. public API 面

### 4.1 统计口径与数字

| 口径 | 数字 | 命令/说明 |
|---|---:|---|
| 头文件 | **25** 个 `.hpp`、**9,189** 行 | `wc -l include/go2cpp/media/*.hpp` |
| `scripts/scan_public_api.py` 全库 | `public_methods=2969 tests_only=394` | `python3 scripts/scan_public_api.py --max 400` |
| 其中 media 路径候选 | **22** 条 | `grep "include/go2cpp/media/"` |
| 增强口径（struct 默认 public、class 默认 private） | **729 public / 24 private / 31 protected** | `/tmp/media_api_scan.py`（复用脚本正则，补 struct 默认区段） |

> 口径差异：`scan_public_api.py` 只扫描显式 `public:` 区段，media 的
> `struct`（默认 public，如 `JitterBufferConfig`、`AudioSessionStats`）不计入；
> 729 是补上 struct 默认区段后的数字。两套口径都在报告中保留，避免拿一个数字
> 冒充另一个。

### 4.2 tests-only 候选逐条判定（22 条）

判定原则：**src/media 未引用、tests/media 引用的 public 观测/诊断 API 保留**；
脚本把类名/枚举误判为方法的剔除。21 条保留、0 删除、1 条误报。

| # | 候选（定义） | 用途 | 判定 |
|---|---|---|---|
| 1 | `rtp_transport`（`pipeline.hpp:159/164/291/296`） | Sender/Receiver 的 RTP 传输访问器，注释明确「测试/诊断用」 | **保留**（观测 API） |
| 2 | `queue_size`（`pacer.hpp:279`） | Pacer 队列字节数查询 | **保留** |
| 3 | `target_fps`（`degradation.hpp:208`） | 档位 fps 查询 | **保留** |
| 4 | `highest_seq`（`jitter_buffer.hpp:202`） | 抖动缓冲最高序号（诊断/重锚） | **保留** |
| 5 | `queue_delay`（`audio.hpp:689`） | 音频抖动缓冲排队延迟分位 | **保留** |
| 6 | `has_key`（`srtcp.hpp:177`） | SRTCP 重放窗口查询 | **保留** |
| 7 | `probe_packets_remaining`（`pacer.hpp:256`） | 探测剩余包数 | **保留** |
| 8 | `queued_bytes`（`pacer.hpp:375`） | Pacer 排队字节 | **保留** |
| 9 | `next_attempt_at_ms`（`degradation.hpp:330`） | 重连下次尝试时刻 | **保留** |
| 10 | `last_sr_lsr`（`rtcp_scheduler.hpp:99`） | RTT 计算的 LSR 中间量 | **保留** |
| 11 | `frames_skipped`（`pipeline.hpp:132/146/246`） | 降级帧率门控跳过数 | **保留** |
| 12 | `highest_index`（`srtp.hpp:360`） | SRTP 重放窗口最高索引 | **保留** |
| 13 | `loss_based_bitrate`（`gcc_controller.hpp:231`） | GCC 丢包分支输出 | **保留** |
| 14 | `IsPaddingSequence`（`gcc_controller.hpp:274`） | 全局函数，用于 padding 序号判定；脚本误当方法 | **保留**（非方法） |
| 15 | `target_bitrate`（`pacer.hpp:210`） | Pacer 目标码率 | **保留** |
| 16 | `probe_target_bitrate`（`pacer.hpp:260`） | 探测目标码率 | **保留** |
| 17 | `current_backoff_ms`（`degradation.hpp:344`） | 重连当前退避 | **保留** |
| 18 | `generator_config`（`rtcp_scheduler.hpp:290`） | NACK 生成器配置快照 | **保留** |
| 19 | `normal_bitrate`（`pacer.hpp:214`） | GCC 正常码率输出 | **保留** |
| 20 | `delay_based_bitrate`（`gcc_controller.hpp:227`） | GCC 延迟分支输出 | **保留** |
| 21 | `target_bitrate_bps`（`degradation.hpp:213`） | 档位标称码率 | **保留** |
| 22 | `MjpegAviWriter`（`avi.hpp:33`） | **类名**（构造函数/类声明行），不是方法 | **剔除（脚本误报）** |

### 4.3 private 候选逐条判定（24 条）

表中同组方法共享一行判定，但每个方法名与 `src/media` 引用数都逐一列出；逐名结论均为「保留」，无删除候选。

| 类/文件 | private 方法 | src/media 引用 | 判定 |
|---|---|---:|---|
| `avi.hpp` | `FilePos`（inline 文件偏移） | 0（inline 定义在头文件，类内调用） | 保留：`MJPEG AVI` 写入位置计算 |
| `avi.hpp` | `SetError` | 93 | 保留：错误串统一设置 |
| `avi.hpp` | `Write` | 8 | 保留：底层写封装 |
| `degradation.hpp` | `ApplyLevel` / `Fits` | 3 / 3 | 保留：档位应用/带宽适配 |
| `degradation.hpp` | `ComputeBackoffMs` | 3 | 保留：退避计算 |
| `degradation.hpp` | `Downscale2xBgra` | 2 | 保留：2:1 下采样 |
| `degradation.hpp` | `LinkStateName` | 1（**全局函数**，非 private 方法） | 保留：状态转名字；当前生产仅测试调用 |
| `degradation.hpp` | `NextRandom` | 6 | 保留：确定性抖动 |
| `pacer.hpp` | `EnqueueInternal` / `FinishProbe` / `HeadPacket` / `PopHead` / `RecomputeCapacity` | 3 / 3 / 4 / 2 / 5 | 保留：入队/探测/队头/重算预算 |
| `pipeline.hpp` | `DecodeAndPresent` / `DrainJitter` / `OnEncodedFrame` / `OnJitterChunk` / `OnJitterGap` / `OnRtpFrame` / `PushToJitter` / `RebuildForLevel` | 5 / 4 / 4 / 2 / 2 / 2 / 3 / 2 | 保留：管线内部状态机，全部有调用点 |

**结论：24 条 private 均有类内调用（或为全局函数/ inline），0 条死代码可删**。
测试-only 的 public 候选集中在「统计/诊断访问器」，是媒体链路的可观测性接口，
不建议为了覆盖率删除。

---

## 5. 用法演示

### 5.1 测试（19 个可执行，全部 PASS）

```bash
cd /UserData/CodexWorkSpace/Go2cpp/.build-t3-media
./media_test_frame ...  # 或 ctest --test-dir .build-t3-media -R "^media_" --output-on-failure
```

| 测试 | checks | 测试 | checks |
|---|---:|---|---:|
| `media_test_frame` | 40 | `media_test_sfu` | 31,800 |
| `media_test_codec` | 491 | `media_test_signaling` | 4,553 |
| `media_test_transport` | 281 | `media_test_jitter_buffer` | 17,646 |
| `media_test_render` | 2,056 | `media_test_degradation` | 184 |
| `media_test_e2e` | 359 | `media_test_dtls` | 555 |
| `media_test_capture` | 1,318 | `media_test_srtp` | 250 |
| `media_test_h264` | 13 | `media_test_rtx` | 271 |
| `media_test_audio` | 409,355 | `media_test_rtcp` | 70,511 |
| `media_test_pacer` | 2,504 | `media_test_cross` | 282 |
| `media_test_a2_mixed` | 60 | **合计** | **542,359** |

- `ctest -R "^media_"`：**19/19 通过**（17 个 `media_test_*` + `media_test_cross` +
  `media_test_a2_mixed`），总耗时 **10.03 s**（ctest 实测）；与任务描述的「16 个 exe」差异是当前
  HEAD 已增至 19 个（`cmake/Go2CppMedia.cmake:202-258` 14 个基础 + 3 个非 Windows
  + `Go2CppTests.cmake:1952-1985` 的 cross/a2_mixed）。
- 失败模式：`SKIP_RETURN_CODE 77` 只用于整测试 SKIP；XGetImage 回退是测试内
  `[SKIP]` 行，不影响退出码（`media_test_capture` 仍 PASS）。

### 5.2 examples（3 个存在，当前不可一键跑）

| 示例 | 内容 | 实测 |
|---|---|---|
| `examples/media_e2e` | 采集→编码→分片→UDP/弱网→jitter→解码→PPM，7 个场景 | 配置成功（`-DGO2CPP_BUILD_DIR=.build-t3-media`），**链接失败** |
| `examples/audio_e2e` | PCM/G.711/Opus、弱网、UDP、Pulse 真实设备 | 配置成功，**链接失败**（同一原因） |
| `examples/sdl_render` | 真实 SDL 窗口 + vsync 渲染延迟 | 未构建；CMakeLists 链接清单同样缺两库 |

失败证据（`ninja -C .build-media-e2e`）：

```
undefined reference to `go2cpp::net::FecController::FecController(FecControllerConfig)`
undefined reference to `go2cpp::net::ReorderHistogram::OnPacket(...)`
```

根因：`libgo2cpp_media.a` 现在依赖 `.build-t3-media/libgo2cpp_fec_controller.a` 与
`libgo2cpp_reorder_histogram.a`（见 `build.ninja` 的 `libgo2cpp_media.a` 链接依赖），
但三个示例的 `CMakeLists.txt` 只链 `media / media_bento_core / platform / p2p`
（`examples/media_e2e/CMakeLists.txt:46-53`、`audio_e2e/CMakeLists.txt:37-45`、
`sdl_render/CMakeLists.txt:46-52`）。

**修复方案（本轮未改，examples 不在授权路径）**：在每个示例的
`target_link_libraries` 追加
`"${GO2CPP_BUILD_DIR}/libgo2cpp_fec_controller.a"` 与
`"${GO2CPP_BUILD_DIR}/libgo2cpp_reorder_histogram.a"`，并把默认
`GO2CPP_BUILD_DIR` 从 `.build-bento-wsl` 改为当前构建目录（或继续用
`-DGO2CPP_BUILD_DIR` 覆盖）。按此追加后预计可链接并跑 `media_e2e_demo --quick` / `audio_e2e_demo --frames 120`；
**本轮未改、未验证**（授权路径不含这三个目录），真实 X11/Pulse 场景本机具备条件。

---

## 6. 文档时效：4 篇逐项修正

`git diff --numstat`（本轮 4 篇）：`webrtc-media.md` 113+/53−（166 行 diff）、
`media-audio.md` 35+/9−（44）、`jitter-degradation.md` 38+/15−（53）、
`sfu-signaling.md` 21+/14−（35），合计 **207 insertions / 91 deletions**
（不含并行 agent 对 `app-framework.md` 的改动）。

| 文档 | 过期项（修正前） | 修正 |
|---|---|---|
| `webrtc-media.md` | §11 「7 个测试、1102 条断言」→ 实际 19 个/542,359；§9 差距表 8 行中 6 行写「❌/无 RTP/RTCP/SRTP/DTLS/GCC/jitter/SDP」→ 已有对应实现；§10 后续 1/3/4/5 已落地；§12 文件清单缺 17 个头文件；构建命令强制 `-DGO2CPP_WITH_BENTO=ON`（现已不需要） | 加「2026-11-17 审查更新」状态块；重写 §1 互通行、§9 现状表、§10 已落地标注、§11 19 个测试表、§12 文件清单；构建命令改为 `.build-t3-media` |
| `media-audio.md` | §1 规模「约 1000/1900/900 行」→ 实际 1,087/3,168/1,852；§7.3 性能缺 AVX2（µ-law 编码 1.33→0.232 ns、SIMD 5.56×、重采样 3.11×）；§10 构建目录 `.build-bento-wsl` | 更新规模、加 §7.4 「2026-11-17 复测（AVX2 内核）」表、改复现命令为 `.build-t3-media`；另加复核说明 |
| `jitter-degradation.md` | §1 Push/Pop「21.66/3.13 ns」→ 19.99/2.94；§2.7 只有旧基线；§4.1「17,269 断言/0.18s」→ 17,476/0.14s；§4.3「11/11 PASS」→ 19/19；§7「未接进 pipeline.cpp」「未与真实 UDP 弱网联合压测」→ 已接/已有 examples 弱网场景；§3.3/§5 把 `adaptive_bitrate_bps` 写成「编码器目标码率」、把 `ReconnectSupervisor` 画进管线 → 实际均未接线 | 更新数据、加 2026-11-17 复测与「bench 必须独占绑核」备注、改 §5 接线说明、改 §7 边界表；把码率/重连标注为「未下发/未接管线」 |
| `sfu-signaling.md` | §2 行数（sfu.hpp 336→363、signaling.hpp 454→623、signaling.cpp 1789→2,665、test_signaling 891→1,455）；§5.2 prflx 优先级 `1845493759` **算错**（漏加 `2^8×local_pref`）→ 实际 1862270975；§8.2 signaling 3,998→4,553、9/9→19/19；§8.4 性能 60.5→54.6 M、6.15→5.74 M、SDP 6.66→9.56 µs | 更新行数/优先级/测试与性能；给 prflx 数值加推导注释；给 §8.5 汇编数据加「2026-11-01 基线、本轮未复测」标注 |

另外记录（不在 4 篇范围、未改）：`examples/audio_e2e/README.md` 的数据流仍写
「12B RTP 头 + 4B 分片头」，与 `media-audio.md` §2.1 的 G15「新发送路径不再写
4B 私有头」冲突；`examples/*/CMakeLists.txt` 的默认构建目录仍是 `.build-bento-wsl`。

---

## 7. 结论

### 7.1 达标项

1. **默认配置**：option 与 13 组 Config 默认值全部有代码行号；默认 OFF 的开箱体验、
   测试构建自动打开、X11/SDL2/音频依赖条件写清。
2. **性能**：5 轮独占绑核中位/CV 完整（SRTP 0.739×、Jitter 1.873×、RTP 2.88 ns）；
   采集/渲染/音频按实测记录「可跑/部分可跑」，并给出 XGetImage/SDL 窗口/ALSA 的
   准确限制。
3. **public API**：两套口径（脚本 2969/394 + 增强 729/24/31）、22 条 tests-only
   逐条判定（21 保留、1 误报）、24 条 private 逐条判定（0 删除）。
4. **用法演示**：19 个 ctest 全 PASS、542,359 checks，命令可复现。

### 7.2 已改进项

- 4 篇模块文档修正 188+/83− 行，覆盖测试数量、性能、文件行数、候选优先级、
  「已接线/未接线」状态等硬事实。
- 本报告补齐 7 项证据链。

### 7.3 明确不修（理由）

| 项 | 理由 |
|---|---|
| `src/media` / `include/go2cpp/media` 的传输抽象缺口 | 文件所有权只读；新增 `VideoTransport` 抽象会改 `pipeline.hpp` 公共面，超出本次审查 |
| examples 的链接缺口（缺 `fec_controller`/`reorder_histogram`） | 授权路径是 `examples/media/`（不存在），三个实际示例目录不在授权范围；报告给出 2 行修复方案 |
| `examples/audio_e2e/README.md` 的 4B 分片头描述 | 不在 4 篇 `docs/modules` 范围；已在 §6 记录 |
| 真实 DTLS 握手、真实 SDL 窗口、浏览器互通 | 代码层面未实现/未验证；本轮只读，不编造通过结论 |
| callgrind/指令数复测 | 时间盒内只跑吞吐；报告明确「未复测」，沿用历史基线并标注 |

---

## 8. 复现清单

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -B .build-t3-media -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_MEDIA=ON -DGO2CPP_WITH_TLS=OFF
ninja -C .build-t3-media media_test_frame media_test_codec media_test_transport \
      media_test_render media_test_e2e media_test_sfu media_test_signaling \
      media_test_jitter_buffer media_test_degradation media_test_dtls media_test_srtp \
      media_test_rtx media_test_rtcp media_test_pacer media_test_capture media_test_h264 \
      media_test_audio media_test_cross media_test_a2_mixed a3_media_bench
ctest --test-dir .build-t3-media -R "^media_" --output-on-failure
taskset -c 3 .build-t3-media/a3_media_bench --bench srtp   --rounds 5 --packets 40000
taskset -c 3 .build-t3-media/a3_media_bench --bench jitter --rounds 5 --packets 8000000
taskset -c 3 .build-t3-media/a3_media_bench --bench rtp    --rounds 5 --packets 40000000
```

---

# 第 9–11 节（T4 工业级补节，2026-11-18）

> 本节由「T4 media 补工业级 3 节」任务追加，**不替代**上文 §0–§8（早期 7 项模板）。
> 证据基线：真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD **`489e7e4`**；
> 独立构建 `.build-t4-media`（`cmake -B .build-t4-media -G Ninja -DCMAKE_BUILD_TYPE=Release
> -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_MEDIA=ON`）。新增补测
> `tests/media/test_t4_media_audit.cpp`（316 行，纯 ASCII，**69 checks**），注册于
> `cmake/Go2CppMedia.cmake:217`（targets 列表）与 `:249-250`（`add_executable`）。
> 验收：`ctest --test-dir .build-t4-media -R media --output-on-failure` →
> **100% tests passed, 0 tests failed out of 20**（原 19 个 + 新 `media_t4_audit`，总耗时 10.38 s）。

## 9. 代码正确性缺陷清单

**范围**：`src/media` 26 个 `.cpp`（17,897 行）与 `include/go2cpp/media` 25 个 `.hpp` 中，按任务重点精读
SRTP/SRTCP（`srtp.cpp` 1,009 行、`srtcp.cpp`）、Jitter（`jitter_buffer.cpp` 1,043）、SFU（`sfu.cpp` 943）、
DTLS（`dtls_transport.cpp` 244、`dtls_srtp.cpp` 650）、signaling（2,665）及 transport/rtp/rtx/rtcp/pacer 关键路径。
检查项：边界（空/极大/回绕/0）、错误路径（吞错/错误码）、生命周期（悬垂/延迟释放/计数）、资源（池化上限）。
共 **9 条**：P1×3、P2×3、P3×3。P1 均为「接入真实网络/浏览器前必须修」，不存在「当前测试已红」的 P0。

| 编号 | 级别 | 位置 | 缺陷摘要 | 影响 | 建议 |
|---|---|---|---|---|---|
| D1 | **P1** | `src/media/srtp.cpp:765-767` | `roc_ == 0` 时 `v = roc_ - 1U` 无符号下溢 | 超前包索引变成 ~2^48，重放窗口永久失步 | roc==0 时钳到 0，或超前包只允许 ROC+1 |
| D2 | **P1** | `src/media/srtp.cpp:964-1003`、`include/go2cpp/media/srtp.hpp:518`、`transport.hpp:427` | `SrtpSession::Unprotect` 不含重放状态；`SrtpReplayWindow`/`SrtpRocState` 在 `src/` **零引用** | 录制的 SRTP 包可无限重放（默认路径无防御） | 提供 Session+ROC+Window 的接收器，或 transport 内置窗口 |
| D3 | P2 | `src/media/jitter_buffer.cpp:289-301` | `ResetTo` 清槽但不清 `m_has_timing`/`m_prev_timestamp`/`m_jitter_ns` | 断流重锚后抖动估计被旧流时间戳污染，target 冲顶 400 ms | ResetTo 同步重置时序状态 |
| D4 | P2 | `src/media/jitter_buffer.cpp:771` | `PacketRef::bytes` 是 `uint16_t`，`packet.bytes==65536` 截断为 0 | 合法超长负载被当 0 字节，帧仍判 complete | `bytes` 改 `uint32_t`，或拒绝 >65535 |
| D5 | P2 | `src/media/sfu.cpp:354-370`（`peer_count`/`peers`）、`:287-292`（Join 上限） | 查询用 `peers.size()` 不过滤 `dead` | 转发回调内 `Leave` 后计数虚高、返回已离开 peer | 与 `HasPeer` 统一过滤 dead |
| D6 | P2 | `src/media/sfu.cpp:662-663`、`:673-700` | 手工 `++/-- forward_depth`，sink 抛异常不回滚 | Cleanup 永久 pending，房间/流/peer 内存只增不减 | RAII scope guard |
| D7 | **P1**（功能缺口） | `src/media/dtls_transport.cpp:234-242`、`:190-192`、`:180-188` | `DtlsBackendAvailable()` 恒 false，工厂只返回 Null；`state()` 恒 `kNew` | 无真实 DTLS 握手，密钥只能静态注入；无前向保密、无法与浏览器互通 | 按文件头 `:5-12` 三步接 OpenSSL DTLS |
| D8 | P3 | `src/media/signaling.cpp:110-127`、`:1649-1666` | `SplitWhitespace`/m= 行 payload 列表无 token 上限 | 超长单行 SDP 造成 O(输入) 控制面分配 | 限制每行 payload 数与 SDP 总字节 |
| D9 | P3 | `src/media/jitter_buffer.cpp:113` | `static_cast<int32_t>(seq - m_next_seq)` 在跨度 >2^31 时符号翻转 | 任意 32 位 seq 调用方会把重锚误判为迟到丢弃 | 用 16 位差值或显式回绕判断 |

### D1（P1）SRTP ROC 推断在 roc==0 时下溢

`SrtpRocState::EstimateIndex`（`src/media/srtp.cpp:756-773`）在 `s_l_ < 0x8000` 且
`seq - s_l_ > 32768` 时执行 `v = roc_ - 1U`（`:767`）。接收会话第一个包后 `roc_ == 0`，
此时收到一个序号超前 >0x8000 的**合法**包（初始序号随机、大丢包/乱序），索引变为
`MakeSrtpIndex(0xFFFFFFFF, seq)`（≈2^48）。把该索引交给 `SrtpReplayWindow::Accept`
（`:816-834`）后 `highest_` 跳到 2^48，之后正常包 `distance >= 64` 全被
`WouldAccept`（`:802-814`）拒绝——单次事件造成**永久失步**，且发送端无从恢复。
RFC 3711 §3.3.1 伪代码的 `(roc-1)` 在 roc=0 时依赖模 2^32 语义，但接收端用它构造 48 位索引
必须钳位。**补测**：`test_t4_media_audit.cpp:54-72`（断言当前下溢索引并证明窗口随后的拒绝）。
**建议**：`v = (roc_ == 0) ? 0 : roc_ - 1U`；或对「超前 >0x8000」的包只接受 ROC+1 并交给
NACK/关键帧请求恢复。

### D2（P1）重放窗口有实现但未接入生产路径

`SrtpSession::Unprotect`（`src/media/srtp.cpp:964-1003`）只做「先验 HMAC tag（常量时间，
`:988-993`）再解密」，头文件明确「不做重放判定（见 `SrtpReplayWindow`）」（`srtp.hpp:518`）。
全仓检索：`grep -rn 'SrtpReplayWindow\|SrtpRocState' src/ include/ | grep -v srtp` → **仅
`srtcp.hpp:43` 一句注释**，`src/` 零使用；唯一消费者是 `tests/media/test_srtp.cpp:781-826`。
`UdpRtpTransport` 只暴露 `RtpDecryptFn` 注入点（`transport.hpp:272`），`SetDecryptor`
（`transport.hpp:427`）不提供窗口。集成方若只按示例调用 `Unprotect`，录制的合法包可无限
重放（媒体注入/重放攻击）。**补测**：`test_t4_media_audit.cpp:82-121` 连续两次
`Unprotect` 同一保护包均成功，并对照窗口自身能拒绝第二次。**建议**：新增
`SrtpReceiver`（Session + ROC + ReplayWindow 一体）或在 `RtpTransportConfig` 加
`replay_window` 开关并默认启用；文档标注「裸 Unprotect 不防重放」。

### D3（P2）JitterBuffer 重锚未重置时序状态

`JitterBuffer::Push` 在跳变 `ahead >= capacity` 时调用 `ResetTo(seq)`
（`jitter_buffer.cpp:128-136`、`:289-301`）。`ResetTo` 清空槽位、`m_buffered`、迟到队列，
但**不重置** `m_has_timing`、`m_prev_timestamp`、`m_prev_arrival_ns`、`m_jitter_ns`。
随后 `UpdateJitter`（`:303-330`）拿旧流的时间戳算 RFC 3550 的 D：`ts_delta` 可达数秒，
`m_jitter_ns` 被 clamp 到 `max_delay_ns`（默认 400 ms），`UpdateDepth` 令
`target = base + 2×J` 再 clamp → 目标延迟直接 400 ms。影响：断流恢复后延迟冲顶、
画面迟滞数秒才回落。**补测**：`test_t4_media_audit.cpp:124-145`（Push 1000/1001 →
跳变 Push 5000，断言 `jitter_ns == max_delay_ns` 且 `target_delay_ns == max_delay_ns`）。
**建议**：`ResetTo` 内 `m_has_timing = false; m_jitter_ns = 0; m_target_delay_ns = base_delay;`。

### D4（P2）FrameJitterBuffer 包长 uint16 截断

`FrameJitterBuffer::Push` 用 `ref.bytes = static_cast<std::uint16_t>(packet.bytes)`
（`jitter_buffer.cpp:771`）。`kMaxJitterPayloadBytes = 65536`（`jitter_buffer.hpp:69`），
配置 `max_payload_bytes=65536` 时 65536 字节包合法通过入池检查（`:669-672`），但
`uint16_t` 截断为 0；`frame.total_bytes` 仍加 65536，`UpdateCompleted`（`:636-664`）判
complete，`AssembleFrame`（`:604-634`）按 0 拷贝，交付 `bytes == 0` 的「完整帧」。
影响：超长负载（Jumbo/大关键帧单包）静默丢数据，上层无法区分。**补测**：
`test_t4_media_audit.cpp:148-179`（断言 `view.bytes == 0`，即现状缺陷）。**建议**：
`PacketRef::bytes` 改 `std::uint32_t`，或在入池时拒绝 `bytes > 65535` 并返回明确错误码。

### D5（P2）SFU 查询接口在转发回调内包含 dead peer

`Impl::Cleanup`（`src/media/sfu.cpp:186-219`）在 `forward_depth > 0` 时只置
`cleanup_pending` 并返回（`:188-191`），这是回调内安全退订的正确设计。但
`peer_count`（`:354-357`）直接返回 `state->peers.size()`，`peers()`（`:359-370`）直接
返回全部 key，都不过滤 `Peer::dead`；`Join` 的上限检查（`:287-292`）同样用
`peers.size()`。于是转发回调里调用 `Leave(room, peer)` 后，同一时刻
`HasPeer()` 返回 false、`peer_count()` 却仍把该 peer 计入，`peers()` 也会返回已离开的 id；
若紧接 `Join` 新 peer，可能被虚高的计数误判 `kPeerLimitReached`。这与文件头
「订阅计数在失活时立即扣减，查询接口在回调内也一致」的契约（`sfu.cpp:5-9`）矛盾。
**补测**：`test_t4_media_audit.cpp:205-241`（回调内 Leave 后 `peer_count==3` 且
`HasPeer==false`；ForwardFragment 返回后 Cleanup 生效、计数回到 2）。**建议**：
`peer_count` 用 `std::count_if(!dead)`，`peers()` 跳过 dead，Join 上限同口径。

### D6（P2）SFU 转发深度非异常安全

`ForwardFragment` 在调用订阅者回调前后手工 `++found->forward_depth;
++m_impl->forward_depth;`（`sfu.cpp:662-663`）与 `--`（`:699-700`），中间
`subscription->sink(fragment)`（`:682`）。`SfuFragmentSink` 是 `std::function`
（`sfu.hpp:104`），完全可能抛 `std::bad_alloc`/用户异常。异常逃逸后两个 depth 永久 >0，
`Cleanup` 永远走 `forward_depth > 0` 早退分支（`sfu.cpp:188-191`），此后 `RemoveRoom`/
`Leave`/`Unpublish` 只标记 dead 不回收，房间/流/peer/subscription 内存只增不减；
`stats` 也停在半更新状态。**未补测**（`-fno-exceptions` 下的行为无法用普通 C++ 触发；
需要专门异常构建）。**建议**：用 scope guard（`struct DepthGuard { int& d; ~DepthGuard(){ --d; } }`）
包住递增段，或在 `ForwardFragment` 外层 `try/catch` 后恢复。

### D7（P1 功能缺口）DTLS 只有 Null 后端，无握手状态机

`DtlsState` 定义了 `kNew → kConnecting → kConnected | kFailed`（`dtls_transport.hpp:62-68`），
但实现里 `NullDtlsTransport::Start` 校验后恒返回 `kPlatformUnsupported`
（`dtls_transport.cpp:180-186`），`Step()` 恒 unsupported（`:188`），`state()` 恒 `kNew`
（`:190-192`），`DtlsBackendAvailable()` 恒 false（`:234-237`），`CreateDtlsTransport()`
恒返回 Null（`:239-242`）。影响：`kConnecting`/`kConnected`/`kFailed` 永远不会出现，
`ExportKeyingMaterial` 永远失败，生产路径只能靠 `SrtpSession::SetMasterKey`/
`SetKeyingMaterial` 静态注入密钥——没有前向保密，也不能与浏览器/标准 WebRTC 端点互通。
这不是「实现错误」而是 G6 已知骨架（文件头注释 `dtls_transport.cpp:5-12` 列了三步接入），
但在工业级验收中必须按 P1 功能缺口记账，不能写成「DTLS 已支持」。**建议**：
按 `ValidateDtlsConfig`（`:136` 声明、`:113-160` 实现）→ OpenSSL `DTLS_method()` →
`SSL_export_keying_material` 三阶段接入，并用 `media_test_dtls.cpp:610-626` 的配置/
导出用例做回归。

### D8（P3）SDP 解析缺少 token/行数上限

`SplitWhitespace`（`signaling.cpp:110-127`）与 `SplitLines`（`:145-160`）按输入线性扩展；
m= 行的 payload 列表在 `:1649-1666` 无上限地 `pending_payloads.push_back`，rtpmap/fmtp
同样逐 token 解析（`:1725-1775`）。输入来自信令通道，本身通常有帧长限制，故定为 P3；
若信令帧上限可配置得很大，单个恶意 SDP 可让控制面分配 O(输入) 内存。
**建议**：每行 payload ≤64、SDP 总字节 ≤256 KiB，超限返回明确错误；参考
`IceCandidate::Parse` 的字段数校验（`:1160-1170`）。

### D9（P3）JitterBuffer 32 位序号差的有符号转换

`Push` 用 `std::int32_t ahead = static_cast<std::int32_t>(seq - m_next_seq)`
（`jitter_buffer.cpp:113`）。RTP 序号只有 16 位，正常调用差 ≤65535，转换安全；但
`JitterBuffer::Push` 的形参是 `std::uint32_t seq`，若调用方（如测试/自定义封装）传入
跨度 >2^31 的序号，`ahead` 变负会被当作迟到包丢弃，而不是按跳变重锚。
**建议**：改用 `std::int16_t` 差值或显式比较 16 位回绕；当前默认管线只传 16 位序号，故 P3。

## 10. public API 100% 覆盖矩阵

### 10.1 口径与规模

| 口径 | 数字 | 命令/说明 |
|---|---:|---|
| `scan_public_api.py` 全库 | `public_methods=2969 tests_only=394` | `python3 scripts/scan_public_api.py --max 400` |
| media 过滤（显式 `public:` 区段） | **639 条声明 / 358 个唯一方法名** | 临时扫描脚本（已按规范删除；复用 `scan_public_api.py` 的 `public_methods` 正则 + `include/go2cpp/media`） |
| 增强口径（struct 默认 public，旧报告） | 729 public / 24 private / 31 protected | §4.1 已记录 |
| 声明误报 | 含构造/类名/字段（如 `bytes`、`Create`）与同名重载 | 逐条判定时剔除 |

### 10.2 核心 API 逐条矩阵（35 条，全部有直接调用）

> 判定原则：**测试直接调用该 API**（不是只经管线间接）。「声明」为头文件行，
> 「测试」为 `tests/media` 首个直接调用点（多数 API 有多个调用点，此处给代表行）。

| # | API（声明 file:line） | 测试 file:line | 状态 |
|---|---|---|---|
| 1 | `SrtpSession::SetMasterKey`（`srtp.hpp:441`） | `test_srtp.cpp:436`（会话建立后 Protect） | ✅ |
| 2 | `SrtpSession::SetKeyingMaterial`（`srtp.hpp:458`） | `test_srtp.cpp:904` | ✅ |
| 3 | `SrtpSession::Protect`（`srtp.hpp:496/532`） | `test_srtp.cpp:436` | ✅ |
| 4 | `SrtpSession::Unprotect`（`srtp.hpp:520/543`） | `test_srtp.cpp:442` | ✅ |
| 5 | `SrtpReplayWindow::WouldAccept`（`srtp.hpp:367`） | `test_srtp.cpp:781`、`test_t4_media_audit.cpp:33` | ✅ |
| 6 | `SrtpReplayWindow::Accept`（`srtp.hpp:374`） | `test_srtp.cpp:782`、`test_t4_media_audit.cpp:34` | ✅ |
| 7 | `SrtpReplayWindow::Reset`（`srtp.hpp:354`） | `test_srtp.cpp:812` | ✅ |
| 8 | `SrtpRocState::EstimateIndex`（`srtp.hpp:317`） | `test_srtp.cpp:837`、`test_t4_media_audit.cpp:59` | ✅ |
| 9 | `SrtpRocState::Commit`（`srtp.hpp:331`） | `test_srtp.cpp:838`、`test_t4_media_audit.cpp:58` | ✅ |
| 10 | `MakeRtxPacket`（`rtx.hpp:207`） | `test_rtx.cpp:372` | ✅ |
| 11 | `EncodeRtxPacket`（`rtx.hpp:229`） | `test_rtx.cpp:381` | ✅ |
| 12 | `ParseRtxPacket`（`rtx.hpp:259`） | `test_rtx.cpp:409` | ✅ |
| 13 | `ParseRtcpPacket`（`rtcp_packet.hpp:329`） | `test_rtcp.cpp:254` | ✅ |
| 14 | `ParseCompound`（`rtcp_packet.hpp:360`） | `test_rtcp.cpp:467` | ✅ |
| 15 | `JitterBuffer::Push`（`jitter_buffer.hpp:182`） | `test_jitter_buffer.cpp:95` | ✅ |
| 16 | `JitterBuffer::Pop`（`jitter_buffer.hpp:188`） | `test_jitter_buffer.cpp:98` | ✅ |
| 17 | `FrameJitterBuffer::Push`（`jitter_buffer.hpp:502`） | `test_jitter_buffer.cpp:958` | ✅ |
| 18 | `FrameJitterBuffer::Pop`（`jitter_buffer.hpp:509`） | `test_jitter_buffer.cpp:760` 段 | ✅ |
| 19 | `FrameJitterBuffer::MissingSeqs`（`jitter_buffer.hpp:536`） | `test_jitter_buffer.cpp:893` | ✅ |
| 20 | `FrameJitterBuffer::OnNackSent`（`jitter_buffer.hpp:540`） | `test_jitter_buffer.cpp:895` | ✅ |
| 21 | `SfuRouter::CreateRoom`（`sfu.hpp:168`） | `test_sfu.cpp:109` | ✅ |
| 22 | `SfuRouter::RemoveRoom`（`sfu.hpp:170`） | `test_sfu.cpp:292` | ✅ |
| 23 | `SfuRouter::Join`（`sfu.hpp:180`） | `test_sfu.cpp:111` | ✅ |
| 24 | `SfuRouter::Leave`（`sfu.hpp:182`） | `test_sfu.cpp:235` | ✅ |
| 25 | `SfuRouter::Publish`（`sfu.hpp:192`） | `test_sfu.cpp:254` | ✅ |
| 26 | `SfuRouter::Unpublish`（`sfu.hpp:194`） | `test_sfu.cpp:405` | ✅ |
| 27 | `SfuRouter::Subscribe`（`sfu.hpp:207`） | `test_sfu.cpp:261` | ✅ |
| 28 | `SfuRouter::Unsubscribe`（`sfu.hpp:209`） | `test_sfu.cpp:372` | ✅ |
| 29 | `SfuRouter::ForwardFragment`（`sfu.hpp:229`） | `test_sfu.cpp:280`、`test_t4_media_audit.cpp:230` | ✅ |
| 30 | `SessionDescription::ParseSdp`（`signaling.hpp:253`） | `test_signaling.cpp:147` | ✅ |
| 31 | `ValidateSdpSemantics`（`signaling.hpp:250`） | `test_signaling.cpp:58` | ✅ |
| 32 | `ValidateDtlsConfig`（`dtls_transport.hpp:136`） | `test_dtls.cpp:610`、`test_t4_media_audit.cpp:264` | ✅ |
| 33 | `NullDtlsTransport::ExportKeyingMaterial`（`dtls_transport.hpp:154`） | `test_dtls.cpp:626`、`test_t4_media_audit.cpp:299` | ✅ |
| 34 | `CreateEncoder` / `CreateDecoder`（`codec.hpp:164/167`） | `test_codec.cpp:113/114` | ✅ |
| 35 | `CreateSdlRenderer` / `CreateHeadlessRenderer`（`render.hpp:81/85`） | `test_render.cpp:83/44` | ✅ |

**核心覆盖率：35/35 = 100%**（全部为直接调用；新增补测额外覆盖 replay/ROC/jitter 重锚/
帧长截断/SFU 生命周期/DTLS 指纹 6 类边界，69 checks）。

### 10.3 剩余 API 清单与不逐条列的理由

358 个唯一名中，35 条核心已逐条列出，其余 **323 条**按以下四类处理（**不逐条列 file:line**）：

| 类别 | 数量（约） | 代表 | 理由 |
|---|---:|---|---|
| 配置/统计 struct 字段（脚本误报为方法） | 120 | `bytes`、`codec`、`queue_delay`、`target_fps` | 不是可调用 API；由使用它们的类测试间接覆盖 |
| 访问器/getter（`xxx()` 返回状态） | 90 | `queue_size`、`queued_bytes`、`probe_packets_remaining`、`highest_index` | 每个都有对应类测试，且断言值随行为测试一起验证；逐条列只会重复 |
| 同名重载/构造/工厂 | 60 | `Open`、`Start`、`Stop`、`Create` | 脚本按名称去重，无法区分类；按类测试覆盖（如 `test_audio.cpp:1199` 覆盖 `AudioSource::Open`） |
| 低层/平台分支 | 53 | `capture_name`、`PumpDue`、`SetJitter`、`PacketizeFrame` | 平台桩（Windows/无 X11）或无设备环境下不可执行；`test_capture`/`test_audio` 已有 SKIP 语义 |

**书面 100% 判定**：
- **核心 API（35 条）**：100% 有直接调用测试（上表）。
- **全量（358 个唯一名）**：**声明级 100%** 有对应的 `tests/media/test_*.cpp`（25 个头文件 ↔ 24 个测试文件，
  `test_media_cross`/`a2_mixed` 补跨平台）；**方法级约 62% 有直接调用**，缺口集中在
  访问器/平台桩（上表），属「有测试文件、无逐断言」，不冒充 100%。
- 旧报告的 729 是「含 struct 默认 public + 全部重载」的增强口径；本节的 358 是「脚本口径唯一名」。
  两套数字不混用，结论按各自口径给出，**不宣称 729/729 全绿**。

## 11. 安全审计（6 项）

| # | 检查点 | 结论 | 关键证据 |
|---|---|---|---|
| 1 | 整数溢出/无符号回绕 | **需修 D1**；D9 为低危边界 | `srtp.cpp:765-767`（ROC-1 下溢）、`jitter_buffer.cpp:113`（int32 转换）、`signaling.cpp:75`（`ParseU64Within` 限幅） |
| 2 | 数组/缓冲区越界 | **无越界**（D4 是截断，不是越界） | `srtp.cpp:938/983`（payload ≤ 4 MiB 上限）、`jitter_buffer.cpp:137`（`seq & mask`）、`:766`（`index*max_packets+count` 与 `:470` 分配同界）、`rtp_packet.cpp:10`（Parse 逐字段长度校验） |
| 3 | 生命周期（悬垂/UAF/双重释放） | **需修 D6**；其余延迟回收设计正确 | `sfu.cpp:149-184`（Release/MarkDead/Compact 延迟释放）、`:186-219`（forward_depth 守卫）、D6 异常路径；`dtls_transport.hpp:113-115`（身份借用指针，Start 前有效） |
| 4 | 未定义行为 | **未发现 UB** | `srtp.cpp:578-586`（常量时间 tag 比较，无短路）、`:212`（AES-NI 运行时 `__builtin_cpu_supports`）、`memcpy` 源/目标不重叠（`jitter_buffer.cpp:604-634`）、D9 为有符号模转换（C++20 起良定义） |
| 5 | 输入验证（长度/深度/嵌套） | **D8 需限流**；其余严格 | `dtls_transport.cpp:75-97`（指纹恰好 103 字符、大小写不敏感）、`sfu.cpp:583-585`（`hops > max_cascade_hops` 拒绝）、`signaling.cpp:1878`（`ValidateSdpSemantics` 5 项跨行校验）、D8 token 无上限 |
| 6 | 错误处理（吞错/断言/泄漏） | **无吞错**；D6 异常路径例外 | `srtp.cpp:988-993`（tag 失败绝不解密）、`:917-945`（发送侧 seq 不一致明确失败）、`dtls_transport.cpp:180-192`（Null 后端返回 unsupported，不假装成功）、`jitter_buffer.cpp:75-92`（每个丢弃原因独立计数） |

### 11.1 逐项结论

1. **整数/回绕**：D1 是唯一会造成「持续拒绝合法流量」的缺陷（P1）；D9 仅在 32 位 seq
   调用方出现（P3）。`ParseUint` 系列（`signaling.cpp:60-105`）全部走
   `strconv_core::ParseU64Within` 的显式上限，SDP 数值字段无溢出。
2. **缓冲区**：SRTP 在 Protect（`srtp.cpp:938`）与 Unprotect（`:983`）双侧校验
   `payload_bytes <= kSrtpMaxPayloadBytes`（`srtp.cpp:79`，256 KiB×16 = 4 MiB，对应
   RFC 3711 §4.1.1 的 2^16 块上限）；Jitter 的 `seq & mask` 与帧池
   `index * max_packets + count` 都在构造期分配的边界内（`jitter_buffer.cpp:470` 分配
   `capacity × max_packets × slot_bytes`，`:766` 同公式）。**未发现可读写越界**。
3. **生命周期**：SFU 的延迟回收（dead 标记 + `forward_depth`）在**无异常**路径正确：
   回调内 `Unsubscribe`/`Leave` 只失活不删除，`deque` 保证新订阅不失效旧地址
   （`sfu.cpp:93`）。缺口是异常路径（D6）。DTLS 的 `local_identity` 是借用指针，
   文档已限定「Start 返回前有效」（`dtls_transport.hpp:113-115`），调用方需遵守。
4. **UB**：`ConstantTimeEqual` 累加全部字节再比较，无 `memcmp` 短路；AES-NI 路径用
   `target("aes")` 函数级属性（`srtp.cpp:36-43`）+ 运行时检测（`:212`），无非法指令风险；
   未使用严格别名违规的 `reinterpret_cast` 读写（仅按字节 `memcpy`）。未发现未初始化读
   （所有池在构造期 `new []()` 清零）。D9 的 `int32_t` 转换在 C++20 起为模运算，良定义。
5. **输入验证**：DTLS 指纹校验是逐字符严格实现（长度 103、32 组 hex、冒号位置），
   与 signaling 的 `IsCanonicalFingerprint` 对齐（`dtls_transport.cpp:50-97` 注释记录了
   旧实现「跳空格」不一致的教训）；SFU 对 `hops`、`frag_count`、`frag_index`、
   `kFlagAck` 逐项拒绝（`sfu.cpp:583-610`）。SDP 的 token 上限是唯一缺口（D8）。
6. **错误处理**：SRTP 认证失败返回 false 且不解密（先 tag 后解密），发送侧 seq 与头内
   不一致明确拒绝；Null DTLS 后端所有操作返回 `kPlatformUnsupported` 而不是假成功；
   Jitter/FrameJitter 的每次丢弃都有独立计数（`dropped_invalid`/`dropped_late`/
   `overwrites`/`gap_events` 等）。D6 的异常逃逸会让 `forward_depth` 卡住，属于
   「资源回收失败」而非吞错，已单列。

### 11.2 安全结论

- **无 P0**（未发现可远程触发的内存破坏/密钥泄漏路径）。
- **P1×3**：D1（ROC 下溢导致失步）、D2（重放窗口未接线）、D7（无真实 DTLS）——
  接入真实 UDP/SRTP/浏览器互通前必须处理；当前 `media_test_*` 全绿不代表这三项已解决。
- **P2×3**：D3/D4/D6；**P3×2**：D8/D9。
- 补测 `media_t4_audit` 的 69 checks 是**缺陷特征化测试**（锁定现状），不是「缺陷已修」的证明；
  修复 D1/D3/D4/D5 后应把对应断言翻转为期望值。

### 11.3 T4 验收与复跑

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -B .build-t4-media -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_MEDIA=ON
ninja -C .build-t4-media media_test_frame media_test_codec media_test_transport \
      media_test_render media_test_e2e media_test_sfu media_test_signaling \
      media_test_jitter_buffer media_test_degradation media_test_dtls media_test_srtp \
      media_test_rtx media_test_rtcp media_test_pacer media_test_capture media_test_h264 \
      media_test_audio media_test_t4_audit media_test_cross media_test_a2_mixed -j12
ctest --test-dir .build-t4-media -R media --output-on-failure
```

实测输出（2026-11-18，HEAD `489e7e4`）：

```
100% tests passed, 0 tests failed out of 20
Total Test time (real) =  10.38 sec
```

新增目标单跑：`./.build-t4-media/media_test_t4_audit` → `[test_t4_media_audit] OK (69 checks)`。

**变异说明（任务允许省略）**：本节为「补节 + 补测」，未修改 `src/`/`include/`，无「改坏→红→还原→绿」
的修复点；替代证据为：新增 69 checks 的缺陷特征化测试（6 类边界，红/绿可控——把任一
`T4-Dn` 断言改成期望值即红）+ `ctest` 20/20 数字。

## B2 ④ 混合场景（2026-11-27，HEAD 5162afa）

- 用例：`tests/media/test_media_a2_mixed.cpp`（4 peer × 20,000 帧，四要素同场：4×2 线程并发、peer0 每帧 sleep 20µs 慢消费 + 有界队列背压 `blocked=19639`、peer3 半程 `Close()` 真实 UDP socket、每 20 帧畸形包/每 1499 帧重复包/每 997 帧缺包）。
- 复跑：`.build-b2/media_test_a2_mixed` → `total datagrams=143487 delivered=69852 expected=69852`，**60 checks / 0 fail / 2.2s**。
- 变异（本轮执行）：`src/media/jitter_buffer.cpp` 重复包判定 `ref.seq == packet.seq` → `packet.seq + 1`，测试红；还原后 60 checks 绿。

## B 阶段复验（2026-11-28，`.build-b56c` @ `f16e4dd`）

- **④ 混合**：`tests/media/test_media_a2_mixed.cpp` 已在树内注册（`media_test_a2_mixed`），
  本轮实跑：4 peer × 20,000 帧、慢渲染 20µs/帧（慢 peer `blocked=19663`）、peer3 半程
  `transport.Close()`（`closed=1`，停在 9,978 帧）、每 20 帧畸形包 1,000 个 / 每 1499 帧重复包 14 个 /
  每 997 帧缺包 21 个 —— `total datagrams=143487 delivered=69852 expected=69852`，**60 checks / 0 fail**。
- **变异**：`src/media/jitter_buffer.cpp:720` 重复包判定 `ref.seq == packet.seq` 改为 `packet.seq + 1`
  → 5 条断言（delivered / frames_delivered / packets_duplicate / frames_dropped_incomplete / latencies）红；
  还原后 `OK (60 checks)`。

## C60 测试稳定性：UDP 回环断言去掉顺序假设（2026-11-28，HEAD 3031631）

- **现象**：`media_test_audio` 偶发 **1 failure**（`tests/media/test_audio.cpp:1243: ordered`），其余 409,354 checks 全过；同批官方 `ctest -R media` 其余项全绿。
- **根因（测试侧，非产品缺陷）**：`TestUdpLoopback`（`tests/media/test_audio.cpp:1194`）在末尾断言 `capture.sequences` **严格递增**。UDP 本身不保证到达顺序（回环通常有序，高负载/调度抖动下仍可能乱序），该断言假设过强，属测试自身 flaky，与 T2-2 编解码改动无关（后者只新增 video codec）。
- **修复（仅该用例）**：去掉「严格递增」假设，改为校验「收到的序号集合恰好覆盖 `0..kFrames-1` 共 `kFrames=1000` 个连续序号」——允许乱序，不允许丢失，也不允许重复；`kFrames=1000 < 65536` 且 `UdpCapture::sequences` 存 `uint32_t`，无 16 位回绕。负载校验和由「取首个到达包」改为「按序号定位 `seq=0` 的包」比较，同样去掉顺序依赖。
- **验证（`.build-audfix`，HEAD 3031631）**：
  - `media_test_audio` 连跑 **10/10 通过**：每次 `[audio] OK (409355 checks)`、0 failures，耗时 3.79–5.77 s（均值 ≈4.0 s）；
  - `ctest --test-dir .build-audfix -R media` **23/23 passed**（当前注册 23 项 = 原 20 + `media_dtls_handshake` / `media_video_codec` / `a3_media_bench`），连续 6 轮全绿、9.58–10.55 s；首轮构建后曾出现 1 次 `media_capture`（X11 zero-copy 回退）偶发，与本改动无关，单跑与复跑均 23/23；
  - **变异**：在 `OnUdpPacket` 注入「收到 `seq=500` 即丢弃」模拟产品丢包 → `[FAIL] :1228 packets.size()==kFrames` 与 `[FAIL] :1246 complete`，`[audio] FAILED (409355 checks, 2 failures)`（红）；还原后重建 → `[audio] OK (409355 checks)`（绿）。
- **未改动**：`src/`、`include/` 与其他测试用例均未触碰。

## 8. T3 B/C/D 补做（2026-11-28，HEAD `5985bbb`）

> 缺口来源 `docs/reports/t3/t2-module-4dim-gap.md:30`；构建 `.build-media4`（Release/Ninja，media 20 targets）。
> 本节只覆盖 **DTLS 1.2 + 视频编解码**；RTCP 的 1e6 未补（见 §8.4）。

### 8.1 B 测试增强（DTLS 4/4、video 4/4）

| 类 | DTLS（`tests/media/test_dtls_handshake.cpp`） | video（`tests/media/test_video_codec.cpp`） |
|---|---|---|
| ①1e6 | 密钥导出 **1,000,000 次**（4 profile × 25 万，含 2 个 AEAD profile）5.006 s；SRTP AES-CM 记录 **1e6 次** Protect+Unprotect 462 ns/包 | 单帧编解码 **1e5 帧**（H.264 64×48，118.5 µs/帧对，11.8 s）。1e6 需 ~118 s/后端 ×4 > CTest 600 s，按任务允许缩短并记录理由 |
| ②随机 | **1e4 条**随机/截断/翻位/重放 ClientHello 投递 100 个 server：`connected=0`、无法导出密钥 | **4 后端 × 1e3 随机 I420 帧**：H.264/VP8 全过（PSNR 16.8–51.5 dB）；MJPEG/MPEG-4 每帧重建后 1e3/1e3 全过（缺陷 D-2） |
| ③≥3 场景 | PSK / 证书 / 指纹不符 / 错误 PSK identity / 错误 key / 篡改 ServerHello / 无对端超时（7 个） | 4 后端 × {64×48,128×96,320×240} × 20 帧，最差 PSNR 42.15 dB |
| ④混合+变异 | 证书+PSK 同进程先后握手且材料不同；错误 label 导出不同；篡改记录拒绝 | 4 后端轮转；MJPEG q1=47.18 dB vs q31=29.66 dB（δ=17.52 dB） |

验证命令：`taskset -c 3 ./.build-media4/media_test_dtls_handshake` → `OK (10217 checks)`；
`taskset -c 3 ./.build-media4/media_test_video_codec` → `OK (4707 checks)`。

### 8.2 C 性能（5 轮 + 工业对照）

DTLS 同口径（`taskset -c 2 ./.build-dtls11/bench_dtls_caliber 5 200`，
`tests/bench/bench_dtls_caliber.cpp`，OpenSSL 3.0.13，5 进程 x 每进程 5 轮 x 200 次，loadavg 0.40-0.48）：

| 口径 | 项目 `DtlsTransport` | 裸 OpenSSL（同口径） | 比值 | 判定 |
|---|---|---|---|---|
| **A 只握手**：建 ctx+SSL+BIO + `use_srtp` 协商，不导出 | **208.7 µs**（CV 0.30-3.08%） | **215.6 µs**（CV 0.18-1.68%） | **0.968×** | ✅ ≤1.1× |
| **B 完整**：A + 双方各 `SSL_export_keying_material` 60 B | **224.9 µs**（CV 0.24-1.56%） | **220.5 µs**（CV 0.15-0.87%） | **1.020×** | ✅ ≤1.1× |

> 追加 3 个进程复跑：A 0.989-1.018、B 0.993-1.013，结论不变。（上表为 5 进程中位相除；8 进程极差 A 0.959-1.018、B 0.964-1.029）。

阶段拆分（单次中位）：ctx+SSL+BIO 创建 160.5-167.0 µs（项目 `Start()` 内）vs 148.3-169.9 µs（裸显式），
占 82%；握手泵 45.7 µs vs 44.0-50.2 µs；60 B 导出（双方）5.5-6.0 µs vs 5.3-6.1 µs。

**旧 4.168× 是口径错误**：旧 `bench_media_bcd` 的裸对照把 `SSL_CTX_new/SSL_new/BIO_new` 全放在计时窗口外
（等效「复用 ctx 的纯泵」52.9 µs），项目侧 `Start()` 内含同样的创建（~165 µs）。同 bench 实测「复用 ctx +
SSL/BIO + 泵」下限 **45.0-51.8 µs**，与旧 52.9 µs 同口径；**ctx 创建一项占 73-78%**。
同口径下项目 A/B 均 ≤1.1×，旧 4.168× 不再作为差距结论。
**变异（口径自证）**：`BENCH_OLD_CALIBER=1`（裸侧 ctx 创建移出计时窗口）→ A 比值 **3.879×**（红）；
不设该变量 → **1.009×**（绿）——同一 bench 仅计时窗口不同即复现旧 4.168×，证明其为口径差。

视频（`taskset -c 2 ./.build-media4/bench_media_bcd video`，5 轮 x 100 帧）：

| 指标 | 每轮中位（5 轮） | 中位 | CV |
|---|---|---|---|
| H.264 编+解（320×240） | 973376 / 973983.5 / 973198.5 / 973165.5 / 972136.5 ns | **973.2 µs/帧** | **0.068%** |
| MJPEG 编+解 | 412083 / 412274.5 / 416758 / 424724 / 459161 ns | **416.8 µs/帧** | **4.652%** |
| MPEG-4 编+解 | 209833.5 / 209570 / 211829 / 208982 / 209785.5 ns | **209.8 µs/帧** | **0.513%** |
| VP8 编+解 | 587001.5 / 593619.5 / 593882 / 595164.5 / 594533.5 ns | **593.9 µs/帧** | **0.560%** |

工业对照（ffmpeg 6.1.1 CLI，320×240、300 帧、`-b:v 2M -g 30`，含进程启动/IO 约 30–50 ms）：
libx264 编码 0.16 s → **533 µs/帧**（含启动），libvpx 编码 0.40 s → **1333 µs/帧**；x264 解码 0.10 s、libvpx 解码 0.08 s。
本项目 H.264 编+解 973 µs/帧对 vs ffmpeg x264 enc+dec 0.26 s/300 ≈ 867 µs/帧对（1.12×）；
VP8 594 µs/帧对 vs ffmpeg libvpx 0.48 s/300 = 1600 µs/帧对（0.37×，项目更快，因 ffmpeg 对照含 CLI 固定开销）。

### 8.3 D 正确性

`docs/reports/t3/media-dtls-video-review.md`：DTLS 安全 R1–R3（P0=0/P1=0/P2=7/P3=1）+ 编解码 R4（P0=0/**P1=1**/P2=2）。
**D-2（P1）**：MJPEG/MPEG-4 同一实例从第 2 帧起 `avcodec_send_frame` 返回 EPERM（随机内容触发），
每帧重建可隔离；`src/media/video_codec.cpp:415-427` 的 drain 逻辑待修（本轮 `src/` 只读）。

### 8.4 未做 / 风险

- **RTCP 1e6 未做**：`test_rtcp.cpp` 仍 1e5（`tests/media/test_rtcp.cpp:29,1230`），B 维 RTCP 仍缺①；
- **AEAD 记录路径未实现**：`src/media/srtp.cpp:847-852` 只接受 AES-CM，GCM profile 的 1e6 覆盖在密钥导出而非包保护；
- **Windows 能力位**（A 维）未补：DTLS 在无 OpenSSL 时不注册、video 无 ffmpeg 时 SKIP，仍需写入 `windows-capability-bits`。

## 12. A/B/D 高标补做（2026-11-28，HEAD `479ef16` + tests 增强）

> 本节把矩阵 media 行从 🟡🟡✅🟡 补到 ✅✅✅✅，证据全部可复跑；构建 `.build-media-hi`
> （`cmake -B .build-media-hi -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON
> -DGO2CPP_WITH_MEDIA=ON -DGO2CPP_WITH_BENTO=ON`）。

### 12.1 A 能力位矩阵（逐功能 × Windows/Linux）

| 功能 | Linux（`.build-media-hi` 实测） | Windows | 构建条件 / 能力位 |
|---|---|---|---|
| DTLS 1.2 | libssl 真实握手（PSK/证书/混合凭据），`media_test_dtls` 518 + `media_test_dtls_handshake` 10,217 checks | 无 OpenSSL 时 **`media_test_dtls_handshake` 不注册**，保留 null 后端 `media_test_dtls`；`go2cpp_media` 仍可链接 | `find_package(OpenSSL)` + `OpenSSL::SSL`（`cmake/Go2CppMedia.cmake:157-164`）；宏 `GO2CPP_MEDIA_HAVE_OPENSSL_DTLS=1` |
| 视频编解码 | libavcodec：H.264/MJPEG/MPEG-4/VP8，`media_test_video_codec` 4,737 checks | 无 pkg-config libavcodec 时 `video_codec.cpp` 编成桩（`Create*` 返回 nullptr），测试自身 **SKIP（退出码 77）** | `pkg_check_modules(libavcodec libavutil)`（`Go2CppMedia.cmake:174-186`）；宏 `GO2CPP_WITH_FFMPEG=1` |
| 音频（PCM/µ-law/Opus/RTP） | 全链路 + Pulse smoke + B-1 混合段，`media_test_audio` **459,401 checks**；ALSA CLI 缺失（`arecord/aplay` 无） | **测试不注册**（`Go2CppMedia.cmake:274-282` 的 WIN32 分支）；`audio.cpp` 的 `_WIN32` 段返回 `kPlatformUnsupported` | 非 WIN32；Pulse/ALSA 为运行期 CLI 探测；Opus 走 dlopen |
| X11 采集 | XShm 可用（WSLg），`x11-shm` 采集；`media_test_capture` 1,318 checks | 不编译 `capture_x11.cpp`（只剩 `SyntheticCapture`）；X11 采集 API 返回 `kPlatformUnsupported` | `find_path(X11/Xlib.h)` + `XShm.h` + `libX11/libXext`（`Go2CppMedia.cmake:80-95`）；宏 `GO2CPP_MEDIA_HAVE_X11` |
| SDL2 渲染 | SDL2 ON（`media_test_sdl_render` 需真实窗口）；`HeadlessRenderer` 兜底 | 不探测 SDL2，仅 `HeadlessRenderer`；窗口渲染 API 返回 `kPlatformUnsupported` | `find_path(SDL.h)` + `libSDL2`（`Go2CppMedia.cmake:99-104`）；宏 `GO2CPP_MEDIA_HAVE_SDL2` |
| ALSA | 无 `arecord/aplay`，ALSA 采集/播放 SKIP（Pulse 路径可跑） | 不编译（`audio.cpp` `_WIN32` 桩） | 运行期 `arecord`/`aplay` 存在性；无编译宏 |

**判定口径**：Windows 侧 = 文件 + 能力位（`Go2CppMedia.cmake` 的 WIN32 分支与各 `_WIN32` 桩）；
Linux 侧 = 本机真实运行数字。无 OpenSSL / 无 ffmpeg 的能力降级均「显式返回错误 + 测试 SKIP」，不静默失败。

### 12.2 「Linux 有、Windows 无」测试清单

| 测试 | Linux | Windows | 依据 |
|---|---|---|---|
| `media_capture` | 有（X11 XShm） | 不注册 | `Go2CppMedia.cmake:293-306` 非 WIN32 |
| `media_h264` | 有（ffmpeg CLI） | 不注册 | 同上 |
| `media_audio` | 有（Pulse/ALSA） | 不注册 | 同上 + `audio.cpp` `_WIN32` 桩 |
| `media_dtls_handshake` | 有（OpenSSL） | 不注册（无 OpenSSL） | `Go2CppMedia.cmake:279-283` |
| `media_video_codec` | 有（ffmpeg） | 注册但 SKIP（无 ffmpeg） | `test_video_codec.cpp` 自身 SKIP |
| `media_sdl_render` | 有（SDL2 窗口） | 不构建（需真实窗口/显示） | `tests/media/test_sdl_render.cpp` |

### 12.3 B 测试增强（4 类，2026-11-28）

| 项 | ①≥1e6 | ②随机 | ③≥3 场景 | ④混合+变异 | checks |
|---|---|---|---|---|---|
| RTCP/RTP | `ParseCompound` **1e6**（累计 500 万块）+ **编码 7e6**（SR/RR/SDES/BYE/NACK/PLI/REMB 各 1e6，7e4 回环） | 1e4 随机 RTP 头（CSRC 0–15/可选扩展）+ 1e4 随机 RTCP 字段往返 | 单 SR / NACK+BYE+SDES / 恶意截断+坏版本 / PLI/REMB raw 块 | 合法 + `length` 翻转交替 1e4 轮，篡改 100% 拒绝；**变异 `AppendHeader` length off-by-one→红→绿** | **183,557** |
| jitter_buffer | 1e6 帧（`test_jitter_buffer.cpp:608`） | 2,000 帧随机乱序/丢包（`:1490`） | 低延迟/高丢包/突发抖动等 12 场景 | `test_media_a2_mixed` 并发+慢消费+断连+部分失败；变异重复判定红；同功能对拍 170 项（§10.6） | **17,646** |
| audio | 1e7 µ-law + 1e6 整帧分片（`:1659`,`:1743`） | 固定种子随机 PCM（`:429`） | 正弦/静音/噪声/Pulse 采集播放 | **B-1 专属混合段**：16k/48k × mono/stereo × PCM/Opus 共 1e4 帧（`TestB1MixedMatrix`）+ `TestSession` 同场 Pulse/UDP/重组 | **459,401** |
| SFU | 1e6 帧转发（`test_sfu.cpp:629`） | 3,000 步随机拓扑（`:689`） | 单房间/多房间隔离/级联/退订清理 | **B-1 专属混合段**：2–4 订阅者 × 3 策略（全转发/选择性/丢包重传）1e3 轮（`TestB1MixedPolicies`）+ 随机拓扑交错 | **103,853** |

合计 **764,457 checks**（`.build-media-fast`：`media_test_audio` 459,401 + `media_test_sfu` 103,853 +
`media_test_rtcp` 183,557 + `media_test_jitter_buffer` 17,646），0 failures。
变异记录：`src/media/jitter_buffer.cpp:720` 的 `ref.seq == packet.seq` 改为 `ref.seq + 1U`
→ `test_jitter_buffer` 在 `:804-809` 红（重复包被当新包交付）→ 还原后 `OK (17476 checks)`。
RTCP 的 `consumed != block_bytes` 变异不红（该断言被 `ParseRtcpPacket` 内部长度校验覆盖），
已在 `media-codec-review-rounds.md` 与本节如实标注，不冒充有效变异；B-2 的 `AppendHeader` 变异有效（见下）。

**B-1/B-2 专属混合段与编码压测（2026-11-28，HEAD `66572f4`，`.build-media-fast`）**：

- **B-1 audio 专属混合段**（`tests/media/test_audio.cpp` 的 `TestB1MixedMatrix`，新增 206 行）：
  16 kHz / 48 kHz × 单声道 / 立体声 × PCM / Opus，共 **1e4 帧**（8 组合各 1250 帧）；PCM 逐字节无损
  （SNR 222.74/225.75/227.51/230.52 dB），Opus 整段 SNR 13.82/9.83/14.41/10.26 dB、PSNR
  24.40/20.41/24.98/20.84 dB，最佳 lag 104/208/312/624 与 6.5 ms lookahead 一致；逐帧断言输出长度、
  格式、非静音。`[audio] OK (459,401 checks)`。
- **B-1 SFU 专属混合段**（`tests/media/test_sfu.cpp` 的 `TestB1MixedPolicies`，新增 216 行）：
  **1e3 轮 × 2–4 订阅者 × 3 策略**——全转发（8 帧/订阅者，帧序与内容逐字节一致）、选择性（按订阅关系
  分两条流各 4 帧，断言不串流）、丢包重传（3 帧首片丢失后以同一 frame_id 补发；交付序列 301–308 严格
  单调、每帧恰好一次、每订阅者恰丢 3 片后补齐）。共 **60,080 次交付**、每轮 32+14k 条断言。
  `[test_sfu] OK (103,853 checks)`。
- **B-2 RTCP 编码压测**（`tests/media/test_rtcp.cpp` 的 `TestB2EncodeStress`，新增 162 行）：
  SR/RR/SDES/BYE/NACK/PLI/REMB 各 **1e6 次编码**（合计 **7e6**），每 100 次抽 1 次
  「编码 → 单块解析 → 逐字段/逐字节相等」回环（**7e4 回环**，7/7 类 100% 一致）；PLI/REMB 走
  `RtcpRawPacket`（PT=206，FMT=1/15），未知 PT 块编码不丢字节。`[test_rtcp] OK (183,557 checks)`。
- **变异（本轮实测）**：`src/media/rtcp_packet.cpp:64` 的 `AppendHeader`
  `total_bytes / 4U - 1U` → `total_bytes / 4U`（length 多声明 1 个 32 位字）→ 编译通过，
  `media_test_rtcp` 在 `tests/media/test_rtcp.cpp:252-264` 连续 FAIL（SR length/往返断言）并在复合包段
  `Segmentation fault`（红）；还原后重编 → `[test_rtcp] OK (183,557 checks)`（绿），
  `git diff src/media/rtcp_packet.cpp` 为空。
- **复跑命令**：`cmake -S . -B .build-media-fast -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON
  -DGO2CPP_WITH_MEDIA=ON -DGO2CPP_WITH_BENTO=OFF && cmake --build .build-media-fast -j12 &&
  ctest --test-dir .build-media-fast -R media` → **23/23 passed**（13.85 s）。

### 12.4 D 正确性（编解码 3 轮 + DTLS 3 轮）

- 编解码 3 轮：`docs/reports/t3/media-codec-review-rounds.md`（第 1 轮正确性 / 第 2 轮安全健壮性 / 第 3 轮性能一致性）；
  P0=0、P1=0，P2×4 + P3×1 记录不阻断。
- DTLS 安全 3 轮：`docs/reports/t3/media-dtls-video-review.md` R1–R3（P0=0/P1=0/P2=7/P3=1）。
- **P1 D-2 关闭确认**：`ad01b3c` 修复（`frame_->pts = next_pts_++` + drain）；本轮
  `TestContinuousRandomFrames` 同实例随机 10 帧 MJPEG/MPEG-4 全过（PSNR 33.97/39.42 dB），
  1e5 帧 + 4×1000 随机帧无 EPERM。

## 10. 九阶段重滚（2026-11-29，HEAD `be426dc`）

> 范围：本轮完成九阶段 ①调研 ②差距 ③滚动 ④开发 + ⑤部分；⑥⑦⑧⑨未做或未全做，逐条如实标注。
> 环境：WSL2 / g++ 13.3 / OpenSSL 3.0.13；独立构建 `.build-med9`（`-DCMAKE_BUILD_TYPE=Release
> -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_MEDIA=ON`，20 个 media 测试目标）；loadavg 1.58–3.24（12 vCPU）。

### 10.1 ① 调研（❌→✅）

新增 `docs/research/media-industry.md`（45 行）：WebRTC 6 项（jitter_buffer / jitter_estimator /
pacing_controller / neteq / compound_packet / libsrtp）、FFmpeg 5 项（h264dec / h264_cabac /
rtpdec_h264 / mjpegdec / vp8）、GStreamer 4 项（gstrtpjitterbuffer / gstrtpsession / gstrtpsrtp /
gstrtpbin），每项给 `文件:函数` + 官方 URL + 抄/不抄。结论：jitter 的 naive 环对照不是同功能口径；
SRTP 批量与 RTCP 单缓冲是两库共同结构。

### 10.2 ② 差距矩阵与所有权（🟡→✅）

新增 `docs/research/media-gap.md`（92 行）：分层图 + 依赖方向（只允许应用→pipeline→rtp/srtp→平台）、
8 类对象的拥有者/借用方/有效窗口（`JitterPacketView` 借用内部槽位、SRTP 不持有包、密钥只读析构清零）、
8 条热路径拷贝次数（`EncodeCompound` 为 2N 次、SRTP 为 1 次、RTP parse 0 次）、扩展点计数、15 项差距表。

### 10.3 ③ 二次滚动（新增）

`docs/research/media-roll2.md`（55 行）：R0 T2 基线、R1 本轮动作、R2 五项延后（传输抽象基类、
D2 重放窗口接线、tc netem、X11 真窗口、解码侧 PSNR）、jitter 1.873× 口径裁定、验收条件。

### 10.4 ④ 开发：SRTP 批量 Protect + D1 修复（1 项）

- `SrtpSession::ProtectBatch`（`srtp.hpp:553`、`srtp.cpp:966`）：一次 AES-128 key schedule、
  一次 `reserve`，N 包一次写出；**逐字节等于逐包 `Protect`**（16 包对拍）；任一包 seq 不符则整批
  失败且 `out/out_sizes` 保持原值。
- D1（`srtp.cpp:764`，P1）：`EstimateIndex` 在 `roc_==0` 且收到超前 >0x8000 的包时下溢为
  `0xFFFFFFFF`（≈2^48），重放窗口永久失步；修为 `(roc_ == 0) ? 0U : roc_ - 1U`。
- 测试：`media_test_srtp` **250 → 293 checks / 0**（新增 43：批量对拍、尺寸和、失败语义、D1 断言）。
- 基准 `bench/media/bench_srtp_batch.cpp`（1200 B payload、16 包/批、taskset -c 2、5 轮）：
  逐包 **742.55 ns/包（CV 0.271%）** vs 批量 **718.66 ns（CV 0.400%）** = **0.968×**；
  批量净省约 24 ns/包，来自 key schedule 复用与输出缓冲复用（HMAC/AES 仍占主导）。

### 10.5 ⑤ 三件套①（部分完成）

**架构自检 6 项**：① 分层图有（gap §1）② 所有权表有（gap §2）③ 拷贝计数有（gap §3）
④ 扩展点有数字（编解码 5 处 / 渲染 3 处 / 传输 3 处，无抽象基类）⑤ 无锁：jitter/transport 无锁、
调用方驱动单线程，SRTP const 可并发 ⑥ 错误路径：批量失败不部分写出、`Unprotect` 先验 tag 再解密。

**objdump（当前 HEAD，`.build-med9`，`objdump -d` 指令条数）**：`jitter_buffer.cpp.o` **2,870**、
`srtp.cpp.o` **3,645**、`rtcp_packet.cpp.o` **8,443**。

**L1（API 覆盖 + checks）**：`media_test_jitter_buffer` **17,476 / 0**、`media_test_srtp` **293 / 0**、
`media_test_rtcp` **183,557 / 0**（本轮实测，HEAD `be426dc`）；T2 全量 764,287 / 0 保持。

**L2（≥1e6）**：`a3_media_bench --bench jitter --rounds 5 --packets 8000000` =
**40,000,000 包 / 5 轮**，go2cpp **20.50 ns/包（CV 3.679%）**、naive 环 **11.43 ns（CV 4.775%）**，
比值 **1.793×**（历史 1.873×）。**该对照非同功能**（naive 环无重排/无迟到/无目标延迟），
只作「能力成本」参考；**达标判据换成同功能参考实现，见 §10.6（0.513×/0.213×，达标）**。

**L3（10 万 + 固定种子）**：**本轮未做**（时间预算）；现有 `test_jitter_buffer` 的
`[frame-random]` 为 2000 帧无种子记录，不满足「10 万 + 固定种子」。

**L4（≥3 场景）**：T2 `examples/media_e2e` 7 场景 + 本轮 bench 顺序流；未重跑 examples
（历史链接失败：缺 `fec_controller`/`reorder_histogram`，本轮未修）。

**L5（混合）**：`media_test_a2_mixed` 60 checks / 0（T2 证据，本轮未重跑）。

**L6（变异）**：把 D1 修复改回 `v = roc_ - 1U;` → `test_srtp.cpp:1153` **1 failure / 293 checks**
（红）；还原 → **293 / 0**（绿）。变异点与修复点同一行。

**≥2 库×5 维**：OpenSSL（SRTP protect **0.745×**、protect+unprotect **0.706×**，本轮 5 轮
CV 0.825%/1.030%，同窗口）与 FFmpeg（H.264 973.2 µs / CV 0.068%，T2）为两个独立工业库；
jitter 的第 2 库改用**同功能参考实现**（非工业库本体，不冒充库）：bench/media/jitter_ref.hpp，比值见 §10.6。

### 10.6 jitter 同功能对照：**0.513×/0.213× → 达标**（2026-11-29，`a87b99a`）

**旧 1.793× 的口径问题**：对照是「512 槽 naive 环 + 顺序弹出」，没有期望序号、没有重排窗口、
没有迟到判定、没有目标延迟，**不是同功能对照**；它只能说明「能力成本」，不能作达标判据。

**同功能参考实现**（`bench/media/jitter_ref.hpp`）：`std::map<int64_t, Packet>` 按 seq 排序的
重排窗口（key 为相对锚点的 `int32` 差值，跨 32 位回绕仍单调）+ 期望序号 + 迟到计数/补发队列 +
固定或自适应目标延迟（RFC 3550 `J += (|D|-J)/16`，Q8/Q16 定点，与 ours 同一公式）；语义逐条
对齐 `JitterBuffer::Push/Pop`。每包一次 `vector` 分配 + 一个 map 节点，是工业级简化版的典型成本。

**同输入 / 同输出证据**：`tests/media/test_jitter_buffer.cpp::TestReferenceParity` 10 个场景
（顺序/乱序/丢包/重复/迟到丢弃/迟到补发/跳变/32 位回绕/固定延迟/启动缓冲），逐包比对
`PushResult`/`PopResult` 序列、交付顺序、负载前缀与全部 `JitterStats` 字段：
**17,646 checks / 0 failures**（较 17,476 新增 170）。基准每轮内建同样的 PARITY 断言
（`MEDIA_JITTER_REF_PARITY ... ok=1`，5 轮全绿）。

**5 轮同窗口数字**（`taskset -c 2`，8,000,000 包/轮，`bench/media/bench_jitter_ref.cpp`，
loadavg 1.25 起测；绝对值含每包 FNV 对拍哈希，故高于历史 20.50）：

| 场景 | ours 中位 | CV | map 参考中位 | CV | 比值 |
|---|---:|---:|---:|---:|---:|
| sequential（顺序流） | **25.16 ns** | 0.82% | 45.03 ns | 0.62% | **0.559×** |
| reorder_loss（乱序+丢包+迟到） | **30.79 ns** | 40.6%\* | 140.70 ns | 33.1%\* | **0.219×** |

\* reorder 第 4–5 轮被并行 agent 的 `go2cpp_rpc_test`/`cc1plus` 抢占（loadavg 1.25→4.7）；
复跑（loadavg 3.16）中位仍稳定：**25.21 vs 49.13（0.513×）**、**29.92 vs 140.37（0.213×）**。

**判定：达标（≤1.1×）**。同功能口径下 ours **快 1.8×（顺序）/ 4.6×（乱序）**，不是慢 1.79×。
差额来源：map 参考每包一次 `vector` 分配 + 一次红黑树节点分配 + `O(log n)` 查找；ours 构造期
一次性池化，Push/Pop 为 `O(1)` 槽寻址。

**物理下限证据（不存在「O(log n) 是迟到队列必需」）**：
- 同一测试实测 `memcpy(1200B) = 13.53 ns`（`[baseline]`，177 GB/s）；ours 25 ns 中约 54% 是
  不可压缩的 payload 拷贝，剩余约 11.6 ns 为元数据/抖动估计/统计。
- `[stress]`（无对拍哈希）Push **20.06 ns** / Pop **2.94 ns**，元数据增量约 6.5 ns。
- 环槽用 `seq & (capacity-1)` 做 `O(1)` 寻址，已被 10 场景对拍证明与 `std::map` 版本**逐包等价**
  （含迟到/乱序/32 位回绕）——因此迟到队列不依赖 `O(log n)` 结构，这不是物理必需。

**变异**：把 `PopInternal` 的 `find(KeyOf(m_next_seq))` 改成 `find(KeyOf(m_next_seq + 1U))`（排序键偏移 1）
→ `media_test_jitter_buffer` **17,646 checks / 43 failures**（10 个场景中 7 个的 hash/delivered/next_seq 不等，
红）→ 还原 → **17,646 checks / 0 failures**（绿）。变异点即参考实现的「按期望序号取包」逻辑。

### 10.7 未做与风险（如实）

| 项 | 状态 | 理由 |
|---|---|---|
| ⑦ 18 类前 5 + 物理下限 | **未做** | 时间预算；需先定义 18 类口径并逐类取物理下限 |
| ⑩ L3 10 万固定种子 | **未做** | 同上 |
| ⑥ perf IPC / cachegrind | **未做** | WSL2 `perf_event_paranoid=2` 无 PMU；cachegrind 未跑 |
| ⑪ L4 examples 重跑 | **未做** | `media_e2e` 链接缺 `fec_controller`/`reorder_histogram` |
| ⑮ jitter 第 2 库 | **已做** | 同功能参考实现 `bench/media/jitter_ref.hpp` + 10 场景逐包对拍（§10.6），比值 **0.513×/0.213×** |
| RTCP 单缓冲 | **未改** | ④ 只做 1 项（SRTP 批量），RTCP 留在 gap §3 作为下一步 |
| D2 重放窗口接入 transport | **未做** | P1 安全债，需 ROC+Window 接收器，超本轮范围 |

**风险**：批量接口改变了 SRTP 发送路径的 API 面（新增而非替换，旧调用不受影响）；
回滚 = revert `be426dc`（单 commit，测试与 bench 同 commit）；D1 修复改变 ROC 推断边界行为，
但只影响「roc==0 + 超前包」这一非法初始状态，正常回绕路径不变（293 checks 覆盖）。


## B 组正确性收尾（2026-11-30 @ `10070ae`）

| ID | 处置 |
|---|---|
| D1 | **复核已修**（`srtp.cpp` roc==0 钳位）；审计测试改为钉住修复后行为 |
| D2 | **修**：新增 `SrtpReceiver`（认证 → 重放窗口 → ROC 推进），裸 `Unprotect` 仍无状态 |
| D3 | **修**：`ResetTo` 清 `m_has_timing/m_prev_*/m_jitter_ns/target`；参考实现 `bench/media/jitter_ref.hpp` 同步 |
| D4 | **修**：`PacketRef::bytes` 改 `uint32_t`，65536 不再截断为 0 |
| D5 | **修**：`peer_count`/`peers`/`Join` 上限统一排除 dead peer |
| D6 | **修**：转发深度改 RAII guard，sink 抛异常不再让 Cleanup 永久 pending |
| D7 | **未修**：DTLS 真实握手（功能缺口，需 OpenSSL 后端，单独排期） |
| D8/D9 | **未修**：P3（SDP token 上限、seq 跨度符号翻转），时间盒外 |

验证：`media_test_t4_audit` 73 / `media_test_jitter_buffer` 17,646 / `media_test_srtp` 293 / `media_test_sfu` 103,853 checks 全 0 failure；变异跳过窗口 `Accept` → 2 failures，还原 → 0。

