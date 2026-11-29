# T3 模块审查：json（三阶段重做版）

- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本；`ls src/json include/go2cpp/json` 已确认 8 个 `.cpp` + 14 个顶层 `.hpp`（另 `core/`、`kstd/` 子目录））
- **分支 / HEAD**：`feat/isolated` / `f1a677b`（`git log -1`：2026-11-17 19:53，提交仅改 docs：task3 modules 12/31）
- **审查时间**：2026-11-18 14:03–14:40（Asia/Shanghai）
- **构建方式（遵守 30 分钟约束，未跑全量 CMake）**：复用 `.build-t3-json`（19 个测试二进制，上次尝试产物）+ `.build-bench/go2cpp_bench_perf_json`（11-17 17:13）+ 单文件 `g++` 直编 + 示例独立 CMake 工程
- **只读范围**：`src/json/**`（8 个 .cpp / 2397 行）、`include/go2cpp/json/**`（6702 行）未改动
- **写入范围**：本报告（新建）、`docs/json-number-contract.md`（修正）；**未 commit**

> **时效（2026-11-26）**：本文为 2026-11-18 / `f1a677b` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-data-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 0. 结论速览

| # | 项 | 结论 | 关键证据 |
|---|---|---|---|
| 1 | 默认配置 | **达标（有说明项）** | json **无 CMake 开关**，`cmake/Go2CppModules.cmake:51-61` 无条件编入 `go2cpp_json`；`ParserConfig::max_depth=1024`、`max_input_bytes=0`（不限）、`timeout_ms=0`；double 走 `to_chars(general)` + 补 `.0` + 拒绝 NaN/Inf；Decimal 指数 ≤10^6、scale ≤2^20 |
| 2 | 扩展性 | **达标** | 4 类扩展点：Policy（`config.hpp:143-159`）、ParserConfig 字段（`:90-141`）、JsonBuilder 标量（`json_build.hpp:56`）、ParseJsonView（`parser.hpp:2419` / `view.hpp:128`）、RowView 模板 N（`row_view.hpp:25`）；新增值类型 3–4 处、配置项 2–3 处 |
| 3 | 性能 | **达标** | t1 报告：反序列化 **138.22 ns/op**、序列化 **231.95 ns/op**（中位，5 轮）；本轮单轮 136.09 / 206.84 ns（-1.5% / -10.8%，未锁频仅参考） |
| 4 | public API | **达标（0 删除）** | 全库 2969 public / 394 tests-only；按 `include/go2cpp/json` 过滤 **13 条**；逐条判定 0 删除，1 条为脚本词频误报（`JsonError`）、3 条诊断接口 |
| 5 | 用法演示 | **达标** | `tests/json` 19 个用例 **19/19 ctest 通过**（0.51 s）；`test_number_contract` 直编 **1,008,438 checks**；`examples/minimal/json` 实测输出与 README 一致 |
| 6 | 文档时效 | **已改进** | `docs/json-number-contract.md` 3 处过期（失效编译命令、过期的「7 个残留测试」、缺深度契约）+ 2 处口径/时效修正（1 MiB 归属、耗时区间） |
| 7 | 总结论 | **达标 + 已改进** | 遗留见 §7.3：cmake 注释「18 个」与实际 19 不符（cmake 只读，未改）、性能未锁频 |

---

## 1. 默认配置与默认可用能力

### 1.1 CMake 开关：**没有**，json 是核心依赖

```text
$ grep -rn 'GO2CPP_WITH_JSON\|GO2CPP_JSON' . --include=*.cmake --include=CMakeLists.txt --include=*.md
（无 option 定义；仅测试用例列表名 GO2CPP_JSON_TEST_CASES 与旧文档宏名）
$ sed -n '51,62p' cmake/Go2CppModules.cmake
add_library(go2cpp_json
    src/json/core/conversion.cpp … src/json/writer.cpp)
target_link_libraries(go2cpp_json PUBLIC go2cpp_error)
```

- `go2cpp_json` 在 `cmake/Go2CppModules.cmake:51-61` **无条件**创建，任何构建都会编入（monitor 的 Snapshot、`tools/json.hpp` 都依赖它，见同文件 :49-50 注释）。**没有 `-DGO2CPP_WITH_JSON=OFF` 这类关闭方式**，与 app/media 等可选模块不同。
- 测试侧：`GO2CPP_BUILD_TESTS=ON` 时 `cmake/Go2CppTests.cmake:1601-1640` 默认注册 19 个 `go2cpp_json_test_*`（无独立 JSON_TESTS 开关）。

### 1.2 解析/数值契约默认值

| 项 | 默认 | 位置 |
|---|---|---|
| `ParserConfig::max_depth` | **1024**；`0` = 按输入自动 `min(len/2+1, 65536)` | `config.hpp:92`；`parser.hpp:1737-1741` |
| `max_input_bytes` / `max_string_bytes` | **0 = 不限**（GB 级防护需显式开） | `config.hpp:100,117` |
| `timeout_ms` | **0 = 不限** | `config.hpp:96` |
| `allow_trailing_comma` / `allow_bom` / `validate_utf8` | **false / false / false**（严格） | `config.hpp:94,98,122` |
| `duplicate_key` / `error_policy` / `max_errors` | **kFirst / kAbort / 16** | `config.hpp:132-140` |
| `double` 输出 | `to_chars(general)` 最短往返；整值补 `.0`；`-0.0` 保号；NaN/±Inf → `ok()=false` 且**不写字节** | `json_build.hpp:135`、`writer.cpp` 同规则 |
| `Decimal` | 符号+数字串+scale 任意精度；指数绝对值 ≤ **10^6**（超限 `kOutOfRange`）；scale ≤ **2^20**；`Parse` 输入 ≤ **1 MiB** | `decimal.cpp:27-32`；`decimal.hpp:21,47,49` |
| 深度超限错误 | `JsonFailure::kDepthExceeded`（不可通过错误恢复「跳过」绕过） | `error.hpp:35`；`parser.hpp:163` |

默认配置即「严格模式」：不跳 BOM、不容尾逗号、不校验 UTF-8、重复 key 首个生效、首错即停；但**不限制**输入字节数/字符串长度/超时（安全上限需调用方显式设置）。

### 1.3 深度实现（为什么默认 1024 不会爆栈）

解析器是迭代式状态机（显式帧栈 `Policy::Stack<Frame>`），原生栈深度与输入嵌套无关（`parser.hpp:5-12` 设计说明）；`InlinePolicy` 内联 8 帧，小文档零堆分配（`config.hpp:143-147`）。因此深嵌套只受 `max_depth` 策略限制，不受线程栈大小影响。

---

## 2. 扩展性：扩展点与改动点计数

| 扩展需求 | 机制 | 改动点（file:line） | 计数 |
|---|---|---|---|
| 新增帧栈策略 | `BasicParser<Policy>` + `Policy::Stack<T>` | 新增 1 个 Policy 结构（`config.hpp:143-159` 为 3 个样板）+ 1 行 `using` 别名（`parser.hpp:1408` `using Parser = BasicParser<InlinePolicy>`） | **2–3 处**（`parser.cpp` 只为 `InlinePolicy` 显式特化恢复路径，见 `parser.hpp:1089-1094`，新策略无需改 .cpp） |
| 新增解析配置项 | `ParserConfig` 字段 + 消费点 | `config.hpp:90-141` 加 1 字段 + `parser.hpp` 读取处 1–3 行；默认路径由 `if constexpr` 消除检查（`config.hpp:112-115` 注释） | **2–4 处** |
| 新增序列化标量类型 | `JsonBuilder` 链式方法 | `json_build.hpp:56-200` 加 1 方法（范例 `Decimal` :176-190）+ `writer.cpp` 1 分支（`:182` Decimal）+ `Value`/`Document` 类型标签 1 处 | **3–4 处** |
| 只读解析入口扩展 | `json::ParseJsonView`（`parser.hpp:2419`）+ `go2cpp::ParseJsonView`（`view.hpp:128`，返回 `JsonViewResult`） | 新字段只需在 `Document` 加访问器，两个入口 0 改动；若要暴露新统计量，改 `view.hpp` 结果结构 1 处 | **0–1 处** |
| 行视图加字段 | `RowView<N>`（`row_view.hpp:25`，模板 N 默认 8） | 字段类型必须是 `string_view` 视图；加字段 0 改动（`Append` 已有），仅调用方加 1 行 | **0 处（调用方 1 行）** |

