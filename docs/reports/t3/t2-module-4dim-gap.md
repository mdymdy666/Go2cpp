# T2 三模块四维缺口盘点（p2p / media / bento）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本），分支 `feat/isolated`，HEAD `d971e97`。
> 任务：按大任务 1 四维标准（`docs/longrun/00-master-plan.md:11-40`）核对 T2 新增能力，**只读**，不改代码/测试/矩阵。
> 标准：A 跨平台（Win 真实工作或能力位+文档）· B 测试增强（①≥1e6 ②≥10 万随机 ③≥3 场景 ④混合+变异）· C 性能（5 轮中位 CV<5% + 工业对照）· D 正确性（≥3 轮独立审查、无 P1）。
> 证据口径：矩阵 `30-module-matrix.md`（2026-11-27/28 重建）与模块报告（p2p/media/bento 均为 2026-11-17 旧巡检，`media.md:11`、`p2p.md:11`、`bento.md:13` 自认过期）**不含** T2 新增能力；T2 证据取自 `t2-2/3/4/5` 与 `task2-final-report-2026-11-28.md`。**不把「有测试」当「4 类齐全」**。

## 1. 结论（10 个维度缺口）

| 模块 | A | B | C | D | 缺口 |
|---|---|---|---|---|---|
| **p2p** | 🟡 公网 TURN 无 Win 能力位/测试 | ❌ TURN 公网 4 类不齐（①❌②❌③④🟡） | ❌ TURN 公网吞吐/对照缺 | ❌ TURN 协议合规审查 0 轮 | **4/4 维有缺** |
| **media** | 🟡 DTLS/ffmpeg 能力位未文档化 | ❌ DTLS/video/RTCP 均 2/4 | ❌ DTLS/video 无 5 轮 CV/对照 | ❌ DTLS 安全/编解码审查 0 轮 | **4/4 维有缺** |
| **bento** | ✅ 45/47 passed | 🟡 BWE 无 4 类专项 | 🟡 BWE 无 5 轮 CV | ✅ 4 轮审查 | **2/4 维部分缺** |

- **缺 B/C/D 的模块**：p2p（三项全缺，均指 T2 公网 TURN）、media（三项全缺，指 DTLS/视频/RTCP）。
- bento 的 A/D 齐（`bento-windows-ctest-2026-11-28.md:22-30` 45 passed/2 设计内 SKIP；`audit-bento-r1..r4` 4 轮），缺 B/C 的 **BWE-GCC 专项**（帧编解码已有 4/4 + 5 轮 CV）。
- 矩阵三模块四维 ✅ 是旧证据：`media.md:19` 仍写 SRTP **10.964×**（实为 0.735×，`audit-media-r3.md:7` 亦称历史数字未复跑），`30-module-matrix.md:30` 同；p2p/bento 模块报告为 2026-11-17 巡检，未含 DTLS/video/公网 TURN。

## 2. p2p（T2 = 公网 TURN）

| 维度 | 已有 | 缺失（最小补做 / 工作量） |
|---|---|---|
| A | Win `p2p_test_*` 11 passed + 1 skipped（`windows-capability-bits:42`）；本地 TURN 测试在 Win 跑 | 公网 TURN 能力位与 Win 行为未文档化（需外部 coturn，测试不可自动）→ 在 `windows-capability-bits` p2p 段加 2 行「公网 TURN 需外部服务器，Win 不注册」**S** |
| B | 本地 TURN：`test_turn_allocate` 972 行/254 checks、`test_turn_permission` 1018 行/246 checks；p2p 既有 4/4（`b-phase-gap-matrix:33`） | 公网 TURN：①无（探针仅 19 B，`t2-3:36`）②无（无随机）③🟡（allocate/refresh/release + permission/send/recv + 未授权，全在 `/tmp` 手动、单一拓扑）④🟡（2 处变异红绿，无并发/慢/断连）→ 把 `t2-3` 探针固化为 `tests/p2p` 可选用例（`GO2CPP_TURN_PUBLIC=1` 才跑，默认 SKIP）+ 1 万包中继吞吐 + 100 次随机 payload + 断连/超时混合；**M** |
| C | 本地 TURN 中继 5 轮 CV **2.405%**（`p2p.md:145`）；STUN 对照 1.054×（`t2-4:27`） | 公网 coturn 中继吞吐 5 轮 CV **无**；coturn 对照仅 `turnutils_uclient` 20/20 功能（`t2-3:5`，非性能）→ 公网 5 轮 × 1 万包吞吐 + 同窗口 coturn uclient 对照；**M** |
| D | p2p 3 轮审查（r1–r3），P1=0 | 公网 TURN 协议合规（RFC 5766：401 学习、438 轮换、ChannelBind）**0 轮独立审查**；r3 自认未读 TURN over TCP/TLS、nonce 438（`audit-p2p-r3.md:25`）；T2-3 是缺陷修复报告非审查 → 1 轮专项审查（RFC 5766 §4/§5/§11 逐条 + T2-3 修复回归），再 2 轮达 3 轮；**L** |

