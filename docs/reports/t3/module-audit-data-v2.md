# T3 v2 数据组工业级巡检报告（module-audit-data-v2）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> **真树** `/UserData/CodexWorkSpace/Go2cpp`（WSL2，非 `E:\CodexWorkspace\Go2Cpp` 旧副本）｜**分支** `feat/isolated`｜**HEAD** `5270313`（`git log -1`，2026-11-26）｜**工作树** 仅未跟踪 `scripts/run_tunnel_pair.py`，与任务书一致。
> **基线**：`module-audit-data.md`（HEAD `d39f660`，P1 erase 崩溃 + P2 move-only/Migrate/裁剪/文档）。本轮复核 `ff1cf42`/`cce914a`/`4cfdf2e`/`d450429` 之后的现状。
> **构建/方法**：独立 `.build-datav2`（Ninja/Release，`GO2CPP_BUILD_TESTS=ON`，2026-11-26 配置 8.2s）；只构建所需目标；**未 commit、未跑全量 ctest**；时间预算内未重跑 ASan/UBSan 与 5 进程性能矩阵（均明确标注）。
> **结论先行**：**未发现新的 P0/P1**。历史 P1（区间 erase 崩溃）修复代码与 10 组回归测试均在位；ctest 数据子集 **33/33 通过**。遗留项全部为 P2/P3（证据缺口与文档/耐久性取舍）。

## 1 正确性

| 模块 | 本轮命令 | 结果（2026-11-26，HEAD 5270313） |
|---|---|---|
| container（KInline 9 容器） | `ctest -R kinline` / `./go2cpp_kinline_test` | `all checks passed`（用例数本轮不打印，不能引用旧 376,906 冒充本轮）；区间 erase 10 组测试在 `tests/container/test_kinline.cpp:1201`（Map）、`:1484`（Set），注册于 `:2355`/`:2359` |
| json | `go2cpp_json_test_json_parser`；ctest 20 个 json 目标 | **27,634 checks / 107 ms，ALL TESTS PASSED**；含 `json_test_stream` 在内 ctest 全过（本轮未复现旧跑批 flaky） |
| storage | `go2cpp_kv_test`；ctest storage 4 目标 | **2,438,133 checks / 0 failures**；`storage_cross`/`storage_audit`/`features_bench` 均 Passed（features_bench 24.27s） |
| encoding / hash | `go2cpp_encoding_test` / `go2cpp_hash_test` | 均 `all checks passed`（不打印 checks 数） |
| compress / metrics | `go2cpp_compress_test` / `go2cpp_metrics_test` | compress **checks=1540**；metrics **2,293 checks / 0 failures** |
| 数据组合计 | `ctest --test-dir .build-datav2 -R 'kinline\|container\|storage\|json\|encoding\|hash\|compress\|metrics'` | **100% tests passed, 0 failed out of 33（33.46s）** |

- **历史 P1 复核（正确性关键）**：`KInlineUnorderedMap::erase(first,last)` 现为两段式——内联段按固定下标删 `count` 次、哈希段按稳定节点指针逐个删（`include/go2cpp/container/k_inline_unordered_map.hpp:310-354`）；Set 同构（`k_inline_unordered_set.hpp:284-330`）。空区间直接返回 `last`，不再出现「`first` 变 heap end、`last` 仍 inline」的永不相等循环。回归测试覆盖 empty/full/middle/cross-inline-heap/cross-bucket（`test_kinline.cpp:1201,1484`）。
- **未复现旧 P1**：本轮未跑 ASan 变异（时间预算），但代码路径与 `cce914a` 的 10 组测试在位；旧报告记录的 `ASan SEGV + UBSan null load` 属修复前证据，不能当作本轮验证。
- **flaky 边界**：`json_test_stream`/`os_test` 的跑批 flaky 按任务书不深挖；本轮 ctest 中 `json_test_stream` 通过。

## 2 默认配置

| 项 | 当前默认 | 位置（本轮 grep 复核） | 评价 |
|---|---|---|---|
| `KInlineUnorderedMap/Set` | `N = 8` | `k_inline_unordered_map.hpp:62` | 合理（小表线性扫描）；未改 |
| `KInlineString` | `N = 15`（SSO） | `k_inline_string.hpp:143` | 与 libstdc++ SSO 对齐；`sizeof=40B` 的代价文档仍未量化（P3） |
| storage `Options` | memtable **8 MiB**、`sync_writes=false`、`use_mmap=true` | `include/go2cpp/storage/kv.hpp:30,48,50` | 吞吐优先；`sync_writes=false` 与「高可用」张力仍在，属**产品取舍**，本轮不改默认（改默认会改变持久性契约与吞吐基线） |
| metrics | 无默认采集/导出线程，Endpoint 需显式 `Start()` | 旧审计 `endpoint.hpp`；本轮未逐行复核 | 默认零开销，合理 |
| KInlineVector | 无默认 `N`（调用方显式给） | `tools/k_inline_vector.hpp:59` | 与文档一致 |

