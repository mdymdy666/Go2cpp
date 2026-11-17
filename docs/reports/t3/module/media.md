# T3 模块审查：media（三阶段重做版）

- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本；`ls src/media include/go2cpp/media` 已确认 26 个 `.cpp` + 25 个 `.hpp`）
- **分支 / HEAD**：`feat/isolated` / `77ba83b`（审查期间 `git log -1` 未变化）
- **审查时间**：2026-11-17 19:40–21:20（Asia/Shanghai）
- **构建**：`.build-t3-media`（`cmake -B .build-t3-media -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_MEDIA=ON -DGO2CPP_WITH_TLS=OFF`），配置结果：`Media pipeline: X11 capture ON` / `SDL2 render ON` / `tests ON (17 targets)` / `ON`
- **只读范围**：`src/media/**`、`include/go2cpp/media/**` 未改动（`git status` 只有 docs 与 examples 构建目录）
- **写入范围**：本报告、`docs/modules/{webrtc-media,media-audio,jitter-degradation,sfu-signaling}.md`；未 commit（`git status` 里 `app-framework.md` 的改动来自并行 agent，不属于本任务）
- **环境校正（重要）**：任务预设「WSL 无 X11/音频」**与本机实测不符**——`DISPLAY=:0`、WSLg X11 可用（`media_test_capture` 的 `x11-shm` 采集成功），PulseAudio 可用（`parec` 5 包 / `pacat` 20 帧 smoke 通过），ALSA CLI 缺失。因此采集/渲染/音频路径按「可跑/部分可跑」如实记录，见 §3.3。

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
| `media_test_transport` | 281 | `media_test_jitter_buffer` | 17,476 |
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