## 3. media（T2 = DTLS 1.2 / video codec / RTCP）

| 维度 | 已有 | 缺失（最小补做 / 工作量） |
|---|---|---|
| A | Win `media_*` 17 条 passed（`windows-capability-bits:26`）；无 OpenSSL 时保留 null 后端、无 libavcodec 时 video_codec 为桩（`Go2CppMedia.cmake:72-82,154-161,279-283`） | Win 能力位文档未写 **OpenSSL/DTLS**（`dtls_handshake` 在无 OpenSSL 时不注册，故 Win 17 条不含它）与 **ffmpeg**（video_codec SKIP）；`task2-final:70` 自认 media PUBLIC 链 OpenSSL 无回退 → 能力位文档 + 回退策略各 **S** |
| B | DTLS 握手 91 checks（PSK/证书/错误 PSK/篡改/指纹，`task2-completion-audit:83`）；video 344 checks（4 后端 PSNR，`t2-2:31-38`）；RTCP 271 checks（1e5 NACK，`tests/media/test_rtcp.cpp:29,1230`） | DTLS：①❌②❌③✅（5 场景）④🟡（1 变异）→ 1e3 次握手 + 100 组随机 PSK/证书 + 20 并发/断连/坏 MAC 混合；**M**。video：①❌（10 帧×4）②❌（固定渐变帧）③🟡（4 后端同一合成场景）④🟡（1 变异）→ 1e4 帧/后端 + 随机噪声帧 + 慢解码/丢包/切分辨率混合；**M**。RTCP：①❌（1e5<1e6）②🟡（1e5 包 1% 丢包）③✅（SR/RR/SDES/BYE/NACK）④❌（无混合/变异）→ 1e6 + 混合 1 个；**M** |
| C | SRTP 0.735× vs OpenSSL（5 轮，`audit-media-r3:7` 引 c44） | DTLS 握手延迟 5 轮 CV **无**；video 编码/解码 ns/帧 5 轮 CV **无**；工业对照 **无**（T2-2 只做 PSNR 质量；libx264/libvpx 是 vcodec 实现本身，需对 ffmpeg/x264 CLI 端到端才有意义）→ DTLS 1e3 次握手 5 轮 + video 1e4 帧 5 轮 + ffmpeg CLI 同窗口对照；**M** |
| D | media 3 轮（r1–r3，P1 清零） | **DTLS 安全审计 0 轮**：r3 明说「DTLS-SRTP 未读、真实 DTLS 未验证」（`audit-media-r3.md:19`），而 `dtls_openssl.cpp` 706 行是 T2-1 之后新增；**编解码正确性审查 0 轮**（T2-2 只有功能+变异）；RTCP 合规未单列 → DTLS 安全专项（证书校验/指纹/重放/降级/密钥导出）+ 编解码正确性审查各 1 轮，再补 1 轮对抗；**L** |

## 4. bento（T2 相关 = BWE-GCC / frame）

