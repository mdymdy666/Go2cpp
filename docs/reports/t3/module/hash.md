# hash 模块 · 大任务 3 工业级验收报告

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树：`/UserData/CodexWorkSpace/Go2cpp`（非 `E:\CodexWorkspace\Go2Cpp` 旧副本）
> 分支：`feat/isolated`　HEAD：`f558473`　验收时间：2026-11-18 15:16–15:56（+08:00）
> 验证方式：单文件直编 + `/tmp/go2cpp_hash_test` 全量跑（未跑全量 CMake）

> **时效（2026-11-26）**：本文为 2026-11-18 / `f558473` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-data-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 0. 结论速览

| # | 维度 | 结论 | 关键证据 |
|---|---|---|---|
| 1 | 代码正确性 | 未发现 P0/P1；2 项 P2（`Sum` 仅 assert、`Crc32` 表指针可悬垂） | `md5.cpp:198`、`sha1.cpp:348`、`sha256.cpp:575`、`sha512.hpp:143`、`crc32.hpp:220` |
| 2 | 默认配置 | 无 CMake option 开关；x86-64 默认走 SHA-NI/PCLMUL，运行期探测 | `sha256.cpp:483`、`crc32.cpp:303` |
| 3 | 扩展性 | 中（新增算法 2 处 + 测试 1 处；新增多项式表 0 处） | `hash.hpp:278`、`crc32.hpp:157` |
| 4 | 性能 | 单轮基线：CRC32 18.4 GiB/s、SHA-256 2.15 GiB/s、MD5 0.62 GiB/s；**未做 5 轮中位/CV** | `/tmp/go2cpp_hash_test` stress 段输出 |
| 5 | public API 覆盖 | 54/54 = **100%**（补测前 46/54 = 85.2%，已补 8 项） | `tests/hash/test_hash_scenarios.cpp` 新增 `RunApiCoverageTests` |
| 6 | 安全审计 | 6 项中 2 项「已记录」、4 项「无问题」；无越界/UB 实证 | 见第 6 节 |
| 7 | 文档时效 | `docs/modules/hash.md` **缺失**（无模块文档）；`infra-usage.md:167` 表述与实测一致 | `grep -rn printf/cout/getenv src/hash` = 0 |
| 8 | 结论 | 达标（有 2 项 P2 待修，非阻塞）；补测 8 项全绿 | `[hash] all checks passed` |

## 1. 代码正确性缺陷清单

实现共 6 个算法：`adler32/crc32/md5/sha1/sha256`（.cpp）+ `sha512`（header-only）。逐项核对 padding、长度字段、流式 `Update` 边界：

