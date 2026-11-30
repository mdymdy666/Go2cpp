# net-standalone：S4 第四个（最大闭包）模块复制报告

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 日期：2026-11-28
- 真树：`/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `182643b`
- 产出：`/UserData/CodexWorkSpace/net-standalone/`（新建，独立可编译项目）

## 1. 结论

**完成**：干净目录 cmake + build + ctest + examples 全绿；闭包为
network + concurrency（调度器/Fiber）+ error + platform。

## 2. 闭包裁剪

- **保留**：network 的 address / address_resolve / byte_array / framing /
  endian / socket / io / io_backend / fd_manager / socket_debug（+ 轻量 hook）；
  concurrency 的 scheduler / fiber / context / context_backend /
  parking_condition / timer / thread_policy / sync / fiber_local 与
  core 原语（futex_mutex / parking_condition / timer）；
  error（error.hpp / code / error_local / error_scope / error_fiber）与
  `legacy.cpp`（NewError/Is/As）；platform 全套；logging/log.cpp（LoggerManager）。
- **剔除**：http / http2 / http3 / quic / websocket / sse / bufio_socket /
  socket_stream 等应用协议；channel / future / select / coroutine 等非调度必需
  concurrency 组件；debug 的 CLI/server/dump/breakpoints 运维设施（只留
  event ring 与 resource 记账）；hook 的 3057 行系统调用拦截层。
- **头文件按依赖裁剪**：137 → 53（CMake `.d` 依赖集合，未使用头全部删除）。

## 3. 项目结构

```
net-standalone/
├── include/net/{network,concurrency,error,platform,debug,config,hash,logging,detail,core}/
├── src/net/{*.cpp, concurrency/, platform/, error/legacy.cpp, logging/log.cpp}
├── tests/test_{address,byte_array,framing,socket,mixed}.cpp
├── examples/{tcp_echo,udp_echo,protocol_parse}.cpp
├── docs/{README,API,GUIDE}.md
├── CMakeLists.txt / PROGRESS.md / README.md
```

## 4. 验证（命令 + 数字）

- `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release`：OK
- `cmake --build build -j16`：`BUILD_OK`，生成 `libnet.a`
- `ctest --test-dir build --output-on-failure`：**5/5 passed, 0 failed**
  （address / byte_array / framing / socket / mixed，总耗时 0.07s）
- 示例（退出码全 0）：
  - `tcp_echo`：`listening on 127.0.0.1:35411` → 回显 25 字节 → `tcp_echo: OK`
  - `udp_echo`：`receiver got 15 bytes from 127.0.0.1:37141` → `udp_echo: OK`
  - `protocol_parse`：`decoded=3 failed=0 remaining_buffer=0`
- 裁剪检查：`#include "go2cpp/` = **0**（include/src/tests/examples 全量 grep）。

## 5. 未做与理由

1. **未移植原 `tests/network` 的 hook/http2/sse/rpc/tunnel 用例**：任务明确排除
   依赖 rpc/tunnel/hook 的测试；闭包外模块不可用。
2. **Windows 未验证**：`context_backend_win32*.cpp`、`ctx_switch_win64.asm`
   未复制（项目只在 WSL2 Linux 验证；platform 保留 Win32 条件编译）。
3. **命名空间未完全归并到四命名空间**：调度器内部辅助层仍是
   `go2cpp::debug/config/hash/logging/detail/core/scheduler`，`socket` 仍用
   `go2cpp::hook::mark_system_nonblocking`。它们是闭包内代码（不是外部依赖），
   但严格按「仅 network/concurrency/error/platform」口径仍需一轮别名归并。

## 6. 风险与回滚

- 风险：concurrency 调度器全套带入使体积达 2.4MB（相对 net 核心）；
  `sync.cpp` 等未被 net 直接调用但被 scheduler 链接进来，属闭包必要成本。
- 回滚：`net-standalone` 为独立目录，删除即回滚；主仓仅新增两份
  `docs/reports/split/` 报告，无源码改动。

## 7. 下一步

1. 归并 `go2cpp::debug/config/hash/logging/detail/core/scheduler` 到
   `go2cpp::concurrency::*` 并加 `namespace` 别名，使闭包外 `go2cpp::` 严格为 0。
2. 补 `bench/`：Socket 吞吐（TCP/UDP）与 Framer 分帧成本基准。
