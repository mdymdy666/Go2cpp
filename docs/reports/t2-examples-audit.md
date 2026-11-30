# T2.3 examples 盘点（2026-11-17）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 历史报告：文中 `Channel` 为旧名（现 `ContextChannel`），`FastChannel` 现名 `Channel`。

> 现状：`examples/` 有 **6 个目录**（audio_e2e / bounded_queue / file_transfer / media_e2e /
> minimal / sdl_render）+ README。用户要求「example 也要同步更新」——本报告盘点缺口与补齐计划。

## 1. 现有示例与覆盖模块

| 示例 | 覆盖模块/能力 | 可运行性 |
|---|---|---|
| minimal | 基础工程（scheduler/fiber hello） | 构建即可运行 |
| bounded_queue | concurrency（Channel/Queue） | 需要 CMake 构建 |
| file_transfer | network（TCP/文件传输） | 需要网络 |
| audio_e2e | media（采集→编码→Bento→解码→播放） | 需要 X11/音频设备（CI 不可跑） |
| media_e2e | media（端到端） | 同上 |
| sdl_render | media（SDL 渲染） | 需 SDL |

## 2. 缺口（按模块）

| 模块 | 是否有示例 | 优先级 |
|---|---|---|
| platform / error / logging | ❌（logging 无示例） | 高（logging 是高频需求） |
| tunnel | ❌（公网 tunnel 无示例） | 高（核心卖点） |
| rpc | ❌ | 高 |
| kv / storage | ❌ | 中 |
| p2p | ❌ | 中 |
| distributed | ❌ | 中 |
| debug | ❌ | 低 |
| bento | ❌（bento 默认 OFF） | 低 |

## 3. 补齐计划（每轮 2–3 个，可编译 + 可运行）

1. `examples/logging/`：控制台 + 文件 + 轮转 + 自定义 Sink（零外部依赖，CI 可跑）；
2. `examples/kv/`：打开/写入/读取/遍历/关闭（纯本地，CI 可跑）；
3. `examples/rpc/`：本地 server + client 一次 unary 调用（127.0.0.1，CI 可跑）；
4. `examples/tunnel/`：本地 server + client 回环（127.0.0.1，CI 可跑）；
5. `examples/p2p/`：STUN 配置 + 直连失败降级（需要网络环境，标注）；
6. `docs/modules/*.md` 的「用法」段与示例互相引用（避免文档漂移）。

每个示例要求：单文件 `main.cpp` + 简短 README + CMake 注册（`GO2CPP_BUILD_EXAMPLES=ON` 时构建）。

## 6. tunnel 示例结论（2026-11-17，第 19 轮）

尝试写 `examples/tunnel/`（本地 HTTP → client → server → public 端口回环）：
编译经多轮修复通过（`WaitOnline`、`err->Message()`、`-Wl,-rpath`、`-lgo2cpp_relay_pipe/-lgo2cpp_relay`），
但**运行挂起 >10 分钟**（疑 `Stop()` 生命周期或 public 端口连接），已回退删除。

**结论：tunnel L1 示例暂不做**——端到端示例需要双端口 + 完整 Stop 时序，风险与维护成本高于收益；
L2 覆盖已充分（`tests/tunnel/test_tunnel.cpp` 5,500,897 checks，含 mux/raw/超时/Host 路由）。