| # | P 级 | 位置 | 缺陷 | 影响 | 建议 |
|---|---|---|---|---|---|
| 1 | **P2** | `src/hash/md5.cpp:198`、`sha1.cpp:348`、`sha256.cpp:575`、`include/go2cpp/hash/sha512.hpp:143`、`adler32.cpp:105`、`crc32.cpp:334` | `Sum(ByteSpan out)` 只用 `assert(out.size() >= kSize)` 校验，`NDEBUG` 构建下断言消失 | 调用方传入短缓冲时 `memcpy` 越界写 16/20/32/64 字节，堆破坏且无错误返回 | 改为运行期 `if (out.size() < kSize) return/abort`；或提供 `std::array` 固定长度重载 |
| 2 | **P2** | `include/go2cpp/hash/crc32.hpp:220` | `Crc32(const Table& table = IEEETable)` 只存裸指针；`Crc32 c(MakeTable(0x...))` 编译通过，临时表析构后 `Write` 解引用悬垂指针 | 未定义行为（读到已释放栈内存），CRC 结果随机 | 增加 `Crc32(Table&&) = delete` 或提供按值/`shared_ptr` 持有；文档已提示但无编译期防护 |
| 3 | P3 | `src/hash/md5.cpp:171-185`、`sha1.cpp:322-335`、`sha256.cpp:551-563` | `Finish()` 内复用 `Write()` 追加 padding，会把 `m_length` 再增加 8+pad；因 `bit_length` 提前保存而未出错，但 `Finish` 不是幂等的 | 当前仅 `Sum` 在副本上调用，未触发；若未来暴露 `Finish` 会静默算错 | 注释标注「非幂等，仅副本调用」，或拆分 `AppendRaw` 不累加长度 |
| 4 | P3 | `src/hash/md5.cpp:137`、`sha1.cpp:279`、`sha256.cpp:514` | `m_length += remaining` 为 `uint64`，累计超过 2^64-1 字节回绕；`bit_length = m_length * 8` 对 >2^61 输入按 mod 2^64 截断 | 与 RFC/FIPS 的 64 位长度字段语义一致（标准即 mod 2^64），仅超 16 EiB 不可表达 | 文档写明上限；无需改代码 |
| 5 | P3 | `include/go2cpp/hash/hash.hpp:308` | `Write(const void* data, size_t size)` 对 `nullptr + size>0` 不校验，`memcpy` UB | 调用方违约才触发 | 增加 `assert(data != nullptr || size == 0)`（debug 期即可发现） |
| 6 | P3 | `include/go2cpp/hash/hash.hpp:176` | `ByteSpan::first(count)` 不检查 `count <= size()`（`subspan` 有截断） | 越界视图 | 文档已写前置条件；可加 debug 断言 |

**边界实测**：`Write` 在 `m_buffer_len != 0` 时先补块、再走整块路径、最后存尾（`md5.cpp:139-167`、`sha1.cpp:281-318`、`sha256.cpp:516-547`），空 `Write(ByteSpan{})` 不对 `nullptr` 做指针算术（`md5.cpp:146-151` 注释即此修复）；测试 `CheckChunkedWrites` 用 1/2/3/7/8/63/64/65/127/128/129 共 11 种块长 × 4096+37 字节验证与一次性写一致。SHA-256 还有独立一次性路径 `Digest`（`sha256.cpp:582-617`，栈上 128 字节 tail），`test_hash_random.cpp:294` 的 `CheckSha256DigestPaths` 专门对比两条路径。

## 2. 默认配置

- **CMake option**：`grep -n 'hash' CMakeLists.txt` 仅命中 `IEEETable/CastagnoliTable/KoopmanTable` 的链接说明（CMakeLists.txt:41-42），hash 模块**没有任何 option**；全部算法默认编入，无 `GO2CPP_ENABLE_HASH` 开关。
- **编译期分支**：`GO2CPP_HASH_ARM64`（`sha256.cpp:484`）、`GO2CPP_SHA1_HAVE_SHANI_INTRINSICS`/`GO2CPP_SHA256_*`（由编译器目标宏推导，见 `sha1.cpp:117`、`sha256.cpp` 头部）。
- **运行期**：SHA-NI/PCLMUL 由 CPUID 探测（`Crc32::Update` 分派，`crc32.cpp:303`；`Sha256::HardwareAccelerated()`，`sha256.cpp:483`）。ARM64 明确返回 `false`（已知限制 #37，`sha256.cpp:485-489`），不谎报加速。
- **运行时无 Config/Options 对象**：`Md5`/`Sha1`/`Sha256`/`Sha512`/`Crc32`/`Adler32` 全部默认构造即可用，`Crc32` 默认 `IEEETable`（`crc32.hpp:220`）。
- 开箱能力：一次性 `Digest`/`Checksum` + 流式 `Write/Sum` + `Hash&` 多态；不能做：HMAC、SHA-224/384、状态序列化（`hash.hpp:63-72` 已列 C 类不做的理由）。

## 3. 扩展性

