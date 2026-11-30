# 模块验收报告 · compress（flate / zlib / gzip）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树：`/UserData/CodexWorkSpace/Go2cpp`（非 `E:\CodexWorkspace\Go2Cpp` 旧副本）
- 分支 `feat/isolated`，HEAD `f558473`，验证时间 2026-11-18
- 实现：DEFLATE **自研**（`src/compress/deflate_writer.hpp` LZ77+固定 Huffman，`deflate_reader.hpp` stored/fixed/dynamic 解码），零 zlib 依赖
- 规模：公开头 8 个 / 实现 4 cpp + 2 内部 hpp（4289 行）；测试 11 文件 3801 行

> **时效（2026-11-26）**：本文为 2026-11-18 / `f558473` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-data-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 0. 结论速览

| # | 维度 | 结论 | 关键证据 |
|---|---|---|---|
| 1 | 代码正确性 | 未发现 P0/P1；2 条 P2、2 条 P3 记录（`src` 只读，不修） | `deflate_writer.hpp:487-497`、`:225-240` |
| 2 | 默认配置 | 三格式开箱可用；无 CMake option，默认级别 -1、Gzip 多成员开 | `cmake/Go2CppModules.cmake:361-370`、`gzip.hpp:150` |
| 3 | 扩展性 | **中**（新增一种格式约 5 处改动） | `deflate_writer.hpp:206-210`、`deflate_reader.hpp:193` |
| 4 | 性能 | 未跑 5 轮基线（理由见 §4）；已有单轮吞吐与热点定位 | 测试套件 `checks=1506`、`deflate_writer.hpp:88` |
| 5 | API 覆盖 | 真实公开条目 32 / 直接测试 29 = **90.6%**，3 条哨兵缺测（未达标，如实记录） | `tests/compress/*.cpp` |
| 6 | 安全审计 | 6 项全部「无问题 / 已设上限」，无「需修」 | `deflate_reader.hpp:790-796`、`:242` |
| 7 | 用法+文档 | 用法可跑；文档 3 类过期已列，`infra-usage.md` 已改 | `docs/modules/infra-usage.md:166-170` |
| 8 | 结论 | 达标（有保留）：正确性/安全达标，性能与 API 100% 未闭环 | 见 §8 |

## 1. 代码正确性缺陷清单

审查范围：`src/compress/*.{cpp,hpp}` + `include/go2cpp/compress/**`。逐项看边界（空输入/0/极大）、错误路径、并发、资源。

| ID | 位置 | 影响 | 建议修法 | 级别 |
|---|---|---|---|---|
| D1 | `src/compress/deflate_writer.hpp:487-497`（`EmitStoredBlock`） | LEN/NLEN 只写 `size & 0xFFFF`；当前调用点（Pump 32 KiB、Sync/Finish 余量）均 ≤32768，故**当前正确**；若未来把 `kBlockSize`（`:376`）调到 >65535，会写出静默损坏的流 | 函数内 `assert(size <= 0xFFFF)` 并按 65535 分块，或 `static_assert(kBlockSize <= 0xFFFF)` | P2 |
| D2 | `src/compress/deflate_writer.hpp:225-240, 530-534, 645` | `m_consumed`/`m_block_start`/绝对位置为 `uint32_t`；单流累计输入 >4 GiB 回绕，`base`/`distance` 失真，可能产出非法距离或错误匹配 | 绝对位置改 `uint64_t`（环形表仍取低 15 位），或在文档写明单流 ≤4 GiB | P2 |
| D3 | `src/compress/deflate_writer.hpp:206-210`（构造） | `window_bits` 非 {-15,15,31} 时 `m_ok=false`，上层只得到 `ErrInternal`，诊断信息不足 | `message()` 写入 "unknown window_bits"；公开 API 已固定常量，不影响用户 | P3 |
| D4 | `include/go2cpp/compress/flate.hpp:283`、`zlib.hpp:106`、`gzip.hpp:190` | 注释称「zlib 状态」「由 zlib 按 windowBits 生成」，与自研实现矛盾（见 §7），误导维护者以为仍有 zlib 依赖 | 批量改为「自研 DEFLATE 状态 / 由本模块生成」 | P3（文档） |

已核对**无问题**的关键点（防误报，附证据）：
- 文字 LZ77 距离三重校验 `distance==0 || >kWindowSize || >已输出`（`deflate_reader.hpp:790-796`），因此 `CopyMatch`（`:1027-1045`）的重叠分支不会出现 distance=0 死循环；
- `FindMatch` 的 `candidate - base` 不会下溢：候选必然 ≥ `base`（窗口仅保留 32 KiB 且 `base` 正是历史起点），更早候选被 `distance > kWindowSize` 提前 `break`（`:645-652`）；
- `MatchLength` 的 8 字节 `memcpy` 严格限制在 `max_length` 内（`:576-604`）；
- 输出恰好填满时仍消费 EOB，不会误报截断（`deflate_reader.hpp:705-720`）。

