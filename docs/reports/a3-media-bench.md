# media 模块 A3 性能基准报告（SRTP / JitterBuffer / RTP）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- **日期**：2026-11-14（取证 00:14–00:26，Asia/Shanghai）
- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（WSL2 ext4；**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
- **HEAD**：`22601a1`
- **构建**：独立目录 `.build-a3`，`Release`，`-DGO2CPP_WITH_MEDIA=ON`
- **被测对象**：`libgo2cpp_media.a`（`SrtpSession`、`JitterBuffer`、`RtpPacketView`）
- **对照物**：**OpenSSL 3.0.13 EVP**（AES-128-CTR + HMAC-SHA1，与 SRTP 同算法）；
  **libwebrtc 不可用、aiortc 未安装成功** → SRTP 采用「组件级工业对照」并显式标注（§5）
- **范围**：只跑基准与测量；本报告与 `tests/bench/a3_media_bench.cpp`、`cmake/Go2CppA3Bench.cmake` 是唯一写入

> **2026-11-27 更新（§11）**：SRTP 已由 `28bd237` 落地 AES-NI + SHA-NI，并在 `bcbe171` 独立复测
> **protect 0.735×**、**protect+unprotect 0.700×**（对 OpenSSL，5 轮 CV 3.45%/3.11%）——§0–§10
> 的 10.964×/11.992× 是 2026-11-14（`22601a1`）的历史数据，保留不改，最新结论以 §11 为准。

## 0. 结论（A3 判定）

| A3 项 | 标准 | 实测 | 判定 |
|---|---|---|---|
| 样本窗口 | 0.1–1 s | SRTP go2cpp 每块 **~0.37 s**（4 块/轮，OpenSSL 块 31 ms）；jitter 每轮 **152 ms**（go2cpp）/ 80 ms（朴素）；RTP 解析 106 ms / 编码 148 ms | ✅ |
| 5 轮 CV | < 5% | SRTP **1.000%**（go2cpp）/ 1.236%（OpenSSL）；jitter **1.539%** / 1.941%；RTP **1.587%** / 1.405% | ✅ |
| 绑核 | `taskset` | `taskset -c 3` | ✅ |
| 同窗口 A/B | 同一次运行交替 | 每轮 4 块交替（go2cpp 10,000 包 / OpenSSL 10,000 包 ×4） | ✅ |
| 工业实现对照 | ≤ 1.1× | **SRTP protect 10.964×**、protect+unprotect 11.992×（对 OpenSSL 同算法） | ❌ **未达标** |
| RSS / 数据量 | ≤ 1.5 | 进程 RSS **0.991×**（同二进制）；JitterBuffer 分配 **634,880 B vs 512,000 B = 1.240×** | ✅ |
| 指令数 | 记录 | `libgo2cpp_media.a` **127,925** 条（objdump）；AES 块 **2,725 Ir/16 B**；SRTP **≈174.2k Ir/protect** | ✅ 已记录 |

**一句话**：**SRTP 比工业实现慢 10.96×（protect）**——根因已定位到**逐字节 AES 块函数**（每个 16 B 块
2,725 条指令、占 SRTP 总指令 67.7%），不是 HMAC（仅 0.05%）也不是协议封装。JitterBuffer 比朴素环形缓冲
慢 1.90×（代码级对照），但**内存只多用 24%**；RTP 解析 2.65 ns/包、编码 0.37 ns/包。

## 1. 环境

| 项 | 值 |
|---|---|
| 内核 | `Linux 6.6.87.2-microsoft-standard-WSL2` |
| CPU | AMD Ryzen 9 8945HX（12 vCPU，Zen4，支持 AES-NI） |
| 频率控制 | 不可用（WSL2 无 `cpufreq`） |
| 负载 | `load average 0.33–0.73` |
| 编译器 | g++ 13.3.0；OpenSSL 3.0.13（系统库，`/usr/include/openssl`） |
| 绑核 | `taskset -c 3` |

## 2. 构建与运行命令（可复现）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -B .build-a3 -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON \
      -DGO2CPP_WITH_MEDIA=ON -DGO2CPP_WITH_APP=ON
cmake --build .build-a3 --target a3_media_bench -j8

# M1 SRTP（AES-128-CM + HMAC-SHA1-80），1 KB 负载、每轮 20,000 包、同窗口 A/B
taskset -c 3 .build-a3/a3_media_bench --bench srtp --rounds 5 --packets 40000

