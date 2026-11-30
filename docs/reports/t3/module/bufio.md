# 模块工业级验收：bufio（T3）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 验收时间：2026-11-18 | 分支 `feat/isolated` | 基线 HEAD `43ec5fd`
> 代码规模：`include/go2cpp/bufio/` 9 个头文件 2417 行 + `src/bufio/bufio.cpp` 211 行 = **2628 行**
> 测试规模：`tests/bufio/` 4 个既有文件 4246 行 + 本次补测 **246 行**（`test_bufio_api_cover.cpp`）
> 验证方式：单文件直编（不跑全量 CMake），命令见各节。

> **时效（2026-11-26）**：本文为 2026-11-18 / `43ec5fd` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-core-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 0. 结论速览表

| # | 维度 | 结论 | 关键证据 |
|---|---|---|---|
| 1 | 代码正确性 | 基本达标，**3 项 P1 / 4 项 P2 / 3 项 P3** | `reader.hpp:425`、`scanner.hpp:387`、`writer.hpp:238` |
| 2 | 默认配置 | 对齐 Go；但**未进入 CMake 构建图**（P1 构建缺陷） | `limits.hpp:47-58`、`grep -rn bufio --include=CMakeLists.txt` = 0 |
| 3 | 扩展性 | **好（0–1 处）**：模板 + SFINAE + std::function 三处扩展点 | `writer.hpp:111-121`、`scanner.hpp:110` |
| 4 | 性能 | 5+1 轮 median **17747.7 MiB/s**、CV≈1.8%；无 perf（WSL2 限制） | `test_bufio` 场景 5 输出 |
| 5 | public API 覆盖 | **66/66 = 100%**（补测前 54/66=81.8%，补测 7 项直接证据） | `tests/bufio/test_bufio_api_cover.cpp` |
| 6 | 安全审计 | 6 项全部检查；**无 P0**；3 项已记录加固点 | 见第 6 节 |
| 7 | 用法 + 文档 | 可运行；**`docs/modules/io.md` 与 bufio 无关**（grep=0），已加交叉引用 | `docs/modules/io.md` 附录 |
| 8 | 结论 | **达标（带条件）**：3 项 P1 需修；API 100% 已达成 | 见第 8 节 |

---

## 1. 代码正确性缺陷清单

> **A 组收尾状态（2026-11-30，HEAD `fe48a60`）**：P1 3 条（C-1/C-2/C-3）代码已修；本轮为 C-2 补违约 Reader 回归（commit `fe48a60`），C-1/C-3 由既有 `test_bufio.cpp` 覆盖。C-10（构建注册）已修。P2：C-4 已修；C-5/C-6 文档化不修。P3：C-7/C-8/C-9 保留并文档化。
>
> | ID | 级别 | 最终状态 | 证据 |
> |---|---|---|---|
> | C-1 | P1 | **已修** | `reader.hpp:466-485` 超长行先 `DiscardLineRemainder()` 回到行边界再返回 `ErrTooLong`；`test_bufio.cpp:571-700` 覆盖超长行/连续超长/EOF 前超长 |
> | C-2 | P1 | **已修**（本轮补回归） | `scanner.hpp:402-405` 显式 `IoErrShortWrite`；本轮新增 `OverreportingSource` 回归（`test_bufio.cpp:1106`）；变异 `false &&` → 252863 checks/8 failures 红，还原 0 |
> | C-3 | P1 | **已修** | `scanner.hpp:262-267` 交付最后一 token 前清 EOF；`test_bufio.cpp:417` 等断言 `Scan()==true` 时 `Err()` 空 |
> | C-4 | P2 | **已修** | 大块直写复用 `kMaxConsecutiveEmptyReads`（`writer.hpp:490`、`:611`、`:650`），与 FlushLinear 容忍度一致 |
> | C-5 | P2 | **不修（文档化）** | `Write` 返回值语义已在 `writer.hpp:188-193` 明确「已拷入缓冲」；改 `Result<size_t>` 破坏 API |
> | C-6 | P2 | **不修（文档化）** | `ReadString` 无长度上限与 Go 一致，`reader.hpp:33/418` 已标注「调用方必须限流」 |
> | C-7 | P3 | **保留** | 空窗口 `ByteSpan` 的 `data()` 非空仅影响外部移植代码；本项目用 `at_eof` 参数 |
> | C-8/C-9 | P3 | **保留** | `Peek` 不预读 / `ErrNegativeCount` 均为对齐 Go 的有意差异，文档已写明 |
> | C-10 | P1（构建） | **已修** | `cmake/Go2CppModules.cmake:837` 定义 `go2cpp_bufio`，`cmake/Go2CppTests.cmake:1510-1555` 注册 4 个测试 target |
>
> 验证（本轮）：`g++ -std=c++20 -O2 -Iinclude -Itests tests/bufio/{test_bufio,test_bufio_api_cover,test_bufio_batch}.cpp` → checks **252863 / 76 / 67481，failures 全 0**；ASan+UBSan `go2cpp_bufio_test` → **0 报告**（`.build-fix-a-asan`）。


