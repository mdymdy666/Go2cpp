# relay 审计 R3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

## 挑战 C7 的「真修」

| 挑战 | 结果 |
|---|---|
| 是否只改文档没改行为 | 行为本来就允许复活（Close 锁外执行），修复是**把不成立的保证从契约里删掉**并补测试固化；这是正确处理，不是粉饰 |
| 测试是否真能失败 | 用例断言：CloseKey 后 Lookup 非空（复活）、第二次 CloseKey 后才空、100 轮竞争不崩溃（test_hub.cpp:206-240）。若实现改回「关闭后必空」，第一条断言会红——**变异入口有效** |
| 是否有遗漏的强语义 | `CloseKey` 返回值仍只表示「调用时 key 存在」；并发下返回值不能用于判空。L1（P3）成立，报告未列 |

## 挑战「7/7 测试通过」

- `two-platform-subset-2026-11-23:17` 记录 relay 7/7、CloseKey 符号 0/undefined 0；本轮未复跑（无构建）。
- FORCE_INLINE 是头文件内联，`nm` 检查的是旧二进制兼容性；本轮未验证当前 HEAD 的 ABI，但头文件仍标 `GO2CPP_FORCE_INLINE`（hub.hpp:381、402），形态未变。

## 未覆盖分支

- `relay_pipe.cpp`（1023 行）的 splice/转发路径未读；
- `lease.cpp`（697 行）租约续期/过期竞争未读；
- `splice_pipe.cpp`（574 行）的 fallback 路径未读；
- 未跑 relay 测试。

## 已修声称复核

- C7：**真修**（文档 + 测试 + 台账三方一致，`ea6616e`）。
- CloseKey ABI：历史修复（`d7d63ab`）记录完整，本轮未复现。

## R3 结论

C7 复核通过；relay 无 P0/P1 证据；L1 为新增 P3。**relay 是本批唯一实现「声称-代码-测试」三方一致的模块**，但结论仅覆盖 Hub，不覆盖 pipe/lease。