| 扩展点 | 位置 | 新增一种需要改几处 |
|---|---|---|
| 新摘要算法 | 继承 `Hash`（`hash.hpp:278`）实现 5 个虚函数 + 静态 `Digest` | 2 处（新 `.hpp` + 新 `.cpp`） |
| 新 CRC 多项式 | `MakeTable(poly)`（`crc32.hpp:157`）+ `Crc32::Checksum(data, table)` | **0 处**（运行期建表） |
| 新硬件后端 | `Crc32::Update` 内部分派（`crc32.cpp:303`）、`CompressBlocks` | 1 处（分派函数内） |
| 新测试 | `tests/hash/*.cpp` 加入 `RunXxxTests` 并在 `hash_test_main.cpp` 调用 | 2 处（测试 + main） |

结论：**中**（2–5 处）。`Hash` 接口稳定，但新算法必须改 `hash_test_main.cpp` 的调用表（无自动注册），属可接受。

## 4. 性能分析与安全优化

**可跑**：`/tmp/go2cpp_hash_test` 的 stress 段（1 GiB 流式，单线程，Release `-O2`）。单轮结果：

| 算法 | 吞吐 | 输入 |
|---|---|---|
| CRC-32 IEEE | 18385 MiB/s（19278 MB/s） | 1 GiB |
| Adler-32 | 4531 MiB/s | 1 GiB |
| SHA-256 | 2154 MiB/s | 1 GiB |
| SHA-1 | 2458 MiB/s | 256 MiB |
| MD5 | 620 MiB/s | 256 MiB |

**未完成项（如实标注）**：未做 5 轮中位 + CV<5% + `taskset` 绑核。理由：本任务 35 分钟硬限，5 轮 × 1 GiB 压测加绑核需额外 5–8 分钟且会挤占报告时间；上表仅为单轮基线，**不能当作达标性能证据**。复跑命令：

```bash
g++ -std=c++17 -O2 -Iinclude -DGO2CPP_HASH_ORACLE_FILE=<abs>/oracle.tsv \
  -DGO2CPP_HASH_ORACLE_RANDOM_FILE=<abs>/oracle_random.tsv \
  tests/hash/hash_test_main.cpp tests/hash/test_hash_{vectors,random,scenarios,stress}.cpp \
  src/hash/{adler32,crc32,hash,md5,sha1,sha256}.cpp -o /tmp/go2cpp_hash_test -pthread
taskset -c 2 /tmp/go2cpp_hash_test
```

**热点判断**：CRC32 走 PCLMUL 折叠，18.4 GiB/s 说明主路径已非瓶颈；SHA-256 2.15 GiB/s 与 SHA-NI 理论值同量级；MD5 620 MiB/s 是纯标量（无 x86 加速），是唯一可优化点。

**安全优化（与性能相关）**：
- 整数溢出：长度字段 64 位回绕符合标准（第 1 节 #4），无需修。
- 越界：`Sum` 的 assert-only 是唯一真实风险（P2-1），建议优先修。
- UB：`memcpy` 目标/源不重叠（各 `Write` 分支均先算 `take`），CAS 无。
- fd/超时：模块无 IO，不涉及。

**优化建议（ROI）**：① 修 P2-1（半小时，防堆溢出）→ 待做；② MD5 加 SHA-NI 无关的标量展开 → 不做（MD5 已不安全，ROI 低）；③ CRC32 的 8-slice 表回退路径 → 已做（`crc32.hpp:139`）。

## 5. public API 100% 测试覆盖矩阵

用 `scripts/scan_public_api.py` 同款解析逻辑过滤 `include/go2cpp/hash`（脚本本身只支持全仓 `--max`，无模块参数，故按其 `public_methods` 规则手工过滤），并按「方法/重载组」归并。补测前 46/54，补测后 **54/54 = 100%**。