## 2. 默认配置

- **CMake**：`go2cpp_compress` 无任何 option；源文件 4 个，`target_link_libraries(... PUBLIC go2cpp_error go2cpp_hash)`（`cmake/Go2CppModules.cmake:361-370`）——**不链接 `ZLIB::ZLIB`**；别名 `go2cpp::compress`（`:466`）。
- **运行时默认**：
  - Writer 级别默认 `DefaultCompression = -1`（`flate.hpp:172`、`zlib.hpp:190`、`gzip.hpp:200`）；
  - Reader 多成员：`Gzip` 默认 `true`（`gzip.hpp:150`）；`Zlib`/`Flate` 固定 `false`（`zlib.hpp:103`、`flate.hpp:104`）；
  - 缓冲：输入 32 KiB / 输出 64 KiB（`detail/constants.hpp:35,39`）；`kMemoryLevel=8` 仅为接口兼容，自研实现不参与行为（`src/compress/deflater.cpp:55-60`）。
- **开箱能做**：三格式单流/多流读写、级别 0/1..9/-1/-2、短读短写、`Flush`/`Close`/`Reset`、`streams` 契约重载。
- **开箱不能做**：预置字典（报 `ErrDictionary`）、动态 Huffman **编码**（解码支持）、自定义 gzip 头字段、SIMD 加速。理由：无调用场景，保留最小可用子集（`flate.hpp:56-62`、`deflate_writer.hpp:17-21`）。

## 3. 扩展性

| 扩展动作 | 需改处数 | 位置 |
|---|---:|---|
| 新增一种容器格式（如 zip 封装） | 5 | `deflate_writer.hpp:206-210`（Format+构造）、`:393`（EnsureHeader）、`:452`（EmitTrailer）；`deflate_reader.hpp:193`（Format）、`:464`（StepHeader） |
| 新增压缩策略（动态 Huffman 编码） | 2 | `deflate_writer.hpp:487`（EncodeBlock 分支）、`:412` 附近（码表） |
| 新增压缩级别 | 2 | `deflate_writer.hpp:411`（MaxChain）、`:430`（NiceLength）+ `level.hpp:59`（IsValidLevel 边界） |
| 替换编解码后端 | 2 文件 | `src/compress/deflater.cpp` / `inflater.cpp`（pimpl 隔离，公开 API 不变） |

结论：**中（2–5 处）**。格式维度是「枚举 + 两处头尾 + 两处 reader 分派」，无工厂/注册表；策略维度较好（单点分支）。当前只有 3 个格式，不建议为扩展性引入抽象层。

## 4. 性能分析与安全优化

**5 轮基线：未做（明确理由）**。本轮窗口 35 分钟；`.build-p204` 无 `go2cpp_compress_test` 目标（只有 `libgo2cpp_compress.so`），直编 3801 行测试套件已占用窗口，且仓库无 compress 专用 bench 目标，`taskset` 5 轮需先补 bench 二进制。

**已有单轮数据**（`/tmp/compress_test`，g++ 直编，未绑核，仅参考、不作基线）：
- 低熵 1 MiB level-1：flate 306 / zlib 285 / gzip 273 MiB/s 压缩，706–905 MiB/s 解压，ratio 0.1546（6.5x）；
- 低熵 level-9：flate 86.5 / zlib 82.3 / gzip 82.6 MiB/s，ratio 0.1475（6.8x）；
- 高熵：ratio 1.0002（**不膨胀**，得益于固定 Huffman vs 存储块择优），压缩约 59 MiB/s；
- 全套 **1506 checks 全过**。

**热点（静态证据，按收益排序）**：
1. `BitWriter::PutBits` 32 位批量落盘（`deflate_writer.hpp:88-110`）；
2. `MatchLength` 8 字节一跳 + `ctz`（`:576-604`），受 `max_chain`/`nice_length` 限制（`:411-441`）；
3. `CopyMatch` 整段 `memcpy` + 重叠倍增（`deflate_reader.hpp:1027-1045`）；
4. `CommitOutput` 出口批量校验和（`:1060-1077`），gzip CRC 由「每字面量」降为「每 32 KiB+」。