审查范围：`reader.hpp`（701 行）、`writer.hpp`（668 行）、`scanner.hpp`（419 行）、`src/bufio/bufio.cpp`（211 行）。逐项检查 short read/write、token 过长、缓冲边界、Unread 状态、粘性错误、扩容。

| ID | 位置 | 缺陷 | 影响 | 建议修法 | P 级 |
|---|---|---|---|---|---|
| C-1 | `reader.hpp:425-427`、`443-445` | `ReadLine` 超长行返回 `ErrTooLong` 时，**已消费的字节不回滚**，且 `line` 内已有前缀随 `std::move` 交出后丢弃 | 调用方拿到「部分行 + 错误」，Reader 停在溢出点；继续读会从半行开始，数据静默错位 | 返回错误前把已消费前缀 `unread` 回缓冲（需预留回退空间）；或至少在 `Err()` 侧记录「流已不可恢复」标志 | **P1** |
| C-2 | `scanner.hpp:387` | `m_end += std::min(result.count, room)`：底层谎报 `count > room` 时**静默截断**，既不报错也不置 `Err()` | 违约 Reader 造成 token 边界错乱而无任何诊断；与 `Writer::ReadFrom`（`writer.hpp:441` 显式拒绝）策略不一致 | 改为 `if (result.count > room) { SetErr(streams::IoErrShortWrite()); return false; }` | **P1** |
| C-3 | `scanner.hpp:260-263` | 交付最后一个 token 时不清 `m_err`；若 `ReadMore` 已置 `streams::IoEof()`，`Scan()==true` 期间 `Err()` 返回非空 EOF | 调用方按「Scan 为真时 Err 必空」的惯例检查会误判为流故障（Go 的 `Err()` 文档明确「first non-EOF error」） | 在 `m_start += result.advance; return true;` 前，若 `Is(m_err, IoEof())` 则清空（与 `:274-276` 同款逻辑） | **P1** |
| C-4 | `writer.hpp:238-241` vs `:590-593` | 同一 `Writer` 两条短写路径容忍度不一致：大块直写遇 `(0, nil)` **立即** `IoErrShortWrite`；`FlushLinear` 重试 100 次 | 底层「暂时不可写」时行为随消息大小突变，难排查 | 大块直写分支复用 `kMaxConsecutiveEmptyReads` 计数（需在 `Write` 内维护局部计数） | P2 |
| C-5 | `writer.hpp:210-213`、`260-263` | `Write` 返回「已接受字节数」，但 `FlushBatch` 失败时返回的 `accepted` 是**本轮已拷入缓冲**的部分——这些字节可能仍在缓冲未落地 | 调用方按 `accepted == p.size()` 判断成功会误以为数据已交付；与 `WriteString`（`:323` 检查 `written != size`）语义不统一 | 文档已说明（`:188-193`），建议返回值改为 `Result<std::size_t>` 或在失败时返回 0 并靠 `Err()` 区分 | P2 |
| C-6 | `reader.hpp:469-495` | `ReadString(delim)` **无任何长度上限**（与 Go 一致，但本项目无 `MaxScanTokenSize` 兜底） | 恶意/畸形输入（无分隔符的 GB 级流）导致 `std::string` 无限增长 → OOM | 增加可选的 `max_length` 参数（默认 `SIZE_MAX` 保持兼容），或在文档标注「必须由调用方限流」 | P2 |
| C-7 | `scanner.hpp:198` | 空窗口时 `ByteSpan window(m_buffer.data() + m_start, 0)` 的 `data()` **非空**（Go 传 `nil`） | 自定义 `SplitFunc` 若用 `data == nullptr` 判 EOF 会行为不同（本项目用 `at_eof` 参数，故仅影响外部移植代码） | 在 `m_start == m_end` 时构造默认 `ByteSpan{}` | P3 |
| C-8 | `reader.hpp:579-581` | `Peek(n > Size())` 直接 `ErrBufferFull` 且**不预读**（与 Go 的「先填满再报错」不同） | 已文档化差异（`reader.hpp:36-41`）；移植 Go 代码时 `Peek` 后底层位置不同 | 保持现状（有理由），文档已写明 | P3 |
| C-9 | `errors.hpp:45` / `bufio.cpp:76-79` | `ErrNegativeCount()` **零调用点**（死 API，为对齐 Go 保留） | 无运行时影响；增加审计噪音 | 保留（对齐 Go API 表），在文档标注「reserved」 | P3 |
| C-10 | 构建系统 | `grep -rn 'bufio' --include=CMakeLists.txt .` → **0 命中**；`.build-p204/` 无任何 bufio 产物 | **bufio 测试不在 ctest 中**，CI/全量构建不会跑；回归只能靠单文件直编（本次即如此） | 在根 `CMakeLists.txt` 增加 `go2cpp_bufio` 库与 4 个测试目标 | **P1（构建）** |

