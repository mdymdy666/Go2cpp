# hash D 阶段审查 r3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`9b78edb`。挑战「SHA-256 实现正确」「两条 P2 已修」、找未覆盖分支。

## 挑战

| # | 挑战 | 检验 | 结果 |
|---|---|---|---|
| A1 | SHA-256 是否只过自产向量？ | `tests/hash/testdata/oracle.tsv`（9,426 B）+ `oracle_random.tsv`（1.99 MB）存在；二进制输出 random/oracle cross-check 后 `all checks passed` | **有独立 oracle**；但二进制可能非 HEAD 构建（见 A5） |
| A2 | `Finish` 非幂等会不会已被公开 API 暴露？ | `sha256.hpp:135` `Finish` 为 private（位于 private 段）；`Sum` 在副本上调用（`sha256.cpp:578-584`） | **未暴露**，P3 合理 |
| A3 | `CheckSumBuffer` 是否真在写入前？ | `hash.hpp:284-291` 先检查再返回；各 `Sum` 首行调用（`sha256.cpp:579`、`adler32.cpp:108`） | **成立**；H-1 确已修 |
| A4 | CRC32 临时表 P2 是否只是测试断言、未真防护？ | 未读 `crc32.hpp:220` 上下文；仅见二进制自检通过 | **未证实**，维持「待代码复核」，不升 P1 |
| A5 | 既有二进制能否证明 HEAD？ | 未记录构建 mtime/commit；`git log -1` 为网络模块提交，未触及 hash | **无法证明**，属证据缺口（P3 证据类） |
| A6 | Adler-32 是否漏掉 Go 的 `a,b` 初值语义？ | `adler32.cpp:97-104` `Adler32 hash;`（构造 a=1,b=0）+ `Write` + `Sum32` | 与 Go 一致 |

## 未覆盖分支

- `Sha512`（header-only，324 行）未逐行核 padding/长度，只依赖二进制覆盖项 `Sha512`。
- CRC32 的 PCLMUL/ARM 分支未在 ARM 上跑；`GO2CPP_CRC32_*` 宏组合未穷举。
- 1 MiB 以上流式分块（1/2/3/7/8/63/64/65/127/128/129）已由报告称覆盖，本轮未复跑。
- `Write(nullptr, 0)` 的空 span 路径各算法均已处理，`Write(nullptr, >0)` 仍为 UB（调用方违约）。

## 复核「已修」

- H-1（`Sum` 短缓冲）为**真修复**：`CheckSumBuffer` 在写入前抛异常，Release 不再越界。
- H-2（CRC 临时表）**证据不足**：仅二进制自检项，代码未复核；不据此宣称已修。
- 无 P0/P1 证据；实现与 FIPS/RFC 的填充/长度语义一致（代码级）。

## 结论

**P1=0（三轮）→ 收敛**；P2=0（H-2 待代码复核）、P3=4+证据缺口。风险：hash 测试二进制的 HEAD 对应性未证。
