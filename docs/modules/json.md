# json 模块

> 位置：`include/go2cpp/json/` + `src/json/`｜目标：`go2cpp_json`（`GO2CPP_MODULE_JSON=OFF` 可整体裁剪）
> 自研 JSON 引擎：DOM 解析 + 流式读写 + JSON Pointer/Scanner，不依赖任何第三方 JSON 单头。

## 1 定位

`json` 提供本仓库自己的 JSON 实现，覆盖三类用法：

1. **DOM 解析/序列化**：`ParseJsonView` 一次解析到扁平池 `Document`，`Write` 序列化；
2. **流式读写**：`Reader`/`Writer`（`reader.hpp`、`stream.hpp`）按 token 增量处理，适合大输入；
3. **辅助**：JSON Pointer（RFC 6901，`pointer.hpp`）、扫描器（`scan.hpp`）、转义（`escape.hpp`）、
   构建 DSL（`json_build.hpp`）。

`Document` 用「节点/成员/数组索引/字符串/Decimal」五个池共享一块 arena：≤4 KiB 的输入
（典型配置/API 响应）零堆分配；深嵌套触发 2x 扩容，句柄全是下标所以搬迁安全。

## 2 API 概览

| 入口 | 头文件 | 说明 |
|---|---|---|
| `Document` | `document.hpp` | 扁平池；`Root()`、`Errors()`、`ValueCount()` 等 |
| `Value` | `value.hpp` | 只读句柄；`IsNull/IsObject/IsArray/...`、`At(i)`、`Find(key)`、`AsText()`、`As<T>()` |
| `BasicParser` / `ParseJsonView` | `parser.hpp` | 迭代式单遍解析；`ParserConfig{max_depth, allow_trailing_comma, error_policy}` |
| `Write` | `writer.hpp` | `Write(doc, WriterOptions{})`；紧凑/pretty、缩进、非 ASCII 转义 |
| `Reader` / `Writer` | `reader.hpp`、`stream.hpp` | 流式 token 读写 |
| `Pointer` | `pointer.hpp` | RFC 6901 解析/求值 |
| `Scan` | `scan.hpp` | 跳过值、定位边界（不建 DOM） |
| `Escape` | `escape.hpp` | 字符串转义/反转义 |
| `ParseSax` / `ParseNdjson` | `sax.hpp` | SAX 回调解析（不建 DOM）+ NDJSON 流式（单行上限，默认 1 MiB） |

错误策略由 `ParserConfig::error_policy` 控制：严格失败、跳过坏值（`kSkipValue`）或收集
（`kCollect`）。坏值错误以 `ErrorPtr`（`go2cpp::Error` 身份）返回，可跨模块透传。

## 3 使用示例

```cpp
#include "go2cpp/json/parser.hpp"
#include "go2cpp/json/writer.hpp"

const char* text = R"({"name":"go2cpp","n":42,"tags":["a","b"]})";

go2cpp::json::Document document;
go2cpp::ErrorPtr error;
if (!go2cpp::json::ParseJsonView(text, document, error)) {
    // error 携带位置与原因
    return 1;
}

const go2cpp::json::Value root = document.Root();
std::string_view name = root.Find("name").AsText();
const int n = root.Find("n").As<int>();
if (root.Find("tags").IsArray()) {
    for (std::size_t i = 0; i < root.Find("tags").Size(); ++i) {
        (void)root.Find("tags").At(i).AsText();
    }
}

const std::string compact = go2cpp::json::Write(document);
go2cpp::json::WriterOptions pretty;
pretty.indent = 2;
const std::string formatted = go2cpp::json::Write(document, pretty);
```

## 4 与其他模块的关系

- **error**：解析失败返回 `go2cpp::ErrorPtr`，复用错误身份与上下文，不另建异常类型。
- **config / reflect**：配置编码/字段反射基于本模块的 `Document` 与 `Value`。
- **reflect（反向）**：本模块**不依赖** reflect 实现；类型 id 经 `json/type_id.hpp` 弱适配
  （有 reflect 时 `TypeId` 是 `reflect::TypeId` 的同类型别名、`TypeIdOf<T>()` 转发；独立切割后退回
  `std::uint32_t` + 固定常量），因此 json 核心可脱离 `reflect/type.hpp` 单独编译。
- **tools**：`tools/json.hpp` 的解析入口基于本模块；CLI/MCP 的 JSON 输出也走 `Write`。
- **monitor**：`Snapshot` 的序列化使用本模块。
- 本模块内部允许使用 `std::vector/std::string`（它是 JSON 引擎，不属于「零 STL 容器」约束的
  KInline 系列；该约束只适用于 `k_inline_*.hpp`）。

## 4.1 插件点（S3a-2，可选）

`json/plugins.hpp` 把四个可替换策略收敛成 header-only 接口，**默认实现保持既有行为**，
不改变任何公开 API 语义；只依赖标准库与 `escape.hpp`，**不引入新依赖**（无 zlib/zstd 链接）。

