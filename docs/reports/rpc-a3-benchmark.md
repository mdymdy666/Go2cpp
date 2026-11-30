# RPC A3 性能基准报告（2026-11-12）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 工作树：`/UserData/CodexWorkSpace/Go2cpp`（WSL2 Ubuntu 24.04）
- 构建时 HEAD：`f8863a3`；基准时 HEAD：`c26ba8a`；报告落盘时 HEAD：`6c23338`（并行 agent 提交）。三次 HEAD 之间 `src/rpc`、`include/go2cpp/rpc`、`tests/rpc`、`cmake/Go2CppRpc.cmake` 的 `git diff --stat` 均为空
- 独立构建目录：`.build-a3-rpc`（Release）
- 范围：只跑基准与写报告，**未修改任何实现/源码**；新增文件仅为 `.build-a3-rpc/` 与本报告
- 日期：2026-11-12

---

## 0. 结论速览

| 场景 | 每轮规模 | 5 轮中位 | CV | 工业对照 | 比值 | 判定 |
|---|---:|---:|---:|---|---:|---|
| 同步 RPC（`User.Get`，loopback，连接复用） | 10,000 次 | **32.39 µs/op** | 2.93% | Go net/rpc 18.66 µs | **1.74×** | ❌ 未达 ≤1.1× |
| 编解码 `UserId`（Serialize+copy+Deserialize） | 20,000,000 次 | **27.48 ns/op** | 1.09% | protobuf 3.21.12 23.47 ns | **1.17×** | ❌ 未达 ≤1.1× |
| 编解码 `User`（id+name+level） | 5,000,000 次 | **67.78 ns/op** | 2.15% | protobuf 3.21.12 54.45 ns | **1.24×** | ❌ 未达 ≤1.1× |
| 协议全路径（EncodeRequest+帧+CRC+重组+DecodeRequest） | 5,000,000 次 | **71.37 ns/op** | 2.31% | 无同语义工业对照 | — | 参考 |
| TCP echo 1B（网络/OS 下限基线） | 20,000 次 | **15.83 µs/op** | 1.87% | — | — | 基线 |
| protobuf `PbUserId`（工业编解码） | 10,000,000 次 | **23.47 ns/op** | 2.46% | — | — | 对照 |
| protobuf `PbUser`（工业编解码） | 10,000,000 次 | **54.45 ns/op** | 2.16% | — | — | 对照 |
| Go 1.27 标准库 `net/rpc`（工业 RPC） | 10,000 次 | **18.66 µs/op** | 1.89% | — | — | 对照 |

**A3 标准逐项判定**

| 标准 | 要求 | 实测 | 判定 |
|---|---|---|---|
| 单样本时长 | 0.1–1 s | 全部样本 0.19–0.55 s（见 §2.3） | ✅ |
| 轮次/统计 | 5 轮中位 + CV<5% | 8 个场景 CV 1.09%–2.93% | ✅ |
| 绑核 | `taskset -c 2` | 全部单测进程及其派生线程绑核 2 | ✅ |
| 耗时 vs 工业 | ≤ 工业实现 ×1.1 | RPC 1.74×；编解码 1.17×/1.24× | ❌ |
| RSS/数据量 | ≤1.5 | 0.13（累计载荷口径）/ **1.19**（单连接驻留上限口径） | ✅ |
| 指令数 | 记录 | `libgo2cpp_rpc.a` 35,628 条；关键函数见 §4.6 | ✅ 已记录 |

**一句话结论**：5 轮稳定性和 RSS 达标；**耗时未达标**——同步 RPC 是 Go net/rpc 的 1.74×、TCP echo 基线的 2.05×；编解码是 protobuf 的 1.17×/1.24×。根因不在编解码（协议全路径仅 71 ns），而在每次调用的线程唤醒与同步路径（§5）。

---

## 1. 环境

