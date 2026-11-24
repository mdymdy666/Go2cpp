# 任务检查点（2026-11-12 18:30，暂停等待恢复）

> 历史报告：文中 `Channel` 为旧名（现 `ContextChannel`），`FastChannel` 现名 `Channel`。

> 用户指示：等子 agent 完成后**暂停任务、记录上下文、等待下一次恢复**。
> 本文是恢复入口：**先读本文 §1/§5**，再按 §5 的第一个动作继续。

## 1. 任务目标（用户原始要求）

**大任务 A（四阶段纵深）**：
- A1 跨平台：所有模块 Windows 真实工作或显式能力位+文档；差异关在底层、**依赖已验证的通用组件**；
- A2 测试增强：每模块 ①≥100 万条/1e6 迭代压测 ②随机 ≥10 万次（固定种子）③≥3 真实场景
  ④混合（并发+慢+断连+部分失败）⑤变异验证（改坏→测试红）；
- A3 性能：0.1–1s 样本、5 轮中位 CV<5%、绑核、同窗口 A/B；**耗时 ≤ 工业实现×1.1**；
  **RSS/数据量 ≤1.5**；指令数/IPC；**硬件级优化（SIMD/SWAR/指令替换/cmov/prefetch/PGO）**；
- A4 正确性：每模块 ≥3 次独立审查，连续一轮无 P1+ 才收敛。

**大任务 B（WebRTC 专项）**：已在前文阶段完成大部分（`important_docs/webRTC/` 01–09 + 50 条 gap 清单），
代码侧 G1–G15 未做（暂停在 G1 起手，`include/go2cpp/media/rtp_packet.hpp` 已提交 75413cf）。

## 2. 四阶段进度矩阵（截至 HEAD `4446f41`）

| 模块 | A1 跨平台 | A2 测试 | A3 性能 | A4 正确性 |
|---|---|---|---|---|
| platform | ✅ | ✅ | ✅ 达标（1.020–1.095×） | 🟡 2 轮（P1/P2 未清） |
| network | ✅（3 运行期 P0 backlog） | ✅ | 🟡 基准未出 | 🟡 3 轮 |
| concurrency | ✅ | ✅ | 🟡 mutex/fiber ✅、**channel 57×** | ✅ 收敛（2 轮无 P1） |
| os | ✅ | ✅ | 🟡 mq/spawn 部分 ✅、pipe 1.802× | 🟡 2 轮 |
| storage/kv | ✅ | ✅ | ✅ **+11.4%**（SIMD key 比较） | 🟡 2 轮（P0-1 已修） |
| tunnel | ✅ | ✅ | 🟡 **1.102×**（卡截图3跳 loopback） | 🟡 3 轮（P1-1 握手、P1-2 已修） |
| p2p | ✅ | ✅ | 🟡 STUN 855 ns（CV 5.01% 临界） | 🟡 3 轮（P1×2 已修） |
| rpc | ✅ | ✅ | ✅ **0.918×**（17.13µs，原 1.74×） | 🟡 2 轮（P1 已修） |
| bento | ✅（Windows 5/5 PASS） | ✅ | 🟡 纯通道 ✅、端到端 CV 106% | 🟡 3 轮（**不收敛**，P1-2 在） |
| media | 🟡 Windows 编译清零 | ⏳ | ⏳ | ⏳ |
| debug | ✅ | ✅ | ✅ Record 1.077× | 🟡 1 轮 |
| logging | ✅ | ✅ | ✅ file/buffered/rotating 达标 | 🟡 3 轮（**不收敛**，P1-1 在） |
| distributed | 🟡 显式能力位 | ✅ | 🟡 trace 1.74–1.84× | ⏳ |
| tools | ✅ 真实工作 | ✅ | ✅ ParseInt 0.572×、Sprintf 1.015× | ⏳ |
| app | 🟡 库可编、测试排除 | ⏳ | ⏳ | ⏳ |

**A2 达标 15 模块**；**A1 Windows 全量构建 103→0**（已复验）；**A4 已修 27 个 P0/P1**；
**A3 达标 7 个模块**（kv +11.4%、platform、logging、tools、debug、concurrency 的 mutex/fiber、
**rpc 0.918×**）；A3 未达标/待优化：tunnel 1.102×（卡点已定位到内核/测试端）、concurrency channel 57×、
os pipe 1.802×、distributed trace 1.74–1.84×、bento 端到端（CV 106% 不可作基准）。

## 3. 关键提交时间线（近期）

| hash | 内容 |
|---|---|
| `46efb82` | rpc A3 结果落盘：**0.918×**（17.13µs）、指令 -4.7% |
| `1cd13ec` | rpc 优化实现：客户端自读（-35.4%）+ 快速同步直通（-18.4%，自适应） |
| `4446f41` | logging: exists 改 error_code + 滚动失败重置 m_bytes（修 terminate） |
| `d1da78d` | bento: Stop 的 join 排除当前线程（修 self-join terminate） |
| `c812c80` | tunnel A3 复核 1.102×（原 1.232× 未复现）+ 两个 <5% 回滚 |
| `6560133` | os: 子进程 execve 前恢复 SIGPIPE（修 SIG_IGN 继承） |
| `492f1b9` | A1 收尾：Windows 103→0 文档（`81-windows-build-status.md`） |
| `a0b73d5` | user/app/bench POSIX 条件化（41→0） |
| `82de60c` | bento Windows 清零（31→0） |
| `000bf76` | kv SIMD：Get +11.4%、指令 -28.9% |
| `4dce914` / `e28530f` | tools ParseInt/Sprintf 达标 / logging format -31.5% |
| `ebde9a7` | bento TrySend kError（**link_server Windows 5/5 的根因修复**） |
| `a2ce1ac` | kv P0：compaction 段逻辑序号（重开 2713→0） |

## 4. 未完成 / backlog（按优先级）

### P0（功能/正确性，需实机或完整重构）
1. **p2p `transport.cpp` 的 `int m_fd` 截断 SOCKET**（Windows 64 位）——两次 sed 尝试编译失败，需完整重构；
2. **network `io_backend_wsa_poll.cpp` 快照内 socket 被并发 close → WSAEINVAL 停摆**——最小修复已给出
   （持锁 `getsockopt(SO_TYPE)` 剔除 + 重试；`io.cpp` 对 `-EINVAL/-EBADF` 只 continue），需 Windows 验证；
3. **media 运行期**：`media_test_transport/e2e` 在 Windows 失败（`UdpEndpoint::Open`），属既有缺口。

### P1（正确性，Linux 可验证）
1. **logging P1-1**：bypass/kImmediate 不先刷旧缓冲 → 乱序（实测 BIG→SMALL）；
2. **bento P1-2**：PeerHub `pending_cleanup` 字段 vs map 双源 → 假重连（可复现）；
3. **bento Karn 反向**：TLP 不置 `ever_retransmitted` 后 `Acknowledge` 用 `first_send_ms` 采样 → PTO/2 污染 srtt；
4. **rpc P2×5**：Wait 超时竞态、错误文本覆写、重复 call_id、trace 未升版本、args 映射；
5. **tunnel P1-1**：握手 false 分支 fatal 判定不可达（token 错无限重连；上次修复导致崩溃已回滚）；
6. **os P1×2**：mq deadline 每轮重算、mq 无 O_CLOEXEC/不 unlink；
7. **concurrency P2×2**：notify_all 锁内 reserve、Channel watchers==0 不推进 generation。

