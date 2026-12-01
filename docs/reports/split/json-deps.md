# json 模块依赖分析（S3a · 只读）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树：`/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
- 分支/HEAD：`feat/isolated` @ `d0218f1`；工作树仅未跟踪 `scripts/run_tunnel_pair.py`
- 范围：`src/json/`（8 个 .cpp）+ `include/go2cpp/json/`（19 个头，含 kstd 2 个）+ 转发头 `include/go2cpp/json.hpp`
- 规模：json 合计 **9,009 行**；外部头 **3 个**、外部命名空间 **1 个**（`reflect`），另有根命名空间兼容层 `Error`/`ErrorPtr`
- 结论：依赖极轻，**json + error 最小集**即可独立编译；reflect 可降为适配层。

## 0. S3a 落地状态（2026-11-28）

> **TypeId 适配已在主项目落地**（P2：切割前先在主项目改）。
>
> - 新增 `include/go2cpp/json/type_id.hpp`：**弱适配**——`__has_include(<go2cpp/reflect/type.hpp>)` 成立时
>   `using TypeId = go2cpp::reflect::TypeId` 并转发 10 个常量与 `TypeIdOf<T>()`；不成立时退回
>   `std::uint32_t` + 固定常量（`TypeIdOf<T>()` 退化为 `kUnknownType`）。`static_assert` 钉死 0..8/16 的数值，
>   内置 id 若被重排会编译期失败。
> - json 的 3 处 `#include "go2cpp/reflect/type.hpp"`（conversion.hpp / value.hpp / reader.hpp）已全部收敛到
>   `json/type_id.hpp`；`grep -rn 'reflect::' include/go2cpp/json src/json` 只剩适配层内部。
> - 公开 API：`core::RegisterConverter`×2 / `core::FindConverter` / `core::Convert` 与 `FieldRule::type_id`、
>   `Reader::ColumnPlan::type_id` 全部改用 `json::TypeId`。**类型别名等价（`std::uint32_t`），签名与 ABI 不变**；
>   `document.hpp` 的 `TypeIdOf<T>()` 改为经适配层转发，模板语义不变。
> - 验证记录见 §9。

> **S3a-2 插件点已落地（2026-11-28）**：新增 `include/go2cpp/json/plugins.hpp`（header-only，
> `IJsonCodec` / `ICompressor` / `IAllocator` / `TypeRegistry` + `PluginRegistry`），只依赖标准库与
> `escape.hpp`；zlib/zstd 只作为使用方适配器，**不新增任何链接依赖**。接入点：
> `WriterOptions::codec`（writer 字符串转义）、`Document::SetAllocator()`（池 arena）。
> 单测 `go2cpp_json_test_plugins` 6 组 PASS；验证记录见 §9。

> **S3a-4 SAX/NDJSON 已落地（2026-11-28）**：新增 `include/go2cpp/json/sax.hpp`（header-only，250 行；
> `SaxHandler` / `NullSaxHandler` / `ParseSax` / `ParseNdjson`）与 `tests/json/test_sax.cpp`、
> `examples/json/sax_stream_demo.cpp`。只 include 标准库（`<charconv>/<cmath>/<cstddef>/<cstdint>/
> <cstdlib>/<cstring>/<istream>/<string>/<string_view>`），**外部头 0、链接依赖 0 新增**；
> 不触碰 DOM API，`go2cpp_json` 源文件列表不变。

## 1. 头文件依赖

> 任务原命令 `grep -v '/json/'` 会把 `src/json/...` 整行一起过滤，实测输出 **0 行**（假阴性）；下表按「include 目标不以 `go2cpp/json/` 开头」重算。

| 外部头 | 次数 | 引用文件（file:line） |
|---|---|---|
| `go2cpp/error/legacy.hpp` | 8 | json/error.hpp:22、view.hpp:39、core/decimal.hpp:35、core/conversion.hpp:39、stream.hpp:52、value.hpp:56、reader.hpp:21、parser.hpp:60 |
| `go2cpp/reflect/type.hpp` | **0**（S3a 后） | 直接 include 已清零；仅 `json/type_id.hpp` 适配层内部按 `__has_include` 间接引入 |
| `go2cpp/json/type_id.hpp`（模块内适配层） | 3 | core/conversion.hpp:40、value.hpp:57、reader.hpp:22 |
| `go2cpp/platform/compiler.hpp` | 1 | core/conversion.cpp:17（只用 `GO2CPP_CC_GCC`/`GO2CPP_CC_MSVC_SYNTAX`） |

