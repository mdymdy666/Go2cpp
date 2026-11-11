# 模块 × 四维矩阵

> 四维：**跨平台**（Windows 是否真实工作/显式能力位）· **测试增强**（大数据/随机/多场景/混合）
> · **性能**（CV<5% 数字 + 工业对比）· **正确性**（≥3 次独立审查、无 P1+）
> 状态：✅ 达标 ｜ 🟡 部分 ｜ ⏳ 未开始 ｜ ❌ 有缺口
> 末尾「证据」列只写**可复跑命令或提交 hash**，不写「应该没问题」。

| 模块 | 跨平台 | 测试增强 | 性能 | 正确性 | 证据 / 备注 |
|---|---|---|---|---|---|
| platform | ✅ | 🟡 | ⏳ | 🟡 | `d5f2377`；R3 收敛；测试有边界与变异，缺大数据量 |
| network | ✅ | 🟡 | ⏳ | 🟡 | `5bd655a`；Windows 4 个测试全过；缺压测 |
| concurrency | ✅ | 🟡 | ⏳ | 🟡 | `d34bb18`（跨 M resume、asm 守卫、MXCSR）；R3 未起 |
| io | ✅ | 🟡 | ⏳ | 🟡 | 随 network |
| storage/kv | ✅ | 🟡 | 🟡 | ✅ | `adb83dc`；68702 checks；R3 收敛；`2924169` 补 Close/Options/Flush 回归；性能 CV 5–9% 未达 <5% |
| tunnel | ✅ | 🟡 | 🟡 | ✅ | `7f5d906`；Linux 216 / Windows 215 checks；R3 收敛 |
| p2p | ✅ | 🟡 | ⏳ | 🟡 | `39f2379` 拆门；8 测试全绿；R3 未起 |
| rpc | ✅ | 🟡 | ⏳ | 🟡 | `845db09`；双平台全绿；R3 未起 |
| os | ✅ | 🟡 | ⏳ | 🟡 | `959f75f`；Linux 17/17；Windows 链接通过 |
| bento | 🟡 | 🟡 | ⏳ | 🟡 | transport ✅；ws_server ✅ 双平台 83/0（`f6228da`）；link_server Windows **1469/0 PASS** 但偶发卡死（1/2）+ case8 52.8s（Linux 2.4s，22×）；omni_server_m1 Linux 273/0、Windows `failures=2`（966 请求失败 + 967/968 计数，待明细） |
| media | 🟡 | 🟡 | ⏳ | ⏳ | `04e68bb` 拆门；Windows 是桩（X11/SDL2/ALSA 能力为 0） |
| debug | ✅ | 🟡 | ⏳ | ⏳ | `ab027d6`；DebugServer 显式失败 |
| logging | 🟡 | ⏳ | ⏳ | ⏳ | 有 `_WIN32` 分支但无平台断言 |
| distributed | 🟡 | ⏳ | ⏳ | ⏳ | 1 个跨平台测试，覆盖弱 |
| tools | 🟡 | ⏳ | ⏳ | ⏳ | 纯头文件层，0 跨平台测试 |
| app | ❌ | ⏳ | ⏳ | ⏳ | 依赖 bento，默认 OFF |
| path / rd_net / relay / frame / json / error / … | ✅ | 🟡 | — | — | 随底座，无独立跨平台缺口 |

## 下一步优先级（按 ROI）

1. **P0 收尾**：bento 剩余 3 项 → 44 个测试全绿/全 SKIP；
2. **P1 跨平台**：logging / tools / distributed 的 Windows 断言；media 能力位文档化；app 随 bento；
3. **P2 测试增强**：先从 storage / tunnel / p2p（已有大量测试的）补大数据与随机；
4. **P3 性能**：先做 storage（已有 kv_bench）与 tunnel（已有场景 9）；
5. **P4 正确性**：每模块 ≥3 次 R3，按 `docs/plans/audit-loop-paradigm.md` 执行；
6. **P5 WebRTC**：见 master plan §0 大任务 2。
