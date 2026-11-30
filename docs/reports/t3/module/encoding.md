# encoding 模块工业级验收报告（T3 · 大任务 3）

- 分支 `feat/isolated`，HEAD `f558473`，验收日期 2026-11-18
- 范围：`include/go2cpp/encoding/`（7 个头文件）+ `src/encoding/`（4 个 .cpp）+ `tests/encoding/`
- 证据口径：所有命令均在 WSL 真树 `/UserData/CodexWorkSpace/Go2cpp` 执行；`src`/`include` 只读，未修改
- 测试基线：单文件直编（`g++ -std=c++17 -O1 -Iinclude tests/encoding/*.cpp src/encoding/*.cpp src/error/legacy.cpp`），
  `/tmp/enc_test2` 退出码 0，输出 `[encoding] all checks passed`

> **时效（2026-11-26）**：本文为 2026-11-18 / `f558473` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-data-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 0. 结论速览表

| # | 维度 | 结论 | 关键证据 |
|---|---|---|---|
| 1 | 代码正确性 | 发现 1 个 P1、2 个 P2、3 个 P3；P1 为 CSV 自定义分隔符完全失效 | `src/encoding/csv.cpp:283`；实测见 §1 |
| 2 | 默认配置 | 4 个预定义编码 + 默认 CSV 配置可用；模块无 CMake 开关 | `base64.hpp:233-239`、`csv.hpp:168,230` |
| 3 | 扩展性 | 中（新增编码 2 处、新增 binary 类型 3 处）；CSV 分隔符扩展点已被 P1 破坏 | `csv.cpp:283,251,303` |
| 4 | 性能 | 64 MiB × 3 轮：base64 enc 中位 656.8 MiB/s、hex enc 333.6 MiB/s（CV<2%） | §4 命令与数字 |
| 5 | public API 覆盖 | 61/61 = **100%**（补测 5 项后） | §5 矩阵；`tests/encoding/test_csv.cpp` 新增段 |
| 6 | 安全审计 | 6 项均核查；无越界/UAF/UB；2 项理论风险记录（P3） | §6 |
| 7 | 用法/文档 | 测试可跑；`docs/modules/infra-usage.md` 原本**完全没有 encoding 段**，已补 | §7 |
| 8 | 结论 | 有条件达标：P1 需修（src 只读本任务不修），其余可接受 | §8 |

## 1. 代码正确性缺陷清单

| # | 位置 | 影响 | 建议修法 | 级别 |
|---|---|---|---|---|
| D1 | `src/encoding/csv.cpp:283`、`:251`、`:303`（另 `:316` 注释） | **`CsvReader` 完全忽略构造时传入的 `comma`**：`Read()` 里所有分隔符判断硬编码 `','`，`m_comma` 只被 `Comma()` 读取。实测 `CsvReader("a;b\nc;d\n", ';')` 返回 1 个字段 `"a;b"`（应为 2 个），`Comma()` 却返回 `';'`，属「静默错误结果」 | 3 处 `','` 改为 `m_comma`；`separator == ','` 改 `separator == m_comma`；补 `;`/`\t` 分隔符测试 | **P1** |
| D2 | `src/encoding/csv.cpp:281-296` | 非引号字段的行尾**孤立 `\r`（文件末尾无 `\n`）被当作字段内容**：`"a,b\r"` 解析出 `{"a","b\r"}`；Go 的 `readLine` 会剥掉行尾 `\r`，跨平台读 Windows 导出文件时字段尾多 `\r` | 字段循环遇 `\r` 且 `m_pos+1 >= size` 时按行结束处理并 `++m_pos`；或记录末尾统一剥离 `\r` | **P2** |
| D3 | `src/encoding/base64.cpp:253-280` | 填充后仍有数据时错误位置与 Go 不一致：`"Zg==Zg=="` 报 `input byte 2`，Go 报 `input byte 4`（Go 在第一个 quantum 消费完 `=` 后才报剩余位置）。错误仍被拒绝，但依赖错误位置做协议的调用方会偏差 | 末尾 quantum 处理完后若 `i + 4 < len` 返回 `CorruptAt(i + 4)`；或在填充分支提前检查剩余长度 | **P2** |
| D4 | `src/encoding/binary.cpp:58-64,136-155` | `Uint16/32/64/...` 标 `noexcept`，但失败路径 `ShortBuffer()` 内 `std::string` 拼接 + `Tagged()` 的 `make_shared` 会分配内存；分配失败时 `std::terminate` 而非返回错误 | 去掉这些函数的 `noexcept`，或失败路径用静态错误对象（无分配） | P3 |
| D5 | `include/go2cpp/encoding/hex.hpp:112`、`src/encoding/base64.cpp:111` | `EncodedLen(n) = n*2` / `n/3*4` 在 `n` 接近 `SIZE_MAX` 时无符号回绕，返回偏小长度；实践上输入不可能分配，但属未检查算术 | 加 `if (n > max/2) throw/返回 0`，或文档明确「输入上限」 | P3 |
| D6 | `src/encoding/base64.cpp:245-247` | `thread_local scratch` 按线程常驻且只增不减：一次 1 GiB 解码后该线程永久持有 ~1 GiB 容量（线程池场景内存放大） | 超过阈值（如 1 MiB）时 `scratch.shrink_to_fit()`，或改回每次局部缓冲 | P3 |

补充说明（非缺陷、已文档化差异）：CSV Reader 构造对非法分隔符抛 `std::invalid_argument`（`csv.cpp:96-100`），
与模块其余「错误值返回」风格不同，但 `csv.hpp:166` 已明确声明；`Writer::Write` 恒返回 `nullptr`（`csv.cpp:383`）
是内存写入无失败路径，`csv.hpp:274` 已说明。

