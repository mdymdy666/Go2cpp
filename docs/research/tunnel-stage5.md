# tunnel 阶段 ⑤ 三件套①（本轮部分）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`feat/isolated` @ B1 开发 commit（见 git log）。构建：`.build-tun9b`
> （Release，`GO2CPP_WITH_TLS=OFF`、`GO2CPP_WITH_BENTO=OFF`）。
> 口径：只写本轮实测；未做的项明确写「未做」，不拿旧报告数字充数。

## 1. 架构（四视角）

### 1.1 分层与依赖方向

```
server_main.cpp / client_main.cpp
        ↓（仅入口）
TunnelServer / TunnelClient        （server.cpp / client.cpp）
        ↓
MuxSession / MuxStream             （mux.cpp，帧化多路复用）
        ↓
TcpConn / TcpListener              （net.cpp，socket 封装 + 超时）
        ↓
frame::FrameCodec                  （frame 模块，magic/version/length/CRC）
```

旁路：`kOpenRaw` → 独立 TCP 数据连接 → `relay::SplicePipe`（Linux 内核零拷贝，
`server.cpp:3420`、`client.cpp:1210`），不经过 `MuxStream`。依赖方向单向：
`tunnel` 依赖 `frame`/`relay`/`net`/`metrics`，反向无 include（`grep -rn "go2cpp/tunnel"
src/frame src/relay src/net` 为空）。

### 1.2 三条数据通路

| 通路 | 帧/字节 | 建立方式 | 适用 |
|---|---|---|---|
| 控制连接 | HELLO/HELLO_ACK、PING/PONG、OPEN、CLOSE、GOAWAY | 客户端拨号一次，长期保持 | 注册、心跳、发 OPEN |
| mux 数据连接 | DATA/CLOSE/OPEN_RAW 帧 | 客户端按 `data_conns` 预建或复用控制连接 | 小请求、未知长度、双向半关闭 |
| raw 每流连接 | `kRawBind` 后裸字节 | 服务端收到大 body 时发 OPEN_RAW，客户端另拨 | 大 body、splice 零拷贝 |

### 1.3 并发模型

- 控制连接：`MuxSession::ReceiveLoop` 单线程解析 → `Dispatch` 入队到各流。
- 发送：数据帧走 `m_send_mutex` + 批量 `WriteV`（`mux.cpp:846-900`）；控制帧走
  `MuxSessionAux` 专用队列 + 独立发送线程（`src/tunnel/mux_aux.hpp`），CLOSE 不丢。
- 公网侧：accept 线程 + `WorkerRegistry`/lease 限并发（`server.cpp`），fiber 模式见
  `win_fiber_runtime.hpp`。
- 停止：`ContextPtr` 取消 → `RelayPipe::Run`/`SplicePipe::Run` 返回 → 记账块 join。

### 1.4 扩展点

| 扩展 | 需要改的位置 | 成本 |
|---|---|---|
| 新帧类型 | `protocol.hpp` FrameType + 编解码 + `mux.cpp` Dispatch 分支 | 3 处 |
| 新路由（路径/子域） | `server.cpp` 路由选择 + 配置解析 | 2-3 处 |
| 新传输 | `TcpConn` 封装层（含 TLS schannel 适配） | 1 处接口 |

## 2. 架构自检（6 项）

| # | 项 | 结论 | 证据 |
|---|---|---|---|
| 1 | 依赖单向、无循环 | 通过 | `src/frame`、`src/relay`、`src/net` 不 include `go2cpp/tunnel/*` |
| 2 | 公共头不泄露内部状态 | 通过 | 内部状态 `MuxSessionAux` 放 `src/tunnel/mux_aux.hpp`，公共头仅 6 个 |
| 3 | 线程生命周期可回收 | 通过 | `Start/Stop` + `WorkerRegistry` + `HandshakeGuard`（`server.cpp:2523`） |
| 4 | 协议兼容有降级路径 | 通过 | `kProtocolVersion`、`CloseCode` 兼容扩展、两个 legacy env 开关 |
| 5 | 资源有显式上限 | 通过 | `kMaxTokenLen=256`、`kMaxPayload=64 KiB`、流上限、队列上限（`mux_aux.hpp`） |
| 6 | 可观测 | 通过 | `go2cpp_tunnel_auth_failures_total`、connections、relay bytes（`server.cpp:78-80`） |

## 3. objdump 指令数（relay 转发路径）

统计方法：`objdump -d -C --no-show-raw-insn .build-tun9b/go2cpp_tunnel_test`，按符号
统计指令行，剔除 `.cold` 克隆。Release（-O2）真实产物的函数体指令数：

| 函数 | 指令数 | 说明 |
|---|---|---|
| `MuxSession::SendData` | **293** | mux 发送热路径（批量 iovec 组装 + 流表检查） |
| `MuxStream::Read` | **215** | 接收热路径（队列取块 + memcpy 到调用方） |
| `MuxStream::Write` | **160** | 发送入口（状态检查 + SendData） |
| 合计（帧化转发路径） | **668** | 不含 .cold、不含 `SendPayload`（171，控制帧/CRC 路径） |

`RelayPipe::Run`/`SplicePipe::Run` 各 3 条指令——它们只是启动器，搬运主体在线程体
内部函数中，不计入「转发路径」对比。

## 4. 测试覆盖（18 类中的前 5 类）

| # | 类 | 代表用例（`tests/tunnel/test_tunnel.cpp`） | 断言点 |
|---|---|---|---|
| 1 | 协议编解码 | `TestProtocol` | HELLO/ACK/OPEN/DATA/CLOSE/nonce 往返 + 截断/超长/尾随 |
| 2 | 子域校验 | `TestSubdomain` | 合法/非法/保留字/自动分配 |
| 3 | TCP 封装 | `TestTcp` | Dial/Listen/Read/WriteAll/Shutdown 边界 |
| 4 | 端到端路由 | `TestEndToEnd`、`TestHostModeRouting` | 目录页/GET/POST/4 MiB/404、Host 子域 |
| 5 | 鉴权 | `TestAuth`、`TestAuthFatal`、`TestControlHelloOmitsPlaintextToken` | 挑战-应答、错误 token fatal、**控制 HELLO 无明文 token** |

全量结果：**checks=5,501,152 failures=0**（`timeout 300`，rc=0，含本轮新增 5c）。

## 5. L1–L6 状态（诚实清单）

| 层 | 要求 | 状态 |
|---|---|---|
| L1/L2 | 帧转发 1e6 | **未做**：现有 `bench_tunnel` 是 HTTP E2E 基准，非帧转发；本轮预算不足，未新写 |
| L3 | 10 万固定种子 | **未做**（同上） |
| L4 | ≥3 场景 | **部分**：E2E 覆盖 raw/mux/半关闭，但未按 L4 模板单列 |
| L5 | 混合（断连/半关闭/背压） | **部分**：断连/半关闭有用例（`TestEndToEndHalfClose`、`TestReconnect`），背压无 |
| L6 | 变异 | **已做（B1）**：控制连接改回明文 → 5c 红；还原 → 全量绿 |
| 库对照 | ≥2 库 × 5 维 + ≤1.1× | **未做**：无 frp/ngrok 本地部署与同窗口对照，不编造数字 |
