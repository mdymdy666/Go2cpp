# T3 数据与工具组审计报告（module-audit-data）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> **真树** `/UserData/CodexWorkSpace/Go2cpp`（非 `E:\CodexWorkspace\Go2Cpp` 旧副本）｜**分支** `feat/isolated`｜**HEAD** `d39f6600c52e01d06b6adca4b49333e5f1be9807`（`git log -1`，2026-11-26 13:49:02，revert distributed fencing；容器基线 `2089811` 之后无改动）
> **范围** `include/go2cpp/container/`、`src/{storage,json,encoding,hash,compress,math,tools,metrics,debug}/`、`tests/{container,storage,json,bench}/`
> **方法** 只读代码/文档审查 + 单目标 `ninja -j4` + 直接运行既有测试/bench 二进制（`.build-p204`、`.build-kinline`、`.build-kinline-asan`）+ ASan 探针。**未 commit、未跑全量 ctest**。
> **工作树状态** 2 个未跟踪文件（非本次产生）：`include/go2cpp/container/.write_probe.txt`（内容 `probe`）、`scripts/run_tunnel_pair.py` —— 见 P3-9。

## 1 正确性

| 模块 | 测试文件 | 当前 HEAD 现场复核（命令/结果） |
|---|---|---|
| container（KInline 9 容器） | 12 个，`test_kinline.cpp` 2137 行 | `go2cpp_kinline_test` → **checks=376906 failures=0**；ASan/UBSan 版同结果、0 sanitizer 报告 |
| json | 20 个 | `go2cpp_json_test_json_parser` → **27634 checks / 98 ms，PASS**；`json_test_stream` 单跑 **184 checks PASS** |
| storage | 17 个 | `kv_test` **2438133 checks / 0 fail**、`queue_test` **59209**、`watch_test` **111205**、`storage_audit_test` **62 / 0 fail** |
| encoding | 8 个 | `go2cpp_encoding_test` rc=0，`all checks passed`（不打印 checks 数） |
| hash | 6 个 | `go2cpp_hash_test` rc=0，`all checks passed`（不打印 checks 数） |
| compress / metrics | 11 / 5 个 | `compress` **checks=1540**；`metrics` **checks=2293 failures=0** |
| math / debug | 4 / **0 个单测** | `tests/math` 有 4 个测试文件；`tests/debug` 只有 demo/bench/e2e 脚本（P2-7） |

- **边界覆盖**：KInline 有 empty/1/N/N+1/4N/大对象/非平凡元素用例（`tests/container/test_kinline.cpp:1817-1910`），异常注入 `ThrowingType`（`:1520-1665`），const/noexcept（`:1690-1782`），适配器（`:1010-1062`）。json 有深嵌套/错误路径/数字契约/扫描器专项；storage 有恢复/并发/跨平台。
- **已知 flaky**：`json_test_stream` 跑批环境 flaky（单跑 3/3 绿，本次 184 checks 绿）；`os_test` 并行 flaky（非本组）。均已在 `docs/reports/t3/acceptance-2026-11-24.md:89` 记录并由跑批脚本 SKIP。
- **新发现（P1）**：`KInlineUnorderedMap::erase(first,last)` 当 `last` 为**内联迭代器**时必崩。探针（4 行代码，ASan）复现：`k_inline_unordered_map.hpp:310-318` 循环内每删一个内联元素都把后续元素前移，`last.m_index` 不随之更新；删空后 `first` 变成 `end()`（heap 模式），`last` 仍是内联模式，两者永不相等 → 继续 `erase(end())` → `:272` 解引用空桶数组。ASan 报 `SEGV on address 0x0`、UBSan 报 `load of null pointer`（`k_inline_unordered_map.hpp:272`，调用栈 `:312`）。`KInlineUnorderedSet` 同构（`k_inline_unordered_set.hpp:284-292`），`KInlineMap/Set` 为别名同样受影响。测试**完全未覆盖**区间 erase（grep 仅有 `erase(key)`/`erase(pos)`）。