**危险默认结论**：未发现新的危险默认。`sync_writes=false` 保留为 **P2**（部署文档需显著提示或提供 durability 档位），不计 P1。

## 3 扩展性（STL 一致性 / 裁剪开关）

- **裁剪开关已生效（历史 P2-5 修复复核）**：`cmake/Go2CppModules.cmake:53`（JSON）、`:369`（CONTAINER）、`:538`（METRICS）均为 `if (GO2CPP_MODULE_*)` 包裹；配合 `Go2CppTrimming.cmake`/`Go2CppCoreTests.cmake` 的 `TARGET` 守卫。`COMPRESS=OFF` 的 OpsLogConfig FATAL 已由 `4cfdf2e` 修复（本轮仅源码/记录复核，未重跑 OFF 配置矩阵）。
- **STL 一致性**：成员类型、迭代器类别、`priority_queue` 适配器可用（bench 的 pq 场景本轮通过）；无 allocator、无有序 map/set、无 `rehash/reserve/bucket_*`、swap O(n) 等限制未变。
- **契约**：move-only `V` 已改为清晰编译期约束（历史 P2-2，`ff1cf42`）；本轮未重跑 `unique_ptr` 探针，标注为历史证据。
- **覆盖缺口**：`insert(first,last)`/`insert(initializer_list)`、`inline_capacity()` 仍无专项测试（P2）。

## 4 性能（KInline 对拍 std，bench 内置多轮 + CV）

命令：`taskset -c 2 ./.build-datav2/go2cpp_kinline_bench`（Release，HEAD 5270313，单次进程；bench 自身打印每场景 CV）。**限制**：本轮未做 5 次独立进程的中位数矩阵，不能宣称「n=5 中位」；下表是该次运行的 ratio(std/KInline)，>1 表示 KInline 更快。

| 场景 | 小档 | 中档 | 大档 | 该次 CV 范围 |
|---|---:|---:|---:|---:|
| map | **3.76** | **1.64** | **1.09** | 0.92–10.88% |
| set | **3.96** | **1.64** | **1.12** | 0.98–4.93% |
| deque | — | — | **1.02** | 3.84% |
| list | **1.70** | — | **1.26** | 0.70–2.08% |
| string | **1.31** | — | **1.14** | 0.94–2.67% |
| priority_queue（KInlineVector 底） | **1.39** | **1.09** | **0.96** | 1.64–18.82% |

- **判定**：大档 deque 1.02 / string 1.14 / map 1.09 / set 1.12 均 ≥1.0，**无功能性回归信号**；pq 大档 0.96 与旧审计 0.99 同量级（噪声内）。小/中档显著优于 std，与 `docs/modules/k-inline-containers.md:49-54` 的历史表方向一致。
- **storage 持久化 bench（2026-11-26 复跑，HEAD 507b0ac）**：命令 `taskset -c 2 ./.build-storagev2/go2cpp_kv_bench --n=1000000`，**5/5 轮**（独立 `.build-storagev2`，Ninja/Release；5 轮采样窗口 loadavg **0.81–1.61**，本机有 containerd/consul/dockerd/beam.smp 常驻，**非空载**）。5 轮中位 / CV：KV(tmpfs) Put **494.13 ns/op** / 8.35%、Get **583.22** / 8.23%；KV(ext4) Put **540.87** / 4.58%、Get **586.47** / 4.92%；MemTable Put 198.99 / 3.12%、Get 313.69 / 6.09%；unordered_map 对照 insert 342.63 / 5.30%、find 415.57 / 4.45%；sync=true Put 单线程 1.405 ms/op（CV 3.96%）、8 线程 group commit 0.374 ms/op（CV 6.78%）；fdatasync(4KiB) 中位 525 µs；8 线程 Get 331.22 ns/op。补充 1 轮默认档（n=1e7）：KV Put tmpfs 1021.63 / ext4 1249.31 ns/op，`/usr/bin/time -v` 峰值 RSS **1,114,692 KB ≈ 1.09 GB**（1e7 条 × 约 49 B WAL 数据，RSS/数据量≈1.09），墙钟 73.2 s。原始输出 `tests/bench/results/kv_bench_20261126-1718.log`（该目录被 `.gitignore` 忽略）。
- **对比判定：与 2026-10-21 基线「不可比」**。`tests/bench/results/persistence_20261021-*` 是 recorder/proto **事件流**压测（ev/s、p50/p99/p99.9、RSS、磁盘字节、fsync 次数），本节是 KV 引擎 **ns/op**；bench 程序、负载、指标三不同，不折算倍数。同 bench 的 2026-11-12 A3 报告（`docs/reports/kv-a3-benchmark.md`，默认 1e7 档，Put tmpfs 1043.61 ns/op）可作**量级参照**：本轮 1e7 档 Put tmpfs 1021.63 ns/op 与之相差约 2%，未见数量级回归；因其时编译选项/负载未完全对齐，仍不作严格回归判定。
- **未做**：json 对 Go/nlohmann 本轮未复跑（时间预算）；**2026-11-26 复核：文档倍率不可在 HEAD 复现**（基线 HEAD `255f34b` 与当前 `962bd98` 之间 json 实现已重构、原 `/tmp/ref` 脚手架与 `input.json` 丢失、仓库内仅 go2cpp-vs-simdjson 一格且输入/遍历口径不同；实测 `ours/ref`=1.82–1.89，见 `docs/perf/bench-json-vs-industry.md` 文首「时效说明」）；旧事件流数字（`persistence_20261021-*`）**不作为 HEAD 结论**。