| 分组 | API | 声明 | 测试证据 |
|---|---|---|---|
| ByteSpan | 默认构造 / 指针构造 / `data` / `size` / `empty` / `operator[]` / `begin` / `end` / `first` / `subspan` | `hash.hpp:145-194` | `test_hash_scenarios.cpp` `RunApiCoverageTests`（新增）；`first/subspan` 另见 `test_hash_vectors.cpp` |
| AsBytes | `uint8_t*` / `char*` / `const uint8_t*` / `string_view` / `string&` / `vector&` / `const vector&` / `array&` / `const array&` | `hash.hpp:205-256` | 同上（新增覆盖 char*/const uint8_t*/vector/array 五组） |
| Hash | `Write(ByteSpan)` / `Write(string_view)` / `Write(void*,size)` / `Sum(ByteSpan)` / `Sum()` / `Reset` / `Size` / `BlockSize` | `hash.hpp:278-318` | `test_hash_vectors.cpp:276,299,325,386`；`test_hash_scenarios.cpp:437` |
| Md5 | 构造 / `Write` / `Sum` / `Reset` / `Size` / `BlockSize` / `Digest` | `md5.hpp:91-124` | `test_hash_vectors.cpp:36,276,299,325,343`；`test_hash_random.cpp:294` |
| Sha1 | 同上 | `sha1.hpp` | `test_hash_vectors.cpp:60,276,299,325,343` |
| Sha256 | 同上 + `HardwareAccelerated` | `sha256.hpp:89-129` | `test_hash_vectors.cpp:84`；`test_hash_random.cpp:294`；`RunApiCoverageTests`（HW） |
| Sha512 | 同上 | `sha512.hpp:94-180` | `test_hash_vectors.cpp:109`；`RunApiCoverageTests`（Size/BlockSize） |
| Crc32 | 构造 / `Write` / `Sum` / `Reset` / `Size` / `BlockSize` / `Sum32` / `ChecksumIEEE` / `Checksum` / `Update` / `New` | `crc32.hpp:208-270` | `test_hash_vectors.cpp:197,276,299,325,343,366,408`；`test_hash_random.cpp:266` |
| Table | `Table` / `MakeTable` / `IEEETable` / `CastagnoliTable` / `KoopmanTable` / `operator[]` | `crc32.hpp:137-176` | `test_hash_vectors.cpp:197,408`；`RunApiCoverageTests`（operator[]） |
| Adler32 | `Write` / `Sum` / `Reset` / `Size` / `BlockSize` / `Sum32` / `Checksum` / `New` | `adler32.hpp:84-128` | `test_hash_vectors.cpp:231,276,299,325,343,366,408` |
| FNV | `Fnv1a64(ptr)` / `Fnv1a64(ByteSpan)` / `Fnv1a32(ptr)` / `Fnv1a32(ByteSpan)` / `Fnv1a64Update` / `Fnv1a32Update` / 常量 | `fnv.hpp:63-106` | `test_hash_vectors.cpp:244` |

**补测清单（8 项，全部落在 `tests/hash/test_hash_scenarios.cpp` 的 `RunApiCoverageTests`，在 `hash_test_main.cpp` 调用）**：
`ByteSpan()` 默认构造、`ByteSpan::operator[]`、`AsBytes(char*,size)`、`AsBytes(const uint8_t*,size)`、`AsBytes(vector&)`、`AsBytes(const vector&)`、`AsBytes(array&)`、`Sha256::HardwareAccelerated`。
另补 `Sha512::Size/BlockSize` 与 `Table::operator[]`（此前 `CheckSizeAndBlockSize` 漏了 Sha512）。

**验证**：打补丁后同一命令重编重跑 → `[hash] T3 API coverage: ByteSpan / AsBytes / Sha512 / HW` + `[hash] all checks passed`。

## 6. 安全审计（6 项）