| 项 | 值 |
|---|---|
| CPU | AMD Ryzen 9 8945HX（6 核 12 线程 / 12 vCPU，SMT） |
| 内核 | `6.6.87.2-microsoft-standard-WSL2`（ext4 根分区） |
| 编译器 | g++ 13.3.0（Ubuntu 13.3.0-6ubuntu2~24.04.1），`-std=c++17 -O3 -DNDEBUG` |
| CMake | 3.28.3 |
| protobuf | libprotoc 3.21.12 / libprotobuf 3.21.12（`libprotobuf-dev`） |
| Go | go1.27.1 linux/amd64（GOMAXPROCS 默认 12） |
| 绑核 | `taskset -c 2`（被测进程；其派生线程继承亲和性） |
| 测试期间负载 | `/proc/loadavg` 0.68–0.96（12 vCPU）；CPU 2 上只有被测进程 |
| gRPC | **不可用**：`ldconfig -p \| grep -i grpc` 为空，无 `libgrpc++`/`grpc_cpp_plugin`，Python 无 `grpcio`；Go 模块缓存有 `grpc@v1.71.0` 源码 zip，但无 `protoc-gen-go`/`protoc-gen-go-grpc` 且无外网，无法生成 stub（详见 §4.4） |

---

## 2. 方法论

### 2.1 被测对象与命令

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -B .build-a3-rpc -DCMAKE_BUILD_TYPE=Release
cmake --build .build-a3-rpc --target go2cpp_rpc_cross_test -j8
```

构建成功（`go2cpp_rpc_cross_test`，Release）。`go2cpp_rpc_cross_test` 本身是正确性测试而非压测，故按任务允许的「写最小 bench」路径，在仓库外（`/tmp/a3rpc`）写最小 bench，链接 `.build-a3-rpc` 产出的 `libgo2cpp_rpc.a`：

```bash
g++ -O3 -DNDEBUG -std=c++17 -I include -I tests/rpc /tmp/a3rpc/a3_bench.cpp \
    -o /tmp/a3rpc/a3_bench \
    .build-a3-rpc/libgo2cpp_rpc.a .build-a3-rpc/libgo2cpp_frame.a \
    .build-a3-rpc/libgo2cpp_hash.so .build-a3-rpc/libgo2cpp_reflect.a \
    .build-a3-rpc/libgo2cpp_log.so .build-a3-rpc/libgo2cpp_platform.so \
    -lpthread -Wl,-rpath,/UserData/CodexWorkSpace/Go2cpp/.build-a3-rpc
