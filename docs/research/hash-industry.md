# hash 模块 · 工业级实现调研（九阶段 ①）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（非 E:\CodexWorkspace\Go2Cpp 旧副本），分支 `feat/isolated`，HEAD `258889f`，2026-11-29。
> 本机：WSL2 Ubuntu，AMD 12 vCPU（`sha_ni`/`pclmulqdq`/`avx2`/`avx512f`），OpenSSL 3.0.13（发行版），GCC 13.3。
> **取证边界（如实标注，不编造行号）**：本机无 OpenSSL / xxHash / BLAKE3 源码副本；WSL 直连
> `raw.githubusercontent.com` 被拦（`web_fetch` 3 次 `TypeError: fetch failed`）。因此：
> ① OpenSSL 读**发行版 `libcrypto.so.3` 的反汇编**（真实指令流，非 .c）；② Go `crypto/sha256`
> 读**本地真源码** `third_party/go1.23.0/src/crypto/sha256/sha256block_amd64.s`；③ xxHash / BLAKE3
> 只引用检索到的公开 URL 与真实符号，**未逐行阅读**，不再往下编造。

## 1. OpenSSL：`crypto/sha/sha256.c` 的 SHA-NI 路径

| 项 | 内容 |
|---|---|
| 文件:函数 | `crypto/sha/sha256.c` → `SHA256_Transform` → 汇编 `sha256_block_data_order`（SHA-NI 变体，由 `OPENSSL_ia32cap` 运行时分派）<br>URL: <https://github.com/openssl/openssl/blob/master/crypto/sha/sha256.c> |
| 本机实证 | `nm -D libcrypto.so.3` 只有 `SHA256_Transform@@OPENSSL_3.0.0`（汇编体无独立符号）；`openssl speed -evp sha256` 16 KiB 块 **2,330,759k B/s = 2,222.8 MiB/s** |
| 机制 | 16 组 × 4 轮：`sha256rnds2` 双轮压缩、`sha256msg1/msg2` 消息扩展、`pshufb` 大端换序、`pblendw` 拼 ABEF/CDGH；多块循环内状态驻留（不逐块 load/store） |
| **抄什么** | ① 16 组 × 4 轮指令序列（已抄入 `CompressShaNi`）；② 运行期 CPUID 分派 + 标量回退（已抄）；③ **多块循环状态驻留**（本轮借鉴：原有实现逐块载入/重排/写回，白白多 12 条指令/块） |
| **不抄什么** | ① `.pl` 汇编生成器（维护成本 >> 收益，我们只需 x86-64 + 标量两路）；② OpenSSL 3.x 的 provider/fetch 分层与 legacy provider（MD5/SHA-1 被移出默认 provider）——本模块零外部依赖，这套分层只会增加体积；③ 多线程/异步 job 框架（hash 是纯 CPU 同步计算） |

## 2. Go 1.23 `crypto/sha256`：本地真源码

| 项 | 内容 |
|---|---|
| 文件:函数 | `third_party/go1.23.0/src/crypto/sha256/sha256block_amd64.s`：`blockAVX2`（AVX2 消息扩展 + 标量轮）、`blockSHA`（SHA-NI 全路径）；分派在 `sha256block_amd64.go` 的 `hasSHA`/`hasAVX2`（`cpuid`） |
| 机制 | `blockSHA` 同样是 16 组 × 4 轮 `sha256rnds2`；`blockAVX2` 用 YMM 一次算 8 个 `w[i]`，轮函数仍标量 |
| **抄什么** | 分派语义：SHA-NI 优先、AVX2 次之、纯标量兜底；以及「同一压缩函数被一次性/流式两条路径复用」的结构（我们 `Digest`/`Write` 共用 `CompressBlocks`） |
| **不抄什么** | ABI0 栈帧与 Go 汇编语法（`TEXT ·blockSHA(SB)`）、`g` 寄存器约定——C++ 用 intrinsics 更可移植；AVX2 消息扩展路径（本机 SHA-NI 已覆盖，收益 <10% 且代码量翻倍） |

