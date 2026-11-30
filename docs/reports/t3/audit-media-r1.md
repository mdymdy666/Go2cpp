# media 审计 R1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- HEAD `d26f29c`；范围 `src/media`（26 cpp）/`include/go2cpp/media`（25 hpp），约 27,290 行；本轮只精读 `src/media/srtp.cpp`，覆盖约 4%。
- 已知性能证据：SRTP protect **0.735×** vs OpenSSL（`c44-industry-compare-2026-11-27.md:76-77`，`bcbe171` 复测，1019.7ns vs 1386.7ns，CV 3.45%；二次 0.754×）。

## 缺陷/风险

| ID | P | file:line | 问题 | 影响 |
|---|---|---|---|---|
| M1 | P2 | `src/media/srtp.cpp:183-217` | AES-NI 路径依赖运行时检测 + 函数级 target(aes)；无 AES-NI 走逐字节 S-box（:6-8 声称逐字节一致） | 0.735× 仅对 AES-NI 机器成立；回退路径无 bench（历史 10.964× 或即回退路径） |
| M2 | P2 | `src/media/srtp.cpp:400-430` | 密钥扩展/单块加密有运行时分支，但 SRTP 认证 tag 是否常量时间比较本轮未确认（grep 未命中 CRYPTO_memcmp） | 若 tag 用普通 memcmp，存在时序侧信道 |
| M3 | P3 | `docs/reports/t3/module/media.md:6` | 报告头自述「2026-11-26 起被 v2 组报告取代，引用前须按当前 HEAD 复核」 | 8 节结论时效依赖 v2 报告，本批未读 v2 |
| M4 | P3 | `module/media.md:20` | 报告称 examples/media_e2e、audio_e2e 链接失败（缺 fec_controller/reorder_histogram），而两库源码存在 | 可能已修或报告过期；本轮未复跑 examples |

## 未覆盖

- 26 个 cpp 仅读 srtp.cpp 的 AES-NI 框架；audio(3168)/signaling(2665)/transport(1044)/jitter(1043) 全未读。
- 未跑 media 测试（父 agent 在跑全量 ctest，避免争用）。

## R1 结论

0 P0/P1 新发现；2 P2（M1 性能条件性、M2 认证比较待核）+ 2 P3。**性能结论有条件成立**。
