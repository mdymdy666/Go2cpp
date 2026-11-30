# compress 审计 R1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- HEAD `9b78edb`；范围 `src/compress/**`（7 文件，含 `deflate_reader.hpp` 1237 行、`deflate_writer.hpp` 935 行）+ `include/go2cpp/compress/**`。

## 历史缺陷复核

| 历史 ID | 报告位置 | 当前状态 | 证据 |
|---|---|---|---|
| D1（P2）stored block LEN/NLEN 只写 `size & 0xFFFF` | 报告 §1 | **已修** | `src/compress/deflate_writer.hpp:199-236` 新增 `kMaxStoredBlockSize = 0xFFFF` 并分块；`:224` 注释「分块后每块 LEN <= 0xFFFF，不再依赖调用方块大小」；commit `c7578b6`（+34 checks，3 mutants red）。 |
| D2（P2）`m_consumed`/`m_block_start` 32 位，4 GiB 回绕 | 报告 §1 | **已修** | `:602` 已用 `const StreamPosition base = m_block_start - history_size;`；commit `c7578b6` 标题明写「64-bit stream position (4GiB wrap)」。 |
| D3（P3）非法 `window_bits` 只报 `ErrInternal` | 报告 §1 | 未修 | 构造路径仍无具名 message；仅影响误用诊断。 |
| D4（P3）注释称 zlib 状态 | 报告 §1 | 未复核 | `flate.hpp:283`、`zlib.hpp:106`、`gzip.hpp:190` 本次未逐行确认。 |

## 本次新增

| ID | P | file:line | 缺陷 | 影响 |
|---|---|---|---|---|
| Z1 | P3 | `src/compress/deflate_writer.hpp:525` | `isize = m_total_in & 0xFFFFFFFF` 是 RFC 1952 的 ISIZE 规范（低 32 位），**不是缺陷**；但代码无注释，易被后续审计误报。 | 无运行时影响，建议加一句规范引用。 |
| Z2 | P3 | `src/compress/deflate_reader.hpp:242` | `kMaxHeaderString = 1U << 20`（1 MiB）限制 gzip 头字符串；超限行为是否返回明确错误本次未测。 | 恶意头可占 1 MiB 后失败，有上限，可接受。 |

## 已验证无问题

- LZ77 距离三重校验（`deflate_reader.hpp:790-796`）防 `distance=0` / 超窗 / 超前引用。
- `MatchLength` 的 `memcpy` 限定在 `max_length` 内（`:576-604`）。
- 输出恰满时仍消费 EOB（`:705-720`），不误报截断。

## R1 结论

历史 2 个 P2 真修；本轮 0 P0/P1/P2，仅 3 个 P3（含 1 个误报澄清）。
