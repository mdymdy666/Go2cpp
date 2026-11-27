# 模块验收报告 · compress（flate / zlib / gzip）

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