```

bench 复用仓库的 `tests/rpc/rpc_test_support.hpp`（`UserService::Get`：请求 `UserId{id}` → 响应 `User{id,name,level}`），与 `bench_rpc.cpp` 的场景定义一致；不保留每次调用的样本（避免样本数组污染 RSS），只累计总耗时。

### 2.2 A3 判据

- 5 轮 × 每轮独立进程；`taskset -c 2`；
- 每轮样本时长 0.1–1 s；
- 统计量：中位数；CV = 总体标准差 / 均值（5 个值）；
- 工业对照同机、同日、同绑核；
- RSS 用 `/usr/bin/time -v` + `/proc/self/status` 的 `VmHWM` 双证。

### 2.3 规模换算（任务口径 vs A3 样本窗）

任务书写「同步 RPC 10 万次、编解码 20 万次」，但 A3 又要求单样本 0.1–1 s。实测：

- 同步 RPC 10 万次 = **3.309 s**（33.09 µs/op），**超出 1 s 上限** → 5 轮正式样本改用 **1 万次/轮（0.32 s）**；10 万次单轮值另列于 §3.1。
- 编解码 20 万次 = **5.3–16.1 ms**（27–81 ns/op），**低于 0.1 s 下限** → 5 轮正式样本放大到 **500 万–2000 万次/轮**；20 万次单轮值另列于 §3.2。

各场景中位样本时长：

| 场景 | 规模/轮 | 中位样本时长 |
|---|---:|---:|
| serialize `UserId` | 20,000,000 | 0.550 s |
| serialize `User` | 5,000,000 | 0.339 s |
| protocol 全路径 | 5,000,000 | 0.357 s |
| 同步 RPC | 10,000 | 0.324 s |
| TCP echo 1B | 20,000 | 0.317 s |
| protobuf `PbUserId` | 10,000,000 | 0.235 s |
| protobuf `PbUser` | 10,000,000 | 0.545 s |
| Go net/rpc | 10,000 | 0.187 s |

### 2.4 公平性说明

- 同步 RPC：go2cpp 与 Go net/rpc 都是「同进程内置服务端 + 客户端 + single connection + 同步阻塞调用 + loopback」；
- Go 侧设 `GOGC=off`（对 Go 有利的保守设置，排除 GC 停顿；go2cpp 无 GC）；
- Go 侧首轮 25.2 µs 异常（CV 13.7%）来自预热不足，重跑时预热从 1,000 提高到 20,000 次，CV 降至 1.89%；
- protobuf 对照用 `SerializeToString + ParseFromString`，go2cpp 对照用 `Serialize + 手动搬家到 decode buffer + Deserialize`，两者都包含一次缓冲区拷贝；
- 载荷不同（go2cpp `UserId` 8 B / `User` 30 B；protobuf `PbUserId` 4–5 B / `PbUser` 15–16 B），故 §4.4 另给「按字节归一化」的附加口径，但 A3 判定仍按**每次操作耗时**。

---

## 3. 任务口径单轮结果（非 A3 5 轮样本）

### 3.1 同步 RPC 10 万次

```text
RESULT mode=rpc iters=100000 ns=3308957368 ns_per_op=33089.574 failures=0
```

- ns/op = **33,089.57 ns（33.09 µs）**；总耗时 3.309 s；0 失败；RSS VmHWM 4,588 KB。
- 与 5 轮 1 万次/轮的中位 32.39 µs 相差 2.2%，说明规模效应可忽略。

### 3.2 编解码 20 万次

```text
RESULT mode=serialize      iters=200000 ns=5339531  ns_per_op=26.698  payload=8
RESULT mode=serialize_user iters=200000 ns=13394684 ns_per_op=66.973  payload=30
RESULT mode=protocol       iters=200000 ns=16135323 ns_per_op=80.677  wire=35
```

- `UserId` 编解码：**26.70 ns/op**（payload 8 B）
- `User` 编解码：**66.97 ns/op**（payload 30 B）
- 协议全路径：**80.68 ns/op**（35 B 线上帧）

---

## 4. 结果

### 4.1 同步 RPC（A3 5 轮，10,000 次/轮）

| 轮 | ns/op |
|---|---:|
| 1 | 32,387.55 |
| 2 | 32,205.22 |
| 3 | 34,725.87 |
| 4 | 33,554.82 |
| 5 | 32,373.72 |
| **中位** | **32,387.55** |
| 均值 | 33,049.43 |
| CV | **2.93%** |
| 失败 | 0/50,000 |

### 4.2 编解码（A3 5 轮）

`serialize`（`UserId`，20,000,000 次/轮）：

| 轮 | 1 | 2 | 3 | 4 | 5 | 中位 | 均值 | CV |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| ns/op | 27.46 | 28.19 | 27.56 | 27.33 | 27.48 | **27.48** | 27.60 | **1.09%** |

`serialize_user`（`User`，5,000,000 次/轮）：

| 轮 | 1 | 2 | 3 | 4 | 5 | 中位 | 均值 | CV |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| ns/op | 66.53 | 70.68 | 67.04 | 68.72 | 67.78 | **67.78** | 68.15 | **2.15%** |

`protocol`（完整线上路径，5,000,000 次/轮）：

| 轮 | 1 | 2 | 3 | 4 | 5 | 中位 | 均值 | CV |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| ns/op | 73.92 | 71.37 | 70.33 | 72.43 | 69.15 | **71.37** | 71.44 | **2.31%** |

### 4.3 网络基线：TCP echo 1B（A3 5 轮，20,000 次/轮）

| 轮 | 1 | 2 | 3 | 4 | 5 | 中位 | 均值 | CV |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| ns/op | 15,491.94 | 15,834.99 | 16,292.53 | 15,655.96 | 16,139.43 | **15,834.99** | 15,882.97 | **1.87%** |

裸 POSIX socket + 1 字节回环（`write`/`read` 各一次，echo 线程另起）。这是「协议栈之外」的下限：**15.83 µs/次**。

### 4.4 工业对照

#### 4.4.1 gRPC：不可用（如实记录原因）

- C++：`ldconfig -p | grep -i grpc` 无输出；`/usr/lib/x86_64-linux-gnu/libgrpc*` 不存在；`grpc_cpp_plugin`、`grpc_cli` 均不在 PATH；
- Python：`python3 -m pip show grpcio` 无输出；
- Go：`~/go/pkg/mod/cache/download/google.golang.org/grpc/@v/` 有 `v1.71.0.zip`，但 `~/go/bin` 为空（无 `protoc-gen-go`/`protoc-gen-go-grpc`），且本环境无外网，无法生成 stub 或拉取缺失依赖。

按任务预案，改用「TCP echo 基线 + protobuf 库编解码 + Go 标准库 net/rpc」三项对照。

#### 4.4.2 protobuf 3.21.12 编解码（A3 5 轮，10,000,000 次/轮）

`PbUserId { int64 id = 1; }`：

| 轮 | 1 | 2 | 3 | 4 | 5 | 中位 | 均值 | CV |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| ns/op | 24.69 | 23.62 | 23.03 | 23.21 | 23.47 | **23.47** | 23.60 | **2.46%** |
| payload | 5 | 5 | 5 | 5 | 5 | — | — | — |

`PbUser { int64 id=1; string name=2; int32 level=3; }`：

| 轮 | 1 | 2 | 3 | 4 | 5 | 中位 | 均值 | CV |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| ns/op | 55.16 | 54.42 | 56.98 | 54.45 | 53.42 | **54.45** | 54.88 | **2.16%** |
| payload | 16 | 15 | 16 | 15 | 15 | — | — | — |

#### 4.4.3 Go 1.27 标准库 `net/rpc`（A3 5 轮，10,000 次/轮，`GOGC=off`）

| 轮 | 1 | 2 | 3 | 4 | 5 | 中位 | 均值 | CV |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| ns/op | 18,663.54 | 18,040.16 | 18,255.50 | 18,753.09 | 19,008.49 | **18,663.54** | 18,544.16 | **1.89%** |
| 失败 | 0 | 0 | 0 | 0 | 0 | — | — | — |

> 首轮版本（预热 1,000 次）5 轮为 `25,241.37 / 18,217.39 / 18,069.38 / 18,839.29 / 18,885.53`，CV 13.68% 未达 5% → 提高预热到 20,000 次并设 `GOGC=off` 后重跑得到上表（更慢的 Go 侧对结论更保守）。

#### 4.4.4 比值汇总

| 对比 | 计算 | 比值 |
|---|---|---:|
| 同步 RPC / Go net/rpc | 32,387.55 / 18,663.54 | **1.74×** |
| 同步 RPC / TCP echo | 32,387.55 / 15,834.99 | **2.05×** |
| Go net/rpc / TCP echo | 18,663.54 / 15,834.99 | 1.18× |
| serialize `UserId` / protobuf `PbUserId` | 27.48 / 23.47 | **1.17×** |
| serialize `User` / protobuf `PbUser` | 67.78 / 54.45 | **1.24×** |
| protocol 全路径 / protobuf `PbUser` | 71.37 / 54.45 | 1.31×（语义不同，仅参考） |

按字节归一化（附加口径，不用于 A3 判定）：`UserId` 27.48 ns / 8 B = 3.44 ns/B，protobuf 23.47 ns / 4–5 B = 4.69–5.87 ns/B；`User` 67.78 / 30 = 2.26 ns/B，protobuf 54.45 / 15–16 = 3.40–3.63 ns/B。**go2cpp 每字节成本更低**，但 A3 按每次操作耗时判定，仍记为未达标。

### 4.5 RSS（100 万次调用后）

命令：

```bash
/usr/bin/time -v taskset -c 2 ./a3_bench rpc 1000000
```

结果：

```text
RESULT mode=rpc iters=1000000 ns=33399390740 ns_per_op=33399.391 failures=0
RSS_VMHWM_KB 4584
RSS_VMRSS_KB 4584
    Elapsed (wall clock) time (h:mm:ss or m:ss): 0:36.38
    Maximum resident set size (kbytes): 4968
