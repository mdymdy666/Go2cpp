# frame D 阶段审查 r3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`9b78edb`。挑战 r1 的 P 级、复核报告「不成立」论证、找未覆盖分支。

## 挑战

| # | 挑战 | 检验 | 结果 |
|---|---|---|---|
| A1 | F-2 是否真能触发？`vector::resize` 先抛 `length_error` 还是 `bad_alloc`？ | `std::vector::resize(n)` 在 `n > max_size()` 抛 `length_error`（标准 [vector.capacity]）；`Encode` 仅捕 `bad_alloc`（`:158`） | **可逃逸**；32 位进程 `max_size≈2^32/sizeof`，配 `max_payload=INT_MAX` 需约 2 GiB，可达边界；P2 成立 |
| A2 | F-1 是否只是文档问题？ | 篡改 length 后 `ValidateHeader` 只查 `length <= max_payload`（`:321-330`），不查 CRC；随后等待 `frame_bytes` 字节（`:353-354`） | 语义确为「延迟检测」，非内存安全问题 → P2 合理 |
| A3 | F-3 下溢是否可被外部输入触发？ | `FeedImpl` 先 `m_buffer.resize(old+count)` 再循环；`frame_bytes <= m_buffer.size()` 由上一轮提取后擦除保证（`:251-259`） | **当前不可触发**，P3 成立 |
| A4 | F-4 是否只是命名问题、报错仍可诊断？ | `:347-350` 打印 `got`=computed、`want`=wire；读者会把「本地算出的期望值」当实际收到值 | 属误导性诊断，P3 成立 |
| A5 | F-5 死代码是否已被生产引用打破？ | `git grep ToErrorPtr` 未重跑；报告 §8.1 C 给出去重 grep 证据 | **未复核**（如实），维持 P2 待证 |
| A6 | 报告 §11 的 2,046,242 checks 是否说明本二进制旧？ | 本轮 `.build-t4-frame` 117,792 与 B1 的 2,046,242 差 17×；B1 记录把随机流从 5,000 提到 100,000 帧 | **规模差异**，非回退；但旧二进制不能证明 B1 扩容仍在 HEAD |

## 未覆盖分支

- `m_buffer` 同时缓存多帧（当前 `FeedImpl` 每次清空已消费部分）：多帧 + 慢消费组合未测。
- `max_payload=0`、`header_len=4096` 的极值组合未逐一跑。
- 32 位构建（`-m32`）未做，F-2 只有标准推导。
- 并发 `Feed`/`Encode` 同实例（文档称非线程安全）未测。

## 复核「已修」

- 本模块无「已修」声称；报告 §8 明确「未修」，与 HEAD 一致。
- 无 P0/P1：CRC 校验与长度上界均有代码 + 补测证据（`test_frame_extra.cpp:177-247/248-287`）。

## 结论

**P1=0（三轮）→ 收敛**；P2=3（F-1/F-2/F-5）、P3=4。F-2 是唯一可执行修复建议（补 `length_error`）。