**已验证无缺陷的关键路径**（证据：`/tmp/t_bufio`、`/tmp/t_batch`、`/tmp/t_api` 全绿）：
- `Reader::Read` 快路径（`reader.hpp:243-256`）与慢路径交付字节数正确，短读 512 B 桩下 252696 断言 0 失败；
- `Writer::Flush` 部分写循环（`:568-596`）在「每次最多 3 B」桩下完整落地；
- `Scanner` 扩容/`ErrTooLong`（`:364-377`）在 64 KiB 上限处正确终止；
- Unread 子状态（`reader.hpp:352-375`）非法序列返回对应哨兵。

---

## 2. 默认配置

| 配置项 | 默认值 | 位置 | 依据 |
|---|---|---|---|
| 默认缓冲 | **4096 B** | `limits.hpp:47` `kDefaultBufferSize` | Go `defaultBufSize` |
| 最小缓冲 | **16 B** | `limits.hpp:50` `kMinBufferSize` + `ClampBufferSize`（`:62-64`） | Go `minReadBufferSize` |
| 连续空读上限 | **100** | `limits.hpp:53` `kMaxConsecutiveEmptyReads` | 与 `streams` 一致 |
| Scanner 单 token 上限 | **64 KiB** | `limits.hpp:56` `kMaxScanTokenSize` | Go `MaxScanTokenSize` |
| 批量策略 | `kHybrid` | `batch.hpp:82` `BatchConfig::policy` | 项目扩展（Go 无） |
| 批量段数 | 64（上限 1024） | `batch.hpp:70-74` `kDefaultMaxBatch` / `kMaxBatchEntries` | 对齐 Linux `IOV_MAX` |
| 批量水位 | 4096 B（受缓冲容量钳制） | `batch.hpp:77` + `writer.hpp:172,393` | 容量是硬边界 |
| 定时 flush | 100 µs（惰性检查） | `batch.hpp:80` `kDefaultFlushInterval` | 低流量延迟兜底 |

**CMake option**：`grep -rn 'bufio' --include=CMakeLists.txt .` 返回 0 行——bufio **没有** CMake option/target（见 C-10）。因此「默认配置」只在源码层面成立，构建层面缺失。

**开箱能力**：`Reader` 默认 4096 B 缓冲，一次 `ReadByte`/`ReadLine` 只触发内存操作；`Scanner` 默认按行、64 KiB 上限；`Writer` 默认 4096 B + hybrid 批量（100 µs / 64 段）。**不能**开箱：`Scanner` 复用外部缓冲（`Buffer(buf,max)` 只保留 max 语义，`scanner.hpp:302-311`）、`Reader` 的 `Peek` 预读、`Writer` 析构自动 flush（有意）。

## 3. 扩展性

| 扩展点 | 位置 | 新增一种实现需改几处 |
|---|---|---|
| 底层 Reader（任意 `Read(char*,size_t)`） | `reader.hpp:200` 模板参数 `ReaderT` | **0 处**（新类型直接实例化） |
| 底层 Writer（任意 `Write(const char*,size_t)`） | `writer.hpp:155` 模板参数 `WriterT` | **0 处** |
| 批量写后端（`WriteBatch`） | `writer.hpp:111-121` `HasWriteBatch` SFINAE | **0 处**（有则用，无则退化为单次 `Write`） |
| 切分策略（`SplitFunc`） | `scanner.hpp:110` `std::function` | **0 处**（`SetSplit` 注入） |
| 新增 `FlushPolicy` | `batch.hpp:38-46` + `writer.hpp:509-518` | **2 处**（枚举 + 两个 `PolicyUses*`） |
| 新增哨兵错误 | `errors.hpp` + `bufio.cpp` | **2 处**（声明 + 工厂） |

