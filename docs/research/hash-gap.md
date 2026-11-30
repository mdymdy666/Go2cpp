# hash 模块 · 差距矩阵与二次滚动（九阶段 ②③）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，HEAD `258889f`（2026-11-29），分支 `feat/isolated`。
> **读代码来源**：`include/go2cpp/hash/*.hpp`（1,754 行）+ `src/hash/*.cpp`（2,024 行）
> + `tests/hash/*`（5 文件）+ `bench/hash/bench_sha256_blocks.cpp`（本轮新增）。
> 判据沿用 `96-task3-plan.md`：每个「有」都要 file:line，每个「缺」都要最小实现。

## 1. 现状（按代码逐项核实）

| 能力 | 现状 | 证据 |
|---|---|---|
| SHA-256 SHA-NI | 已实现 16 组 × 4 轮 `sha256rnds2`/`msg1`/`msg2`，`target("sha,sse4.1")` 单函数编译 | `src/hash/sha256.cpp:210-360` |
| 运行期分派 | 手写 CPUID leaf 7 EBX[29]（MinGW 不接受 `__builtin_cpu_supports("sha")`）；`GO2CPP_HASH_DISABLE_SHA_NI` 强制标量 | `src/hash/sha256.cpp:390-420` |
| 多块批量（内部） | `TransformRange`；`Write` 一次算出剩余块数后一次调用 | `src/hash/sha256.cpp:449-452`、`:524-530` |
| 流式零拷贝 | 整块路径把用户指针直交压缩函数（0 次 memcpy），只有尾部进 `m_buffer` | `src/hash/sha256.cpp:516-547` |
| 公开批量 API | **本轮新增** `Sha256::DigestMany`（N 条消息一次调用 + 预取） | `include/go2cpp/hash/sha256.hpp:110-140`、`src/hash/sha256.cpp:625-645` |
| CRC32 硬件 | IEEE 走 PCLMUL 折叠、Castagnoli 走 `crc32q`；表驱动回退 | `include/go2cpp/hash/crc32.hpp:139`、`src/hash/crc32.cpp:303` |
| 一次性路径 | `Digest` 整块批量 + 单次填充；填充缓冲按实际 `padded` 清零（本轮） | `src/hash/sha256.cpp:590-625` |
| ARM64 | **未接入** Crypto Extensions，`HardwareAccelerated()` 诚实返回 false（已知限制 #37） | `src/hash/sha256.cpp:45-80` |

## 2. 差距矩阵（8 项，对应盘点「缺 8 项」）

| # | 机制 | 现状 | 差距 | 最小实现 | 本轮 |
|---|---|---|---|---|---|
| 1 | 汇编证据（指令数） | 无 objdump 数字 | 三件套「第二件」缺 | `objdump -d` 统计 `sha256rnds2/msg` 与压缩函数指令数 | **做** |
| 2 | 工具证据（IPC/cache） | 无 | WSL2 无 `perf_event`（D8：L1 物理不可得） | objdump 静态计数 + 标 L2，不伪造 IPC | **做（L2）** |
| 3 | 18 类优化对照 | 无 | 三件套「第二件」缺 | 逐类填「用了/没用 + 理由 + 证据」 | **做** |
| 4 | 变异验证 L6 | 历史一次（`m_buffer_len` 改 0） | 本轮需重做且对应新代码 | 改 `DigestMany` 槽位步长 / `padded` 判定 | **做** |
| 5 | ≥2 库 × 5 维 | 只有一次 `openssl speed` | 对照库与维度不足 | OpenSSL 3.0.13（SHA-256/SHA-1/MD5）+ Go 1.23 `crypto/sha256` | **做** |
| 6 | L1/L2 六层粒度 | L1–L5 有；L2 是「1 GiB 计时」 | 缺「1e6 块」粒度与 5 轮 CV | `bench/hash/bench_sha256_blocks.cpp`：1e6×64 B、5 轮中位 + CV | **做** |
| 7 | L5 混合 | 8 线程 + 慢喂入 + 取消 + 篡改对拍，40 checks | 已达标 | 复验 | **复验** |
| 8 | 跨消息多路 SIMD | 无（单流 SHA-NI） | BLAKE3 `hash_many` 形态 | 2 路 SHA-NI 交错（每路 4 state + 4 msg，正好 16 XMM） | **不做**（时间 + 需独立 FIPS 对拍） |

## 3. 二次滚动（3 项误判 / 过时表述修正）

| # | 原表述 | 实际（读代码 / 本轮实测） | 处置 |
|---|---|---|---|
| 1 | 旧报告「SHA-256 **448 MiB/s**」 | 那是**标量**路径：本轮实测标量 400.22/420.79/427.65 MiB/s（`GO2CPP_HASH_DISABLE_SHA_NI=1`）；硬件路径 2,282–2,314 MiB/s。两者相差 5.5× | 报告改为双路径并列；448 作为标量基线保留，不再当作「SHA-256 性能」 |
| 2 | 「批量 API 已有（`TransformRange`）」 | `TransformRange` 是**私有**实现细节，`sha256.hpp` 没有公开批量入口；外部只能逐条 `Digest` | 本轮新增 `DigestMany`（1 项 1 commit） |
| 3 | 「SHA-NI 已无优化空间」 | `CompressBlocksShaNi` 逐块调用 `CompressShaNi`，每块多做 2 load + 2 store + 8 条 shuffle（状态重排） | 记录 backlog：循环内状态驻留，估算 3–8%，需同窗口 A/B 才可采纳 |

## 4. 不做清单（附理由，如实）

- **ARM64 Crypto Extensions**：无 ARM64 实机、无 qemu-aarch64 验证环境；未验证的加密指令不进 TLS 关键路径（错误哈希比慢更糟），保留 #37。
- **HMAC / SHA-224 / SHA-384 / 状态序列化**：`hash.hpp` 文件头已列 C 类不做的职责与调用方理由，本轮不扩 API 面。
- **跨消息 2 路 SIMD**：见 §2 #8；另需「1e6 条消息逐字节与 FIPS 向量对拍」的独立测试，本轮预算不足。
- **L1 物理计数**：WSL2 无 `perf_event`，按 D8 以 objdump 静态证据替代，等级标 L2（不谎报 L1）。
