# compress 工业源码调研（阶段 1）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `2c6b4f9`，抓取 2026-11-29。
> **取证等级（如实）**：本机无外网（`web_fetch` 两次 `TypeError: fetch failed`），WSL 也只有
> `libz.so.1`(1.3)/`libzstd.so.1`/`liblz4.so.1` + 头文件、**无三者源码**。因此
> **A 级逐行真源码只有 Go 标准库 `compress/flate`（go1.27.1，本地 `/usr/local/go/src/compress/flate`）**；
> zlib/zstd/lz4 条目来自**头文件契约 + 系统库行为 + 公开算法**，标 **C 级（未逐行核对）**，不冒充 A 级。
> 只回答：工业结构 / 抄什么 / 不抄什么。

## 1. Go compress/flate（DEFLATE 工业基线，也是本模块 API 蓝本）【A 级·本地真源码】

| 文件:函数 | 机制（源码事实 + 行号） | URL |
|---|---|---|
| `inflate.go:104 huffmanDecoder` + `:714 huffSym` | 解码表 = `chunks[512]uint32`（**9 位 root**，每项 packed `symbol<<4\|len`）+ `links [][]uint32`（码长 >9 的溢出子表）；`huffSym` 先按 `h.min` 凑最少位，再查 `chunks[b&511]`，`n>9` 才二次查 `links[chunk>>4][(b>>9)&linkMask]`。 | https://github.com/golang/go/blob/master/src/compress/flate/inflate.go |
| `inflate.go:116 init` | 完整性校验 `code == 1<<max`（或单码退化 `code==1&&max==1`）；`sanity` 常量把开发期重复写表断言编掉。 | 同上 |
| `huffman_bit_writer.go:572 writeBlock` | 每块**三选一**：`fixedSize` / `dynamicSize`（`generateCodegen`+`codegenEncoding.generate(...,7)`）/ `storedSize`，取最小；`storedSize <= size` 时改写 stored。 | https://github.com/golang/go/blob/master/src/compress/flate/huffman_bit_writer.go |
| `huffman_code.go:198 bitCounts` + `:347 generate` | 用频率直方图生成受 `maxBits` 限制的码长（超限合并低频），`generateFixedLiteralEncoding` 只算一次。 | https://github.com/golang/go/blob/master/src/compress/flate/huffman_code.go |
| `deflatefast.go:11-50` + `:56 newFastEnc` | L1–L6 六个专用快编码器：`tableBits=15`（32 K 项）、5/7 字节哈希、L4–L6 双表、级别越高索引越密/跳跃越少。 | https://github.com/golang/go/blob/master/src/compress/flate/deflatefast.go |
| `deflate.go:56 compressionLevel` + `:825 NewWriter` | 每级 `good/lazy/nice/chain/fastSkip` 参数；`NewWriter` 一次性分配历史与 token 缓冲。 | https://github.com/golang/go/blob/master/src/compress/flate/deflate.go |

**抄**：① 9 位 root + 溢出子表两级解码（我们目前是**单级 `1<<max_bits` 表**：动态块 15 位 = 32 K × 4 B = 128 KiB，热点跑出 L1/L2）；
② 每块 fixed/dynamic/stored 按**实际位数**择优（我们只做 fixed vs stored）；③ `maxBits` 受限码长生成；④ `h.min` 预取最少位 + `b/nb` 放局部变量让编译器寄存器化。
**不抄**：Go 的 `[][]uint32` links（每级分配不稳定，可用扁平 `vector` 一次分配）；L1–L6 六套编码器（维护地狱；我们用哈希链一套 + 级别参数）；`bits.Reverse16` 运行期反转（我们固定表已预反转）。

## 2. zlib 1.3（系统 `libz.so.1`）【C 级】

| 条目 | 机制 | URL |
|---|---|---|
| `inftrees.c:inflate_table` | 经典 **root 9 bits（ENOUGH=10）+ 子表** 两级解码；`lbase/lext/dext` 静态表；本机 1.3 符号 `deflateInit2_/inflate` 在 `nm -D` 可见。 | https://github.com/madler/zlib/blob/master/inftrees.c |
| `deflate.c:longest_match/deflate_fast/deflate_slow` | 哈希链 + `max_chain`/`nice_match`；`deflate_slow` lazy 匹配（下一位置更优则发字面量）；每块 dynamic/fixed/stored 择优。 | https://github.com/madler/zlib/blob/master/deflate.c |
| `deflate.c:deflate_stored/fill_window` | 32 KiB 窗口 + 32 KiB 输出缓冲；`Z_SYNC_FLUSH` 写空 stored 再对齐字节。 | 同上 |

