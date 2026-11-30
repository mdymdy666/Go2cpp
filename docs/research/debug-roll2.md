# debug 阶段③ 二次滚动（差距矩阵复核）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 输入：阶段② debug-gap.md（59adc48）。逐项回到源码复核，修正误判并锁定本轮实现。

## 1. 复核结论（6 条）

| # | 原矩阵判断 | 复核证据 | 修正 |
|---:|---|---|---|
| 1 | 资源表读路径全加锁 | debug_event_ring.cpp:1845-1875：Find/Lookup 均 shared_lock；资源事件按地址逐条查，热点地址重复率高 | 无锁读从「P1 可延后」改为「P0 快路径」：TLS 版本缓存，命中零锁零分配 |
| 2 | 泄漏检测缺 | 全仓无 ScanLeaked/Leak 符号（grep 仅 diagnostic owner 文案） | 确认缺；LSan 可达性不可照搬，改为「alive + 年龄阈值」批量扫描，报告如实标注近似 |
| 3 | owner 检查缺 | ResourceInfo 无 owner 字段；事件里的 owner_id 是采集器实例而非资源持有者 | 确认缺；owner = 注册/最近使用线程 gid + 事件 seq，属 weak owner |
| 4 | bench 无数据 | tests/debug/bench_debug_overhead.cpp 已存在且 CMake 注册 target（Go2CppTests.cmake:446-452），含资源注册/快照场景 | 复用扩展，不重复造；新增 bench/debug 驱动补齐 L1-L6 与 ASan/LSan 对照 |
| 5 | 「18 类」口径 | 报告 §5 按 18 组 API 统计；ResourceKind 只有 12 类（debug_resources.hpp:82-96） | 两者不同口径，报告中分别标注，避免把 12 类写成 18 类 |
| 6 | Release 零开销 | CMakeCache：GO2CPP_DEBUG_DUMP=OFF；头文件宏在 OFF 展开 ((void)0)（debug_resources.hpp:64-79） | 需独立 OFF 构建做 objdump 对照；ON 构建只用于功能/基准 |

## 2. 设计定稿（本轮 3 项）

### 2.1 owner 检查（commit 1）

- `ResourceInfo` 增 `owner_gid` / `owner_seq` / `owner_ts_ns`；注册时写当前执行体 gid（0=未知）。
- API：`SetResourceOwner(id, gid)`（写锁，低频）、`CheckResourceOwner(id, gid)`（读锁，三态）。
- 宏：`GO2CPP_DEBUG_OWNER_ASSERT(id, gid)`；`GO2CPP_DEBUG_OWNER_CHECK` 默认在 NDEBUG 下为 0，
  非 NDEBUG 下为 1，可由 CMake/命令行覆盖；OFF 时宏参数不求值、无符号引用。
- 违规计数 `ResourceOwnerViolations()` 供断言，不发布事件（避免检查路径反过来写事件环）。

### 2.2 泄漏批量扫描（commit 2）

- `ScanLeakedResources(std::vector<ResourceInfo>* out, std::size_t max_entries, std::uint64_t min_age_ns)`。
- 一次 shared_lock + reserve + 线性遍历，只拷贝 ResourceInfo（含 name，受 max 限制）；
  返回「满足条件的总数」，`out->size()` 可能小于返回值表示截断。
- 泄漏定义：`alive && (now - created_ts_ns) >= min_age_ns`；min_age_ns=0 时报告全部存活资源，
  语义为「快照式审计」，文档明确不是可达性分析。
- 不做：StopTheWorld、栈根扫描、符号化。

### 2.3 资源表无锁读快路径（commit 3）

- Registry 增 `atomic<uint64_t> version`，任何写（注册/注销/owner/reset）后 fetch_add。
- TLS 直接映射缓存 8 项：`{version, address, id}`；`FindResourceByAddress` 先查缓存，
  版本一致直接返回（零锁）；未命中走 shared_lock 并回填。
- 不采用 COW 全量快照：注册 1e6 次会复制 O(n²)，与 L1 目标冲突。
- 正确性：注销/复用地址后 version 变化使缓存失效；缓存仅存 id，不存 ResourceInfo。

## 3. 范围修正

- 本轮仍只做阶段 1-4 + ⑤部分；⑦24h、LSan 停世界、Miri 解释器明确不做。
- 测试不改 cmake/Go2CppTests.cmake（共享文件，另一 agent 可能改）：新测试与 bench 用
  g++ 直编链接 .build-dbg9 产物，命令写进报告，保证可复跑。
- 报告只改 docs/reports/t3/module/debug.md 与矩阵 debug 行。

## 4. 验收口径（锁定）

- 3 个 feat commit，每项独立可 revert；
- ON：owner 三态/泄漏扫描/缓存一致性测试全过；OFF：objdump 中断言调用点为 0、注册路径无 owner 符号；
- L1 注册 1e6、L2 查找 1e6、L5 多线程混合的 median/CV；ASan/LSan 对照 5 维；
- overhead 比值 ≤1.1×（debug ON 相对 OFF 的注册路径）。
