# distributed 模块 A3 基准报告

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 日期：2026-11-12
- 代码版本：`5629652`（`docs: bento/logging A3 基准——纯通道与 file/buffered/rotating 达标，端到端与 MemorySink 未达标`）
- 基准验证时 HEAD：`5629652`；报告写入时 HEAD 前进到 `9ed2614`（仅改 `src/debug/debug_server.cpp`；`src/distributed`、`include/go2cpp/distributed`、`cmake/Go2CppDistributed.cmake` 在 `5629652..9ed2614` 无 diff，基准结论仍对应 `5629652` 的 distributed 代码）。
- 真树：`/UserData/CodexWorkSpace/Go2cpp`（非 `E:\CodexWorkspace\Go2Cpp` 旧副本）
- 机器：AMD Ryzen 9 8945HX（12 逻辑核，WSL2 Ubuntu），内核 `6.6.87.2-microsoft-standard-WSL2`
- 绑核：全程 `taskset -c 2`；运行前 `/proc/loadavg = 1.79 1.45 0.87`，核 10 上有并行 `bench` 进程（109% CPU），故避开核 0/1/10，固定核 2。
- 每场景 5 轮；每轮时长按「样本 0.1–1 s」标准自动重复（`repeat` 倍数记录在原始值里），ns/op = 轮内总耗时 / 轮内总操作数。
- 仓库零改动：基准程序均为 `/tmp` 下的临时驱动（`a3_bench.cpp`、`a3_industry.cpp`、`a3_trace_rss.cpp`、`a3_otel_only.cpp`），未写入仓库；`git status --porcelain` 仅显示他人未跟踪文件。

## 1. 结论摘要

| A3 项 | 结果 | 判定 |
|---|---|---|
| 5 轮中位 + CV < 5% | 全部场景 CV ≤ 4.00% | **达标** |
| 绑核 | `taskset -c 2`，核 10 被并发占用已换核 | **达标** |
| trace 传播 vs 工业（OTel trace context） | 1.739x（map 口径）/ 1.842x（纯编解码口径） | **未达标**（要求 ≤ 1.1x） |
| trace 传播 vs CRC32 基线 | 2.249x（口径不同，见 §5） | 参照项 |
| trace 传播 vs xxHash64 基线 | 25.88x（口径不同，见 §5） | 参照项 |
| RSS vs 工业（同口径 trace-only） | 3584 KB vs 3584 KB = 1.00x | **达标**（≤ 1.5x） |
| 数据量（wire bytes）vs OTel traceparent | 72 B vs 55 B = 1.309x | **达标**（≤ 1.5x） |
| 指令数 | `libgo2cpp_distributed.a` 79682 条；trace 运行期 3699 insn/op（OTel 2140） | 已记录 |

一句话：**基准本身稳定（CV<5%、绑核、样本 0.1–1 s），路由/注册/发现 ns/op 已量化；trace 传播相对 OTel trace context 编解码为 1.74–1.84x，未达到 1.1x 的 A3 门槛。**

## 2. 构建与运行命令

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -B .build-a3-dist -DCMAKE_BUILD_TYPE=Release
cmake --build .build-a3-dist --target go2cpp_distributed_scenarios_test -j8
# 产物：.build-a3-dist/libgo2cpp_distributed.so.0.1.0（默认 BUILD_SHARED_LIBS=ON，不生成 .a）
#       .build-a3-dist/go2cpp_distributed_scenarios_test
```

临时基准驱动的编译（链接行取自 `CMakeFiles/go2cpp_distributed_scenarios_test.dir/link.txt`）：

```bash
B=/UserData/CodexWorkSpace/Go2cpp/.build-a3-dist
g++ -O3 -DNDEBUG -std=c++17 -Iinclude /tmp/a3_bench.cpp -o /tmp/a3_bench \
  -Wl,-rpath,$B $B/libgo2cpp_distributed.so.0.1.0 $B/libgo2cpp_relay.so.0.1.0 \
  $B/libgo2cpp_metrics.so.0.1.0 $B/libgo2cpp_network.so.0.1.0 $B/libgo2cpp_sync.so.0.1.0 \
  $B/libgo2cpp_net_addr.so.0.1.0 $B/libgo2cpp_io.so.0.1.0 $B/libgo2cpp_context.so.0.1.0 \
  $B/libgo2cpp_error.so.0.1.0 $B/libgo2cpp_scheduler.so.0.1.0 $B/libgo2cpp_fiber.so.0.1.0 \
  $B/libgo2cpp_platform.so.0.1.0 $B/libgo2cpp_log.so.0.1.0 $B/libgo2cpp_hash.so.0.1.0 -pthread

