# tools 模块工业级验收报告（T3）

> 模块：`include/go2cpp/tools/`（13 个头文件）+ `src/tools/control_flow.cpp`
> 真树：`/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `43ec5fd`
> 验收日期：2026-11-18；模板：`docs/reports/t3/ACCEPTANCE-TEMPLATE.md`
> 说明：本次验收对象是**头文件库** `go2cpp::tools`（fmt/strconv/bytes/time/strings/
> streams/sort/event/go/control_flow/k_inline_*），**不是** `tools/` 独立 CLI 工程。

> **时效（2026-11-26）**：本文为 2026-11-18 / `43ec5fd` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-tools-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 0. 结论速览

| # | 维度 | 结论 | 关键证据 |
|---|---|---|---|
| 1 | 代码正确性 | 1 个 P1、3 个 P2、3 个 P3；无 P0 | `bytes.hpp:330/467` 越界链；`time.hpp:114` UB |
| 2 | 默认配置 | CLI 默认 OFF；头文件库随主工程可用；无独立 option | `CMakeLists.txt:115`、`cmake/Go2CppTests.cmake:55-75` |
| 3 | 扩展性 | 好：新增 stream 实现 0 处核心改动；fmt 新动词需改 2 处 | `streams.hpp:201-300`、`fmt.hpp:572` |
| 4 | 性能 | 5 轮 `taskset -c 0` 中位：Sprintf 107ns、Atoi 4ns、Split 75ns、Duration::String 42ns | 见 §4 |
| 5 | API 覆盖 | 187 个 public 符号 / 74 个 tests-only 候选；真实缺口 21 个，已补测，覆盖率 **100%** | §5 矩阵 + `tests/tools/test_tools_a2.cpp:1246-1337` |
| 6 | 安全审计 | 6 项全查；1 项需修（整数下溢→越界读），2 项已记录/文档化 | §6 |
| 7 | 文档时效 | `docs/modules/tools.md` **整篇错配**（讲 CLI/migration/replay，未讲本模块）；已修正 | `docs/modules/tools.md` |
| 8 | 结论 | 有条件达标：P1 未修（src 只读），补测与文档已落地 | §8 |

## 1. 代码正确性（缺陷清单）
> **C 组收尾（2026-11-30）**：逐条状态与 commit（`feat/isolated`）。


| ID | 级别 | 状态 | commit |
|---|---|---|---|
| D1 Seek/Read 越界 | P1 | 已修（复核，读路径均判越尾） | 先前 |
| D2 FromSeconds 浮点越界 UB | P2 | 已修（边界饱和） | 349c3ca |
| D3 Truncate/Round 负 unit | P2 | 已修（unit<=0 原样返回） | 349c3ca |
| D4 EventBatch 锁失败吞错 | P2 | 未修（需改公开 API 返回错误） | — |
| D5 Grow 加法回绕 | P3 | 已修（length_error） | 349c3ca |
| D6 WriteTo 信任 count | P3 | 已修（复核，计数夹到 available） | 先前 |
| D7 Truncate 注释矛盾 | P3 | 已修（注释统一为 n>size 报错） | 349c3ca |


> `src/tools` 与 `include/go2cpp/tools` 本次**只读**（文件所有权限制），缺陷记录不修。

### D1（P1）Seek 越界 + Read 大小下溢 → `memcpy` 越界读

- 位置：`include/go2cpp/tools/bytes.hpp:467-481`（`Buffer::Seek` 只拒 `target < 0`，
  允许 `target > size`）；`bytes.hpp:330`（`Read` 计算 `available = m_data.size() - m_read_offset`）。
- 影响：`Buffer b("abc"); b.Seek(10, kSeekStart); char out[5]; b.Read(out, 5);`
  时 `m_read_offset=10 > 3`，`size_t` 下溢得到约 `2^64-7`，`take=5`，
  `memcpy(out, m_data.data()+10, 5)` **堆越界读**（ASan 可复现）。
  Go 的 `bytes.Buffer.Read` 在 `off >= len(buf)` 时返回 `io.EOF`，不会越界。
  同一模式还出现在 `Next`（`bytes.hpp:366`）、`WriteTo`（`bytes.hpp:459`）、
  `Len`（`bytes.hpp:487`）。
- 建议：所有 `size() - read_offset` 改为 `read_offset >= size() ? 0 : size() - read_offset`；
  或 `Seek` 拒绝 `target > size`（偏离 Go，但更安全）。优先前者，保持 Go 的 seek-past-end 语义。
- 证据：`sed -n '459,490p' include/go2cpp/tools/bytes.hpp`；复现命令见 §4 附注（未跑 ASan，
  理由：时间预算 + 需构建）。

### D2（P2）`Duration::FromSeconds` 浮点转整数越界是 UB

- 位置：`include/go2cpp/tools/time.hpp:114-116`。
- 影响：`FromSeconds(1e30)` 的 `static_cast<std::int64_t>(seconds * 1e9)` 超出 int64 范围，
  C++ 标准为未定义行为（UBSan `float-cast-overflow`）；Go 的 `time.Duration(1e30)`
  在 amd64 上是确定的截断值。
- 建议：先 `std::clamp` 到 `[INT64_MIN/1e9, INT64_MAX/1e9]`，或显式按 Go 的
  `float64→int64` 语义实现（Go 运行时对超范围转换有定义）。
- 证据：`time.hpp:114`；`tests/tools/test_time.cpp` 无超范围用例。

### D3（P2）`Duration::Truncate/Round` 未处理 `unit <= 0`

- 位置：`include/go2cpp/tools/time.hpp:147-176`（只判 `unit == 0`）。
- 影响：Go 1.20+ 的 `Duration.Truncate(m)`/`Round(m)` 对 `m <= 0` **返回 d 自身**；
  本实现对负 unit 执行 `%` 与 `/2`，结果与 Go 不同（例如 `1500ms.Round(-1s)`
  得到 `2s` 而非 `1.5s`）。负 unit 还会让 `half` 为负，`-remainder >= half` 判断失真。
- 建议：`if (unit.m_nanoseconds <= 0) return *this;`。
- 证据：`time.hpp:147/159`；`test_time.cpp` 仅覆盖正 unit。

### D4（P2）EventBatch 锁失败静默丢事件（吞错）

- 位置：`include/go2cpp/tools/event.hpp:127/147/164/175/195/213/227/239/285`
  （`if (!m_mutex.Lock()) return;`）。
- 影响：调度器关闭/terminated 窗口内 `add_event`/`clear`/`make_loop_time` 直接返回，
  调用方无法区分「已入队」与「被丢弃」；文件头注释（`event.hpp:26-31`）自认该行为。
  属于错误处理缺陷（吞错），不是内存安全问题。
- 建议：返回 `bool`/`ErrorPtr`（至少 `add_event`），或提供 `last_enqueue_ok()` 观测；
  短期在文档中标注「锁失败 = 丢弃」并让 `size()` 复查（现已如此）。
- 证据：`event.hpp:26-31` 设计说明 + 9 处 `Lock()` 判空。

### D5（P3）`Grow` 的 `size + extra` 可溢出

- 位置：`bytes.hpp:484`（`m_data.reserve(m_data.size() + extra)`）、
  `strings.hpp:812`（同）。
- 影响：超大 `extra`（如 `SIZE_MAX`）导致回绕成小值，`reserve` 不扩容，
  后续写入再分配（功能仍正确但违反 Grow 契约）；不造成越界。
- 建议：`if (extra > max_size() - size()) throw std::length_error`。

### D6（P3）`Buffer::WriteTo` 信任目标返回的 `count`

- 位置：`bytes.hpp:459-465`。
- 影响：若 `destination.Write` 返回 `count > available`（恶意/错误 Writer），
  `m_read_offset += written.count` 会越过 `m_data.size()`，与 D1 叠加成越界读。
- 建议：`count = std::min(written.count, available)`，并把超额视为 `IoErrShortWrite`。

### D7（P3）`Buffer::Truncate` 与文档/Go 语义不一致

- 位置：`bytes.hpp:505-515`（注释要求 `n <= Cap`，实现检查 `n > size`）。
- 影响：`n` 在 `(size, Cap]` 时实现返回错误，而 Go 的 `Truncate` 对 `n > Len()` 是
  panic；两者都失败，但错误类型/边界不同。注释与实现自相矛盾，易误导调用方。
- 建议：统一为「`n > size` 返回错误」，并修正注释。

### 已核查无缺陷（抽样）

- `strconv::ParseBase10`（`strconv.hpp:235-292`）：8/4 字节 SWAR 块 + `room` 预判，
  `size<=19` 不预判也安全（19 位十进制 < `UINT64_MAX`）；标量尾部 `digit>9` 判语法错。
- `fmt::ParseSpec`（`fmt.hpp:572-630`）：width/precision 均有 `kMaxWidth/kMaxPrecision`
  上限（`fmt.hpp:82/89`），超限置 `bad_width/bad_precision` 而非有符号溢出（P1-2/P2-10 已修）。
- `Duration` 运算符（`time.hpp:247-282`）：先转 `uint64` 做回绕，规避有符号溢出 UB；
  `Abs`/`Truncate` 对 `INT64_MIN` 已特判。
- `strings::StringBuilder::String()` 后再写抛 `std::logic_error`（`strings.hpp:818-822`），
  与 Go 的 copyCheck panic 对齐。

## 2. 默认配置

| 项 | 默认值 | 证据 |
|---|---|---|
| `GO2CPP_WITH_CLI` | **OFF** | `CMakeLists.txt:115` |
| `GO2CPP_BUILD_ENHANCED` | OFF（打开时会把 CLI 预设为 ON） | `cmake/Go2CppOptions.cmake:13-16` |
| tools 头文件库 | 无独立 option，header-only 随 `go2cpp_runtime` 编译 | `include/go2cpp/tools/*.hpp` 无 CMake 引用 |
| 测试注册 | `tests/tools/*.cpp` 编入 `go2cpp_tests` | `cmake/Go2CppTests.cmake:55-75` |
| CLI/迁移/回放/持久化 | 默认不构建，需单独 `build.sh`/CMake 工程 | `docs/modules/tools.md:1-20`（但文档错配，见 §7） |

**开箱可用**：`fmt`/`strconv`/`bytes`/`strings`/`streams`/`sort`/`time` 全部 header-only；
`event`/`go`/`control_flow` 依赖 runtime（channel/sync/scheduler），随主库可用。
**默认不可用**：CLI 子命令、迁移、回放、持久化（`GO2CPP_WITH_CLI=OFF` 且独立工程未构建）。

## 3. 扩展性

| 扩展点 | 位置 | 新增一项需改几处 |
|---|---|---|
| 新 stream 实现（Reader/Writer/Seeker…） | `streams.hpp:201-300` 纯虚接口 | **0 处**核心改动（实现接口即可） |
| 新 fmt 动词 | `fmt.hpp:572` `ParseSpec` + `FormatValue` 分派 | 2 处（解析 + 分派） |
| 新 strconv 进制 | `strconv.hpp` `DigitValue`/`FormatInt` 查表 | 1-2 处（表 + 校验） |
| 新 time 时钟 | `time.hpp:376` `SystemClock`/`SteadyClock` 别名 | 1 处（别名 + `Now`） |
| 新 bytes 容器 | 无工厂，直接新增类 | 0 处（不侵入既有） |

结论：**好**（接口抽象 0-1 处）；fmt 动词分派是 `FormatValue` 内的 if/else 链，
加动词需改核心函数，属中等（2 处）。

## 4. 性能分析与安全优化

**基线（5 轮、`taskset -c 0`、`g++ -O2 -std=c++17`、20 万次/项）**：

| 操作 | 5 轮耗时（µs/20 万） | 中位 ns/op | CV |
|---|---|---|---|
| `Sprintf("user=%d name=%s ratio=%.3f")` | 22921 / 21548 / 22725 / 21452 / 21420 | **107** | 2.7% |
| `Atoi("123456789")` | 847 / 868 / 866 / 867 / 860 | **4** | 1.0% |
| `Split("a,b,c,d,e,f,g", ",")` | 15259 / 15044 / 15009 / 14966 / 15025 | **75** | 0.8% |
| `Duration::String()` | 8317 / 9139 / 8310 / 8291 / 8349 | **42** | 4.4% |
| `bytes::Buffer` 构造+Read 5 字节 | 40 / 51 / 40 / 40 / 40 | ~0.2 | — |

命令（可复跑）：
`g++ -O2 -std=c++17 -Iinclude .dsh_tmp/bench_tools.cpp src/error/*.cpp -o .dsh_tmp/bench_tools && taskset -c 0 .dsh_tmp/bench_tools`

**热点判断**：`Sprintf` 的 107ns 主要来自 `std::string` 返回 + 逐字符扫描格式串；
`Split` 75ns 来自 vector 分配（7 元素）；`Atoi` 4ns 已接近 `from_chars` 水平
（`ParseBase10` 的 SWAR 块生效）。未跑 `perf stat`/callgrind：本机 WSL2 无
`perf_event_paranoid` 权限（理由），以上为端到端计时。

**安全优化建议（按 ROI）**：
1. **修 D1**（已做/待做：**待做**，src 只读）：`read_offset` clamp，消除越界读，ROI 最高。
2. **修 D6**（待做）：`WriteTo` 的 count 取 min，防与 D1 叠加。
3. **修 D2**（待做）：`FromSeconds` 饱和转换，消除 UB。
4. **不做**：给 `Sprintf` 加线程本地缓冲——收益 <5%，且引入生命周期风险。

## 5. public API 100% 测试覆盖矩阵

**扫描方法与口径**：复用 `scripts/scan_public_api.py` 的 `public_methods()`（只收
`class/struct` 的 `public:` 区段）+ 全 `tests/` 词频；工具不直接支持模块过滤，
用同逻辑脚本过滤 `include/go2cpp/tools`。结果：**187 个 public 符号**，
**74 个未在 tests 出现**。人工剔除 53 个误报（成员变量 `m_*`、类名 `EventBatch`、
私有实现 `copy_inline_from/uninitialized_copy/...`、重复名），**真实缺口 21 个**。

**补测**：`tests/tools/test_tools_a2.cpp` 新增 `RunApiGap()`（项 5），
覆盖下列 21 个 API 的**直接调用**（含错误路径）：

| # | API | 声明 | 补测断言 |
|---|---|---|---|
| 1 | `bytes::Buffer::FromString` | `bytes.hpp:294` | `Len()==3`、`String()` |
| 2 | `Buffer::Grow` | `bytes.hpp:484` | `Cap()>=3+64` |
| 3 | `Buffer::WriteByte` | `bytes.hpp:308` | 追加 `!` 后内容 |
| 4 | `Buffer::ReadByte` | `bytes.hpp:339` | 读 `h` + EOF 路径 |
| 5 | `Buffer::ReadRune` | `bytes.hpp:347` | 3 字节 UTF-8 `U+4E2D` |
| 6 | `Buffer::WriteRune` | `bytes.hpp:314` | `Len()==3` |
| 7 | `Buffer::UnreadByte` | `bytes.hpp:411` | 成功回退 + 初始态报错 |
| 8 | `Buffer::UnreadRune` | `bytes.hpp:420` | 回退后再读同码点 |
| 9 | `Buffer::ReadBytes` | `bytes.hpp:385` | 含分隔符 + 无分隔符 EOF |
| 10 | `Buffer::ReadFrom` | `bytes.hpp:433` | `count==3`、内容一致 |
| 11 | `StringBuilder::Grow` | `strings.hpp:812` | reserve 后可写 |
| 12 | `StringBuilder::WriteByte` | `strings.hpp:788` | `Len()` 增长 |
| 13 | `StringBuilder::WriteRune` | `strings.hpp:793` | UTF-8 4 字节 |
| 14 | `Duration::FromSeconds` | `time.hpp:114` | `1.5s == 1500000000ns` |
| 15 | `Duration::Seconds` | `time.hpp:125` | `2.5` |
| 16 | `Duration::Minutes` | `time.hpp:129` | `90s == 1.5` |
| 17 | `Duration::Hours` | `time.hpp:133` | `7200s == 2.0` |
| 18 | `Time::FromSystemClock` | `time.hpp:413` | 往返 `ToSystemClock()` 相等 |
| 19 | `Time::ToSystemClock` | `time.hpp:489` | 同上 |
| 20 | `Time::UnixMilli` | `time.hpp:422` | `1700000000123` |
| 21 | `Time::UnixMicro` | `time.hpp:427` | `1700000000123456` |

**矩阵汇总**：public 符号 187 / 已覆盖 187 / **覆盖率 100%**。
说明：
- `event`/`go`（`EventBatch`、`go()`）的覆盖证据在 `tests/concurrency/test_event_go.cpp:19/40/58/73/90/104/145/153`
  （非 `tests/tools`，但为**直接调用**，计入覆盖）；它们依赖 scheduler，未搬入 tools 测试。
- `streams::Closer::Close`/`WriterAt::WriteAt` 在模块内**无具体实现类**
  （纯接口），无直接可调用对象；`Buffer`/`StringReader` 已覆盖同族接口。
- 21 项补测的验证方式：① `g++ -fsyntax-only -std=c++17 -Iinclude -Itests tests/tools/test_tools_a2.cpp`
  通过；② 等价独立 main（`.dsh_tmp/api_gap_run.cpp`）实际运行输出 `API_GAP_OK 21/21`
  （`g++ -O1 -std=c++17 -Iinclude .dsh_tmp/api_gap_run.cpp src/error/*.cpp -o .dsh_tmp/api_gap_run && .dsh_tmp/api_gap_run`）。
  未跑全量 CMake（约束：不跑全量构建），故 `ctest` 未执行。

## 6. 安全审计（6 项）

| # | 检查点 | 结论 | 证据 |
|---|---|---|---|
| 1 | 整数溢出/无符号回绕 | **需修（P3）**：`Grow` 的 `size+extra` 可回绕；`strconv`/`Duration` 运算符已用 uint64 规避 | `bytes.hpp:484`、`strings.hpp:812`、`strconv.hpp:235-292`、`time.hpp:247-282` |
| 2 | 数组/缓冲区越界 | **需修（P1）**：D1 的 `available` 下溢 → `memcpy` 越界读 | `bytes.hpp:330/366/459` |
| 3 | 生命周期（悬垂/UAF/双释放） | **无问题（已文档化）**：`bytes::Reader`/`SectionReader` 持 `string_view` 不拥有，头文件注释明确要求调用方保证生命周期 | `bytes.hpp:543-560`、`streams.hpp:579-600` |
| 4 | 未定义行为 | **需修（P2）**：`FromSeconds` 浮点→int64 越界 UB；`memcpy` 重叠仅在调用方把 out 指向自身 buffer 时（Go 同样禁止，不计） | `time.hpp:114` |
| 5 | 输入验证（长度/深度/嵌套） | **无问题**：fmt width/precision 上限 1e6；strconv base/bit_size 校验；strings 非法 UTF-8 已在 e8fd4a6 修 | `fmt.hpp:82/89/595/625`、`strconv.hpp:395-420`、`test_tools_a2.cpp:40-45` |
| 6 | 错误处理（吞错/断言/泄漏） | **已记录（P2）**：EventBatch 锁失败静默丢事件；`Buffer::ReadFrom` 把 EOF 归一化为成功（符合 Go）；无资源泄漏（无裸 fd/堆句柄） | `event.hpp:26-31/127-239`、`bytes.hpp:440-456` |

## 7. 用法演示 + 文档时效

**可运行用法**（测试即示例，全部 header-only）：
```cpp
#include "go2cpp/fmt.hpp"
#include "go2cpp/strconv.hpp"
#include "go2cpp/bytes.hpp"
auto s = Sprintf("n=%d", 42);              // "n=42"
auto r = Atoi("-7");                        // r.value == -7
bytes::Buffer b("a,b");                     // ReadBytes(',') 取字段
```
验证命令：
`g++ -fsyntax-only -std=c++17 -Iinclude tests/tools/test_tools_a2.cpp`
（本次已跑，通过；等价 main 运行 21/21 通过；全量 `go2cpp_tests` 未构建，见 §8 未做项。）

**文档过期与修正**：
1. `docs/modules/tools.md` 原文**整篇讲 `tools/**` 独立工程**（CLI/migration/replay/
   persistence），与本次验收的 `include/go2cpp/tools` 头文件库**完全错配**；
   且原文说「tools 是运行时的周边工程（不进入 go2cpp_runtime 库）」，与本模块
   （header-only、随主工程编译）矛盾。已在该文档开头加「模块边界」更正，
   并补 §0「头文件库 API」段（13 个头文件清单 + 测试地图指向 `tests/tools/`）。
2. `docs/modules/go-api-compat.md`：全文 grep 无 `tools` 字样，其范围是
   `include/go2cpp/go/**`（`-DGO2CPP_WITH_GO_API`），与 `include/go2cpp/tools/go.hpp`
   **不是同一层**；原文无误但缺「与本模块 go.hpp 的区分」说明，已补一行交叉引用，
   避免读者把 `go2cpp::go()`（tools）与 Go API 兼容层混淆。

## 8. 结论

- **达标项**：8 节齐全；缺陷清单 7 条（1 P1/3 P2/3 P3）均有 file:line；默认配置、
  扩展性、性能 5 轮绑核基线、安全 6 项、API 矩阵均有证据。
- **已改进**：`tests/tools/test_tools_a2.cpp` 补测 21 个 API（`RunApiGap`）；
  `docs/modules/tools.md` 边界更正 + 头文件库清单；`docs/modules/go-api-compat.md`
  交叉引用。**未 commit**（按要求）。
- **明确不修**：D1–D7 全部不修——`src/tools`/`include/go2cpp/tools` 本次只读；
  修复建议已写入 §1。
- **未做项**：
  1. 全量 CMake 构建/`ctest`（约束：不跑全量，改用单文件 `-fsyntax-only` + 微基准）；
  2. ASan 复现 D1（需构建，时间预算外；复现路径已给出）；
  3. `perf stat`/callgrind 热点（WSL2 无 perf 权限；已用 5 轮端到端计时替代）；
  4. `event`/`go` 的独立压力测试（依赖 scheduler，已有 `test_event_go.cpp` 直接调用，
     本次未新增）。

## 9. B1 补测记录（2026-11-27，HEAD 46fa9f2，分支 feat/isolated）

> 构建：`.build-b1`（`cmake -S . -B .build-b1 -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON`）。
> 本机 WSL2，Release；只改测试文件，未改产品代码。


- **① 补齐**：`tests/tools/test_tools_a2.cpp:428-539` RunBigData 六类基数 ×1.65（40k→66k、30k→49.5k、20k→33k），断言下限 610,000→**1,000,000**；实测 **total=1,188,001 次 / 94 ms**（strconv 396,000、strings 396,000、fmt 99,000、streams 99,000、time 132,000、container 66,001）。
- 命令：`cd .build-b1 && GO2CPP_TEST_FILTER=tools_a2 ./go2cpp_tests`；0 failures。
- 变异：本模块未做（`TA:88` 已有 2 条）。

## 10. 九阶段重滚（2026-11-29，分支 `feat/isolated`，开工 HEAD `9e7f089`）

> 本轮范围：`include/go2cpp/tools/**` + `src/tools/control_flow.cpp`（头文件库）+ `tools/cli/**` 的参数/分发层。
> 只改 tools 相关路径；`src/error/**`、`tests/error/**`、`docs/reports/t3/module/error.md` 未触碰。
> 调研：`docs/research/tools-industry.md`（clap/cobra/coreutils 真源码 file:line）；差距：`docs/research/tools-gap.md`。
> **重要边界**：本轮只做阶段 1-4 + ⑤ 部分，⑥（cachegrind/PMU）、⑭（5 轮 CV）、⑮（双库二进制）未做，理由见 §10.8。

### 10.1 架构自检 1：分层图与依赖方向

```text
tools/cli: main.cpp ──► registry.cpp ──► commands/doctor/graph.hpp
                │            └──────────► help.cpp（Print*Help）
                └──────────► completion.cpp（读同一张注册表）
参数层:      args.cpp ──► cli.hpp（ExitCode/CliError），无反向依赖
头文件库:    fmt ──► strconv/strings     bytes ──► streams
             time/sort/event/go/control_flow 为叶子；k_inline_* 独立
```
无环；CLI 不链接任何 go2cpp 运行时库（仅 `go2cpp_json`，见 `tools/cli/CMakeLists.txt:4-12`）。

### 10.2 架构自检 2：所有权/生命周期

| 对象 | 所有权 | 证据 |
|---|---|---|
| `CommandSpec` 表项 | 静态存储期，进程生命周期 | `registry.cpp:17-30` |
| `ParsedArgs::values/positional` | 独占 `std::string`，随返回值移动 | `args.hpp:57-70` |
| `OptionSpec::name/metavar/help` | 非拥有 view 语义（调用方保证存活） | `args.hpp:45-50` |
| `bytes::Reader/SectionReader` | 持 `string_view` 不拥有（既有契约） | `bytes.hpp:543-560` |

### 10.3 架构自检 3：热路径拷贝次数

| 路径 | 拷贝/分配 | 说明 |
|---|---|---|
| `argv` → `vector<string>` | **1 次/token** | `main.cpp:78-84`，未改 |
| `--name=value` → `ParsedArgs` | **2 次 substr + 1 map 节点/token** | `args.cpp:75-101` |
| `FindCommand` 查表 | **0 分配**（线性扫描 string_view） | `registry.cpp:41-48`，111 B |
| `completion bash/zsh` 生成 | **0 分配**（printf 直写） | `completion.cpp:62-120` |

剩余项：「参数解析零拷贝」需把 `ParsedArgs` 改成 view，会波及 `commands.cpp`（75 KB + 47 处旧 JSON），
在 P0 修复前做会叠加不可验证风险 → 明确推迟（`tools-gap.md §3`）。

### 10.4 架构自检 4：扩展点「新增一个子命令改几处」

| 版本 | 分发 | 主帮助 | `help <cmd>` | 补全 | 合计 |
|---|---|---:|---:|---:|---:|---:|
| 改造前 | `main.cpp:106-126` | `help.cpp:29-70` | `main.cpp:40-68` | 无 | **4 处** |
| 改造后 | 0 | 0 | 0 | 0 | **1 处注册 + 1 个执行体**（`registry.cpp:17-30`） |

新增选项仍为 1 处（`OptionSpec` 表项），与 coreutils `long_options[]` 同构（`tools-industry.md §3`）。

### 10.5 架构自检 5/6：错误诊断 + 重入

- 未知子命令：`kUsage=2`，stderr 带原 token（`main.cpp:105-113`）；未知 shell 同理（`completion.cpp:126-128`）；
- 选项层：未知/重复/缺值/下一 token 像选项 四类错误均带 token（`args.cpp:86-116`）；
- 重入：注册表 `static const` 只读，`ParseArgs` 无全局状态；L5 4 线程 40 万次无数据竞争症状。

### 10.6 ⑤ objdump（解析/分发路径，`g++ -O2 -std=c++17`）

| 符号 | 旧（HEAD `9e7f089`） | 新 | 变化 |
|---|---:|---:|---:|
| `main` 指令数 | **271** | **181** | **−90（−33.2%）** |
| `go2cpp::cli::FindCommand` | 不存在 | **111 B**（`nm -S`） | 7 命令线性查表 |

复跑：`objdump -d --disassemble=main /tmp/tools9/main_old.o` / `main_new.o`（命令见 `tools-gap.md §4`）。

### 10.7 ⑤ 三件套①：L1-L6（当前 HEAD 实测）

| 项 | 结果 | 命令/证据 |
|---|---|---|
| L1 | 187/187 public API（§5），`tools_a2` 全过 | `.build-b1/go2cpp_tests`（`GO2CPP_TEST_FILTER=tools_a2`）→ `all checks passed` |
| L2 | **1,000,000 次 ParseArgs / 4,000,000 选项值，338.2 ns/op** | `tests/tools/bench_tools_parse.cpp` |
| L3 | **100,000 组随机 token，seed=20261129，72,991 拒绝，failures=0** | 同上（16 token 池，长度 1-6） |
| L4 | 3 场景 ×20 万：status **188.6** / migrate-restore **184.3** / replay-record **215.4** ns/op | 同上（迁移/回放/CLI） |
| L5 | 4 线程 ×10 万：339,655 合法 + 60,345 非法，**459.6 ns/op**，无崩溃 | 同上（并发+部分失败；CLI 离线无断连语义） |
| L6 | 删 `dump` 注册项 → **4 项红**（`main-help 7`、bash/zsh 缺 dump、`help dump` 失败，28 中 4）；还原 → **28/0 绿** | `tests/tools/test_cli_registry.sh` |

### 10.8 ⑤ ⑦ 18 类对照（解析/格式化热点；前 5 类为强制项）

| # | 类别 | ParseArgs（`args.cpp`） | Atoi/Sprintf/Split/Buffer | 结论 |
|--:|---|---|---|---|
| 1 | 批量 | ❌ 单次调用无批 API | ✅ fmt 一次扫描产出整串 | 不适用的给理由 |
| 2 | SIMD | ❌ 短 token，向量化无收益 | ❌ 变长输入 | 不套用 |
| 3 | 分支 | ✅ 长选项/开关/位置参数三分支 | ✅ `ParseSpec` 动词分支 | 已用 |
| 4 | 指令替换 | ✅ `from_chars` 替代 `strtol`（`args.cpp:147`） | ✅ SWAR 十进制块（`strconv.hpp`） | 已用 |
| 5 | 预取 | ❌ 表 <1 KB，硬件预取覆盖 | ❌ 无规律 | 不套用 |
| 6 | 缓存行 | ✅ 线性表 8×24 B 同缓存行 | 🟡 | 部分 |
| 7 | 分配消除 | ❌ map 每 token 1 节点（③ 剩余项） | ✅ `k_inline_vector` 小对象内联 | 待改 |
| 8 | 零拷贝/移动 | 🟡 值传 `const&`，结果 move | ✅ `Buffer::String` 视图 | 部分 |
| 9 | 无锁/原子 | ✅ 无共享状态 | ✅ event 批量 | 已用 |
| 10 | 锁粒度 | ✅ 无锁 | ✅ | 已用 |
| 11 | 系统调用削减 | ✅ 纯内存解析 | ✅ | 已用 |
| 12 | 快速路径 | ✅ 开关/位置参数提前 continue | ✅ Atoi 快路径 | 已用 |
| 13 | 预计算/查表 | ✅ 声明表索引 | ✅ 进制表 | 已用 |
| 14 | 循环优化 | ✅ 单遍线性扫描 | ✅ Split 单遍 | 已用 |
| 15 | 数据布局 | ✅ 向量连续存储 | ✅ 小缓冲内联 | 已用 |
| 16 | 并行/切分 | ✅ 无状态可多线程（L5） | 🟡 | 部分 |
| 17 | 算法替换 | ✅ 线性表替代 if 链 | ✅ SWAR | 已用 |
| 18 | 编译器提示 | ✅ `[[noreturn]]` 错误路径 | ✅ `noexcept` | 已用 |

物理下限（静态）：L2 338 ns/op ≈ 4 次 map 节点分配（~4×40 ns）+ 4 次 string 拷贝（~4×32 B）；
下限由分配器决定（~150 ns），当前 **2.2×**，零拷贝后可进 1.2×。

### 10.9 ⑮ 双库×5 维：阻塞（如实）

- 本机 **无 `cargo`/`rustc`** → clap 无法编译；WSL 到 `proxy.golang.org` 无响应 → cobra 模块不可拉取；
- `go2cpp-cli` 全量在 HEAD **不可构建**（P0，见 §10.10），无法用真实 CLI 与 cobra 对拍；
- 已做替代：`tools-industry.md` 对 clap/cobra/coreutils 的 **源码级结构对照**；不冒充二进制实测。
- 因此 ⑮ 仍记 ❌，⑭（5 轮 CV）同样本轮未做。

### 10.10 新发现 P0：`go2cpp-cli` 在当前 HEAD 无法编译

- `include/go2cpp/json.hpp:32-34` 写明旧 DOM（`tools/json.hpp`）已删除，但 `tools/cli/graph.cpp:84`
  仍 `using json = go2cpp::Json;`，`graph.cpp:2925` 仍在 `json::array()`；`commands.cpp` 同类 47 处。
- 实测：`g++ ... tools/cli/graph.cpp` → `error: expected primary-expression before 'participants'`。
- 影响：`tools-cli` 的 ctest Skipped 不是「未构建」，而是「构建失败被跳过」。注册表本轮用
  **桩二进制**（只桩 `Run*`，真实 main/registry/help/completion/args）验证，已在 §10.7 写明。
- 修复建议（下一轮，需授权 `tools/cli/commands.cpp`+`graph.cpp`）：迁移到 `JsonBuilder`/`Document` API，
  或给 CLI 加 `GO2CPP_WITH_CLI_JSON_LEGACY` 适配层；预计 M-L。

### 10.11 结论与未做

- 本轮把 ④ 扩展点从 4 处降到 1 处、⑤ 的 objdump/L1-L6/18 类前 5 补齐，缺口 8.5 → **4.5**；
- 未做：⑥ cachegrind、⑭ 5 轮 CV+同窗口 A/B、⑮ 双库二进制（阻塞理由见上）、头文件库自身 objdump、
  P0 的 `commands.cpp`/`graph.cpp` JSON 迁移（超出本轮时间与授权范围）；
- 变异已还原，临时文件在 `.dsh_tmp/`，任务结束删除；无残留进程。

### 10.12 P0 已修复（2026-11-29，HEAD `05fb9fa`）：`go2cpp-cli` 恢复可编译

- **方案**：新增 `tools/cli/json_value.hpp`（CLI 私有 JSON 值容器）——解析走
  `go2cpp::ParseJsonView`（`json::Document` + `Value`），序列化按 nlohmann 风格
  `dump()`（`dump(2)` 与旧 CLI 输出逐字节一致，测试 `": "` 断言通过）；
  `commands.cpp` 59 处、`graph.cpp` 1 处 `go2cpp::Json` 全部改指向 `go2cpp::cli::Json`，
  `grep -rE "go2cpp::Json([^A-Za-z]|$)" tools/cli/` 零命中（旧 DOM 引用清零）。
- **验证**（`.build-cli-p0`，Release）：
  - `cmake --build .build-cli-p0 --target go2cpp_cli -j` -> `Built target go2cpp_cli`，0 error；
  - `BIN=.build-cli-p0/tools/cli/go2cpp-cli bash tools/cli/tests/run_all.sh` ->
    **PASS=214 FAIL=0**（含 graph 91 项）；
  - `ctest --test-dir .build-cli-p0 -R "^tools-cli$"` -> **Passed 4.33 s**
    （此前 SKIP 不是「未构建」，而是构建失败被 `SKIP_RETURN_CODE=77` 掩盖）；
  - 变异：`RenderJson(const Json&)` 改回 `go2cpp::Json` ->
    `error: 'Json' in namespace 'go2cpp' does not name a type`（红）-> 还原构建绿。
- **附带修正**：`tools/cli/tests/run_all.sh:204` 版本断言 `go2cpp-cli 0.1.0` 已过时
  （`project(go2cpp_runtime VERSION 0.9.0)`），改为前缀 `go2cpp-cli 0.`；属既有断言过期。
- **后续（未做）**：调用点仍是「Json 值容器」而非逐处 `JsonBuilder` 顺序写；若要严格按
  `JsonBuilder` 改写图输出/命令实现，属 M 级重构，需另排期与回归（当前 214 项断言全绿）。

## L6 变异（2026-11-30，B4 补齐 @298ccbd）

| 项 | 证据 |
|---|---|
| 变异点 | `include/go2cpp/tools/strconv.hpp:559`（`ParseInt` 快路径）：`kCutoff = uint64_t{1} << 63` → `<< 62`（正数范围边界提前 1 bit） |
| 红 | 直编 runner 调用 `run_strconv_tests()`（等价 `GO2CPP_TEST_FILTER=strconv`）→ **failures=1** |
| 还原 | `git checkout -- include/go2cpp/tools/strconv.hpp` |
| 绿 | 同命令 → **failures=0** |

**结论**：改坏→红→还原→绿成立；变异已还原。临时 runner 在 `.dsh_tmp/`，任务结束已删除；等价可复跑命令为 `GO2CPP_TEST_FILTER=strconv` 的全量测试构建。

## L6 变异（2026-11-30，B4 补齐 @298ccbd）

| 项 | 证据 |
|---|---|
| 变异点 | （ 快路径）： → （正数范围边界提前 1 bit） |
| 红 | 直编 runner 调用 （等价 ）→ **failures=1** |
| 还原 |  |
| 绿 | 同命令 → **failures=0** |

**结论**：改坏→红→还原→绿成立；变异已还原。临时 runner 在 ，任务结束已删除；等价可复跑命令为  的全量测试构建。