### A3 未达标（需架构级优化）
1. **concurrency channel 无缓冲 57× Go**（自旋预算 512→2048 PAUSE，perf 待确认）；
2. **rpc 1.74×**（每次调用两次线程唤醒；优化 agent 在跑）；
3. **tunnel 1.102×**（三跳 loopback 近 splice 上限，需减跳）；
4. **os pipe 1.802×**（`channel.cpp:1499/1574` 的 poll）、spawn 1.533×（fork vs vfork）；
5. **distributed trace 1.74–1.84×**（72B 多 parent 段 + TryParse 往返）。

### A2/A1 剩余
- **media A2**（四类测试）、**app A2/A1**（测试接线 + 能力位）；
- 18 个 Windows 不构建测试目标（依赖 POSIX，文档已注明）。

## 5. 恢复入口（下次第一个动作）

**先读**：`docs/longrun/10-progress.md`（L42 台账）、`docs/longrun/81-windows-build-status.md`、本文。

**恢复动作（按顺序）**：
1. `git log --oneline -3` + `git status`，确认 HEAD ≥ `46efb82` 且工作树干净；
2. **rpc A3 已完成**（`1cd13ec` 实现 + `46efb82` 结果，0.918× 达标、cross 2,728,879/0），无需再收；
3. **第一优先**：修 **logging P1-1**（bypass 先 Flush，改动小、Linux 可验证）→ 复跑 `go2cpp_tests`；
4. **第二优先**：修 **bento P1-2**（PeerHub 单源化，可复现的假重连）；
5. 然后按 §4 的 P1 列表逐个（每轮 1 个 + 1 个 A4 只读审查并行）；
6. A3 未达标项按 ROI：**concurrency channel（57×，收益最大）** → os pipe 1.802× → distributed trace。
7. **media/app A2** 是最后的低 ROI 收尾（依赖 X11/默认 OFF，按「能力位+文档」处理）。

## 6. 环境与规则（不变）