- 无 container/logging/net/simd 模块依赖；SIMD 由 `src/json/scan.cpp`、`json/parser.hpp` 直接 `#include <immintrin.h>|<emmintrin.h>` 内联，不依赖 `go2cpp/simd`。
- `include/go2cpp/json.hpp` 仅转发 6 个 json 头（document/json_build/parser/value/view/writer），零外部依赖。
- S3a-4 的 `json/sax.hpp` 只含标准库头，未增加上表任何外部依赖。
- 其余 include 全是标准库 + 模块内相对头；`go2cpp::KInlineStack` 定义在 `json/kstd/k_inline_stack.hpp:43`（模块内，非外部）。

## 2. 符号依赖

### 2.1 命名空间

| 命名空间 | 命中 | 说明 |
|---|---|---|
| `go2cpp::json`（含 `::core`/`::detail`） | 56 | 模块自身，非依赖 |
| `go2cpp::reflect` | 2 处显式限定 + 若干 `reflect::` 短名 | 仅类型 id |
| `go2cpp::error::*` | **0** | **该命名空间不存在**；错误来自 `go2cpp::` 根下的兼容层 `error/legacy.hpp` |

### 2.2 具体外部符号

| 符号 | 使用点 | 用途 |
|---|---|---|
| `go2cpp::Error`（抽象基类） | `json/error.hpp:92`、`core/decimal.hpp:64`（2 个派生类） | override `Message()` |
| `go2cpp::ErrorPtr` | 81 行次：parser.hpp 45、view.hpp 6、document.hpp 6、error.hpp 4、stream.hpp 3、reader.hpp 1、parser.cpp 7、reader.cpp 2 | API 出参 |
| `go2cpp::reflect::TypeId` | core/conversion.hpp:80/91/99/113、reader.hpp:30/88、conversion.cpp 转换表 | 转换表键 / Reader 计划；**S3a 已改为 `json::TypeId`（同类型别名，ABI 不变）** |
| `kUnknownType`/`kBoolType`/`kInt32Type`/`kDoubleType`/`kStringType`/`kFirstDynamicType` | conversion.cpp:272/281-285/330/334、reader.cpp:94 | 内建类型 id |
| `go2cpp::reflect::TypeIdOf<T>()` | document.hpp:833 | 模板读取入口；**S3a 经 `json::TypeIdOf<T>()` 转发，不直接出现 `reflect::`** |
| `GO2CPP_CC_GCC`/`GO2CPP_CC_MSVC_SYNTAX` | conversion.cpp:100-101 | `from_chars` 浮点分支选择 |

- `kDecimalType`（=9）是 json 自定义常量（conversion.hpp:52），不属于 reflect。
- 未出现：`Status`、`errors::New/Wrap/Join`、`WalkErrors`、`container::*`、`logging::*`。

## 3. 依赖分类

### 必须（核心解析/序列化必需）——2 项

1. **Error/ErrorPtr**：`JsonError`/`DecimalError` 是公共错误类型；`NewJsonError` 在 parser.cpp:93/99/107 构造；API 以 `ErrorPtr&` 出参。去掉即破坏错误契约与全部解析失败路径。
2. **GO2CPP_CC_* 宏**：仅 conversion.cpp:100 一处；去掉会编译失败（除非换等价标准判断）。

### 可选（仅某些特性）——1 项
- **reflect::TypeId 家族**：只服务类型注册/模板转换（document.hpp:833 `TypeIdOf<T>`、conversion.cpp 转换表、reader.hpp `Plan::type_id`）。纯 DOM/SAX 解析与 writer 序列化不用。但 `TypeId` 出现在 4 个公开函数签名 + `Reader::Plan` 公共字段，不能直接删（见风险）。

### 可内联（≤200 行）——3 项
| 项 | 现状 | 内联代价 |
|---|---|---|
| `Error` + `ErrorPtr` | legacy.hpp 376 行 + legacy.cpp 415 行；json 只用 `Message()`/析构/`ErrorPtr`，不用 `WrappedError`/`JoinError`/`errors::*`/`WalkErrors` | **40–60 行**（含默认 `UnwrapAll` 空实现）；注意 `Error::UnwrapAll` 现为非 inline（legacy.cpp:75），内联版须自带定义 |
| `reflect::TypeId` 适配 | type.hpp 290 行；json 只需 `uint32_t` + 5 个常量 + `TypeIdOf` 的 `TypeTraits`/`FieldList`/`ReflectMeta` 简化 | **80–120 行**（新建 `json/type_id.hpp`） |
| `platform/compiler.hpp` | 整头只为 2 个宏 | **1–2 行** `#if defined(__GNUC__)` |