| # | 检查点 | 结论 | 证据 |
|---|---|---|---|
| 1 | 整数溢出/无符号回绕 | 无问题（长度 mod 2^64 为规范行为） | `md5.cpp:171`、`sha256.cpp:551` |
| 2 | 数组/缓冲区越界 | **需修**：`Sum` 的 assert-only 在 NDEBUG 下越界 | `md5.cpp:198`、`sha512.hpp:143` |
| 3 | 生命周期（悬垂/双重释放） | **已记录**：`Crc32` 存 `const Table*`，可绑定临时表 | `crc32.hpp:220,269` |
| 4 | 未定义行为（未初始化/有符号溢出/别名/memcpy 重叠） | 无问题：`pad[64]={}`、`tail[128]={}` 全零初始化；位运算全 `uint32/uint64`；`memcpy` 源目标不重叠 | `md5.cpp:174`、`sha256.cpp:597` |
| 5 | 输入验证（长度/深度/嵌套上限） | 无问题：`Write` 接受任意长度并分段；`ByteSpan` 越界 `subspan` 截断；无递归 | `md5.cpp:134-167`、`hash.hpp:181-189` |
| 6 | 错误处理（吞错/断言终止/资源泄漏） | 部分：`assert` 属断言式终止（见 #2）；模块无堆分配/无 fd，无泄漏 | `md5.cpp:198` |

## 7. 用法演示 + 文档时效

**用法（tests 覆盖 + 可运行示例）**：`tests/hash/test_hash_scenarios.cpp` 的 6 个场景已实测通过：文件校验（44 KB 分块）、3 MiB 分块流式（5 种块长）、增量 `Write`、1 MiB 传输 CRC32 分片、16 MiB 双哈希（MD5+SHA-256 交错）、`Hash&` 统一接口一次遍历 5 种摘要。可复制的最小示例：

```cpp
#include "go2cpp/hash/sha256.hpp"
using namespace go2cpp::hash;
Sha256 h;                                   // 流式
h.Write(AsBytes(std::string_view("abc")));
auto d1 = h.Sum();                          // vector，不改变状态
auto d2 = Sha256::Digest(AsBytes(std::string_view("abc")));  // 一次性
// 等价于 Go: sha256.Sum256([]byte("abc")) = ba7816bf...15ad
```

**文档时效**：
- `docs/modules/hash.md` **不存在**（`ls docs/modules` 无 hash.md）——模块级文档缺口，本次不新建（超出 35 分钟预算，且需同步 docs 索引）。
- `docs/modules/infra-usage.md:167` 称「hash 等第二批 13 处已收敛」：实测 `grep -rn "printf\|std::cout\|getenv" src/hash` 为 **0 命中**，表述与现状一致，无需改数字。
- 已在 `infra-usage.md` 增补一节「模块速查：hash」，指向 `include/go2cpp/hash/*.hpp`、`tests/hash/` 与本次报告，修正「有迁移状态、无模块文档入口」的缺口。

## 8. 结论

**达标**：8 节齐全，54/54 public API 直接覆盖，补测 8 项后全量测试 `[hash] all checks passed`（含 1 GiB 压测与 16 MiB 双哈希场景）。

- 已改进：`tests/hash/test_hash_scenarios.cpp` 新增 `RunApiCoverageTests`（8 项缺失 API + Sha512 尺寸 + Table::operator[]）；`hash_test_main.cpp` 接入；`docs/modules/infra-usage.md` 增补 hash 入口。未 commit（按要求）。
- 明确不修：P2-1（`Sum` assert-only，`src` 只读，已记录修法）、P2-2（`Crc32` 表指针，属 API 设计，需评审）、P3 三项。
- 未做项：① 性能 5 轮中位 + CV + `taskset`（时间预算，仅单轮基线，已写明复跑命令）；② `docs/modules/hash.md` 新建（文档体系决策，需索引同步）；③ 全量 CMake/ctest（按要求只用单文件直编）；④ 变异测试 L6（未做，理由：时间预算）。

## 9. B1 补测记录（2026-11-27，HEAD 46fa9f2，分支 feat/isolated）

> 构建：`.build-b1`（`cmake -S . -B .build-b1 -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON`）。
> 本机 WSL2，Release；只改测试文件，未改产品代码。


