# hash D 阶段审查 r2（标准对照）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`9b78edb`。对照 `docs/reports/t3/module/hash.md` 8 节 + 安全 6 项 + §5 API 矩阵 + §9 B1 补测。

## 章节对照

| 节 | 报告主张 | HEAD 核验 | 判定 |
|---|---|---|---|
| §1 #1 | `Sum` 只 `assert(out.size()>=kSize)`，NDEBUG 下越界写，**P2 未修** | `hash.hpp:284-291` 已有 `CheckSumBuffer` 运行期抛 `SumBufferTooSmall`；`:268-280` 定义异常 | ❌ **报告过期**（已修） |
| §1 #2 | `Crc32(const Table&)` 存裸指针，临时表悬垂，**P2 未修** | 既有二进制自检 `Crc32 temporary table` 通过；未逐行读 `crc32.hpp:220` | ⚠️ 大概率已修，代码行号未复核 |
| §1 #3 | `Finish` 非幂等（P3） | 三个实现均 `Write(pad)`，注释未标非幂等 | ✅ 仍存在 |
| §1 #4 | 64 位长度 mod 2^64（P3） | 与标准一致 | ✅ |
| §1 #5/#6 | nullptr `Write` / `ByteSpan::first` | `hash.hpp:308/176` 仍无检查 | ✅ |
| §2 默认配置 | 6 算法、header-only Sha512 | `sha512.hpp:11-43` 明确 inline/类内定义 | ✅ |
| §5 API 矩阵 | 100%（Go 1:1） | 二进制输出 `T3 API coverage: ByteSpan / AsBytes / Sha512 / HW` | ⚠️ 覆盖项通过，未逐 API 计数 |
| §6 安全 6 项 | 见下 | — | — |
| §8 结论 | 达标/改进 | 需按已修 P2 更新 | ⚠️ 状态滞后 |
| §9 B1 | HEAD `46fa9f2` 基线 | 当前 `9b78edb`，hash 期间未见修复提交 | ⚠️ 基线旧但文件可能未变 |

## 安全 6 项

1. **整数溢出**：`m_length` 为 uint64，`bit_length=m_length*8` 按标准 mod 2^64；无有符号运算 → 无问题（H-4 文档化）。
2. **越界**：`Sum` 由 `CheckSumBuffer` 前置拦截（`hash.hpp:287-291`），`Write` 按 span 长度 memcpy → 无问题。
3. **生命周期**：`ByteSpan` 为非拥有视图，文档要求缓冲有效（`hash.hpp:145`）；`Crc32` 临时表若已加防护则闭环（H-2 待代码复核）。
4. **UB**：块读取 `memcpy`/`__builtin_bswap` 无严格别名；SHA-NI 用 `_mm_loadu` 非对齐安全。
5. **输入验证**：无外部长度字段；空 `Write` 已防 `nullptr+0`（`sha256.cpp:524-527`）。
6. **错误处理**：唯一异常为 `SumBufferTooSmall`（有文档），其余不抛；无 assert 依赖。

## 矛盾

1. §1 把两条已修 P2 仍标「未修」→ 与 `hash.hpp:284` 和二进制自检矛盾。
2. §5「100%」与本轮只验证「覆盖项存在」不同口径，属证据口径问题。
3. §9 基线 `46fa9f2` 未更新到 `9b78edb`，未说明期间无变更。

## 结论

P1=0；两条 P2 已关闭但报告未同步；P3=4。收敛判定成立，文档需修正 §1 #1/#2 状态。