### 可去掉（仅日志/诊断）——0 项：json 无 logging/metrics/诊断专用外部调用，无可直接删除项。

## 4. 闭包建议（按 module-split-plan P1 表）

**推荐：json + error 最小集 + reflect 适配层（非整模块）**

| 方案 | 组成 | 估算行数 |
|---|---|---|
| **A 最小闭包（推荐）** | json 全量 9,009 + 内联 Error 60 + TypeId 适配 110 + 宏 2 | **≈ 9,180**（含注释；纯代码约 5,500–6,000） |
| B 按 P1 表整模块剪 | json + error/legacy.hpp+legacy.cpp（791）+ reflect/type.hpp（290） | ≈ 10,090（需再裁 legacy 的 Wrapped/Join 才到 ~150 行） |
| C 纯核心（去 reflect） | 去 conversion 类型注册 + document 模板读取 + reader TypeId | 须改公共 API，**不建议** |

- 与 P1 表一致：`json` 带 `error`（必需）+ `reflect`（可选最小集）。
- 时间紧时先做 B（整块复制再裁）最稳；A 改动小但需先落适配层。

## 5. 硬依赖清单（去掉会破坏 API）

| # | 符号 | 破坏面 |
|---|---|---|
| H1 | `go2cpp::Error` | `JsonError`/`DecimalError` 基类；去掉则错误无法构造/捕获 |
| H2 | `go2cpp::ErrorPtr` | 81 行次签名（parser.hpp 45、view/document 各 6、stream 3…），删则整条错误链 API 崩 |
| H3 | `reflect::TypeId` | conversion.hpp 4 个公开函数 + `Reader::Plan` 字段；**S3a 已保留为 `json::TypeId` 等价别名** |
| H4 | `reflect` 6 个常量 | 转换表初始化（conversion.cpp:281-285）、Reader 默认值（reader.hpp:30） |
| H5 | `reflect::TypeIdOf<T>` | document.hpp:833 模板读取 API；**S3a 经 `json/type_id.hpp` 转发** |
| H6 | `GO2CPP_CC_GCC`/`_MSVC_SYNTAX` | conversion.cpp:100 预处理分支 |

## 6. 风险

1. **公共签名泄漏**：`TypeId` 在公开函数与 `Reader::Plan`，不能简单替换；需 `using TypeId = std::uint32_t` + 常量迁移，并与 `field.hpp`/reflect 适配层保持一致（**需编译验证**）。
2. **Error 虚表**：内联版若漏 `UnwrapAll` 定义，上层（`errors::Wrap`/日志）链接会失败；json 内部不调用，但独立项目暴露 `ErrorPtr` 后可能踩。
3. **MSVC 分支**：`GO2CPP_CC_MSVC_SYNTAX` 替换为 `_MSC_VER` 判断需在 Windows 验证（**需编译验证**）。
4. **命令陷阱**：任务给的 `grep -v '/json/'` 假阴性已证实，照抄会误判「零依赖」。
5. **范围外**：`include/go2cpp/json.hpp` 与 tests/examples 未统计；`json/plugins.hpp` 尚未落地（计划中）。

## 7. 切割顺序（建议）

1. **先 error**：复制 `Error`/`ErrorPtr` 最小集 → 独立编译最小用例（构造 `JsonError` + `Message()`）。
2. ✅ **reflect 适配层（已完成，2026-11-28）**：在**主项目**内新增 `json/type_id.hpp`，把 `reflect::` 收敛为 `json::TypeId`（遵守 P2「先主项目改」），json 测试全绿（§9）。
3. **后 json**：复制 `src/json` + `include/go2cpp/json` + `json.hpp`，改 include 前缀，独立 CMake 编 8 个 .cpp。
4. **最后去 compiler.hpp**：用 `__GNUC__`/`_MSC_VER` 判断替代。
5. **验收**：独立项目内 `grep -rn '#include "go2cpp/'` = 0、`grep -rn 'reflect::'` = 0（或仅适配层内部）；主项目 json 测试全绿。