## 2 默认配置

| 项 | 默认值 | 位置 | 评价 |
|---|---|---|---|
| `KInlineUnorderedMap/Set`、`KInlineList`、`KInlineMap/Set` | `N = 8` | `k_inline_unordered_map.hpp:62`、`unordered_set:49`、`list:79`、`map:45`、`set:38` | 合理：8 对小表线性扫描优于哈希；文档建议按实际键数 1–2 倍设置 |
| `KInlineString` | `N = 15`（SSO） | `k_inline_string.hpp:143` | 与 libstdc++ SSO 对齐；代价 `sizeof=40B`（std::string 32B），文档未量化 |
| `KInlineDeque/Stack/Queue` | `KInlineDefaultCapacity<T>() = 512/sizeof(T)`（int=128） | `k_inline_deque.hpp:129-132,152`；`stack:54`、`queue:50` | 合理：512B 块兼顾 cache 与分配次数；`N` 同时是块大小 |
| `KInlineVector` | **无默认 N**（必须显式指定） | `tools/k_inline_vector.hpp:59` | 与文档表一致；对 `priority_queue` 用法需调用方显式给 N |
| storage `Options` | memtable 8 MiB、block 4 KiB、max_sstables 4、write_buffer 1 MiB、bloom 10 bit、`sync_writes=false`、`use_mmap=true`、`create_if_missing=true` | `include/go2cpp/storage/kv.hpp:28-55` | 与 `docs/modules/storage-kv.md:19,86,165` 一致；`sync_writes=false` 是吞吐优先，**与用户「高可用」优先级存在张力**（P3-10） |
| metrics | `Registry::Default()` 进程级延迟单例；Endpoint 需显式 `Start()`；无默认采集/导出线程 | `src/metrics/metrics.cpp:1054-1055`、`include/go2cpp/metrics/endpoint.hpp:7-23` | 默认「零开销」，合理；但 metrics 模块默认参与构建（见 §3 裁剪缺口） |

## 3 扩展性

- **STL 一致性（基本可用）**：成员类型齐全（`k_inline_unordered_map.hpp:69-79`、`tools/k_inline_vector.hpp:62-72`、`k_inline_deque.hpp:160-166`）；迭代器类别正确标注 `forward`（map:619/set:551）、`bidirectional`（list:688）、`random_access`（deque:958），vector 直接用 `T*`（满足随机访问）。`KInlineVector` 可直接作为 `std::priority_queue` 底层（`test_kinline.cpp:1010-1062` 实测可用，pq 场景小档 1.42x/中档 1.06x）。
- **语义限制**（文档已列，`docs/modules/k-inline-containers.md:103-120`）：无 allocator、无有序 map/set、无 `rehash/reserve/bucket_*`、swap O(n)、deque push_front 特定失效、移动非 noexcept。
- **契约不一致（P2-2）**：`KInlineUnorderedMap/Set` 的 `static_assert` 只要求 `V` 可移动（`k_inline_unordered_map.hpp:66`），但迁移用**拷贝**构造（`:561`），move-only `V`（如 `unique_ptr`）在堆增长时编译失败且无明确报错；与「V 要求可移动构造」的注释（`:60`）不符。
- **裁剪覆盖（P2-5，重要）**：`GO2CPP_MODULE_<NAME>` 共 14 core + 15 upper（`cmake/Go2CppTrimming.cmake:24-33`），但仅 15 个模块映射到能力开关（`:71-97`，及 tools→CLI/MCP `:99-102`）。**container/json/encoding/hash/compress/math/metrics/debug 的开关未被任何构建脚本引用**：`cmake/Go2CppModules.cmake:53,323,365,374,387,400,510,535` 的 `add_library` 全部无条件；`tests/` 也无 `GO2CPP_MODULE_` 引用。`GO2CPP_MODULE_STORAGE` 还被映射到 `GO2CPP_WITH_SQLITE`（`:78`），语义错位（storage 引擎 ≠ sqlite）。结论：数据组 8 个模块「看似可裁、实际不裁」。

