# json 模块依赖分析（S3a · 只读）

- 真树：`/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
- 分支/HEAD：`feat/isolated` @ `d0218f1`；工作树仅未跟踪 `scripts/run_tunnel_pair.py`
- 范围：`src/json/`（8 个 .cpp）+ `include/go2cpp/json/`（19 个头，含 kstd 2 个）+ 转发头 `include/go2cpp/json.hpp`
- 规模：json 合计 **9,009 行**；外部头 **3 个**、外部命名空间 **1 个**（`reflect`），另有根命名空间兼容层 `Error`/`ErrorPtr`
- 结论：依赖极轻，**json + error 最小集**即可独立编译；reflect 可降为适配层。

## 1. 头文件依赖

> 任务原命令 `grep -v '/json/'` 会把 `src/json/...` 整行一起过滤，实测输出 **0 行**（假阴性）；下表按「include 目标不以 `go2cpp/json/` 开头」重算。

| 外部头 | 次数 | 引用文件（file:line） |
|---|---|---|
| `go2cpp/error/legacy.hpp` | 8 | json/error.hpp:22、view.hpp:39、core/decimal.hpp:35、core/conversion.hpp:39、stream.hpp:52、value.hpp:56、reader.hpp:21、parser.hpp:60 |
| `go2cpp/reflect/type.hpp` | 3 | core/conversion.hpp:40、value.hpp:57、reader.hpp:22 |
| `go2cpp/platform/compiler.hpp` | 1 | core/conversion.cpp:17（只用 `GO2CPP_CC_GCC`/`GO2CPP_CC_MSVC_SYNTAX`） |

- 无 container/logging/net/simd 模块依赖；SIMD 由 `src/json/scan.cpp`、`json/parser.hpp` 直接 `#include <immintrin.h>|<emmintrin.h>` 内联，不依赖 `go2cpp/simd`。
- `include/go2cpp/json.hpp` 仅转发 6 个 json 头（document/json_build/parser/value/view/writer），零外部依赖。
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
| `go2cpp::reflect::TypeId` | core/conversion.hpp:80/91/99/113、reader.hpp:30/88、conversion.cpp 转换表 | 转换表键 / Reader 计划 |
| `kUnknownType`/`kBoolType`/`kInt32Type`/`kDoubleType`/`kStringType`/`kFirstDynamicType` | conversion.cpp:272/281-285/330/334、reader.cpp:94 | 内建类型 id |
| `go2cpp::reflect::TypeIdOf<T>()` | document.hpp:833 | 模板读取入口 |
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
| H3 | `reflect::TypeId` | conversion.hpp 4 个公开函数 + `Reader::Plan` 字段 |
| H4 | `reflect` 6 个常量 | 转换表初始化（conversion.cpp:281-285）、Reader 默认值（reader.hpp:30） |
| H5 | `reflect::TypeIdOf<T>` | document.hpp:833 模板读取 API |
| H6 | `GO2CPP_CC_GCC`/`_MSVC_SYNTAX` | conversion.cpp:100 预处理分支 |

## 6. 风险

1. **公共签名泄漏**：`TypeId` 在公开函数与 `Reader::Plan`，不能简单替换；需 `using TypeId = std::uint32_t` + 常量迁移，并与 `field.hpp`/reflect 适配层保持一致（**需编译验证**）。
2. **Error 虚表**：内联版若漏 `UnwrapAll` 定义，上层（`errors::Wrap`/日志）链接会失败；json 内部不调用，但独立项目暴露 `ErrorPtr` 后可能踩。
3. **MSVC 分支**：`GO2CPP_CC_MSVC_SYNTAX` 替换为 `_MSC_VER` 判断需在 Windows 验证（**需编译验证**）。
4. **命令陷阱**：任务给的 `grep -v '/json/'` 假阴性已证实，照抄会误判「零依赖」。
5. **范围外**：`include/go2cpp/json.hpp` 与 tests/examples 未统计；`json/plugins.hpp` 尚未落地（计划中）。

## 7. 切割顺序（建议）

1. **先 error**：复制 `Error`/`ErrorPtr` 最小集 → 独立编译最小用例（构造 `JsonError` + `Message()`）。
2. **再 reflect 适配层**：在**主项目**内新增 `json/type_id.hpp`，把 `reflect::` 收敛为 `json::TypeId`（遵守 P2「先主项目改」），跑 json 测试。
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
```

---
*只读分析，未构建、未跑测试；标注「需编译验证」的项留待 S3b 编译确认。*
