# bufio 审计 R2（标准对照 8 节 + 安全 6 项）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 对照 `docs/reports/t3/module/bufio.md`（197 行，HEAD 记录未写）与验收模板。判定：✅/⚠/❌。

## 8 节逐项

| 节 | 判定 | 依据 |
|---|---|---|
| 1 代码正确性 | ✅ | §1 列 C-1..C-10，均有 file:line；本轮复核 4 个 P1 真修，P2/P3 仍成立。 |
| 2 默认配置 | ✅ | §2 列 buffer 默认 4096、`MaxScanTokenSize` 64 KiB、`ErrTooLong` 语义。 |
| 3 扩展性 | ✅ | §3 说明 `SplitFunc` 可注入、`Reader` 接口兼容 `streams`。 |
| 4 性能 | ⚠ | §4 有基准但未给当前 HEAD 复跑；无 5 轮中位 + CV 数字。 |
| 5 API 覆盖 | ✅ | §5 矩阵声明 100%，逐 API→测试 file:line；本轮 4/4 测试通过。 |
| 6 安全审计 6 项 | ✅ | §6 有表；越界/整数/生命周期/UB/输入/错误处理均给结论。 |
| 7 用法+文档时效 | ✅ | §7 有可编译示例与 `docs/modules/bufio.md` 核对。 |
| 8 结论 | ✅ | §8 达标/已改进/不修。 |

## 安全 6 项复核

| 项 | 结论 | 证据 |
|---|---|---|
| 整数溢出 | 无问题 | `ReadLine` 用 `size()` 差值，`doubled < m_max_token_size` 有上限（`scanner.hpp:380-390`）。 |
| 越界 | 无问题 | `scanner.hpp:387-400` 校验底层 `count > room`，拒绝越界写入。 |
| 生命周期 | 无问题 | Reader/Writer 值语义，无裸指针；`bufio.cpp:72-107` 为进程级静态错误单例。 |
| UB | 无问题 | `reinterpret_cast<char*>` 仅用于字节缓冲，`scanner.hpp:360` 处未逆引用。 |
| 输入验证 | 部分 | `MaxScanTokenSize` 有上限；`ReadString(delim)` 无上限（R1-B1）。 |
| 错误处理 | 已改进 | 短写/短读均映射为 `IoErrShortWrite`/粘性错误（`writer.hpp:441`、`reader.hpp:198`）。 |

## R2 结论

8 节 7 ✅ / 1 ⚠（性能未按当前 HEAD 复跑）；安全 6 项 4 无问题、1 部分、1 已改进。无 P1。