**安全优化（与性能相关）**：
- `kMaxChunkSize = 1 GiB` 防 `uInt` 截断（`constants.hpp:73`）→ 已做；
- `kMaxHeaderString = 1 MiB` 防超长 FNAME/FCOMMENT DoS（`deflate_reader.hpp:242,546`）→ 已做；
- `kMaxIdleTransfers = 100` 防空转挂死（`constants.hpp:64`）→ 已做；
- 存储块 LEN 16 位限制（D1）→ **待做**（加断言即可）。

## 5. public API 100% 测试覆盖矩阵

口径：`scripts/scan_public_api.py` 只扫类 `public:` 段（漏 namespace 自由函数与常量），故补充人工枚举 `errors.hpp`/`level.hpp`。扫描原始输出 `public_methods=12`，其中 `Reader`/`Writer`（构造）、`ReadAsStream`/`WriteAsStream`（detail 转发）、`m_engine`（注释误匹配）为噪声；剔除后按「类::方法」展开共 **32 条**。

| API | 声明 | 测试证据 | 状态 |
|---|---|---|---|
| `Flate::Reader::Read(ByteSpan)` | `flate.hpp:139` | `test_flate.cpp` 往返、`test_random.cpp:154` | ✅ |
| `Flate::Reader::Read(char*,size)` | `flate.hpp:142` | `test_scenarios.cpp`（streams 契约段）、`test_flate.cpp` | ✅ |
| `Flate::Reader::Err` | `flate.hpp:147` | `test_flate.cpp:145` | ✅ |
| `Flate::Reader::Reset` | `flate.hpp:163` | `test_flate.cpp:387` | ✅ |
| `Flate::Writer::Write(ByteSpan)` | `flate.hpp:196` | `test_flate.cpp`、`test_random.cpp:154` | ✅ |
| `Flate::Writer::Write(char*,size)` | `flate.hpp:199` | `test_scenarios.cpp` | ✅ |
| `Flate::Writer::Flush` | `flate.hpp:202` | `test_flate.cpp:146`、`test_gzip.cpp` | ✅ |
| `Flate::Writer::Close` | `flate.hpp:205` | `test_flate.cpp:143` | ✅ |
| `Flate::Writer::Err` | `flate.hpp:208` | `test_flate.cpp:145,153` | ✅ |
| `Flate::Writer::Closed` | `flate.hpp:211` | `test_flate.cpp:142,355` | ✅ |
| `Flate::Writer::Reset` | `flate.hpp:219` | `test_flate.cpp:354` | ✅ |
| `Zlib::Reader::{Read×2,Err,Reset}` | `zlib.hpp:133-158` | `test_zlib.cpp` RoundTrip/Reset、`test_random.cpp:154` | ✅ |
| `Zlib::Writer::{Write×2,Flush,Close,Err,Closed,Reset}` | `zlib.hpp:184-224` | `test_zlib.cpp:181-191` | ✅ |
| `Gzip::Reader::{Read×2,Multistream×2,Err,Reset}` | `gzip.hpp:148-181` | `test_gzip.cpp:203-208`、`test_scenarios.cpp:238` | ✅ |
| `Gzip::Writer::{Write×2,Flush,Close,Err,Closed,Reset}` | `gzip.hpp:193-233` | `test_gzip.cpp:264-274`、`test_interop.cpp:316` | ✅ |
| `ErrInvalidLevel` / `ErrClosed` / `ErrChecksum` | `errors.hpp:61-75` | `test_flate.cpp:143-161`、`test_zlib.cpp:185-191`、`test_cross_platform.cpp:726` | ✅ |
| `ErrHeader` / `ErrUnexpectedEof` / `ErrDictionary` | `errors.hpp:65,71,77` | 无直接断言（仅经错误路径间接触发，如 `test_cross_platform.cpp` 头损坏用例未逐一断言哨兵身份） | ❌ 缺 |
| `IsValidLevel` + 5 常量 | `level.hpp:47-62` | `src/compress/compress.cpp:20-59`（static_assert 全覆盖） | ✅ |

**汇总**：真实条目 32，直接测试覆盖 **29/32 = 90.6%**，**未达 100% 目标**。缺 3 条哨兵的直接断言。
**未补测原因（如实）**：窗口仅剩约 5 分钟，新增 `tests/compress/test_api_coverage.cpp` 需与 3801 行测试一并重编并运行验证，无法在窗口内闭环；不做「写了文件但没编译」的假补测。
**下轮补测方案（约 10 分钟）**：单文件断言三哨兵文本/身份；截断 gzip → `ErrUnexpectedEof`；FDICT zlib 流 → `ErrDictionary`。

## 6. 安全审计（6 项）

