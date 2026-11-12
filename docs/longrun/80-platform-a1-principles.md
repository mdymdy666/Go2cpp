# A1 跨平台原则（用户 2026-11-12 提醒）

> 用户原话要点：跨平台工作**最好依赖已经彻底完成的通用跨平台组件**，以此减少维护成本。

## 1. 依赖顺序（必须遵守）

```
platform/（最底层，双平台已验证）
  → 模块级抽象（network/、os/、concurrency/ 的公共接口）
  → 业务层（tunnel、bento、distributed、media、rpc…）
```

**禁止**：业务模块直接 `#include <unistd.h>` / `<windows.h>` / `<winsock2.h>` / `<sys/socket.h>`
或裸 `::socket/::sendto/::write`；若 `platform/` 缺能力，**先补 platform（一次）**，
不要在每处写 `#ifdef`。

## 2. 差异必须关在底层

每个跨平台模块至少一层把差异关在底层（`platform::` 封装），上层只依赖语义接口；
`#ifdef _WIN32` 只允许出现在 platform 层与「平台后端」文件里。

## 3. 合理例外

- `src/concurrency/context_backend_win32*.cpp`：fiber 上下文本来就是平台汇编，属后端；
- `src/network/socket.cpp`、`hook.cpp`：网络层自身的底层实现，允许直接调 syscall，但**必须**
  经 `platform::SocketHandle/ToNative`（禁止 int 中转）。

## 4. 已知违规（待下沉，按 ROI 排）

| 文件 | 违规 | 建议 |
|---|---|---|
| `src/tunnel/net.cpp` | 裸 `unistd.h`/socket 调用 | 改走 `platform::` + `network::Socket` |
| `src/bento/net/tcp_transport.cpp`、`command.cpp`、`link.cpp` | 裸 syscall | 同上 |
| `src/distributed/metadata_store.cpp`、`coordinator_snapshot.cpp` | 裸 POSIX 文件 IO | 用 `platform::` 文件封装（已有 `AtomicFile`） |
| `src/network/http.cpp`、`sse.cpp`、`hook.cpp` | 裸 include | 收敛到 `socket.cpp` 一层 |

## 5. 新增跨平台代码的验收

1. 业务层零平台头（`grep -rln '#include <windows.h>\|<unistd.h>' src/<module> --include='*.cpp'` 应为空）；
2. Windows 全量构建 0 错误（`docs/reports/windows-build-a1.md` 的验收命令）；
3. 能力位显式：平台不支持 → 返回 `kPlatformUnsupported`，**禁止静默成功或默认降级**。