## 4 性能

**现场复测**（2026-11-26，`taskset -c 2`，`.build-kinline/go2cpp_kinline_bench`，5 轮中位，~200k ops/场景，CV 0.16–6.75%）：

| 场景 | 小档 | 中档 | 大档 |
|---|---|---|---|
| deque | **1.74** | **1.28** | **1.14** |
| list | **1.67** | **1.78** | **1.27** |
| string | **1.27** | **1.05** | **1.15** |
| unordered_map | **3.08** | **1.50** | **1.09** |
| unordered_set | **3.27** | **1.27** | **1.12** |
| priority_queue（KInlineVector 底） | **1.42** | **1.06** | **0.99** |

- 对照 `docs/modules/k-inline-containers.md:49-54`（小 1.90/2.08/1.25/3.14/3.40/1.41；中 1.23/1.83/1.01/1.49/1.33/1.10；大 1.04/1.28/1.11/1.08/1.11/0.97）：**大档全部持平或更优**（deque 1.04→1.14、string 1.11→1.15），中档全部 ≥1.05，**无功能性回归**。小档 deque/list 比文档低 8–20%（1.74 vs 1.90、1.67 vs 2.08），CV 6.75% 偏高，疑本机负载；未复现历史峰值但仍在 >1.6x 区间。
- 任务口径「中 ≥0.83」比文档/实测更宽（当前最低 1.05）；「大 1.04/1.11」与实测 1.14/1.15 一致。
- **json**：基线 `docs/perf/bench-json-vs-industry.md`（2026-11-10，HEAD `255f34b`）：1 MB 解析对 Go 2.69x、序列化 1.10x；对 nlohmann 解析 1.39x、序列化 0.52x；对 RapidJSON/simdjson 0.34x/0.09x（DOM 架构选择）。本次未重跑，无新回归证据。
- **storage**：`tests/bench/results/persistence_20261021-*` 为 2026-10-21 数据，未在 HEAD 复跑；**storage bench 回归未知**（P3，建议纳入本轮基线）。

## 5 API 覆盖

| 模块 | public API（代表） | 测试覆盖 | 缺口 |
|---|---|---|---|
| KInline deque/list/string/vector | 构造/赋值/容量/元素访问/迭代器/修改/比较/swap | 全面（含对拍 std、异常、noexcept、边界） | vector 无 insert/erase（设计子集） |
| KInline UnorderedMap/Map | insert/emplace/erase(pos/key/range)/find/at/[]/clear/swap/==/迭代器 | 单键与单迭代器覆盖（`test_kinline.cpp:1120-1133,1221`） | **`erase(first,last)` 未覆盖且崩溃**（P1-1）；`insert(first,last)` 区间未覆盖；`inline_capacity` 未覆盖 |
| KInline UnorderedSet/Set | 同上 | `:1294-1329,1373` | 同上（`erase(first,last)` 未覆盖，同构缺陷） |
| json | Parse/Serialize/Reader/Writer/Pointer/Scan/Decimal/Escape | 20 文件专项，parser 27,634 checks | 无统一 API 覆盖矩阵（按文件散落） |
| storage | DB/KV/ORM/Queue/Watch/Memcache/LevelDB | 17 文件、kv 2.44M checks | `public_api_gap_test` 存在，但 orm/leveldb 未在本次跑 |
| encoding/hash/compress | Base64/Hex/Binary/CSV、CRC/SHA/MD5、Deflate/Gzip/Zlib | 专项 + 随机 + 对拍 | 测试不打印 checks 数，无法量化 |
| metrics/debug | Counter/Gauge/Histogram/Endpoint；DebugDump/EventRing/Server/Diagnostic | metrics 2,293 checks；**debug 无单测** | debug 模块（含 3,718 行 `diagnostic_agent.cpp`）无回归门禁（P2-7） |

