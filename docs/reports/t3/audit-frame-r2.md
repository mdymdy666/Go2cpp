# frame D 阶段审查 r2（标准对照）

> 基线：`9b78edb`。对照 `docs/reports/t3/module/frame.md`（8/9/10/11 节，缺陷表在 §8、API 矩阵 §9、安全 §10）。

## 章节对照

| 节 | 报告主张 | HEAD 核验 | 判定 |
|---|---|---|---|
| §8 A 长度溢出 | 「不成立」：`frame_codec.cpp:143-151/170/321-333` 无截断 | 与代码一致；上界 0x80000FFC | ✅ |
| §8 B CRC | 覆盖 header+payload，帧尾读取正确 | `:179-182`/`:346` 一致；`test_frame_extra` 逐字节翻转通过 | ✅ |
| §8 C error_bridge | 生产零引用（仅测试 `test_frame_codec.cpp:26/1151-1211`） | 本轮未重复 grep，沿用报告结论 | ⚠️ 未复核 |
| §8 F-2 | `Encode/Feed` 只捕 `bad_alloc`，`length_error` 逃逸（`:153-163/209-216`） | 代码仅两个 `catch (const std::bad_alloc&)`（`:158/:211`），无 `length_error` | ✅ **仍存在** |
| §8 F-3 | `:255` 无下溢防御 | 一致 | ✅ |
| §8 F-4 | `:345-351` got/want 颠倒 | 一致：`want=wire`、`got=computed` | ✅ |
| §9 API 矩阵 | 「100%（`grep` 声明 → 测试 file:line）」 | 本轮未逐 API 重放；`test_frame_codec.cpp`/`test_frame_extra.cpp` 可运行 | ⚠️ 未独立复核 |
| §10 安全 6 项 | 4 项无问题、1 项需修（F-2） | 与代码一致 | ✅ |
| §11 证据 | B1：checks=2,046,242，1e6 帧 5.52 Mframes/s | 本轮旧二进制 `117,792`（未含 B1 扩容） | ⚠️ 基线不同，不矛盾 |

## 安全 6 项（HEAD）

1. **整数溢出**：`uint32 length` 提升 `uint64` 比较（`:321-323`）；`header_len ∈ [12,4096]` 由 `Valid()` 保证 → 无问题（附 F-2 可移植性备注）。
2. **越界**：帧头读取前保证 `size >= header_len >= 12`（`:238-247`）；payload 区间由已验证 `frame_bytes` 反推 → 无问题。
3. **生命周期**：`Frame::payload` 是拷贝（`:359`）；`Feed` 不保存 `data` 指针（`:227-234`）→ 无问题。
4. **UB**：无 `reinterpret_cast`/严格别名；`memcpy` 源目标不重叠 → 未发现。
5. **输入验证**：magic/version/length 各有错误码（`:304-330`）；`max_payload` 硬上限缺失（F-7）。
6. **错误处理**：畸形后 `m_buffer.clear()`（`:251/:265`）；已解帧保留；**F-2 异常逃逸**是唯一缺口。

## 矛盾

- §8 与 §10 内部一致，均把 F-2 标 P2「需修」——**与 HEAD 一致，无过期**。
- §11 的 2,046,242 checks 与本轮 117,792 差异来自测试规模（B1 扩容 100,000 帧），不是代码回退；报告未在 §8 标注该基线，属可读性问题（P3 文档）。

## 结论

报告与代码基本同步；P1=0，P2=3 维持。唯一需修仍是 F-2（`length_error`）。