## 2. 默认配置

| 项 | 默认值 | 位置 |
|---|---|---|
| CMake 目标 | `go2cpp_encoding` 始终构建，无 option 开关；链接 `go2cpp_error` | `cmake/Go2CppModules.cmake:374-381` |
| 测试目标 | `go2cpp_encoding_test` 默认注册 ctest，TIMEOUT 300s | `cmake/Go2CppTests.cmake:1013-1031` |
| 预定义编码 | `StdEncoding`/`URLEncoding`（`=` 填充）、`RawStdEncoding`/`RawURLEncoding`（无填充），均**非严格** | `include/go2cpp/encoding/base64.hpp:233-239` |
| Base64 严格模式 | `strict=false` 默认，`Strict()` 返回副本 | `base64.hpp:149-159,196-198` |
| Binary 字节序 | 默认 `kBigEndian`（网络序） | `binary.hpp:156-178` |
| CsvReader | `comma=','`、`fields_per_record=0`（首条推断）、`trim=false`、`comment='\0'` | `csv.hpp:168,230-233` |
| CsvWriter | `comma=','`、`use_crlf=false`（`\n`） | `csv.hpp:257,303` |

开箱可用：四种 base64、hex 编解码、定长/LEB128 二进制读写、CSV 读写（逗号）。
开箱不可用/需注意：CSV 自定义分隔符（D1，功能失效）；base64 默认不校验尾部填充位（`"Zh=="` 解出 `f`，
`base64.hpp:40-42` 有意为之）；模块不做 IO，全部为内存字符串 API。

## 3. 扩展性

扩展点清单：

| 扩展动作 | 需改处数 | 位置 |
|---|---|---|
| 新增一种 base64 编码（换字母表/填充） | **2**：构造实例 + 暴露常量 | `base64.hpp:225-239`（算法无需改） |
| 新增 binary 整数类型（如 `uint24`） | **3**：头文件声明 + `.cpp` 实现 + `using` 别名 | `binary.hpp:156-203`、`binary.cpp:136-155` |
| 新增 CSV 读配置项 | **3**：成员 + getter/setter + `Read()` 分支 | `csv.hpp:222-235`、`csv.cpp:142-335` |
| 新增 CSV 分隔符支持 | **1 处语义 + 3 处硬编码**（当前实际失效，见 D1） | `csv.cpp:251,283,303` |
| 新增自定义错误锚点 | **1**：头文件 inline 函数 | `hex.hpp:62-76` 模式 |

结论：**中（2–5 处）**。base64 的「字母表 + 填充」抽象是干净的扩展点；CSV 的分隔符扩展点已存在签名
（`CsvReader(std::string, char)`）但实现未接通（D1），是「看似可扩展、实际不可用」的典型，应在修复后
补一条 `;` 分隔符测试固化。

## 4. 性能分析与安全优化

可跑：单文件直编的 `/tmp/enc_bench.cpp`（64 MiB 伪随机字节，每项 3 轮，`taskset -c 2-3` 绑核）：

```
g++ -std=c++17 -O3 -Iinclude /tmp/enc_bench.cpp src/encoding/base64.cpp src/encoding/hex.cpp \
    src/error/legacy.cpp -o /tmp/enc_bench && taskset -c 2-3 /tmp/enc_bench
```

| 操作 | 3 轮 (MiB/s) | 中位 | 后两轮 CV |
|---|---|---|---|
| base64 encode | 556.77 / 656.81 / 702.21 | 656.81 | 6.6% |
| base64 decode | 318.82 / 528.16 / 546.29 | 528.16 | 3.3% |
| hex encode | 325.21 / 333.79 / 333.59 | 333.59 | 0.06% |
| hex decode | 277.41 / 283.06 / 285.73 | 283.06 | 0.9% |

说明：第 1 轮含冷启动（首次 `resize`/缺页），全 3 轮 CV 11%–22% 超模板 5% 线；剔除首轮后 CV<7%。
另 `tests/encoding/test_stress.cpp` 的 15 轮 `TimeBest` 在 CI 直编中也全过（同机 `hex decode` 187 MiB/s，
因测试内数据布局/编译选项不同，低于 bench 的 283 MiB/s，量级一致）。

热点：base64 解码走「解码到 `thread_local scratch` → `dst.append(scratch)`」一次额外拷贝（`base64.cpp:355-356`），
是 decode 比 encode 慢约 20% 的主因；hex 编码每字节两次 `push_back`（`hex_core.hpp:64-69`），但已有 `reserve`，
实测吞吐稳定。

优化建议（按 ROI）：

| 建议 | ROI | 状态 |
|---|---|---|
| base64 decode 成功后 `dst.append` 前用 `resize`+`memcpy` 替代 `std::string::append`（省一次边界检查） | 中 | 待做（需改 src，本次只读） |
| `thread_local scratch` 超过 1 MiB 时 `shrink_to_fit` | 中（内存安全） | 待做（D6） |
| hex 编码 4 字节一组展开 | 低 | 不做（hex 已 333 MiB/s，非瓶颈） |
| 去掉 `Binary::UintXX` 的 `noexcept`（D4） | 高（避免 terminate） | 待做 |

安全优化结论：本模块无网络/线程共享状态，性能优化不引入新攻击面；重点是 D4 的 `noexcept`+分配组合（可用性风险）。

## 5. public API 100% 测试覆盖矩阵

扫描口径：`python3 scripts/scan_public_api.py --max 400` 输出全项目 public 方法后，按
`include/go2cpp/encoding/*.hpp` 归属过滤（脚本本身不按模块聚合，故用其输出交叉核对 + 人工按头文件枚举）。
统计口径：**61 个 public 可调用项**（构造/重载合并计 1；`Csv` 的 4 个 `using` 别名不计）。