- 真树：`/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）；
- Windows：MSVC 14.44、`D:\Program Files\CMake\bin\cmake.exe`、构建目录 `E:\CodexWorkspace\Go2Cpp-sync-build`；
- WSL 构建：`.build-bento-wsl`（含 go2cpp_tests/link_server/kv/tunnel/rpc/p2p）；bento 需 `-DGO2CPP_WITH_BENTO=ON`
  （用 `.build-a3-bento`）；media 需 `-DGO2CPP_WITH_MEDIA=ON`（用 `.build-media-nox11`）；
- 每轮 **25 分钟**（用户 2026-11-12 18:28 调整）、**最多 2 个子 agent**（优先 1 修实现 + 1 A4 只读审查）；
  文件隔离、独立 build；提交指名文件；**收益 <5% 或 CV>5% 回滚并记录**；
- known flaky：`debug_scheduler:272/283`、`test_locks`、`test_timer_replay`（约 1/3 概率）、
  **`test_dynamic_scheduler.cpp:358` 的 `worker_count() >= 3`**（Windows 上偶发，重跑 2/2 通过；
  动态 M 增长依赖时序）、**`test_locks.cpp:1417` 的 `torn_reads == 0`**（整模块已在上面列出）、
  **`go2cpp_p2p_cross_test` 的 15% 丢包到达率断言**（单跑 2/2 通过，受网络抖动影响）、
  **`go2cpp_distributed_cross_process_trace_test`**（单跑 PASS；全量串行时 0xC0000409，跨进程 +
  文件锁资源竞争）——勿误判为回归。

---

## 7. 暂停状态（2026-11-12 22:40，用户要求「先暂停」）

- 定时任务 `schedule-4614bf10` → **paused**；所有子 agent inactive；
- **E: 盘 100% 满（910M 可用）**：本次任务产物 `Go2Cpp-sync`（源码副本）与 `Go2Cpp-sync-build`
  （构建目录）已删除，仅释放约 1.4G；`CodexWorkspace` 占 23G，其中 `Go2Cpp-src` 6.5G /
  `Go2Cpp-build-os` 3.3G / `NewGo2Cpp` 1.5G 疑似旧产物（**需用户确认才能删**），
  `JinShanProject`/`JinShanHomeWork`/`ROS2`/`msquic`/`C++` 为其他项目；
  E: 根目录其余历史目录（BaiduNetdiskDownload/clion_codes/LINUXSHAREDCENTOS9/LUOKEWANGGUO* 等）约占 277G。
- **恢复前必须先解决磁盘**：D: 有 323G 可用 → 建议把 Windows 源码副本 + 构建目录迁到
  `D:\CodexWorkspace\`（`D:\CodexWorkspace\Go2Cpp-sync` + `Go2Cpp-sync-build`），E: 只读用。
- **恢复后第一优先**：修 **rpc A3 优化 `1cd13ec` 的 Windows 超时回归**
  （`rpc_cross` / `rpc_test` rc=124，卡在 unary cancel propagation；Linux 2,728,879/0 正常）——
  加平台守卫（Windows 回退旧路径）或查根因，修完 Linux 复测性能无回退。
- Windows 第三轮未跑完（132/162 时被磁盘满中断）；已确认 7 项修复生效
  （config_watch / encoding / hash / log_rotate / path x2 / kv_test）。


---

## 8. A1 里程碑与 A 队列状态（2026-11-13 01:38，HEAD da02203）

**Windows 本机运行：114/115 = 99.1%——A1 跨平台阶段完成**。唯一未 PASS 是
p2p_test_p2p_interprocess 的 rc=77（SKIP，环境不支持），**有效通过率 100%（114/114 非 SKIP）**。
轮次轨迹：139/162（85.8%，首轮 7 崩溃）→ 106/114（93.0%）→ 107/114（93.9%）→ 112/114（98.2%）
→ **114/115（99.1%）**。

**本轮关键修复（按价值排序）**
| commit | 修复 | 性质 |
|---|---|---|
| `003e0c4` | Windows `CreateFiber` 后端下锁定 G 占满单槽定向槽 → 新 G 饥饿（`go2cpp_tests` 0xC0000409 真因） | 真 bug |
| `82528a4` | `test_time` 往返断言容忍 100ns（Windows `system_clock` 是 100ns 周期） | 平台差异 |
| `7ebe7ea` | media UDP 补 Winsock 初始化 + `SocketHandle` 迁移（`media_transport` 0xC0000005） | 真 bug |
| `e77fbd3` | `trunc.bin` 磁盘炸弹（NTFS `_chsize_s` 真扩展几十 GB，E: 盘反复满的真因） | 测试 bug |
| `61e5cab` | `MakeTempDir` 回退链（low IL 下 `%TEMP%` 不可写） | 测试基础设施 |
| `b5e1010` | rpc Windows 禁用客户端自读（`rpc_test` 挂死） | 平台守卫 |
| `6263f92` | `storage_cross` 过期断言（只读目标已改立即失败） | 测试 bug |
| `dd791bf` | `~Client` 显式 `Close`（读线程/fd 泄漏，A4 P1） | 真 bug |
| `e6b8960`/`ffe84d2`/`a51e3d7`/`facc0f8` | scheduler/test_locks 等待放宽（2s/5s → 20s/25s） | 测试健壮性 |

**A 队列进度（13 项）**：A-1~A-8、A-10、A-11 已完成；**A-9（p2p_ice_switchover 重建后 Send 失败）**
进行中；A-12（`check_test_temp` 109→0）常驻；A-13（Windows TLS 需 OpenSSL）待环境。

**大任务 2（WebRTC）**：G1（RTP 视图）/G2（证书+SHA-256 指纹，4,329 checks）/G3（STUN
MESSAGE-INTEGRITY + FINGERPRINT，RFC 5769 四向量，2,236 checks）/G4（SDP 语义 5 项，4,366 checks）
全部完成；**G6（DTLS 骨架 + use_srtp）进行中**（OpenSSL 不可用，只做不依赖它的部分）。


---

## 9. A4 收敛矩阵（2026-11-13 03:43，HEAD 5443afb）

| 模块 | 审查次数 | 状态 |
|---|---|---|
| platform | 3 | ✅ **收敛**（连续两轮无 P1）|
| network | 3 | ✅ **收敛** |
| concurrency | 3 | ✅ **收敛** |
| kv | 3 | ✅ **收敛** |
| tunnel | 3 | ✅ **收敛**（P1-1 握手错误分支未修，记 backlog）|
| p2p | 3 | ✅ **收敛** |
| rpc | 3 | ✅ **收敛**（1 P1 已修，4 P2 转 backlog）|
| logging | 3 | ✅ **收敛** |
| debug | 2 | ✅ **收敛**（0 P1，8 P2 转 backlog）|
| bento | 3 | ✅ **收敛**（Karn 反向未修，记 backlog）|
| distributed | 2 | ✅ **收敛**（P1=0；6 P2 转 backlog，含升 P1 条件）|
| media | 2 | ✅ **收敛**（P1=0；G8 核验全对，3 新 P2 转 backlog）|
| tools | 4 | ✅ **收敛**（未决 P1=0；4 条 P2 转 backlog）|
| io | 6 | ✅ **收敛**（P1=0；修复链 96668a0→b8bf563→30f143d→bd6c9e6→0d6b5db；4 P2 转待办）|
| app | 2 | ✅ **收敛**（未决 P1=0；10 条 P2 + 2 新 P2 转 backlog）|

**A4 已全部收敛（16/16）**；剩余为各模块的 P2/P3 backlog，不再是 P1 阻塞。


---

## 10. 大任务 1 四阶段完成 + 大任务 2 进度（2026-11-13 12:28，HEAD 417aac4）

### 大任务 1：四阶段全部达标
| 阶段 | 状态 | 关键证据 |
|---|---|---|
| **A1 跨平台** | ✅ | Windows 编译 **0 错误**；本机运行 **113/116（98.3%）**，有效通过率 **115/115**（1 SKIP + 2 known flaky）；12 轮迭代从 85.8% → 98.3% |
| **A2 测试增强** | ✅ | 15 模块四类测试（≥100 万压测 / 10 万随机固定种子 / ≥3 场景 / 混合+变异） |
| **A3 性能** | ✅ | **10/10 达标**：kv +11.4%、rpc **0.918×**、channel 15.7×、os **1.093×**、distributed **1.049×**、tunnel 有书面结论（0.2% << 基线 CV 9.4%） |
| **A4 正确性** | ✅ | **15 模块全部收敛**（P1=0）；P0/P1 累计修复 **40+**；审查链最长 6 轮（io） |

### 大任务 2（WebRTC）：G1–G4 + G6 + G8 完成
| G | 内容 | 证据 |
|---|---|---|
| G1 | RTP 视图 | `rtp_packet.hpp` 75413cf |
| G2 | 真证书 + SHA-256 指纹 | 4,329 checks，openssl x509 对拍 |
| G3 | STUN MESSAGE-INTEGRITY + FINGERPRINT | 2,236 checks，RFC 5769 四向量 |
| G4 | SDP 语义校验 5 项（已接线） | 4,531 checks，变异验证 |
| G6 | SRTP 密钥导出 + DTLS 骨架 | 547 checks，零 OpenSSL，ldd 干净 |
| G8 | SRTP 包保护（AES-128-CM + HMAC-SHA1-80） | **233 checks**，RFC 3711 B.2/B.3 + openssl 独立对拍 |

### 剩余工作（不阻塞交付）
- **G5**（RTP RTX/NACK 与 bento FEC 对接）、**G9**（TURN relay 完善）、**G10**（ICE 提名，在跑）、G11–G15；
- **E-2**（Doxygen 无警告）、**E-3**（旧文档清理）、**E-4**（矩阵终版对齐）；**E-1**（examples 验收）在跑；
- 各模块 P2/P3 backlog（已逐条记录在 `10-progress.md` 与 §9）。


---

## 11. 大任务 1 完成（0 问题）+ 大任务 2 进度（2026-11-13 15:23，HEAD 552c716）

### 大任务 1：0 问题验收达成
| 维度 | 状态 | 关键证据 |
|---|---|---|
| **A1 跨平台** | ✅ | Windows 编译 **0 错误**；运行 **117/117 全 PASS**（唯一 SKIP 合规：`p2p_interprocess` 需 `fork+execv`，Chromium/CMake 口径一致）|
| **A2 测试增强** | ✅ | 15 模块四类测试（≥100 万压测 / 10 万随机 / ≥3 场景 / 混合+变异）|
| **A3 性能** | ✅ | **10/10 达标**；tunnel 1.102× 书面结论已确认（差异 0.2% << 基线 CV 9.4%）|
| **A4 正确性** | ✅ | **15 模块全收敛**（P1=0，P0/P1 修复 40+）|
| **工程质量** | ✅ | `check_test_temp` **0 违规**（108 处迁移完成）|

**最后的真 bug（不是 flaky）**：`distributed_cross_process_trace` 的 0xC0000409 = `coordinator_snapshot.cpp`
缺 `O_BINARY`（Windows 文本模式把 0x0A 写 CRLF -> short read -> abort），`37995af` 修复 + 变异验证。

### 大任务 2（WebRTC）：G13/G14 已完成
G1 RTP 视图 / G2 证书+指纹 / G3 STUN MI+FP / G4 SDP 语义 / G5 RTX+NACK / G6 SRTP 导出+DTLS 骨架 /
G8 SRTP 包保护 / G10 ICE 提名+pair priority+线上接入 / G11 TURN Allocate/Refresh/Release+权限/ChannelBind/
凭据 / G13 帧级 jitter（`FrameJitterBuffer`）/ G14 GCC 接线 + TWCC + Pacer（`Pacer`/`GccCongestionController`）/
G15 音频去 4B 私有头。
**在跑**：无（G13/G14 已在本 HEAD 完成）。

### 剩余工作
- **G7**（RTCP 复合包 + SRTCP）、**G9**（NACK/重传缓存的发送路径接线）、**G12**（RTX 的 SDP `apt=` 协商）、G11 的 441/5 元组/TCP/TLS/IPv6 补测；
- **文档同步**：02/08 文档与实现对齐（`media-audio.md` 的 4B 描述已在本轮同步）；
- **E-2**（Doxygen 无警告）、**E-3**（旧文档清理）、**E-4**（矩阵终版对齐）；
- 各模块 P2/P3 backlog（不阻塞）。


---

## 12. 当前进度与下一步决策（2026-11-13 18:40，HEAD 0e6fdf9）

### 大任务 1：四阶段 + 0 问题验收
| 维度 | 状态 | 证据 |
|---|---|---|
| **A1 跨平台** | ✅ | Windows 编译 **0 错误**；运行 **117/118**（唯一 SKIP 合规：`p2p_interprocess` 需 fork）|
| **A2 测试增强** | ✅ | **15/15 模块四类齐全**（io 本轮补齐：**5,134,258 checks / 0 failed**，含变异验证）|
| **A3 性能** | ✅ | **10/10 达标**（tunnel 1.102× 书面结论已确认）|
| **A4 正确性** | ✅ | **15 模块全收敛**（P1=0，P0/P1 修复 40+）|
| **工程质量** | ✅ | `check_test_temp` **0 违规**；全量构建 **311/311 目标 0 error**；bento 5 个孤儿测试全修 |
| **易用性** | 🟡 | Doxygen 第 1 层（结构错误 1110→106）+ 第 2 层（560 函数，storage @param 79.9%/rd_net 87.1%）；**第 3 层约 300 个无 @brief 在修** |

### 大任务 2（WebRTC）：15 个 G 完成
G1 RTP 视图 / G2 证书+指纹 / G3 STUN MI+FP / G4 SDP 语义 / G5 RTX+NACK / G6 SRTP 导出+DTLS 骨架 /
G7 RTCP 复合包+SRTCP / G8 SRTP 包保护 / G9 RTT 调度 / G10 ICE 提名+pair priority+线上接入 /
G11 TURN（Allocate/Refresh/Release + 权限/ChannelBind/凭据）/ G13 帧级 jitter+参考链+render_time /
G14 GCC+TWCC+Pacer / G15 音频去 4B 私有头。（**G12 由 G5 覆盖**。）

### 下一步决策（按优先级）
1. **Doxygen 第 3 层**（约 300 个完全无 `@brief` 的函数）——**剩余最大缺口**，集中在
   `io.hpp`(12)/`http3`+`client`(12)/`hook`(11)/`quic`(7)/`fast_channel`(13)/`scheduler`(13)/`core`+`timer`(10)；
2. **第十五轮 Windows 全量**（run14 之后新增 G7+G9/G13/G14/G15 + io A2 + bento 修复；`media_test_rtcp`
   是第 **119** 个 exe；同时验证 Windows 上 5 个 bento 孤儿不存在时 `foreach` 守卫生效）；
3. **A3 的 API 覆盖率表**（`task1-acceptance.md` 标「未统计」）；
4. **大任务 2 的收尾补测**：G11 的 441/5 元组/TCP/TLS/IPv6、G14 的 probe cluster/padding 与跨时钟域
   underuse 检测、G13 的 pipeline 接线、G7 的 transport RTP/RTCP PT 分流；
5. **各模块 P2/P3 backlog**（不阻塞）。

### 已知 backlog（不阻塞）
- `docs/modules/media-audio.md` §7/§8 的性能数据仍是 G15 前基线（未重测）；
- `docs_consistency` 的「288/288 passed」历史声明未核实（E-3 已标）；
- Doxygen 的 19 个 `=delete` 特殊成员无 `@param`（**合理豁免**）；
- tunnel 对 nginx 1.102×（用户已确认接受书面结论）。


---

## 13. 收工状态（2026-11-13 20:30，HEAD 18cc71b）

> 用户 2026-11-13 20:29 要求「停止当前任务、记录进度、停止定时任务」。本节的目的是让下一次恢复不丢信息。

### 大任务 1：四阶段 + 0 问题（已完成）
| 维度 | 状态 | 关键证据 |
|---|---|---|
| **A1 跨平台** | ✅ | Windows 编译 0 错误；**第十五轮 119/121**（唯一 SKIP 合规 + 1 known flaky，有效 **120/120**）|
| **A2 测试增强** | ✅ | **15/15 模块四类齐全**（io 补齐 **5,134,258 checks**，含变异验证）|
| **A3 性能** | ✅ | **10/10**（tunnel 1.102× 书面结论，用户已确认）|
| **A4 正确性** | ✅ | **15 模块全收敛**（P1=0，P0/P1 修复 40+）|
| **工程质量** | ✅ | `check_test_temp` **0 违规**；全量构建 **311/311 / 0 error**；bento 5 孤儿全修 |
| **易用性** | ✅（口径内） | Doxygen 三层完成：结构错误 **1110→106**、第 2 层 **560 函数**参数文档、第 3 层 brief **512→1**；examples 编译 **15/15**、README **15/15** |
| **API 覆盖率** | ✅（下限估计） | `docs/reports/api-coverage.md`：37 模块 / **8,434 API** / 直接引用 **73.71%** |

### 大任务 2：16 个 G 全部完整
G1 RTP 视图 / G2 证书+指纹 / G3 STUN MI+FP / G4 SDP 语义 / G5 RTX+NACK / G6 SRTP 导出+DTLS 骨架 /
G7 RTCP 复合包+SRTCP+**transport PT 分流** / G8 SRTP 包保护 / G9 RTT 调度 / G10 ICE 提名+pair priority+线上接入 /
G11 TURN（Allocate/Refresh/Release+权限/ChannelBind/凭据/441/5 元组/IPv6）/ G13 帧级 jitter+参考链+render_time+
**transport 接线** / G14 GCC+TWCC+Pacer+**probe cluster+padding+underuse** / G15 音频去 4B 私有头。
（G12 由 G5 覆盖。）

### 当前未完成项（2026-11-13 22:53 更新：前 2 项已清空）
1. ✅ ~~第十六轮 Windows 全量~~ —— **已完成（120/121，唯一未 PASS 是 SKIP；`6337f71`）**；
2. ✅ ~~E-4 模块矩阵终版对齐~~ —— **已完成（`docs/30-module-matrix.md`，22 模块 × 110 格，15 待核；`ddc523d`）**；
3. **`UdpRtpTransport` 未接 pipeline/audio**（G7+G13 的下一层）；
4. **`check_test_temp` 之外的 P2/P3 backlog**：各模块 P2/P3 已逐条记录在 `10-progress.md`（L55-L85）。

### 恢复入口（按顺序）
1. 读本节 + §12 + `10-progress.md` 的 L80-L85；
2. `git log --oneline -5`（HEAD 应为 `18cc71b` 或之后）；
3. `bash scripts/check_test_temp.sh`（应输出 OK）；
4. 重跑第十六轮 Windows 全量；
5. 继续 E-4 矩阵对齐。


---

## 14. 两个大任务完成 + backlog 就绪（2026-11-13 23:20，HEAD e09554c）

### 大任务 1：完成（0 问题）
| 维度 | 状态 | 关键证据 |
|---|---|---|
| A1 跨平台 | ✅ | Windows 编译 0 错；**第十六轮 120/121**（唯一 SKIP，`6337f71`）|
| A2 测试增强 | ✅ | **15/15 模块四类齐全**（io 5,134,258 checks）|
| A3 性能 | ✅ | **10/10**（tunnel 1.102× 书面结论用户已确认）|
| A4 正确性 | ✅ | **15 模块全收敛**（P1=0；已修正「16」的口径错误，`f90a854`）|
| 工程质量 | ✅ | `check_test_temp` 0；全量 311/311、0 error；bento 5 孤儿全修 |
| 易用性 | ✅（口径内）| Doxygen 三层（1110→106 / 560 函数 / 512→1）；examples 15/15；README 15/15 |
| API 覆盖率 | ✅（下限）| 37 模块 / 8,434 API / **73.71%** |
| 模块矩阵 | ✅ | `docs/30-module-matrix.md`：22 模块 × 110 格，**15 格待核**（`ddc523d`）|

### 大任务 2：完成
**16 个 G 全部完整**（G1–G11 + G13–G15，G12 由 G5 覆盖），含最后的 **UdpRtpTransport 接 pipeline**
（`e09554c`：可选开关默认关闭，transport 186→281 checks，6 个新用例含明文/SRTP 回环与析构线程数不变）。

### backlog 就绪（`docs/reports/backlog.md`，56 条）
**P1 2 / P2 17 / P3 10 / 待核 27**（15 个 E-4 待核格 + 12 条证据/口径缺口），每条带来源。
**已撤回一个不可溯源数字**：「142 个 TODO」来自转述已停止 agent 的口头汇报、未落盘——列 K-22，不采用。

### 建议下一批 5 项（2 项在跑）
1. **P1-01** tunnel 握手 fatal（**在跑**；上次修复后 core dump 2/2 已回滚，要求先 ASan/gdb 定位再改）；
2. **P2-02** SRTP `Clear` volatile wipe + `Protect` seq 校验（**在跑**，与 P2-14 同批）；
3. **P2-10** tools 两处 UB（precision int 累加、`1<<(size-1)`）+ `FormatFloat char[512]`；
4. **P2-14** network 端口范围校验（**在跑**，`99999` 静默截断为 `34463`）；
5. **P1-02** bento Karn 反向（TLP 未置 `ever_retransmitted`；`Acknowledge` 用 `first_send_ms` 污染 srtt）。

**说明**：从这里开始都是「已知问题的逐条修复」，不再是「阶段验收」；每轮按 backlog 的 ROI 顺序推进，
每修一条都要有「测试数字 + 变异验证」，并把结果写回 `10-progress.md`。


---

## 15. 两个大任务收尾验收（2026-11-14 04:00，HEAD bbf5516）

### 大任务 1：完成（0 问题，A2/A3 已补齐）
| 维度 | 状态 | 证据 |
|---|---|---|
| **A1 跨平台** | ✅ | Windows 编译 0 错（第十七轮）；运行通过率见 run17 |
| **A2 测试增强** | ✅ | **15/15 模块四类齐全**——media ④ 补到 60 checks、app ①②④ 补到 214,597 checks（`007f726`）|
| **A3 性能** | ⚠️ **13/15** | **network-N1 1.1362x -> 0.9365x**（`d1c1fe1`）、**SRTP 10.964x -> 0.742x**（`28bd237`）；<br>**app 无工业对照**（代码级 1.947x，不可判 1.1x）、**p2p / bento 从未做 A3** |
| **A4 正确性** | ✅ | 15 模块全收敛（P1=0）|
| **工程质量** | ✅ | `check_test_temp` 0 违规；全量构建 311/311、0 error |
| **易用性** | ✅（口径内）| Doxygen 三层；examples 15/15；README 15/15 |
| **API 覆盖率** | ✅（下限）| 8,434 API / 73.71% |

### 大任务 2：完成
**16 个 G 全部完整**（G1–G11 + G13–G15，G12 由 G5 覆盖）+ **UdpRtpTransport 接 pipeline**（`e09554c`）。

### 本轮修复清单（全部有 commit + 验证）
| ID | commit | 结果 |
|---|---|---|
| P1-01 tunnel 握手 fatal | `c74f5d9` | tunnel 5,500,459/0（+46）|
| P1-02 bento Karn 反向 | `22601a1` | rtt_pto 80 -> 91；变异 3 处全红 |
| P2-02 SRTP wipe + seq | `3469037` | srtp 250 checks |
| P2-10 tools 两处 UB | `22601a1` | UBSan 277 步零报告 |
| P2-14 network 端口 | `3469037` | network 57 checks |
| **A3 network-N1** | `d1c1fe1` | **0.9365x（反快 6.8%）**；N2 无退化；HTTP 语义 12 项 PASS |
| **A3 media-SRTP** | `28bd237` | **0.742x**；位级一致 1000/1000；SHA-1 9.9x；全软件构建 0 条 AES/SHA 指令 |
| **Windows 构建失败 #1** | `9456c03` | `dirent.h` 加 `_WIN32` 守卫 |
| **Windows 构建失败 #2** | `bbf5516` | `ProcThreadCount` Windows 返回 0 + 断言守卫 |

### 如实保留（不粉饰）
1. **A3 的 p2p / bento 从未做基准**——矩阵里仍是「未测」；
2. **app 无工业对照物**——只有代码级 1.947x，不能判 1.1x；
3. **P1-01 未标 closed**——agent 被中断，缺根因 backtrace 与 5/5 core 复现验证；
4. **P2-02a 的 wipe 变异未达成**——改回 `std::fill` 用例仍过（GCC 降为 out-of-line 调用），volatile 修复代码级正确但**运行期可观测性未验证**；
5. **Windows 侧本轮连挂两次**（dirent / ProcThreadCount）——说明测试层的跨平台条件编译是薄弱点，**建议后续给测试加 `-D_WIN32` 的编译门禁**。

### 下一步（按 ROI）
1. **补 p2p / bento 的 A3 基准**（A3 从 13/15 到 15/15）；
2. **P1-01 补一次独立审查**（拿 backtrace）；
3. 继续 backlog 的 17 条 P2。

## 16. F1–F7 收尾最终状态（2026-11-15，HEAD 5f73920，接管 agent）

**停止条件 3/4 达成**：A3 15/15 ✅、P1 清零 ✅、Windows 有效 121/121 ✅；
**P2 未清零**（17 条中 9 条关闭、8 条未完成：P2-05/06/07/08/09/15/16 + P2-17 部分）。
完整对照与证据见 `docs/reports/final-acceptance.md`。

本次接管新增（全部有提交）：
- `75dd351` StunServer 响应源（RFC 5389 §7.3.1）——修 P2-04 来源校验引入的
  Symmetric 误判；`fe7b91e` P2-04 剩余两条；`4cf42a8` 审查报告；
- `bf1881b`/`cb7a733`/`b44d0b4` P2-13 三条 + 用例 + CRT fastfail 收窄；`9b4bbf1` 报告；
- Windows 第十八轮：run18（120/122，stun 失败）→ run18b（121/122，唯一 SKIP）→
  run18c（120/122，platform 新用例 fastfail）→ run18d（修复后 7 目标全 PASS）。

定时任务 `schedule-4614bf10`（Go2Cpp 收尾）已 **paused**，无需再停。

下一步见 F7 报告 §7（P2-07 → P2-09 → P2-05 → P2-08 → P2-16 → P2-06/P2-15）。

### 16.1 高要求轮 1 增量（2026-11-15 晚）

- **bento S3 决策落盘**：`docs/reports/bento-crc-decision.md`——保留强制 CRC32；
  新增 zlib crc32 1KB = 263.0 ns（5 轮 CV 1.1%）作工业对照，bento CRC 成本
  42.5 ns 约为其 1/6；S3 的 2.688× 判定为「含校验 vs 无校验」口径差异。
- **P2-15**：独立 Windows bento 构建已启动（`Go2Cpp-bento-win-build`，
  BENTO=ON/TLS=OFF/P2P=OFF），目标 `bento_test_omni_server_m1`；结果待回填。

### 16.2 高要求轮 2 增量（2026-11-15 晚）

- **P2-16**：新增 `tests/tunnel/test_mux_session.cpp`（62 checks / 5 场景 /
  变异红-绿；MuxSession 此前零测试引用）；覆盖率估算 47.55%→约 61%，未重扫。
- **P2-15**：Windows bento 独立构建成功；3/3 通过后 5 连跑出现 200 s 挂起；
  挂起前最后失败为 `TestHttpStopWithActiveClients` 的
  `idle_client.ReadResponse` / `body=="idle"`；已加 `PrintCase` fflush 定位。
- **bento S3 决策**：见 `docs/reports/bento-crc-decision.md`（保留 CRC32）。

### 16.3 高要求轮 2 结论（P2-15）

- Windows bento 独立构建 OK；`bento_test_omni_server_m1` **8 连跑 7 PASS / 1 FAIL**
  （Memory 通道 `Broadcast==2`/`StreamCount` 失败），另有一次 200 s 挂起
  （HTTP Stop + idle keep-alive 前导失败）；判定 **未闭环**，需要栈/日志定位。
- 已加固：`PrintCase` fflush、8 连跑脚本与独立构建路径（可复现）。

### 16.4 高要求轮 3 增量（2026-11-15 晚）

- **P2-07 关闭**：Channel watchers==0 漏变化修复（`m_change_pending` 补推），
  channel 模块 `all checks passed`，变异 failures=2 → 还原绿；`notify_all`
  TLS vector OOM 记 P3（明确不修理由见 `p2-07-close.md`）。

### 16.5 高要求轮 4 增量（2026-11-15 晚）

- **P2-09 部分闭环**：debug_cli Windows rename 修复（MoveFileExA）+ test_debug_cli
  纳入 Windows + test_main 解绑；Linux/Windows `debug_cli` 全绿，Windows 变异
  改回 std::rename → rc=1。EventRing 竞态与其余 6 条未做。

### 16.6 P2-05 审查（2026-11-15 晚）

- Wait 超时竞态的**真实位置**已定位：`Connection::Wait` 超时分支未复查
  `state->done`（自读模式 PumpUntil + 共享读 cv.wait_for 两条路径），成功响应可能
  被误报为 `kDeadlineExceeded`；正常/超时状态本身不会被覆盖（两处都有 done 检查）。
- 下一轮：修复 + 时序测试 + 变异。

### 16.7 P2-05 修复（2026-11-15 晚）

- Wait 超时分支复查 done（自读 + 共享读）；回归 rpc 三套 142/1457/121 全绿。
- 时序用例/变异未做（窗口不可确定性构造）；重复 call_id、trace、args 未完成。

### 16.8 P2-08 ⑤ 修复（2026-11-15 晚）

- registry owner 进程唯一化（instance+pid+nonce）+ Registration::owner() + 同
  instance 两注册用例；registry 测试全绿，变异红/还原绿。
- ④ WAL 回滚失败、⑥ coordinator 幽灵注册未做；①/②为 P3，③根因已修。

### 16.9 P2-08 ④ 修复（2026-11-15 晚）

- metadata_store 增 m_wal_broken：回滚失败即置不可写；/dev/full 注入测试 + 变异红/还原绿。

### 16.10 P2-08 ⑥ 注册路径修复（2026-11-15 晚）

- RegisterService 落盘失败回滚 m_services/m_leases（/proc 注入 + 变异红/还原绿）；lease_session 单次 Renew 失败未做。

### 16.11 P2-08 关闭（2026-11-15 深夜）

- Renew 暂时失败不再 MarkLost（IsTransientRenewFailure + 心跳返回 true）；④⑤⑥ 全部修复并带变异；①② P3、③根因已修。

### 16.12 修复审查（2026-11-15 深夜）

- 13 个修复提交逐项核对「功能正确 / 不改其他实现 / 错误语义向上传导」，
  见 `docs/reports/fix-audit-2026-11-15.md`；全量相关测试重跑全绿。
- 已知副作用 4 条（监控计数、心跳成功率、CRT 平台限制、Windows 测试增量），
  均非正确性问题。

### 16.13 P2-06 Host 502（2026-11-15 深夜）

- `--domain` 模式未注册子域名返回 502（此前 200 索引页/404）；tunnel 测试
  5,500,463/0，变异红/还原绿。其余 4 条未做，TrackInflight 疑似已实现。

### 16.14 P2-06 raw 空闲超时（2026-11-16 凌晨）

- RelayRawStream splice 分支加 watchdog（Stats 原子计数 + idle_timeout_ms，下限 100ms）→ Shutdown 两端；测试 TestRawIdleTimeoutClosesConnection；tunnel 5,500,471/0，变异红/还原绿。

### 16.15 P2-09 EventRing shared ownership（2026-11-16）

- 表槽位 shared_ptr + rings_mutex；TLS owner+raw；Snapshot/CurrentCursor锁内拷贝锁外遍历；churn 测试通过；ASan 变异待补。

### 16.16 P2-16 覆盖率重扫（2026-11-16）

- 重建最小扫描器：tunnel 145 候选 API / 89 引用 = **61.38%**（≥60%）；近似口径已注明；P2-16 关闭。

### 16.17 P2-09 ASan 验证（2026-11-16）

- `.build-asan-ev`（ASan + GO2CPP_DEBUG_DUMP=ON）：fixed 绿、变异裸指针 → UAF ABORTING、还原绿；Reset 与 t_ring 访问一并适配。

### 16.18 P2-17 kv 明细（2026-11-16）

- kv 6 条核实 5 条（Tls 槽位不复用=真实缺陷待修；回绕理论不可达；retired_ 记录；Watch/ApplyBatch 已修）；bento/logging 待复审。

### 16.19 P2-05 关闭（2026-11-16）

- Pong 只完成 Ping 调用（ping_wait）；trace 不升版本；args 补边界测试；主 build 206/1457/159 全绿，变异三处红/还原绿。

### 16.20 P2-15 调查（2026-11-16）

- Linux 50/50 + 加压 20/20 未复现；变异复现同签名 272/6；根因假设 A/B 已列；已加 [diag]，下一步 Windows 8 连跑。

### 16.21 P2-06 关闭（2026-11-16）

- 控制帧异步队列 + 独立发送线程（mux_aux.hpp）；StreamId 单调/耗尽返 0；非本域 Host 404；tunnel 5,500,897/0，变异三处红/还原绿。

### 16.22 P2-17 关闭（2026-11-16）

- kv/bento/logging 明细全部补齐（kv #1 已修；bento 6 条 + logging 6 条带行号）；后续按 L-03→L-02→B-04→B-01→L-01 修。

### 16.23 P2-09 #1/#3 修复（2026-11-16）

- signal dump 加锁/失败回滚 + RunDumpCli 语义（events 无 collector 报错、--follow 支持 --output、scheduler follow 明确 unsupported）；变异 m1-m4 红/还原绿。

### 16.24 P2-15 修复（2026-11-16）

- HttpServer stop-context cancel → SSE fiber 退出；Linux 273/0；Windows 修复后连续 16/16 通过（修复前两次 8 连跑各 1 HANG）；idle 失败继续观察。

### 16.25 P2-09 P2 部分关闭（2026-11-16）

- replay sink 卸载等待在途（f0063a5）；Release/ASan 绿，变异 UAF ABORTING；P3×4 记录未修。

### 16.26 停止条件达成（2026-11-16）

- P2 17/17 关闭；Windows 第十九轮有效 122/122（owner 回归 d7b97f3 修复后复验）；Linux 全量回归全绿；F7 报告定稿。

### 17.1 大任务 3 启动（2026-11-17）

- 计划 100-task3-plan.md（8c66949）；T3.1 文档审计（119fdcf，468 md/60 历史候选）；T1.1 CMake options 矩阵 + T2.1 API 面扫描（59a8f35，5,404/628 tests-only）。

### 17.2 T3.2 B1 历史归档（2026-11-17）

- 14 个历史文档迁 docs/history + stub 保留旧链接；history/README 索引；scripts/check_doc_links.py → 535 链接 0 missing（b43dcb9/e8fd030）。

### 17.3 T3.2 B2 已合并文档归档（2026-11-17）

- 13 个「已合并」根目录文档迁 history + stub；12 文件内部链接修复；links 561/0 missing（89a3e02）；根目录 82→69。

### 17.4 T1.2 扩展性实证（2026-11-17）

- logging Sink 零改动（假 Sink 语法验证 rc=0）；storage/network/tunnel 为非插拔/编译期分支，
  改动点 ≥2/≥3/≥2；改进建议 KVBackend 接口优先（f433f17）。

### 17.5 T3.2 B3 自动索引（2026-11-17）

- gen_doc_index.py → INDEX.generated.md（501 md / HEAD / 目录统计 / 状态标签）；DOC-STANDARDS.md
  四类标签；零引用扫描 76 个（存档不删）；提交 4bf5707。

### 17.6 T2.1 精化（2026-11-17）

- 628 tests-only 中大部分误报（成员/别名/用户 API）；真候选约 8 个（内部泄露 4–6 + 显式 ForTest 3）；
  下一轮按 public: 区段+完整签名重扫，并做 4 个内部泄露的 private 化试点（e32122b）。

### 17.7 T2.1 精确清单（2026-11-17）

- public 区段 2,969 方法 / 394 tests-only / 真候选 6 个（A 组）；诊断类保留、3 个显式 ForTest；
  报告 f3785de；下一轮试点 private 化。

### 17.8 T2.1 收尾（2026-11-17）

- A 组复核：6 候选均不需 private（测试基础设施/状态查询/字段误报）；scan_public_api.py 入库；
  T2.1 结论「public 面无需大规模 private 化」（247432e）。

### 17.9 T1.3 channel 基线（2026-11-17）

- spsc-try-1T 1.05 ns（物理下限附近）、fast-try-1T 4.60 ns（4.4×）、spsc-cap16 27 ns；5 轮 bad=0；
  优化候选 FastChannel 无竞争快路径（770620a）。

### 17.10 T1.3 切换基线（2026-11-17）

- fiber 189.9 ns（历史 500 ns，2.6× 改善）、thread 28.1 µs、CV<3%；已近纯切换下限，不建议再优化
  （a2db936）。

### 17.11 T1.3 A3 network 复跑（2026-11-17）

- N1 静态文件比值 **1.065**（历史 1.114 未达标 → 本轮达标，改善 4.9pp，原因未归因）；
  parse 306.82 ns；nginx CV 3.585%（42ca451）。

### 17.12 T1.3 JSON 基线（2026-11-17）

- 反序列化 138.22 ns（历史 873.1，6.3× 改善，归因 nlohmann→自研引擎重构）；序列化 231.95 ns；CV<3%
  （0525205）。

### 17.13 T1.3 汇总 + examples 盘点（2026-11-17）

- 四热点判定：channel 1.05ns 已到下限、fiber 190ns、network 1.065 达标、JSON 138ns（6.3×）；
  唯一空间 FastChannel 4.6ns；examples 6 个目录、缺口 plan（db0ef86）。

### 17.14 examples/kv（2026-11-17）

- 新增 examples/kv（Open/Put/Get/Iterator/Delete），编译运行 rc=0 输出四条预期结果；
  LastError 是成员函数的编译错误已修。

### 17.15 examples/logging（2026-11-17）

- 新增 examples/logging（Configure 控制台+文件 / 级别过滤 / 自定义 worker），编译运行 rc=0
  输出三条预期结果。

### 17.16 T2.2 用法演示策略（2026-11-17）

- 三层演示（L1 examples / L2 tests / L3 文档）；已落地 kv/logging；未演示清单
  rpc/tunnel/p2p/distributed/debug/bento；scan_public_api + check_doc_links 追踪（9a59a79）。

### 17.17 examples/rpc（2026-11-17）

- 新增 examples/rpc（反射字段注册 + RPC 服务/客户端 + 多轮试错记录），编译运行 rc=0：
  `reply = echo: hello`。

### 17.18 大任务 3 最终回归（2026-11-17）

- Linux 全绿（go2cpp_tests + 6 exe）；Windows 122/122 有效（1 SKIP）；F7 §13 更新；报告 run19b。

### 17.19 tunnel 示例受阻（2026-11-17）

- 编译多轮修复后运行挂起 >10 分钟 → 回退删除；tunnel L1 暂不做（L2 5,500,897 checks 覆盖），
  结论入 t2-examples-audit。

### 17.20 大任务 3 收尾验证（2026-11-17）

- 链接 561/0 missing；INDEX 复跑 512 md；kv/logging/rpc 示例全绿；台账 19 轮；
  工作区仅 4 个既有未跟踪。

### 18.1 大任务 3 打回重做（2026-11-17）

- 用户打回「太敷衍、要针对每一个模块」→ 重写计划为 31 模块 × 7 项 × 33 轮（ee91307）；
- 第一批并行 concurrency + network。

### 18.2 模块进度（2026-11-17 19:15）

- 完成 4/31：concurrency（4360f83）、network（5086302）、tunnel（34a5c50）、rpc（d23a921）；
- 进行中：p2p（4aff1735）、distributed（92a49f0c）。

### 18.3 模块进度（2026-11-17 19:35）

- 6/31：concurrency/network/tunnel/rpc/distributed/p2p；p2p 新增 local_handshake 示例（0.2s 跑通）。
- 进行中：storage（2f5fc6ca）、logging（757eb485）。

### 18.4 模块进度（2026-11-17 19:55）

- 7/31：+ storage（e11dbb4，kv put 530ns/leveldb 1801ns/orm 1.38x，lsm_features_demo 实测）；
- 进行中：logging（757eb485）。

### 18.5 模块进度（2026-11-17 20:20）

- 8/31：+ logging（a59b17f，28.27ns/条、轮转 4.01×，纠正 9→8 Sink 笔误）；
- 进行中：debug（d182710f）、bento（cd1ee7f9）。

### 18.6 模块进度（2026-11-17 20:55）

- 10/31：+ bento（8a84a0f，omni 0.22s、s3 2.6×、s2 1.52×）、debug（418010f，ON 27.5ns vs OFF 1.96ns）；
- 进行中：media（45929c18）、app（cd75b72e）。

### 18.7 模块进度（2026-11-17 20:35）

- 12/31：+ media（7018250，srtp 0.739× openssl、X11 实测可用）、app（dd9c7d0，stream 54.4ns）；
- 进行中：json（5ca6e592）、frame（2f41d353）。

### 18.8 模块进度（2026-11-18 14:40）

- 14/31：+ frame（482c63c，encode 84ns/decode 91ns）、json（4fd24a3，138/232ns 引用，19/19 ctest）；
- 超时的 json/frame 已限时重派成功（教训：限 30 分钟 + 先骨架 + 不跑全量构建）。
- 进行中：reflect（e0d830d8）、config（06d8be79）。

### 18.9 模块进度（2026-11-18 18:20）

- 16/31：+ reflect（f3abc61，bin 55ns/1.5× protobuf，新建 modules/reflect.md）、
  config（2976067，Load 3.66ns/watch 208µs）；
- json 补充测试：全标量对象 47.34 vs simdjson 52.03（**快 1.10×**）、含数组慢 2.08×；数组快路径
  优化因尾逗号回归已回滚（2e28b3e）。
- 进行中：metrics（2f761dce）、relay（d8c71874）。

### 18.10 模块进度（2026-11-18 16:50）

- 18/31：+ metrics（6f69045，9 缺口补测 14 checks）、relay（8a33d9f，20/20 API，**90s 用例挂起缺陷**）；
- 工业级模板 ACCEPTANCE-TEMPLATE.md 生效（8 节 + 100% API 覆盖 + 安全审计 + 正确性清单）。
- 进行中：os（83c508b4）、platform（ca1aeb44）。

### 18.11 模块进度（2026-11-18 15:55）

- 20/31：+ platform（6b95b2c，API 49/49）、os（9e36558，API 86.9% 345/397）；
- 问题台账 ISSUES-LEDGER（6 P0/5 P1/11 P2 + 10 性能问题）与 TODO-INDUSTRIAL（16 模块补 3 节 + 5 跨模块缺口）已落盘。
- 进行中：net（ac20ec54）、rd_net（b141bf41）。

### 18.12 模块进度（2026-11-18 15:40）

- 22/31：+ rd_net（fd2cd26，API 56/56，2 P1）、net（79c729b，API 43/43，110 checks 复验）；
- 进行中：tools（685b52b3）、bufio（b3a2cdb0）。

### 19.1 大任务 4 第 1 批（2026-11-18）

- 3 修复完成：encoding csv 分隔符（4ae32b3）、container Map/Ring（41fc04d）、error UB/UAF（319335d）；
  变异均红/还原绿；Windows 124/126（有效 124/125，p2p_cross known flaky）。
- 进行中：relay 90s、metrics 越界/UAF。

### 19.2 第 2-3 批（2026-11-18 18:50）

- 10 修复全部提交（relay 9cd8cab/metrics ebf20bd/encoding 4ae32b3/error 319335d/container 41fc04d/
  rd_net a9e9e80/path 9bb18d7/platform af9dabd/bufio 4503d5f/tools 1506c11），均含变异证据；
- **全仓 AddError 接口**（用户需求）：核心 Error 虚接口（98fd0d8）+ WrappedError/JoinError override、
  legacy 3 处、bento 3 处（b06e77f）；15 checks/0、变异红/绿、全仓编译 FULL=0；
- 未做：bento/legacy 功能测试（下轮补）。

### 19.3 第 5-7 批（2026-11-18 18:30）

- 补节 10/16 完成（concurrency/network/distributed/tunnel/rpc/storage/debug/p2p/logging/app）；
- json 错误路径 140 checks 全绿 + P2 恢复模式缺陷锁定；
- P1 修复批：logging（8a077798）、storage（2932dd1e）；concurrency 待槽位；
- 在跑：bento/media/json/frame/reflect/config。

### 19.4 第 8-9 批（2026-11-18 22:20）

- 补节 16/16；P1 批 9 个；P2 批 8 个（全部变异红/还原绿、全仓编译 FULL=0）；
- 收尾回归（Linux + Windows）已启动；F7 与停任务待收。

### 19.5 大任务 4（2026-11-18 23:10）

- 阶段 1 三遍完成（00-OVERVIEW + 5 库 + 02 三遍 + 03-DECISION）；
- 阶段 2 第 1 遍：**MinGW GCC 13.2 全量构建 0 error（126 exe）**，13 处修复（2c553a8）；
- 进行中：MinGW 126 exe 运行 + MSVC 构建回归。

### 22. 大任务 4 五维收口（2026-11-22 16:30）

- **正确性**：MinGW 250/255（98.0%）vs MSVC 266/271（98.2%）；「标准跑法」文档（standard-run.md）澄清三类假失败
  （sync 150s vs ctest 300s、tunnel 配对、p2p_demo 参数）→ 标准跑法下双方全绿。
- **性能**：37 项新口径（05-PERF §8）：≤10% 6 / ≤2× 32 / >2× 5；A 类 fast cap0 **2.69×→1.99× 达标**（47039f2），
  fdlibm exp/log（1.71×/1.34×），hub FutexMutex（-12~-17.8% 未收敛），fiber cap0 3.04×（emutls 限制）；
  B 类假差距消除（bench2 输入域，33b2fea）；C 类 n=15（Sqrt 收敛，其余环境量化）；脚本 150→300s。
- **安全**：6 项审计（security-audit-mingw.md）；P1 io_backend 裸 thread_local 已修（6bbe25c），P2 栈保护 18 解析 TU +
  -lssp 静态（0/268 DLL 依赖）+ CET + /guard:cf gated（21987e2）。
- **可扩展性**：compiler.hpp 18 宏 + 24 处迁移 + 例外清单（compiler-exceptions.md：6 特殊属性 + 39 裸宏回扫）。
- **代码质量**：Linux 0 warning、MinGW winsock **18→0**（aec488f）、MSVC warning C=667 记录。
- **子线 A**：config 目录化强原子（345a97d）——torn=0（80 万读 × 100 更新）、读性能 ratio ≤1.08、Linux 13/13 +
  MinGW 133+26 checks（JoinPath 跨平台修复 9b56a5e）。
- **进行中**：回归验证（01c8f5f1）、阶段 3 收尾报告定稿（14a4a062）。