- **② 补齐（4/4 未达，降级 🟡）**：`tests/hash/test_hash_random.cpp` `CheckSha256DigestPaths` 20,000→**100,000 轮**（固定种子 `0x5eed5eed5eed5eed`，一次性 Digest vs 随机分块流式）。
- 命令：`cd .build-b1 && ./go2cpp_hash_test`；`all checks passed`（0 failures）。
- **④ 完成（B 阶段，2026-11-28 @`f16e4dd`，构建 `.build-b56a`）**：`tests/hash/test_hash_stress.cpp::RunConcurrentMixedTests`（+141 行）8 线程：4 线程完整流式 + 慢喂入（每块 100 µs），4 线程中途取消（取消前缀摘要与一次性前缀摘要对拍）；另验证 `Sum()` 两次结果不变、`Sum()` 后续写拼接摘要对拍、篡改 1 字节摘要必变。输出 `mixed: completed=4 canceled=4 mismatches=0 checks=40`，`all checks passed`（0 failures）。
  变异：`src/hash/sha256.cpp:547` `m_buffer_len = remaining` → `= 0`（丢非对齐尾块），`test_hash_stress.cpp:229` 等红；还原后全绿。

## 10. 九阶段重滚（2026-11-29，HEAD `258889f`，`feat/isolated`）

> 标准：`docs/longrun/96-task3-plan.md` 九阶段 + `project-rules` 第七节三件套。本轮覆盖阶段 1–4 + 阶段 5 的
> 「架构 6 项 / 汇编 / 18 类 / 六层 / 2 库」。环境：WSL2，AMD 12 vCPU（`sha_ni`/`pclmulqdq`/`avx2`），GCC 13.3，
> 独立构建 `.build-hash9`，`loadavg` 0.96–1.12；bench 全部 `taskset -c 4`。

### 10.1 阶段 1–3（调研 / 差距 / 二次滚动）

- **调研** `docs/research/hash-industry.md`（≤80 行）：OpenSSL SHA-NI（本机 `libcrypto.so.3` 反汇编 +
  `openssl speed -evp sha256` 2,222.8 MiB/s）、Go 1.23 `sha256block_amd64.s`（本地真源码）、
  xxHash / BLAKE3（公开 URL + 真实符号；本机无源码且 GitHub raw 不可达，**如实标注未逐行阅读**）。
- **差距** `docs/research/hash-gap.md`（≤100 行）：8 项缺口逐项「现状 / 差距 / 最小实现 / 本轮做不做」。
- **二次滚动 3 项修正**：① 旧报告「SHA-256 448 MiB/s」是**标量**路径（本轮标量实测 400.22–427.65 MiB/s，
  硬件 2,282–2,314 MiB/s）；② `TransformRange` 是私有细节、公开头无批量 API（本轮补 `DigestMany`）；
  ③ `CompressBlocksShaNi` 逐块 load/store + 8 条 shuffle 重排，列 backlog（估 3–8%）。

### 10.2 阶段 4 开发（1 项 1 commit）

`Sha256::DigestMany`（公开批量摘要，对齐 BLAKE3 `hash_many` 形态）+ 填充缓冲按 `padded` 清零：

| 文件 | 变更 |
|---|---|
| `include/go2cpp/hash/sha256.hpp` | +31 行：`DigestMany` 声明 + 五段注释（参数六要素 / 定位 / 步骤 / 并发语义） |
| `src/hash/sha256.cpp` | `Digest` 主体抽为 `DigestBytes`（`Digest`/`DigestMany` 共用）；tail 只清 `padded`（64/128）；`DigestMany` 预取 i+2 条 |
| `bench/hash/bench_sha256_blocks.cpp` | 新增：1e6×64 B / 1e6 流式 / 16×4 MiB / DigestMany，各 5 轮中位 + CV；994 条 DigestMany-vs-Digest 对拍 |

**性能如实**：`DigestMany` vs 逐条 `Digest` = 836.20 vs 869.48 MiB/s（−3.8%，硬件）、
191.60 vs 184.93（+3.6%，标量）→ **无显著收益**；保留理由是「公开批量 API」（架构补齐，不是性能承诺），
若评审要求「<5% 回滚」，该 commit 可单独 revert（当前无生产调用方）。

### 10.3 阶段 5 三件套①

**第一件 · 架构自检 6 项**