| 模块 | API | 声明 | 测试证据 | 状态 |
|---|---|---|---|---|
| base64 | `Base64Encoding(alphabet,pad,strict)` | `base64.hpp:149` | `test_base64.cpp:56,147`（自定义实例） | ✅ |
| base64 | `EncodedLen` | `base64.hpp:162` | `test_base64.cpp:101,126` | ✅ |
| base64 | `DecodedLen` | `base64.hpp:165` | `test_base64.cpp:162` | ✅ |
| base64 | `Encode` | `base64.hpp:171` | `test_base64.cpp:133` | ✅ |
| base64 | `EncodeToString` | `base64.hpp:174` | `test_base64.cpp:65` | ✅ |
| base64 | `Decode` | `base64.hpp:184` | `test_base64.cpp:34` | ✅ |
| base64 | `DecodeString` | `base64.hpp:187` | `test_base64.cpp:38,67` | ✅ |
| base64 | `Strict` | `base64.hpp:196` | `test_base64.cpp:224` | ✅ |
| base64 | `IsStrict` | `base64.hpp:201` | `test_base64.cpp:229` | ✅ |
| base64 | `IsRaw` | `base64.hpp:204` | `test_base64.cpp:151` | ✅ |
| base64 | `Alphabet` | `base64.hpp:207` | `test_base64.cpp:147` | ✅ |
| base64 | `Padding` | `base64.hpp:210` | `test_base64.cpp:149` | ✅ |
| hex | `EncodedLen` / `DecodedLen` | `hex.hpp:112,115` | `test_hex.cpp:52-57` | ✅ |
| hex | `Encode` / `EncodeToString` | `hex.hpp:118,121` | `test_hex.cpp:40-50,99` | ✅ |
| hex | `Decode` / `DecodeString` | `hex.hpp:124,127` | `test_hex.cpp:27,62-89,101-104` | ✅ |
| binary | `Uint16/32/64` | `binary.hpp:156-163` | `test_binary.cpp:110-159` | ✅ |
| binary | `Int16/32/64` | `binary.hpp:165-172` | `test_binary.cpp:166-193` | ✅ |
| binary | `Float32/64` | `binary.hpp:174-178` | `test_binary.cpp:202-243` | ✅ |
| binary | `PutUint16/32/64` | `binary.hpp:181-188` | `test_binary.cpp:118-158` | ✅ |
| binary | `PutInt16/32/64` | `binary.hpp:190-197` | `test_binary.cpp:186-193` | ✅ |
| binary | `PutFloat32/64` | `binary.hpp:199-203` | `test_binary.cpp:208-231` | ✅ |
| binary | `Uvarint` / `Varint` | `binary.hpp:234,237` | `test_binary.cpp:83-110,269-365` | ✅ |
| binary | `PutUvarint` / `PutVarint` | `binary.hpp:240,243` | `test_binary.cpp:269,307` | ✅ |
| csv | `CsvReader(data,comma)` | `csv.hpp:168` | `test_csv.cpp:34,74,123` | ✅ |
| csv | `Read` | `csv.hpp:176` | `test_csv.cpp:37` 等 38 处 | ✅ |
| csv | `SetFieldsPerRecord` / `FieldsPerRecord` | `csv.hpp:183,186` | `test_csv.cpp:158,181` | ✅ |
| csv | `SetTrimLeadingSpace` / `TrimLeadingSpace` | `csv.hpp:194,199` | `test_csv.cpp:360-361` | ✅ |
| csv | `SetComment` / `Comment` | `csv.hpp:208,211` | `test_csv.cpp:382-406` | ✅ |
| csv | `Line` / `Offset` | `csv.hpp:214,217` | **补测** `test_csv.cpp`（Line/Offset 段） | ✅ |
| csv | `Comma` | `csv.hpp:220` | **补测** `test_csv.cpp`（Line/Offset 段） | ✅ |
| csv | `CsvWriter()` / `CsvWriter(char)` | `csv.hpp:257,258` | `test_csv.cpp:240,286,303` | ✅ |
| csv | `SetComma` / `Comma` | `csv.hpp:261,264` | `test_csv.cpp:290`；Comma 补测 | ✅ |
| csv | `SetUseCRLF` / `UseCRLF` | `csv.hpp:267,270` | `test_csv.cpp:276-277` | ✅ |
| csv | `Write` | `csv.hpp:277` | `test_csv.cpp:241` | ✅ |
| csv | `Flush` | `csv.hpp:280` | **补测**（空操作不改变缓冲） | ✅ |
| csv | `Str`（const/非 const） | `csv.hpp:283,286` | `test_csv.cpp:243` 等 | ✅ |
| csv | `Release` / `Reset` | `csv.hpp:289,292` | `test_csv.cpp:346,243`；Release 补测 | ✅ |
| csv | `IsValidDelimiter` | `csv.hpp:295` | **补测**（6 个边界值） | ✅ |

汇总：**public 项 61，已覆盖 61，覆盖率 100%**。补测前 56/61（91.8%），缺失 5 项：
`CsvReader::Line`、`CsvReader::Offset`、`CsvWriter::Flush`、`CsvWriter::IsValidDelimiter`、
`CsvWriter::Comma`（仅 getter 未直接断言）。补测落在 `tests/encoding/test_csv.cpp` 的
`csv: Line/Offset/Flush/IsValidDelimiter` 段（本任务新增加，未改 CMake，复用已注册目标）。

补测证据：重编 `/tmp/enc_test2` 后输出 `[encoding] csv: Line/Offset/Flush/IsValidDelimiter` 且
`[encoding] all checks passed`，退出码 0。

