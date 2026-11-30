# FiberRuntime 迁移（架构债方案 A）：`tunnel::detail::FiberRuntime` → `concurrency::CoroutineRuntime`

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 分支 `feat/isolated`；HEAD `cd22027`（开工时 `4f0b6c6` 含 metrics 端点；迁移与首轮验证基于 `85be6b6`，期间其他 agent 推进 3 个提交，工作区另有他人未提交的 cmake/net.cpp 改动）
- 独立构建 `.build-fiber-mv`（Ninja / Release / TLS=ON / TESTS=ON），未 commit

## 迁移范围

| 文件 | 变化 | 内容 |
|---|---|---|
| `include/go2cpp/concurrency/coroutine.hpp` | 新增 580 行 | POSIX `ucontext` 实现**原样搬迁**（类名/命名空间改为 `concurrency::CoroutineRuntime`），保留 `Start/Stop/Spawn/InFiber/WaitFd/Sleep/started` 与 32 KiB 栈缓存、4 worker、fd/定时等待；文件头注明来源 tunnel T-04（621f116）与“TLS/Windows 回退由调用方处理” |
| `include/go2cpp/tunnel/server.hpp` | -505 / +10 行 | 删除原 508 行 `detail::FiberRuntime`，改为零状态派生类 `class FiberRuntime final : public concurrency::CoroutineRuntime {}` + `#include coroutine.hpp` |
| `src/concurrency/coroutine.cpp` | 不新增 | 原实现全部是头文件 inline，保持 header-only（避免新增链接边） |
| cmake | 不改 | `go2cpp_tunnel` 已 PUBLIC 链接 `go2cpp_platform`；新头只依赖 `platform/net_types.hpp` + POSIX 系统头 |

**为什么用派生类而不是 `using`**：`client.hpp:52` 对外前置声明了 `class detail::FiberRuntime;`（本次不改），`using` 别名会与类前置声明在同一 TU 冲突；派生类不增加成员，构造/析构/全部静态接口沿用基类，行为一致。`server.cpp` / `client.cpp` 零改动。

## 零回归证据（HEAD 85be6b6 + 本工作区改动）

- **构建**：`ninja -C .build-fiber-mv tunnel_server tunnel_client go2cpp_tunnel_test go2cpp_tunnel_api_test go2cpp_mux_session_test` → 63/63，0 error；concurrency 测试目标 155/155，0 error。警告仅来自其他 agent 的 `tests/tunnel/tunnel_features.inc`，与本改动无关。
- **ctest -R tunnel**：2/2 通过（`tunnel` 82.57s + `tunnel_api` 0.04s）；`-R "^tunnel$"` 另连跑 3 次均通过。首跑曾有 2 checks 失败（当时工作区含其他 agent 未提交的 `tests/tunnel` 改动，随后以 `a2819bd` 提交），迁移后的 3 次运行均全过。
- **ctest -R concurrency**：5/5 通过（`go2cpp_concurrency_api_test`、`go2cpp_concurrency_combinations`、`go2cpp_concurrency_fuzz`、`go2cpp_channel_concurrency`、`go_api_concurrency`）。
- **run_pair 明文**：`tests/tunnel/run_pair.py --build-dir .build-fiber-mv --no-curl` → PASS（GET 200，未知路径 404 透传，0.07s）。
- **官方 `tunnel_ci.py --quick`**：PASS 7 / FAIL 0 / SKIP 1（跳过 1000 线程并发），构建 0 error 0 warning、ctest -R tunnel 2/2、明文 + TLS 冒烟 PASS、3 项安全门禁 PASS。
- **1000 并发（受控 asyncio，1000 连接同时发）**：迁移版 1000/1000 ×3（1.85s / 1.11s / 1.84s）、1000 并发 ×3 波共 3000/3000 ×2（5.07s / 5.75s）；基线同样 1000/1000 ×2、3000/3000 ×2。server 线程峰值均 **12**（基线 11–12），client 9。
- **1000 并发（官方 `tunnel_ci.py` 的 1000 Python 线程版）**：迁移版 8 轮 71.5–87.2%（均值 81.0%），基线 8 轮 57.5–99.1%（均值 89.0%）；该脚本在本 WSL 受 1000 Python 线程 + `ThreadingHTTPServer` GIL 限制（基线单轮波动 41.6 点、同样达不到 99%），受控 asyncio 测试两版本均 100%。未观察到功能回归；建议在空闲机器复测该脚本后再下最终性能结论。

## 剩余架构建议

1. Windows 回退（每任务一线程，`TcpConn::PollFd`）仍留在 `server.hpp`；建议后续在 concurrency 层补 `poll` 适配后迁入（已有未接入构建的 `win_fiber_runtime.hpp` 试点可作参考）。
2. TLS 数据面仍走线程模式；`85be6b6` 的 SSL_set_fd + WaitFd 试点需要 `fd|events|fiber` 键改造（2–3 人日）。
3. `FiberSocketStream` / `MuxFiberStream` / `FiberRelay` 仍是 tunnel 专属适配器；若要彻底统一，可先解耦 mux/relay 类型再迁到 concurrency 的 IO 适配层。