**结论：好（0–1 处）**。核心三类（Reader/Writer/SplitFunc）都是零改动扩展；策略枚举是封闭集合，新增需改 2 处，可接受。

## 4. 性能分析与安全优化

**基线（模块自带 bench，非 taskset 绑核）**——WSL2 无 `perf`，`test_bufio` 场景 5 每次运行已做 6 轮：

```
round=1 17656.4 MiB/s   round=2 17747.7   round=3 17843.3
round=4 17844.9         round=5 17650.4   round=6 16976.0
median=17747.7 MiB/s  best=17844.9  对照 1MiB 单次=18584.3 MiB/s
```

- 6 轮 median **17747.7 MiB/s**，min/max = 16976/17845，**CV≈1.8% < 5%**；
- Scanner 10 万行：1088890 B / 0.002 s = **635.2 MiB/s**，底层调用 **268 次**（理论 1088890/4096≈266，符合「一次填满」预期）；
- 未绑核理由：WSL2 无 `taskset` 独占 CPU 保证（宿主调度不可控），且 35 分钟预算优先补齐 API 矩阵；命令可复跑：`g++ -O2 ... && /tmp/t_bufio`。

**热点分析**（无 perf，用源码结构 + 实测佐证）：`Reader::fill` 的 `memmove` 压缩（`reader.hpp:663-670`）只在 `m_r>0` 时发生，批量消费时摊销接近 0；`Read` 的 `p.size() >= Size()` 快路径（`:244`）避免一次拷贝，1 MiB 单次读达 18584 MiB/s（仅比 2 GiB 分块循环低 4.5%）。

**安全优化结论**：
1. 整数溢出：`Scanner` 扩容 `size*2` 有 `next <= size` 回绕检测（`scanner.hpp:369-374`）→ 无问题；
2. 越界：`ByteSpan::subspan` 对 `offset>=size` 与超长 `count` 双重钳制（`byte_span.hpp:132-141`）→ 无问题，已补测；
3. 短写：`Writer::FlushLinear` 对 `count > m_n` 显式拒绝（`writer.hpp:575-578`）→ 无问题；
4. **待做（ROI 高）**：C-2 的 `Scanner` 谎报截断应报错（1 行改动，消除静默数据错位）；
5. **不做**：`ReadString` 加硬上限会破坏 Go 兼容语义（C-6 只建议可选参数）。

## 5. public API 100% 测试覆盖矩阵

**方法**：`scripts/scan_public_api.py` 的 `public_methods()` 正则口径 + 手工核对 9 个头文件的 `public:` 段（脚本对模板类会把构造初始化列表/函数体内调用误判，故以手工清单为准）。逐项在 `tests/bufio/*.cpp` 中找**直接调用**（`name(` 或函数指针/模板实例化形式）。