| 检查点 | 结论 | 证据 |
|---|---|---|
| 1. 整数溢出/无符号回绕 | **已记录**：uint32 绝对偏移 >4 GiB 回绕（D2，P2）；`size & 0xFFFF`（D1）当前调用点安全 | `deflate_writer.hpp:225,497` |
| 2. 数组/缓冲区越界 | **无问题**：距离三重校验、`MatchLength` 限长、`ReadWindow` 两段边界正确 | `deflate_reader.hpp:790-796,1027-1045` |
| 3. 生命周期（悬垂/UAF/双释放） | **无问题**：Reader/Writer 只持 `ReaderT&`/`WriterT&` 引用（类注释明确）；引擎为成员；`Impl` 由 `Deflater` 独占（`deflater.cpp:43-62`） | `flate.hpp:170`、`deflater.cpp` |
| 4. 未定义行为 | **无问题**：位累加器 `uint64_t`，`1<<count` 仅在 count≤32 使用；`memcpy` 均不重叠；成员均有默认初始化 | `deflate_writer.hpp:88-95,576` |
| 5. 输入验证（长度/深度/嵌套） | **已设上限**：gzip 头字符串 1 MiB、空闲传输 100 次、HCLEN/HDIST/码长边界检查 | `deflate_reader.hpp:242,546,843-906` |
| 6. 错误处理（吞错/断言/泄漏） | **无问题**：粘性 `Err()`；哨兵故意泄漏为进程级单例（`errors.cpp:14-59`，注释说明静态析构顺序）；无 `assert` 终止路径 | `errors.cpp`、`writer_engine.hpp:181,360` |

## 7. 用法演示 + 文档时效

**用法**：`compress.hpp:36-44` 给出 Gzip Writer 示例；`tests/compress/compress_test_support.{hpp,cpp}` 提供 `StringSink`/`StringSource`/`BoundedSource`（短读）测试桩，可直接复用。**无 `examples/compress/` 目录**（`ls` 返回不存在），本轮未新建（时间不足），「可运行示例」以测试套件为准（已实测 1506 checks 通过）。

**文档过期（已核实）**：
1. 头文件注释残留 zlib 语义：`flate.hpp:283`「zlib 状态在构造时创建」、`zlib.hpp:106`「由 zlib 按 windowBits=15 生成」、`gzip.hpp:190`「由 zlib 按 windowBits=31 生成」、`errors.hpp:24-30`「zlib 返回码 / Z_NEED_DICT / strm.msg」、`constants.hpp:8-9`「zlib 的 inflateInit2/deflateInit2」——实际全部自研（`compress.hpp:22-24`、`deflater.cpp:5-7`）。
2. `cmake/Go2CppTests.cmake:964-967`：「薄封装系统 zlib」「依赖 ZLIB 由 PUBLIC 传递」——与 `Go2CppModules.cmake:370` 矛盾。
3. `docs/modules/infra-usage.md:166`：基线写「2026-11-04 11:42 报告 1 处」，实测 2026-11-18 为 **6 处 / 6 文件**（`src/bento/net/channel.cpp`×2、`src/relay/splice_pipe.cpp`、`src/relay/relay_pipe.cpp`、`src/os/proc.cpp:650`、`src/network/io.cpp` 各 1）。

**已修正**：`docs/modules/infra-usage.md` §5「当前结果」按 2026-11-18 实测更新为 6 处，附新文件清单与历史行保留。

## 8. 结论

- **达标（有保留）**：正确性无 P0/P1；安全 6 项无「需修」；默认配置/扩展性结论清晰；测试 1506 checks 全过。
- **已改进**：修正 `docs/modules/infra-usage.md` 过期基线（1 处 → 6 处）。
- **未做项及原因**：
  1. 性能 5 轮 + CV + `taskset`：窗口不足、无 compress bench 目标、测试套件需重编；
  2. `tests/compress/test_api_coverage.cpp` 补测（3 条哨兵）：需重编验证，窗口内无法闭环，故 API 覆盖率如实报 90.6%；
  3. `examples/compress/`：同上；
  4. 头文件注释 zlib 残留（D4）与 `cmake/Go2CppTests.cmake:964` 注释：`include/`、`cmake/` 不在授权范围（只读），仅记录。
- **不做（有理由）**：不引入动态 Huffman 编码/字典支持——无调用场景，且扩大攻击面。

## B 阶段补测（B3，2026-11-27）

> 环境：`.build-b3`（Release，`-DGO2CPP_BUILD_TESTS=ON`），HEAD `5162afa`，分支 `feat/isolated`。
> 代码位置：`tests/compress/test_random.cpp:273`（B3-1）、`:316`（B3-2）、`:359`（B3-4）。

