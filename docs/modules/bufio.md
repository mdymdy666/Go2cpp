# bufio：带缓冲的 IO（Reader / Writer / Scanner）

> 状态：现行（2026-11-27，分支 `feat/isolated`，HEAD `17fdf4e`）。
> 源码：`include/go2cpp/bufio/**` + `src/bufio/bufio.cpp`；构建：`cmake/Go2CppModules.cmake:832-838`
> （**没有**独立的 `cmake/Go2CppBufio.cmake`）；测试：`tests/bufio/**`。
> 历史巡检 [`docs/reports/t3/module/bufio.md`](../reports/t3/module/bufio.md)（2026-11-18）§0 的
> 「未进入 CMake 构建图」已过时（当前 4 条 ctest + 1 个 bench）；本文为该模块现行入口。

## 1. 定位与职责

`go2cpp::bufio` 对应 Go 的 `bufio` 包，在「原始字节流」与「协议解析」之间提供三个装饰器：

| 类 | 作用 | 关键点 |
|---|---|---|
| `Reader<ReaderT>` | 把 N 次小 `Read` 合并成 1 次大 `Read` | `Peek` 零拷贝、EOF 粘性、`ReadLine`/`ReadString` |
| `Writer<WriterT>` | 缓冲写入，放不下时自动 flush | 析构**不** flush（`writer.hpp:185`）；`Flush` 循环处理部分写 |
| `Scanner<ReaderT>` | 按 `SplitFunc` 切 token（默认按行） | `Scan`/`Text`/`Bytes`，单 token 上限 64 KiB |

批量接口增强 `Writer`：`BatchConfig` 选择 `kOnFull`/`kInterval`/`kOnExplicit`/`kHybrid`；
底层提供 `WriteBatch(const BatchEntry*, size_t)` 时，`FlushBatch()` 一次交出所有段（`writev`/`sendmmsg`）。
**底层契约极小**：只要求 `streams::ReadResult Read(char*, size_t)` 与
`streams::WriteResult Write(const char*, size_t)`（`include/go2cpp/network/bufio_socket.hpp:8-9`）；
`net::SocketReader`/`SocketBatchWriter` 把 `net::Socket` 适配成这两个契约（同文件 `:15-18`）。
`bufio` **不拥有 fd、不设超时、不解析协议、不重试**；[`io`](io.md) 只等 fd 就绪（epoll），
真正的 `read/write` 在 Socket/Hook 层，`bufio` 只做用户态缓冲。

## 2. 源码布局（`wc -l` 实测，2026-11-27）

```text
include/go2cpp/bufio/           2495 行
  bufio.hpp            94   聚合入口（本身不定义类型）
  reader.hpp          759   Reader<ReaderT>、ReadRuneResult
  writer.hpp          668   Writer<WriterT>、Flush/FlushBatch
  scanner.hpp         439   Scanner<ReaderT>、SplitFunc 声明
  batch.hpp           108   FlushPolicy/BatchConfig/BatchEntry
  byte_span.hpp       154   ByteSpan（非拥有字节视图）
  result.hpp          135   Result<T>/Result<void>
  errors.hpp           73   7 个哨兵错误工厂
  limits.hpp           65   4096/16/100/64 KiB 常量
src/bufio/bufio.cpp   211   哨兵错误与 ScanLines/ScanWords/ScanBytes
tests/bufio/         4806   4 个测试 TU（4190 行）+ bench（616 行）
```

三个类是模板，头文件即可实例化；哨兵错误与预置 `SplitFunc` 有唯一定义（`src/bufio/bufio.cpp:71-199`），使用方必须链接 `go2cpp::bufio`。

## 3. 默认配置

`limits.hpp` 把 Go 默认值固化为 `inline constexpr`，四重上限分属不同维度：

| 常量 | 值 | 位置 | 准确含义 |
|---|---:|---|---|
| `kDefaultBufferSize` | 4096 B | `limits.hpp:45` | `Reader`（`reader.hpp:210`）、`Writer`（`writer.hpp:159`）、`Scanner`（`scanner.hpp:155`）默认缓冲 |
| `kMinBufferSize` | 16 B | `limits.hpp:48` | `ClampBufferSize` 下限（`:59-60`）；传 0 或小于 16 都提升到 16，**0 不是合法缓冲** |
| `kMaxConsecutiveEmptyReads` | 100 | `limits.hpp:51` | 连续「0 字节且无错误」上限，超过判 `IoErrNoProgress`；`Reader::fill`/`Scanner::ReadMore`/`Writer::Flush` 共用 |
| `kMaxScanTokenSize` | 64 KiB | `limits.hpp:54` | **只**约束 `Scanner` 单 token；`ReadString`/`ReadLine` 不受限（`ReadLine` 上限是缓冲容量） |

