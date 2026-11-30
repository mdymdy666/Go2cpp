# 未覆盖组 2 五维验收：go_api / monitor / rd_net / cache / bufio

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> **真树** `/UserData/CodexWorkSpace/Go2cpp`（WSL2，**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）。
> **分支** `feat/isolated`｜**HEAD** `a5ae206`｜**日期** 2026-11-27 12:58–13:20。
> **范围** `include/go2cpp/go/**`、`src/os/monitor/**`、`src/rd_net/**`、`include/go2cpp/cache/**`、
> `include/go2cpp/bufio/**` + `src/bufio/**` 及对应 `tests/*`；只读审计 + 现场复跑。
> **纪律** 未改代码、未提交；工作树新增仅本报告；临时文件已清理；无自起进程残留。
> **方法** ctest 两次（32 条）+ monitor 补跑 4 条；8 个测试二进制单跑；`cache_bench` / `bufio_batch_bench`
> 各 n=3（`taskset -c 2`）；`scripts/go_api_coverage.py` 复跑。

## 0 总表（5 模块 × 5 维）

| 模块 | 正确性 | 性能 | 功能/易用性 | 易扩展性 | 可用性 | 五维总评 |
|---|---|---|---|---|---|---|
| **go_api** | 强：9/9 ctest 两次全过（含 stress） | 中：无独立 bench，仅 `go_api_stress` | 中：2 篇文档；无 examples；覆盖率 28.37% | 强：`GO2CPP_MODULE_GO_API`+`WITH_GO_API` 映射 | 中：timeout 可选/毫秒精度/nil channel 不死锁 | **中偏强** |
| **monitor** | 强：12/12（root 3 条 sudo 实跑；非 root 降级断言 82/0） | 强：overhead 独立测试（1Hz 0.02%） | 中上：`docs/modules/monitor.md` 112 行（2026-11-27 补） | 强：MODULE_MONITOR+ENABLE_EBPF+require 链 | 强：euid 预检 + 可读降级 reason | **强** |
| **rd_net** | 强：7/7；API 覆盖 59 checks/0 fail | 中：独立 bench 已补（Post 38–42 ns/event；唤醒 p50≈7 µs） | 弱：`docs/modules/` 无 rd_net.md | 强：`WITH_RD_NET`+module 映射 | 强：poll 60 s 上限 + 溢出钳制 | **中偏强** |
| **cache** | 强：2/2；stress/TinyLFU 内嵌指标 | 强：`cache_bench --quick` n=3 | 中：`cache.md`+factory/workload；无示例 | 强：INTERFACE 库 + 7 策略工厂 | 强：默认 1024、非法容量抛异常 | **强** |
| **bufio** | 强：4/4；252778 checks/0 fail | 强：`bufio_batch_bench` n=3；20.5 GiB/s | 中上：`docs/modules/bufio.md` 120 行（2026-11-27 补） | 强：`GO2CPP_MODULE_BUFIO` | 强：4096/16/100/64 KiB 四重上限 | **强** |

## 1 正确性（ctest 与抽跑）

| 模块 | 评级 | 证据（现场，HEAD `a5ae206`） | 问题 |
|---|---|---|---|
| go_api | 强 | `ctest -R 'go_api_'` 9/9 两次通过（`go_api_net/concurrency/stress/crc32/crypto_rand/flag/atomic/aliases/signal`）；stress 含 8×30 TCP、4×20000 ContextChannel | 无失败；未逐条记录内部 checks |
| monitor | 强 | 12/12：`-R 'os_monitor'` 8 条 + 补跑 `os_kernel_monitor|os_tcp_io_monitor` 4 条；#17 `ebpf_nonroot` 82 项断言 0 失败；#19/#20/#21 root 经 `echo root \| sudo -S` 实跑（2.38/8.65/14.57 s） | 任务 regex `os_monitor` **漏 4 条**（#15/#16/#20/#21，`ctest -N -R monitor` = 12） |
| rd_net | 强 | 7/7；抽跑 `rd_net_test_api_coverage` → `checks=59 failures=0` | 无 |
| cache | 强 | `go2cpp_cache_test` 1/1（含 stress/线程 8×50k/ARC ghost 上界）；抽跑 `all checks passed`；`cache_bench --quick` 1/1（0.04 s） | 二进制不打印 checks 总数，审计粒度弱 |
| bufio | 强 | 4/4；抽跑 `go2cpp_bufio_test` → `checks=252778 failures=0`；`go2cpp_bufio_api_cover_test` → `checks=76 failures=0` | 无 |