## 6 安全审计（6 项）

1. **溢出/边界**：`static_assert(N>=1)` 覆盖 map:64、deque:154、vector:74；`KInlineVector` 扩容有 `length_error`（`tools/k_inline_vector.hpp:386-387`）；`KInlineString` 有 `length_error`（`k_inline_string.hpp:262+` 的 `Assign`）。**风险**：`MigrateInlineToHeap` 用栈数组 `Node* staging[N]` / `size_type buckets[N]`（`k_inline_unordered_map.hpp:556-557`、set:488-489），N 取大值即栈溢出（P2-3）。
2. **未初始化读**：`KInlineString` 默认构造写 `m_inline[0]='\0'`（`:166-167`）；桶数组 `memset` 清零（`unordered_map:128-131`）✓。但**无 MSan/Valgrind 证据**，ASan/UBSan 不检测未初始化读。
3. **异常安全**：`ThrowingType` 注入覆盖 push/emplace/insert/realloc（`test_kinline.cpp:1593-1665`）；但分配**失败**无法注入（`:59-68` 仅计数、不抛 `bad_alloc` 的开关），OOM 路径未测（P3-8）。已发现异常路径泄漏：`Rehash` 的 `operator new` 在 `try` 之外（`:513-514`），失败时 `new_buckets` 泄漏；`InsertNode` 的 placement-new 前裸内存（`:491`）在 `Node` 构造抛异常时泄漏（P2-4）。
4. **零 STL 容器依赖**：`include/go2cpp/container/k_inline_*.hpp` 与 `include/go2cpp/tools/k_inline_vector.hpp` 的 include 列表无 STL 容器头，grep `std::(vector|map|set|unordered_*|deque|list|string)` = 0（文档 `k-inline-containers.md:127-128` 声明，本次复核成立）。注意 `k_inline_map.hpp:8-9` 的旧注释仍写「>N 迁移 标准库 unordered_map」，与实现矛盾（P2-6）。
5. **ASan/UBSan**：本次在 `.build-kinline-asan` 重新 ninja（no work to do）后跑 `go2cpp_kinline_test`：**376,906 checks、0 failures、0 sanitizer 报告**。覆盖范围**仅 KInline**；json/storage/encoding/hash 未在 sanitizer 下复跑（历史验收称全量 0 报告，无当前 HEAD 证据）。
6. **其他**：区间 erase 已实证空指针解引用（P1，ASan/UBSan 双报）；未发现越界写；`erase(pos)` 对失效迭代器仍是 UB（与 std 一致）。

## 7 文档

- `docs/modules/k-inline-containers.md`（138 行）：9 容器表、三档性能、限制清单与代码一致；`checks=376906` 与本次一致；`grep=0` 声明成立；差异表（各头文件顶部）与实现基本一致。**缺**：区间 erase 的崩溃/未测、move-only `V` 限制、大 N 栈数组风险、`KInlineMap` 注释陈旧。
- **缺失指定文档**：`docs/modules/json.md`、`docs/modules/container.md`、`docs/modules/storage.md` 不存在，且 `git log --all` 无历史（P2-5）。storage 有 5 篇子文档（`storage-kv/orm/leveldb/sqlite/features.md`，默认值与 `kv.hpp` 一致）；json 仅有 `docs/json-number-contract.md` 与 `docs/perf/bench-json-vs-industry.md`。
- `include/go2cpp/container/container.hpp:37-40` 仅转发 Heap/List/Ring，**不聚合 9 个 KInline 容器**，与「container 模块汇总入口」定位不符；KInline 实际入口分散在 `container/k_inline_*.hpp` 与 `tools/k_inline_vector.hpp`（P2-6）。

## 8 结论