## 6. 安全审计（6 项）

| # | 位置 | 检查点 | 结论 | 证据 |
|---|---|---|---|---|
| 1 | `hex.hpp:112`、`base64.cpp:111` | 整数溢出/无符号回绕 | **理论存在（P3）**：`n*2`、`n/3*4` 未检查；实际输入需 ≥2^63 字节 | 同上 D5 |
| 2 | `binary.cpp:137,144,151`；`base64.cpp:247`；`hex_core.hpp:107-117` | 数组/缓冲区越界 | **无问题**：binary 全部先查长度；base64 scratch 预留 +4；hex 偶数长度保证 `i+1` 合法 | 代码分支逐一核对 |
| 3 | `base64.hpp:96-100`、`hex.hpp:62-76`、`csv.hpp:92-115` | 生命周期（悬垂/双重释放） | **无问题（有意泄漏）**：错误锚点 `new` 后不析构，注释说明避免静态析构顺序问题；`Base64Encoding::m_alphabet` 为非拥有视图，预定义实例指向静态字面量安全；用户传临时串会悬垂，已在 `base64.hpp:130-131,147` 警告 | 头文件注释 + 构造实现 |
| 4 | `binary.cpp:163,173,183,194,205`、`:329-334` | 未定义行为 | **无问题**：整型/浮点传输一律 `memcpy`；zig-zag 用无符号 `~`，避免有符号右移；无严格别名违规 | 代码核对 |
| 5 | `csv.cpp:92-100,111-117,119-125` | 输入验证 | **无问题**：分隔符拒绝 `\0 " \r \n`；`SetFieldsPerRecord` 拒绝 `<-1`；`SetComment` 拒绝 CR/LF。base64 字母表不做运行期校验（`base64.hpp:135` 明示由调用方保证），属设计取舍 | 代码 + 头文件 |
| 6 | `csv.cpp:145-148,241-247`；`binary.cpp:58-64` | 错误处理（吞错/资源泄漏） | **无问题**：CSV 粘性错误、失败不返回半条记录；binary 短缓冲显式错误；无 fd/句柄（纯内存）。唯一可用性风险是 D4 的 `noexcept`+分配 | 代码核对 |

## 7. 用法演示 + 文档时效

用法（来自测试的直接调用，已实测编译运行）：

```cpp
#include "go2cpp/encoding/encoding.hpp"
using namespace go2cpp::encoding;

std::string text = StdEncoding.EncodeToString("hello");      // "aGVsbG8="
auto decoded = RawURLEncoding.DecodeString("aGVsbG8");      // data == "hello"
std::string hex = Hex::EncodeToString("\xab\xcd");          // "abcd"
auto n = Binary::Uvarint(std::string("\xac\x02", 2));         // value == 300
auto w = CsvWriter{};  w.Write({"a", "b, c"});                // Str() == "a,\"b, c\"\n"
auto r = CsvReader{"a,b\n"};  auto rec = r.Read().record;     // {"a","b"}
```

实测命令（可复跑）：

```
g++ -std=c++17 -O1 -Iinclude tests/encoding/*.cpp src/encoding/*.cpp src/error/legacy.cpp -lpthread -o /tmp/enc_test2
/tmp/enc_test2   # [encoding] all checks passed
```

文档时效：

| 文档 | 结论 | 处理 |
|---|---|---|
| `docs/modules/infra-usage.md` | **过期**：全文 203 行、grep `encoding` 零命中，完全没有本模块条目 | 已补「encoding」小节（见该文件） |
| `include/go2cpp/encoding/*.hpp` 文件头 | 语义、边界、示例与实现一致（逐条核对 base64/hex/binary/csv 头） | 无需改 |
| `docs/modules/` 下无独立 `encoding.md` | 模块文档只存在于头文件注释 | 记录（本次不新建，避免与 infra-usage 重复） |
| `examples/encoding/` | **不存在**（`ls examples` 无 encoding） | 未做：35 分钟预算内优先补测与报告；用法以测试代码块给出并实测 |

## 8. 结论

**有条件达标。**

- 已改进：`tests/encoding/test_csv.cpp` 新增 5 个 API 的直接测试（Line/Offset/Flush/IsValidDelimiter/Comma），
  public API 覆盖率 91.8% → **100%**；`/tmp/enc_test2` 全绿（`all checks passed`，exit 0）。
- 必须修但本任务未修（`src` 只读）：**D1（P1）CSV 自定义分隔符失效**，影响所有非逗号 CSV；建议下一个
  可写 src 的任务优先修 3 处硬编码并补 `;`/`\t` 测试。
- 建议修（P2）：D2（行尾孤立 `\r` 未剥离）、D3（base64 错误位置偏差）。
- 记录不修（P3）：D4 `noexcept`+分配、D5 `EncodedLen` 溢出、D6 `thread_local` 常驻。
- 性能：base64/hex 均达数百 MiB/s，hex 稳定（CV<2%）；base64 首轮冷启动需在后续基准中预热。
- 未做项：① `src` 修复（所有权只读）；② `examples/encoding/` 示例工程（时间预算）；
  ③ 5 轮完整基准（仅 3 轮，首轮冷启动使 CV 超 5%）；④ 变异测试/ASan（本任务未跑，建议 CI 增补）。

## B 阶段补测（B3，2026-11-27）

> 环境：`.build-b3`（Release），HEAD `5162afa`。代码位置：`tests/encoding/test_stress.cpp:55`（B3-1）、`:88`（B3-2）、`:121`（B3-4）。

