# media 二次滚动：从 T2 四维到九阶段（2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（非 `E:\CodexWorkspace\Go2Cpp` 旧副本），分支 `feat/isolated`，HEAD `884420f`。
> 输入：`docs/reports/t3/t2-4dim-final-2026-11-29.md`（T2 四维）、`docs/research/media-gap.md`（本轮差距矩阵）、
> `docs/reports/t3/three-piece-why-rest24-2026-11-29.md:media`（九阶段缺口归因）。
> 本文只做「滚动计划 + 本轮落点」，数字以 `docs/reports/t3/module/media.md` §10 为准。

## 1. R0：T2 基线（已完成，不重复）

| 维度 | 结论 | 关键数字 |
|---|---|---|
| DTLS 同口径 | ✅ | A 0.968×（208.7 vs 215.6 µs）、B 1.020×（224.9 vs 220.5 µs） |
| 视频编码 | ✅ | H.264 973.2 µs / CV 0.068%；四后端（H.264/MJPEG/MPEG-4/VP8） |
| 测试 | ✅ | DTLS 10,217 / video 4,737 / audio 459,401 / SFU 103,853 / RTCP 183,557 / jitter 17,476 = 764,287 checks / 0 |
| 裁剪 | ✅ | `media-standalone`（g2cmedia）101 文件 / 49,544 行 / 4-4 tests |
| 九阶段缺口 | — | ①❌ ②🟡 ③🟡 ④🟡 ⑤🟡 ⑥❌ ⑦❌ ⑮🟡（`three-piece-why-rest24` §4） |

## 2. R1：本轮第一轮滚动（已执行）

1. **① 调研**：新增 `media-industry.md` 45 行，锁定 6 WebRTC + 5 FFmpeg + 4 GStreamer 对照点；
   结论：jitter 的「naive 环」不是同功能对照，1.873× 不能作为工业差距结论。
2. **② 差距**：新增 `media-gap.md` 92 行，把「生命周期审计」升级为**所有权/借用表**（8 类对象），
   并量化 8 条热路径拷贝次数：RTCP `EncodeCompound` 为 **2N 次**（每块 vector + insert），是唯一可低成本消除的拷贝。
3. **③ 滚动**：本条 + §3 的 R2 任务清单。
4. **④ 开发**（本轮）：按「先架构、可量化」选 **SRTP 批量加解密**（复用 AES key schedule）+
   **RTCP 单缓冲构造**；顺带修 D1（`srtp.cpp:764` ROC 下溢，P1，1 行 clamp）。
5. **⑤ 三件套①**：架构自检 6 项、objdump（jitter/SRTP/RTCP）、L1/L2（jitter 1e6）、
   L3 10 万固定种子、L4 ≥3 场景、L5 混合、L6 变异、2 库×5 维（OpenSSL/FFmpeg + 参考实现）。

## 3. R2：待滚动项（本轮不做，留档）

| # | 项 | 原因 | 建议动作 |
|---|---|---|---|
| R2-1 | 传输抽象基类（3 处接线 + 新类） | 超本轮预算（改公共头 + 全量重编） | 单独任务，先加 `IRtpTransport` 再迁 3 处 |
| R2-2 | D2 SRTP 重放窗口未接入 Transport | P1 安全债，需 ROC+Window 接收器 | `Transport` 内置 `SrtpReplayWindow`，默认开启 |
| R2-3 | 真实弱网（tc netem）联合压测 | 需要 root/网络命名空间 | 用用户态丢包/乱序注入替代（本轮 L4 已做） |
| R2-4 | X11/SDL2 真窗口验证 | 无显示设备时的能力位口径 | 保持「能力位 + 文档」 |
| R2-5 | MJPEG/MPEG-4 解码侧 PSNR | 只测了编码侧 | 接入 FFmpeg 解码器回环比 |

## 4. 口径裁定（jitter 1.873×）

- 现口径：`JitterBuffer`（512 槽、乱序重排、自适应目标延迟、迟到队列）vs「naive 环（只 memcpy + 顺序弹出）」。
  两者**功能不对等**，1.873× 是「能力成本」，不能当作「比工业实现慢 1.87 倍」。
- 本轮补「同功能参考实现」（期望序号 + 重排窗口 + 迟到计数 + 固定目标延迟）同窗口 5 轮；
  仍以 ≤1.1× 为达标线；若参考实现本身比 naive 慢，则说明 1.873× 大部分来自重排逻辑而非实现质量。
- 第二库口径：OpenSSL（SRTP/DTLS 原语，0.739×/0.968×）与 FFmpeg（H.264 编解码，973.2 µs）
  已是两个独立工业库；jitter 的第二对照用参考实现，**不冒充库**，报告里如实标注。

## 5. 验收（本轮结束条件）

1. `media_test_jitter_buffer`/`media_test_srtp`/`media_test_rtcp`/`media_test_a2_mixed` 全绿，checks 数不低于 T2；
2. `a3_media_bench --bench jitter/srtp` 5 轮中位 + CV，SRTP 批量相对逐包有可解释的差值；
3. objdump 三路径指令数落盘；18 类前 5 有物理下限；
4. `docs/reports/t3/module/media.md` §10 + 矩阵 media 行更新并 commit。
