# T3 模块审查：json（三阶段重做版）

- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本；`ls src/json include/go2cpp/json` 已确认 8 个 `.cpp` + 14 个顶层 `.hpp`（另 `core/`、`kstd/` 子目录））
- **分支 / HEAD**：`feat/isolated` / `f1a677b`（`git log -1`：2026-11-17 19:53，提交仅改 docs：task3 modules 12/31）
- **审查时间**：2026-11-18 14:03–14:40（Asia/Shanghai）
- **构建方式（遵守 30 分钟约束，未跑全量 CMake）**：复用 `.build-t3-json`（19 个测试二进制，上次尝试产物）+ `.build-bench/go2cpp_bench_perf_json`（11-17 17:13）+ 单文件 `g++` 直编 + 示例独立 CMake 工程
- **只读范围**：`src/json/**`（8 个 .cpp / 2397 行）、`include/go2cpp/json/**`（6702 行）未改动
- **写入范围**：本报告（新建）、`docs/json-number-contract.md`（修正）；**未 commit**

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