## 8. 复跑命令（修正版）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
# 外部头（按目标过滤，避免 src/json/ 误伤）
grep -rn '^[[:space:]]*#include "go2cpp/' src/json/ include/go2cpp/json/ \
  | grep -vE '"go2cpp/json/' | sed 's/.*#include "//;s/".*//' | sort | uniq -c | sort -rn
# 外部符号
grep -rhoE 'go2cpp::[A-Za-z_][A-Za-z0-9_:]*' src/json/ include/go2cpp/json/ | sort | uniq -c | sort -rn
# 硬依赖点数
grep -rn 'ErrorPtr\|reflect::TypeId\|GO2CPP_CC_' src/json/ include/go2cpp/json/ | wc -l
# S3a 后：适配层之外不得出现 reflect::（extened::reflect 历史注释除外）
grep -rn 'reflect::' include/go2cpp/json src/json | grep -v 'json/type_id.hpp' | grep -v 'extened::reflect'
# 期望 0 行；直接 include reflect/type.hpp 也应为 0：
grep -rn '#include .go2cpp/reflect/type.hpp' include/go2cpp/json src/json | wc -l
```

---
*只读分析注记（S3a 初始）：第 2 步 TypeId 适配已于 2026-11-28 在主项目落地并验证，见 §0 / §9。*

## 9. S3a 验证记录（2026-11-28）
### S3a-2 插件点验证（2026-11-28）

- 新增 `include/go2cpp/json/plugins.hpp`（header-only，约 300 行）与 `tests/json/test_plugins.cpp`
  （6 组用例：标准/自定义 codec、压缩、分配器、`Document` 接入、`TypeRegistry`）；
- `cmake/Go2CppTests.cmake` 的 `GO2CPP_JSON_TEST_CASES` 加入 `test_plugins`（仅注册，未改其它模块）；
- 接入点：`src/json/writer.cpp`（显式 `WriterOptions::codec` 优先，其次 `PluginRegistry` 默认）、
  `include/go2cpp/json/document.hpp`（`SetAllocator` + `GrowPools` RAII 释放，内联 arena 旁路）；
- 依赖：`plugins.hpp` 只 include 标准库 + `escape.hpp`，外部头 / 链接依赖**零新增**；
- 验证：独立 `.build-s3a2`（`-DGO2CPP_BUILD_TESTS=ON`）构建 + `ctest -R json` 全绿（见交付记录）。


- HEAD：`b6fde7d`（`feat/isolated`）；本轮改动仅 json 适配相关 + 未跟踪的 `scripts/run_tunnel_pair.py`（他人）。
- 构建目录：`.build-s3a`（独立；**未触碰** `.build-p204`）：
  - `cmake -S . -B .build-s3a -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON`
  - `ninja -C .build-s3a go2cpp_tests` → **251 目标，0 error**，全量测试二进制链接成功（证明其它模块使用 json 头无回归）。
  - `ninja -C .build-s3a <20 个 go2cpp_json_test_*>` → **40 目标，0 error**。
- 测试：`ctest -R json --output-on-failure` → **20/20 Passed，0 failed，1.05 s**。
- `GO2CPP_TEST_FILTER=json ./go2cpp_tests` → 「未匹配任何测试模块」；json 用例是独立可执行文件，不在
  `go2cpp_tests` 巨型二进制内，该入口对本模块不适用。
- 编译期守卫：包含全部 json 头的冒烟 TU（`-Iinclude -std=c++17 -fsyntax-only`）通过；
  `static_assert(std::is_same<json::TypeId, reflect::TypeId>)` 与 `static_assert(json::TypeId == uint32_t)` 均成立。
- 变异：在 `/tmp` 副本上把 `using TypeId = go2cpp::reflect::TypeId;` 改为 `std::uint64_t` →
  编译期红（`error: static assertion failed: json::TypeId 必须与 reflect::TypeId 同底层类型（std::uint32_t），ABI 不变`）；
  恢复后编译绿（exit 0）。变异未触碰真树。
- 残留检查：`grep -rn 'reflect::' include/go2cpp/json src/json` 仅命中 `json/type_id.hpp`（适配层内部）；
  json 内直接 `#include "go2cpp/reflect/type.hpp"` 为 **0**。
- 未跑：全量 336 用例 ctest（按分工由父 agent 在 `.build-p204` 执行）；本轮只验证 json 套件 + 全量编译。
