# hash D 阶段审查 r1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`9b78edb`。范围：`src/hash/**`（6 cpp，1,678 行）+ `include/go2cpp/hash/**`（8 头，1,986 行）。
> 方法：读 md5/sha1/sha256 的 `Write`/`Finish`/`Sum`、`adler32` 全量、`crc32` 尾部；cppcheck 0 命中；运行既有 `go2cpp_hash_test`。

## 发现清单

| ID | file:line | 缺陷 | 影响 | P |
|---|---|---|---|---|
| H-1 | `include/go2cpp/hash/hash.hpp:284-291` | 历史 P2「`Sum` 仅 assert 校验短缓冲」**已修**：`CheckSumBuffer` 运行期抛 `SumBufferTooSmall`，写入前检查 | 无（Release 也安全） | — |
| H-2 | `include/go2cpp/hash/crc32.hpp`（临时表悬垂，报告 §1 #2） | 既有二进制自检项 `P2 guards: ... Crc32 temporary table` 通过，说明已加 `Table&&`/生命周期防护 | 无（代码行号未逐行复核） | — |
| H-3 | `src/hash/md5.cpp:171-185`、`sha1.cpp:322-335`、`sha256.cpp:551-563` | `Finish()` 内复用 `Write()` 追加 padding，会把 `m_length` 再加 8+pad；`bit_length` 提前保存故摘要正确，但 `Finish` **不幂等** | 仅 `Sum`（副本）调用；未来暴露 `Finish` 会静默算错 | P3 |
| H-4 | `sha256.cpp:514`、`sha1.cpp:279`、`md5.cpp:137` | `m_length += remaining`（uint64）超 2^64 回绕，`bit_length=m_length*8` 超 2^61 截断 | 与 FIPS/RFC 64 位长度语义一致（标准即 mod 2^64），仅 >16 EiB 不可表达 | P3 |
| H-5 | `include/go2cpp/hash/hash.hpp:308` | `Write(const void*, size_t)` 对 `nullptr+size>0` 不校验 | 调用方违约才触发 | P3 |
| H-6 | `include/go2cpp/hash/hash.hpp:176` | `ByteSpan::first(count)` 不检查 `count <= size()` | 越界视图（文档写前置条件） | P3 |

## 已核验（正面）

- 填充/长度：`sha256.cpp:552-563`、`sha1.cpp:322-335` 为 64 位大端；`md5.cpp:171-185` 为 64 位小端；`pad_len` 边界 `m_buffer_len<56 ? 56-n : 120-n` 覆盖 55/56 临界。
- 流式 `Write`：`buffer_len != 0` 先补块、再整块、再存尾（`sha256.cpp:516-547`），空 `Write` 不对 `nullptr` 做 `+0`（注释明示修复）。
- Adler-32：`adler32.cpp:20-88` 5552 分块 + 16 字节展开，`a%=65521` 前不溢出；`Checksum` 从 `a=1,b=0` 起（`:97-104`）。
- SHA-256 硬件路径：`sha256.cpp:400-411` 用 `_mm_shuffle/blend` 重排状态，`test` 含 `hw-vs-table 1e7 ... OK`。
- 动态：`.build-p204/go2cpp_hash_test` → `all checks passed`，md5 923 MiB/s、sha1 2560 MiB/s，含 `T3 API coverage: ByteSpan / AsBytes / Sha512 / HW`。

## 结论

**P0=0，P1=0，P2=0（两条历史 P2 已修），P3=4**。SHA-256/CRC32 实现无正确性缺陷证据；遗留为「Finish 非幂等」与长度上限文档。