| 项 | 内容 | 证据（file:line） | 实测 |
|---|---|---|---|
| ① ≥1e6 | 1e6 次压缩+解压，3 格式 × 3 级别轮换（16B 载荷），FNV 全量摘要校验 | `tests/compress/test_random.cpp:273` | **6.72 s / 148,816 ops/s**，mismatches=0 |
| ② ≥10 万 | 10 万组固定种子 `20261127` 随机长度/格式/级别/源分块 roundtrip，逐轮断言 | `tests/compress/test_random.cpp:316` | **1.23 s / 81,337 ops/s**，100,000 checks 全过 |
| ③ ≥3 场景 | 原 2 场景 + 新增「日志归档：三段独立 gzip 压缩→逐段解压还原」 | `tests/compress/test_random.cpp:520`（B3-4 (d)） | 3 段 64 KiB 日志压缩比 <1 且逐段还原 |
| ④ 混合+变异 | 4 线程并发压缩/解压 + 逐字节慢消费者（256 KiB，source/dest=1）+ 截断与位翻转部分失败 + 4 MiB 大对象 | `tests/compress/test_random.cpp:359` | counters roundtrip=0 cut=0 flip=0 |
| 变异 | `deflate_reader.hpp` 的 gzip CRC/ISIZE 校验改为 `if (false)` → 1 条 check 失败（flip）→ 还原后全绿 | `src/compress/deflate_reader.hpp:987` | 红 1 / 绿 |

复跑：`./.build-b3/go2cpp_compress_test` → `[compress] all checks passed (checks=304572)`，10.21 s。
## 9. 九阶段重滚（2026-11-29 @ `2c6b4f9` + 本轮工作区）

| 阶段 | 状态 | 产物 / 证据 |
|---|---|---|
| ① 调研 | ✅ | `docs/research/compress-industry.md`（69 行）：Go flate **A 级本地真源码**；zlib/zstd/lz4 **C 级**并显式标注「无源码、无外网」 |
| ② 差距 | ✅ | `docs/research/compress-gap.md`（60 行，8 项） |
| ③ 二次滚动 | ✅ | gap §3：5 项误判/过时表述修正（API 覆盖、checks、解码表、L5、zlib 注释） |
| ④ 开发 | ✅ | `src/compress/deflate_reader.hpp`：固定 Huffman 表进程级复用 + 32 KiB 窗口惰性初始化（+63/−33 行） |
| ⑤ 三件套① | 🟡 | §10–§12 已交；**cachegrind 未做**（本轮窗口不足，如实记） |
| ⑥ 自查 | ✅ | §1/§6 复核 + §12 变异 |
| ⑦ 三件套② | 🟡 | §13 18 类：前 5 类有物理下限，后 13 类只给定性判据 |
| ⑧ 验证 | ✅ | `checks=304,572 / failures=0`；5 对 A/B 同窗；对照 zlib/zstd |
| ⑨ 报告 | ✅ | 本节 + `bench/compress/bench_cmp9.cpp`（可复跑） |

## 10. 架构自检（6 项）

### 10.1 分层（Reader 侧；Writer 对称）

```
用户 → Flate::Reader<Src> / Zlib::Reader / Gzip::Reader      （公开门面，只转发）
       └─ detail::ReaderEngine<Src>                          （拉取循环 + 粘性错误 + 32 KiB 输入缓冲）
            └─ detail::Inflater（pimpl，unique_ptr<Impl>）     （缓冲所有权边界）
                 └─ InflateDecoder（deflate_reader.hpp）       （状态机：Header→BlockHeader→Stored/Huffman/Dynamic→Trailer）
                      └─ HuffmanTable（chunk 表）/ 32 KiB 环形窗口
```

### 10.2 所有权与生命周期

| 对象 | 谁拥有 | 生命周期风险 | 证据 |
|---|---|---|---|
| `ReaderT& source` | 调用方 | 悬垂（Reader 只引用） | `reader_engine.hpp:385`、类注释 `flate.hpp:170` |
| `InflateDecoder` | `Inflater::Impl`（unique_ptr） | 随 Reader 析构 | `inflater.cpp:43-62` |
| `HuffmanTable`（fixed） | **进程级 static**（本轮改） | 首次调用初始化，线程安全 | `deflate_reader.hpp:412-448` |
| `HuffmanTable`（dynamic） | `InflateDecoder` 成员 | 随解码器 | `:1215-1216` |
| 输出 buffer | 调用方 | 由 `Read` 契约保证 | `reader_engine.hpp:216` |

### 10.3 拷贝计数（1 MiB gzip 解压，本模块路径）