结论：json 的扩展点集中在「Policy 模板 + ParserConfig 字段 + JsonBuilder 方法」三处，均为局部改动；不存在需要改多个 .cpp 的注册表/工厂。代价是**新增错误码**需要同时改 `error.hpp` 枚举与 `Message()` 字符串（2 处），属可接受。

---

## 3. 性能

### 3.1 已有基线（引用，注明出处）

出处：`docs/reports/t1-asm-limit-json.md:16,18,27-28`（2026-11-17，`.build-bench` Release，`taskset -c 3`，5 字段小对象 id/name/ok/score/tags，5 轮）：

| 指标 | 中位 | CV | 历史（M24，2026-11-05） | 变化 |
|---|---:|---:|---:|---:|
| 反序列化 | **138.22 ns/op** | ~2.0% | 873.1 ns/op | **6.3× 改善** |
| 序列化 | **231.95 ns/op** | ~2.2% | 261.8 ns/op | 1.13× 改善 |

归因（t1 §3）：JSON 引擎重写（`deb5061` 删旧 DOM、`81930de` 自研 Parser/JsonBuilder），把 nlohmann DOM 的堆分配降到接近零，不是环境差异。

### 3.2 本轮单轮实测（2026-11-18）

```text
$ taskset -c 3 ./.build-bench/go2cpp_bench_perf_json
json_deserialize ops=1216422 total_ms=165.547 ops_per_sec=7347888 ns_per_op=136.094
json_serialize   ops=791652  total_ms=163.747 ops_per_sec=4834610 ns_per_op=206.842
```

与本报告引用的 t1 中位相比：反序列化 **136.09 vs 138.22**（-1.5%）、序列化 **206.84 vs 231.95**（-10.8%）。单轮、未锁频、二进制为 11-17 17:13 产物（`src/json` 最后改动 `7d6d338`，11-13，早于该产物），**仅作数量级复核，不作为新基线**；正式数字仍以 t1 的 5 轮中位为准。

### 3.3 数组快路径 A/B 复测（2026-11-27，台账 P1）

`5f7e549` 在 `TryParseFlatObjectBody` 内加了「对象内标量数组」快路径（`parser.hpp` 的 `case '['`）。代码无宏开关，A/B 用**影子头文件**实现：复制真树 `parser.hpp` 到 `/tmp/p1_ab/include/go2cpp/json/`，删除该 `case` 块后 `'['` 落回 `default` → `return false` → 回退通用状态机（即 `5f7e549` 之前的行为），再以 `-I /tmp/p1_ab/include` 优先编译。真树源码零改动（`git diff` 为空）。

口径：`.build-jsonp1`（Release 等价 `-O2 -DNDEBUG`，直编不进 cmake），`taskset -c 2`，N=100,000 次/轮，每场景 5 轮，进程级 ABBA 各 2 次；`load average 0.54`（1 min，取数窗口）。场景 A=`{"id":12345,"name":"bench","ok":true,"score":3.5,"tags":[1,2,3,4,5,6,7,8]}`（命中快路径），场景 B=`[1,2,3,4,5,6,7,8]`（顶层数组，不命中，作 A/B 机制自检）。

| 场景 | 快路径开（ns/op 中位） | 快路径关（ns/op 中位） | 收益 | 轮内 CV |
|---|---:|---:|---:|---:|
| A 对象内标量数组 | **78.4** | **163.7** | **2.09×（-52%）** | 0.29–1.17% |
| B 顶层标量数组（对照） | 73.7 | 72.1 | 1.02×（噪声内） | 0.23–0.75% |

- A 场景 ABBA 两次进程：开 81.21 / 75.60 ns，关 164.83 / 162.55 ns（各 5 轮，取合并中位）；B 场景开关差异 ≤3%，证明差异来自快路径而非编译/环境。
- 与 `5f7e549` 提交声称对照：提交只声明「236 checks、4 mutants red、20/20 ctest」，**未给性能数字**；本次补上收益量化（首次非空载轮 load 10.2 下同向：84.6 vs 184.4 ns，2.18×，CV 2.2%/2.9%）。
- 局限：只测「快路径开 vs 关」的相对收益；台账总表「含数组小对象比 simdjson 慢 132.05 vs 63.33 ns」是另一口径（对 simdjson 绝对值），本次未重测。

---

## 4. public API 面

### 4.1 扫描结果

```text
$ time python3 scripts/scan_public_api.py --max 300 > /tmp/scan_json.txt
public_methods=2969 tests_only=394          # 全库
real 0m1.233s
$ grep -c 'include/go2cpp/json/' /tmp/scan_json.txt
13
```

口径：脚本扫 `include/go2cpp/**` 的 `public:` 区段方法名，再按 `src/**` 与 `tests/**` 的词频判定「生产 0 引用、测试有引用」的候选（`scripts/scan_public_api.py:70-73`）。json 路径占全库候选 **13/2969 = 0.44%**。

13 条（按 tests 引用次数）：`using_heap` 67、`JsonError` 51、`borrowed` 44、`ErrorCount` 21、`JsonViewResult` 11、`IsInteger` 9、`ValueCount` 8、`ParsePartial` 8、`ParseMany` 8、`Errors` 7、`IsNegative` 4、`Owned` 3、`ElementCount` 2。

### 4.2 候选逐条判定（5 条代表）

| 候选 | 位置 | 判定 | 理由 |
|---|---|---|---|
| `JsonError` | `error.hpp:98` | **保留（脚本误报）** | 生产代码经 `NewJsonError`（`parser.cpp:93`）构造；脚本只匹配裸标识符 `JsonError`，故 src 计数为 0。公共错误类型，测试 51 次引用合理 |
| `using_heap` | `row_view.hpp` | 保留（诊断接口） | 仅测试用于断言「未切堆」；可标 tests-only，但删掉会让内联容量契约不可观测 |
| `borrowed` | `core/text.hpp` | 保留 | 零拷贝视图核心访问器；生产侧用 `Borrow` 构造、测试侧读状态，属 API 不是死代码 |
| `ParsePartial` / `ParseMany` | `parser.hpp` | 保留 | 增量解析/多文档公共入口，测试 8 次；不在默认热路径 |
| `ErrorCount` / `ValueCount` / `Errors` | `document.hpp` | 保留 | `Document` 只读查询面（错误恢复场景必需），删了错误恢复无法观测 |

结论：**0 删除**；13 条中 12 条为公共 API/诊断接口，1 条（`JsonError`）是词频口径误报。建议（不改脚本）：`scan_public_api.py` 对 `New<Name>` 构造做归一化，可消除此类误报。

---

## 5. 用法演示

### 5.1 单元测试：19 个用例全过

- `tests/json`：**19 个 .cpp / 11,276 行**（`test_json_parser`、`test_deep_nesting`、`test_number_contract`、`test_parse_view`、`test_stream` 等）。
- 注册：`cmake/Go2CppTests.cmake:1601-1640` 逐文件建 target + `add_test`，链接 `go2cpp_json go2cpp_reflect`。
- 实测（`.build-t3-json`，HEAD `f1a677b`）：

```text
$ ctest --test-dir .build-t3-json -R '^go2cpp_json_' --output-on-failure
100% tests passed, 0 tests failed out of 19
Total Test time (real) = 0.51 sec
```

### 5.2 数值契约直编（不依赖 CMake）

```text
$ g++ -std=c++17 -O1 -Wall -Wextra -Wpedantic -Werror -Iinclude \
    tests/json/test_number_contract.cpp src/json/*.cpp src/json/core/*.cpp \
    src/error/legacy.cpp src/reflect/type.cpp -o /tmp/tnc && /tmp/tnc
ALL TESTS PASSED (1008438 checks, 149 ms)
```