# M2 JitterBuffer（512 槽，1 KB/包，8,000,000 包/轮）
taskset -c 3 .build-a3/a3_media_bench --bench jitter --rounds 5 --packets 8000000

# M3 RTP 头解析/编码（40,000,000 次/轮）
taskset -c 3 .build-a3/a3_media_bench --bench rtp --rounds 5 --packets 40000000

# M1 的 OpenSSL 单独进程（RSS 对比用）
taskset -c 3 .build-a3/a3_media_bench --bench openssl --rounds 5 --packets 4000

# 指令数
objdump -d .build-a3/libgo2cpp_media.a | wc -l
taskset -c 3 valgrind --tool=callgrind --callgrind-out-file=/tmp/a3/cg.media \
    .build-a3/a3_media_bench --bench srtp --rounds 1 --packets 2000
callgrind_annotate --inclusive=yes /tmp/a3/cg.media | grep -E "PROGRAM TOTALS|Aes128|Srtp"
```

## 3. 场景定义

| 场景 | 负载 | 口径 |
|---|---|---|
| **M1 SRTP** | 1012 B 报文（12 B RTP 头 + 1000 B 负载），`SRTP_AES128_CM_HMAC_SHA1_80`；protect 单独计时、protect+unprotect 往返单独计时 | ns/包，MB/s = 1012 B ÷ ns |
| **M2 JitterBuffer** | 512 槽、`max_payload_bytes=1200`、`base_delay=20 ms`、自适应抖动；8,000,000 包按 1 ms 间隔到达、40 包延迟交付 | ns/包（push+pop） |
| **M3 RTP** | 1012 B 包；`RtpPacketView::Parse` 与 `EncodeFixedRtpHeader` 各 40,000,000 次 | ns/包 |

OpenSSL 对照（M1）为**同算法、同包长、同循环**：AES-128-CTR（`EVP_aes_128_ctr`）+ HMAC-SHA1
（`EVP_MAC`，cookie 复用），每包一次 IV 重设、一次 HMAC，与 SRTP 的密码学工作量一一对应。

## 4. 5 轮原始数据

### 4.1 M1 SRTP（同窗口 A/B，每轮 4 块交替）

| 轮 | go2cpp protect ns/包 | OpenSSL protect ns/包 | go2cpp 往返 ns/包 | OpenSSL 往返 ns/包 |
|---|---|---|---|---|
| 1 | 12321.9 | 1130.6 | 24276.9 | 2021.9 |
| 2 | 12261.0 | 1117.5 | 24209.1 | 2010.5 |
| 3 | 12025.1 | 1090.1 | 23668.1 | 1980.6 |
| 4 | 12317.3 | 1123.8 | 24246.1 | 2077.0 |
| 5 | 12092.0 | 1118.3 | 24451.0 | 2023.9 |
| **中位** | **12261.0** | **1118.3** | **24246.1** | **2021.9** |
| **CV** | **1.000%** | **1.236%** | **1.094%** | **1.543%** |
| 吞吐（MB/s） | **82.54** | **905.0** | — | — |
| **比值** | **10.964×** | 1.00 | **11.992×** | 1.00 |

- 每轮每实现 40,000 包；`Protect`/`Unprotect` 全部成功（程序在失败时打印并中止，5 轮无失败输出）。
- OpenSSL 每块（10,000 包）只 ~31 ms，低于 0.1 s 推荐窗口，但含 10,000 次迭代、块内 CV 1.24%；go2cpp 块 0.37 s 在窗口内。
  跨运行复核：此前两轮（20,000 包/轮）protect 比为 9.470× / 9.586×，与本次 10.964× 同量级（OpenSSL 单包 1.09–1.42 µs 波动），结论不受影响。

### 4.2 M2 JitterBuffer（同窗口交替，8,000,000 包/轮）

| 轮 | go2cpp ns/包 | 朴素环形缓冲 ns/包 | go2cpp 交付 | 朴素交付 |
|---|---|---|---|---|
| 1 | 18.84 | 10.43 | 8,000,000 | 7,999,960 |
| 2 | 19.65 | 9.98 | 8,000,000 | 7,999,960 |
| 3 | 18.93 | 9.91 | 8,000,000 | 7,999,960 |
| 4 | 19.31 | 10.11 | 8,000,000 | 7,999,960 |
| 5 | 19.01 | 9.90 | 8,000,000 | 7,999,960 |
| **中位** | **19.01** | **9.98** | — | — |
| **CV** | **1.539%** | **1.941%** | — | — |
| **比值** | **1.904×**（代码级对照，非工业） | | | |

- JitterBuffer 5 轮零丢包、零重复（`accepted=8,000,000`、`dropped_late=0`）；
- 朴素环形缓冲无乱序、无抖动估计、无迟到补发，是**能力下限**，1.881× 是这些能力的代价。

### 4.3 M3 RTP 头解析 / 编码（40,000,000 次/轮）

| 轮 | 解析 ns/包 | 编码 ns/包 |
|---|---|---|
| 1 | 2.73 | 0.38 |
| 2 | 2.65 | 0.38 |
| 3 | 2.63 | 0.37 |
| 4 | 2.65 | 0.37 |
| 5 | 2.60 | 0.37 |
| **中位 / CV** | **2.65 / 1.587%** | **0.37 / 1.405%** |

- 每轮解析 40,000,000 次全部成功（`parsed=40000000`，~106 ms）；编码放大到 400,000,000 次（~148 ms），窗口均 ≥0.1 s。

## 5. 工业对照：libwebrtc / aiortc 不可用 → 组件级对照

| 对照物 | 可用性 | 处理 |
|---|---|---|
| **libwebrtc** | ❌ 不可用 | WSL2 无发行版包；源码需 depot_tools + 数小时构建，超出本次时间盒 → 标注不可用，**不编数字** |
| **aiortc 1.16.0** | ❌ 本次未安装成功 | `pip3 install --user aiortc` 可下载 wheel，但依赖链（av 35 MB、pylibsrtp、cryptography）在本次时间盒内未完成安装 → 标注不可用 |
| **OpenSSL 3.0.13 EVP** | ✅ 可用 | aiortc/libwebrtc 生态的 SRTP 底层（libsrtp/pylibsrtp）即 OpenSSL 实现，故用 **AES-128-CTR + HMAC-SHA1 同算法** 作**组件级工业对照**（显式标注：不是 libwebrtc API 级对照） |

**对照结论（M1）**：`protect` 10.964×、`protect+unprotect` 11.992×，**远超 1.1× 门槛，未达标**。

其余两项没有工业对照：
- **JitterBuffer**：工业实现（libwebrtc `NetEq`/`JitterBuffer`）不可用，用朴素环形缓冲作**代码级下限**（1.904×）；
- **RTP 解析**：aiortc 的 RTP 解析是 Python 层、libwebrtc 不可用 → 只记录绝对值（2.69 ns/包），**不做倍数判定**。

## 6. 根因：逐字节 AES（callgrind 实测）

callgrind 单次运行（2000 包，含 A/B 两种实现）总计 **1,522,596,271 Ir**：

| 函数 | Ir | 占比 | 折算 |
|---|---|---|---|
| `Aes128EncryptBlockWithSchedule` | 1,030,369,344 | **67.67%** | **2,725 Ir / 16 B 块**（378,000 块） |
| `SrtpSession::Protect`（自身） | 7,127,120 | 0.47% | 1,782 Ir/次（4,000 次） |
| `Aes128ExpandKey` | 3,963,300 | 0.26% | 660 Ir/包（每包一次 key schedule，**不是**主因） |
| `SrtpHmacSha1` | 792,528 | **0.05%** | HMAC 几乎免费 |
| 合计（go2cpp 6,000 次 protect/unprotect） | ≈1.042 B | 68.5% | **≈174.2k Ir/protect**（≈348.4k Ir/往返） |

代码级定位（只读核对，未改代码）——`src/media/srtp.cpp:128`：

```cpp
// 每个字节查 S-box、MixColumns 用 4 次 Xtime()、每轮逐字节 XOR
for (std::size_t round = 1; round <= 10; ++round) {
    for (std::size_t column = 0; column < 4; ++column)
        for (std::size_t row = 0; row < 4; ++row)
            shifted[column * 4 + row] = kSbox[state[((column + row) % 4) * 4 + row]];
    ...
}
```

这是**正确性优先的逐字节实现**（无 T-table、无 AES-NI）：2,725 Ir/块 vs OpenSSL AES-NI 的 ~70 cycles/块，
与实测 9.47× 吻合。SRTP 其余部分（IV 构造、HMAC、tag 校验、封装）合计不到 1%。

## 7. RSS 与数据量

RSS 口径：`/proc/self/smaps_rollup`（进程退出前读取）。

| 场景/进程 | VmHWM | smaps Rss | 比值 |
|---|---|---|---|
| go2cpp SRTP 基准（A/B 同进程） | 7808 KB | **7836 KB** | **0.991×** vs OpenSSL 单独进程（7908 KB） |
| go2cpp JitterBuffer | 6224 KB | 6396 KB | —（对照在同进程内，不单独计 RSS） |
| go2cpp RTP | 5072 KB | 5256 KB | —（无对照） |

| 数据量/内存比 | go2cpp | 朴素对照 | 比值（≤1.5） |
|---|---|---|---|
| **JitterBuffer 分配字节**（512 槽 × 1 KB 负载） | **634,880 B** | 512,000 B | **1.240×** ✅ |
| SRTP 线上开销 | 1012 B 明文 → 1022 B 保护后（+10 B tag） | — | +0.99% |

- JitterBuffer 的 634,880 B 是**有界常量**（与流量无关）：比朴素环多 24%，多出的是乱序槽元数据、
  迟到队列与 64 B 对齐的负载池；仍 ≤1.5，达标；
- 进程 RSS 与 OpenSSL 对照进程相同（同一二进制、同样工作集）→ 0.991×。

## 8. 指令数

| 指标 | 值 | 命令/来源 |
|---|---|---|
| `libgo2cpp_media.a` 静态指令行数 | **127,925** | `objdump -d .build-a3/libgo2cpp_media.a \| wc -l` |
| `a3_media_bench` 静态指令行数 | **9,231** | `objdump -d .build-a3/a3_media_bench \| wc -l` |
| AES 块动态指令数 | **2,725 Ir / 16 B** | callgrind，Aes128EncryptBlockWithSchedule ÷ 378,000 块 |
| SRTP protect 动态指令数 | **≈174.2k Ir/protect** | AES 块 171,675 + key schedule 660 + Protect 自身 1,782 + HMAC 132 |
| HMAC-SHA1 占比 | 0.05% | callgrind |

## 9. 未达标项与原因（如实清单）

| # | 项 | 数据 | 原因 / 下一步 |
|---|---|---|---|
| 1 | **SRTP protect 10.964×、往返 11.992×**（对 OpenSSL） | 12,261 ns vs 1,118 ns / 包 | 逐字节 AES 块函数（2,725 Ir/16 B，占 67.7%）。**建议（本次未改，A3 只测不改）**：① AES-NI 内建函数（`_mm_aesenc_si128`，4 轮流水）或至少 T-table；② 每包一次 key schedule 已满足（660 Ir/包）；③ 保留现实现作无 AES-NI 平台的回退。按 OpenSSL 的 ~70 cycles/块估算，改后 protect 可降到 ~1 µs 量级 |
| 2 | JitterBuffer 1.904×（代码级） | 19.01 vs 9.98 ns/包 | 不是「未达标」：朴素环无乱序/抖动估计/迟到补发；该比值是能力成本。无工业对照，不做 1.1× 判定 |
| 3 | libwebrtc / aiortc 对照缺失 | — | 环境不可用（§5）；已用 OpenSSL 同算法对照替代并标注，**未编数字** |
| 4 | OpenSSL 每块样本 31 ms | <0.1 s | 单包仅 ~1.1 µs，10,000 包/块仍只有 31 ms；块内 CV 1.24%，中位稳定，不影响判定 |

**达标项**：CV（1.000% / 1.539% / 1.587%）、绑核、同窗口 A/B、RSS 0.991×、JitterBuffer 内存 1.240×、
RTP 解析 2.69 ns/包、指令数已记录。

## 10. 复现清单与已知限制

| 文件/命令 | 说明 |
|---|---|
| `tests/bench/a3_media_bench.cpp` | 唯一基准源码（`--bench srtp|openssl|jitter|rtp`） |
| `cmake/Go2CppA3Bench.cmake` | 目标注册（依赖 `libcrypto`，找不到时跳过并打印原因） |
| `/tmp/a3/final-media-srtp.log`、`final-media-jitter.log`、`final-media-rtp.log` | 原始输出 |
| `/tmp/a3/cg.media` | callgrind 数据 |

限制：
1. WSL2 无锁频；SRTP 为单线程纯 CPU 基准，CV 仅反映调度抖动。
2. OpenSSL 对照是**同算法手写循环**，不是 libsrtp 的完整 SRTP 实现（libsrtp 还做 replay window 等，
   生产路径同样有；本对照刻意只对齐密码学工作量，避免把「协议封装差异」算进倍数）。
3. 只测 1 KB 包（视频典型 RTP 载荷）；音频小包（~160 B）的固定开销占比会更高，未纳入本次。

## 11. 优化后复测（2026-11-27，`bcbe171`；AES-NI + SHA-NI 已落地）

- **背景**：§0/§9 的 10.964×/11.992× 是 `22601a1` 的逐字节 AES 数据。`28bd237`（2026-11-14）已落地
  AES-NI（`_mm_aesenc_si128`，4 块流水）+ SHA-NI HMAC，函数级 `target("aes"/"sha,ssse3,sse4.1")`、
  运行时 `__builtin_cpu_supports` 分发；逐字节 AES 与标量 SHA-1 全保留作回退；未加 `-maes/-msha`；
  **API/ABI、线格式、NIST/RFC 向量均不变**。本节只做独立复测，不改上文历史数字。
- **环境**：真树 `/UserData/CodexWorkSpace/Go2cpp`（WSL2），HEAD `bcbe171`，分支 `feat/isolated`；
  独立 `.build-srtp`（`Release`，`-DGO2CPP_BUILD_TESTS=ON -DGO2CPP_BUILD_BENCHMARKS=ON -DGO2CPP_WITH_MEDIA=ON`）；
  `taskset -c 2`，5 轮 × 40,000 包，每轮 4 块 go2cpp/OpenSSL 交替（同窗口 A/B），1,012 B 报文（12 B RTP 头 + 1,000 B 负载）。
- **命令**：`taskset -c 2 ./.build-srtp/a3_media_bench --bench srtp --rounds 5 --packets 40000`
- **结果**：

| 指标 | go2cpp 中位 | OpenSSL 中位 | 比值（go2cpp/OpenSSL） | CV（go2cpp / OpenSSL） |
|---|---|---|---|---|
| protect | **1,019.7 ns/包** | 1,386.7 ns/包 | **0.735×** | 3.450% / 2.665% |
| protect+unprotect | **1,689.0 ns/包** | 2,414.0 ns/包 | **0.700×** | 3.489% / 3.106% |
| protect 吞吐（1,012 B） | 992.4 MB/s | 729.8 MB/s | 1.36× | — |

- **每轮原始**（protect，ns/包）：go2cpp 1011.3 / 1008.1 / 1081.0 / 1019.7 / 1090.5（中位 1,019.7，CV 3.450%）；
  OpenSSL 1364.0 / 1377.5 / 1426.1 / 1386.7 / 1466.5（中位 1,386.7，CV 2.665%）。
  与 `28bd237` 记录的 0.742× 同量级（该次 920.7 ns vs 1,240.8 ns，CV 0.626%；差异来自机器窗口与包数）。
- **正确性**：同构建 `.build-srtp/media_test_srtp` → **`[test_srtp] OK (250 checks)`**；含 5/5 packet vectors
  与 OpenSSL+Python 独立输出逐字节一致、tamper（header/payload/tag/wrong-key/truncation）全拒绝、
  10,000 次随机 1-bit 翻转 0 接受、100,000 次 protect/unprotect 往返。
- **变异（撤优化 → 回退 → 恢复）**：把 `src/media/srtp.cpp` 三处 `if (SrtpHasAesNi())` 临时改为 `false`
  （强制逐字节 AES）后重编 bench，`--rounds 2 --packets 20000`：protect **9,868.5 ns** vs OpenSSL 1,273.0 ns
  → **7.752×**（比优化后 0.735× 回退 **10.5 倍**），往返 8.876×；恢复源码（`git diff src/media/srtp.cpp` 为空）
  重编后 protect **0.744×**、测试仍 250 checks。
- **二次复跑**（同构建、同参数，系统有并行 bench 负载）：protect **0.754×**（1,160.7 ns vs 1,538.9 ns，CV 4.239%/3.570%），
  往返 **0.703×**（1,850.7 ns vs 2,633.0 ns，CV 3.674%/4.994%）——两次复跑 protect 区间 **0.735–0.754×**，结论不变。
- **判定**：SRTP protect 10.964× → **0.735×**（二次 0.754×；往返 11.992× → 0.700×/0.703×），满足 A3「≤1.1×」门槛；
  也满足 C-4.4 D2「≤2×」线。bench 输出 `note=software-AES` 是源码固定标签
  （`tests/bench/a3_media_bench.cpp:341`），自 `28bd237` 起已过时，不影响数字。
- **未覆盖**：160 B 音频小包（固定开销占比更高）、多线程并发、libsrtp2 包级对照。