批量 flush 默认（`batch.hpp:83-91`）：`kHybrid`、`max_batch=64`（`:65`，硬上限 1024 对齐 `IOV_MAX`，
`:68`）、`threshold=4096`（`:71`）、`interval=100 µs`（`:74`）。定时检查惰性、无后台线程，收尾必须显式 `Flush()`/`FlushBatch()`。

## 4. 使用示例

签名与调用取自测试真实用例（`test_bufio.cpp:535-557`、`:854-877`、`:1028-1045`）：

```cpp
MemorySource source("one\ntwo\r\n\nlast");           // 测试内存源，按契约实现 Read
go2cpp::bufio::Reader<MemorySource> reader(source);   // 默认 4096
auto line = reader.ReadLine();                        // Result<std::string>
// line.ok() → Value()=="one"（CRLF 已去 '\r'）；EOF 用 streams::Is(..., IoEof()) 判定

MemorySink sink;
go2cpp::bufio::Writer<MemorySink> writer(sink);
writer.WriteString("abc"); writer.WriteByte('d'); writer.Flush();  // 析构不 flush

MemorySource lines("alpha\nbeta\n");
go2cpp::bufio::Scanner<MemorySource> scanner(lines);
while (scanner.Scan()) { const std::string token = scanner.Text(); }  // 默认 ScanLines
```

批量写：`BatchConfig config; config.max_batch = 256; writer.SetBatchConfig(config);` 后 `WriteString(...)` + `FlushBatch()`；四种策略由 `tests/bufio/test_bufio_batch.cpp:1-30` 覆盖。

## 5. 性能

来源：五维验收报告 [`five-dim-goapi-monitor-rdnet-cache-bufio.md`](../reports/t3/five-dim-goapi-monitor-rdnet-cache-bufio.md) §2（2026-11-27 现场复跑，WSL2；loadavg **0.25–0.99**，有并行 agent 负载，**非空载基线**）。
`go2cpp_bufio_batch_bench`，消息 256 B，3 次运行（Mmsg/s）：

| 批大小 | 三次 | 中位 |
|---:|---|---:|
| 16 | 3.34 / 3.55 / 3.24 | **3.24** |
| 64 | 4.73 / 4.98 / 4.79 | **4.79** |
| 256 | 5.88 / 6.13 / 5.93 | **5.93** |

`go2cpp_bufio_test` 内嵌 Reader 吞吐：1 轮丢弃（避免首次 mmap 缺页）后取 **5 轮 median = 20492.6 MiB/s**
（`test_bufio.cpp:1814-1836`，`kRounds=6`）。bench 不注册 ctest（`cmake/Go2CppTests.cmake:1513` 仅 `add_executable`），手动命令：

```bash
cmake --build .build-p204 --target go2cpp_bufio_batch_bench -j 8
./.build-p204/go2cpp_bufio_batch_bench            # 全量；加 --quick 缩短
```

## 6. 测试与验证

目标 `go2cpp_bufio`（`cmake/Go2CppModules.cmake:833`，别名 `:837`），4 条 ctest：

| ctest | 源码 | 关注点 |
|---|---|---|
| `go2cpp_bufio_test` | `tests/bufio/test_bufio.cpp`（2347 行） | Reader/Writer/Scanner 语义、边界、随机对照；**252,778 checks / 0 fail** |
| `go2cpp_bufio_api_cover_test` | `...test_bufio_api_cover.cpp`（277 行） | public API 覆盖补测；**76 checks / 0 fail** |
| `go2cpp_bufio_stress` | `...test_bufio_stress.cpp`（444 行） | 真实文件 `read(2)` 次数与吞吐，对比裸读 |
| `go2cpp_bufio_batch_test` | `...test_bufio_batch.cpp`（1122 行） | 四种策略/段/部分写/并发/TCP loopback |

注册位置：`cmake/Go2CppTests.cmake:1474`、`:1483`、`:1493`、`:1508`；bench 在 `:1513`。
checks 来自五维报告 §2 的现场复跑；测试自身在 `test_bufio.cpp:2339`、`test_bufio_api_cover.cpp:270` 打印。

```bash
cd /UserData/CodexWorkSpace/Go2cpp
ctest --test-dir .build-p204 -R 'bufio' --output-on-failure   # 期望 4/4 passed
```

> 平台差异：`go2cpp_bufio_test`/`go2cpp_bufio_stress` 在 WIN32 仍构建；批量测试与 bench 走真实 TCP，
> 被 `if (NOT WIN32)` 排除（`Go2CppTests.cmake:1500`）。