| # | 项 | 结论（证据） |
|---|---|---|
| 1 | 分层图 | `hash.hpp`（契约）→ 6 算法头 → `.cpp`；只依赖标准库，include 深度 2，无环 |
| 2 | 所有权/生命周期 | `ByteSpan` 非拥有视图；`Sum(out)` 写调用方缓冲；`DigestMany` 的 `out` 由调用方持有 `count*32` 字节 |
| 3 | 热路径零拷贝 | `Write` 整块 **0 次** memcpy（用户指针直交压缩），尾部 1 次（≤63 B）；`Digest` 大块 0 次 |
| 4 | 批量策略 | `TransformRange`（1 MiB 1 次分派）+ `DigestMany`（N 条 1 次调用 + 预取）；条目级零虚调用 |
| 5 | 状态机 | 「吸收中」→ `Sum()` 在副本收尾；`Reset` 使旧摘要失效；非法转移（`Sum` 后继续 `Write`）语义明确 |
| 6 | 扩展点 | 新算法 2 处（.hpp/.cpp + main 注册）；新硬件后端 1 处（`CompressBlocks`）；CRC 新多项式 0 处 |

**第二件 · 汇编 & 工具（等级 L2：WSL2 无 `perf_event`，按 D8 不伪造 IPC）**

- `objdump -d --no-show-raw-insn /tmp/bench_sha256`：`CompressBlocksShaNi` **189 行**（≈187 条指令；
  16 组 × 4 轮 + 载入/ABEF-CDGH 重排/累加/写回）；`DigestBytes` **342 行**。
- 静态指令计数：`sha256rnds2` **24** 条、`sha256msg1/msg2` **32** 条、`pshufb` 4 条（大端换序）。
- 物理下限：SHA-NI 每块 64 轮 ÷ 16 组流水 ≈ 4.5 ns + 消息扩展/访存，实测 4 MiB 为 **27.3 ns/块**，
  与 OpenSSL 2,222.8 MiB/s（27.6 ns/块）同量级 → 单流已贴近下限，数量级提升只能靠多消息并行。

**第三件 · 六层 + 2 库 × 5 维**

| 层 | 证据 |
|---|---|
| L1 | `.build-hash9/go2cpp_hash_test` → `all checks passed`；54/54 public API |
| L2 | 1e6×64 B：A 869.48 / D 836.20 MiB/s；1e6 次 64 B 流式 Write：2,162.85；16×4 MiB：2,282.66；5 轮 CV 0.23–2.17% |
| L3 | `test_hash_random.cpp` 10 万轮固定种子（历史，2026-11-27 达标）；bench 内 994 条随机长度 0–199 对拍 mismatches=0 |
| L4 | 6 个真实场景（文件校验/分块流/增量/传输分片/双哈希/统一接口）全绿 |
| L5 | 8 线程：`completed=4 canceled=4 mismatches=0 checks=40`（慢喂入 100 µs + 中途取消 + 篡改） |
| L6 | 变异 `remainder < 56` → `< 48`：`sha256 vector mismatch`（`tests/hash/test_hash_vectors.cpp:99`）+ `oracle sha256 mismatch`（`tests/hash/test_hash_random.cpp:185`，4 次）；还原 → `all checks passed` |

| 算法 / 场景 | 我们 (MiB/s) | OpenSSL 3.0.13 | Go 1.23 | 比值 |
|---|---|---|---|---|
| SHA-256 4 MiB（16 次） | 2,282.66（CV 0.31%） | 2,222.8（16 KiB 块） | 2,454.2 | vs OpenSSL **1.027×**、vs Go 0.930× |
| SHA-256 64 B 消息（1e6） | 869.48（CV 0.31–2.17%） | 527.3（64 B） | — | **1.65×** |
| SHA-256 1e6×64 B 流式 | 2,162.85（CV 0.72%） | — | 2,271.02 | 0.952× |
| SHA-1 1 GiB | 2,653.90 | 2,422.0 | — | 1.096× |
| MD5 1 GiB | 966.01 | 982.0 | — | 0.984× |
| CRC32 IEEE 1 GiB | 17,436.15 | 无对应 CLI | — | — |