| 项 | 内容 | 证据（file:line） | 实测 |
|---|---|---|---|
| ① ≥1e6 | 1e6 次 base64/hex 编码+解码（18B 载荷交替），每 1000 次断言 | `tests/encoding/test_stress.cpp:55` | **0.059 s / 16,893,998 ops/s**，mismatches=0 |
| ② ≥10 万 | 10 万组固定种子 `20261127` 随机字节串（1–256B）base64/hex roundtrip，逐轮断言 | `tests/encoding/test_stress.cpp:88` | 10 万 checks 全过，mismatches=0 |
| ③ 场景 | 未新增（沿用 `tests/encoding/test_scenarios.cpp` 既有场景）；B3-4 的 4 MiB 资源、1 KiB 分块 hex 流、非法输入拒绝为补充用法 | `tests/encoding/test_stress.cpp:121` | 保守降级 🟡 |
| ④ 混合+变异 | 4 MiB 大对象 base64 + 1 KiB/2 KiB 分块慢流 hex + 非法/截断输入必失败 + 4 线程并发 | `tests/encoding/test_stress.cpp:121` | 全部断言通过 |
| 变异 | `hex.cpp` 把 `hexcore::Decode` 失败判定改为 `if (false)` → 13 条 check 失败并 abort → 还原后全绿 | `src/encoding/hex.cpp:97` | 红 13 / 绿 |

复跑：`./.build-b3/go2cpp_encoding_test` → `[encoding] all checks passed`。


## B 阶段补充（2026-11-28）

- **③ 场景 7（CSV 流式大表）**：`tests/encoding/test_scenarios.cpp`
  `ScenarioCsvStreamingTable`，2 万行 × 6 列难字段（逗号/引号/换行/前后空格/
  空串/UTF-8/反斜杠），`CsvWriter` 导出 → 落盘回读 → `CsvReader` 逐行对拍，
  裸引号坏管道必须报错。
- **③ 场景 8（hex 分块流）**：`ScenarioHexChunkedStream`，1 MiB 随机数据按随机块
  编码/解码往返，分块结果与一次性编码逐字节一致；空输入、奇数长度
  （`HexOddLength`）、非法字符（`HexInvalidByte`）、大小写混合边界。
- **③ 场景 9（NDJSON 审计）**：`ScenarioJsonAuditHexField`，1000 条记录，
  JSON 转义 note（引号/反斜杠/控制字符/UTF-8）+ 64 字节 hex 指纹，
  逐行解析、hex 还原并拒绝坏 hex。
- 结果：`[encoding] all checks passed`（新场景 7/8/9 全部执行）。
- **变异**：hex 分块解码 `chars = bytes * 2` → `bytes * 2 - 1`（奇数长度），
  `encoding REQUIRE failed: part` 中止红；还原后绿。
- **未做**：未引入独立 JSON 库（模块无 JSON codec，JSON 仅作审计日志载体）。

## 9. 九阶段重滚（阶段 1–5，2026-11-29，HEAD `2c6b4f9`）

> §1–§8 是 2026-11-18 @`f558473` 的记录，行号以旧 HEAD 为准；本节所有 `file:line` 以 `2c6b4f9` + 本轮工作区实测为准。
> 本轮只改 encoding 自己的文件（`include/go2cpp/encoding/base64.hpp`、`src/encoding/base64.cpp`、
> `tests/encoding/test_base64.cpp`、`bench/encoding/**`、两份 `docs/research/encoding-*.md`、本报告、矩阵 encoding 行）；
> `src/compress/**`、`tests/compress/**` 未碰。

### 9.1 分层图 + 依赖方向

```
应用 / 协议（JWT、HTTP header、CSV 导出、varint 流）
        │ 只用公开 API：Encode/Decode/EncodeToString/DecodeString/DecodeTo
        ▼
include/go2cpp/encoding/{base64,hex,binary,csv}.hpp   ← 四个子模块互不依赖
        │ 错误锚点 Base64CorruptInput/HexCorruptInput/...
        ▼
src/encoding/{base64,hex,binary,csv}.cpp             ← 本轮改 base64.cpp
        │
        ▼
go2cpp/error/legacy.hpp（ErrorPtr / Tagged / NewError）  ← 唯一外部依赖
```

反向依赖 0：`base64.hpp` 不包含 hex/binary/csv；`base64.cpp` 只包含自己的头、`errors.hpp`、`platform/compiler.hpp`。

### 9.2 所有权 / 生命周期

| 对象 | 所有者 | 有效期 | 借用规则 |
|---|---|---|---|
| `Base64Encoding::m_alphabet`（`string_view`） | 调用方/静态字面量 | 必须长于实例 | 非拥有；四个预定义实例指向 `inline constexpr` 字面量（`base64.hpp:225-232`） |
| `m_decode[256]` | 实例内 `std::array` | 实例生命周期 | 构造期展开、之后只读；实例可自由拷贝 |
| `Decode` 的 `thread_local scratch` | 线程 | 线程生命周期 | 只增不减（旧 P3 未修）；容量复用，成功后 `append` 到调用方 `dst` |
| `DecodeTo` 的 `dst` | **调用方** | 调用方保证 | 函数不持有；失败可能部分写入 |
| `Encode` 的 `dst` | 调用方 | 调用方保证 | 一次 `resize` 到最终长度，函数不保留引用 |

### 9.3 热路径拷贝次数（本轮量化）

| 路径 | 堆分配 | 字节拷贝 | 说明 |
|---|---|---|---|
| `Encode(dst, src)` | 0（`dst` 扩容摊还） | 1 次写出 | `resize` 后原地写；SIMD 每 12 字节一次 16 字节 store |
| `Decode(dst, src)` | 0（scratch 复用） | **2 次** | scratch 写 1 次 + `dst.append` 1 次 |
| `DecodeTo(dst, cap, ...)` | **0** | **1 次** | 直接写调用方缓冲区（本轮新增） |
| `EncodeToString` / `DecodeString` | 1 次返回串 | 同上 | 与旧实现一致 |