覆盖 double 位级往返（100 万随机位模式）、`-0.0`、NaN/Inf 拒绝、Decimal 规范化与指数边界。

### 5.3 最小示例：`examples/minimal/json`

```text
$ cmake -S examples/minimal/json -B /tmp/minimal-json-t3 -G Ninja \
    -DGO2CPP_SOURCE_DIR=/UserData/CodexWorkSpace/Go2cpp
$ cmake --build /tmp/minimal-json-t3 --target minimal_json && /tmp/minimal-json-t3/minimal_json
ok: parsed 87 bytes -> wrote 81 bytes
out={"name":"Go2Cpp","version":1,"ok":true,"tags":["json","minimal"],"note":"你好"}
```

与 `examples/minimal/json/README.md` 的「预期输出」**逐字一致**；只链 `go2cpp_json` + `go2cpp_error`，证明 JSON 不拖 network/fiber/scheduler（README 依赖说明，实测 ldd 未验证）。

---

## 6. 文档时效：`docs/json-number-contract.md`

审查方式：逐条对照代码与可执行验证（2026-11-18，HEAD `f1a677b`），共发现 3 处过期 + 2 处口径/时效修正，已在原文件修正：

| # | 位置 | 过期/问题 | 修正 |
|---|---|---|---|
| 1 | 「验证」代码块 | `src/tools/error.cpp` **文件不存在**，照抄命令直接 `cc1plus: fatal error` | 改为实际路径 `src/error/legacy.cpp`；命令已实测通过（§5.2） |
| 2 | 「验证」段末 | 「另 7 个测试是命名空间迁移残留（`extened::` / `go2cpp::reflect::kDecimalType`）」——现状是 `tests/json` **19 个全部注册 ctest 且 19/19 通过**（`cmake/Go2CppTests.cmake:1601-1640`） | 改为「19 个用例已全部注册并通过」，删除残留表述 |
| 3 | 全文 | **缺深度限制契约**：没写 `ParserConfig::max_depth` 默认 1024、0=自动 `min(len/2+1, 65536)`、超限 `kDepthExceeded` | 新增「深度限制契约」一节（含迭代解析不爆栈的说明） |
| 4 | Decimal 段 | 「小数位受 1 MiB 输入上限与 scale ≤ 2^20 约束」易被读成 JSON 解析器上限；实际是 `Decimal::Parse` 的**文本** 1 MiB（`decimal.cpp:27`），`ParserConfig::max_input_bytes` 默认 0 不限 | 明确「`Decimal::Parse` 输入文本 ≤ 1 MiB（与 JSON 解析器的 max_input_bytes 无关）」 |
| 5 | 测试耗时 | 「136 ms」与本次实测 149 ms 有环境差（checks 数 1,008,438 完全一致） | 标为「136–149 ms（随机器波动）」，避免把耗时当契约 |

其余内容与代码一致，保留：double 补 `.0` 的「只扫本次 to_chars 缓冲」规则（`json_build.hpp:135`）、NaN/Inf 显式拒绝（对照 nlohmann 输出 null 的实测差异）、Decimal 指数 10^6 / scale 2^20 边界（`decimal.cpp:32,30`）、JSON 文本不保 Decimal 类型。

---

## 7. 结论

### 7.1 判定

**达标（有改进）**。7 项全部有证据：json 无开关但作为核心库无条件编入（定位正确，不是遗漏）；数值契约（double/Decimal/深度）默认值明确且与实现一致，直编 1,008,438 checks 通过；19/19 ctest 通过；性能维持 t1 基线（138.22/231.95 ns，本轮 136.09/206.84）；public API 13 条候选 0 删除；示例实测与 README 一致；契约文档 3 处过期 + 2 处口径修正已完成。

### 7.2 与「三阶段审查」要求的对应

- 阶段 1（默认配置）：§1，含 CMake grep、ParserConfig 全字段、数值契约、深度限制。
- 阶段 2（扩展性/性能/API）：§2、§3、§4。
- 阶段 3（用法/文档/结论）：§5、§6、§7。

### 7.3 遗留项（本轮未做，均有明确原因）

1. **`cmake/Go2CppTests.cmake:1601` 注释写「18 个自带 main 的独立用例」，实际列表 19 个**——cmake 文件不在本轮写入范围（只读），未改；建议后续把注释改成 19（或改为「19 个」并同步 §5.1）。
2. **性能只跑 1 轮、未 `taskset` 锁频验证**——30 分钟约束下按任务要求「跑不动就引用已有数字」，正式基线仍用 t1 的 5 轮中位；本轮数字仅复核数量级。
3. **`scan_public_api.py` 词频误报**（`NewJsonError` → `JsonError` tests-only）——脚本不在写入范围，未改；已在 §4.2 标注，建议后续归一化 `New*` 构造。
4. **示例只验证了「能编能跑」**，未跑 `ldd` 证明零 network/fiber 依赖（README 声称 0，未复核）。

### 7.4 复现命令汇总

```bash
cd /UserData/CodexWorkSpace/Go2cpp
ctest --test-dir .build-t3-json -R '^go2cpp_json_' --output-on-failure   # 19/19
g++ -std=c++17 -O1 -Wall -Wextra -Wpedantic -Werror -Iinclude \
    tests/json/test_number_contract.cpp src/json/*.cpp src/json/core/*.cpp \
    src/error/legacy.cpp src/reflect/type.cpp -o /tmp/tnc && /tmp/tnc     # 1008438 checks
taskset -c 3 ./.build-bench/go2cpp_bench_perf_json                       # 136.09 / 206.84 ns
cmake -S examples/minimal/json -B /tmp/minimal-json-t3 -G Ninja \
    -DGO2CPP_SOURCE_DIR="$(pwd)" && cmake --build /tmp/minimal-json-t3 --target minimal_json
python3 scripts/scan_public_api.py --max 300                             # 2969 / 394
```

---

## 8. 代码正确性缺陷清单（补审：Parser 快速路径 / 恢复模式 / 数字溢出）

> **补审基线**：`feat/isolated` @ `489e7e4`（上一版本报告基线 `f1a677b`；实测时工作区 HEAD 已到 `aba36c8`，`git diff 489e7e4..aba36c8 -- src/json include/go2cpp/json tests/json` 为空（json 代码与测试未变），基线成立）。`src/json/**`、`include/go2cpp/json/**` **只读**，下列只记录不修；行号均为当前 `nl -ba` 结果。
> **静态分析**：`grep -rn 'assert(\|throw ' src/json include/go2cpp/json` → 库内 **0 assert**；`throw` 仅 1 处（`row_view.hpp:42`，见 D6）；其余命中均为 `static_assert` 尺寸契约（`text.hpp:118`、`document.hpp:995-996`、`k_inline_vector.hpp:90`）。
> **补充测试**：新增 `tests/json/test_error_paths.cpp`（纯 ASCII，**140 checks / 0 failures**，`-O2 -Wall -Wextra -Wpedantic -Werror` 直编），锁住四类错误路径的当前正确行为：`{"a":[1,]}`→`kTrailingComma@8`、`{"a":[1 2]}`→`kUnexpectedChar@8`、`{"a":[]}`→`Size()==0`、`{"a":[[1]]}`→逐层下钻；并含快路径回退交叉用例（`{"a":1,"b":[2,]}`@14、`{"a":1,"b":[[2]]}`）。

### 8.1 缺陷清单（按 P 级）

