# 上游与依赖清单

## Go bootstrap 基线（Go 1.4.3）

为了复刻 Go 最初的非自举实现，项目另外保存了官方 Go 1.4.3 源码归档：

- 官方下载：`https://go.dev/dl/go1.4.3.src.tar.gz`
- 本地归档：`third_party/go1.4.3.src.tar.gz`
- SHA-256：`9947fc705b0b841b5938c48b22dc33e9647ec0752bae66e50278df4f23f64959`
- 完整展开：`third_party/go1.4.3-full/`（本地只读，已加入 `.gitignore`）

Go 1.4.3 仍然包含 C/汇编启动链：`src/runtime/proc.c`、
`src/runtime/panic.c`、`src/runtime/malloc.c`，以及 `src/cmd/` 下的 C 编译器实现。
Go 1.5 发布后才完成用 Go 重写编译器和 runtime 的自举转换。因此 GMP、栈、
调度和 panic/defer 的底层复刻应优先阅读 Go 1.4.3；Go 1.23 仅用于当前语义和
后续 API 对照。Go 1.4.3 尚未包含标准库 `context` 包，Context 对照必须使用
后续 Go 版本的 `src/context/context.go`。

## Go 上游参考

本项目按 Go `go1.23.0` 设计，仓库为
`https://go.googlesource.com/go`，固定 commit：
`6885bad7dd86880be6929c02085e5c7a67ff2887`。源码归档地址为
`https://go.dev/dl/go1.23.0.src.tar.gz`，SHA-256 为
`42b7a8e80d805daa03022ed3fde4321d4c3bf2c990a144165d01eeecd6f699c6`。
上游许可证为 BSD-3-Clause，原始 `LICENSE` 保留在
`third_party/go1.23.0/LICENSE`。参考文件只用于研究，不加入任何 CMake target，
第三方源码与许可证原文不翻译、不修改。

归档文件因体积较大被 Git 忽略；可在仓库根目录执行：

```sh
cd third_party/go-reference && sha256sum -c SHA256SUMS
```

## 第三方 C++ 依赖：nlohmann/json（JSON 薄封装）

- 项目：`https://github.com/nlohmann/json`
- 版本：**v3.11.3** 单头文件（`single_include/nlohmann/json.hpp`，919,975 字节）
- 许可证：MIT（文件头 `SPDX-License-Identifier: MIT`）；本地副本未做任何修改
- 本地位置：`third_party/nlohmann/json.hpp`
- 暴露方式：`cmake/Go2CppModules.cmake` 把 `${CMAKE_SOURCE_DIR}/third_party` 加入
  `go2cpp_runtime` 的 `BUILD_INTERFACE` 包含路径；需显式 `#include "go2cpp/json.hpp"`
- 薄封装：`include/go2cpp/tools/json.hpp`（真身，header-only）+ `include/go2cpp/json.hpp`
  （转发头），提供 `JsonScanDepth` / `ParseJson`：**在进入上游之前**做迭代深度栅栏，
  超限即返回 `ErrorPtr`，默认上限 64 层
- **为什么必须限深（128 KiB 固定 Fiber 栈上的实测，2026-10-15）**：上游 `parse()` 是
  **迭代**实现（`sax_parse_internal` 用堆上的 `std::vector<bool> states` 显式栈），
  20 万层嵌套可正常解析；但 **`dump()` 与拷贝仍是递归的**，临界深度分别约
  `1162 / 816` 层（Release）与 `609 / 185` 层（无优化）。即：深文档一旦进入程序，
  之后任意一次 dump/拷贝都会触碰 guard page，而项目没有 SIGSEGV handler，
  进程被信号杀死且**不可捕获**
- 完整实测与六个应对场景见 `example/concurrency/fiber_stack_limit_full.cpp`

## Go 能力的 C++ 替代

| Go 机制 | 本项目替代 | 明确边界 |
|---|---|---|
| GC、栈图和 Go heap ABI | `shared_ptr`、RAII、显式所有权、弱子节点 | 没有移动 GC、写屏障或 Go heap ABI |
| `morestack`、分段栈 | mmap guard-page FiberStack 与自有 x86_64 Context/Boost fallback | 栈大小固定，不提供编译器生成的栈图和异步增长 |
| `mcall`/`gogo`/`gopark` | 合作式 C++ worker 与显式 G/M/P 状态 | 没有汇编 ABI 和任意指令点抢占 |
| `sudog`、futex、netpoller | 堆等待节点、ParkingCondition、TimerService、Linux epoll | 不复刻 Go netpoller 内部 ABI |
| runtime 原子操作 | `std::atomic` 加状态转换互斥量 | 遵循 C++ 内存模型，不承诺 Go 内部顺序 |
| cgo 与内部 ABI | 无依赖，只有公共 C++ 头文件 | cgo 互操作不在范围内 |
| 编译器生成 defer/panic | 显式 RAII defer、PanicInfo、panic/recover 状态协议 | 不提供编译器级栈展开、精确 G/栈帧 recover、panic(nil) 和自动 repanic；普通 C++ 异常仍由 Fiber failure/try-catch 处理 |
| Go 定时器/取消 | 可取消 `TimerService`、Context deadline、等待节点 gate | 回调线程不会直接恢复 Fiber 栈 |

## 构建依赖

Linux x86_64 运行时链接 `Threads::Threads`，使用自有 Context 汇编；其他平台
非 Linux x86_64 构建链接 Boost.Context（最低 1.70；当前工作区验证为 1.83.0）。Linux Hook 额外使用
系统 `dl`。Boost.Context 使用 Boost Software License 1.0；Go2Cpp 不携带或修改它，
系统包许可证由部署者负责。IO 模块使用
Linux epoll/eventfd/syscall。检测到 Valgrind 头文件时会注册保护 Fiber 栈；ASan、
UBSan、TSan 仅作为独立验证配置，不能混用互相冲突的 sanitizer。

## 可替换边界

Scheduler、Fiber backend、TimerService、ContextChannel 等待后端、IOManager 和 Hook
均通过公共状态/结果契约隔离；0.x 没有稳定插件 ABI。替换实现必须保持 G/M/P
状态转换、一次性 wake claim、对象所有权、取消和 shutdown 规则。项目不依赖 Go
运行时、cgo、垃圾回收器、汇编或第三方 Sylar 代码。

## 当前 Linux x86_64 Context 后端

Linux x86_64 构建使用 `src/context_x64.S` 和 `FiberStack` 的 mmap/guard-page
实现，不再链接 Boost.Context。汇编只保存 callee-saved 寄存器、RSP/RIP 和
caller transfer；C++ 仍负责父链、resume claim、ASan/TSan 标记、stack cache
和生命周期。其他平台继续使用 Boost.Context fallback，因此安装包在这些平台
仍需要 Boost.Context。

该后端借鉴 coost/TBOX 的上下文布局，但没有复制 coost 的共享栈 memcpy、固定
8 槽调度器或 `_exit` 结束路径。它也没有 Go 式自动动态栈；Fiber 栈大小仍由
`fiber_stack_size`/`TaskOptions::stack_size` 决定，guard page 只负责检测越界。