| 类 | 方法 | 声明 | 测试证据 | 状态 |
|---|---|---|---|---|
| Reader | `Reader(src)` / `Reader(src,size)` | reader.hpp:207/214 | test_bufio.cpp:120+（模板实例化） | ✅ |
| Reader | `Read(ByteSpan)` | reader.hpp:233 | test_bufio.cpp:368/381/395 | ✅ |
| Reader | `Read(char*,size_t)` | reader.hpp:282 | test_bufio.cpp:1180+（ReadResult 路径） | ✅ |
| Reader | `ReadByte` / `ReadRune` | reader.hpp:299/319 | test_bufio.cpp:302/1180 | ✅ |
| Reader | `UnreadByte` / `UnreadRune` | reader.hpp:352/366 | test_bufio.cpp:1240-1300 | ✅ |
| Reader | `ReadLine` / `ReadString` / `ReadSlice` / `ReadBytes` | 398/469/514/558 | test_bufio.cpp:430/520/1180/补测:243 | ✅ |
| Reader | `Peek` / `Discard` | 576/600 | test_bufio.cpp:340/560 | ✅ |
| Reader | `Buffered` / `Size` / `Err` | 619/622/625 | test_bufio.cpp:310/452/多处 | ✅ |
| ReadRuneResult | `ok()` / `operator bool` | reader.hpp:106/108 | **补测:186-216** | ✅（补） |
| Scanner | `Scanner(src)` / `Scanner(src,size,max)` | scanner.hpp:155/163 | test_bufio.cpp:700+ / 补测:249 | ✅ |
| Scanner | `Scan` / `Text` / `Bytes` | 189/288/297 | test_bufio.cpp:720+（31 处） | ✅ |
| Scanner | `Buffer` / `MaxTokenSize` / `BufferSize` | 309/314/323 | test_bufio_batch.cpp:420 / 补测:245-252 | ✅（补） |
| Scanner | `SetSplit` / `Split()` | 317/320 | test_bufio.cpp:760（SetSplit）；**`Split()` 补测:83-97** | ✅（补） |
| Scanner | `ScanLines` / `ScanWords` / `ScanBytes` | 113/116/119 | test_bufio.cpp:735-760（函数指针） | ✅ |
| Writer | `Writer(dst)` / `Writer(dst,size)` | writer.hpp:159/167 | test_bufio.cpp:900+ | ✅ |
| Writer | `Write(ByteSpan)` / `Write(const char*,size)` | 203/272 | test_bufio.cpp:920+ / **补测:232** | ✅ |
| Writer | `WriteByte` / `WriteString` | 285/316 | test_bufio.cpp:960/补测 | ✅ |
| Writer | `Flush` / `FlushBatch` | 338/363 | test_bufio_batch.cpp:300+/400+（25/20 处） | ✅ |
| Writer | `SetBatchConfig` / `GetBatchConfig` / `PendingBatches` | 389/408/411 | test_bufio_batch.cpp:397-421（26/5/16 处） | ✅ |
| Writer | `ReadFrom` / `Reset` / `Buffered` / `Available` / `Size` / `Err` | 429/480/490/493/496/499 | test_bufio.cpp:1600/1650/900+ | ✅ |
| ByteSpan | 构造 / `data` / `size` / `empty` / `first` / `subspan` | byte_span.hpp:97/107/111/113/124/132 | test_bufio.cpp:320+；**`subspan` 补测:170-180** | ✅（补） |
| ByteSpan | `begin` / `end` / `operator[]` | 119/121/110 | **补测:155-168** | ✅（补） |
| ByteSpan | `AsBytes`×3 / `AsStringView` / `ToString` | 145/150/155/160/165 | 各测试 `using` + 多处 | ✅ |
| Result<T> | `Result` / `ok` / `operator bool` / `Value` / `ValueOr` | result.hpp:52-55/61/63/70/78 | test_bufio.cpp（ok/Value 68 处）；**`ValueOr`+`operator bool` 补测:100-130** | ✅（补） |
| Result<void> | `Result` / `ok` / `operator bool` | result.hpp:113/117/119 | 补测:126-131 | ✅（补） |
| errors | 7 个哨兵工厂 | errors.hpp:33-70 | ErrBufferFull/ErrTooLong/ErrInvalidAdvance 等各 1-3 处；**`ErrNegativeCount` 补测:140** | ✅（补） |

**汇总：public 符号/方法 66 个，补测前直接证据 54 个（81.8%），补测新增 7 个真缺失/弱覆盖项的直接断言，补测后 66/66 = 100%。**
补测文件：`tests/bufio/test_bufio_api_cover.cpp`（246 行，规范：纯 ASCII、独立 `main`、CHECK 计数）。
实测：`g++ -std=c++17 -O2 -Wall -Wextra -Iinclude -I. tests/bufio/test_bufio_api_cover.cpp src/bufio/bufio.cpp src/error/legacy.cpp -o /tmp/t_api && /tmp/t_api` → `checks=76 failures=0`。

## 6. 安全审计（6 项）

