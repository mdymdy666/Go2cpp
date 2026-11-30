# bufio 审计 R1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- HEAD `9b78edb`；范围 `src/bufio/bufio.cpp`（211 行）+ `include/go2cpp/bufio/**`（9 hpp）。
- 重点：short read/write、token 过长、缓冲边界、Unread 状态、粘性错误。

## 历史缺陷复核（全部带代码证据）

| 历史 ID | 报告位置 | 当前状态 | 证据 |
|---|---|---|---|
| C-1（P1）`ReadLine` 超长行不回滚 | 报告 §1 | **已修** | `reader.hpp:391` 警告「返回 `ErrTooLong` 前丢弃该行剩余」；`:441/:461` 返回前走 `DiscardLineRemainder`；commit `7954f17`（mutation 12 red，252778 checks）。 |
| C-2（P1）Scanner 静默截断 | 报告 §1 | **已修** | `scanner.hpp:387-400` 校验 `result.count > room` 即 `SetErr(IoErrShortWrite)`；commit `4503d5f`。 |
| C-3（P1）`Scan()==true` 时 `Err()` 非空 | 报告 §1 | **已修** | `scanner.hpp:260-276` 在交付 token 前若 `Is(m_err, IoEof())` 则清空；EOF 收尾同样清理。 |
| C-10（P1 构建）bufio 无 CMake target | 报告 §1 | **已修** | `cmake/Go2CppBento.cmake:685/691` 依赖 `go2cpp_bufio`；`.build-t4-bufio` 有 4 个测试且 4/4 通过。 |

## 本次新增

| ID | P | file:line | 缺陷 | 影响 |
|---|---|---|---|---|
| B1 | P2 | `include/go2cpp/bufio/reader.hpp`（`ReadString(delim)` 实现段） | 无最大长度参数/上限，分隔符缺失时 `std::string` 无限增长。 | 恶意或畸形输入可致 OOM；调用方需自行限流，文档未强制。 |
| B2 | P2 | `include/go2cpp/bufio/writer.hpp:210-213`、`:260-263` | `Write` 返回「已接受字节数」，但 `FlushBatch` 失败时该计数包含仍在缓冲、未落地的字节；与 `WriteString`（`:323`）语义不一致。 | 调用方以 `accepted == p.size()` 判成功会误判。 |
| B3 | P3 | `include/go2cpp/bufio/scanner.hpp`（空窗口） | 空窗口时 `ByteSpan` 的 `data()` 非空（移植 Go 代码用 `data==nullptr` 判 EOF 会差异）。 | 仅影响外部移植，本项目用 `at_eof`，无运行时问题。 |

## R1 结论

历史 4 个 P1 全部真修（有 commit + 代码双重证据）；本轮 0 P1、2 P2、1 P3。