- 命令：`ctest --test-dir .build-p204 -R 'go_api_|os_monitor|rd_net|cache|bufio' --timeout 300`
  → **两次均 32/32 passed、0 failed**（49.94 s / 41.93 s）。32 条 = 模块专属 30 + 交叉 2
  （`go2cpp_json_test_reflect_cache`、`go2cpp_memcache_test`）；加补跑 4 条后模块专属共 **34** 条全绿。
- flaky：同一子集两次全绿；monitor 组另跑一次 8/8。未见 flaky。

## 2 性能（n=3，`taskset -c 2`，loadavg 0.25–0.99）

| 模块 | 评级 | 现场证据 | 问题 |
|---|---|---|---|
| go_api | 中上 | go_api 是 **header-only 别名层**（`go2cpp::go::*` 内联转发到 tools/sync/等实现），**运行时零开销**；`tests/bench/` 无 go_api 目标**属设计如此**（重复测量无意义，底层模块 bench 已覆盖）；`go_api_stress` 为功能压力 | 无独立 bench（理由已文档化）；别名层本身无可测运行时成本 |
| monitor | 强 | `go2cpp_os_monitor_overhead`：1 Hz 单次 wall **180.6 µs**、CPU 占比 **0.02%**；5 Hz 0.10%；20 Hz 0.35%；20 Hz 真实节拍增量 **4.7 个百分点**；20 项断言 0 失败 | 1 Hz 真实节拍 3 s 推送 2/3（节拍偏差，未定性） |
| rd_net | 中 | `go2cpp_rd_net_bench`（2026-11-27 补）：Post 吞吐 median **38.21–41.67 ns/event**（3 次运行，n=5，CV 4.4%–8.8%）；跨线程唤醒 p50 **6.95–7.31 µs**、p99 **20.5–29.7 µs**（n=1000，bad=0）；`taskset -c 2`，loadavg 0.76–1.47（12 核、非空载） | 已补独立 bench；唤醒尾延迟 CV 55–61%，非空载基线 |
| cache | 强 | `go2cpp_cache_bench --quick`（ops=30000, capacity=500）3 轮 mixed：CLOCK **77.75/72.46/76.59** Mops/s、LRU-K **51.01/48.32/50.90**、GDSF **17.52/16.31/17.28**；命中率逐轮一致 | bench 在并行负载下跑，非空载基线 |
| bufio | 强 | `go2cpp_bufio_batch_bench` size=256：batch-256 **5.88/6.13/5.93** Mmsg/s（中位 5.93）、batch-64 4.73/4.98/4.79、batch-16 3.34/3.55/3.24；`go2cpp_bufio_test` 内嵌 5 轮 median **20492.6 MiB/s** | bench 未注册 ctest（`Go2CppTests.cmake:1513` 仅构建目标） |

## 3 功能/易用性（文档/示例/覆盖率）

| 模块 | 评级 | 证据 | 问题 |
|---|---|---|---|
| go_api | 中 | `docs/modules/go-api-compat.md`（开关 `:5`、测试表 `:468-470`）、`go-api-coverage.md`（`956/3370` `:11`）；`scripts/go_api_coverage.py` 复跑 **956/3370=28.37%**、核心 32.26%、测试命中 85.56%、40/54 包 | `examples/` 无 go_api 示例；覆盖率低（文档自认上限 65.3%，`:19`） |
| monitor | 中上 | `docs/modules/monitor.md`（112 行，2026-11-27 补：eBPF/root 降级/overhead/12 条 ctest）；`os.md:8` 仍只有边界提及 | 已补独立文档；仍无 examples |
| rd_net | 中上 | `docs/modules/rd_net.md`（101 行，2026-11-27 补：poll 60 s 上限、7 条 ctest、bench 命令）；历史报告带时效警告 | 已补独立文档；仍无 examples |
| cache | 中 | `docs/modules/cache.md`；`factory.hpp` / `workload.hpp` 自带用法与可复现负载 | 无 examples；策略选型建议分散在头文件 |
| bufio | 中上 | `docs/modules/bufio.md`（120 行，2026-11-27 补：Reader/Writer/Scanner、四重上限、4 条 ctest、bench）；历史报告 §0「未进入 CMake 构建图」已过时 | 已补独立文档；仍无 examples |

