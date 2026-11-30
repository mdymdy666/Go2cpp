# 文档修正临时清单（E-3 必须改 13 条）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 任务给定 HEAD：`e947cb0`。开工时真树已被 L80 推进到 `d81ff30`（`docs(longrun): L80 …`，仅 `docs/longrun/10-progress.md`），代码未变。
- 真树：WSL `/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp`）。只改文档，未 commit。
- 验收命令：`cd /UserData/CodexWorkSpace/Go2cpp && git diff --stat`（8 个文件，全部 `*.md`）。

## 一、必须改 13 条（13 改 / 0 不成立）

| # | 文件:行（原报告） | 改了什么 | 依据（复跑结果） |
|---|---|---|---|
| M1 | `important_docs/webRTC/04-rtp-rtcp-nack-fec.md:481` | 「RTCP 复合包（G7）未落地」→「已落地」，补 `rtcp_packet.cpp` 598 行 / `srtcp.cpp` 388 行、SR/RR/SDES/BYE + NACK/PLI/FIR、length %4、E-flag；保留「基线 `47b4adc` 时未落地」历史注 | `git log -1 --oneline -- include/go2cpp/media/rtcp_packet.hpp` → `245c6b5`；`wc -l` → 598/388 |
| M2 | `04:22` | 缺口表删「无 RTCP 复合包/SRTCP」，改为「原语已实现（G7/G9），未接发送路径」 | 同上；`ls src/media/rtcp_packet.cpp src/media/srtcp.cpp` 均存在 |
| M3 | `03-dtls-srtp.md:240` | 「没有 RTCP，因此没有 SRTCP」→「RTCP 复合包与 SRTCP 均已实现（`245c6b5`），未接 transport」 | 同 M1；`grep -n 'class SrtpSession' srtp.hpp` → `:380` |
| M4 | `03:349` 差距表 SRTCP 行 | 现状「无 RTCP / 无 SRTCP」→「`srtcp.cpp` 388 行（G9）/ `rtcp_packet.cpp` 598 行（G7）；包保护已实现，transport 未接线」 | 同 M1、M3 |
| M5 | `05-jitter-buffer-pacer.md:23` | 缺口表「无 RTCP 复合包（G7）」→「已落地（`245c6b5`），仍未接发送路径」 | 同 M1 |
| M6 | `08-gap-plan.md:129` S8 行 | 「无 RTCP，因此无 SRTCP」→「已实现（G9，`245c6b5`）；transport 未接线」；文首加「完成状态（2026-11-13 回填）」注，说明本文是计划快照、其余行按 git log 复核 | 同 M1；08 文首 HEAD `905965d` |
| M7 | `01-overview.md:212` | 「没有 RTP 层 NACK…也没有 RTX 流」→「NACK/RTX 原语已实现（G5，`8858f76`；`rtx.hpp` 459 行），未接发送路径」 | `git log -1 --oneline -- include/go2cpp/media/rtx.hpp` → `8858f76`；`wc -l` → 459 |
| M8 | `01:269` 差距矩阵 | 「无 RTX/NACK」→「NACK/RTX 已实现、发送路径未接线」 | 同 M7 |
| M9 | `01:288` 差距矩阵 | 现状「无（SACK…）」→「`NackGenerator`/`RtxCache`（G5），未接发送路径」；最小路径改为接 `NackGenerator::OnPacket` | 同 M7；`grep -n 'class NackGenerator' rtx.hpp` → `:396` |
| M10 | `01:329` | 删除「SRTP/NACK 复跑 grep 仍 0 命中」的错误断言，改为「视频无 RTP 仍成立；SRTP/SRTCP/NACK/RTCP 已有实现文件，transport 未接线」 | `grep -rn 'srtp' src/media/*.cpp \| wc -l` → 19；`srtp.cpp` 729 行、`rtx.cpp` 存在 |
| M11 | `04:51-53` | P/X/CC「未实现」→「`RtpPacketView` 已解析（`rtp_packet.hpp:64/:66`，G1）；`DecodeRtpHeader` 仍要求 0」 | `grep -n 'padding\|csrc_count\|payload_bytes' rtp_packet.hpp` → `:64/:66/:77` |
| M12 | `08:135` R5 行 | 音频 4B 私有头「现存差距」→「已去（G15，`94c74fa`）；默认标准 RTP 不写，`kLegacyFragment` 仅兼容旧对端模拟」 | `git log -1 --oneline -- src/media/audio.cpp` → `94c74fa`；`audio.hpp:464` 注释；`grep frag_index audio.cpp` 0 命中 |
| M13 | `docs/INDEX.md:117` | ctest 统计 230/80/20 → 364/87/40（与 README、testing.md 统一） | 见下「P0」 |

## 二、同源连带修正（均为报告 13 条同一事实的重复表述，不另立条目）

