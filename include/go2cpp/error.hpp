#pragma once

/**
 * @file error.hpp
 * @brief 公共错误入口：Go 风格错误值层 + 带类型链的错误体系。
 *
 * @details 两条错误通道，职责不同，`ErrorPtr` 是**不同** C++ 类型：
 *
 * 1. **Go 风格错误值层**（`go2cpp/error/legacy.hpp`，命名空间 `go2cpp`）：
 *    `go2cpp::Error` / `ErrorPtr` / `NewError` / `Wrap` / `Join` /
 *    `Is` / `As` / `errors::*`。全项目既有模块的返回类型，只承载文本与
 *    原因链；`Is` 按对象身份匹配，`WalkErrors` 返回 `bool`。
 *
 * 2. **类型链错误体系**（`go2cpp/error/`，命名空间 `go2cpp::error`）：
 *    - `ErrorCode`：16 种稳定语义码（对齐 gRPC，含 `kWrappedError`）；
 *    - `Error`：在文本与原因之外增加 `TypeName()` / `ParentTypeName()` /
 *      `InheritanceDepth()` / `IsA()` / `Is()` 的类型链能力；
 *    - `StringError` / `ArgumentError` / `IOError` / `TimeoutError` /
 *      `NotFoundError` / `FileNotFoundError` / `PermissionError` /
 *      `WrappedError` / `JoinError`：带真实继承关系的常用错误类型；
 *    - `Registry`：`类型名 -> 工厂/父类型/深度` 反射表 + 动态错误码表；
 *    - `errors::*`：与 Go 风格层同名对齐的薄封装（保持类型链语义）。
 *
 * 需要按名字创建错误、按错误码分类、或判断“是不是某种错误”时用第 2 套；
 * 只需要一条文本错误、且要与既有模块签名保持一致时用第 1 套。
 *
 * ## 快速上手
 *
 * ```cpp
 * #include "go2cpp/error.hpp"
 *
 * // 类型链判断：TimeoutError 是 IOError 的后代
 * const auto err = go2cpp::error::MakeError<go2cpp::error::TimeoutError>("read timed out");
 * assert(err->IsA("go2cpp.IOError"));
 *
 * // 按名字创建 + 按码查类型
 * auto& registry = go2cpp::error::Registry::Instance();
 * const auto created = registry.Create("go2cpp.NotFoundError");
 * ```
 *
 * @note 两套 `ErrorPtr` 不是同一类型：`go2cpp::ErrorPtr` 与
 *       `go2cpp::error::ErrorPtr` 互不隐式转换。跨层时按文本显式叶子化：
 *       `go2cpp::error::NewError(go2cpp::ErrorMessage(err))`。
 *       原来的 `error/compat.hpp` 桥接层（旧↔新错误对象互转）已删除：
 *       桥接层只会让两套类型长期并存，跨界调用点改为显式叶子化。
 *
 * @author go2cpp contributors
 * @date 2026-10-30
 * @copyright MIT License
 */

// Go 风格错误值层（原 `go2cpp/tools/` 下的错误头，2026-11 迁入 error/）。
#include "go2cpp/error/legacy.hpp"

// 类型链错误体系：错误码 → 核心类型 → 注册表。
#include "go2cpp/error/code.hpp"
#include "go2cpp/error/error.hpp"
#include "go2cpp/error/registry.hpp"
