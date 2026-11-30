# media 审计 R3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

## 挑战 0.735× 性能结论

| 挑战 | 结果 |
|---|---|
| 0.735× 是否可复现 | 本轮**未复跑**。证据链为 c44-industry-compare:76-77（5 轮×40,000 包、taskset -c 2、CV 3.45%）+ 代码 AES-NI 4 块流水（srtp.cpp:313-400）；可信度中高，属历史数字 |
| 是否可能测的是空实现 | 反向证据：强制软件 AES 变异复现 7.752× 回退（`a3-media-bench.md §11`），说明 bench 确实走加密路径 |
| 结论边界 | 0.735-0.754× 仅对 AES-NI 机器；无 AES-NI 回退路径无数据，不能外推 |

## 挑战「已修」声称

- 报告称 SRTP 历史 10.964× 已消除（AES-NI 落地 `28bd237`）；代码 `srtp.cpp:33-34` 明写「整 TU 不加 -maes，靠函数级 target(aes)」，与「无 AES-NI 也能跑」一致，未发现伪造。
- 报告称 examples 链接失败未修——与 src/net 两库存在矛盾，但「库存在」不等于「examples 已接线」，不判报告错，标未复核。

## 未覆盖分支

- SRTP replay window（重放保护）与 key lifetime 未读；
- DTLS-SRTP（dtls_srtp.cpp 650 行）未读，真实 DTLS 未验证（报告 §7.3 自认）；
- 未跑任何 media 测试/bench（父 agent 全量 ctest 进行中）。

## R3 结论

性能结论**有条件成立**（AES-NI 路径、历史复测）；安全 6 项未闭环，不能给「达标」终判。建议下一轮专项：unprotect 常量时间比较 + replay window + 回退路径 bench。