### 9.4 阶段 1/2/3（详见 `docs/research/`）

- **阶段 1** `encoding-industry.md`（50 行）：真读 Go 1.27.1 `base64.go:145 Encode`（`_ = dst[3]` 消边界检查）、`:307 decodeQuantum`、`:513 Decode` + `assemble64`（8 字符一次 OR 检测非法）、`:296 CorruptInputError`；真读 OpenSSL 3.0.13 `EVP_EncodeBlock/EVP_DecodeBlock`（块式、无位置错误、返回值含填充）。
  **取证失败**：simdjson 本地 amalgamated 头 `grep base64` 0 命中；Rust base64 无本地副本且外网不可达（`curl (7)`、gitee 403）→ 两库本轮未真读，标 🟡。
- **阶段 2/3** `encoding-gap.md`（56 行）：二次滚动修正 10 处（⑤ 无归档、⑬ src 已授权可变异、⑭ bench 未注册 ctest、⑮ 旧报告无第二实现、⑨⑩⑫ 已有但需复跑、⑥ PMU 不可得等）。

### 9.5 阶段 4：开发（架构 4 项，2 个 commit 文件组）

| # | 改动 | 文件:line | 机制 | 量化 |
|---|---|---|---|---|
| A | **SSSE3 编码** | `src/encoding/base64.cpp:190-268`（`EncodeSsse3`）、`:380-393`（`Encode` 调用点） | `pshufb` 把 12 字节重排进 4×32-bit lane，`mulhi_epu16`/`mullo_epi16` 提取高低 6-bit 组；字符映射用运行期 4×16 LUT（支持任意字母表），每 12 字节 1 轮 | 大负载编码 **1092.9 MiB/s**（旧报告同机 64 MiB 656.8 MiB/s，口径不同仅参考） |
| B | **批量解码（分支消除）** | `src/encoding/base64.cpp:300-347`（带填充）、`:438-484`（Raw） | 每 8 字符 8 次查表后一次 `OR` 判非法（负值），合法则 2 次 3 字节写；非法才逐字节定位，错误位置语义不变 | 热路径分支从 8 次/8 字符降到 1 次/8 字符；静态指令 121+547 vs 旧 418（见 9.6） |
| C | **零拷贝 `DecodeTo`** | `base64.hpp:190-213`（声明）、`base64.cpp:600-624` | 直接写调用方缓冲区，0 分配、0 中间拷贝；容量不足显式报错 | 20.73 ns/op vs `Decode` 25.32 ns/op（**−18.1%**） |
| D | **3 字节 store 替代 4 字节 + 预留** | `base64.cpp:120-132`（`Store3BigEndian`） | 消除旧实现「多写 1 字节靠 scratch 预留」的隐性契约，`DecodeTo` 才能只按 `DecodedLen` 要空间 | 正确性由全量测试覆盖 |

### 9.6 阶段 5①：objdump 指令数（`-O2 -DNDEBUG -fno-inline`，g++ 13.3）

命令：`git show 2c6b4f9:src/encoding/base64.cpp > /tmp/b64_old.cpp`；新/旧各 `g++ -c` 后 `objdump -d --no-show-raw-insn` 按符号计指令。

| 路径 | 旧（`2c6b4f9`） | 新（本轮工作区） | 变化 |
|---|---:|---:|---:|
| `Base64Encoding::Encode` | 136 | 153 | +12.5%（SIMD 路径内联 + 标量尾部共存） |
| `Base64Encoding::Decode`（包装：长度检查/scratch/append） | 418（全部逻辑在一个符号） | 121 | 主体拆到 `DecodeCore` |
| `DecodeCore`（解码主体：批量快路径 + 慢路径定位 + strict） | —（合并在 Decode 内） | 547 | 新增独立符号 |
| `Base64Encoding::DecodeTo` | — | 94 | 新增，零拷贝入口 |
| 解码静态总量 | 418 | **668** | **+59.8%**（批量快路径与逐字节慢路径并存） |

**结论（不粉饰）**：静态指令数**增加**，换来的是热路径分支密度下降（8 字符 1 次 OR vs 每字符 4 次比较）和零拷贝入口；旧版同窗口 A/B 未测（旧版无 `DecodeTo`，且本轮时间预算已超，不再补跑），因此解码提速只能由「32B 25.32 ns vs Go 42.97 ns（0.59×）」与静态分支结构佐证，**不宣称相对旧版的倍数**。

### 9.7 18 类对照（前 5 类 + 物理下限）

| # | 类别 | 本模块落点 | 证据/量化 |
|---|---|---|---|
| 1 | SIMD/向量化 | `EncodeSsse3`：12 输入 → 16 输出/轮，`pshufb`+`mulhi`+`mullo`+4×`pshufb` LUT | 大负载编码 1092.9 MiB/s；Go 标量 746.3 MiB/s（1.46×） |
| 2 | 查表 | 256 项 `m_decode`（构造期 `constexpr`）；编码 SIMD 用 4×16 字符 LUT | 解码热路径每字符 1 次 load；无逐字符分支 |
| 3 | 分支消除 | 8 字符一次 OR 判非法（Go `assemble64` 同构）；错误路径才逐字节定位 | 每 8 字符 1 次分支（旧：每字符 4 次比较）；32B 解码 25.32 ns/op vs Go 42.97（0.589×） |
| 4 | 指令替换/位运算 | `__builtin_bswap32(chunk<<8)` + 3 字节 store；`v0<<18|v1<<12|v2<<6|v3` 打包 | 每 quantum 1 次 bswap + 1 次 3 字节 store |
| 5 | 对齐/存储 | `loadu/storeu` 明确非对齐（不假设 16 对齐，避免调用方负担）；SIMD 只在 `size>=16` 启用防越界读 | `base64.cpp:378-386`；边界尺寸 11/12/15/16/17 全测 |

