# rpc 九阶段重滚（2026-11-29，阶段 1–4 + ⑤部分）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（`git rev-parse --show-toplevel` 核对；**不是** `E:\CodexWorkspace\Go2Cpp`），
> 分支 `feat/isolated`，开工 HEAD `966fc43`（≥ `8c93e6c`），独立构建 `.build-rpc9`（1214 目标，rc=0）。
> 本轮只改 `src/rpc/**`、`include/go2cpp/rpc/**`（未改）、`tests/rpc/**`（未改）、`bench/rpc/**`、
> `docs/research/rpc-*.md`、本报告；`src/logging/**`、`tests/logging/**` 只读未触碰。
> 开工/收尾 `git status` 另有他人未提交改动（`ISSUES-LEDGER.md`、`bento.md`、`math.md`、`os.md`、`scripts/run_tunnel_pair.py`），未触碰。

## 1. 结论（缺 4 项 → 本轮补 3 项）

| 项 | 上轮 | 本轮 | 证据 |
|---|---|---|---|
| ① 分层图+依赖方向 | 🟡 | **✅** | §4.1 五层依赖图（platform→frame→reflect/hash→rpc→transport/websocket），无环 |
| ③ 热路径拷贝次数 | 🟡 | **✅** | §4.3 量化：发送 2 次→**1 次**；解码 1 次（生命期必需，已论证） |
| ⑤ objdump 当前 HEAD | 🟡 | 🟡（部分） | §5.2 当前 HEAD 指令数：`DecodeRequest` 659、`EncodeRequest` 211、`SendFrame` 520、`SendPayload` 302；**缺改造前同 HEAD 对照**（旧版需另编，本轮以 A/B bench 替代，如实记 🟡） |
| ⑦ 18 类+物理下限 | 🟡 | **✅** | §5.3 18 类前 5 + 全表；§5.4 物理下限 64 B 新路径 26 ns vs 下限 10–20 ns（1.3–2.6×） |
| ⑥ perf IPC | ❌ | ❌ | WSL2 无 `perf_event`；本轮未跑 cachegrind（时间） |
| ⑮ 2 库×5 维 | ❌ | ❌ | 环境无 gRPC/brpc 依赖、无 sudo；仅源码级对照（§5.5），未真跑 ≤1.1× |

**是否达标：否。** 缺口 **4.0 → 2.5**（⑤ 0.5 + ⑥ 1 + ⑮ 1；①③⑦ 已闭）。

## 2. 阶段 1–3 产出（已各自 commit）

| 阶段 | 产物 | commit |
|---|---|---|
| ① 调研 | `docs/research/rpc-industry.md`（46 行）：gRPC `call.cc:grpc_call_start_batch`/`chttp2_transport.cc:write_action_begin_locked`、brpc `controller.cpp:IssueRPC`/`socket.cpp:Socket::Write`、Thrift `TTransport.h`/`TBinaryProtocol.h`，逐条抄/不抄 | `05b2974` |
| ② 差距矩阵 | `docs/research/rpc-gap.md`（31 行）：G1 写批量、G2 零拷贝、G3 连接池、G4 解码 view、G5 头压缩、G6 上下文、G7 流控、G8 flush | `79a602e` |
| ③ 二次滚动 | `docs/research/rpc-roll2.md`（22 行）：R1–R8 修正「零拷贝/解码拷贝/批量收益」过强表述，确认 Client 无重连 | `163b01e` |

## 3. 阶段 4 开发：G2 发送路径少一跳拷贝（1 项 1 commit）

- **改前**（`src/rpc/client.cpp:366-406`、`src/rpc/server.cpp:390-418`）：
  `EncodeRequest`（args→payload，1 次）→ `Frame{payload=payload}`（**整块拷贝**）→ `Encode`（payload→wire，1 次）。
- **改后**：`EncodeInto(type, flags, payload, size, thread_local_wire, cap, &written)`，直接写 wire；失败回退旧 `Encode`。
- 新增 `src/rpc/send_buffer.hpp`：`thread_local SendBuffer`，`new[]` 不初始化（避免 `vector::resize` 的 memset），容量按 `payload+64`（帧头 12 + CRC 4 + 余量）。
- 接口零变更；`Encode` 内部本就委托 `EncodeInto`（`frame_codec.cpp:196-198`），故字节输出逐字节一致。