| 段 | 拷贝次数 | 说明 |
|---|---|---|
| 源 → 32 KiB 输入缓冲 | 1（每 32 KiB 一次） | `Refill` 调 `source->Read` 直写 `input_buffer()`，无二次拷贝 |
| 解码输出 → 用户 buffer | **0** | `Inflate(out, ...)` 直接写到 `Reader::Read` 的 destination；窗口仅用于回溯匹配 |
| 匹配回溯 → 输出 | 1（`memcpy` 分段，重叠倍增） | `CopyMatch` `deflate_reader.hpp:1027-1045`；无法避免（LZ77 语义） |
| 校验和 | 0 拷贝 | 直接遍历本批输出 `CommitOutput` |

**结论**：输出路径已是零拷贝；本轮没有再「造一层 buffer」——原盘点的「零拷贝解压」是**伪缺口**（gap §4）。

### 10.4 扩展点（对比旧报告 §3）

| 扩展动作 | 需改处 | 位置 |
|---|---:|---|
| 新增容器格式 | 5 | `deflate_writer.hpp:206-210`、`deflate_reader.hpp:193` 等 |
| 新增压缩策略（动态 Huffman 编码） | 2 | `deflate_writer.hpp:544`（择优分支）+ 新码表构造 |
| 新增级别 | 2 | `deflate_writer.hpp:411/430` + `level.hpp:59` |
| 换后端 | 2 | `deflater.cpp` / `inflater.cpp`（pimpl 隔离） |

### 10.5 objdump 指令数（`g++ -O3 -DNDEBUG`，直编测试二进制）

| 函数 | 改动前 | 改动后 | Δ | 解读 |
|---|---:|---:|---:|---|
| `InflateDecoder::Inflate` | 1,063 | **1,023** | −40（−3.8%） | 建表代码移出构造路径 |
| `InflateDecoder::StepHuffman` | 638 | 664 | +26（+4.1%） | 新增表指针空检查 + 多一层间接寻址（换取构造期零建表） |
| `DeflateEncoder::Pump` | 344 | 344 | 0 | 压缩路径未改 |
| `DeflateEncoder::EmitFixedBlock` | 2,748 | 2,748 | 0 | 同上 |

命令：`objdump -d -C --no-show-raw-insn .build-cmp9/compress_test > dis_new.txt`，按函数头行到下一 `^0000` 行计数（old 用 `.build-cmp9/compress_test_old`）。

### 10.6 工具

- **L2（objdump）已给**；cachegrind **未做**（本轮窗口不足，且 `valgrind` 未在验收命令中预装验证）——不谎报 L1/L1-sim。
- WSL2 无 `perf_event`（全项目已知），`perf stat` 物理不可得。

## 11. L1–L6 六层粒度

| 层 | 本轮证据 | 结果 |
|---|---|---|
| L1 API 覆盖 | 32/32 条（`test_errors_sentinels.cpp:25-35` 已补 3 哨兵） + `checks=304,572` | ✅ |
| L2 1e6 次 16 B 往返 | 本轮 5 对 A/B 中位 **5,122.3 ms（195,224 ops/s）**；改动前中位 **7,129.4 ms（140,264 ops/s）** | **+39.2%** |
| L3 10 万固定种子 | `test_random.cpp` `rng(20261127)` / `kRounds=100000`：**886.9 ms（112,753 ops/s）** | ✅ |
| L4 ≥3 场景 | `test_scenarios.cpp` 3 场景（日志归档等），全过 | ✅ |
| L5 混合 | `TestB3Mixed`：4 线程 + 逐字节慢消费 + 截断/位翻转 + 4 MiB；`bad_flip==0` | ✅ 复验 |
| L6 变异 | dist 表误用 lit 表 → `test_stress.cpp:57` REQUIRE failed + Aborted（红）；还原 → 304,572/0（绿） | ✅ |

A/B 口径：new/old 交替 5 对，`loadavg 2.97–3.40`（其他 agent 并行），中位取 5 对中位；new CV≈4.8%、old CV≈3.9%（原始值见 `.build-cmp9/ab_*.log`）。

## 12. ⑮ 2 库 × 5 维（真库：系统 zlib 1.3 / zstd 1.5.x；≤1.1× 判定）

`bench/compress/bench_cmp9.cpp`，1 MiB **结构化日志文本**（固定模板 + 变化字段），3 轮，`loadavg 3.85`：

| 维度 | 本模块 | zlib 1.3 | zstd (l3) | 比值（我们/最好） | ≤1.1× |
|---|---:|---:|---:|---:|---|
| 压缩比（越小越好） | 0.2544 | **0.1901** | 0.1935 | **1.3385×**（对 zlib） / 1.315×（对 zstd） | ❌ |
| 压缩速度 MiB/s | 79.34 | **85.40** | — | 0.929× | ✅ |
| 解压速度 MiB/s | 434.01 | **521.25** | — | 0.833× | ❌ |
| 16 B 小块往返 Mops/s | 0.174 | **0.630** | — | **0.276×** | ❌ |
| 峰值 RSS（进程） | 11.8 MB | — | — | 单进程口径，仅记录 | — |