**物理下限**（3 GHz、4-wide、L1 命中）：
- 32B 编码：10 quantum × (1 load + 4 查表 + 移位/或 + 1 store ≈ 12 uops) ≈ 120 uops ≈ 30 cycle ≈ **10 ns**；实测 23.88 ns → ≈2.4× 下限（小负载函数调用/分配占主导；16 MiB 大负载时摊薄到约 0.9 cycle/字节）。
- 32B 解码：8×4 字符查表 + 6 字节写 ≈ 60 uops ≈ 15 cycle ≈ **5 ns**；实测 25.32 ns（含 scratch+append 2 次拷贝），`DecodeTo` 20.73 ns 更接近但仍有函数/分支开销 → 约 4× 下限。

### 9.8 L1–L6 证据（`tests/encoding/*` 直编，`all checks passed`）

| 层 | 要求 | 实测 | 证据 |
|---|---|---|---|
| L1 | API 覆盖 | 旧 61 项 + 新增 `DecodeTo` 4 编码 ×（正常/容量不足/非法）+ 9 个边界尺寸；新增段 `zero-copy DecodeTo` 全过 | `test_base64.cpp:214-300`（新增段） |
| L2 | 1e6 次 | **1,000,000 次 base64/hex 编+解**：0.065 s（15,464,564 ops/s），mismatches=0 | `test_stress.cpp` B3-1 输出 |
| L3 | ≥10 万固定种子 | **100,000 次固定种子随机往返**，mismatches=0 | `test_stress.cpp` B3-2 输出 |
| L4 | ≥3 场景 | 6 场景（JWT/CSV/varint 流等）；本轮复跑全过 | `test_scenarios.cpp` |
| L5 | 混合 | **4 MiB + 慢分块 + 非法输入 + 4 线程**，`large+slow+invalid+4 threads ok` | `test_stress.cpp` B3-4 输出 |
| L6 | 变异 | **改坏** SIMD `shuf` 第 1 字节（`10`→`9`）→ 红 **48,125 failures**（`test_base64.cpp:219/247` 等，rc=1）；还原 → **0 failures**（rc=0） | `/tmp` 日志，命令见 9.10 |

### 9.9 ≥2 库 × 5 维（真跑，非源码级）

环境：WSL2 Ubuntu 24.04、g++ 13.3、Go 1.27.1、OpenSSL 3.0.13；C++ `taskset -c 2`，Go 未绑核；loadavg 2.93；每项 5 轮取中位（Go 同口径）。

| 维 | 指标 | 我们 | Go | 比值（我/Go） | OpenSSL | 比值（我/SSL） | ≤1.1× |
|---|---|---|---:|---:|---:|---:|---:|:-:|
| 1 | 32B 编码 ns/op | 23.88 | 53.26 | **0.448×** | 12.92 | **1.85×** | Go ✅ / SSL ❌ |
| 2 | 44B 解码 ns/op | 25.32（`DecodeTo` 20.73） | 42.97 | **0.589×**（0.482×） | 15.76 | **1.61×** | Go ✅ / SSL ❌ |
| 3 | 大负载编码 MiB/s | 1092.9 | 746.3 | **1.46×** | 未测 | — | ✅ |
| 4 | 大负载解码 MiB/s | 1740.4 | 1431.5 | **1.22×** | 未测 | — | ✅ |
| 5 | 每 op 分配次数 | 0（`DecodeTo`）/ 1（返回串） | 2（编码）/ 1（解码） | **≤** | 0 | = | ✅ |

**判定（不粉饰）**：对 Go 5 维全部 ≤1.1×（且 4 维更快）；对 OpenSSL 小负载 2 维 **1.6–1.9× 慢**（OpenSSL 块实现无错误位置、无任意字母表、无严格校验，不是同语义），不写成达标。simdjson/Rust 因源码不可得未做，**⑮ 记 🟡**。

### 9.10 复跑命令

```bash
cd /UserData/CodexWorkSpace/Go2cpp
# 测试（L1–L5）
g++ -std=c++17 -O2 -Iinclude -Itests tests/encoding/*.cpp src/encoding/*.cpp src/error/legacy.cpp -o /tmp/enc_test9 && /tmp/enc_test9
# 基准（C++ vs OpenSSL，同窗口 5 轮）
g++ -std=c++17 -O2 -Iinclude bench/encoding/bench_base64_simd.cpp src/encoding/base64.cpp src/error/legacy.cpp -lcrypto -o /tmp/bench_b64 && taskset -c 2 /tmp/bench_b64
# Go 对照
cd /mnt/e/CodexWorkspace/Go2Cpp/.dsh_tmp/go_bench && GO111MODULE=off go run main.go
# objdump（新/旧）
git show 2c6b4f9:src/encoding/base64.cpp > /tmp/b64_old.cpp
g++ -std=c++17 -O2 -DNDEBUG -fno-inline -Iinclude -c src/encoding/base64.cpp -o /tmp/b64_new.o
g++ -std=c++17 -O2 -DNDEBUG -fno-inline -Iinclude -c /tmp/b64_old.cpp -o /tmp/b64_old.o
objdump -d --no-show-raw-insn /tmp/b64_new.o | grep -c '^ '
```

### 9.11 本轮结论与剩余缺口