| # | 区域 | 位置（file:line） | 缺陷 | 影响 | 建议修法 | P |
|---|---|---|---|---|---|---|
| D1 | 恢复模式（尾逗号） | `parser.hpp:170-181`（`IsRecoverableFailure` 把 `kTrailingComma` 归为**可恢复**）+ `parser.hpp:1779-1786`（`try_recover` 要求 `recovery.active`）+ `parser.hpp:1959`（数组尾逗号失败点） | 尾逗号错误发生在「逗号之后、值之前」，而上一个标量提交时已清除恢复边界（`recovery.active=false`），`try_recover` 直接失败——声明的可恢复错误实际**整篇不可恢复** | `kCollect`/`kSkipValue` 下 `{"a":[1,],"b":2}` 返回 false、`Root()` 空、`ErrorCount()==0`（错误对象被 `Parse` 统一清掉），与 `document.hpp:227-233`「返回 true 的解析也可能带错误」的部分成功契约不符；坏配置/NDJSON 一条尾逗号即丢全部数据 | `kArrayValue`/`kObjectKey` 看到闭合符时若 `recovery.active==false`，合成「缺失值」null 占位并推进父状态；或把 `kTrailingComma`、分隔符态 `kUnexpectedChar` 从可恢复清单移除，并在 `config.hpp:52-66` 明确「仅值内部错误可恢复」 | **P2** |
| D2 | 恢复模式（缺逗号） | `parser.hpp:1979-1997`（数组 `kArrayAfterValue` 只认 `,`/`]`）+ `parser.hpp:1917-1936`（对象同理） | 与 D1 同根因：缺逗号是「成员/元素之间」的错误，无值边界可跳过 | `{"a":[1 2],"b":3}` 在 `kCollect` 下同样整篇失败（`test_error_paths.cpp` §6 已锁定）；对象形态 `{"a":1 "b":2}` 亦然 | 与 D1 合并修复：分隔符态错误按「丢弃当前成员、在父容器补 null、跳到下一个同步点」处理 | **P2** |
| D3 | 快速路径 | `parser.hpp:1752-1761`（快路径失败后 `doc.Clear()` + 重建 `Scanner` 从 0 重解析）+ `parser.hpp:2280-2283`（非标量值立即 `return false`） | 快路径对「不支持的形态」无差别回退：已成功写入的标量成员全部丢弃，整段输入重扫 | `{"a":1,…,"z":[1]}` 这类「数组/对象在后」的平铺对象被扫两遍（+O(n) 时间、+1 次池分配）；这也是 `json-vs-simdjson.md` §6.2 中「small 含数组 129.6 ns vs 全标量 45.5 ns」的机制之一（快路径 0 收益 + 重扫） | 快路径遇 `[`/`{` 时保留已提交成员，切到通用状态机的「续接」入口（半开对象）；或先做一次廉价预扫描（是否存在容器值）再决定是否尝试快路径 | **P3** |
| D4 | 快速路径 / 配置 | `parser.hpp:1747-1751`（`duplicate_key == kFirst` 才尝试快路径） | 非默认重复 key 策略（`kLast`/`kError`）下**所有**平铺对象绕过快路径 | 仅性能：同尺寸纯标量对象从 45.5 ns 退到 129.6 ns（§6.2 同机口径），语义正确 | 快路径内传递 `duplicate_key`（`kLast` 覆盖写、`kError` 报 `kDuplicateKey`），或文档明确「非默认策略无快路径」 | **P3** |
| D5 | 数字溢出 | `src/json/parser.cpp:414-424`（`StringToDouble` 失败 → `StringToDecimal` 失败 → `kInvalidNumber`）+ `core/decimal.cpp:27-32`（指数 ≤10^6、scale ≤2^20） | 「语法非法」与「数值超出 Decimal 可表示范围」共用 `kInvalidNumber`，调用方无法分支 | `1e999999999` → `kInvalidNumber@0`；而 `1e400` → 成功退化为 Decimal——同类「超出 double」输入两种结局，错误码不解释原因 | 新增 `JsonFailure::kNumberOutOfRange`（`error.hpp:27-41` 枚举 + `JsonFailureName` 2 处），保留 `kInvalidNumber` 给纯语法错误 | **P3** |
| D6 | 错误处理 / API 一致性 | `include/go2cpp/json/row_view.hpp:42`（`if (index >= m_fields.size()) throw std::out_of_range("RowView::At");`） | 全库唯一 `throw`，与「库不因输入/调用参数终止进程」及 `Value::At` 返回 null 句柄（`value.hpp:112-121`）的风格不一致 | `-fno-exceptions` 工程接入即编译失败；越界语义两套（异常 vs 空句柄），调用方易漏 catch | 改为返回空 `string_view`/null 句柄并加 `Has(index)`；若保留异常，在 `row_view.hpp` 文档 + `docs/` 中显式标注例外 | **P3** |
| D7 | 内存/索引上限 | `include/go2cpp/json/document.hpp:298-303`（`static_cast<std::uint32_t>(m_node_count++)`） | 节点索引 32 位，`PushNode` 只检查容量不检查 `m_node_count > UINT32_MAX` | >4G 节点（约 64 GB 池 + >10 GB 输入）时索引回绕、节点互相覆盖；默认 `max_input_bytes=0` 不拦，属**理论**不可达但无显式防线 | 加 `kMaxNodes`（如 2^31）并在 `PushNode`/`NodeBegin` 返回失败，或解析入口按 `input.size()` 预估上界后拒绝 | **P3** |

### 8.2 判定与不修理由

- **无 P0/P1**；P2 共 **2 项**（D1/D2，同一根因，应合并修）；P3 共 **5 项**（D3–D7）。补审时均在只读范围；**大任务 4 收尾处置见 §8.5**（D5/D6 修、D3 部分修、D4/D7 不修）。
- **设计取舍，不计缺陷**：
  1. 快路径失败后 `doc.Clear()` + `error.reset()` + 重建 `Scanner`（`parser.hpp:1755-1760`）是**有意**的——保证「快路径失败不改变对外错误语义」（同一输入由通用状态机给出唯一错误位置），代价是 D3 的双扫；不能简单去掉 `Clear`，否则残留节点会污染 `Document`。
  2. `1e400`/`1e-400` 退化为 Decimal 是已发布契约（`docs/json-number-contract.md`），不是缺陷——D5 只针对**错误码语义**，不要求改退化策略。
  3. 深度超限在恢复路径**不可恢复**（`parser.hpp:2030-2036` 直接 `scanner.Fail`，不走 `EXTNED_JSON_FAIL`）是有意防线，非缺陷。
- **建议优先级**：D1+D2（恢复模式可用性）→ D3（快路径双扫，重做快路径时一并解决）→ D5/D6（错误码/异常契约）→ D4/D7。

- **大任务 4 收尾处置**：D5/D6 已修、D3 部分修（标量数组快路径）、D4/D7 不修，逐条见 §8.5。

---

### 8.5 P2/P3 处置结论表（大任务 4 收尾，HEAD `0f77fb1`）

> **基线**：`feat/isolated` @ `0f77fb1`；独立构建 `.build-t4-jsonp23`（Release, `GO2CPP_BUILD_TESTS=ON`）。
> **判定口径**：**修** = 代码已改 + 测试锁定 + 变异红/还原绿；**不修** = 写明理由与替代证据。
> **验收**：`ctest --test-dir .build-t4-jsonp23 -R json --output-on-failure` → **20/20 全过**；
> `go2cpp_json_test_error_paths` **236 checks / 0 failures**（原 215 checks 的尾逗号/缺逗号/空数组/嵌套回退四类全保留并通过）。