**如实结论**：⑮ **未达标**。压比差 34%（根因：只有固定 Huffman，无动态 Huffman）；解压慢 20%（单级 15 位表 + 每块动态表重建）；16 B 小块慢 3.6×（**Writer 每次构造仍清 256 KiB 哈希表** `deflate_writer.hpp:301-303`，本轮只修了 Reader 侧）。zlib decompress CV 17.91% 是 loadavg 3.85 干扰，非我们数据。

## 13. 18 类优化对照（前 5 类给物理下限，其余定性）

| # | 类别 | 工业界 | 我们 | 证据 / 理由 |
|---|---|---|---|---|
| 1 | 查表解码 | zlib/Go 两级 9+links | 单级 `1<<max_bits` | `deflate_reader.hpp:380`；动态表 128 KiB 超 L2 → backlog |
| 2 | 静态表复用 | zlib `inflate_state` 一次分配 | **本轮做**（进程级 fixed 表） | `:412-448`；1e6 次省 2 次分配 + 544 项填充 |
| 3 | 惰性初始化 | zlib 懒清 window | **本轮做**（32 KiB 窗口不清零） | `:1229`；1e6 次省 32 GB 写 |
| 4 | 零拷贝输出 | zlib 写用户 buffer | **已有** | `reader_engine.hpp:216`；§10.3 拷贝计数 |
| 5 | 批量/单发 API | `ZSTD_compress`/`compress2` | ❌ 仅流式 | 小块 0.276× 的次因；backlog |
| 6 | SIMD | zlib 有少量 SSE2 | ❌ | 位流/变长解码难向量化；不投入 |
| 7 | 分支消除 | Huffman 表 packed 字段 | 🟡 `entry.bits` 分支 | `:389-406`；可改 sentinel 表项 |
| 8 | 预取 | — | ❌ | 表项随机命中，`__builtin_prefetch` 收益需 A/B，未做 |
| 9 | 内联 | — | ✅ `DecodeSymbol` 成员内联 | objdump 无独立 `DecodeSymbol` 符号 |
| 10 | 位缓冲 | 32/64 位 accumulator | ✅ 64 位 `m_bit_buffer` | `:76` |
| 11 | 循环展开 | — | ✅ `MatchLength` 8 字节 | `:576-604` |
| 12 | 分配消除 | — | 🟡 固定表已消除；动态表 `assign` 复用容量 | `:358` |
| 13 | 错误路径冷分离 | — | 🟡 `Fail()` 统一出口 | 未标 `[[unlikely]]` |
| 14 | 数据结构紧凑 | zlib `uint16` 表项 | 🟡 4 B/项（symbol+bits+padding） | 可压到 3 B 但无实测收益 |
| 15 | 算法替换 | 动态 Huffman | ❌ | 压比短板根因，backlog 最高优先 |
| 16 | 流式增量 | 三格式共用引擎 | ✅ | `reader_engine.hpp` |
| 17 | 并发 | — | ✅ 实例无共享、可并行 | §11 L5 4 线程 |
| 18 | syscall/IO 减少 | 32 KiB 输入缓冲 | ✅ 64 KiB 输出缓冲 + 批量写 | `constants.hpp:35-39` |

**物理下限（前 5 类）**：16 B 往返 5.7 µs/次（0.174 Mops/s）中，Reader 构造已无建表/清窗，剩余成本 ≈ Writer `m_head.assign(32768)` + `m_previous.assign(32768)`（256 KiB 写，按 40 GB/s 约 6.4 µs 上限）+ 3 次内存分配；这与「对 zlib 0.276×」一致，**说明短板在 Writer 侧而非解码表**。

## 14. 结论与未做

- **已改进**：1e6 次小块往返 +39.2%（同窗 5 对 A/B）；`Inflate` 指令 −3.8%；`304,572 checks / 0 failures`；变异红→绿闭环。
- **未达标（如实）**：⑮ 压比 1.34×、解压 0.83×、16 B 小块 0.28×；`≤1.1×` 不成立。
- **未做**：cachegrind（⑥ 只到 L2）；两级解码表；动态 Huffman 编码；批量 API；Writer 侧哈希表清零优化（下一轮首要，预计把 16 B 往返再提 2–3×）。

## 15. 二期优化（2026-11-29 @ `5af6fc4` + 本轮工作区）

两个硬缺口（16 B 小块 0.276×、压比 1.3385×）的根因修复与复测。