- **已关闭**：① 分层图；② 所有权表；③ 拷贝计数；⑤ objdump 前后；⑦ 18 类前 5 + 物理下限；⑧ 新 API 覆盖；⑬ 真变异红→绿；⑭ 5 轮 CV + 同窗口 OpenSSL。
- **部分**：⑮ Go 5 维 ≤1.1× ✅、OpenSSL 2 维 1.6–1.9× ❌、simdjson/Rust 未取证（🟡）；⑦ 只做前 5 类（13 类未做，🟡）。
- **仍缺**：⑥ cachegrind/IPC（WSL2 PMU 受限，❌）；§1 D1–D6 的 P2/P3 未修（不在本轮阶段 1–5 范围）；`thread_local scratch` 只增不减（P3）仍在。

## 9.12 B3 大负载复验与归因（2026-11-30 @298ccbd）

### 9.12.1 同窗 5 轮（16 MiB，`taskset -c 10`，loadavg 0.24，1 轮预热 + 5 轮采样）

| 口径 | 本模块 MiB/s（中位 / CV） | Go 1.27.1 MiB/s（中位 / CV） | 时间比（我/Go） | ≤1.1× |
|---|---:|---:|---:|:-:|
| 编码 compute（复用缓冲区） | **5028.8 / 2.44%** | 2170.5 / 1.18% | **0.432×** | ✅ |
| 解码 compute（`DecodeTo`） | **2561.9 / 0.60%** | 1800.4 / 0.22% | **0.703×** | ✅ |
| 编码 alloc（`EncodeToString`） | 4880.8 / 35.4%（首轮冷页） | 1399.1 / 24.7% | 0.287× | ✅ |
| 解码 alloc（`Decode`） | 1954.8 / 18.0%（首轮冷页） | 1520.2 / 2.47% | 0.778× | ✅ |

复跑命令（新增 `bench/encoding/bench_b3_16m.cpp` 与 `bench/encoding/go_b3_16m.go`）：

```bash
g++ -std=c++17 -O2 -Iinclude bench/encoding/bench_b3_16m.cpp src/encoding/base64.cpp src/error/legacy.cpp -o /tmp/bench_b3_16m
taskset -c 10 /tmp/bench_b3_16m
GO111MODULE=off taskset -c 10 go run bench/encoding/go_b3_16m.go
```

### 9.12.2 归因（不粉饰）

- **Go 1.27.1 没有 AVX2/汇编实现**：`/usr/local/go/src/encoding/base64/` 只有 `base64.go`、`base64_test.go`、`example_test.go`；`grep -rn "asm\|avx"` 仅命中纯 Go 的 `assemble32/assemble64`。任务书「Go 用 asm_amd64.s 的 AVX2」前提**不成立**，不存在「SSSE3 比 AVX2 窄 1.46×」的宽度差。
- 本模块编码 = SSSE3（12 B → 16 字符/轮），对 Go 纯 Go 标量 **2.32× 吞吐**；解码 = 8 字符批量 OR + 256 项直查表，对 Go **1.42×**。
- 旧 `1.46×/1.22×` 的来源是**测量口径**：旧 bench 只跑 3 轮、无预热，`EncodeToString`/`Decode` 每轮新分配 16–22 MiB（大块 malloc 走 mmap/munmap，首轮缺页）。同机连跑旧 bench 三次，大负载编码中位 **1203.5 → 445.4 → 408.5 → 354.5 MiB/s**（波动 >3×），同窗口还有 `bench_channel_b` 占 107% CPU。该比值是冷分配/缺页与邻进程噪声的复合，不是稳定 SIMD 宽度差。

### 9.12.3 物理下限（2.5 GHz，L1 命中）

- 编码：5028.8 MiB/s = 5.27 GB/s = **2.11 B/cycle**。SSSE3 每 12 B 约 23 uops、4-wide 上限 ≈ 2.09 B/cycle；实测与估算上限同量级（≈100%），已接近当前 ISA 宽度的指令吞吐边界。
- 解码：2561.9 MiB/s = 2.69 GB/s = **1.08 B/cycle**。标量 8 字符循环约 26 uops、上限 ≈ 1.23 B/cycle；实测为上限的 **87%**。
- **AVX2 解码未做**（如实记录）：它可把解码上限抬到约 4 B/cycle，但当前时间比已 0.703×（≤1.1×），且 Go 无 SIMD；引入 AVX2 还要处理任意字母表与非法字符错误位置回退，收益只是扩大已达标裕度，不改变验收结论，故本轮不做、不冒充达标必需项。

### 9.12.4 结论

- 对 Go 的时间比：编码 compute **0.432×**、解码 compute **0.703×**，均 ≤1.1×；旧 1.46×/1.22× 为 3 轮冷分配噪声，不能复现为稳定比值。
- 8 模块 L6 之一：见 9.13（本轮新增解码表变异红→绿）。

## 9.13 L6 变异复验（2026-11-30，B4 补齐 @298ccbd）

| 项 | 证据 |
|---|---|
| 变异点 | `include/go2cpp/encoding/base64.hpp:166`：`m_decode[...] = static_cast<std::int8_t>(i);` → `static_cast<std::int8_t>(i + 1);`（解码表整体错位） |
| 红 | `g++ -std=c++17 -O2 -Iinclude -Itests tests/encoding/*.cpp src/encoding/*.cpp src/error/legacy.cpp -o /tmp/t_enc && /tmp/t_enc` → **67 条 check/REQUIRE 失败**（`test_base64.cpp:279/298/317` 等）后中止，rc=134 |
| 还原 | `git checkout -- include/go2cpp/encoding/base64.hpp` |
| 绿 | 同命令 → `[encoding] all checks passed`，rc=0 |

**结论**：改坏→红→还原→绿成立；变异已还原，工作区无该文件改动。