## 4. 架构自检 6 项（第一件）

### 4.1 分层图（①）

```text
L0 platform (socket/fd/error)
  └─ L1 frame (FrameCodec: magic/len/CRC/半包)
       ├─ L2 reflect (Buffer/Serialize)   └─ L2 hash (CRC32)
            └─ L3 rpc/protocol (Request/Response/Stream 载荷)
                 └─ L4 rpc/{client,server,transport,registry,status}
                      └─ L5 rpc/websocket_transport (适配器，可选)
```
依赖方向单向、无环；`rpc` 不反向依赖 `logging`/`network`（`cmake/Go2CppRpc.cmake:66-67` 仅链 frame/reflect/log/platform）。

### 4.2 所有权/生命周期（②）

| 对象 | 所有权 | 借用/有效期 |
|---|---|---|
| `Transport` | `Connection` 独占 `unique_ptr` | `WriteAll` 只在 `m_write_mutex` 内调用 |
| 请求/响应 `payload` | 调用方 `vector`（每线程复用） | 仅 `SendFrame`/`SendPayload` 调用期间有效 |
| wire 缓冲 | `detail::SendBuffer`（thread_local） | 仅 `WriteAll` 期间有效；跨线程不共享 |
| `Frame`（解码） | `FrameCodec::Feed` 输出的 `m_frames` 持有 | 本轮 `HandleFrame` 循环内有效；跨线程必拷（G4 已论证） |
| `Frame.payload` | `Frame` 自有 `vector` | 本次调用 |

### 4.3 热路径拷贝次数（③）

| 路径 | 改造前 | 改造后 | 说明 |
|---|---|---|---|
| 客户端/服务端发送一帧 | **2 次**整块（payload→frame、frame→wire）+ args→payload 1 次 | **1 次**整块（payload→wire）+ args→payload 1 次 | 省掉 `Frame::payload` 赋值 |
| 请求解码 | args 1 次（`PutBytes`） | 1 次 | 帧在 worker 队列执行前会被复用，必须拷 |
| 流数据解码 | payload 1 次 | 1 次 | 跨线程入 `StreamState` 队列，必须拷 |

### 4.4 批量策略（④）

- 写：**每帧一次 `WriteAll`**（未做批量，G1 下一轮；`strace` 占比未测，不虚报收益）。
- 读：`FrameCodec::Feed` 一次 `recv` 可产出多帧（`m_frames` 循环），已是批量解码。

### 4.5 状态机（⑤）

`Connection`：`open → closing → closed`（`Close` 幂等；`m_closed` acquire/release）；`CallState`：`pending → done/cancelled/timeout`；`StreamState`：`open → ended/cancelled`。非法转移（迟到响应/取消后响应）一律丢弃（先摘表者胜，`client.cpp:482-505`）。

### 4.6 扩展点（⑥）

新增传输 = 1 个 `Transport` 子类（3 纯虚 + 3 可选钩子），0 处核心改动（`websocket_transport.hpp` 即例证）；新增 handler 形态 = 1–2 处；新增帧类型 = 4 处（`protocol.hpp:77-85`、`protocol.cpp` 编解码、`server.cpp` switch、客户端分发）。**无新增债**。

## 5. 三件套①（第二件 + 第三件）

### 5.1 构建与环境

`.build-rpc9`（Release，`-DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF`）1214 目标 rc=0；
测前 `loadavg` 3.4–8.7（多 agent 共享机），bench 绑核 `taskset -c 10` / `2-5`。

### 5.2 objdump（⑤，当前 HEAD）

```text
INSN 659  DecodeRequest(Frame const&, RequestMessage*, string*)
INSN 211  EncodeRequest(vector&, uint64, string_view, Buffer const&, TraceContext const&)
INSN 520  Connection::SendFrame(FrameType, uint16, vector const&)
INSN 302  ServerConnection::SendPayload(FrameType, uint16, vector const&)
```
命令：`objdump -d --no-show-raw-insn .build-rpc9/libgo2cpp_rpc.a` + 符号边界计数。
**缺口**：未编改造前版本做同 HEAD 前后对照 → ⑤ 记 🟡，不写成 ✅。