**四维评级**：正确性 **B+**（376,906 + 2.44M checks 全绿，但存在 P1 公开 API 崩溃）；性能 **A-**（三档达标、大档优于历史、无回归）；扩展性 **B**（STL 类型/迭代器/适配器一致，但裁剪开关对数据组无效、无 allocator、move-only V 不可用）；文档 **B-**（KInline 文档准确，但缺 3 篇指定文档 + 2 处陈旧/矛盾描述）。**安全 B**（ASan/UBSan 0 报告、零 STL 依赖成立；但 OOM 泄漏、栈数组、区间 erase 解引用为空）。

### Top 10 问题

| # | 优先级 | 问题（file:line） | 影响 | 修复建议 |
|---|---|---|---|---|
| 1 | **P1** | `KInlineUnorderedMap::erase(first,last)` 内联区间删空后 `erase(end())` 空指针解引用（`k_inline_unordered_map.hpp:310-318` → `:272`）；Set 同构（`k_inline_unordered_set.hpp:284-292`） | 公开 API 崩溃（ASan/UBSan 实证） | 区间删除改为「先算 count 再循环 `erase(begin())`」或一次性搬移；补 `erase(begin(), begin()+k)` 测试 |
| 2 | P2 | move-only `V` 与契约不符：`static_assert` 只查可移动（`:66`），迁移却拷贝（`:561`） | `unique_ptr` 等无法用于 Map/Set | 迁移改为移动构造，或加 `static_assert(is_copy_constructible<V>)` 并改文档 |
| 3 | P2 | `MigrateInlineToHeap` 栈数组 `Node* staging[N]`（`:556-557`、set:488-489） | N 取大值栈溢出/崩溃 | 改堆分配或分块；或 `static_assert(N <= 256)` |
| 4 | P2 | `Rehash` 的 `operator new` 在 try 外（`:513-514`）；`InsertNode` 裸内存（`:491`） | 分配失败泄漏（OOM 路径） | RAII 包装（`unique_ptr` 自定义 deleter）；补分配失败注入测试 |
| 5 | P2 | `GO2CPP_MODULE_*` 对数据组 8 模块不生效：无条件 `add_library`（`cmake/Go2CppModules.cmake:53,323,365,374,387,400,510,535`），映射表仅 15 项（`Go2CppTrimming.cmake:71-97`）；`storage`→`WITH_SQLITE` 语义错位（`:78`） | 无法按模块裁剪，镜像/依赖面失控 | 为每个 core 模块加 `if(GO2CPP_MODULE_X)` 包裹目标/测试；修正 storage 映射 |
| 6 | P2 | `docs/modules/{json,container,storage}.md` 缺失（`git log --all` 无历史）；`container.hpp:37-40` 不聚合 KInline；`k_inline_map.hpp:8-9` 陈旧注释 | 新用户找不到入口/文档 | 补 3 篇文档；`container.hpp` 增加 KInline 转发（注意编译时间）；删陈旧注释 |
| 7 | P2 | `debug` 模块无单元测试（`tests/debug` 仅 demo/bench/e2e；`src/debug/diagnostic_agent.cpp` 3,718 行） | 诊断代理/事件环无回归门禁 | 至少补 EventRing/Dump 单测 + 现有 demo 纳入 ctest |
| 8 | P3 | 测试无分配失败注入（`test_kinline.cpp:59-68` 仅计数） | OOM 异常路径（P2-4）永远测不到 | 加 `g_fail_after` 开关，覆盖 Rehash/Migrate/InsertNode 失败 |
| 9 | P3 | 工作区未跟踪文件：`include/go2cpp/container/.write_probe.txt`、`scripts/run_tunnel_pair.py` | 审计基线不干净、易误提交 | 删除探针文件；`run_tunnel_pair.py` 决定入库或删除 |
| 10 | P3 | storage 默认 `sync_writes=false`（`kv.hpp:48`；`storage-kv.md:19`） | 崩溃可能丢最后一段已确认写，与「高可用」优先级张力 | 部署文档显著提示，或提供 `sync_writes=true` 的 durability 档位/预设 |