| 维度 | 已有 | 缺失 |
|---|---|---|
| A | ✅ Win ctest 47 注册：45 passed / 0 failed / 2 设计内 SKIP（`bento-windows-ctest:22-30`） | 无 |
| B | ✅ 模块 4/4：2,807,120 checks、10 万随机帧/包、5 场景、混合 10 连跑（`b-phase-gap-matrix:13`）；`test_bwe_gcc.cpp` 有功能用例 | BWE 专项无 ①1e6 反馈包 ②10 万随机丢包/延迟序列 ③3 场景（稳定/阶梯/弱网）④混合（并发流+断连+反馈丢失）→ 在 `test_bwe_gcc.cpp` 扩 4 类；**M** |
| C | frame encode/decode 5 轮 CV **4.700% / 3.910%**（`c45-cv:11-12`），protobuf 对照 2.68×/2.52×；BWE 有 `go2cpp_bwe_gcc` 库（`Go2CppBento.cmake:121-128`） | BWE 目标码率收敛无 5 轮 CV、无对照（WebRTC GCC 无库，可用日志回放对照）→ **M** |
| D | ✅ 4 轮（r1–r4，P0/P1=0，38/44 TU，`30-module-matrix:14`），r4 含 bwe 引用 | BWE 专项未单列（可并入 r4 口径，不单独计缺口） |

## 5. 裁剪建议（最小依赖闭包）

> 依据 `docs/plans/module-split-plan.md:34-44` §2.0.1 + 实际 `grep go2cpp/<mod>/` 与 `module-dependency-map.md:49-57`；**闭包表 media 行已过时**。

| 模块 | §2.0.1 闭包表 | 实际依赖（include 计数 + CMake 链接） | 裁剪建议 |
|---|---|---|---|
| **p2p** | 未列 | 自身 45；platform 17、hash 5、network 1、encoding 1；CMake：`go2cpp_p2p`→hash+platform（`dependency-map:57`） | 最小闭包 = **p2p + platform + hash + error**（platform 传递 error）；network/encoding 仅零星头引用需核实后可去。**不建议**带 concurrency（源码 0 引用） |
| **media** | error、frame（RTP）、concurrency（jitter） | 自身 69；platform 6、bento 5、error 4、hash 3、tools 2、p2p 1（`signaling.hpp:65` candidate）、config 1；CMake：`go2cpp_media`→hash+media_bento_core+p2p（`dependency-map:49-50`）；bento_core→fec_controller+reorder_histogram（net 模块） | 闭包表**应改为**：media + p2p + hash + platform + media_bento_core（fec_controller+reorder_histogram）+ error/tools/config；**frame 零引用、concurrency 零引用** → 勿带；可选 OpenSSL（DTLS）与 libavcodec（video）是**外部**依赖，裁剪项目须显式开关 |
| **bento** | 未列 | 自身 102；platform 40、network 21、encoding 8、tools 7、error 5、hash 5、os 3、net 2、config 2、concurrency 1（omni_server）；CMake：`go2cpp_bento`→fec_controller+hash+platform+reorder_histogram（`dependency-map:9`） | 最小闭包 = **bento + platform + hash + fec_controller + reorder_histogram**；network/encoding/tools 属 http/keystore/ws 子库，按子库裁；os 仅 app 子库 |

- 结论：三模块均可独立裁剪，但 **media 必须带 p2p 与 bento_core**（比 §2.0.1 表更大），**p2p 最干净**（platform+hash+error）。裁剪前须用 `grep -r "go2cpp/p2p\|go2cpp/bento" src/media` 复核，勿照旧表带 frame。

## 6. 未做 / 风险

- **未做**：未构建、未跑测试/bench、未改矩阵与代码；所有「已有」数字转引报告并保留其时点（T2 报告 @`2bf3f05`/`f1edeeb`，模块报告 @2026-11-17）。
- **风险**：①`t2-3` 公网证据依赖外部服务器 `8.148.80.173`，不可复跑时只能算一次性实测；②`bento.md` 与 `b-phase-gap-matrix` 的 B 类数字（2.8M checks）未在 T2 后复跑；③Windows 证据来自 `windows-capability-bits`/`bento-windows-ctest`，两报告均基于 E: 快照构建；④media 模块报告 `media.md:11` 已声明被 v2 组报告取代，本次未逐条复核其 542,359 checks。