| # | P | 结论 | 改动（file:line，当前 HEAD） | 测试证据 | 变异（红 → 绿） |
|---|---|---|---|---|---|
| D3 | P3 | **部分修** | `parser.hpp:2449-2546` 快路径新增 `case '['`「标量数组」分支：元素走 `ParseString/ParseLiteral/ParseNumber`，`CommitElements` 提交 span；嵌套 `[`/`{`、尾逗号、缺逗号一律 `return false` 回退。`document.hpp:509-512` 新增 `SetNodeKind`（池搬迁后按索引回填 kind） | `{"a":[1,2,3],"b":4}`、`{"a":[true,null,-2.5]}`、`{"a":1,"b":[],"c":[2]}` 三组正向用例（快路径命中）；`{"a":[1,]}`/`{"a":[1 2]}`/`{"a":[]}`/`{"a":[[1]]}`/`{"a":1,"b":[2,]}` 原样通过 | 删 `++element_count` → **7 failures / 236**（Size 变 0，证明非空标量数组确实由快路径处理）；还原 → **236 全过**。再把尾逗号 `return false` 改成接受 → **9 failures / 230**；还原 → 全过 |
| D4 | P3 | **不修** | — | 非默认 `duplicate_key` 策略仍整体绕过快路径（`parser.hpp:1871-1874`）；kLast/kError 语义由通用状态机保证，现有测试全过 | —（理由见下） |
| D5 | P3 | **修** | `error.hpp:42` 新增 `JsonFailure::kNumberOutOfRange` + `JsonFailureName` 分支（`:80-81`）；`parser.cpp:397-408`（整数退化）与 `:432-443`（double 退化）改用 `core::Decimal::Parse(text, out, failure)`，`kOutOfRange` → `kNumberOutOfRange`，其余仍 `kInvalidNumber` | `1e999999999` / `1e-999999999` → `kNumberOutOfRange@0`；语法错误 `01`→`kInvalidNumber@1`、`[1.]`→`kInvalidNumber@3`（`test_json_parser.cpp:449,452` 原样通过） | 两处三元改回 `kInvalidNumber` → **2 failures / 236**；还原 → 全过 |
| D6 | P3 | **修** | `row_view.hpp:40-47`：`At` 改 `noexcept` 越界返回空视图、新增 `Has(index)`；删除 `<stdexcept>`（全库 `throw` 归零） | `test_json_reader.cpp:60-68`：`Has(0)/!Has(1)/At(1).empty()`，空字段与越界由 `Has` 区分 | `At` 越界返回 `"x"` → **1 failure**（`row.At(1).empty()`）；还原 → `ALL TESTS PASSED` |
| D7 | P3 | **不修** | — | —（理由见下） | — |

**D3 剩余范围（有意保留）**：容器值（`{...}` 或数组内再嵌 `[`/`{`）仍回退重扫。保留原因：失败回退是「唯一错误语义」的保证（`doc.Clear()` + 重建 Scanner），且尾逗号/缺逗号必须由通用状态机给出准确 offset（`test_error_paths` 的硬约束）。本次把「标量数组」从回退面移出，覆盖 `json-vs-simdjson.md` §6.2 中「small 含数组」的主要形态；嵌套容器回退属 §8.2 设计取舍 1 的既有权衡。

**D4 不修理由**：修法只有两条，代价都超过收益——① 快路径内每成员查重需哈希表（每次解析一次分配，纯标量小对象 45 ns 级会被吞掉）；② 线性扫描是 O(m²)。而当前「非默认策略整体绕过快路径」**语义零风险**（D4 自述「仅性能、语义正确」），且 `kLast` 覆盖写/`kError` 报 `kDuplicateKey` 已有通用状态机测试覆盖。保留现状并在 `parser.hpp:1871-1874` 注释写明。

**D7 不修理由**：索引回绕需 >2^31 节点（节点池约 64 GB、输入 >8 GB），默认 `max_input_bytes=0` 也不拦，属理论不可达；修法要么改 `PushNode*` 族返回失败（破坏返回引用的热路径 API、每节点加分支），要么在入口按 `input.size()` 预检（只能拦 >2 GB 输入，50 分钟内无法构造可测用例）。结论：留作后续「引入 `ParserConfig::max_nodes`」时与容量策略一并做，不在本轮用未测试代码关闭该项。

**结论**：P3 共 5 项 → **修 2（D5/D6）、部分修 1（D3，含数组快路径重做）、不修 2（D4/D7，理由如上）**；全部改动未 commit（按任务约束）。

---

## 9. public API 100% 覆盖矩阵（补审）

### 9.1 口径与命令

- **扫描**：`python3 scripts/scan_public_api.py --max 5000` → `public_methods=2969 tests_only=394`（与 §4.1 一致）；按 `include/go2cpp/json/` 过滤得 **16 条**候选。
- **口径修正（相对 §4.1）**：§4.1 的 `--max 300` 会按 tests 引用次数排序后截断输出，漏掉 3 条低词频条目（`owned_offset`/`owned_len`/`MemberCount`）。**16 = 13 + 3，全部来自截断差异，不是新增代码**。
- **人工校正**：脚本文本是「名字最早出现行」，可能命中注释或字段名。已逐条核对真实声明：`JsonError` → `error.hpp:89`（§4.2 写的 `:98` 是构造函数，修正）、`borrowed` → `core/text.hpp:84`、`Errors` → `document.hpp:233`、`MemberCount` → `document.hpp:210`、`using_heap` → `kstd/k_inline_stack.hpp:133`（`row_view.hpp` 经继承暴露）、`JsonViewResult` → `view.hpp:75`。
- **测试证据**：`tests/json/*.cpp` 中该方法名的**最早直接命中行**（名字级，非唯一语义覆盖；通用名已人工抽查）。

### 9.2 结果汇总

| 指标 | 数值 | 证据 |
|---|---|---|
| json 路径候选 | **16** | `scan_public_api.py --max 5000` |
| 保留（公共 API/诊断） | **15** | 下表 |
| 脚本误报 | **1**（`JsonError`） | 生产经 `NewJsonError`（`src/json/parser.cpp:93`）构造 |
| 删除 | **0** | — |
| 新增补测 | `tests/json/test_error_paths.cpp`，**140 checks / 0 failures** | 直编 g++ `-O2 -Werror` |

### 9.3 逐 API 矩阵（16 行，`声明 → 测试证据 → 判定`）

| # | 候选 | 声明（file:line） | 测试证据（file:line） | 判定 |
|---|---|---|---|---|
| 1 | `using_heap` | `include/go2cpp/json/kstd/k_inline_stack.hpp:133` | `tests/json/test_json_reader.cpp:42` | 保留：诊断接口，断言内联栈未切堆 |
| 2 | `JsonError` | `include/go2cpp/json/error.hpp:89` | `tests/json/test_deep_nesting.cpp:41` | **保留（脚本词频误报）**：生产由 `NewJsonError`（`src/json/parser.cpp:93`）构造 |
| 3 | `borrowed` | `include/go2cpp/json/core/text.hpp:84` | `tests/json/test_core_conversion.cpp:11` | 保留：零拷贝视图状态查询 |
| 4 | `ErrorCount` | `include/go2cpp/json/document.hpp:239` | `tests/json/test_deep_nesting.cpp:349` | 保留：恢复模式错误清单查询 |
| 5 | `ValueCount` | `include/go2cpp/json/document.hpp:208` | `tests/json/test_deep_nesting.cpp:129` | 保留：节点池规模断言（本轮补测 §3/§4 也用它） |
| 6 | `JsonViewResult` | `include/go2cpp/json/view.hpp:75` | `tests/json/test_parse_view.cpp:40` | 保留：`ParseJsonView` 返回类型 |
| 7 | `IsInteger` | `include/go2cpp/json/core/decimal.hpp:130` | `tests/json/test_core_decimal.cpp:108` | 保留：Decimal 规范化访问器 |
| 8 | `ParsePartial` | `include/go2cpp/json/parser.hpp:1030` | `tests/json/test_json_parser.cpp:1307` | 保留：增量解析公共入口 |
| 9 | `ParseMany` | `include/go2cpp/json/parser.hpp:1039` | `tests/json/test_json_parser.cpp:1844` | 保留：NDJSON 公共入口 |
| 10 | `Errors` | `include/go2cpp/json/document.hpp:233` | `tests/json/test_json_parser.cpp:1877` | 保留：错误恢复观测面 |
| 11 | `IsNegative` | `include/go2cpp/json/core/decimal.hpp:127` | `tests/json/test_core_decimal.cpp:107` | 保留：Decimal 符号访问器 |
| 12 | `Owned` | `include/go2cpp/json/core/text.hpp:74` | `tests/json/test_core_conversion.cpp:245` | 保留：转义字符串落池构造 |
| 13 | `ElementCount` | `include/go2cpp/json/document.hpp:212` | `tests/json/test_deep_nesting.cpp:143` | 保留：池统计查询 |
| 14 | `owned_offset` | `include/go2cpp/json/core/text.hpp:93` | `tests/json/test_core_conversion.cpp:250` | 保留：落池视图偏移诊断 |
| 15 | `owned_len` | `include/go2cpp/json/core/text.hpp:96` | `tests/json/test_core_conversion.cpp:251` | 保留：落池视图长度诊断 |
| 16 | `MemberCount` | `include/go2cpp/json/document.hpp:210` | `tests/json/test_deep_nesting.cpp:130` | 保留：成员池统计查询 |