## 3. xxHash：`xxhash.c` / `xxh3.h` 的 SIMD

| 项 | 内容 |
|---|---|
| 文件:函数 | `XXH3_accumulate_512_avx2` / `XXH3_scrambleAcc_avx2`（`xxh3.h` 的 `XXH_TARGET_AVX2` 分支）<br>URL: <https://github.com/Cyan4973/xxHash/blob/dev/xxhash.c>、镜像 <https://chromium.googlesource.com/external/github.com/Cyan4973/xxHash/+/e6433e8dfda583809bbc7f9ce733331827a62c63/xxh3.h> |
| 机制 | 512-bit lane 累加（`vpmuludq` + `vpaddq`）+ 每 N 轮 `scrambleAcc`（乘素数混淆）；流式按 64/128/240 字节分段，尾段用 `XXH3_len_1to3_64b` 等专用小函数 |
| **抄什么** | ① 「accumulator 数组 + lane 并行」的多路结构——若将来做 4 路 SHA-256 多消息可借鉴其寄存器分配；② 按长度分档（1–3 / 4–8 / 9–16 / 17–128 / 129–240）——我们的 `Digest` 目前只有「<56 单块 / 其余」两档 |
| **不抄什么** | xxHash 是**非密码学**哈希，没有压缩函数、没有 Merkle–Damgård 填充；其 SIMD 手法不能直接搬到 SHA-256。CRC32 侧我们已有 PCLMUL 折叠（17.4 GiB/s），比 xxHash 的 CRC 路径更快，无需换 |

## 4. BLAKE3：`blake3/c/blake3.c` 的 SIMD / 并行

| 项 | 内容 |
|---|---|
| 文件:函数 | `blake3/c/blake3.c`：`blake3_hash_many`（按 CPU 派发 `blake3_hash_many_sse41/avx2/avx512`，4/8/16 路）、`blake3_compress_in_place`；Rust 侧 `rayon` 线程池做跨 chunk 并行<br>URL: <https://github.com/BLAKE3-team/BLAKE3/blob/master/c/blake3.c> |
| 机制 | 树哈希：chunk 固定 1024 B，chunk 之间**天然独立**，因此可 SIMD 多路 + 多线程；叶子压缩 7 轮 |
| **抄什么** | ① 「独立消息多路并行」的 **API 形态**（`hash_many(inputs, n, out)`）——本轮新增 `Sha256::DigestMany` 即此形态（但只做批循环 + 预取，未做多路 SIMD）；② 按消息条数选择「单条直压 / 批量流水」的分派思路 |
| **不抄什么** | 树结构与 1 KiB chunk（SHA-256 是 MD 结构，**单条消息内部无法并行**，只能跨消息并行）；7 轮压缩与 BLAKE3 的 IV/轮常量（完全不同的算法，抄了就是另一个哈希） |

## 5. 对 hash 模块的三条结论

1. **单条 SHA-256 已到 SHA-NI 延迟极限**：本机 4 MiB 块 2,282.66 MiB/s vs OpenSSL 2,222.8 MiB/s（1.027×，我们略快），
   继续抄汇编的边际收益 <5%——不值得。
2. **短消息是我们的优势区**：64 B 消息 869.48 MiB/s vs OpenSSL `speed` 64 B 527.3 MiB/s（**1.65×**），
   原因是我们不经过 EVP/provider 层；`DigestMany` 让调用方一次提交整批，形态对齐 BLAKE3 `hash_many`。
3. **下一个数量级只能来自「跨消息多路 SIMD」**（BLAKE3 的 4/8 路 `hash_many`）：需要 2 路 SHA-NI 交错
   （每路 4 state + 4 msg 寄存器，正好用满 16 个 XMM），本轮**未做**（时间预算 + 需独立 FIPS 对拍），列 backlog。
