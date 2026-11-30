# 大任务 100：Go 项目 → C++ 转译框架（基于 Go2Cpp）

> 状态：**规划 + 调研中**（用户 2026-11-30：「这本来应该是个久远的任务，但是目前太赶了，所以现在需要一个子线的 agent 先完成一部分，先完成 go 项目结构，还有语法调研，给出转义的建议」）
> 定位：**久远任务**——本轮只做**调研 + 转译建议**，不写转译器。

## 1. 目标

把**真实 Go 项目**转译为**可编译、可运行、语义等价**的 C++ 项目，运行时基于 **Go2Cpp**
（GMP/Fiber/Channel/Context/netpoll/错误链）。

**不是**「Go 源码文本替换」，而是：
- **AST 级**转译（go/ast + go/types）；
- **语义保真**：goroutine → Fiber、chan → Channel、select → select、defer → RAII、error → Error/Wrap/Is/As；
- **工程可用**：CMake 构建、可调试、可增量转译、可回退。

## 2. 范围（阶段划分）

| 阶段 | 内容 | 状态 |
|---|---|---|
| **P0 调研**（本轮） | Go 项目结构 + 语法映射 + 转译建议 | 🔄 子线 agent |
| **P1 MVP** | 单文件（无依赖、无泛型、无反射）→ C++ | 待做 |
| **P2 多包** | 多 package + import 图 + 循环依赖检测 | 待做 |
| **P3 并发** | goroutine/channel/select/context → Go2Cpp 运行时 | 待做 |
| **P4 工具链** | CLI（`go2cpp-transpile <dir> -o <out>`）+ 增量 + 错误定位 | 待做 |
| **P5 生态** | 标准库子集（fmt/strings/os/net/http/encoding/json）+ 第三方包映射 | 待做 |

## 3. 关键设计决策（待调研确认）

| 决策点 | 选项 | 倾向 |
|---|---|---|
| **转译粒度** | 文件级 / 包级 / 项目级 | **包级**（Go 的编译单元是包） |
| **类型映射** | 结构体 → `struct`、接口 → 虚基类/`std::variant`、泛型 → 模板 | 调研后定 |
| **goroutine** | Fiber（Go2Cpp） | 已定 |
| **chan** | `Channel<T,Cap>` / `ContextChannel<T>` | 已定 |
| **error** | `go2cpp::Error`（Wrap/Is/As） | 已定 |
| **defer** | RAII（ScopeGuard） | 待定 |
| **GC** | 无 GC → 智能指针/arena/引用计数 | **最大难点** |
| **反射** | Go `reflect` → 不支持（或有限子集） | **明确不支持**（文档写死） |
| **泛型** | Go 1.18+ 泛型 → C++ 模板 | 受限支持 |
| **cgo** | 不支持 | 明确拒绝 |

## 4. 已知难点（必须在调研中量化）

1. **GC 语义**：Go 依赖 GC，C++ 无 GC——**所有权模型**是最大障碍（`*T` 到处传）；
2. **接口**：Go 的隐式接口 + 运行时类型断言 → C++ 虚函数/`std::variant`/`type_erasure`；
3. **反射**：`reflect`/`encoding/json` 的 struct tag → 需要**代码生成**或**受限支持**；
4. **goroutine 泄漏/调度**：Go 的抢占式 → Fiber 协作式（**必须显式 yield**）；
5. **标准库**：`net/http`/`database/sql` 等 → 映射到 Go2Cpp 的 bento/storage；
6. **错误处理**：`if err != nil` → C++ 异常/`Result<T>`（**选型影响巨大**）。

## 5. 验收（P0 调研）

- [ ] **Go 项目结构调研**：≥3 个真实项目（CLI/服务/库）的目录/包/依赖/构建分析；
- [ ] **Go 语法调研**：类型/接口/泛型/并发/错误/defer/反射 的**逐项映射表**；
- [ ] **转译建议**：每项「可映射 / 受限 / 不支持」+ 理由 + 工作量估计；
- [ ] **产出**：`docs/plans/task100-go2cpp-transpiler-research-2026-11-30.md`。

## 6. 与现有工作的关系

- **依赖**：Go2Cpp 的 concurrency/net/error/json/storage 是转译目标运行时；
- **复用**：Go2Cpp 已有 `go/ast` 解析能力？——**无**（需自己集成 `go/parser` 或 libclang 风格）；
- **风险**：Go 工具链（`go/parser`/`go/types`）需 **Go 环境**（本机有 Go 1.23？——查）。

## 7. TODO

- [ ] P0 调研（本轮子线 agent）
- [ ] P1 MVP（单文件转译）
- [ ] P2 多包
- [ ] P3 并发
- [ ] P4 工具链
- [ ] P5 标准库子集