```

**RSS/数据量**（三种口径，取最严者判定）：

| 口径 | 数据量 | RSS | 比值 | 判定 |
|---|---|---:|---:|---|
| A. 累计有效载荷（请求 8 B + 响应 30 B = 38 B/次 × 1e6 = 38 MB） | 38,000 KB | 4,968 KB | **0.13×** | ✅ |
| B. 单连接驻留上限（读缓冲 64 KiB + 默认最大帧 4 MiB = 4,160 KiB） | 4,160 KiB | 4,968 KB | **1.19×** | ✅（≤1.5） |
| C. 单次请求载荷（38 B） | 38 B | 4,968 KB | ~130,000×（常驻基础内存，不可比） | 说明项 |

- 每调用 RSS 增量：`4,584 KB / 1e6 ≈ 4.7 B/次`，无随调用次数增长的泄漏迹象（1e5 时 4,588 KB、1e6 时 4,584 KB，持平）。
- 分离进程口径（`server` 独立进程、`client` 独立进程，各 `taskset` 不同核，1 万次）：client VmHWM 4,332–4,480 KB，server VmHWM 4,588–4,608 KB。

### 4.6 指令数（objdump）

命令：`objdump -d .build-a3-rpc/libgo2cpp_rpc.a | grep -c '^ '`

| 对象 | 指令数（行） |
|---|---:|
| `libgo2cpp_rpc.a` 合计 | **35,628** |
| `client.cpp.o` | 12,515 |
| `server.cpp.o` | 9,574 |
| `transport.cpp.o` | 4,745 |
| `registry.cpp.o` | 4,545 |
| `protocol.cpp.o` | 3,833 |
| `status.cpp.o` | 416 |
| `libgo2cpp_frame.a`（参考） | 2,561 |

请求路径关键函数（`objdump -dC` 按函数块统计的静态指令行数；**静态计数，不含内联与动态执行次数**）：

| 函数 | 指令数 |
|---|---:|
| `Client::TryCall<User,UserId>`（bench TU 实例化） | 263 |
| `Client::BeginCall` | 436 |
| `Client::WaitCall` | 42 |
| `Connection::SendRequest` | 232 |
| `Connection::SendFrame` | 1,136 |
| `Connection::Wait` | 488 |
| `Connection::HandleResponse` | 412 |
| `EncodeRequest` | 211 |
| `DecodeResponse` | 529 |
| `DecodeRequest` | 660 |
| `FrameCodec::Encode` | 346 |
| `FrameCodec::Feed`（`FeedImpl`） | 162（288） |
| `ServerConnection::HandleRequest` | 587 |
| `ServerConnection::Process` | 1,306 |
| `ServerConnection::ReaderLoop` | 269 |
| `ServerConnection::WorkerLoop` | 282 |
| `Connection::FailAll`（非热路径，最大函数） | 1,343 |
| `TcpTransport::Connect`（建连路径） | 1,729 |

### 4.7 补充实验：服务端/客户端跨核分离

A3 要求 `taskset -c 2`（同核）。为判断「同核争用」是否为主因，另测 3 轮：server 绑核 3、client 绑核 2（各自独占）：

| 轮 | ns/op |
|---|---:|
| 1 | 77,207.00 |
| 2 | 74,600.74 |
| 3 | 74,190.66 |
| 中位 | **74,600.74**（74.60 µs） |

**跨核反而慢 2.3×**（32.39 µs → 74.60 µs）。说明同核绑定已是最优配置，1.74× 的差距不是同核调度争用，而来自协议栈/线程模型本身。

---

## 5. 未达标项与根因（只读分析，不含代码改动）

### 5.1 未达标清单

| # | 项 | 实测 | 目标 | 差距 |
|---|---|---:|---|---|
| 1 | 同步 RPC vs Go net/rpc | 32.39 µs | ≤18.66 × 1.1 = 20.52 µs | 慢 12.0 µs（1.74×） |
| 2 | 同步 RPC vs TCP echo 下限 | 32.39 µs | — | 比 echo 多 16.55 µs（2.05×） |
| 3 | 编解码 `UserId` vs protobuf | 27.48 ns | ≤23.47 × 1.1 = 25.82 ns | 慢 1.66 ns（1.17×） |
| 4 | 编解码 `User` vs protobuf | 67.78 ns | ≤54.45 × 1.1 = 59.90 ns | 慢 7.88 ns（1.24×） |

### 5.2 根因分解（有数据支撑）

1. **差距主体不在编解码**：协议全路径（`EncodeRequest + FrameCodec::Encode(CRC32) + Feed + DecodeRequest`）只有 **71.37 ns/次**，即使叠加 `reflect::Serialize/Deserialize`（27.48 ns）也不足 0.1 µs；而 RPC 单次比 echo 多 **16.55 µs**，是编解码成本的约 160 倍。
2. **差距在每次调用的线程唤醒/同步**：RPC 每次调用至少需要「客户端写 → 服务端读线程唤醒 → 服务端写 → 客户端读线程唤醒」两次 OS 级唤醒；Go net/rpc 用 runtime netpoll + goroutine，在同 OS 线程上完成调度，单次只比 echo 多 2.83 µs（1.18×）；go2cpp 多 16.55 µs（2.05×）。跨核实验（§4.7）进一步排除「同核争用」解释。
3. **静态指令分布**：`Connection::SendFrame`（1,136）、`ServerConnection::Process`（1,306）、`Connection::Wait`（488）占请求路径静态指令的大头；`Client::TryCall` 本身仅 263 条，说明时间不在用户态分支数量，而在等待/唤醒与 per-call 缓冲/锁操作。
4. **编解码的小差距**：`UserId` 27.48 ns vs protobuf 23.47 ns，protobuf 用 varint（4–5 B）而 go2cpp 固定 8 B；按字节归一化 go2cpp 反而更快（3.44 vs 4.69–5.87 ns/B）。`User`（含字符串）1.24×，与字符串处理/字段描述符路径相关。
5. **若要达到 ≤1.1×**：需要架构级改动（减少每调用线程唤醒、同线程 netpoll/批量 poll、per-call 缓冲复用、降低 `SendFrame`/`Process` 路径的分配与锁），属实现改动，**不在本 agent 的任务范围**（本任务只跑基准、不改实现）。

---

## 6. 复现命令

```bash
# 1) 独立构建
cd /UserData/CodexWorkSpace/Go2cpp
cmake -B .build-a3-rpc -DCMAKE_BUILD_TYPE=Release
cmake --build .build-a3-rpc --target go2cpp_rpc_cross_test -j8