| 文件:行 | 改了什么 | 依据 |
|---|---|---|
| `04:500` | §5 差距矩阵 RTCP 行「无」→「`rtcp_packet.cpp`（G7），transport 未接线」 | 同 M1 |
| `03:189` | 「没有 ROC/包索引概念」→「SRTP 已实现 48 位索引/ROC（G8）；窗口仍 64」 | `srtp.cpp`；`srtp.hpp:106 kSrtpReplayWindowBits = 64` |
| `03:293` | §8.1「缺 AES-CM/HMAC/索引/ROC/SRTCP E-flag」→「已补；仍缺 GCM/HKDF/证书/DTLS」 | `245c6b5`、`srtp.cpp`/`srtcp.cpp`；`aes_gcm`/`hkdf` 仍 0 命中 |
| `03:345-347` | §9 差距表 SRTP 加密/认证/ROC 三行「无/不兼容」→ 已实现包级 AES-CM/HMAC-SHA1/48 位索引，transport 未接线 | 同上 |
| `03:365` | 「SRTCP 等 RTCP 就绪后再做」→「已实现（G9），剩余接线」 | 同 M3 |
| `03:373` | 旧结论表「DTLS/SRTP 仍无」→「DTLS 仍无；SRTP 已实现」 | 同上 |
| `03:378` | 「硬缺口含 SRTP/SRTCP 包级保护、ROC/窗口」→ 已补，仍缺 DTLS/证书/use_srtp/导出 | 同上 |
| `01:142` | 「无 SRTP，grep 0 命中」→「SRTP/SRTCP 已实现，19 命中；DTLS 未实现」 | `grep` 19 |
| `01:146` | 「SRTP 索引/ROC/窗口/E-flag 全缺失」→「已由 G8/G9 实现；剩余 DTLS 与接线」 | 同上 |
| `01:264`、`01:284`、`01:300` | §4 对照表 / §5 矩阵 / 旧结论表：SRTP 行「无（明文）」→「`srtp.cpp` 已实现，transport 未接线」 | 同上 |
| `01:327` | 列表标题「未修正/保留原结论」→「第二遍复核结果（保留与推翻分列）」，因其中一条已被推翻 | 文本自洽 |

## 三、P0：ctest 真实值（统一口径）

**结论：364 / 87 / 40（2026-11-13 实测，HEAD `d81ff30`，代码同 `e947cb0`）。**

复现命令（干净目录，不与既有 `.build-bento-wsl` 旧缓存混用）：

```bash
# 主构建（README/CI 命令 + SQLite，测试构建默认打开 app/media/go_api）
cmake -S . -B .build-docfix -DCMAKE_BUILD_TYPE=Release \
  -DGO2CPP_WITH_BENTO=ON -DGO2CPP_WITH_MCP=ON -DMCP_BUILD_TESTS=ON \
  -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_APP=ON -DGO2CPP_WITH_P2P=ON \
  -DGO2CPP_WITH_SQLITE=ON -DGO2CPP_BUILD_OS_MONITOR_TESTS=OFF
ctest --test-dir .build-docfix -N | tail -1     # Total Tests: 364

# bento+mcp（BUILD_TESTS=OFF，不传 MCP_BUILD_TESTS）
cmake -S . -B .build-docfix-bm2 -DCMAKE_BUILD_TYPE=Release \
  -DGO2CPP_WITH_BENTO=ON -DGO2CPP_WITH_MCP=ON -DGO2CPP_BUILD_TESTS=OFF \
  -DGO2CPP_BUILD_OS_MONITOR_TESTS=OFF
ctest --test-dir .build-docfix-bm2 -N | tail -1  # Total Tests: 87

# mcp+osmon（BUILD_TESTS=OFF，不传 MCP_BUILD_TESTS）
cmake -S . -B .build-docfix-os2 -DCMAKE_BUILD_TYPE=Release \
  -DGO2CPP_WITH_BENTO=OFF -DGO2CPP_WITH_MCP=ON -DGO2CPP_BUILD_TESTS=OFF \
  -DGO2CPP_BUILD_OS_MONITOR_TESTS=ON
ctest --test-dir .build-docfix-os2 -N | tail -1  # Total Tests: 40
```

字段说明：
- 旧 `.build-bento-wsl` 实测 339，是过时 cache（`GO2CPP_WITH_MEDIA=OFF`、`GO2CPP_WITH_GO_API=OFF`、`GO2CPP_WITH_SQLITE=ON`），并非当前从零配置。
- 主 364 构成：199 go2cpp + 58 bento + 18 media + 13 distributed + 12 app + 9 p2p + 8 relay + 7 go_api + 6 error + 5 rd_net + 2 reflect + 27 MCP/其他（21 MCP + 6 单例）。
- README 构建命令补 `-DGO2CPP_WITH_SQLITE=ON`（与 `scripts/ci.sh:177` 一致），否则从零 configure 只有 362（少 storage 2 项）。
- `docs/testing.md` 三张测试地图按实测 `ctest -N` 逐项重建：364/87/40 行；集合校验**缺失 0、多余 0**。
- 三处（`README.md:319`、`docs/testing.md:11` 与 profile 表、`docs/INDEX.md:117`/`:238`）统一为 364/87/40；旧 294/81/21、230/80/20 仅作为历史快照保留并标注日期。

## 四、未完成 / 既有问题（如实标注）

- 未跑全量 `ctest`，故未写「364/364 passed」；`docs_consistency` 的 N/N passed 断言仍为 False（既有：README/testing 保留 288/288 等历史声明，与当前登记总数不符）。此项在本次改动前即失败，未用伪造通过数掩盖。
- 未 commit（按要求）。
- `.build-docfix*` 临时构建目录与临时脚本已清理。