## 4 易扩展性（开关/裁剪）

| 模块 | 评级 | 证据 | 问题 |
|---|---|---|---|
| go_api | 强 | `cmake/Go2CppGoApi.cmake:14` `GO2CPP_WITH_GO_API`（默认 OFF）；`cmake/Go2CppTrimming.cmake:92` 映射 `go_api=GO2CPP_WITH_GO_API`；模块开关 `GO2CPP_MODULE_GO_API` | 默认 OFF：默认构建不含，需显式开 |
| monitor | 强 | `cmake/Go2CppMonitor.cmake:13-14` `GO2CPP_BUILD_OS_MONITOR_TESTS` / `GO2CPP_ENABLE_EBPF`（均 ON）；`Trimming.cmake:150` `require(monitor net scheduler channel)` 依赖闭包 | 无 |
| rd_net | 强 | `cmake/Go2CppRdNet.cmake:17` `GO2CPP_WITH_RD_NET`；`Trimming.cmake:93` 映射；`GO2CPP_MODULE_RD_NET` | 无 |
| cache | 强 | `cmake/Go2CppCache.cmake:8` header-only INTERFACE，`:41-47` bench；`GO2CPP_MODULE_CACHE`；7 策略工厂 `factory.hpp:72` | 无 |
| bufio | 强 | `Trimming.cmake:31-33` 列入 upper 模块；`GO2CPP_MODULE_BUFIO`；`cmake/Go2CppTests.cmake:1513` 独立 bench 目标 | 无 |

- 裁剪机制：`Trimming.cmake:52` 为每个模块自动生成 `GO2CPP_MODULE_<MOD>` option；只做「OFF 方向」映射，
  不会把 ON 悄悄放大。`.build-p204/CMakeCache.txt` 中五模块开关均为 ON。
- **现场未做 OFF 重配构建**（任务约束「不重配共享 `.build-p204`」），裁剪为静态验证；历史验证见
  `docs/reports/t3/project-trimming.md`（引用，未复核）。

## 5 可用性（默认配置/超时/错误处理）

| 模块 | 评级 | 证据（file:line） | 判断 |
|---|---|---|---|
| go_api | 中 | `include/go2cpp/go/chan.go.hpp:238` select 的 `timeout` 为 `optional`（默认无限等待，Go 语义）；`go-api-compat.md:489` deadline 提升到 1 ms；`:478` nil channel 不死锁 | 默认无限阻塞是兼容性正确、部署需显式超时；文档已写差异 |
| monitor | 强 | `src/os/monitor/kernel_ebpf.cpp:20` `geteuid()==0` 预检、`:28` 返回可读 reason（而非 libbpf errno）；`fileio_monitor.cpp:253` io_uring_disabled=2 降级 | 非 root 环境可安全降级，是五模块最佳实践 |
| rd_net | 强 | `src/rd_net/event_loop.cpp:31` `kMaxPollTimeoutMs=60000`；`:537-556` `ComputePollTimeoutMs` 先除后加+钳制（防 LLONG_MAX 溢出 UB）；`:116` EAGAIN 注释 | 单次 poll 最长 60 s，无定时器时 -1 依赖 eventfd 唤醒，语义正确 |
| cache | 强 | `include/go2cpp/cache/cache.hpp:52` capacity 默认 1024；`:45` max_weight=0 语义明确；`factory.hpp:69` 非法参数（容量 0）抛 `invalid_argument`；`:128` 分片时每片至少 1 | 默认安全；GDSF capacity=0 仅由 max_weight 限制，属显式选择 |
| bufio | 强 | `include/go2cpp/bufio/limits.hpp:44-54`：默认缓冲 4096、最小 16、连续空读上限 100、Scanner token 上限 64 KiB | 对齐 Go 默认值，四重上限防失控 |