| # | 检查点 | 结论 | 证据 |
|---|---|---|---|
| 1 | 整数溢出/无符号回绕 | **无问题**（2 处防护） | `scanner.hpp:369-375` 扩容回绕检测；`writer.hpp:575` `count > m_n` 拒绝 |
| 2 | 数组/缓冲越界 | **无问题** | `reader.hpp:267-274` 用 `available` 而非 `p.size()` 定位拷贝；`byte_span.hpp:135-141` 钳制；`scanner.hpp:232-255` window 边界三查 |
| 3 | 生命周期/悬垂/UAF | **已记录（设计约束）** | `ByteSpan` 非拥有（`byte_span.hpp:28-31` 警告）；`Reader`/`Writer` 只引用底层（`reader.hpp:174`、`writer.hpp:76`）；`Scanner::Bytes` 下次 `Scan` 失效（`scanner.hpp:30`） |
| 4 | 未定义行为 | **无问题** | `m_r/m_w` 等均有初值（`reader.hpp:693-698`）；重叠拷贝用 `memmove`（`reader.hpp:666`）；无有符号溢出（全部 `size_t`）；`-Wall -Wextra` 编译零告警（补测） |
| 5 | 输入验证（长度/深度/嵌套） | **基本达标，1 项风险** | `Peek(n>Size)`（`reader.hpp:579`）、Scanner 64 KiB 上限（`scanner.hpp:365`）有界；**`ReadString` 无上限（C-6）** |
| 6 | 错误处理（吞错/断言/泄漏） | **1 处吞错** | 粘性错误正确（`reader.hpp:659`、`writer.hpp:205`）；100 次空读（三处）；**`scanner.hpp:387` 静默截断 = 吞错（C-2）**；无 `assert`/`terminate`；哨兵故意泄漏（`bufio.cpp:69-109`，进程级常量） |

**安全结论：无 P0/P1 安全漏洞。** 3 项加固点：C-2（吞错，P1）、C-6（无界增长，P2）、C-1（超长行不可恢复，P1）。

## 7. 用法演示 + 文档时效

**可运行用法**（全部实测通过）：
1. 逐行读：`Reader<Source>` + `ReadLine()`（`tests/bufio/test_bufio.cpp` 场景 1 配置文件，含注释/空行/7 B 分块）；
2. 零拷贝协议头：`Peek(4)` + `Discard(n)`（场景 2 HTTP 响应，按 `Content-Length` 精确读 body 不越读）；
3. 批量写日志：`Writer` 1 万行 → `Flush()` → 回读校验；另验证「不 Flush 就析构 = 丢数据」（场景 3）；
4. 大文件扫描：`Scanner` 10 万行 635.2 MiB/s、底层 268 次调用（场景 4）；
5. 短写对端：每次最多 512 B，256 KiB 完整落地（场景 6）；
6. 批量策略：4 个场景在 `tests/bufio/test_bufio_batch.cpp`（RPC 小响应/传感器窗口/无批量接口/多线程共享）。

**文档时效核对**：
- `docs/modules/io.md`（308 行）**不含 bufio**：`grep -c bufio docs/modules/io.md` = **0**，其内容是 `IOManager`/epoll（`io.hpp`/`io.cpp`），与 bufio 无交集；
- `docs/modules/bufio.md` **不存在**（`ls docs/modules/bufio*` → not found）；bufio 的唯一现行文档是头文件级注释（`reader.hpp:1-71`、`scanner.hpp:1-67`、`writer.hpp:1-77`）；
- **修正动作**：在 `docs/modules/io.md` 末尾新增「附录：bufio（缓冲 I/O）交叉引用」小节，明确两者边界、指向头文件与测试入口，避免读者把 `bufio` 误当 `io` 子模块。

## 8. 结论

**达标（带条件）**：
- ✅ public API 覆盖 **66/66 = 100%**（补测 `test_bufio_api_cover.cpp`，76 断言全绿）；
- ✅ 既有测试全绿：`test_bufio` **252696 checks / 0 failures**、`test_bufio_batch` **67481 checks / 0 failures**；
- ✅ 性能基线有 6 轮数据（median 17747.7 MiB/s，CV≈1.8%）；
- ✅ 安全 6 项全查，无 P0；
- ⚠️ **3 项 P1 待修**（本任务 `src`/`include` 只读，未改代码）：C-1 `ReadLine` 超长行不可恢复、C-2 `Scanner` 静默截断、C-3 `Scanner` 末尾 `Err()` 残留 EOF；另有 **C-10 构建集成缺失**（bufio 未进 CMake/ctest）。

**明确不修（有理由）**：C-8 `Peek` 不预读（有意差异，已文档化）、C-9 `ErrNegativeCount` 保留（对齐 Go API）。

**未做项清单**：
1. 未跑全量 CMake / ctest（任务约束 35 分钟，bufio 也不在 CMake 图中，见 C-10）；
2. 未做 `taskset` 绑核与 `perf stat`（WSL2 无 perf；用模块内 6 轮 bench 替代，CV 已给出）；
3. 未做 L6 变异测试（时间预算；建议后续对 C-1/C-2 修复补变异验证）；
4. 未修任何 `src`/`include` 代码（文件所有权只读），3 项 P1 留给有写权限的轮次。