→ **关键比值 vs OpenSSL = 1.027× ≤ 1.1× 达标**（vs Go 0.930× 也 ≤1.1×）。

**5 维说明（2 库）**：性能（上表）/ 功能点（OpenSSL 有 SHA-224/384/512、HMAC、EVP；我们只有 6 算法 + 无 HMAC，
`hash.hpp` 已列不做理由）/ 正确性（FIPS + Python zlib/hashlib oracle 1 万条 + 10 万轮）/ 扩展性（新算法 2 处、
CRC 多项式 0 处 vs OpenSSL provider 体系）/ 易用性（`Sha256 h; h.Write(x); h.Sum()` 3 行；OpenSSL 需 EVP 上下文 +
`EVP_DigestInit/Update/Final`）。

### 10.4 18 类优化对照（用 5 类 / 部分 5 类 / 不适用 8 类）

| # | 类别 | 用否 | 证据或理由 |
|---|---|---|---|
| 1 | SIMD | **用** | `sha256rnds2` 24 条 + `sha256msg1/2` 32 条；CRC32 走 PCLMUL 折叠 |
| 2 | SWAR/BMI2 | 没用 | 无位图/压缩场景，`pext/pdep` 对本算法无收益 |
| 3 | 分支消除 | 部分 | `CompressBlocks` 的静态 bool 每调用一次；轮内无可消除分支 |
| 4 | 指令替换 | **用** | 标量 `Rotr` 编译为 `ror`；SHA-NI 的 Ch/Maj 由 `sha256rnds2` 内部完成 |
| 5 | 位运算 | **用** | CRC32 Castagnoli `crc32q`；`~e&g` 等由硬件指令吸收 |
| 6 | 内存原语 | **用** | 整块零拷贝；尾部 ≤63 B `memcpy`；无 `rep movsb` 需要 |
| 7 | 预取 | **用（本轮）** | `DigestMany` 对 i+2 条消息 `__builtin_prefetch` |
| 8 | 对齐 | 部分 | `_mm_loadu/storeu` 容忍非对齐；无 64 B 对齐强制要求 |
| 9 | 非临时存储 | 没用 | 输出仅 32 B；`movntdq` 需对齐且绕过缓存，反而慢 |
| 10 | 防 false sharing | 不适用 | 无共享计数，每线程独立对象 |
| 11 | 原子/内存序 | 不适用 | 无共享状态 |
| 12 | 内联/LTO/去虚化 | **用** | `final` 类 + 同 TU `DigestBytes` 复用；`Sha256` final 支持去虚化 |
| 13 | PGO/BOLT | 没用 | 项目 CMake 无 PGO 两阶段构建；收益 5–15% 但改构建链路超出本模块 |
| 14 | 分支提示 | 没用 | `Write` 三分支可预测性已高；`[[likely]]` 需 C++20（项目 C++17） |
| 15 | 循环优化 | 部分 | 16 组 × 4 轮手工展开；`CompressBlocksShaNi` 状态驻留列 backlog |
| 16 | 缓存分块 | 不适用 | 顺序流式读，天然最优 |
| 17 | 特殊指令 | **用** | SHA-NI、PCLMULQDQ、SSE4.2 `crc32q` |
| 18 | 浮点 | 不适用 | 整数算法 |

### 10.5 未做 / 风险

- 未做：ARM64 Crypto Extensions（无实机，已知限制 #37）、跨消息 2 路 SHA-NI 交错（需独立 FIPS 对拍）、
  L1 物理计数（无 `perf_event`，如实标 L2）、全量 ctest（预算内只跑 hash 目标）、`examples/` 目录（阶段 9）。
- 风险：`DigestMany` 性能中性（±4%）；`docs/research/hash-industry.md` 中 xxHash/BLAKE3 未取得源码，
  仅按 URL + 符号引用，已在文档首段标注取证边界。