**抄**：两级表（同 Go）；`longest_match` 的「首字节不等即跳过」与 `nice_match` 提前结束；`Z_SYNC_FLUSH` 对齐语义（我们 `Flush` 已是空 stored + 对齐）。
**不抄**：`deflate_state` 巨型 C 结构与 `PULLBYTE` 宏、`zcalloc` 钩子；`Z_FULL_FLUSH` 窗口重置（公开 API 无此需求）。

## 3. zstd（系统 `libzstd.so.1`）【C 级】

| 条目 | 机制 | URL |
|---|---|---|
| `lib/compress/zstd_compress.c:ZSTD_compressBlock_*` | 默认 128 KiB 块，按级别在 fast/double-fast/lazy/lazy2/bt 间选匹配器；块级熵表随块头下发。 | https://github.com/facebook/zstd/blob/dev/lib/compress/zstd_compress.c |
| `lib/common/fse_compress.c` / `fse_decompress.c` | **FSE（tANS）** 状态机代替 Huffman：每符号一次表查 + 状态转移，压比高于 Huffman，建表成本高。 | https://github.com/facebook/zstd/blob/dev/lib/common/fse_compress.c |
| `zstd.h:149 ZSTD_compress` / `:215 ZSTD_compressBound` | 单发契约：`dstCapacity >= compressBound` 才保证成功；单发内部建 CCtx，不复用。 | `/usr/include/zstd.h` |

**抄**：① 块级「匹配器按级别切换」而不是一套参数；② 单发 API 的 `bound` 契约（若加批量 API 必须有 `CompressBound`）。
**不抄**：FSE/tANS（DEFLATE 格式固定 Huffman，格式层不兼容）；128 KiB 块与 xxhash 校验（zstd 私有格式）。

## 4. lz4（系统 `liblz4.so.1`）【C 级】

| 条目 | 机制 | URL |
|---|---|---|
| `lz4.c:LZ4_compress_generic` | 单遍快路径：**16 位哈希表**、`step`/`acceleration` 跳步（默认 1）、命中后 `LZ4_count` 8 字节比较；不建熵表，末尾补 literals。 | https://github.com/lz4/lz4/blob/dev/lib/lz4.c |
| `lz4.h:175 LZ4_compress_default` / `:212 LZ4_COMPRESSBOUND` / `:226` | `acceleration` 控制跳步；`dstCapacity >= COMPRESSBOUND` 才保证成功。 | `/usr/include/lz4.h` |

**抄**：① 哈希表项只存 offset 的极简匹配（我们 `m_head/m_previous` 存绝对 `StreamPosition`，4 字节/项且要处理回绕）；② `LZ4_count` 式 8 字节不等长比较（我们 `MatchLength` 已 `memcpy`+`ctz`，等价，不重复造）；③ `COMPRESSBOUND` 契约。
**不抄**：无熵编码（压比差一档）；`acceleration` 跳步（按级别调 `max_chain` 已覆盖同等语义）。

## 5. 横向结论（直接喂差距矩阵）

| 机制 | Go flate | zlib | zstd | lz4 | 我们现状 | 本轮动作 |
|---|---|---|---|---|---|---|
| 解码两级表 | ✅ 9+links | ✅ 9+子表 | FSE | — | ❌ 单级 15 位表（`deflate_reader.hpp:235`） | 记 backlog |
| 每实例建表 / 清窗 | 表复用字段 | `inflate_state` 一次分配 | CCtx 复用 | — | ❌ 每 Reader 重建 2 表 + 32 KiB 窗口清零（`:78 BuildFixedTables`、`:72 构造`） | **本轮做（④）** |
| fixed/dynamic/stored 择优 | ✅ 三选一 | ✅ | — | — | 🟡 只有 fixed vs stored（`deflate_writer.hpp:544`） | backlog |
| maxBits 受限码长 | ✅ `bitCounts` | ✅ | — | — | ❌ 只解不编 | backlog |
| 单发/批量 API | `NewWriter` 一次性分配 | `compress2` | `ZSTD_compress` | `LZ4_compress_default` | ❌ 仅流式 | backlog |

**三条结论**：① 我们的解码表结构比工业界**更简单但更占缓存**（单级 15 位），真正的即时浪费不是表结构而是**每个 Reader 重造固定表 + 清 32 KiB 窗口**；
② 压缩比短板在**没有动态 Huffman**（工业界三选一，我们二选一），这是压比维度唯一能追平 zlib 的路；
③ zstd/lz4 的「单发 bound 契约」值得在批量 API 时抄，但本轮不扩公开 API 面。