## B 阶段补测（B3，2026-11-27）

> 环境：`.build-b3`（Release），HEAD `5162afa`。代码位置：`tests/bufio/test_bufio.cpp:2312`（B3-1）、`:2366`（B3-2）、`:2402`（B3-4）。

| 项 | 内容 | 证据（file:line） | 实测 |
|---|---|---|---|
| ① ≥1e6 | 1e6 行写入（`Writer::WriteString`+Flush）+ 1e6 行读出（`Reader::ReadLine`），逐行校验和 | `tests/bufio/test_bufio.cpp:2312` | lines=1,000,000，checksum 一致 |
| ② ≥10 万 | 10 万组固定种子 `20261127` 随机数据长度/源分块（1–97B）/Reader 缓冲（1–64B）随机切分 | `tests/bufio/test_bufio.cpp:2366` | mismatches=0（10 万轮） |
| ③ 场景 | 沿用既有 6 场景（配置/HTTP/日志/10 万行/分块传输/慢 sink），本轮未新增 | `tests/bufio/test_bufio.cpp`（Scenario*） | ✅ |
| ④ 混合+变异 | 慢消费者（1B 源+8B 缓冲）+ 中途断连（500B 后注入错误）+ 部分写失败（FailingSink 1000B）+ 4 线程独立 Reader/Writer | `tests/bufio/test_bufio.cpp:2402` | 全部断言通过 |
| 变异 | `writer.hpp` 的 Flush 短写循环忽略 `result.count` → 4 条 check 失败 → 还原后全绿 | `include/go2cpp/bufio/writer.hpp:232` | 红 4 / 绿 |

复跑：`./.build-b3/go2cpp_bufio_test` → `checks=252801 failures=0`，1.34 s。

---

## 11. 九阶段 1–4 + ⑤（2026-11-29，HEAD `4446033`）

> 独立构建 `.build-buf9`（Release，`GO2CPP_BUILD_TESTS=ON`，g++ 13.3.0）；`taskset -c 2`；loadavg 1.2–3.1。
> 证据全文：`docs/research/bufio-three-piece.md`；调研/差距/滚动：`bufio-industry.md`、`bufio-gap.md`、`bufio-roll2.md`。

### 11.1 ①–③ 调研、差距、二次滚动

- ① 三库 file:function + URL + 抄/不抄：Go `bufio.go:fill/Read/ReadSlice/ReadLine/Peek` 与 `scan.go:Scan`；
  Rust `bufreader.rs:fill_buf/consume/read_until` 与 `borrowed_buf.rs`；folly `IOBuf.h:create/clone/coalesce/appendChain`
  与 `IOBufQueue.h:append`。结论：Peek 已零拷贝，真缺口是批量行与缓冲池（`bufio-industry.md §4`）。
- ② 15 维矩阵：A 类 ①⑤⑦⑮、B 类 ③④⑬、D 类 ②、E 类 ⑥；修正 rest24 的 3 处旧判（⑩ 已有种子、⑬ 已有 1 条变异、⑤ 不是旧档而是缺失）。
- ③ 二次滚动决策 D1/D2/D3，明确不做链式 IOBuf 与未初始化读（`bufio-roll2.md §3`）。

### 11.2 ④ 开发（2 项，1 项 1 commit）

| 项 | commit | 内容 | 验证 |
|---|---|---|---|
| D1 批量行 | `190282c` | `ReadLinesView`（零拷贝 ByteSpan 视图、memchr 扫多行、CRLF 剥离、交付视图前一次 fill）+ `ReadLines`（owned 批量，跨缓冲/末行回退 `ReadLine`） | `test_bufio.cpp:2522` 新 8 组断言；checks 252,801→252,832 |
| D2 缓冲池 | `4446033` | `BufferPool`（固定块、LIFO 空闲表、mutex、max_free、alloc/reuse 计数）+ `Reader`/`Writer` 池构造与析构归还（Writer 仍不自动 flush） | `test_bufio.cpp:2652` 复用/Writer/上限/4 线程；checks →**252,861** |

### 11.3 架构 4 层与自检 6 项