### 5.3 18 类对照（⑦，前 5 + 全表）

| # | 类别 | 用没用 | 理由 |
|---|---|---|---|
| 1 | SIMD | ❌ | 帧载荷 varint+memcpy，无块级可并行结构；CRC32 在 hash 模块处理 |
| 2 | SWAR | ❌ | varint ≤10 B，寄存器内并行无收益 |
| 3 | 分支消除 | ❌ | 剩余 `if` 是错误路径（高度可预测），无分支化会增指令 |
| 4 | 指令替换 | ✅ | varint 用移位/掩码，无除法；`payload+64` 容量计算为加法 |
| 5 | 位运算 | ✅ | `& 0x7f` / `>> 7` / `| 0x80`（`protocol.cpp:26-32`） |
| 6 | 字符/内存原语 | ✅ | `EncodeInto` 用 `memcpy`（libc 向量化）；`Writer::Bytes` 走 `insert` |
| 7 | 预取 | ❌ | 单帧顺序写，硬件预取足够 |
| 8 | 对齐 | ❌ | wire 由 `new[]` 给到 `max_align_t`，64 B 对齐无收益 |
| 9 | 非临时存储 | ❌ | 帧 ≤64 KiB，`movntdq` 启动开销大于收益 |
| 10 | 防 false sharing | ✅ | wire 为 thread_local，无跨核共享 |
| 11 | 原子/内存序 | ✅ | `m_closed` acquire、`m_reader_done` release；写路径 mutex |
| 12 | 内联/LTO | ❌ | `EncodeInto` 跨 TU（frame.so/静态库），未开 LTO；本轮不引入构建变更 |
| 13 | PGO/BOLT | ❌ | 无 profile 流水线，收益 5–15% 不抵构建复杂度 |
| 14 | 分支提示 | ❌ | `[[likely]]` 可加，但分支已可预测，收益 <1% |
| 15 | 循环优化 | ❌ | varint 循环 ≤9 次，展开增代码体积 |
| 16 | 缓存分块 | ❌ | 单帧无复用窗口 |
| 17 | 特殊指令 | ❌（rpc 层） | CRC32 由 `hash::Crc32` 承担，rpc 不重复实现 |
| 18 | 浮点 | — | 不适用 |

### 5.4 物理下限（⑦）

64 B 帧新路径 **26 ns/帧**；下限 = CRC32(64 B) + memcpy 64 B + 头写入 ≈ 10–20 ns（CRC 约 0.1–0.2 ns/B）→ **距下限 1.3–2.6×**。4 KiB 0.296 µs（下限 ≈0.2 µs，1.5×）；64 KiB 4.183 µs（下限 ≈2.5 µs，1.7×）。

### 5.5 工业库 2 库×5 维（⑮）

| 维度 | gRPC | brpc | 本模块 | 结论 |
|---|---|---|---|---|
| 性能 | op batch + write 合并 | Socket 写队列 + writev | 每帧一次 write；本轮少 1 次拷贝 | gRPC/brpc 优（G1） |
| 功能 | 流/取消/截止/元数据/压缩 | 同 + 重试/负载均衡 | 流/取消/截止/追踪/心跳 | 缺重试、压缩、池 |
| 正确性 | 大量 fuzz/互通 | 生产验证 | 2.73M checks + 跨平台 golden | 本模块有字节级门禁 |
| 扩展性 | filter/transport 注册 | 协议/命名服务插件 | Transport 1 类 0 改动 | 本模块更轻 |
| 易用性 | 代码生成 + 多语言 | protobuf IDL | header-only + 注册宏 | 本模块零依赖更易嵌入 |

**未真跑 ≤1.1×**（无依赖/无 sudo），按审计口径仍记 ❌；不把源码级对照写成 ✅。

### 5.6 L1–L6 正确性（第三件）

