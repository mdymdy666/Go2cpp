# standalone 冲突实证与 import 方案（2026-11-28）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 用户担忧：「如果这些 standalone 一起引入，会导致冲突，那么是否要做一个类似 import 模块来完成 C++ 版本的包导入功能减少冲突」。
> 本文用实测回答：**冲突确实存在**，并给出 C++ 生态的三种标准解法与推荐。

## 1. 实证（已复现）

### 1.1 两两组合：json + hash → 无冲突
```
g++ -std=c++17 combo_empty.cpp -o combo \
  -Wl,--whole-archive json-standalone/build/libjson.a hash-standalone/build/libhash.a -Wl,--no-whole-archive
→ 链接成功（rc=0）
```
原因：json 库只导出 `go2cpp::json::*`，hash 只导出 `go2cpp::hash::*`；两者的 error 最小集是 **header-only inline**（无外部符号）。

### 1.2 五个库全量：**冲突复现**
```
ld: libnet.a(legacy.cpp.o): multiple definition of `go2cpp::NewError(...)`;
    liberror.a(legacy.cpp.o): first defined here
ld: libnet.a(legacy.cpp.o): multiple definition of `go2cpp::Wrap(...)`
ld: libnet.a(legacy.cpp.o): multiple definition of `go2cpp::Unwrap(...)`
ld: libnet.a(legacy.cpp.o): multiple definition of `go2cpp::UnwrapAll(...)`
ld: libnet.a(legacy.cpp.o): multiple definition of `go2cpp::ErrorMessage(...)`
ld: libnet.a(legacy.cpp.o): multiple definition of `go2cpp::WrappedError::Message()`
ld: libnet.a(legacy.cpp.o): multiple definition of `go2cpp::Error::UnwrapAll()`
ld: libnet.a(legacy.cpp.o): multiple definition of `go2cpp::JoinError::*`
→ 链接失败（所有 go2cpp:: 全局函数/类成员重复）
```
**根因**：`error/legacy.cpp` 是**非 inline 实现**，被复制进 `liberror.a` 与 `libnet.a`（net 的闭包含 error 全套）。同理，frame/net/concurrency 内嵌的 `debug/platform/sync` 实现也可能重复（本次只暴露 legacy，因其余多为 header-only/inline）。

**结论**：用户担忧**成立**——「复制闭包」策略在**多项目共存**时必然 ODR 冲突。

## 2. 三种标准解法（C++ 生态，无需自研 import）

| # | 方案 | 原理 | 优点 | 缺点 | 成本 |
|---|---|---|---|---|---|
| **A** | **header-only inline 化** | 把 `legacy.cpp` 等非 inline 实现改为 `inline`（头文件），ODR 允许跨 TU 合并 | 零构建系统改动；5 库可共存 | 编译时间/代码膨胀；部分实现（全局状态）不适合 inline | 低（1–2 天） |
| **B** | **共享 core 包** | 抽 `go2cpp-core`（error/platform/debug/sync 唯一实现），各 standalone **find_package 依赖**而非复制 | 根治；一份实现；版本可管理 | 需 CMake package + 依赖管理；各 standalone 需 CMake 改造 | 中（3–5 天） |
| **C** | **C++20 modules（import）** | `export module go2cpp.json; import go2cpp.core;` | 语言级隔离；无 ODR 问题；编译加速 | 需 C++20 + 编译器/CMake 支持；生态未成熟 | 高（重写头文件结构） |
| **D** | （不推荐）`--allow-multiple-definition` | 链接器取第一个 | 一条命令 | ODR 未定义行为；调试困难 | 极低但**埋雷** |

**推荐路线**：
1. **立即（今天）**：方案 A 的**最小版**——把 `legacy.cpp` 的 8 个符号改为 `inline`（放头文件），让 5 库可共存；同时给 `frame/net/concurrency` 的重复实现做同样处理（先用 `nm` 找出所有重复 `T` 符号）。
2. **短期（1 周内）**：方案 B——建 `go2cpp-core`（error/platform/debug/sync 最小公分母）+ `find_package(go2cpp-core)`，各 standalone 的 CMake 改为依赖 core；这是**真正减少冲突**的正解。
3. **长期（可选）**：若项目升级 C++20，评估方案 C（modules）；不建议在 C++17 下自研 import 机制（无语言支持，只能模拟，收益低于 A/B）。

## 3. 与「import 模块」的关系

用户问「做类似 import 的模块」——C++ 里对应的标准机制就是 **C++20 modules**（`import`/`export module`），但它需要：
- 编译器：GCC 14+ / Clang 16+ / MSVC 19.28+（当前 MinGW 13.2 / GCC 13.3 **不完全支持**）；
- CMake 3.28+ 的 `CXX_MODULES` 支持；
- 头文件改 `export module` 结构（大改）。

因此**不建议自研**；方案 A（inline 化，ODR 合并）+ 方案 B（共享 core 包）是当前 C++17 + GCC13 下的**等价效果且成本可控**的路径。

## 4. 待办（本轮已派）

| # | 任务 | 状态 |
|---|---|---|
| 1 | 扫描 5 库的重复 `T` 符号清单（`nm` 对比，产出 `symbol-conflicts.md`） | 待做 |
| 2 | `legacy.cpp` 8 符号 inline 化 → 5 库全量 whole-archive 链接成功 | 待做 |
| 3 | `frame/net/concurrency` 重复实现同样处理 | 待做 |
| 4 | 中期：`go2cpp-core` 包设计（error/platform/debug/sync） | 记入 plan |
