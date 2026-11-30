# encoding 工业源码调研（阶段 1）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `2c6b4f9`。抓取时间 2026-11-29。
> 取证方式：**读本地真源码**。Go 1.27.1（`/usr/local/go/src/encoding/base64/base64.go`）逐函数读；
> OpenSSL 3.0.13（`/usr/include/openssl/evp.h` + 真库实测）读声明并跑通。
> **取证失败如实记录**：simdjson 仅本地 amalgamated 头 `.build-p0-bench/simdjson-prefix/usr/include/simdjson.h`
> （3.75 MB，2024-01-28），`grep -c base64` **0 命中**，该构建未编入 base64 模块；Rust base64 crate 本地无副本，
> 外网不可达（`curl raw.githubusercontent.com` → `(7) Couldn't connect`，gitee 镜像 403）。
> 这两库本轮**未真读**，只在差距矩阵标 🟡，不编造行号。

## 1. Go `encoding/base64`（语义基线，真读）

| 文件:函数 | 机制（读到的源码事实） | URL |
|---|---|---|
| `base64.go:145 Encode` | 每 3 字节拼 24-bit `val`，查 `enc.encode[]` 4 次写 4 字符；循环前 `_ = dst[3]` 故意触发一次边界检查，后续下标全部免检查；尾部 `switch len(src)` 处理 1/2 字节与填充 | https://github.com/golang/go/blob/master/src/encoding/base64/base64.go |
| `base64.go:307 decodeQuantum` | `decodeMap[c]==0xff` 作非法哨兵；`\r`/`\n` 在状态机里 `j--` 跳过；填充必须 `xx==`/`xxx=`，填充后还有数据报错；`strict` 时检查未用低位；错误带 `si`（输入字节位置） | 同上 |
| `base64.go:513 Decode` + `:600 assemble64`/`:583 assemble32` | **批量标量**：每次 8 字符（64 位）或 4 字符，用 `n1\|n2\|...==0xff` **一次 OR 检测全部非法**，合法则 `BEPutUint64` 一次写 6 字节；任一非法就退回逐 quantum 定位错误 | 同上 |
| `base64.go:296 CorruptInputError` | 错误文本 `illegal base64 data at input byte N`，`N` 是输入字节偏移 | 同上 |
| `base64.go:64 NewEncoding` | 构造期把 64 字符字母表展开成 256 项 `decodeMap`，热路径只查表；`NoPadding` 用 `0x100` 哨兵 | 同上 |

**抄**：① 8 字符一次 OR 检测非法 + 两个 32-bit chunk 打包（分支从 8 次降到 1 次）；② 错误位置按输入字节报；③ 构造期展开 256 项反查表（我们已是 `constexpr`）。
**不抄**：Go 默认忽略 `\r`/`\n`（我们选择严格拒绝，已文档化）；`panic`/`[]byte` 分配；`assemble64` 的 0xff 哨兵在 C++ 里改用 `int8_t` 负值 OR。

## 2. OpenSSL `EVP_EncodeBlock` / `EVP_DecodeBlock`（工业块实现，真读声明 + 真跑）

| 文件:函数 | 机制 | URL |
|---|---|---|
| `openssl/evp.h` `EVP_EncodeBlock` | 一次整块编码：输入 n 字节、输出 `4*ceil(n/3)`，返回写入字节数；只支持标准字母表，**不支持 URL 安全字母表**，不报告错误位置 | https://github.com/openssl/openssl/blob/master/include/openssl/evp.h |
| `openssl/evp.h` `EVP_DecodeBlock` | 一次整块解码；返回 -1 表示失败（**不报告哪个字节**）；要求输入长度是 4 的倍数；返回值把填充字符也算作输出字节，调用方必须自己减（知名陷阱） | 同上 |

**抄**：块式 API 形状（已知输出长度、一次写满）——我们的 `DecodeTo` 就是这个形状且额外给错误位置。
**不抄**：单一字母表硬编码；`-1` 无位置错误；返回值含填充的语义；引入 libcrypto 依赖。

## 3. simdjson / Rust base64（本轮未取证，仅记事实）

- simdjson 的 base64 解码在 `src/generic/stage1/base64.cpp`（公开仓库），公开资料称其用 AVX2/SSE 做 32/64 字节批量校验 + 打包；**本地构建未含该模块**，本轮无法给出源码行号，故不写入「抄什么」。
- Rust `base64` crate 的引擎在 `src/engine/general_purpose/{encode,decode}.rs`，公开资料称其用 8 字符查表 + `decode_chunk`；**本地无 crate 源码且外网不可达**，同样不编造。

## 4. 横向结论（直接喂差距矩阵）

| 机制 | Go | OpenSSL | 我们（本轮前） | 本轮动作 |
|---|---|---|---|---|
| 批量解码（8 字符/次） | ✅ `assemble64` | ✅ 整块 | ❌ 每 4 字符 4 次分支 | ✅ 8 字符 OR 检测 + 2×3 字节写 |
| SIMD 编码 | ❌ | ❌（块内标量） | ❌ | ✅ SSSE3 12→16 字节/轮，运行期按 CPU 分派 |
| 零拷贝解码 | ❌（返回新 slice） | ✅ 写调用方缓冲 | ❌ scratch + append | ✅ `DecodeTo` |
| 错误字节位置 | ✅ | ❌ | ✅ | 保持（批量路径失败回落逐字节定位） |
| 任意字母表 | ✅ | ❌ | ✅ | 保持（SIMD LUT 运行期加载 4×16） |
| 严格模式 | ✅ `Strict()` | ❌ | ✅ | 保持（尾部低位校验不变） |

**本轮抄的三条**：① Go 的「批量 OR 检测 + 块打包」（分支消除）；② OpenSSL 的「调用方缓冲区、已知输出长度」（零拷贝 API 形状）；③ Muła 式 SIMD 位拆分（`pshufb` 重排 + `mulhi/mullo` 提 6-bit），但字符映射用运行期 4 段 LUT，保住任意字母表。