| 接口 | 默认实现 | 接入点 |
|---|---|---|
| `IJsonCodec` | `StandardJsonCodec`（与 `writer.cpp` 转义逐字节一致） | `WriterOptions::codec` 或 `PluginRegistry::SetDefaultCodec()` |
| `ICompressor` | `NoCompression`（直通）；zlib/zstd 由使用方适配注入 | `PluginRegistry::SetDefaultCompressor()` |
| `IAllocator` | `MallocAllocator`；`ArenaAllocator` 示例 | `Document::SetAllocator()`（池 arena） |
| `TypeRegistry` | 空表 | `PluginRegistry::Types()` 或独立实例 |

- **线程安全**：`PluginRegistry` 的默认指针用 `std::atomic`；`TypeRegistry` 用 `shared_mutex`
  支持多读并发，`Find()` 返回 `shared_ptr<const TypeCodec>`，注册/注销不会让句柄悬垂。
- **显式优先**：`WriterOptions::codec` / `Document::SetAllocator()` 优先于进程级默认值，便于测试隔离。
- **兼容性**：`WriterOptions` 末尾新增 `const IJsonCodec* codec = nullptr;`、`Document` 新增
  `m_allocator` 成员（各 +8 B，源兼容、二进制需重编）；现有调用与输出不变。
- 单测：`go2cpp_json_test_plugins`（`tests/json/test_plugins.cpp`，6 组用例）。

## 4.2 SAX / 流式 NDJSON（S3a-4）

`json/sax.hpp`（header-only，250 行）提供不建 DOM 的回调式解析，用于日志/导出等大文件场景：
常驻内存只与「嵌套深度 + 单个字符串长度」有关，与输入总量无关。

```cpp
#include "go2cpp/json/sax.hpp"

struct Count : go2cpp::json::SaxHandler {
  void on_key(std::string_view) override { ++keys; }
  std::size_t keys = 0;
};

Count count;
std::string error;
go2cpp::json::ParseNdjson(std::cin, count, go2cpp::json::kDefaultNdjsonLineBytes, &error);
```

- `SaxHandler`：`on_start_object/on_end_object/on_start_array/on_end_array/on_key/on_string/
  on_integer/on_number/on_bool/on_null` 全虚函数；`NullSaxHandler` 为全空实现；
- `ParseSax(input, handler, error)`：单遍扫描、不建 DOM；失败返回 false + `line L column C: reason`。
  回调 view 只在本次回调内有效（转义串指向内部复用缓冲，无转义串指向输入）；
- `ParseNdjson(in, handler, max_line_bytes, error)`：逐行读取（空行跳过、CRLF 兼容），
  单行上限默认 `kDefaultNdjsonLineBytes` = 1 MiB，超限报错；缓冲区只保留单行，内存有界；
- 深度上限固定 `kSaxMaxDepth` = 1024（与 `ParserConfig::max_depth` 默认值一致）；
- 单测 `go2cpp_json_test_sax`（6 组：回调序列/嵌套/错误路径/NDJSON/单行超限/10 万行内存）；
  示例 `examples/json/sax_stream_demo.cpp`（统计记录数/key 数/最大深度）。

## 5 已知限制

1. **DOM 架构**：解析需建树，相对 simdjson 的 on-demand/SAX 路径有架构性差距
   （1 MB 解析：对 Go 2.69x、对 nlohmann 1.39x、对 simdjson 0.09x，历史数字见
   `docs/perf/bench-json-vs-industry.md`）。**2026-11-28 S3a-3 同窗口复测（HEAD `b69f436`）**：
   对 RapidJSON 1.1.0 解析 **0.330x（77 B）/ 0.671x（1 MB）**、序列化 **1.460x / 1.287x**
   （口径=本项目÷对标），四项均 ≤2x；见 `docs/reports/split/json-perf-2026-11-28.md`。
2. **数字契约**：超出 `int64`/`double` 的字面量进 `Decimal`；精度/范围规则见
   `docs/json-number-contract.md`，不要假设所有数字都能无损转 `double`。
3. **默认深度上限 1024**（`ParserConfig::max_depth`），超限按解析错误返回，避免恶意深嵌套爆栈。
4. **默认不允许尾逗号**；需要时显式设置 `ParserConfig::allow_trailing_comma`。
5. **标准 JSON 子集**：无注释、无 `NaN/Infinity`（与 RFC 8259 一致）。
6. 历史验收称全量 sanitizer 0 报告；本轮审计只在 KInline 上复跑 ASan/UBSan，json 未在
   当前 HEAD 重新跑 sanitizer（见 `docs/reports/t3/module-audit-data.md` §6）。

## 6 测试与验证

- `go2cpp_json_test_json_parser`：**27,634 checks / 98 ms / PASS**；
- `json_test_stream`：**184 checks PASS**（单跑稳定；跑批环境有已知 flaky 记录）；
- `go2cpp_json_test_plugins`：6 组插件用例 PASS（默认/自定义 codec、压缩、分配器、Document 接入、类型注册）；
- `go2cpp_json_test_sax`：6 组用例 PASS（含 10 万行 NDJSON 的 VmRSS 增长 0 KiB，内存有界）；
- 边界覆盖：深嵌套、错误路径、数字契约、扫描器专项（`tests/json/`，21 个文件）。

## 7 相关文档

- 数字契约：`docs/json-number-contract.md`
- 性能对照：`docs/perf/bench-json-vs-industry.md`
- 审计报告：`docs/reports/t3/module-audit-data.md`