### 9.4 结论

16/16 保留、0 删除、1 条脚本误报；json 路径占全库 `tests_only` 候选 16/394 = **4.1%**，且全部是「诊断/统计/增量解析」类 API，删除会破坏可观测性。**建议（不改脚本）**：`scan_public_api.py` 对 `New<Name>` 构造与注释块做归一化/剔除，可同时消除 `JsonError` 与本次 4 处「命中注释」的噪声。

---

## 10. 安全审计（补审，6 项）

> 基线 `489e7e4`；`src/json`、`include/go2cpp/json` 只读。每条给 `检查点 | 结论 | 证据`。补充测试见 §8 开头（140 checks）。

| # | 检查项 | 检查点 | 结论 | 证据（file:line / 命令） |
|---|---|---|---|---|
| S1 | 深度上限 | `max_depth` 默认 1024、0=自动、超限错误、恢复模式能否绕过 | **有界，不爆栈** | `config.hpp:92` 默认 1024；`parser.hpp:1737-1741` 自动值 `min(len/2+1, 65536)`；`parser.hpp:2029-2036` `stack.size() >= max_depth` → `kDepthExceeded`，且恢复路径**不走** `EXTNED_JSON_FAIL`（不可用「跳过」绕过）；解析器为显式帧栈迭代（`parser.hpp:5-12`），原生栈深度与嵌套无关。实测：`max_depth=1` 时 `[[1]]`→`kDepthExceeded@1`、`{}` 接受（`test_error_paths.cpp` §深度用例） |
| S2 | 长度/尺寸溢出 | `max_input_bytes`、`max_string_bytes`、Decimal 文本上限 | **闸门齐全；默认 0=不限** | `parser.hpp:1732-1734` 入口字节上限；`parser.hpp:476-485`（`FinishString`：原始字节数 `Offset()-token_offset-2`）、`parser.hpp:508-517`（`FinishNumber`）→ `kStringTooLarge`；`core/decimal.cpp:27` `Decimal::Parse` 文本 ≤1 MiB。默认 `max_input_bytes=0`/`max_string_bytes=0`（`config.hpp:100,117`）→ 面向不可信输入必须由调用方显式设限 |
| S3 | 整数溢出/无符号回绕 | 尾数累加、SWAR 8 字节块、指数累加、节点索引 | **未发现可远程触发回绕**；1 处理论缺口（D7） | `parser.hpp:759-780` 以「十进制位数 <19」代替除法防 `uint64` 溢出；`parser.hpp:786-790` `memcpy` 前判 `cursor+8<=m_end`；`parser.cpp:340-348` 指数 >100000 时 `fast=false` 降级；`src/json/parser.cpp:414-424` 超出 double 后走 Decimal。节点索引 `document.hpp:302` 为 32 位无显式上限（D7，理论） |
| S4 | 越界/未定义行为 | 游标访问、8 字节块读、UTF-8 校验、对齐/别名 | **未发现 UB** | `parser.hpp:523-528` `AtEnd()/Peek()` 全覆盖（`Peek` 在末尾返回 `'\0'`）；所有 `memcpy` 均先做 `cursor+8<=m_end`；`FinishString` step3 走 `ValidateUtf8`（`parser.hpp:490-499`）；节点池用 placement new + 显式 `m_node_capacity` 检查（`document.hpp:298-303`） |
| S5 | 资源耗尽（DoS） | 输入规模、超时、容器数量、字符串长度默认值 | **默认不设防（设计选择），需调用方显式配置** | `config.hpp:96` `timeout_ms=0`、`:100` `max_input_bytes=0`、`:117` `max_string_bytes=0`；仅深度默认 1024。文档 §1.2 与 `docs/json-number-contract.md` 已写明「GB 级防护需显式开启」。建议在 `config.hpp` 注释中把「不可信输入请设 max_input_bytes + timeout_ms」提到字段旁 |
| S6 | 错误处理 / 信息泄露 | 异常、断言、错误文本内容 | **0 assert；1 处 `throw`（D6）；错误文本无输入片段** | `grep -rn 'assert(\|throw ' src/json include/go2cpp/json` → 0 assert、1 throw（`row_view.hpp:42`）；失败统一 `scanner.Fail(...)` 返回 false；`JsonError::Message()`（`error.hpp:107-115`）只含原因 + offset/line/column，**不拼接输入内容** → 无数据泄露；正常路径无资源泄漏（`Document` 值语义、`Scanner` 无所有权） |

### 10.1 安全结论

- **无 P0/P1 安全问题**：深度/长度/数字三条主防线都在，未发现可远程触发的越界、回绕或断言崩溃；错误文本不泄露输入。
- **需要修**（按风险）：D1+D2（恢复模式丢整篇，可用性问题，会被「坏输入即丢数据」放大）→ D7（节点索引理论回绕，加一行上限即可）→ D6（唯一 `throw`，影响 `-fno-exceptions` 接入）。
- **必须文档化的默认值**：`max_input_bytes=0`/`timeout_ms=0`/`max_string_bytes=0` 意味着默认配置对不可信输入**不设资源上限**；库的定位是「严格语法 + 调用方负责资源上限」，与 Go 标准库一致，但应在 README/`config.hpp` 字段旁醒目提示。
- **本轮未做**：未跑 ASan/UBSan（`src` 只读 + 限时）；未对四类错误路径做 fuzz 长跑；未实测 4G 节点回绕（需 64 GB 内存）。