### 15.1 16 B 小块：写侧清零消除（根因 `deflate_writer.hpp:301-303`）

| 改动 | 位置 | 说明 |
|---|---|---|
| 哈希表惰性化 | `deflate_writer.hpp` `Reset()` | 不再 `assign(32768×2 × 8 B)`；改为 `clear()` + `m_tables_ready=false`，首次真正做 LZ77 才 `EnsureTables()` 分配/清零 |
| 小块纯字面路径 | `EncodeBlock` | `m_history.empty() && size <= 1024` 直接固定块字面量 + 与存储块择优，零哈希表操作 |
| 位写入器跨流复用 | `BitWriter::Reset()` | 保留字节缓冲容量，初始容量 4096→256 |
| 输出缓冲去零初始化 | `deflater.cpp:45` | `vector::resize(64 KiB)`（值初始化写零）→ `unique_ptr<uint8_t[]>`（`new[]` 不写零），1e6 次省 64 GB 写 |

### 15.2 压比：动态 Huffman（BTYPE=10）

- 新文件 `src/compress/deflate_huffman.hpp`：长度受限 canonical 码构建
  （二叉堆 + zlib `gen_bitlen` 式 overflow 修复 + **Kraft 和校验**，非法码表一律
  返回失败由调用方回退，绝不输出损坏流）、码长序列 16/17/18 RLE。
- `deflate_writer.hpp`：新增 `LzToken`/`Tokenize`/`EmitFixedTokens`/`EmitDynamicTokens`；
  `EncodeBlock` 改为「一次 LZ77 → 固定 / 动态 / 存储三者择优」。`Restore` 不回滚
  已写字节，故每次重写都从同一 checkpoint 开始（避免读到被覆盖的旧字节）。

### 15.3 ⑮ 五维复测（`bench/compress/bench_cmp9.cpp`，1 MiB 结构化日志，3 轮，`loadavg 0.54`）

| 维度 | 二期 | 一期（`28545d1`） | zlib 1.3 | 比值（二期/zlib） | ≤1.1× |
|---|---:|---:|---:|---:|---:|
| 压缩比（越小越好） | **0.2031** | 0.2544 | **0.1901** | **1.0685×** | ✅ |
| 压缩速度 MiB/s | 57.68 | 79.34 | **86.80** | 0.665× | ❌ |
| 解压速度 MiB/s | 425.78 | 434.01 | **586.63** | 0.726× | ❌ |
| 16 B 小块往返 Mops/s | **0.623** | 0.174 | **0.650** | **0.958×** | ✅ |
| 峰值 RSS | 未测（本轮无 `time -v`） | 11.8 MB | — | — | — |

- 16 B：0.174 → **0.623 Mops/s（3.58×）**，对 zlib 从 0.276× 升到 **0.958×**。
- 压比：0.2544 → **0.2031（−20.2%）**，对 zlib 从 1.3385× 降到 **1.0685×**。
- CV：本模块压缩 3.07%、解压 1.23%、16 B 2.86%；zlib 压缩 4.70%、解压 5.57%、16 B 0.89%。
- 压缩速度下降（0.929× → 0.665×）：动态块每块多做一次 token 化 + 3 次码表构建
  （litlen/dist/CL），且「探测不优则重写固定块」在部分块上写两遍。这是压比达标
  的代价，属已知取舍。

### 15.4 验证

- `go2cpp_compress_cross_test`：**checks=918 / failures=0**（新 golden 全部 24 条已按
  `GO2CPP_COMPRESS_GOLDEN_PRINT=1` 更新；zeros/random/repeated 输出未变，text 类因
  动态块变化）。
- `go2cpp_compress_test`：**checks=304572 / failures=0**（全绿，与一期 checks 数一致）。
- 构建：`.build-cmp9b`（独立目录，全量重编，0 error）。

### 15.5 未做（如实）

- **⑥ cachegrind 未跑**：本轮 70 分钟窗口被「16 B 修复 + 动态 Huffman 调试」占满，
  L1 仍只有 objdump，不谎报。
- **变异（已完成，红→绿）**：把 `EmitDynamicTokens` 的
  `++lit_freq[257 + LengthCodeIndex(token.litlen)]` 改成 `0 + LengthCodeIndex(...)`
  （长度符号统计落到 literal 区，码表缺 length 符号）→ `go2cpp_compress_cross_test`
  红：`zlib/zeros/default: decompress failed: compress: checksum mismatch` 等；
  还原后 **918 checks 全过**。证明动态块确实被使用且依赖频率统计。
- 5 对 A/B 交替、RSS 峰值、Windows golden 复验未做。