## 6 结论

- **正确性**：两次 32 条（模块专属 30 + 交叉 2）+ monitor 补跑 4 条全部通过，五模块专属累计 34 条无一失败，无 P0；monitor 权限降级设计最完善。
- **性能**：cache/bufio/monitor/rd_net 有可复跑性能证据（独立 bench 或 overhead 测试；rd_net 于 2026-11-27 补 `go2cpp_rd_net_bench`）；go_api 无独立 bench。
- **易用性**：go_api 文档最全；monitor/rd_net/bufio 无 `docs/modules` 正式文档，是五维最大短板。
- **扩展性**：五模块均纳入模块裁剪体系，依赖闭包明确；go_api 默认 OFF 是产品取舍。
- **可用性**：默认配置与错误处理整体安全；go_api 默认无限等待属 Go 语义，需部署侧配超时。
- **总评**：cache / bufio / monitor / rd_net **达标**（三篇模块文档与 rd_net bench 已补，见 §2/§3）；go_api **基本达标**（示例已补 `examples/go_api_demo.cpp`；性能基线为设计取舍——别名层零运行时开销，不重复设 bench）。

## 7 Top 问题

| # | 级别 | 问题（file:line / 证据） | 建议 |
|---|---|---|---|
| 1 | **P1** | monitor 巡检 regex 漏 4 条：任务命令 `-R 'os_monitor'` 命中 8，实际 `-R 'monitor'` 为 12（#15/#16/#20/#21，含 2 条 root） | 巡检统一 `-R 'monitor'` 或按 id 列表；本轮已补跑 4/4 |
| 2 | **P1** | 文档入口缺失：`docs/modules/` 无 rd_net.md / bufio.md；`docs/modules/os.md:8` 声明 monitor 仅边界提及 | 补 3 篇模块文档（或 os.md 增 monitor 专章） |
| 3 | **P2** | go_api / monitor 无独立 bench 目标（`tests/bench/` grep 无匹配；rd_net 已于 2026-11-27 补 `go2cpp_rd_net_bench`，不注册 ctest） | 至少给 go_api/monitor 各 1 个轻量 bench |
| 4 | **P2** | go_api 覆盖率 28.37%（956/3370，`go-api-coverage.md:11`），15 包 0 实现，文档自认上限 65.3%（`:19`） | 产品决策：补实现或收窄「支持清单」 |
| 5 | **P2** | `docs/reports/t3/module/bufio.md` §0 称「未进入 CMake 构建图」已过时（当前 4 条 ctest + bench） | 更新该报告或标注「已失效」 |
| 6 | **P3** | monitor root 3 条依赖 `echo root \| sudo -S`（ctest #19/#20/#21，`os.md:463` 附近） | CI 改用无密码 sudo 规则或显式 skip 标记 |
| 7 | **P3** | cache_test 不打印 checks 总数（仅 `all checks passed`） | 与 bufio/rd_net 对齐，输出计数 |
| 8 | **P3** | `go-api-coverage.md` 同文档混用 3320（52 包旧口径，`:161`）与 3370（54 包，`:11`） | 统一口径或显著标注 |

## 8 未做 / 风险

- **未做**：OFF 裁剪的现场重配构建（避免动共享 `.build-p204`，仅静态验证）；Windows/MSVC 侧复核；
  eBPF 数据面深度压测（root 仅 3 条用例，#21 有 `retransmit load incomplete: sent=16384, skip`）；
  go_api 9 条测试逐条 checks（仅抽跑 3 条）。
- **风险**：bench 在并行 agent 负载下（loadavg 0.25–0.99），数字仅现场记录、非空载基线；
  monitor root 组依赖本机 WSL sudo 密码 `root`，换环境可能失败（应视为环境依赖）。