## 5 API 覆盖矩阵（抽样；未做全符号扫描）

| 模块 | public API（代表） | 测试证据 | 未覆盖 |
|---|---|---|---|
| KInlineUnorderedMap/Map | insert/emplace/erase(pos/key/**range**)/find/at/[]/clear/swap/iter/== | `tests/container/test_kinline.cpp:1201`（range erase）、`:1323/:1399`（**insert 区间/initializer_list**，2026-11-26 补）、旧审计 `:1120-1133`（单键/单迭代器） | `inline_capacity()`（仍无专项） |
| KInlineUnorderedSet/Set | 同上（无 `[]`/`at`） | `test_kinline.cpp:1484`（range erase）、`:1706/:1773`（**insert 区间/initializer_list**，2026-11-26 补）、旧审计 `:1294-1329` | `inline_capacity()`（仍无专项） |
| KInlineDeque/List/String | 构造/容量/访问/迭代器/修改/比较/swap | `test_kinline.cpp` 全面用例（旧审计 `:1817-1910` 边界、`:1520-1665` 异常、`:1690-1782` const/noexcept） | 本轮未逐符号重扫 |
| KInlineVector | push/emplace/pop/reserve/clear/at/[]/迭代器/==/swap | `tests/tools/test_k_inline.cpp` + pq bench | `insert/erase/assign/shrink_to_fit`（设计子集，文档已声明） |
| json | Parse/Serialize/Reader/Writer/Pointer/Scan/Decimal/Escape | 20 个 json 测试目标（本轮 ctest 全过） | 无统一矩阵；按文件散落 |
| storage | DB/KV/ORM/Queue/Watch/Memcache/LevelDB | 17 文件；kv 2.44M checks 本轮复现 | SQLite/LevelDB 本轮 OFF，未跑 |
| encoding/hash/compress | Base64/Hex/CRC/SHA/MD5/Deflate/Gzip | `go2cpp_*_test` 本轮通过 | 测试不打印 checks 数，无法量化 |
| metrics | Counter/Gauge/Histogram/Endpoint/Prometheus | 2,293 checks + prometheus test | 全符号矩阵未做 |

**说明**：上表是「代表 API → 测试 file:line」抽样，不是 100% 符号覆盖；任务书要求的全量 public 符号扫描受时间预算限制**未做**，因此不能宣称「100% 覆盖」。

## 6 安全审计（6 项）

1. **溢出/边界**：`static_assert(N>=1)` 覆盖 map/deque/vector；`KInlineVector` 扩容有 `length_error`（`tools/k_inline_vector.hpp:386-387`）；`MigrateInlineToHeap` 已用 `::operator new` 堆临时数组（`k_inline_unordered_map.hpp:600+`），旧 P2-3 栈数组爆栈已消除。
2. **未初始化读**：`KInlineString` 默认构造写 `m_inline[0]='\0'`、桶数组 `memset` 清零；**无 MSan/Valgrind 证据**，ASan/UBSan 不检测未初始化读（沿旧结论）。
3. **异常安全**：`Rehash` 已把节点/桶号收集进 try/catch，失败释放临时数组与新桶（`k_inline_unordered_map.hpp:532-585`）；`MigrateInlineToHeap` 同样 RAII（`:590-640`）；旧 P2-4 的 `operator new` 泄漏已修。**分配失败注入仍缺失**（P2）。
4. **零 STL 容器依赖**：旧审计 grep=0；本轮未重跑 grep，标注为历史证据。
5. **ASan/UBSan**：**4/4 已复核（2026-11-26）**——`.build-asan`（Debug + `-fsanitize=address,undefined`）下 KInline **376,940/0**、json parser **27,634/0**、encoding **all checks passed**、**storage/kv 2,438,133/0**（`detect_leaks=1`，四套均 0 sanitizer 报告）。不能把 `ff1cf42`/`2089811` 的旧 0 报告直接当 HEAD 结论。
6. **其他**：区间 erase 的空指针解引用已消除；`erase(pos)` 对失效迭代器仍是 UB（与 std 一致）；未发现越界写。

**结论**：无新增安全 P0/P1；第 5 项属验证缺口，不是产品缺陷。

## 7 文档一致性

- `docs/modules/json.md`、`container.md`、`storage.md` 已存在（历史 P2-6 修复）；`container.hpp` 已聚合 KInline 入口；`k_inline_map.hpp:8-9` 陈旧注释已在 `ff1cf42` 删除（本轮 `git diff` 复核 -2 行）。
- `docs/modules/k-inline-containers.md` 的 9 容器表、性能三档与限制清单与代码方向一致；但**未逐条复核行号**（时间预算），且文档未记录「区间 erase 曾有 P1」的修复历史（P3）。
- storage 默认值与 `storage-kv.md` 的对应关系沿旧审计（`:19,86,165`），本轮只复核 `kv.hpp:30,48,50`，未逐条对表。
- `docs/modules/tools.md` 属工具组，见 tools v2 报告。

## 8 结论

**评级**：正确性 **A-**（33/33 ctest、2.44M + 27.6K checks 全绿，历史 P1 修复在位；但 checks 总数与 ASan 未在 HEAD 重测）｜性能 **A-**（大档全部 ≥0.96、小/中档优势明显；非 5 进程矩阵）｜扩展性 **B+**（裁剪开关已生效；仍无 allocator、区间 insert 未测）｜安全 **B**（修复代码在位；ASan/MSan/OOM 注入缺口）｜文档 **B**（3 篇补齐；行号未全核）。

**判定：达标（有条件）**——无 P0/P1；P2 均为证据/取舍项。旧 P1 的「红→绿」证据由 `ff1cf42`（ASan 变异复现 SEGV → 修复后 376,940 checks/0 报告）与 `cce914a`（+10 组测试）承载，本轮只做代码与测试在位复核，**未重复变异**。

### Top 10 问题

| # | 优先级 | 问题（file:line） | 影响 | 建议 |
|---|---|---|---|---|
| 1 | ~~P2~~ **已修** | `insert(first,last)`/`insert(initializer_list)` 无测试 | **已补 4 组用例**（`test_kinline.cpp:1323/1399/1706/1773`，+195 行）；checks 376,940→**377,026**；变异（漏插最后一个）→ 断言失败红 → 还原绿 |
| 2 | ~~P2~~ **已修** | 无分配失败注入 | `3891bde` 宏守卫钩子 + 6 失败用例；`b4f1b90` 修 Rehash `nodes` 泄漏（红→绿，ASan 0 报告） | 已关闭 |
| 3 | ~~P2~~ **已关闭** | HEAD 未重跑 ASan/UBSan | **4/4 已复核**：KInline 376,940/0 + json 27,634/0 + encoding 全过 + storage 2,438,133/0（`.build-asan`，0 sanitizer） | 已关闭 |
| 4 | P2 | `sync_writes=false`（`kv.hpp:48`） | 崩溃可能丢最后一段已确认写 | 部署文档提示或 durability 档位 |
| 5 | P2 | storage bench 基线为 2026-10-21，未在 HEAD 复跑 | **2026-11-26 复跑（5/5 轮，HEAD 507b0ac，`.build-storagev2`，n=1e6，taskset -c 2，loadavg 0.81–1.61 非空载）**：KV Put tmpfs **494.13 ns/op**、Get **583.22**；ext4 Put **540.87**、Get **586.47**（CV 4.6–8.4%）；1e7 补充轮 Put tmpfs 1021.63、峰值 RSS 1.09 GB；与 2026-10-21 事件流口径**不可比**（详见 §4） | 证据已补；因无可比基线保留 P2 |
| 6 | P2 | 文档行号未逐条复核（`k-inline-containers.md`、`storage-kv.md`） | 文档时效不可断言 | 下一轮符号化行号 |
| 7 | P3 | KInlineVector 无 insert/erase/assign（`k_inline_vector.hpp:33`） | 已声明设计子集 | 文档保持；按需补 |
| 8 | P3 | 未做 5 次独立进程性能矩阵 | 性能数字非任务口径 | 补 n=5 中位 + CV |
| 9 | P3 | json/storage 性能未复跑 | 只引用旧基线 | 纳入下轮 |
| 10 | P3 | 工作树未跟踪 `scripts/run_tunnel_pair.py`（非本组） | 审计基线不干净 | 父 agent 决定入库/删除 |

**P0：0；P1：0；P2：5（#1 已修）；P3：4。**