# 2) 正确性门禁（构建产物自检）
taskset -c 2 ./.build-a3-rpc/go2cpp_rpc_cross_test
# 末行：[rpc] cross: 2728879 checks, 0 failures

# 3) 5 轮绑核基准（最小 bench；仓库外编译，见 §2.1）
bash /tmp/a3rpc/run_bench5.sh
python3 /tmp/a3rpc/a3_analyze.py

# 4) 任务口径单轮 + RSS（100 万次）
taskset -c 2 /tmp/a3rpc/a3_bench rpc 100000
taskset -c 2 /tmp/a3rpc/a3_bench serialize 200000
taskset -c 2 /tmp/a3rpc/a3_bench serialize_user 200000
taskset -c 2 /tmp/a3rpc/a3_bench protocol 200000
/usr/bin/time -v taskset -c 2 /tmp/a3rpc/a3_bench rpc 1000000

# 5) 工业对照
taskset -c 2 /tmp/a3rpc/a3_bench tcp_echo 20000
taskset -c 2 /tmp/a3rpc/a3_pb_bench 10000000
GOGC=off taskset -c 2 /tmp/a3rpc/a3_go_rpc 10000

# 6) 指令数
objdump -d .build-a3-rpc/libgo2cpp_rpc.a | grep -c '^ '
objdump -dC .build-a3-rpc/libgo2cpp_rpc.a | awk '/^[0-9a-f]+ <.*>:$/ {fn=$0} /^ +[0-9a-f]+:/ {count[fn]++} END {for (f in count) print count[f], f}' | sort -rn
```

---

## 7. 附录：5 轮原始输出（`/tmp/a3rpc/bench-5runs.log` 摘录）

```text
=== ROUND 1 ===
RESULT mode=serialize iters=20000000 ns=549229275 ns_per_op=27.461 payload=8
RESULT mode=serialize_user iters=5000000 ns=332667214 ns_per_op=66.533 payload=30
RESULT mode=protocol iters=5000000 ns=369589377 ns_per_op=73.918 wire=35
RESULT mode=rpc iters=10000 ns=323875521 ns_per_op=32387.552 failures=0
RESULT mode=tcp_echo iters=20000 ns=309838824 ns_per_op=15491.941 failures=0
RESULT mode=protobuf_userid iters=10000000 ns=246872661 ns_per_op=24.687 payload=5
RESULT mode=protobuf_user iters=10000000 ns=551616294 ns_per_op=55.162 payload=16
RESULT mode=go_net_rpc iters=10000 ns=252413700 ns_per_op=25241.370 failures=0
=== ROUND 2 ===
RESULT mode=serialize iters=20000000 ns=563803860 ns_per_op=28.190 payload=8
RESULT mode=serialize_user iters=5000000 ns=353421082 ns_per_op=70.684 payload=30
RESULT mode=protocol iters=5000000 ns=356852864 ns_per_op=71.371 wire=35
RESULT mode=rpc iters=10000 ns=322052184 ns_per_op=32205.218 failures=0
RESULT mode=tcp_echo iters=20000 ns=316699766 ns_per_op=15834.988 failures=0
RESULT mode=protobuf_userid iters=10000000 ns=236230166 ns_per_op=23.623 payload=5
RESULT mode=protobuf_user iters=10000000 ns=544207366 ns_per_op=54.421 payload=15
RESULT mode=go_net_rpc iters=10000 ns=182173900 ns_per_op=18217.390 failures=0
=== ROUND 3 ===
RESULT mode=serialize iters=20000000 ns=551195168 ns_per_op=27.560 payload=8
RESULT mode=serialize_user iters=5000000 ns=335185941 ns_per_op=67.037 payload=30
RESULT mode=protocol iters=5000000 ns=351629970 ns_per_op=70.326 wire=35
RESULT mode=rpc iters=10000 ns=347258674 ns_per_op=34725.867 failures=0
RESULT mode=tcp_echo iters=20000 ns=325850658 ns_per_op=16292.533 failures=0
RESULT mode=protobuf_userid iters=10000000 ns=230251123 ns_per_op=23.025 payload=5
RESULT mode=protobuf_user iters=10000000 ns=569812440 ns_per_op=56.981 payload=16
RESULT mode=go_net_rpc iters=10000 ns=182554981 ns_per_op=18255.498 failures=0
=== ROUND 4 ===
RESULT mode=serialize iters=20000000 ns=546641030 ns_per_op=27.332 payload=8
RESULT mode=serialize_user iters=5000000 ns=343574520 ns_per_op=68.715 payload=30
RESULT mode=protocol iters=5000000 ns=362144670 ns_per_op=72.429 wire=35
RESULT mode=rpc iters=10000 ns=335548208 ns_per_op=33554.821 failures=0
RESULT mode=tcp_echo iters=20000 ns=313119148 ns_per_op=15655.957 failures=0
RESULT mode=protobuf_userid iters=10000000 ns=232101795 ns_per_op=23.210 payload=5
RESULT mode=protobuf_user iters=10000000 ns=544480369 ns_per_op=54.448 payload=15
RESULT mode=go_net_rpc iters=10000 ns=187530862 ns_per_op=18753.086 failures=0
=== ROUND 5 ===
RESULT mode=serialize iters=20000000 ns=549677608 ns_per_op=27.484 payload=8
RESULT mode=serialize_user iters=5000000 ns=338920256 ns_per_op=67.784 payload=30
RESULT mode=protocol iters=5000000 ns=345763588 ns_per_op=69.153 wire=35
RESULT mode=rpc iters=10000 ns=323737247 ns_per_op=32373.725 failures=0
RESULT mode=tcp_echo iters=20000 ns=322788538 ns_per_op=16139.427 failures=0
RESULT mode=protobuf_userid iters=10000000 ns=234671327 ns_per_op=23.467 payload=5
RESULT mode=protobuf_user iters=10000000 ns=534187925 ns_per_op=53.419 payload=15
RESULT mode=go_net_rpc iters=10000 ns=188855246 ns_per_op=18885.525 failures=0
```

> 注：`go_net_rpc` 上表第一轮（25.2 µs）是预热不足的旧版本；§4.4.3 的 5 轮为预热 20,000 次 + `GOGC=off` 的重跑结果。其余场景的 5 轮值即上表。

5 轮统计（`a3_analyze.py` 原样输出）：

```text
serialize        iters=  20000000 n=5 median=     27.48 mean=     27.60 min=     27.33 max=     28.19 CV= 1.09% raw=[27.46 28.19 27.56 27.33 27.48]
serialize_user   iters=   5000000 n=5 median=     67.78 mean=     68.15 min=     66.53 max=     70.68 CV= 2.15% raw=[66.53 70.68 67.04 68.72 67.78]
protocol         iters=   5000000 n=5 median=     71.37 mean=     71.44 min=     69.15 max=     73.92 CV= 2.31% raw=[73.92 71.37 70.33 72.43 69.15]
rpc              iters=     10000 n=5 median=  32387.55 mean=  33049.43 min=  32205.22 max=  34725.87 CV= 2.93% raw=[32387.55 32205.22 34725.87 33554.82 32373.72]
tcp_echo         iters=     20000 n=5 median=  15834.99 mean=  15882.97 min=  15491.94 max=  16292.53 CV= 1.87% raw=[15491.94 15834.99 16292.53 15655.96 16139.43]
protobuf_userid  iters=  10000000 n=5 median=     23.47 mean=     23.60 min=     23.03 max=     24.69 CV= 2.46% raw=[24.69 23.62 23.03 23.21 23.47]
protobuf_user    iters=  10000000 n=5 median=     54.45 mean=     54.88 min=     53.42 max=     56.98 CV= 2.16% raw=[55.16 54.42 56.98 54.45 53.42]
go_net_rpc       iters=     10000 n=5 median=  18839.29 mean=  19850.59 min=  18069.38 max=  25241.37 CV=13.68% raw=[25241.37 18217.39 18069.38 18839.29 18885.53]
```

`go_net_rpc` 重跑（预热 20,000 次 + `GOGC=off`，即 §4.4.3 采用值）：

```text
go_net_rpc       iters=     10000 n=5 median=  18663.54 mean=  18544.16 min=  18040.16 max=  19008.49 CV= 1.89% raw=[18663.54 18040.16 18255.50 18753.09 19008.49]
```

---

## 附：A3 优化结果（2026-11-12，提交 `1cd13ec`）

### 结论：**0.918× 达标**

| 指标 | 值 |
|---|---|
| RPC 延迟 | 32.49 → **17.13 µs**（基线 0.527×），CV 2.41% |
| vs Go net/rpc 18.66 µs | **0.918×**（目标 ≤1.1× = 20.52 µs）✓ |
| 每调用指令数（callgrind 斜率法） | 12,882 → **12,272**（-4.7%） |
| 静态库指令数 | 35,656 → 37,869（+6.2%，新增自读/直通路径；`Connection::Wait` 516→439） |
| 正确性 | cross **2,728,879 checks / 0 fail**、go2cpp_tests 全过、rpc 121 / stream 1457 / protocol 142 / websocket 74 全 0 |

### 唤醒占比（RDTSC 分段，`taskset -c 2`，基线 32.5 µs）

| 段 | 耗时 | 占 |
|---|---|---|
| d1 客户端→服务端（内核唤醒读线程 + 入队 + 唤醒 worker） | 11.1 µs | — |
| d3 服务端→客户端（写 + 客户端唤醒 + 分发） | 14.2 µs | — |
| **合计** | **25.3 µs** | **78%** |
| handler | 0.037 µs | ~0 |

每调用 **6.0 次**上下文切换（3.0 voluntary + 3.0 involuntary）——差距在唤醒，不在协议。

### 保留项

1. **A 客户端自读**（`Transport::pollable/WaitReadable`，TCP 由调用线程读响应，WebSocket 保旧路径）：
   32.49 → 20.98 µs（**-35.4%**，CV 2.69%）；
2. **B 快速同步直通**（新协议 `kFlagSyncOnly` + `ServerOptions::inline_fast_sync_calls`，按最近一次耗时
   自适应，慢方法自愈回退 worker）：20.98 → 17.13 µs（**-18.4%**，CV 2.41%）。

### 回滚项（如实）

- **spin-then-park**：同核 100 µs 窗口实测净负（33.0 → 24.6 µs 反而慢）→ 删除；
- **无条件 inline**：正确性全过但 A2 wall 8.1 → 23.1 s（-185%）→ 回滚为自适应方案。

### 遗留风险（如实）

同步慢 handler **首次**调用仍由读线程执行（之后进慢方法表）；A2 phaseC wall 8.08 → 8.17 s（+1.1%），
已用「sync-only + 连接空闲 + 耗时阈值」限缩。

### 复现

`cmake -B .build-a3-rpc-opt -DCMAKE_BUILD_TYPE=Release`；`taskset -c 2 ./.build-a3-rpc-opt/go2cpp_rpc_cross_test`；
bench 源码/日志在 WSL `/tmp/a3opt/`（a3_bench.cpp、collect3.sh、analyze.py）。
