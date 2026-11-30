# compress 审计 R3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 目标：挑战 R1「D1/D2 已修」结论，找未覆盖分支与回归风险。

## 复核 D1 修复是否完整

- 分块点：`EmitStoredBlock` 在 `:199-236` 按 `kMaxStoredBlockSize` 分块，LEN 写 `count`（`:236` 上下），NLEN 写 `~count`。**若调用方一次传入 >65535 且未走分块循环**，仍需确认所有调用点都经过分块。R1 只看了函数体，未穷举调用点 → 标「部分复核」。
- 回归风险：分块后每个 stored block 5 字节头（BFINAL/BTYPE + LEN/NLEN），压缩率在不可压缩数据上略降；属正确性优先的合理取舍。
- 测试证据：`go2cpp_compress_test` 等 3 个目标 3/3 通过（`.build-t4-compress`），但**未跑 4 GiB 边界的实测**（耗时不可接受），D2 的 64 位修复只有静态证据 + commit 描述。

## 复核 D2 类型是否全改

- `StreamPosition` 在 `:602` 出现，说明 `m_block_start`/`m_consumed` 已是宽类型；`m_total_in` 亦独立累加（`:331`）。
- 残留 32 位：`:162` `static_cast<std::uint32_t>(m_buffer & 0xFFFFFFFFU)` 是位缓冲输出，非流位置；`:525` `isize` 是 gzip 规范字段。均非缺陷。
- 结论：D2 修复成立。

## 未覆盖分支

- `kMaxStoredBlockSize` 是 `inline constexpr std::size_t`，若未来有人把 `kBlockSize`（`:419`，32 KiB）调大，分块逻辑仍在，安全。
- 动态 Huffman 编码不支持（设计取舍，报告 §2 已写），非缺陷。

## 挑战 R2

- R2 第 5 节给 ✅，但本轮只跑 3 个 ctest，未逐 API 重扫；降级为 **⚠ 自述未复核**，不推翻。
- 性能 ⚠ 成立。

## 矛盾

- 报告 §1 D1 仍写「当前正确但有隐患」，代码已按建议修；报告未更新 → **报告过期**。

## 收敛判定

**收敛**：0 P0/P1/P2；3 个 P3（D3、D4、Z1/Z2 注释类）。测试 3/3 通过。