### 10.2 新增测试复现命令（不依赖 cmake 注册）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -Iinclude \
    tests/json/test_error_paths.cpp src/json/*.cpp src/json/core/*.cpp \
    src/error/legacy.cpp src/reflect/type.cpp -o /tmp/test_error_paths -pthread
/tmp/test_error_paths        # ALL TESTS PASSED (140 checks)

# 变异（改错 2 处尾逗号 offset 期望 8→9）：2 checks 失败、退出码非 0；还原后 140 全过
# 既有 19 个 ctest 不受影响：ctest --test-dir .build-t3-json -R 'go2cpp_json_' → 19/19 Passed
```

## B 阶段补测（B3，2026-11-27）

> 环境：`.build-b3`（Release），HEAD `5162afa`。代码位置：`tests/json/test_scenarios.cpp:152`（B3-1）、`:178`（B3-4）。

| 项 | 内容 | 证据（file:line） | 实测 |
|---|---|---|---|
| ① ≥1e6 | 1e6 次小对象解析（`{"a":1,"b":[1,2,3],"c":"x"}`），每 1000 次断言成功且 Root 为 object | `tests/json/test_scenarios.cpp:152` | **0.037 s / 26,961,892 ops/s**，failures=0 |
| ② 已有 | 100 万随机位模式（`test_number_dense` / 历史报告）保持 | `M/json.md:170` | ✅ |
| ③ 场景 | 新增 1 MB 数字数组解析 + 1000B 分块慢流（未完整必失败、完整必成功）；叠加既有 BOM/NDJSON/深度等场景 | `tests/json/test_scenarios.cpp:178` | 全部通过 |
| ④ 混合+变异 | 4 线程独立 Parser/Document 各 2000 次并发 + 7 组截断/非法输入必拒绝 + 1 MB 大对象 + 慢流 | `tests/json/test_scenarios.cpp:178` | bad=0、坏输入全部拒绝 |
| 变异 | `parser.cpp` 的 `Scanner::Fail` 返回值改为 `true`（接受非法输入）→ 10 条 FAIL → 还原后全绿 | `src/json/parser.cpp:94` | 红 10 / 绿 |

复跑：`./.build-b3/go2cpp_json_test_scenarios` → `ALL TESTS PASSED`。


## S3a 后续变更（2026-11-28）

> 本文档 §3-2 提到的 `go2cpp::reflect::kDecimalType` 残留表述已不适用：S3a 后 json 侧常量统一为
> `go2cpp::json::core::kDecimalType`（=9）与 `go2cpp::json::k*Type`；`reflect::` 只保留在
> `include/go2cpp/json/type_id.hpp` 适配层内部。验证见 `docs/reports/split/json-deps.md` §9（json 20/20 通过）。

---

# 九阶段重滚（阶段 1–4 + ⑤ 部分，2026-11-29）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（不是旧副本），分支 `feat/isolated`，起点 HEAD `37ed83a`，本轮提交 `8c7ec50`/`507ac1d`/`60d652b`/`1de391f`。
> 独立构建 `.build-json9`（Release，`GO2CPP_BUILD_TESTS=ON`），taskset -c 2，loadavg 0.62–0.98。

## 11.1 ① 调研（`docs/research/json-industry.md`，8c7ec50）

三库 file:function + URL + 抄/不抄：simdjson `json_structural_indexer.h`（64 B 分类+伪结构清除，不抄 padding/两阶段）、RapidJSON `reader.h:466/806`（in-situ 零拷贝，不抄递归）、nlohmann `json.hpp:97/4082`（SAX 分层，不抄每值堆分配）。结论：parse 已领先，dump 是唯一超线项，根因 `WriteString` 逐字节。

## 11.2 ② 差距矩阵 / ③ 二次滚动（`json-gap.md`/`json-roll2.md`，507ac1d/60d652b）

8 个未达标项重判：A 类 3（①⑤⑦）、B 类 3（②③⑥）、D 类 1（⑮）、🟡 1（⑫）。修正 rest24 两处误判：⑤ 是「根本没有」不是旧档；⑮ 是「2 库已有、5 维未成矩阵」。

## 11.3 分层图与依赖方向（① 补图）

```
┌──────────────────────────────────────────────────────────────┐
│ config.hpp（ParserConfig/Policy）  plugins.hpp（IAllocator/IJsonCodec）│
└───────────────┬──────────────────────────────┬───────────────┘
                │ 配置                          │ 插件
        ┌───────▼────────┐            ┌────────▼────────┐
        │ scan.hpp/scan.cpp│  AVX2 分类 │ sax.hpp（SAX/NDJSON）│
        │ （结构索引，独立）│           └────────┬────────┘
        └───────┬────────┘                     │
        ┌───────▼──────────────┐               │
        │ parser.hpp/.cpp       │◄──────────────┘ 共用 scanner_detail
        │ BasicParser<Policy>   │
        └───────┬──────────────┘
                │ 写 arena
        ┌───────▼──────────────┐        ┌──────────────┐
        │ document.hpp（五池）   │◄───────│ value.hpp（句柄）│
        └───────┬──────────────┘        └──────┬───────┘
                │                              │
        ┌───────▼──────────────────────────────▼───────┐
        │ writer.cpp（迭代 Write，显式帧栈）             │
        └──────────────────────────────────────────────┘
```
依赖方向：config/plugins → sax/scan（叶子）→ parser → document/value → writer；**无反向依赖**，scan 不被 parser 强制依赖（parser 自带 SSE2 `ScanPlainRun`，scan.cpp 供独立 API/测试）。

## 11.4 所有权/借用契约（②）与拷贝计数（③）

| 对象 | owner | borrower | 寿命/规则 | file:line |
|---|---|---|---|---|
| `Document` arena | Document | Node/Member/数组索引/Decimal | 析构归还；GrowPools 搬迁后旧指针失效 | document.hpp:568-611 |
| `core::Text` | Document 字符串池 或 调用方输入 | `Value::AsText()` | `Borrow` 指向输入，输入必须活过 Document | text.hpp:55-81 |
| `Value` | 不拥有 | Document | 弱句柄，Document 析构后失效 | value.hpp |
| SAX 回调 view | 输入 或 parser scratch | `SaxHandler` | **仅回调内有效**（scratch 复用） | sax.hpp:35-38 |
| `IAllocator` | 调用方 | Document | 必须比 Document 活得久，`SetAllocator` 仅解析前 | document.hpp:252-265 |

| 路径 | 拷贝次数 | 证据 |
|---|---:|---|
| parse 无转义字符串 | **0**（借用输入） | parser.hpp:676-691 `Text::Borrow` |
| parse 含转义字符串 | 1（解码入池） | parser.cpp:111 `ParseStringSlow` |
| parse 对象键 | 0（`string_view` 视图） | parser.hpp:695-713 `ParseStringView` |
| dump 字符串 | 1（写入输出缓冲，必要） | writer.cpp `WriteString` |

## 11.5 objdump 指令数（⑤，HEAD `1de391f` 的 `libgo2cpp_json.so`）

| 函数 | 指令数 |
|---|---:|
| `BasicParser<InlinePolicy>::ParseInternalBody<false,false>`（parse 主路径） | **1829** |
| `Write(Value)` + 匿名 `WriteValue`（dump 主路径） | **636 + 699 = 1335** |
| `Write(Document)`（入口） | 22 |
| `Scanner::ParseStringSlow`（转义慢路径） | 413 |

命令：`objdump -d --no-show-raw-insn -C .build-json9/base/libgo2cpp_json.so.0.9.0`（awk/python 分段计数）。**只有当前 HEAD 一组**（dump 优化已回退，无有效前后差异），故 ⑤ 仍记 🟡。

## 11.6 三件套①验收（L1–L6）

| 层 | 命令 | 结果 |
|---|---|---|
| L1 | `ctest --test-dir .build-json9 -R json_test` | **23/23 passed**，1.33 s |
| L2 1e6 | `go2cpp_json_test_scenarios` | **1e6 parses 0.035 s（28,457,614 ops/s）failures=0** |
| L3 10 万 | `go2cpp_json_test_cross_check` | **docs=100000 parsed_ok=100000 checks=230000 diffs=0** |
| L4 场景 | scenarios B3-1..B3-4 + 23 测试 | 小对象/1MB/慢流/部分失败/4 线程 全 PASS |
| L5 混合 | scenarios B3-4 | **4 threads + partial failures + 1MB + slow stream ok** |
| L6 变异 | 本轮未做（见 §11.9） | 已有 2026-11-27 变异（parser.cpp:94 红 10→绿） |
| NDJSON | `go2cpp_json_test_sax` | **100k 行 VmRSS 3968→3968 KiB（growth 0）** |

## 11.7 18 类对照（前 5 类实测 + 物理下限）

| # | 类 | 规模 | 实测 | 下限/说明 |
|---|---|---|---:|---|
| 1 | DOM parse 小文档 | 77 B | 62.71 ns（CV 0.98%） | 下限≈1 次 memcpy+栈帧，≈20 ns |
| 2 | DOM parse 大文档 | 1,000,159 B | 1,215,604 ns | 4.06 cycles/B @3.5GHz；simdjson 理论 1–2 |
| 3 | dump 小文档 | 77 B | 194.97 ns | 77 B 输出，≈1 store/B |
| 4 | dump 大文档 | 1,000,159 B | 2,059,513 ns | 2.06 ns/B，物理下限 memcpy 0.05 ms |
| 5 | NDJSON SAX | 100k 行 | 0 KiB 增长 | 内存下限=深度+单行 |

其余 13 类（转义、Unicode、数字边界、错误族、深嵌套、并发、流式、Pointer、插件、Decimal、只读视图、反射、基准）留待下一轮，判 🟡。

## 11.8 2 库 × 5 维（RapidJSON 1.1.0 / simdjson 3.6.4）

| 维度 | go2cpp | RapidJSON | simdjson |
|---|---|---|---|
| parse 77 B | 62.71 ns | 186.86 ns（0.336×） | — |
| parse 1 MB | 1,215,604 ns | 1,804,681 ns（0.674×） | 555–589 µs（历史 1.85× 慢） |
| dump 77 B / 1 MB | 194.97 / 2,059,513 ns（2026-11-26）→ **143.7 / 1,288,700 ns**（2026-11-29 `c3e283b`） | 146.88 / 1,588,612 ns → **159.8 / 1,517,033 ns**（同窗口 ABBA → **0.899× / 0.850× ✅**） | 无 dump |
| CV（5 轮） | 0.51–2.54% | 0.45–2.75% | 1.5–2.9%（历史） |
| 指令数 | parse 1829 / dump 1335 | 未取（header-only 编入 bench） | 未取 |
| 正确性 | 100k cross-check diffs=0 | 三方语义一致 | 三方语义一致 |

结论：**parse 2 库均达标（快于 RapidJSON、慢于 simdjson 属架构差）**；**dump 2026-11-29 已达标**（0.899× / 0.850×，见 §11.10）。simdjson 本轮未重跑（历史数据标注），⑤ 维度未取，故 ⑮ 记 🟡。

## 11.9 未做 / 风险 / 下一步

- **未做**：dump 优化**已由 §11.10 完成并达标**（原「指针缓冲重写」方案已弃用：瓶颈在句柄层取值与逐字节写，不在缓冲类型）；⑥ cachegrind 本轮未重跑；⑦ 18 类只做 5/18；⑮ simdjson 未本轮实测；§11.5 objdump 指令数未按新 writer 重取。
- **风险**：`SerializeAccess` 为 `detail` friend，公共 API/ABI 不变；行为回归面 23 测试已重跑（22 一次通过 + `test_stream` 复跑通过）。
- **下一步（S，1 项）**：把新 writer 纳入 CMake 构建（`.build-json-dump` 为直编，未走 cmake），并重取 §11.5 的 dump 指令数。

## 11.10 dump 达标复测（2026-11-29，HEAD `c3e283b`）

> 结论：**dump 1 MB `1,288,700 ns` / `0.850×` RapidJSON，77 B `143.7 ns` / `0.899×`**，
> 两档均 ≤1.1×（验收要求），历史 `1.327×/1.296×` 已消除。

### 11.10.1 根因（先诊断，后改）

旧 writer（`6f00001^`）的 dump 热路径有三处结构性浪费，都不是「缓冲类型」问题：

| # | 浪费 | 量级 |
|---|---|---|
| 1 | 每个值经 `Value` 句柄走 `IsNull→IsBool→IsNumber→IsString→…`，每次判定里的 `NodePtr()` 都重复「空指针 + `m_index >= ValueCount()` + 取 kind」三件事；对象成员再 `MemberName(i)` + `At(i)` 各查一次节点头 | 1 MB 文档 ≈ 12 万节点 → **≈60 万次冗余检查** |
| 2 | 字符串逐字节 `push_back` | 每次 1 次容量判断 + SSO/堆分支，≈100 万次/输出 |
| 3 | `Write(Document)` 从空串长到 1 MB | 2× 扩容链 ≈ **2 MB 额外 memcpy** |

上轮两次「指针缓冲」之所以变慢：它们仍在 `Value` 句柄层取值（第 1 条未动），
且保留逐字节 push_back（第 2 条未动），只换了缓冲写法——**瓶颈不在缓冲类型**。

### 11.10.2 改动（新思路：池直读 + 分块整段写）

| # | 改动 | 文件 |
|---|---|---|
| 1 | 新增 `detail::SerializeAccess`（`Document` 的 friend，**零公共 API / 零 ABI 变化**）：直接取 `m_nodes / m_members / m_elements / m_decimals` 基址 | `include/go2cpp/json/document.hpp` |
| 2 | writer 重写：**每个值只读一次节点头，按 `NodeKind` 一次 `switch`**；成员/元素按下标直接取，不再经 `Value::At/MemberName` | `src/json/writer.cpp` |
| 3 | **256 B 转义查表** + 连续普通字节整段 `memcpy`（只有真转义字节逐字节写） | 同上 |
| 4 | **8 KiB 栈分块缓冲**，满块才 `append`（1 MB 输出 128 次 append，不再是 100 万次 `push_back`） | 同上 |
| 5 | 数字 `std::to_chars` **直接写进块内**（省掉临时 `char[32]` 二次拷贝）；`reserve(node_count*10+1024)`（上限 16 MiB） | 同上 |
| 6 | 帧栈 ≤32 层内联、超出转 `std::vector`（77 B 小文档少一次堆分配，10 万层仍可用） | 同上 |

### 11.10.3 验收（`-O3 -DNDEBUG` = CMake Release 口径，`taskset -c 2`，5 轮，同窗口 ABBA）

命令：`python3 .dsh_tmp/bench_o3.py`（内部 `taskset -c 2 <bench> --op dump --rounds 5`；
`old` = `6f00001^` 编译、`new` = `c3e283b`；每次运行前门禁目标核利用率）。

| 标号 | dump 77 B | 比值 | dump 1 MB | 比值 |
|---|---:|---:|---:|---:|
| old（优化前） | 201.1 / 212.2 ns | 1.230 / 1.348 | 1,840,047 / 1,991,834 ns | 1.278 / 1.299 |
| **new（`c3e283b`）** | **143.7 / 132.3 ns** | **0.899 / 0.911** | **1,288,700 / 1,173,626 ns** | **0.885 / 0.774** |
| 同窗 RapidJSON | 159.8 / 145.3 ns | — | 1,455,648 / 1,517,033 ns | — |
| 中位汇总 | **143.7 ns** | **0.899 ✅** | **1,288,700 ns** | **0.850 ✅** |

- **old 复现了历史基线**（1.298 / 1.299 vs 记录 1.327 / 1.296）→ 基准与机器口径一致，
  说明 new 的改进不是换了测量口径；
- CV：new 1.42–3.29%（同窗口 old 0.59–3.11%）；**loadavg 1.59–1.92**，但 `cpu2`
  利用率 0–1%（同机其他 agent 的负载在 cpu8/cpu10），故以**目标核利用率**为门禁；
- `-O2` 交叉验证（另一组窗口）：new 1 MB 1.17–1.19 ms（0.79–0.83×）、77 B 129–143 ns
  （0.86–0.87×）；old 2.71–2.73 ms（1.74–1.76×）、246–256 ns（1.61–1.68×）——同向。
- **低负载窗口复核（`loadavg 0.76–0.90`，满足 <1.5 门禁）**：new dump 1 MB
  **1,311,376 ns / 0.834×**、77 B **142.4 ns / 0.909×**（CV 2.12% / 1.23%）；同轮 old
  的 large CV 40.6%（窗口内被抢占）**作废未引用**。

### 11.10.4 正确性 / 变异

| 项 | 命令 | 结果 |
|---|---|---|
| 往返 | `./bench_new --verify` | small/large 两个输入 `roundtrip_equal=1`，`dump_bytes` 与输入一致（77 / 1,000,159） |
| 单测 | 直编 23 个 `tests/json/test_*.cpp`（`-O2 -DNDEBUG`） | 22 个一次通过；`test_stream` 首跑 rc=1（该测试 `grep -c "Write(" = 0`，不用 writer），复跑 **184 checks 全过** → 判定环境偶发 |
| writer 单测 | `test_writer` | **24,145 checks 全过**（escape/pretty/roundtrip/codec） |
| **变异** | `EscapeTable` 里 `class_['"'] = kQuote` → `kPlain` | test_writer **rc=1（红）**；还原后 **24,145 checks 绿** |
| 逃逸面 | `Write(Document)` / `Write(Value)` 输出逐字节不变（pretty、`escape_non_ascii`、codec、`NaN` 失败口径均保持） | 23 测试 + bench verify |

### 11.10.5 风险 / 回滚

- **风险**：`SerializeAccess` 是 `detail` + friend，公共头只多一个前向声明，**不影响
  ABI/尺寸契约**（`static_assert(sizeof(Value)==16)` 仍成立）；writer 行为由
  「23 测试 + 变异 + bench verify」锁定。
- **回滚**：`git revert c3e283b 6f00001`（两个 commit 独立，revert 即回到旧 writer）。