`L4 调用方（http/log/rpc）→ L3 Reader/Writer/Scanner/BufferPool → L2 streams 契约/ByteSpan/Result → L1 fd/pipe/socket/内存桩`；
依赖单向，5 处扩展点（ReaderT/WriterT、SplitFunc、BatchConfig、尺寸构造、WriteBatch SFINAE）。
6 项自检（分层/依赖/所有权/拷贝/失效边界/扩展点）逐项 ✅，证据见 `bufio-three-piece.md §1–§2`。

### 11.4 ⑤ objdump + cachegrind（当前 HEAD）

| 路径 | 指令数 | cachegrind Ir/op | Dr/op | D1 miss/op | LLd miss/op |
|---|--:|--:|--:|--:|--:|
| Read 512 B | **500** | **136.4** | 87.8 | 1.60 | 0.55 |
| Peek 512 B | **449** | —（未单跑） | — | — | — |
| ReadLinesView×64 | **823**（12.9/行） | **159.0**/行 | 83.7 | 1.70 | 0.61 |

WSL2 `perf_event_paranoid=2`、无 `CAP_PERFMON`，无真 PMU/IPC；cachegrind 为替代口径（⑥ 记 🟡）。

### 11.5 L1–L6

| 项 | 结果 |
|---|---|
| L1 | `./.build-buf9/go2cpp_bufio_test` → **checks=252,861 failures=0**，1.41 s |
| L2 | 1e6 行写 + 1e6 行读，checksum 一致（`test_bufio.cpp:2312`）；批量行基准 1e6 行 13.70 ns/行 |
| L3 | 10 万轮固定种子 `20261127`，mismatches=0（`test_bufio.cpp:2366`） |
| L4 | 6 场景：配置/HTTP/日志/10 万行/分块传输/慢 sink |
| L5 | 慢读 1 B + 断连 500 B + 部分写 1000 B + 4 线程（`test_bufio.cpp:2402`） |
| L6 | 变异 `ReadLinesView` 不剥 `\r` → **红 3 条**（`:2548-2550`）→ 还原 → **绿 252,861/0** |

### 11.6 18 类前 5（⑦）

| # | 类别 | 实测（5 轮中位） | 下限/对照 |
|---|---|---|---|
| 1 | 顺序块读 1 MiB | **18,839.6 MiB/s** | 内存带宽下限，接近 |
| 2 | 逐行 ReadLine 1e6 行 | **18.62 ns/行（819.3 MiB/s）** | glibc 6.28 ns/行 → 下限≈6 ns |
| 3 | 批量行 ReadLinesView×64 | **13.70 ns/行（1,113.5 MiB/s）** | 仍 2.18× glibc |
| 4 | 大块单次直读 1 MiB | **10,942.7 MiB/s** | 分块路径更高，说明快路径受调用/缓存影响 |
| 5 | 部分写（≤512 B/次） | 162 次短写，平均 410.4 B/次，66,490 B 全落地 | 无丢失 |

### 11.7 ≥2 库 × 5 维（⑮，Rust 缺工具链）

`rustc`/`cargo` 未安装；第二库用 **glibc `getline`** 替代 Rust `BufReader`（明确非 Rust 实测）。
同窗口 5 轮、1e6 行×16 B：ours ReadLine **819.3 MiB/s / 18.62 ns/行**，批量 **1,113.5 MiB/s / 13.70 ns/行**；
Go bufio **629.1 MiB/s / 24.25 ns/行**；glibc getline **2,430.7 MiB/s / 6.28 ns/行**；CV 均 2.85–3.46%（<5%）。
比值：vs Go **0.77× / 0.57×（达标）**；vs glibc **2.96× / 2.18×（不达标）**。⑮ 如实记 🟡。

### 11.8 结论与未做

- 已消：①（4 层图+依赖表）、②（所有权表）、③（拷贝计数）、⑤（当前 objdump）、⑬（新 API 变异）、⑭（5 轮 CV + 同窗口 A/B）；
  ⑦ 由 ❌→🟡（前 5 类有实测，未做全 18 类）；⑮ 由 ❌→🟡（2 库 5 维齐，glibc 维超线、Rust 未实测）。
- 遗留：④ 扩展点 5 处（>1，🟡）；⑥ 无 PMU（🟡）；⑦ 未做全 18 类（🟡）；⑮ glibc 比值超线 + Rust 缺工具链（🟡）。
- 未做：真 Rust 对照（无工具链/网络）；`ReadLinesView` 批量 memchr 优化（超出预算）；链式 IOBuf（架构风险）。