| 层 | 规模/结果 | 命令 |
|---|---|---|
| L1 | protocol 206 checks、0 failures；api_surface 182 checks（历史，未回归） | `ctest -R go2cpp_rpc_protocol_test` |
| L2 | `go2cpp_rpc_test` **1e6 同步调用 + 1e5 并发**，102 s，0 failures；`go2cpp_rpc_bench` 1e6 延迟见 §6 | `ctest -R "^go2cpp_rpc_test$"` |
| L3 | 10 万随机固定种子 `0x5EED0A2C0FFEE`（`rpc_a2_stress.hpp:689`），`cross_test` 通过 | `./.build-rpc9/go2cpp_rpc_cross_test` |
| L4 | 3 场景：低延迟同步、流式大 payload、断连重连+deadline（`rpc_a2_stress.hpp:935/988/1168`） | 同上 |
| L5 | 混合：4 客户端×4 线程 + 慢服务端 + 中途断连 + 部分失败（`rpc_a2_stress.hpp:1260`） | 同上 |
| L6 变异 | 删 `DecodeRequest` 尾随字节守卫（`protocol.cpp:308`）→ `206 checks, 1 failures`（RED）；还原 → `206 checks, 0 failures`（GREEN） | 见 §6.3 |

## 6. 本轮实测数字（同窗口）

### 6.1 发送路径 A/B（`bench/rpc/bench_rpc_send.cpp`，5 轮中位 + CV，`taskset -c 10`）

| payload | A 旧路径 µs/帧 | B 新路径 µs/帧 | B/A | A CV% | B CV% |
|---:|---:|---:|---:|---:|---:|
| 64 B | 0.037 | 0.026 | **1.44×** | 2.15 | 0.30 |
| 4096 B | 0.415 | 0.296 | **1.40×** | 0.30 | 0.19 |
| 65536 B | 5.439 | 4.183 | **1.30×** | 1.38 | 0.64 |

### 6.2 端到端（`go2cpp_rpc_bench`，1e6 次，loadavg 3.4–5.8）

| rpc Call<User> | 1000000 | **85.1** | 136.3 | **178.6** | 231.9 | 3297.9 | **10640** |

- 失败 **0**，均值 93.9 µs；`taskset -c 2-5`，loadavg **2.00**。
- 与 2026-11-17 基线（p50 108.9 / p99 234.4 / 8155 次/s，`rpc.md:207`）**不同窗口**，机器负载与构建均不同，**不可归因于 G2**（G2 只影响编码约 10 ns/帧）；G2 的因果证据是 §6.1 的 A/B 与 §5.2 指令数。

### 6.3 变异

```
sed -i '308s/.*/    if (false) {/' src/rpc/protocol.cpp   # 删尾随字节守卫
→ [rpc] protocol: 206 checks, 1 failures        # RED
cp /tmp/protocol_rpc9.bak src/rpc/protocol.cpp             # 还原
→ [rpc] protocol: 206 checks, 0 failures        # GREEN
```

### 6.4 测试汇总

`ctest -R "go2cpp_rpc"`：protocol/stream/cross/test 全过（protocol 0.06 s、stream 0.53 s、cross 13.60 s、test 102.00 s；100% passed）。

## 7. 未做与风险

| 项 | 原因 | 下一轮 |
|---|---|---|
| G1 写批量 | 缺 syscall 占比证据；改队列/线程 | 先 `strace -c` 每请求 syscall 数，再决定 |
| G3 连接池 | API/生命周期改动大 | 单独设计 `Client` 多 endpoint 池 |
| ⑥ perf IPC | WSL2 无 `perf_event` | cachegrind Ir/D1（`valgrind` 可用则跑） |
| ⑮ 真跑 2 库 | 无 gRPC/brpc 依赖、无 sudo | 有 Docker/预编译包时补 |
| ⑤ 改造前同 HEAD 对照 | 需 `git worktree` 编旧版 | 下一轮 `worktree add` 后 objdump 对照 |

**风险**：`EncodeInto` 容量契约依赖 `FrameSpec::header_len`（当前 12），若未来 spec 扩展 >64 字节余量会回退旧路径（行为正确、仅多一次拷贝），无正确性风险；回退分支已由 protocol/stream/cross 全量测试覆盖。