g++ -O3 -DNDEBUG -std=c++17 -Iinclude /tmp/a3_industry.cpp -o /tmp/a3_industry -lz -ldl -pthread
g++ -O3 -DNDEBUG -std=c++17 -Iinclude /tmp/a3_trace_rss.cpp -o /tmp/a3_trace_rss -pthread
g++ -O3 -DNDEBUG -std=c++17 -Iinclude /tmp/a3_otel_only.cpp -o /tmp/a3_otel_only -pthread

taskset -c 2 /tmp/a3_bench      # 三个要求场景 + RSS
taskset -c 2 /tmp/a3_industry   # 同窗口工业对比（OTel 规范 / CRC32 / xxHash）
taskset -c 2 /tmp/a3_trace_rss  # trace-only RSS + 指令数
taskset -c 2 /tmp/a3_otel_only  # OTel-only RSS + 指令数
```

场景定义（与任务口径对齐）：

- `trace_propagation_map`：每次 `InjectTrace(map)` + `ExtractTrace` + `ChildSpan()`，即一次跨节点传播；单遍 10 万次。
- `trace_codec`：`ToHeader()` + `TryParseHeader()` + `ChildSpan()`（不含 map 层）；单遍 10 万次。
- `consistent_hash_route`：8 个实例 × 64 虚节点 `container::Map`，`Get("order-N")`；单遍 10 万次。
- `service_register_release`：`Coordinator::RegisterService` + `ReleaseLease` 完整注册/释放；单遍 1 万次。
- `service_discovery_lookup`：8 实例注册后 `ServiceRegistry::Lookup` 返回实例表；单遍 1 万次。

## 3. 三场景基准（5 轮，绑核 2，原始值）

### 3.1 trace 传播（单遍 10 万次）

| 轮 | trace_propagation_map ns/op | trace_codec ns/op |
|---|---|---|
| 1 | 218.866 | 205.552 |
| 2 | 218.201 | 211.615 |
| 3 | 218.922 | 214.142 |
| 4 | 215.476 | 211.639 |
| 5 | 214.565 | 206.663 |
| **中位** | **218.201** | **211.615** |
| CV | 0.94% | 1.74% |
| 每轮样本 | 50 万 op（10 万 × 5 遍），≈0.109 s | 50 万 op，≈0.106 s |

### 3.2 一致性哈希路由（单遍 10 万次）

| 轮 | 1 | 2 | 3 | 4 | 5 | 中位 | CV |
|---|---|---|---|---|---|---|---|
| ns/op | 23.473 | 24.429 | 24.337 | 24.529 | 24.499 | **24.429** | 1.82% |

每轮 410 万–430 万 op（10 万 × 41–43 遍），≈0.100–0.102 s。

### 3.3 服务注册/发现（单遍 1 万次）

| 场景 | 轮 1 | 轮 2 | 轮 3 | 轮 4 | 轮 5 | 中位 | CV |
|---|---|---|---|---|---|---|---|
| register+release ns/op | 234.588 | 226.317 | 232.588 | 234.341 | 234.523 | **234.341** | 1.52% |
| discovery lookup ns/op | 533.530 | 536.637 | 537.046 | 530.028 | 528.869 | **533.530** | 0.70% |

register 每轮 43 万–45 万 op（1 万 × 43–45 遍）≈0.101 s；lookup 每轮 19 万 op（1 万 × 19 遍）≈0.101 s。

> 说明：为满足「单样本 0.1–1 s」，每轮跑多遍单遍规模（10 万/1 万），ns/op 按轮内总耗时/总 op 计算；单遍规模本身仍严格是任务要求的 10 万/10 万/1 万。

## 4. RSS

| 进程 | 峰值 RSS（`getrusage`/`time -v`） | 当前 RSS |
|---|---|---|
| 主基准（trace+路由+注册+发现，含 Coordinator/8 注册句柄/后台线程） | 10216 KB（time 未测） | 7756 KB |
| g2c trace-only（同结构、仅 map 传播） | 3584 KB（time -v: 3840 KB） | 3584 KB |
| OTel trace-only（同结构） | 3584 KB（time -v: 3840 KB） | 3584 KB |

- **同口径判定**：trace-only g2c / OTel = **1.00x ≤ 1.5x，达标**。
- 主基准 10216 KB 与工业程序 3968 KB 的 2.57x **不作为判定**：主基准进程还包含 Coordinator 清扫线程、8 个自动续约句柄（每个 2 线程）与注册表，属于「服务注册/发现」场景的运行时成本，不是 trace 编解码的内存开销。

## 5. 工业对比

### 5.1 对照实现与可得性

| 对照组 | 实现 | 版本/来源 | 说明 |
|---|---|---|---|
| OTel trace context 编解码 | **未安装官方 SDK**（无 `libopentelemetry*`、无头文件，`dpkg -l` 无 opentelemetry 包） | — | 改用 **W3C Trace Context `traceparent` 规范格式**手写编解码作为等价对照：`00-<32hex trace>-<16hex span>-01`（55 B），与 OTel 线上格式一致；**明确标注这不是 OTel SDK 本身** |
| CRC32 | zlib `crc32()` | 系统 zlib（`/usr/include/zlib.h`） | 对同一条 72 B header 计算校验和；口径是「哈希」而非「编解码」，仅作字节处理吞吐参照 |
| xxHash | `libxxhash0 0.8.2` 的 `XXH32/XXH64`（无 dev 头文件，经 `dlopen("libxxhash.so.0")` 调用） | Ubuntu 24.04 `libxxhash0` | 同上，仅作参照 |

### 5.2 同窗口原始值（同一进程、相邻轮次，绑核 2）

| 轮 | g2c_trace_map | g2c_trace_codec | otel_traceparent_map | otel_traceparent_codec | crc32_zlib_72b | xxh64_72b | xxh32_72b |
|---|---|---|---|---|---|---|---|
| 1 | 228.264 | 226.611 | 132.497 | 126.749 | 106.926 | 8.933 | 9.078 |
| 2 | 229.451 | 228.273 | 128.212 | 128.782 | 101.316 | 8.948 | 9.041 |
| 3 | 231.699 | 230.682 | 133.855 | 117.966 | 102.976 | 9.389 | 9.005 |
| 4 | 239.241 | 226.435 | 133.342 | 118.133 | 102.474 | 8.947 | 9.052 |
| 5 | 231.544 | 218.791 | 133.178 | 123.031 | 104.493 | 8.930 | 8.820 |
| **中位** | **231.544** | **226.611** | **133.178** | **123.031** | **102.976** | **8.947** | **9.041** |
| CV | 1.84% | 1.97% | 1.73% | 4.00% | 2.09% | 2.23% | 1.15% |

独立 trace-only 程序（同结构、仅一个场景）交叉验证：

| 轮 | 1 | 2 | 3 | 4 | 5 | 中位 |
|---|---|---|---|---|---|---|
| g2c `a3_trace_rss` ns/op | 227.904 | 225.558 | 225.959 | 227.296 | 226.463 | 226.463 |
| OTel `a3_otel_only` ns/op | 107.647 | 107.388 | 107.562 | 107.292 | 107.720 | 107.562 |

独立程序口径下 g2c/OTel = **2.10x**；同窗口口径 1.74x（OTel 版在工业程序同进程内因代码布局/多场景状态略慢）。两个口径都超过 1.1x，结论不受口径影响。

### 5.3 比值与判定

| 比较 | 比值 | 判定 |
|---|---|---|
| g2c_trace_map / otel_traceparent_map | **1.739x** | 未达 1.1x |
| g2c_trace_codec / otel_traceparent_codec | **1.842x** | 未达 1.1x |
| g2c_trace_map / crc32_zlib_72b | 2.249x | 仅参照（哈希 vs 编解码） |
| g2c_trace_map / xxh64_72b | 25.88x | 仅参照（哈希 vs 编解码） |
| 数据量：72 B / 55 B | **1.309x** | 达标（≤1.5） |
| RSS：g2c trace-only / OTel trace-only | **1.00x** | 达标（≤1.5） |

## 6. 指令数

### 6.1 静态指令数（`libgo2cpp_distributed.a`）

构建默认 `BUILD_SHARED_LIBS=ON`，仓库只产出 `libgo2cpp_distributed.so.0.1.0`。为满足「指令数（`libgo2cpp_distributed.a`）」口径，将同一批目标文件（`CMakeFiles/go2cpp_distributed.dir/src/distributed/*.o`，9 个）打包成本地 `/tmp/libgo2cpp_distributed.a` 后统计：

| 对象 | 指令数（`objdump -d` 行计数） |
|---|---|
| `/tmp/libgo2cpp_distributed.a`（9 个 .o 打包） | **79682** |
| `libgo2cpp_distributed.so.0.1.0`（同源共享库） | 76535 |

库内热点函数（指令数前 8，`objdump -d -C`）：

| 函数 | 指令数 |
|---|---|
| `Coordinator::SerializeSnapshotLocked()` | 2460 |
| `Coordinator::Restore()` | 2437 |
| `MetadataStore::OpenWal()` | 2288 |
| `Coordinator::Snapshot()` | 2109 |
| `detail::LeaseSession::RenewNow()` | 1545 |
| `ServiceRegistry::Register(...)` | 1494 |
| `vector<ServiceInstance>::_M_realloc_insert` | 1360 |
| `MetadataStore::Put(...)` | 1269 |
| `Coordinator::LookupService(...)` | 986 |
| `Coordinator::RegisterService(...)` | 604 |
| `Coordinator::RenewLease(...)` | 280 |
| `Coordinator::ReleaseLease(...)` | 130 |

### 6.2 运行期指令数（`perf stat -e instructions:u`）

| 进程 | instructions | cycles | IPC | insn/op | cycles/op |
|---|---|---|---|---|---|
| g2c trace-only（50 万 op） | 1,849,496,937 | 754,089,015 | 2.45 | **3699** | 1508 |
| OTel trace-only（50 万 op） | 1,069,990,588 | 299,101,869 | 3.58 | **2140** | 598 |
| 主基准整程序（5 场景混合） | 45,380,662,130 | 13,933,216,412 | 3.26 | 7683（混合均值） | 2360 |

trace 的 insn/op 比 = **1.729x**，cycles/op 比 = 2.52x；IPC 2.45 vs 3.58，说明 g2c 每次传播的依赖链更长（hex 往返校验与多次字符串分配），而非单纯指令膨胀。

## 7. 未达标项与原因

1. **trace 传播未达「≤ 工业实现 × 1.1」**：同窗口 1.739x（map）/1.842x（codec），独立程序 2.10x。原因（读 `include/go2cpp/distributed/trace.hpp` 确认，未改实现）：
   - 线上格式 72 B，比 W3C traceparent 的 55 B 多一个 17 B 的 parent 段（+30.9%），`ToHeader()` 需多格式化/多拷贝一段；
   - `TryParseHeader()` 为区分「合法全 0 parent」与「非法字符」，对 span/parent 各做一次 `ToString()` 往返比较（`span.ToString() != span_text`），每次解析多 2 次 16 B `std::string` 构造与堆分配；
   - `ToHeader()` 逐段 `append`，`std::string` 多次扩容/拷贝；
   - `InjectTrace/ExtractTrace` 每次用 `std::string(kTraceHeader)` 构造临时 key，map 查找/插入产生额外分配。
   - 可优化方向（本任务不改实现）：逐字符解析并就地校验、一次性构造 72 B、静态 `std::string` key 或 `string_view` 异构查找、去掉往返 `ToString`。
2. **与 CRC32 / xxHash 基线的 2.25x / 25.9x 不作为达标判定**：CRC32/xxHash 是 72 B 字符串的哈希，g2c 是「格式化 + 解析 + 派生 span」，操作不同；此两项仅给出工业字节处理吞吐上限（CRC32 ≈ 0.70 GB/s、XXH64 ≈ 8.05 GB/s、XXH32 ≈ 8.04 GB/s，按 72 B / ns 折算）。
3. **路由/注册/发现无同口径工业基线**：一致性哈希对照需要 Go `groupcache/consistenthash` 或等价实现（本环境无 Go 工具链，未安装），服务注册/发现没有可直接对比的开源同构实现，因此这三项的 `×1.1` 判定记为 **N/A（无对照）**，不是「达标」。
4. **OpenTelemetry 官方实现缺失**：环境无 `libopentelemetry-cpp`（`dpkg -l | grep -i opentelemetry` 为空，`/usr/include/opentelemetry` 不存在）。按任务允许的「若无则记录原因」，以 W3C Trace Context 规范格式手写编解码作为等价对照，并已在 §5.1 明确标注。

## 8. 功能验证旁证

```bash
taskset -c 2 .build-a3-dist/go2cpp_distributed_scenarios_test
# 输出尾部：
# [A2] distributed.a2 完成：累计失败=0 总操作=700000
# distributed_scenarios_test: all scenarios passed
```

场景测试全过（7 个场景 + a2 大数据/随机/混合，累计失败 0），说明基准所用构建产物功能正常；本报告未修改任何仓库文件。

## 9. 复现性说明

- 基准驱动源码在 `/tmp/a3_bench.cpp`、`/tmp/a3_industry.cpp`、`/tmp/a3_trace_rss.cpp`、`/tmp/a3_otel_only.cpp`（WSL 临时目录，不入库）。
- 原始输出保存在 `/tmp/a3_bench_raw.txt`、`/tmp/a3_industry_raw.txt`、`/tmp/a3_perf.err`。
- 复现时按 §2 命令重建；若 `/tmp` 已清理，可按 §3/§5 的场景定义重写驱动（关键循环：`InjectTrace/ExtractTrace/ChildSpan`、`container::Map::Get`、`Coordinator::RegisterService/ReleaseLease`、`ServiceRegistry::Lookup`）。
- 统计脚本：`/tmp/a3_stats.py`（5 轮中位/CV/比值）。
