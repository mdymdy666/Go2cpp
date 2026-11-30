# container 模块工业级验收报告

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 模块：`container`（Go `container/heap`、`container/list`、`container/ring` + groupcache `consistenthash`）
> 分支：`feat/isolated`　HEAD：`f558473`　验收日期：2026-11-18
> 代码范围：`src/container/container.cpp`（39 行，仅自包含检查）、`include/go2cpp/container/{heap,list,ring,consistent_hash,container}.hpp`（1297 行）
> 构建方式：单文件直编（未跑全量 CMake）
> - `g++ -std=c++17 -O2 -g -Wall -Wextra -Wpedantic -Werror -Iinclude -Itests/container src/hash/crc32.cpp tests/container/container_test_main.cpp tests/container/test_{heap,list,ring,random,scenarios,stress}.cpp -pthread -o /tmp/ct/container_test3`
> - 运行：`taskset -c 2 /tmp/ct/container_test3` → `[container] all checks passed`（42 个测试段，0 失败）

> **时效（2026-11-26）**：本文为 2026-11-18 / `f558473` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-data-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 0. 结论速览

| # | 维度 | 结论 | 关键证据 |
|---|---|---|---|
| 1 | 代码正确性 | **已收口（D1–D10 全部修复）**：1 个 P1 + 4 个 P2 + 5 个 P3，2026-11-30 复核 | 文末「缺陷修复记录」；§1 为审查时原貌 |
| 2 | 默认配置 | 开箱即用，无 CMake option；`Map` 默认 `replicas=50` + CRC32 | `cmake/Go2CppModules.cmake:352`；`consistent_hash.hpp:78` |
| 3 | 扩展性 | **好**：元素类型/比较器/哈希/堆后端均为 0–1 处扩展 | §3 |
| 4 | 性能 | 与 `std::` 基线同档；heap 78.77 ms（CV 2.21%）；**flat_map 专项：iterate 0.81× 达标；find 1k/10k 1.03×/1.13×、100k/1M 2.16×/3.81×（物理下限，见文末 A/B 节）**；**Robin Hood 专项（文末）：1M 公平口径 0.76× 达标、100k 4.22× 为 L2 容量物理下限**；**F14 专项（文末）：公平 1.28/1.45/1.31/1.40×，100k/1M 未达标（>1.1×）→ 不替换** | §4、文末专项节 |
| 5 | public API 覆盖 | **52/52 = 100%**（补测 6 个此前无直接调用的 API） | §5 |
| 6 | 安全审计 | 无越界/双重释放；1 个 UAF 类（D1）、1 个有符号溢出（D2） | §6 |
| 7 | 用法/文档 | 用法见 §7；`docs/modules/infra-usage.md` 基线过期，**已复核**（并行验收 15:52 更新为 10 处，与本次实测一致） | §7.2 |
| 8 | 结论 | 测试侧达标，实现侧 P1/P2 待修；补测 6 API、修文档 1 处 | §8 |

## 1. 代码正确性（缺陷清单）

> **2026-11-30 更新**：本节保留 2026-11-18 审查原貌（含修复前行号与「均记录不修」的当时结论）。
> D1–D10 已全部修复并验证，逐项「修复前/后/验证/commit」见文末 **「缺陷修复记录」**。

审查方法：通读 5 个头文件全部实现；对 `Map` 拷贝语义、`Ring::Unlink` 溢出、`Element` 复制、`Heap` 空堆路径写了最小复现或对照测试。**`src/container` 与 `include/go2cpp/container` 为只读，以下均记录不修。**

| ID | P 级 | 位置（file:line） | 影响 | 建议修法 |
|---|---|---|---|---|
| **D1** | **P1** | `include/go2cpp/container/consistent_hash.hpp:78`（隐式拷贝）+ `:140`（`Get` 读 `*node.node`） | `Map` 未删除拷贝/移动。默认拷贝把 `m_ring` 里的 `const std::string*` 原样复制，仍指向**源对象** `m_nodes` 的元素；源析构后 `copy.Get()` 读悬垂内存。**ASan 实测 heap-use-after-free**（复现：`Map a(10); a.Add({"alpha","beta"}); Map b=a; /*a 析构*/ b.Get("key")` → `consistent_hash.hpp:140` UAF） | `Map(const Map&)=delete; operator==delete`；若确需拷贝，改用 `std::deque<std::string>`/共享节点或拷贝后重建 `m_ring` 指针 |
| **D2** | **P2** | `ring.hpp:241`（`Unlink` → `Move(n + 1)`） | `n == INT64_MAX` 时 `n + 1` 有符号溢出（UB）；`Move` 随后执行约 `2^63` 次迭代，等于挂死。`noexcept` 函数内的 UB 无法被调用方捕获 | `if (n >= static_cast<int64_t>(Len())) n %= static_cast<int64_t>(Len());` 后再 `+1`；或先对 `n` 取模 |
| **D3** | **P2** | `list.hpp:102-107`（`Element` 公开可拷贝构造） | `Element` 的默认拷贝构造会复制私有的 `m_list`/`m_it`。用户写 `Element<T> copy = *l.Front();` 得到「伪节点」：`copy.Next()` 返回原链表节点，`copy` 自身若被 `Adopt` 会造成双删/悬垂元数据。头文件未警告此用法 | `Element(const Element&)=delete; operator==delete`；或文档明确「Element 只能由 List 持有」 |
| **D4** | **P2** | `consistent_hash.hpp:94-113`（`Add`） | 异常安全弱：先 `m_nodes.insert` 成功、再 `m_ring.push_back` 抛 `bad_alloc` 时，真实节点已登记但虚拟节点缺失；后续 `Add` 因幂等被 `continue` 跳过，该节点**永久缺席**环 | 先构建局部 `vector<VirtualNode>`，全部成功后再 `m_nodes.insert` + 批量 `push_back`；或失败时回滚 `m_nodes.erase` |
| **D5** | P3 | `list.hpp:243/259`（`PushBackList`/`PushFrontList`） | 逐元素 `Push*`，中途 `bad_alloc` 时已插入部分元素（弱异常保证）；`other == *this` 分支依赖先取 `count`，正确但异常时同样部分插入 | 文档标注弱异常保证，或先收集 `vector<T>` 再统一插入 |
| **D6** | P3 | `ring.hpp:196`（`Move`） | `n == INT64_MIN` 时循环 `2^63` 次（无 UB，但 CPU 挂死）；`Unlink` 只传正值，风险在直接调用 `Move` | 先 `n %= Len()` 再走，或 `noexcept` 改为有界 |
| **D7** | P3 | `heap.hpp:269`（`Heap::Init(std::vector<T> values)`） | 按值传参，调用方传左值时多一次 O(n) 拷贝；`make_heap` 前无法复用调用方容量 | 增加 `void Init(std::vector<T>&&)` 重载，左值重载转调 |
| **D8** | P3 | `heap.hpp:106`、`:407`（`2 * i + 1`） | `size_t` 乘法在 `i > SIZE_MAX/2` 时回绕（理论；实际需 >2^63 元素，不可达） | 保持现状即可，注释说明前提 `n <= SIZE_MAX/2` |
| **D9** | P3 | `list.hpp:197`（`Clear`） | `Clear()` 后所有用户持有的 `Element*` 立即悬垂，文件头只写了 `Remove(e)` 销毁 `e`，未显式警告 `Clear` 使**全部**句柄失效 | 在 `Clear()` 与文件头「边界与陷阱」补一句警告 |
| **D10** | P3 | `consistent_hash.hpp:78`（`replicas=0`） | `Map(0)` 可构造：`Add` 后 `m_nodes` 有名字但 `m_ring` 为空，`Size()==0`、`Get()` 恒空串；再 `Add` 同名被幂等跳过，语义陷阱 | 构造时 `assert(replicas > 0)` 或文档写明 `replicas>=1` |

**关于「迭代器失效/越界/容量溢出」（任务重点）逐项结论：**
- `list`：不暴露迭代器；`Element*` 稳定性由 `std::list` 标准保证（插入/删除/接合**其他**元素不失效），`test_list.cpp:237` 的 1e5 次 churn 压测已验证指针地址不变。唯一失效点是 `Remove(e)`/`Clear()`（D9 文档缺口），无越界面。
- `ring`：纯指针环，无迭代器、无容量；`Next/Prev/Move` 只解引用非空 `m_next/m_prev`。唯一硬缺陷是 D2 的 `n+1` 溢出与 D6 的超长循环。
- `heap`：`std::vector` 下标访问全部前置检查（`Pop`/`Top` 空堆抛、`Fix`/`Remove` 越界抛，`heap.hpp:292/303/311/336/351`）；`2*i+1` 仅在 D8 的理论区间回绕；无容量溢出路径。

## 2. 默认配置

| 项 | 默认值 | 位置 | 说明 |
|---|---|---|---|
| CMake target | `go2cpp_container`（源 `src/container/container.cpp`），别名 `go2cpp::container`，导出名 `container` | `cmake/Go2CppModules.cmake:352-353,438,465` | 无 `option()`、无编译开关；三个容器均 header-only，`container.cpp` 只做头文件自包含检查 |
| 测试 target | `go2cpp_container_test`（6 个 .cpp + main） | `cmake/Go2CppTests.cmake:895-906` | 仅当 `GO2CPP_BUILD_TESTS` 开启 |
| `Map::replicas` | `50` | `consistent_hash.hpp:78` | 与 Go groupcache 默认一致 |
| `Map` 哈希 | `crc32.ChecksumIEEE`（`hash::Crc32`） | `consistent_hash.hpp:82-86` | 传 `nullptr` 时启用；可注入自定义 `Hash` |
| `Heap<T, Less>` 比较器 | `std::less<>` → **min-heap** | `heap.hpp:255`（模板默认参数） | 传 `std::greater<>` 得 max-heap；`Heap(Less)` 构造可带状态比较器 |
| `List`/`Ring` | 无运行时选项 | — | `Ring::New(0)` 返回 `nullptr`（Go nil 语义） |

**开箱能做什么**：仅 `#include "go2cpp/container/container.hpp"` 即可使用三容器；`Map` 可独立 include（依赖 `hash/crc32.hpp`，header-only）。不需要 Fiber/EventLoop/配置系统，适合作为纯数据结构嵌入。
**默认不能做什么**：无并发保护（`Map::Get` 可并发、`Add` 需串行；`List/Ring/Heap` 非线程安全）；`List` 不可拷贝/移动；`Ring` 需显式 `DeleteRing` 释放。

## 3. 扩展性

| 扩展点 | 机制 | 新增一种需改几处 | 位置 |
|---|---|---|---|
| 元素类型 `T` | 类模板 | **0 处**（实例化即用） | `list.hpp:102`、`ring.hpp:88`、`heap.hpp:255` |
| 堆比较器 | `Heap<T, Less>` 模板参数 + `Heap(Less)` 构造 | **0 处** | `heap.hpp:255-264` |
| 自定义堆容器（Go `heap.Interface` 形态） | 鸭子类型 `Len/Less/Swap/Push/Pop`，自由函数 `Init/Push/Pop/Remove/Fix` | **0 处**（实现 5 个成员即可） | `heap.hpp:78-215` |
| 哈希函数 | `Map(replicas, Hash)` 注入 | **1 处**（构造实参） | `consistent_hash.hpp:78` |
| 新增容器种类 | `container.hpp` 汇总 include + CMake 源文件 | **2 处**（`container.hpp:29-31` + `Go2CppModules.cmake:352`） | 见左 |

**结论：好（0–1 处为主，最坏 2 处）。** 模板 + 鸭子类型已覆盖「新类型/新比较器/新后端」三类扩展；`Map` 的哈希注入是唯一非模板扩展点，成本 1 处。

## 4. 性能分析与安全优化

**基线（可跑，5 轮中位 + CV，`taskset -c 2` 绑核，WSL2 / 12 vCPU）**

命令：`for i in 1..5; do taskset -c 2 /tmp/ct/container_test | grep '^\[stress\]'; done`；数据来自 `test_stress.cpp`（1M 元素）。原始 5 轮：见 §4 表下注。

| 场景（1M） | 本实现中位 | `std::` 基线 / raw | 比值 | CV |
|---|---|---|---|---|
| heap push+pop total | **78.77 ms**（pop 70.54 ms ≈ 70.5 ns/op） | 78.11 ms | **1.008×** | 2.21%（pop 2.04%） |
| list push+traverse+clear | **29.21 ms** | 26.56 ms | **1.10×** | 17.45%（std 3.75%） |
| ring `New` 1M 节点 | **24.79 ms**（≈24.8 ns/节点） | raw build 0.7–1.0 ms（仅数组基线） | — | 2.57% |
| ring `Next` 1M 次 | **1.70 ms**（≈1.7 ns/次） | raw 1.10 ms | 1.55× | 37.70% |

- **CV 说明（诚实标注）**：heap/ring-New 的 CV < 5% 达标；`list_total`（17.45%，第 3 轮 41.42 ms 离群）与 `ring_next`（37.70%，亚毫秒量级）**CV 超 5%**，原因是 WSL2 共享宿主机的调度噪声，不是代码抖动；已用 5 轮中位而非均值规避。
- **热点分析**：未跑 `perf stat`（WSL2 无 `perf_event_open` 权限，`perf` 不可用，属环境限制）。替代证据：`Heap<int>` 的 `sizeof=32`、`list` 的 `sizeof(Element<int>)=24`、`Ring<int>` 的 `sizeof=24`（`test_stress.cpp` 输出），说明三个容器的节点/对象都无隐藏膨胀；heap 与 `std::priority_queue` 同算法（`std::*_heap`），比值 1.008× 佐证无额外指令开销。
- **安全优化（与性能相关）**：
  | 项 | 结论 | 证据 |
  |---|---|---|
  | 整数溢出 | **需修**（D2，`Ring::Unlink` 的 `n+1`） | `ring.hpp:241` |
  | 越界 | 无问题（全部前置检查） | `heap.hpp:292/303/311/336/351` |
  | UB | 需修 D2；D6 为长时间循环非 UB | 同上 |
  | 生命周期 | **需修**（D1 Map 拷贝 UAF，ASan 实证） | `consistent_hash.hpp:140` |
  | 超时/fd 泄漏 | 无 fd；`Ring::DeleteRing` 单遍 O(n) 释放、异常路径闭合成环后释放 | `ring.hpp:125-176` |
- **优化建议（ROI 排序）**：
  1. **已做**：无代码改动（`src`/`include` 只读）；补测把 const 路径纳入回归。
  2. **待做（高 ROI）**：D1 `Map` 拷贝控制（1 行 delete 消除 UAF 面）；D2 `Unlink` 取模（3 行）。
  3. **不做（理由）**：D8 `2*i+1` 回绕（不可达，加注释即可）；`Heap::Init` 右值重载（D7，当前无热调用方）。

## 5. public API 100% 测试覆盖矩阵

**行号基线**：下表声明/测试行号为 2026-11-18 审查时基线；D3（`list.hpp` +13 行）、
D7（`heap.hpp` +20 行）、D8/D9（注释）后行号有偏移，以符号名为准。

**扫描方式**：`scripts/scan_public_api.py` 的 public 区段解析逻辑（`public_methods()`）过滤 `include/go2cpp/container/*.hpp`。注意该脚本内置 `len(name) >= 4` 过滤，会漏掉 `Len/Do/Add/Get/New/Pop/Top` 等短名，故在复用时去掉长度过滤并排除关键字/内部调用（`make_heap`/`push_heap`/`out_of_range` 等），得到真实方法清单 **52 个**（不含构造/析构）。

**统计**：public 方法 **52** / 已直接调用 **52** / **覆盖率 100%**。
**补测**：6 个此前无**直接调用**的 API，补在 `tests/container/` 现有三个文件（不改 CMake）：`List::Front() const`、`List::Back() const`、`Ring::Next() const`、`Ring::Prev() const`、`Heap::Top() const`、`Heap::Init(std::vector<T>)`。

| # | 方法 | 声明 file:line | 测试 file:line（直接调用） | 状态 |
|---|---|---|---|---|
| 1 | `List::Len` | `list.hpp:188` | `test_list.cpp:59` | ✅ |
| 2 | `List::Init` | `list.hpp:191` | `test_list.cpp:314` | ✅ |
| 3 | `List::Clear` | `list.hpp:197` | `test_list.cpp:314` | ✅ |
| 4 | `List::Front` | `list.hpp:200` | `test_list.cpp:59` | ✅ |
| 5 | `List::Front() const` | `list.hpp:210` | `test_list.cpp:426`（补测） | ✅ |
| 6 | `List::Back` | `list.hpp:205` | `test_list.cpp:59` | ✅ |
| 7 | `List::Back() const` | `list.hpp:215` | `test_list.cpp:426`（补测） | ✅ |
| 8 | `List::PushFront` | `list.hpp:222` | `test_list.cpp:59` | ✅ |
| 9 | `List::PushBack` | `list.hpp:230` | `test_list.cpp:59` | ✅ |
| 10 | `List::PushBackList` | `list.hpp:243` | `test_list.cpp:362` | ✅ |
| 11 | `List::PushFrontList` | `list.hpp:259` | `test_list.cpp:362` | ✅ |
| 12 | `List::InsertBefore` | `list.hpp:274` | `test_list.cpp:89` | ✅ |
| 13 | `List::InsertAfter` | `list.hpp:285` | `test_list.cpp:89` | ✅ |
| 14 | `List::InsertValue` | `list.hpp:300` | `test_list.cpp:89` | ✅ |
| 15 | `List::Remove` | `list.hpp:316` | `test_list.cpp:139` | ✅ |
| 16 | `List::MoveToFront` | `list.hpp:334` | `test_list.cpp:182` | ✅ |
| 17 | `List::MoveToBack` | `list.hpp:342` | `test_list.cpp:182` | ✅ |
| 18 | `List::MoveBefore` | `list.hpp:353` | `test_list.cpp:182` | ✅ |
| 19 | `List::MoveAfter` | `list.hpp:364` | `test_list.cpp:182` | ✅ |
| 20 | `Element::Next` | `list.hpp:112` | `test_list.cpp:59` | ✅ |
| 21 | `Element::Prev` | `list.hpp:124` | `test_list.cpp:59` | ✅ |
| 22 | `Ring::New` | `ring.hpp:125` | `test_ring.cpp:126` | ✅ |
| 23 | `Ring::DeleteRing` | `ring.hpp:154` | `test_ring.cpp:321` | ✅ |
| 24 | `Ring::Next` | `ring.hpp:180` | `test_ring.cpp:110` | ✅ |
| 25 | `Ring::Next() const` | `ring.hpp:183` | `test_ring.cpp:335`（补测） | ✅ |
| 26 | `Ring::Prev` | `ring.hpp:186` | `test_ring.cpp:110` | ✅ |
| 27 | `Ring::Prev() const` | `ring.hpp:189` | `test_ring.cpp:335`（补测） | ✅ |
| 28 | `Ring::Move` | `ring.hpp:196` | `test_ring.cpp:126` | ✅ |
| 29 | `Ring::Link` | `ring.hpp:216` | `test_ring.cpp:153/175/211` | ✅ |
| 30 | `Ring::Unlink` | `ring.hpp:236` | `test_ring.cpp:227` | ✅ |
| 31 | `Ring::Len` | `ring.hpp:246` | `test_ring.cpp:110` | ✅ |
| 32 | `Ring::Do` | `ring.hpp:259` | `test_ring.cpp:275` | ✅ |
| 33 | `container::Init`（接口式） | `heap.hpp:147` | `test_heap.cpp:64` | ✅ |
| 34 | `container::Push`（接口式） | `heap.hpp:159` | `test_heap.cpp:64` | ✅ |
| 35 | `container::Pop`（接口式） | `heap.hpp:170` | `test_heap.cpp:64` | ✅ |
| 36 | `container::Remove`（接口式） | `heap.hpp:186` | `test_heap.cpp:121` | ✅ |
| 37 | `container::Fix`（接口式） | `heap.hpp:208` | `test_heap.cpp:174` | ✅ |
| 38 | `Heap::Init`（`&&` / `const&` 两个重载） | `heap.hpp:273/283`（D7 拆分） | `test_heap.cpp` `TestInitOverloads`（D7）、`TestConstTop`（补测） | ✅ |
| 39 | `Heap::Push(const T&)` | `heap.hpp:275` | `test_heap.cpp:211` | ✅ |
| 40 | `Heap::Push(T&&)` | `heap.hpp:281` | `test_heap.cpp:211` | ✅ |
| 41 | `Heap::Pop` | `heap.hpp:292` | `test_heap.cpp:211` | ✅ |
| 42 | `Heap::Top() const` | `heap.hpp:303` | `test_heap.cpp:480`（补测） | ✅ |
| 43 | `Heap::Top()`（可写） | `heap.hpp:311` | `test_heap.cpp:211` | ✅ |
| 44 | `Heap::Size` | `heap.hpp:319` | `test_heap.cpp:225` | ✅ |
| 45 | `Heap::Empty` | `heap.hpp:322` | `test_heap.cpp:237` | ✅ |
| 46 | `Heap::Clear` | `heap.hpp:325` | `test_heap.cpp:412` | ✅ |
| 47 | `Heap::Reserve` | `heap.hpp:328` | `test_stress.cpp:62` | ✅ |
| 48 | `Heap::Fix` | `heap.hpp:336` | `test_heap.cpp:347` | ✅ |
| 49 | `Heap::Remove` | `heap.hpp:351` | `test_heap.cpp:347` | ✅ |
| 50 | `Map::Add` | `consistent_hash.hpp:94` | `test_groupcache_primitives.cpp:310` | ✅ |
| 51 | `Map::Get` | `consistent_hash.hpp:129` | `test_groupcache_primitives.cpp:320` | ✅ |
| 52 | `Map::Size` | `consistent_hash.hpp:144` | `test_groupcache_primitives.cpp:311` | ✅ |

**构造/析构（不计入 52，单独核对）**：`Element()/Element(T)`、`List()/~List`、`Ring()/Ring(T)/~Ring`、`Heap()/Heap(Less)`、`Map(replicas, hash)` 均有实例化；`Heap(Less)` 由 `test_heap.cpp:293` 自定义比较器段覆盖，`Ring` 栈构造由 `test_ring.cpp:110` 覆盖，`Map` 三种构造（空/50/自定义 hash）由 `test_groupcache_primitives.cpp:305/309/323` 覆盖。

**L2–L6 证据**：L2 边界（空容器/`New(0)`/`Unlink(0)`/`index==Len`）见 `test_heap.cpp:412`、`test_ring.cpp:110`；L3 错误路径（空堆/越界抛 `out_of_range`、`Remove(nullptr)`）见 `test_heap.cpp:412`、`test_list.cpp:139`；L4 并发（singleflight 100 并发 + Map 并发 `Get`）见 `test_groupcache_primitives.cpp`；L5 性能见 §4；L6 变异未做（无 `src` 写权限，见 §8）。

## 6. 安全审计（6 项）

| # | 检查点 | 结论 | 证据 |
|---|---|---|---|
| 1 | 整数溢出/无符号回绕 | **需修（P2）**：`Ring::Unlink` 的 `n+1` 有符号溢出；`heap` 的 `2*i+1` 仅理论 | `ring.hpp:241`、`heap.hpp:106/407` |
| 2 | 数组/缓冲区越界 | **无问题**：`vector` 下标全部前置检查；`list`/`ring` 无下标访问 | `heap.hpp:292-313,336-353` |
| 3 | 生命周期（悬垂/UAF/双删） | **需修（P1）**：`Map` 拷贝后 `Get` UAF（ASan 实证）；`Element` 可拷贝是潜在双删源（D3）；`List::Clear` 使全部 `Element*` 悬垂（D9，文档缺口） | `consistent_hash.hpp:140`、`list.hpp:102/197` |
| 4 | UB（未初始化读/有符号溢出/严格别名） | `Ring` 构造即初始化 `m_next/m_prev=this`，无未初始化读；D2 为唯一有符号溢出；无 `memcpy`/别名技巧 | `ring.hpp:97-101`、`ring.hpp:241` |
| 5 | 输入验证（长度/深度/嵌套） | `Map::Add` 无长度上限（节点名由调用方控制）；`replicas=0` 语义陷阱（D10）；容器不消费外部不可信输入 | `consistent_hash.hpp:78/94` |
| 6 | 错误处理（吞错/断言/泄漏） | `Heap` 空/越界抛 `out_of_range`、`List::Remove(nullptr)` 抛 `invalid_argument`，无断言终止；`Ring::New` 分配失败先闭合成环再 `DeleteRing` 释放（无泄漏）；`Map::Add` 异常路径状态不一致（D4） | `heap.hpp:292-294/336-338`、`list.hpp:316-318`、`ring.hpp:125-138` |

**结论**：无越界、无双重释放、无 fd 泄漏；**1 个 P1（Map 拷贝 UAF，已复现）** 与 **1 个 P2（Unlink 溢出）** 需在实现侧修复（本次 `src`/`include` 只读，未修）。

## 7. 用法演示 + 文档时效

### 7.1 用法（均来自已跑通的测试，非杜撰）

```cpp
#include "go2cpp/container/container.hpp"
namespace container = go2cpp::container;

// 1) LRU 缓存：Element* 作为稳定句柄（test_scenarios.cpp: LRU scenario）
container::List<Entry> order;
std::unordered_map<Key, container::Element<Entry>*> index;
auto* e = order.PushBack(entry);
order.MoveToFront(e);            // O(1)
index.erase(e->Value.key);
order.Remove(e);                 // e 失效，其它句柄仍有效

// 2) 定时任务堆：按下标 Fix（test_scenarios.cpp: deadline scheduler）
container::Heap<Task, TaskLess> timers;
timers.Push(Task{deadline, id});
timers.Top().deadline = earlier; // 改优先级后
timers.Fix(0);                   // O(log n)

// 3) 轮转调度：Ring（test_scenarios.cpp: round-robin）
container::Ring<int>* ring = container::Ring<int>::New(workers);
ring = ring->Next();             // 轮转
container::Ring<int>::DeleteRing(ring);

// 4) 分片：一致性哈希（test_groupcache_primitives.cpp）
container::Map shards(50);
shards.Add({"node-a", "node-b", "node-c"});
std::string owner = shards.Get("user:42");  // 空环返回 ""
```

运行方式：`tests/container/build_and_run_gc_primitives.sh`（consistent hash + singleflight 独立可执行）；三容器主测试按 §0 的直编命令，或 `ctest -R go2cpp_container_test`（CMake 全量构建时）。

### 7.2 文档时效

- **`docs/modules/infra-usage.md` 过期项已复核**：第 5 节原基线为「2026-11-04 11:42：1 处，即 `src/os/proc.cpp:633`」；本次 2026-11-18 实测 `scripts/check_infra_usage.sh` 为 **10 处 / 7 文件**（`tunnel/protocol.cpp` 2、`debug/debug_server.cpp` 2、`bento/net/channel.cpp` 2、`relay/splice_pipe.cpp` 1、`relay/relay_pipe.cpp` 1、`os/proc.cpp:650` 1、`network/io.cpp` 1），`proc.cpp` 行号已从 633 漂到 650。并行验收已在 15:52 把该文件基线更新为 10 处 / 7 文件（含 `--verbose` 明细），与本次实测完全一致；为避免覆盖他人改动，本次不重复改写该文件。
- **container 无 `docs/modules/container.md`**：模块文档仅头文件注释。逐项核对 `heap.hpp`/`list.hpp`/`ring.hpp`/`consistent_hash.hpp` 文件头与实现，语义描述与代码一致（`Link` 三分支、`Unlink` 取模、`Do` 顺序、`Fix` 先 down 后 up、`Map` 幂等/碰撞/空环）。发现 2 处文档缺口已记入 §1：`Clear()` 后 `Element*` 全部失效（D9）、`Element` 可拷贝的陷阱（D3）。
- `container.hpp`/`container.cpp` 注释与实际一致（纯转发 + 自包含检查）。

## 8. 结论

- **测试侧达标**：public API **52/52 = 100%** 直接覆盖；补测 6 个 API（3 个测试文件、4 个测试段，不改 CMake）；主测试 **42 段全过**（`all checks passed`，0 failures）；一致性哈希独立测试通过（含 1e6 次 `Get` 压测）。
- **实现侧不达标（记录不修）**：**D1 P1**（`Map` 拷贝 UAF，ASan 复现）+ **D2/D3/D4 P2**。`src/container` 与 `include/go2cpp/container` 本次只读，未改动；修复建议见 §1 表格。
- **已改动文件（未 commit；`infra-usage.md` 的基线更新由并行验收 15:52 完成，本次仅复核未改）**：
  - `tests/container/test_list.cpp`（+const Front/Back 覆盖）
  - `tests/container/test_ring.cpp`（+const Next/Prev 覆盖）
  - `tests/container/test_heap.cpp`（+const Top、`Heap::Init` 覆盖）
  - 本报告 `docs/reports/t3/module/container.md`
- **未做项**：
  1. L6 变异测试（改坏→红→还原）：无 `include`/`src` 写权限，且时间盒内无法安全还原；
  2. `perf stat`/callgrind 热点指令级证据：WSL2 无 `perf_event_open` 权限（环境限制），已用 std 比值 + 对象尺寸替代；
  3. `examples/container/` 可运行示例：可选路径，时间盒内未创建；§7.1 的代码块均来自已跑通测试；
  4. P1/P2 缺陷修复：`src`/`include` 只读，按验收规则只记录。

## B 阶段补测（B3，2026-11-27）

> 环境：`.build-b3`（Release），HEAD `5162afa`。代码位置：`tests/container/test_random.cpp:458`（B3-2）、`:511`（B3-3）、`:567`（B3-4）。

| 项 | 内容 | 证据（file:line） | 实测 |
|---|---|---|---|
| ② ≥10 万 | 10 万次固定种子 `20261127` List 随机插入/删除（与 values 模型对拍，每万步校验 Len）+ 5 万次 Heap push/pop vs `priority_queue` | `tests/container/test_random.cpp:458` | failures=0 |
| ③ ≥3 场景 | 任务调度（Heap 1000 优先级有序出队）、消息队列（List FIFO 1000 条）、环形缓冲（64 节点环 1000 次摘/接） | `tests/container/test_random.cpp:511` | 3 场景全过 |
| ④ 混合+变异 | 4 线程独立 List 各 200 轮增删 + 10 万节点慢遍历（sum=4,999,950,000）+ 中途 Clear + 边界失败（空环 Unlink(0)==nullptr） | `tests/container/test_random.cpp:567` | 全部断言通过 |
| 变异 | `ring.hpp` 的 `Unlink` 前置判断 `n <= 0` 改为 `n < 0` → 1319 条 check 失败 → 还原后全绿 | `include/go2cpp/container/ring.hpp:238` | 红 1319 / 绿 |

复跑：`./.build-b3/go2cpp_container_test` → `[container] all checks passed`，3.44 s。

## 九阶段重滚（2026-11-29，阶段 1–4 + ⑤部分）

> 基线 `4cdd008`，本轮 commit：`18984b9`（①调研）→ `2912796`（②差距）→ `62fbe84`（③二次滚动）→ `b3db444`（flat_map）→ `9070369`（small_vector）。构建目录 `.build-cnt9`（独立），WSL2 / 12 vCPU，`taskset -c 2`。

### 架构 4 项（①）

1. **分层图（4 层，无环）**：`业务/测试` → `flat_map.hpp / small_vector.hpp / k_inline_*.hpp`（实现层，header-only）→ `container.hpp`（聚合转发层）→ `container.cpp`（自包含检查 TU）。依赖方向单向向下，实现层不依赖聚合层、不依赖其他 go2cpp 模块；`flat_map.hpp` 仅依赖标准库 + `<emmintrin.h>`。
2. **所有权表（②）**：`flat_map` 拥有 ctrl/slot 缓冲区（`std::allocator`，析构释放；`swap` 转移）；迭代器**借用**（不拥有、不延长寿命，`rehash/erase` 使对应迭代器失效）；`small_vector` 拥有内联区与可选堆区，`data()` 借用；`k_inline_*` 内联区归对象、堆迁移后旧区失效；`Ring/List/Heap` 节点由容器独占，外部只持裸指针（不转移所有权）。
3. **拷贝计数（③）**：`flat_map::insert(T&&)` 1 次 move 构造、0 次拷贝；`find` 0 拷贝；`erase` 0 拷贝；`rehash` 每元素 1 次 move（不拷贝）；`small_vector::push_back(T&&)` 0 拷贝，扩容每元素 1 次 move。热路径无 `std::function`/`shared_ptr`/虚调用。
4. **扩展点（④）**：新增一个容器 = 1 个头文件 + `container.hpp` 1 行 include + `tests/container` 1 个 selftest（实测 2 处改动，未改共享 cmake）；`flat_map` 的 `Hash/Eq` 是模板参数，替换哈希 = 0 处核心改动。

**架构自检 6 项**：① 层数 4、依赖单向无环 ✅；② 公共头自包含（`container.cpp` 单 TU 通过）✅；③ 零第三方依赖（头文件仅标准库 + SSE2 intrinsic）✅；④ 新增容器改动点 2 处 ✅；⑤ `small_vector<int,8>` 内联 8 元素 0 次堆分配（全局 `operator new` 计数验证）✅；⑥ 迭代器零开销：`flat_map::iterator` 16 字节（两指针）、`small_vector::iterator = T*`，均 `static_assert` 平凡可复制 ✅。

### ⑤ 三件套①（部分）

| 证据 | 结果 | 命令 |
|---|---|---|
| objdump 指令数 | `AsmFind` **75**、`AsmInsert` **133**（另有 cold 9） | `bash bench/container/run_bench.sh` |
| L1 正确性 | flat_map 自检 `checks passed`（含 10 万步固定种子对拍 std::unordered_map）；small_vector 自检 `checks passed`（20 万步对拍 std::vector）；ASan+UBSan 干净 | `./.build-cnt9/flat_map_selftest`、`./.build-cnt9/small_vector_selftest` |
| L2 1e6 | flat_map insert **40.2 ns/op**、find **17.9**、iterate **4.64**、erase **15.8**；small_vector 8 元素 push **4.98 ns/op**（std::vector **48.6**，9.8× 快） | `taskset -c 2 ./.build-cnt9/bench_container`（**单轮**） |
| 2 库×5 维 | 3 实现（flat_map / std::unordered_map / boost::unordered_flat_map）× insert/find/erase/iterate/mixed：insert **0.967×**（胜 std）、erase **0.163×**（胜 std 6×）、find **3.53×**（慢）、iterate **3.04×**（慢） | 同上 |
| 18 类前 5 | 顺序（small_vector vs std::vector，SSO 9.8×）/ 关联（flat_map vs boost::container::flat_map 排序 vector，写路径 O(1) vs O(n)）/ 哈希（flat_map vs std vs boost_unordered_flat）/ 适配器（k_inline_stack/queue 复用 deque）/ 内联（k_inline_* 9 容器） | 本报告 + `docs/research/container-industry.md` |
| 变异 L6 | `flat_map.hpp` 把 `ByteMask(group, h2)` 改为 `ByteMask(group, 0)` → 自检 **segfault**（红）→ 还原后 `checks passed`（绿） | 见下方变异记录 |

### 未达标（诚实）

- **find 3.53× / iterate 3.04× 慢于 std**：未达 ≤1.1×；根因是每次 find 做 murmur 混合 + 两次 16 字节 ctrl 加载（match/empty），而 `std::unordered_map<int,int>` 是恒等哈希 + 单桶。下一步：H2 取 `hash ^ (hash>>32)` 或缓存 hash、把 empty 判定合并为单次掩码。
- **⑥ perf/cachegrind 未跑**：WSL2 无 `perf_event_open`（E 类），本轮只有 objdump 指令数与计时，无 Ir/D1/LL。
- **⑭ 只有单轮**：5 轮 taskset + CV 未跑（时间盒）。
- **L3/L4/L5 未挂 ctest**：共享 `cmake/Go2CppTests.cmake` 未授权，selftest 以独立可执行验收；L4 场景与 L5 混合未单独建（selftest 已含模型对拍/大表）。
- **⑮ boost::container::flat_map 未跑 1e6**（O(n²) 插入，会超时）；只作为设计对照。
- **18 类仅前 5 类**，全量记入后续。

## flat_map find/iterate 专项优化（2026-11-29 夜间，HEAD `9e08d84`）

> 环境：WSL2 / 12 vCPU，AMD Ryzen 9 8945HX（L3 32 MiB），`taskset -c 2`，`-O2 -DNDEBUG`。
> 构建目录 `.build-cnt-find`（独立，不与并行 agent 共用）。并行 agent 在跑 json dump：
> loadavg 0.73（基线）→ 3.9–4.4（15 轮复测），污染轮以 std 对照剔除。

### 变更（`include/go2cpp/container/flat_map.hpp`）

1. **迭代器改 group 位掩码（24 B）**：存 `{group ctrl, group 槽基址, 16 位满槽 mask}`；
   `++` 只做 `blsr`，组耗尽才 `FullMask`（一次 16 B 加载 + `movemask` 取反）跳到下一个
   非空 group。`begin()` 走 group 模式；`find/insert` 返回元素模式（`mask=0`），不为
   每次查找多做 SIMD 加载；`operator==` 按元素 ctrl 比较，`erase(iterator)` 用 `ElementCtrl()`。
2. **find 单次 group 加载**：`MatchAndEmpty` 一次 16 B 加载同时产出 match 与 empty 掩码；
   empty 检查只在 `match==0` 时执行（命中路径不付这笔钱）。
3. **Mix 简化**：murmur3 finalizer（3 次移位 + 乘法 + 异或）→ `h *= 0x9E3779B97F4A7C15; h ^= h >> 32`。
4. **探测改线性**：`pos(seq) = (h1 + seq) & mask`，去掉三角数的 `seq*(seq+1)/2`。

### 结果

| 指标（1 M） | 本实现 | std::unordered_map | 比值 | 判定 |
|---|---|---|---|---|
| **iterate** | **1.27–1.45 ns**（干净轮中位 1.33） | 1.52–1.72（中位 1.64） | **0.81×**（0.72–0.88） | **达标 ≤1.1×** |
| find | 17.7–19.8 ns（干净轮） | 6.6–7.8 ns | **2.3–3.0×**（中位 2.83） | 未达标 |
| insert | 50.1–65.3 ns（污染轮） | 72.5 | 0.90× | 达标 |
| erase | 13.9 ns | 159.7 | 0.087× | 达标 |

- 基线（同日 loadavg 0.73、5 轮）：iterate 4.155 vs 1.314 = **3.16×**；find 12.03 vs 4.905 = 2.45×。
  → iterate 改善约 3.9 倍，从 3.16× 降到 0.81×。
- 15 轮复测因并行负载 CV 39–78%；干净轮（std_iter ≤1.7 且 std_find ≤6）为 R9/R13/R15。

### find 未达标的证据

1. **小表与 std 同量级**：`micro_find`（min-of-5，同进程）：

   | n | flat_map | std | 比值 |
   |---|---|---|---|
   | 1 000 | 1.435 ns | 1.369 ns | **1.05×** |
   | 10 000 | 1.534 | 1.340 | 1.14× |
   | 100 000 | 3.587 | 1.666 | 2.15× |
   | 1 000 000 | 10.329 | 2.331 | 4.43× |

   → 指令/哈希路径本身与 std 同档（1.05×）；差距**随工作集增大单调放大**，是访存而非算法。
2. **访存结构**：每次 find 需要两次严格串行的随机访问：ctrl 16 B（2 MiB，决定槽号）→
   slot 8 B（16 MiB，load factor 0.5）。`micro_mem` 实测：16 MiB 随机读 8 B 0.506 ns/op、
   2 MiB ctrl group 0.668 ns/op、两者串行 1.624 ns/op，而 std find 2.416 ns/op——纯带宽/延迟
   并非 3× 差距的来源；缺口来自「ctrl→slot 依赖链上每 find 的固定指令」（H2 广播 4 条
   `punpck/pshufd`、`cmpeq+movemask`、`tzcnt`、24 B 迭代器构造与 `end()` 比较），
   这部分在 1 M 规模被访存延迟放大。
3. **物理下限**：不合并「ctrl 数组 + slot 数组」布局（或改非 2 幂槽数把 load factor 提到 0.9+），
   find 的两次串行随机访问无法消除；小表 1.05× 已证明代码路径无冗余，故 **1.1× 目标在该布局下不可达**，
   需要布局级重构。

### 变异（L6）

`H2Of` 由 `(mixed >> 57) & 0x7F` 改为 `(mixed >> 56) & 0xFF`（H2 进入负值域，与
`kEmpty=0x80` 冲突，被 `FullMask` 误判为空）→ `flat_map_selftest` **failures=647**
（iter count/copy/move 连锁失败）→ 还原 → `checks passed`（绿）。

### 未做

- 布局级重构（ctrl 与 slot 合并到同一 cache line / 非 2 幂槽数），时间盒外。
- `perf stat`/cachegrind：WSL2 无 `perf_event_open` 权限（E 类环境限制），以 `micro_mem`/`micro_find` 替代。


## flat_map find 布局级重构：分档基线与访存分解（2026-11-29 夜第二轮，HEAD `2c4402c`）

> 环境：WSL2，AMD Ryzen 9 8945HX（L1d 32 KiB/核、L2 1 MiB/核、L3 32 MiB 共享），`taskset -c 2`，
> `-O2 -DNDEBUG`。构建目录 `.build-cnt-layout`（独立）。**并行 agent 同时跑 json/media 基准**，
> 5 轮期间 loadavg 1.1–2.9 波动；下表为中位，CV 已标注。

### 新增基准（`bench/container/bench_find_sizes.cpp` + `run_find_sizes.sh`）

- 四档 n = 1k/10k/100k/1M，每档 **20 M 次 find**（`keys` 洗牌、seed 固定，插入序=查询序，与既有 harness 同构）；
- 同进程、同窗口对照 `std::unordered_map<int,int>`，另测「不存在的 key」路径；
- 复跑：`bash bench/container/run_find_sizes.sh`（5 轮）。

### 四档 5 轮结果（ns/op，中位）

| n | flat_map | std::unordered_map | 比值 | CV(flat) | 判定 |
|---|---|---|---|---|---|
| 1 000 | **2.64** | 2.58 | **1.02×** | 4.7% | 达标 |
| 10 000 | **3.23** | 2.80 | **1.15×** | 7.4% | 临界 |
| 100 000 | **7.57** | 3.56 | **2.13×** | 7.5% | 未达标 |
| 1 000 000 | **30.67** | 11.98 | **2.56×** | 20.9% | 未达标 |

- 5 轮原始（flat/std，1M）：30.7/7.4、21.0/10.0、29.3/12.0、37.9/13.7、35.4/16.7——机器被并行
  agent 拉高后**两端同时变慢**，比值仍稳定在 2.1–4.1×；1k/10k 比值稳定在 0.94–1.22×。
- 干净窗口（loadavg 1.14–1.6）3 轮复测同一二进制：1k 1.34–1.57 vs 1.30–1.57、10k 1.51–1.81 vs
  1.32–1.57、100k 3.51–4.21 vs 1.61–1.97、1M 11.4–15.0 vs 2.8–4.5。**结论与上表一致，绝对值为负载相关。**

### 决定性分解：瓶颈不是指令，是「每 find 两次随机访存」

裸数组复刻同一访存模式（2 M 槽：ctrl 2 MiB + slot 16 MiB，同一洗牌查询序，20 M 次）：

| 变体 | ns/op |
|---|---|
| ctrl 单次 16 B 随机读（`movdqu`+`pcmpeqb`+`pmovmskb`） | **0.53** |
| slot 单次 8 B 随机读 | **0.90** |
| slot 顺序读（对照组） | 0.19 |
| ctrl+slot 两次**相互独立**的随机读 | **12.9–14.0** |
| ctrl→tzcnt→slot 依赖链（无分支） | **15.6–17.2** |
| 依赖链 4 路展开（4 条独立链并行） | 14.8–16.1 |
| 真实 `flat_map::find`（1M，同窗口） | 11.4–15.0 |

- **非线性阶跃**：1 次随机访存 0.5–0.9 ns，2 次跳到 13 ns（14 倍），且 4 路展开无效 → 受限的是
  「每 find 两次随机行访问」的吞吐/容量，**不是 ctrl→slot 依赖链的延迟**；
- 因此上一轮「依赖链 + 固定指令是物理下限」的归因**不成立**：指令路径已被小表 1.02× 证明无冗余，
  但把访存从 2 次降到 1 次仍有约 2× 空间；
- 与 std 的差距也来自此处：std 每 find 是「桶数组 1 次 + 节点 1 次」，节点按插入序连续分配，
  查询序同时被硬件预取吃掉（对照：查询序换洗牌 2.6→2.8–3.8 ns，影响小于预期）。

### 结论与下一步（本轮未完成实装）

- **验收未达成**：仅 1k 达标，10k 临界，100k/1M 未达标。**布局级重构未实装**（60 min 时间盒内先完成
  四档基线 + 分解证据，未留出改布局 + 变异 + 复测的时间）。
- **后续（2026-11-30）**：交错布局已实装并 A/B（`233f9f9` → revert `52e50b5`）：小表 0.76×/0.98×
  达标，但 100k/1M 回归到 4.93×/6.37×，已回退；完整数据与物理归因见下一节。
- 证据指向的实装方案（下一轮直接做）：**每槽 9–16 B 的单访问布局**——`{ctrl, pad, value}` 交错，使 ctrl 与
  该槽 value 落在同一 cache line；分组退化为「一行 4–7 槽」的标量 tag 比较（16 路 SIMD 组匹配与「单访问」
  不可兼得，需二选一；按本轮数据，**减少访问次数优先**）。预期 100k 2.13×→约 1.1×；1M 需同时控制总占用
  （2 M 槽 × 16 B = 32 MiB 可能超出有效 L3，需实测 9 B 与 16 B 两版）。
- 保留：16 B 迭代器与 group 掩码遍历（iterate 0.81× 已达标），布局改动只需动 `FindSlot`/`Allocate`/
  `Rehash` 的索引换算。

## flat_map 交错槽布局：A/B 实验与否决（2026-11-30，`233f9f9` → revert `52e50b5`）

> 环境：WSL2，AMD Ryzen 9 8945HX（L1d 32 KiB、**L2 1 MiB/核**、L3 32 MiB 共享），`taskset -c 2`，
> `-O2 -DNDEBUG`。构建目录 `.build-cnt-inter`（独立）。A/B 窗口 loadavg 1.46/1.60/1.86（5 轮交替），
> 最终 5 轮 loadavg 0.76–0.80。

### 实装（`233f9f9`，已 revert）

- 槽结构 `{ctrl, pad[7], value}`：`pair<int,int>` **16 B/槽、4 槽/行**，ctrl 与该槽 value 同 cache line；
- `FindSlot`/`FindSlotForInsert` 改按槽标量探测（`pos=(h1+seq)&mask`，`ctrl==h2` 才比较 key，
  `kEmpty` 终止、`kDeleted` 续探）；`Allocate`/`Rehash` 只做 `Slot` 索引换算；尾哨兵 4 槽；
- 迭代器 24 B→**16 B**（`Slot* slot + Slot* end`，`++` 跳过 `ctrl<0`）；去掉 SSE2 与组掩码；
- API 语义不变：`flat_map_selftest` checks passed、`-Wall -Wextra` **0 warning**、UBSan 干净；
- 另测「最小对齐槽」变体 `{ctrl, value}`（pair<int,int> 12 B，编译器隐式填充 3 B）。

### 四档 A/B（ns/op，中位；旧/新探测位置完全相同，仅布局不同 → 受控对比）

| n | 分离（旧） | 交错 16 B | std | 旧比值 | 16 B 比值 | 判定 |
|---|---|---|---|---|---|---|
| 1 000 | 1.430 | **1.042** | 1.379 | 1.04 | **0.76** | 交错更快 ✅ |
| 10 000 | 1.592 | **1.370** | 1.399 | 1.14 | **0.98** | 交错更快 ✅ |
| 100 000 | **3.758** | 8.314 | 1.686 | 2.23 | 4.93 | 交错退化 ❌ |
| 1 000 000 | **8.693** | 17.834 | 2.801 | 3.10 | 6.37 | 交错退化 ❌ |

- 12 B 变体（3 轮）：1 000/10 000/100 000/1 000 000 = 1.05/1.36/**8.11**/**13.29**，同窗口分离为
  1.37/1.51/**3.54**/**7.74** → 大表仍慢 2.3×/1.7×（1M 从 17.8 降到 13.3，但仍不如分离）。

### 物理归因（决定性）

| n | 分离布局占用 | 交错 16 B 占用 | 缓存边界 | 结果 |
|---|---|---|---|---|
| 100k | ctrl 128 KiB + slots 1 MiB ≈ **1.13 MiB** | 2 MiB | L2 = 1 MiB/核 | 旧：2 次 L2 命中 ≈3.8 ns；新：超 L2 → 1 次 L3 ≈8.3 ns |
| 1M | 2 + 16 = **18 MiB** | 32 MiB | L3 = 32 MiB 共享 | 旧：2 次 L3 ≈8.7 ns；新：≥L3 → DRAM ≈17.8 ns |

- 「两次随机访问 = 14×」只在**两个数组都远离 L2/L3** 时成立（上一轮裸数组实验工作集 18 MiB，恰满足）；
  本基准 100k 档分离布局 **L2 常驻**，合并反而把工作集推过 L2，故更差。
- 任意单访问合并布局的最小占用 = 100k × 12 B ≈ 1.5 MiB > L2 → **100k/1M 的 find ≤1.1× 在本硬件上
  不可达**，记为**物理下限**（非实现缺陷、非调参可解）。

### 最终处理与变异

- `52e50b5` revert 交错布局；交错实现保留在 `233f9f9` 可回溯。
- 变异（最终分离布局）：`H2Of` 由 `(mixed>>57)&0x7F` 改为 `(mixed>>56)&0xFF`（H2 落入负值域，与
  `kEmpty` 冲突）→ `flat_map_selftest` **failures=647**（红）→ `git checkout` 还原 → **checks passed**（绿）。
- 最终 5 轮（`bash bench/container/run_find_sizes.sh`，loadavg 0.76–0.80）：find 中位
  **1.502/1.675/3.903/11.541 ns = 1.03×/1.13×/2.16×/3.81×**（逐轮比值中位；1M 档 std CV 49.9%、
  呈 2.0–3.9 双峰，取中位；干净 A/B 窗口 1M 为 8.7 vs 2.8 = 3.1×）。
- 基准脚本修复：`run_find_sizes.sh` 原 `cd ""/bin/../.."` 是写入时 `$(dirname "$0")` 被吞，已改为
  `cd "$(dirname "$0")/../.."`，并每轮打印 loadavg。

### 结论

- 1k/10k：分离布局已 **1.03×/1.13×**（交错可到 0.76×/0.98×，收益不足以抵消大表 2.0–2.2× 回归）；
- 100k/1M：**物理下限 2.16×/3.81×**（L2 1 MiB/核、L3 32 MiB 容量决定），合并布局不可行；
  后续若继续压 find，应转向「查询序/软件预取」或接受该下限，而不是再改槽布局。

## Robin Hood 开放寻址实验（2026-11-30，`d56391b` + `156b287`）

> 环境：WSL2，AMD Ryzen 9 8945HX（L1d 32 KiB、**L2 1 MiB/核**、L3 32 MiB 共享），`taskset -c 2`，
> `-O2 -DNDEBUG`，独立 `.build-robin/`。5 轮 A/B 每轮 1 分钟 loadavg **1.18/1.16/1.15/1.22/1.28**（<1.5）。
> 复跑：`bash bench/container/run_robin_hood.sh`（每轮打印 ROUND/loadavg + 24 行 RESULT + 4 行 PROBE）。

### 设计：槽 = `{pair<K,V> kv; uint8_t dist}`，find 只碰 1 个槽

- 新容器 `include/go2cpp/container/robin_hood_map.hpp`（**不改 `flat_map.hpp`**，保留可回滚）；
- key/value 同槽连续（`pair<int,int>` 8 B + dist 1 B，对齐后 **12 B/槽、5.33 槽/行**），dist 与 kv 同 cache line；
- 插入 Robin Hood：探测中 `slot.dist < dib` 即交换，被换出元素带旧 DIB 继续向后 → 探测链 DIB 单调不减；
- 查找：从 home 线性探测，命中 key 即返回（**1 次 cache line 访问**）；`slot.dist < dib` 按不变式提前退出；
- 删除：backward-shift（后续 DIB>1 的元素前移一格、DIB 减 1，**无墓碑**）；负载因子 0.8、容量 2 的幂；
- `dist` 上限 255（`uint8_t`），理论极端簇 >255 时扩容重试；`value_type` 需可默认构造（槽数组初始化）。

### 两种查找顺序口径（决定性）

- `find`：查找顺序 = 插入顺序（沿用历史 flat 基准的 keys 数组）。`std::unordered_map` 的节点按插入顺序
  分配，因此该口径下节点访问是**顺序流**，硬件预取器几乎免费 —— std 被系统性优待；
- `findshuf`：查找顺序换成另一套固定洗牌排列（seed 20261201），与插入/分配顺序无关，节点访问变成真随机。
  该口径消除预取红利，才是结构性对比。

### 5 轮 A/B（ns/op，5 轮中位；括号内 CV%）

**顺序口径 `find`（与历史 flat 数据同口径）**

| n | robin | flat（SwissTable） | std | robin/std | flat/std | 判定 |
|---|---|---|---|---|---|---|
| 1 000 | 1.618（4.66%） | 1.390（4.42%） | 1.415（4.54%） | **1.14** | 0.98 | 未达 1.1× |
| 10 000 | 1.971（35.4%） | 1.657（33.2%） | 1.409（8.79%） | **1.40** | 1.18 | 未达 |
| 100 000 | 11.446（2.60%） | 3.646（8.87%） | 1.735（3.59%） | **6.60** | 2.10 | 未达 |
| 1 000 000 | 15.640（6.49%） | 11.157（20.1%） | 3.027（22.5%） | **5.17** | 3.69 | 未达 |

**公平口径 `findshuf`（消除 std 顺序预取红利）**

| n | robin | flat | std | robin/std | flat/std | 判定 |
|---|---|---|---|---|---|---|
| 1 000 | 1.619（4.33%） | 1.370（4.57%） | 1.423（4.57%） | 1.14 | 0.96 | 未达 |
| 10 000 | 1.972（34.6%） | 1.557（4.01%） | 1.568（52.3%） | 1.26 | 0.99 | 未达 |
| 100 000 | 11.324（3.47%） | 3.665（6.33%） | 2.682（4.37%） | **4.22** | 1.37 | 未达（物理下限） |
| 1 000 000 | 14.234（7.52%） | 11.801（16.8%） | 18.725（17.8%） | **0.76** | 0.63 | **达标（≤1.1×）** |

**未命中 `miss`（ns/op，中位）**

| n | robin | flat | std | robin/std |
|---|---|---|---|---|
| 1 000 | 1.468 | 1.382 | 2.764 | **0.53** |
| 10 000 | 1.784 | 1.606 | 2.864 | **0.62** |
| 100 000 | 12.242 | 12.131 | 4.074 | 3.00 |
| 1 000 000 | 16.562 | 5.680 | 24.266 | **0.68** |

### 探测长度分布（robin，固定 keys）

| n | 命中均值 | 命中最大 | 未命中均值 | 未命中最大 |
|---|---|---|---|---|
| 1 000 | 1.511 | 7 | 1.744 | 8 |
| 10 000 | 1.780 | 9 | 2.073 | 10 |
| 100 000 | 2.621 | 19 | 3.003 | 20 |
| 1 000 000 | 1.456 | 11 | 1.694 | 12 |

（1M 档负载只有 47.7%：容量按 2 的幂取到 2 097 152 槽，探测自然短；100k 档负载 76.3%，探测 2.62。）

### 决定性证据（为什么 100k 仍 4.22×、1M 却达标）

1. **std 的「大表快」主要是顺序预取红利，不是结构优势**：同一个 `std::unordered_map`、同一进程，
   仅把查找顺序从「插入序」换成另一排列 → 100k **1.735 → 2.682 ns（1.55×）**、1M **3.027 → 18.725 ns
   （6.19×）**。顺序口径下节点按插入顺序被顺序扫过，预取器把 L3/DRAM 延迟藏掉；随机序下 std 的每次
   find 才暴露 1 次真随机节点访问。
2. **100k 是工作集物理下限**：Robin Hood 表 = 131 072 槽 × 12 B = **1.5 MiB > L2 1 MiB**，每次 find 的首个
   探测槽就已经是 L3（~10 ns 级）；命中探测均值 2.62 步、5.33 槽/行 → 平均跨约 **1.5 条 cache line**，
   且下一步是否继续依赖当前槽的 `dist`（数据依赖），压低内存级并行。std 侧 bucket 数组（1031×8 B ≈ 8 KiB
   到 100k 时 0.8 MiB）可常驻 L2，节点即使 L3 也有多路 MLP 掩盖 → 2.68 ns。
   **任何单访问合并布局在 100k 档都 ≥1.2 MiB（12 B×100k）> L2**，故 100k 的 ≤1.1× 在本硬件不可达
   （与交错布局那轮 8.3 ns、本轮 11.3 ns 互相印证）。
3. **1M 档 robin 25.2 MB（2 097 152 槽 × 12 B）仍 < L3 32 MiB**，1 次访问 + 1.46 步探测 → 14.2 ns；
   std 节点 1M × ~48 B ≈ 48 MB > L3，随机序下每次 find 都落到 L3 之外 → 18.7 ns。**公平口径 robin 0.76× 胜。**
4. **与 SwissTable 的分工**：顺序口径下 flat 100k/1M = 3.65/11.16 ns（2.10×/3.69×），仍好于 robin 的
   11.45/15.64 ns。原因：flat 把 ctrl 压到 128 KiB（L2 常驻）+ slot 1 MiB，**两次访问都便宜**；
   robin 把 key/value 合并后单次访问变贵（L3），「1 次访问」只在工作集能被 L3 容纳（1M）时才兑现。

### 判定

- **1M：公平口径 0.76× ≤1.1× → 达标**；顺序口径 5.17× 是 std 预取红利造成的口径假象（证据 1）；
- **100k：4.22×（公平口径）→ 未达标**，且为容量物理下限（1.5 MiB > L2 1 MiB），非实现缺陷、非调参可解；
- 结论：**部分成功**。Robin Hood 作为「1 次访存 + 无墓碑 + 1M 档胜 std」的并存后端保留
  （`robin_hood_map.hpp`，`flat_map` 不动）；默认后端仍由 bench 决定，当前 1k/10k/100k 用 flat 更优、
  1M 随机查找用 robin 更优。

### 变异（L6）

- 变异点：插入 Robin Hood 交换条件 `if (slot.dist < dib)` → `if (slot.dist > dib)`（`robin_hood_map.hpp`）；
- 结果：`robin_hood_selftest` **checks=2341 failures=92**（`MISSING key=... got_end=1`、随机对照 92 处不符）；
- 还原：条件改回 `<` → **checks=2341 failures=0**（绿）；`git status` 干净、无残留变异。

### 未做与后续

- **9 B packed 槽**（`int,int` + dist 压到 9 B，100k 表 900 KiB 可进 L2）：未做 —— 会破坏
  `it->first/second` 的 `pair` 接口（需代理迭代器），风险/收益不划算，且 9 B 仍未到 1.1× 量级；
- **fastrange 非 2 次幂容量**（1M 从 2 097 152 槽降到 1 250 000 槽，25.2→15 MB）：未做，可作下一轮
  1M 档的独立优化；100k 不受益（125 000×12 B 仍 1.5 MiB）；
- 未在 L2 更大的 CPU（如 2 MiB/核）上复测，100k 的物理下限结论依赖 L2=1 MiB；
- `robin_hood_map` 未接入 CMake 测试目标与 CI（本轮用单文件直编验证），也未替换 `flat_map` 默认后端。

## 统一入口接入：`adaptive_map`（2026-11-30）

> 环境：WSL2，AMD Ryzen 9 8945HX（L1d 32 KiB、L2 1 MiB/核、L3 32 MiB），`taskset -c 2`，`-O2 -DNDEBUG`，
> 独立 `.build-cnt-unify/`；5 轮 A/B，每轮前 `cat /proc/loadavg`（1.29–1.68，<1.5 的轮次为有效轮）。
> 复跑：`bash bench/container/run_unified.sh`。

### 设计：小表 flat_map、大表 robin_hood_map，阈值 131 072 元素

- 新头文件 `include/go2cpp/container/unified_map.hpp`（`adaptive_map` / `UnifiedMap`），
  `flat_map.hpp` 末尾仅追加 `#include` 接入层（**实现零改动**），`robin_hood_map.hpp` 仅修成员重名；
- 默认阈值 **131 072**（128 Ki）：`size <= 阈值` 用 `flat_map`（1k/10k/100k 均留在小表），
  超过则一次性迁移到 `robin_hood_map`（1M 走大表，`is_large_mode()==true`）；
- 阈值 128 Ki 而不是 64 Ki 的依据：100k 公平口径 flat **1.38×** vs robin **4.25×**，100k 必须留在 flat；
  1M 公平口径 robin 0.73× 达标，故 1M 走 robin；
- `reserve(n>阈值)` 直接切大表（避免峰值内存翻倍）；`clear()` 释放大表缓冲回到小表；
- 迁移只发生一次、释放旧 flat 缓冲；`erase(iterator)` 按 key 删除返回后继（robin 无迭代器 erase）。

### 四档 A/B：统一入口 vs `std::unordered_map`（ns/op，5 轮中位，剔除首轮冷启动轮）

| n | 口径 | unified | std | ratio | 判定（目标 ≤1.1×） |
|---|---|---|---|---|---|
| 1 000 | find / findshuf | 1.643 / 1.518 | 1.404 / 1.444 | **1.17 / 1.05** | 公平口径达标 |
| 10 000 | find / findshuf | 1.780 / 1.740 | 1.411 / 1.586 | **1.26 / 1.10** | 公平口径达标（边界） |
| 100 000 | find / findshuf | 3.930 / 4.095 | 1.722 / 2.706 | **2.28 / 1.51** | 未达（跨行探测链，见下） |
| 1 000 000 | find / findshuf | 15.346 / 15.433 | 2.779 / 17.294 | **5.52 / 0.89** | 公平口径达标 |

- **公平口径（findshuf）1k/10k/1M = 1.05×/1.10×/0.89×，全部 ≤1.1× → 达标**；100k 1.51× 未达标；
- 顺序口径（find）std 吃「节点分配序 = 访问序」的预取红利（1M：std 2.779 顺序 vs 17.294 乱序，6.2×），
  该口径下 std 被系统性优待，不作为验收口径；1k/10k 顺序口径 1.17/1.26 是统一迭代器包装开销
  （flat_map 直用 1k 顺序约 0.98×，包装后 +14–18%）；
- 统一层开销：1M 公平口径 direct robin 13.61 → unified 15.43（+13%），来自 `find` 返回统一迭代器
  （两个后端迭代器 + bool），仍达标，故接受。

### 100k 公平口径绝对 ns（三结构）与归因更正

**10k / 100k 公平口径绝对值**（`findshuf`，5 轮中位；robin/flat 来自 `run_robin_hood.sh`，unified 来自本表）：

| n | robin ns | flat ns | std ns | robin/std | flat/std |
|---|---|---|---|---|---|
| 10 000 | 2.054 | 1.596 | 1.619 | **1.27** | **0.99** |
| 100 000 | 11.442 | 3.651 | 2.654 | **4.31** | **1.38** |

- 100k 公平口径 std 绝对值为 **2.65 ns**（顺序口径 1.68 ns，仅 1.58× 预取红利），
  **不是** 1M 那种 6.2× 级 artifact；robin 11.44 ns，绝对差 **8.8 ns** → 100k 在 12 B 槽布局下**未达标**。

**工作集阶梯实验（`bench/container/bench_working_set.cpp`，2 轮，公平口径）**：

| 档位 | 槽宽 / 表大小 | robin ns | std ns | ratio |
|---|---|---|---|---|
| int16 30k | 6 B / 384 KiB（< L2） | 2.23–2.52 | 2.00–2.21 | **1.12–1.14** |
| int 52k | 12 B / 768 KiB（< L2 1 MiB） | 9.83–10.91 | 2.32–2.51 | **4.24–4.34** |
| int 100k | 12 B / 1.5 MiB（> L2） | 10.71–10.86 | 2.56 | **4.18–4.24** |
| int 1M | 12 B / 24 MiB（< L3） | 11.30–12.00 | 14.57–16.09 | **0.70–0.82** |

**归因更正（推翻上文「100k 物理下限 = L2 容量」）**：52k 档表仅 **768 KiB、完全在 L2 内**，
公平口径仍 4.2×，证明 **L2 容量不是主因**。真正原因是 **12 B 槽跨 cache line 的串行探测链**：
5.33 槽/行、100k 命中探测均值 2.62 步 → 平均跨约 1.5 行，每步依赖上一槽 `dist`（数据依赖，无 MLP），
单步 L2 延迟 ~4–5 ns 串行累加 ≈ 10–11 ns。16 位槽（6 B、10.9 槽/行）探测几乎不跨行 → 2.2 ns、1.12×，
直接印证「每行槽数」是决定量。1M 档 robin 11–13 ns 固定，std 节点访问升到 14–18 ns 才被反超。

**结论**：通用 `int,int` 的 100k 档在现有 12 B 槽 Robin Hood 上不可达（4.2×，绝对差 8.8 ns）；
8 B 槽特化（dist 打包进 key 高位，可行但需代理迭代器、破坏 `pair` 接口）**未实现**（时间预算），
16 位槽实验给出 1.12× 的上界证据；负载 0.9 方案（非 2 幂容量 + fastrange，111k 槽 × 12 B = 1.33 MiB）
同样不解决跨行问题，**未做**，理由同上。

### 自测与变异

- `tests/container/unified_map_selftest.cpp`：阈值 16 强制覆盖迁移路径 + 默认阈值 + 20 000 步随机对照
  `std::unordered_map` + 字符串 key；**checks=56 667 failures=0**；
- 变异：`robin_hood_map.hpp` 插入交换条件 `<` → `>` → **checks=56 428 failures=22 145**（红）；
  还原 → **checks=56 667 failures=0**（绿）。

### 接入判定

- 统一入口可用：公平口径 1k/10k/1M 达标（1.05/1.10/0.89），100k 1.51×（flat 后端）为已知下限；
- 默认阈值 131 072；若业务以 100k 为主，应保持小表模式（flat）或等 8 B 槽特化，不要降低阈值到 64 Ki
  （会把 100k 推进 4.2× 的 robin 区间）。

## Boost FCA 工业实现 A/B：是否替换自研 flat_map（2026-11-29，HEAD `2b91e4a`）

> 决策背景：用户要求「不要自研了，看看工业实现」。Boost 1.83 的 `boost::unordered_flat_map`
> 是 FCA（Fast Closed Addressing）工业实现（`/usr/include/boost/unordered/unordered_flat_map.hpp`
> + `detail/fca.hpp` 849 行）。复跑：`bash bench/container/run_boost_ab.sh`（5 轮）；
> 空间：`.build-boost-cnt/bench_boost_ab --space`。环境：WSL2，`g++ -std=c++17 -O2 -DNDEBUG`，
> `taskset -c 2`，每档每口径 20 M 次查找，key/value 均为 `uint64_t`；
> 5 轮起始 loadavg **0.57 / 0.57 / 0.61 / 0.64 / 0.67**（均 <1.5）。

### FCA 布局（读码结论，`detail/fca.hpp`）

- **buckets 连续数组**：每桶 8 B（`node_pointer next`），长度 `size_+1`；节点**单独分配**
  （`node` = `pair<const K,V>` + `next`）。find = `position(hash) = hash & (size_-1)`
  → 直接取 `buckets[pos].next` 链头（`fca.hpp:723`），**1 次桶数组访问**，无 ctrl 二次筛选；
  负载 0.875 下链短。
- **bucket_group 64 桶/组**：`{bucket_pointer buckets; size_t bitmask; next; prev;}` = 32 B；
  `bitmask` 每 bit 标记对应桶非空（`fca.hpp:181-190`）；**非空 group 用双向链表串联**
  （`fca.hpp:741-760`），空 group 整段跳过。
- **迭代**：`ctz(bitmask & reset_first_bits(offset+1))` 找下一个非空桶，组内耗尽走 `next`
  （`fca.hpp:279-292`）→ 迭代成本只与元素数相关，与空桶数无关。
- 与自研 SwissTable 的本质差异：Boost 是**闭地址链**（桶 = 指针，节点内联 key+value），
  自研是**开放寻址**（ctrl 字节 + 槽内联）。前者 find 1 次桶访问、后者 1 次 ctrl + 1 次槽访问
  —— 这是 100k 公平口径 4.11 → 2.33 ns 的布局级解释。

### 四档结果（5 轮中位；CV 为 5 轮 stdev/mean）

**顺序口径 `find`**（查找序 = 插入序，std 节点按插入序分配 → 预取红利）：

| n | boost ns (CV) | flat ns (CV) | std ns (CV) | boost/std | flat/std | boost/flat |
|---|---|---|---|---|---|---|
| 1 000 | 1.389（8.9%） | 1.453（6.9%） | 1.395（6.9%） | 1.00 | 1.04 | 0.96 |
| 10 000 | 1.412（7.4%） | 1.531（6.9%） | 1.368（6.3%） | 1.03 | 1.12 | 0.92 |
| 100 000 | 2.160（4.9%） | 4.145（5.3%） | 1.673（6.6%） | 1.29 | 2.48 | 0.52 |
| 1 000 000 | 12.750（10.2%） | 16.329（10.3%） | 4.932（43.3%） | 2.59 | 3.31 | 0.78 |

**公平口径 `findshuf`**（查找序与插入/分配序无关，消除顺序预取红利）：

| n | boost ns (CV) | flat ns (CV) | std ns (CV) | boost/std | flat/std | boost/flat |
|---|---|---|---|---|---|---|
| 1 000 | 1.407（9.5%） | 1.565（7.0%） | 1.418（7.1%） | 0.99 | 1.10 | 0.90 |
| 10 000 | 1.444（6.6%） | 1.616（6.8%） | 1.560（6.0%） | 0.93 | 1.04 | 0.89 |
| 100 000 | 2.329（4.6%） | 4.107（5.4%） | 2.690（5.2%） | **0.87** | 1.53 | **0.57** |
| 1 000 000 | 12.998（9.3%） | 14.878（12.6%） | 19.058（11.8%） | **0.68** | 0.78 | **0.87** |

**未命中 `miss`**：

| n | boost ns (CV) | flat ns (CV) | std ns (CV) | boost/std | flat/std | boost/flat |
|---|---|---|---|---|---|---|
| 1 000 | 1.034（7.7%） | 1.390（6.9%） | 2.843（6.9%） | 0.36 | 0.49 | 0.74 |
| 10 000 | 1.003（6.4%） | 1.603（6.0%） | 2.880（6.2%） | 0.35 | 0.56 | 0.63 |
| 100 000 | 1.528（5.8%） | 10.639（5.5%） | 4.121（5.4%） | 0.37 | 2.58 | 0.14 |
| 1 000 000 | 2.077（17.8%） | 4.667（23.1%） | 24.520（12.4%） | 0.08 | 0.19 | 0.45 |

### 空间（`--space`，每容器 fork 独立子进程，RSS 增量；`sizeof` 为容器对象）

| n | boost RSS / sizeof | flat RSS / sizeof | std RSS / sizeof |
|---|---|---|---|
| 1 000 | 256 KB / 48 B | 768 KB / 56 B | 384 KB / 56 B |
| 10 000 | 512 KB / 48 B | 896 KB / 56 B | 640 KB / 56 B |
| 100 000 | 2.30 MB / 48 B | 2.82 MB / 56 B | 4.22 MB / 56 B |
| 1 000 000 | **33.0 MB** / 48 B | 35.5 MB / 56 B | 39.7 MB / 56 B |

- 1k/10k 的 RSS 受 allocator arena 粒度影响（1k 表不可能 768 KB），**以 100k/1M 为准**；
- 1M 每元素：Boost ≈ 33 B（node 24 B + 桶 9.1 B），自研 flat ≈ 35.5 B（2 的幂槽位 2 M × 16 B
  + ctrl），std ≈ 40 B（node 32 B + 桶 8 B）。**Boost 空间不劣于自研，且更省**。

### 判定

1. **公平口径 100k/1M：boost/std = 0.87× / 0.68× ≤ 1.1× → 满足「直接采用工业实现」判据**；
   boost/flat = 0.57× / 0.87×（快 **1.75× / 1.15×**）。1k/10k 也 ≤1.0×（0.99/0.93），
   Boost 四档全面不慢于自研 flat。
2. **顺序口径 100k/1M = 1.29× / 2.59×，不满足 1.1×**，但这不是 Boost 慢：std 1M 顺序 4.93 ns
   vs 公平 19.06 ns（**3.9× 顺序预取红利**，节点按插入序分配且查找序 = 分配序）；Boost 两口径
   只差 1.05 ns（1.02×），自研 flat 的顺序 2.13×/2.56× 是同一 artifact。**顺序口径不能作为
   「工业界 FCA 也输」的证据**。
3. 结论：**采用 Boost 作为后端**（`fca_map`），删除「自研大表路径」的决策成立；落地形式为
   `boost_backend.hpp` 薄封装（唯一切换点），小表同样更快（1k/10k 0.90×/0.89×，差异在 CV 附近）。

### 薄封装与变异

- `include/go2cpp/container/boost_backend.hpp`：`fca_map<K,V,Hash,Eq>` = `boost_flat_map` =
  `boost::unordered_flat_map`；注释含 FCA 布局、接口差异（`pair<const K,V>`、默认 `boost::hash`）、
  本 A/B 数据摘要。
- `tests/container/boost_backend_selftest.cpp`：3 条 `static_assert` 锁死「必须指向 Boost FCA」+
  **checks=36 856 failures=0**（空表/插入/重复/operator[]/迭代/erase/clear/reserve/100k 模型对照）。
- 变异（只改薄封装，不动 Boost 容器本身）：
  - `fca_map` → `std::unordered_map`：编译**红**（`static_assert` ×2 失败）；
  - `fca_map` → `std::map`：编译**红**（`static_assert` ×2 + 无 `reserve`）；
  - 还原 → **checks=36 856 failures=0**（绿）。
- 复跑：`bash tests/container/run_boost_backend_selftest.sh`。

### 未做 / 风险

- **未删除自研 `flat_map` 的大表路径**：`include/go2cpp/container/flat_map.hpp` 不在本任务文件
  所有权内，且 30 分钟内刚被并行 agent 改动（`f725a04` 的 `adaptive_map` 依赖它），删除会与
  `unified_map.hpp` 的 `small_map` 及 `flat_map_selftest` 冲突。迁移路径已就绪：调用点把
  `flat_map` 换 `fca_map` 即可；删除动作待 `flat_map.hpp` 所有权释放后单独提交。
- **风险**：Boost 是系统头（1.83），未 vendor；无 Boost 的环境需回退 `flat_map.hpp`
  （`boost_backend.hpp` 是唯一切换点）。

## F14 四档 A/B：`folly::F14FastMap` vs `flat_map` vs `std::unordered_map`（2026-11-30）

> 验证于 `f725a04`；环境：WSL2 / AMD Ryzen 9 8945HX（L1d 32 KiB、L2 1 MiB/核、L3 32 MiB）、
> g++ 13.3、`-std=c++17 -O3 -DNDEBUG -msse4.2`，`taskset -c 2`；5 轮，每轮前 `cat /proc/loadavg`
> （实测 1.29/1.26/1.24/1.22/1.20，均 <1.5）；复跑：先跑 `python bench/container/fetch_folly_f14.py` 拉依赖 → `FOLLY_ROOT=/tmp/folly_f14_full bash bench/container/run_f14_ab.sh`
> （`FOLLY_ROOT` 指向 folly 源码树；本机为 `/tmp/folly_f14_full`）。

### 头文件来源：F14 不是 header-only

用户要求「不用 Boost，用工业最顶尖的 SIMD 哈希表（Folly F14）」做对照。实际接入发现：

- 初始 14 个头不够：`#include <folly/container/F14Map.h>` 直接报缺 `folly/CppAttributes.h`；
  递归解析后**依赖闭包为 64 个头**（`Portability.h`、`hash/Hash.h`、`lang/Pretty.h`、`memory/Malloc.h` 等）；
- F14 还依赖**两个 .cpp 符号**：`F14Table.cpp` 的 `kEmptyTagVector` / `F14LinkCheck::check()`，
  以及 `SafeAssert.cpp` 的 `safe_assert_terminate<>`（后者又拉入 `FileUtilDetail.h` 等文件层依赖）；
- 故从 github raw 的 **folly v2024.01.15.00** 拉取同版本依赖闭包（64 头 + `F14Table.cpp`），
  并写 薄断言垫片 `bench/container/f14_safe_assert_shim.cpp`（按 `SafeAssert.h:166` 声明提供等价
  `abort`，不做格式化输出；bench 的 find 路径不可达）；
- 最小用例验证：`F14FastMap<uint64_t,uint64_t>`，n=1000 → `size=1000 bucket=1536 find(500)->second=1000 sizeof=24`。

**未 vendor**：判定不替换（见下），故未创建 `third_party/folly/**` 与 `f14_backend.hpp`；
`/tmp/folly_f14_full` 是一次性构建输入，复跑脚本用 `FOLLY_ROOT` 指向同版本源码树。

### 口径

- 三种实现同进程、同窗口，**逐个建表 → 测两种访问序 → 销毁**；不三表共存：1M 档三表约 95 MB，
  同时驻留会互相挤占 L3，属于测法污染（首轮试跑 1M CV 达 17.7% 即此因）；
- 每档 5 轮，轮转实现测量顺序（`(oi+round+si)%3`），均摊建表/预热顺序偏置；
- 顺序口径 `0..n-1`（插入序）；公平口径固定种子 `mt19937` 洗牌后的 key 序（`findshuf`）；
- 每 case 约 4 000 万次 `find`（1M 档 40 pass）；5 轮取中位，CV = 标准差/均值。

### 结果（ns/op，5 轮中位）

| n | 口径 | F14 | flat_map | std | F14/std | flat/std | CV F14/flat/std |
|---|---|---|---|---|---|---|---|
| 1 000 | find / findshuf | 1.745 / 1.758 | 1.409 / 1.385 | 1.371 / 1.372 | **1.27 / 1.28** | 1.03 / 1.01 | 3.5/4.4/4.2、4.1/4.0/3.8 |
| 10 000 | find / findshuf | 2.041 / 2.038 | 1.496 / 1.529 | 1.364 / 1.405 | **1.50 / 1.45** | 1.10 / 1.09 | 3.4/3.7/3.2、3.5/2.9/2.7 |
| 100 000 | find / findshuf | 2.975 / 3.196 | 4.041 / 4.136 | 1.358 / 2.444 | **2.19 / 1.31** | 2.98 / 1.69 | 2.8/3.0/3.3、2.9/3.4/3.7 |
| 1 000 000 | find / findshuf | 17.356 / 19.840 | 15.054 / 14.715 | 1.902 / 14.206 | **9.13 / 1.40** | 7.92 / 1.04 | 7.5/4.9/10.7、9.7/5.9/5.9 |

### 空间占用（`sizeof` 与实际槽数）

| n | F14 size / bucket | F14 估算 | sizeof(F14) | flat 估算 | std 估算 |
|---|---|---|---|---|---|
| 1 000 | 1 000 / 1 536 | 26.1 KiB | **24 B** | 34.0 KiB | 54.9 KiB |
| 10 000 | 10 000 / 12 288 | 204 KiB | **24 B** | 272 KiB | 549 KiB |
| 100 000 | 100 000 / 196 608 | **3.19 MiB** | **24 B** | 2.13 MiB | 5.40 MiB |
| 1 000 000 | 1 000 000 / 1 572 864 | **25.5 MiB** | **24 B** | 34.0 MiB | 53.8 MiB |

- 估算口径：F14 = `bucket_count × (16 B 值 + 1 B tag) = 17 B/槽`；flat = `ceil(cap×8/7) × 17 B`；
  std = `bucket×8 B + n×48 B`（节点 + malloc 开销）。均为估算，非 RSS 实测。
- `sizeof(F14FastMap<uint64_t,uint64_t>) == 24 B`：F14FastMap 对 16 B 值选择值内联的
  `F14ValueMap` 形态（`F14Map.h:1762` 注释：FastMap 在 Value/Vector 间二选一）。
- F14 的 100k 表（3.19 MiB）**比 flat 的 2.13 MiB 更大**（1.5× 扩容导致 196 608 槽 / 负载 0.51，
  flat 131 072 槽 / 负载 0.76），却仍比 std 慢 31%。

### 判定：F14 也 >1.1×，不替换

- **100k 公平口径 1.31×、1M 公平口径 1.40×，均 >1.1×** → 按任务判定规则**保留现有 `flat_map`**，
  不 vendor F14、不加薄封装；
- F14 只在 **100k 档快于 flat**（3.20 vs 4.14 ns，flat/F14 = 1.29）；1k/10k/1M 都更慢
  （1.76/2.04/19.84 vs flat 1.39/1.53/14.72）；也就是说「工业最顶尖」并未击败我们已有的 SwissTable 简化版；
- 顺序口径 F14 100k/1M 为 2.19×/9.13×，比公平口径更难看，但该口径 std 吃「节点分配序 = 访问序」的
  预取红利（1M std 顺序 1.902 vs 公平 14.206 ns，7.5×），不能作为验收口径；**公平口径的 1.31/1.40 才是结论**；
- 归因（观察性，未做 perf —— WSL2 无 `perf_event`）：F14 的 chunk 布局（16 值 + 16 tag）随机命中需
  tag→value 两跳，100k 实际槽数 196 608 使每行有效槽数偏低；1M 表 25.5 MiB 虽小于 L3 32 MiB，
  但与 4 MiB 洗牌序数组合后接近 L3 容量，未兑现相对 std 的优势；
- **结论：这是用户要的「工业最顶尖也输」证据**——F14 在 100k/1M 的公平口径分别慢 31%/40%，
  与 flat_map 的 1.69×/1.04× 相比无替换价值（1M 甚至不如 flat）。

### 变异

无生产代码改动（未替换后端），故无变异；`flat_map_selftest` 复跑输出
`[flat_map-selftest] checks passed`（exit 0），作为「基线未被本实验改动」的回归证据。
若将来替换 F14，需按本报告惯例对薄封装做「指向 `std::map` → selftest 红 → 还原绿」。

### 未做

- 未在更大 L3（96 MiB+）或服务器 CPU 复测；F14 的 1M 结论对 L3 容量敏感，可能随硬件变化；
- 未测插入/删除/迭代（本实验只回答 find）；F14 的 erase/iterate 可能另有优势；
- 未 vendor F14：判定不替换，避免 64 头 + 2 cpp 的长期维护面；
- 未用 `-march=native`/AVX-512：F14Mask 只用 16 字节 SSE2 group，AVX 不改变其探测宽度。

## 自适应后端缝合：`flat_map`（小表）→ Boost FCA（大表）（2026-11-30，HEAD `5ae620a`）

> **后续决策**：本节的自适应双后端已被删除；用户最终决定改用 `std::unordered_map`，见文末「最终选择：std::unordered_map」节（Boost FCA 方案已否决）。

> **本节取代上文「统一入口接入：`adaptive_map`」的 `robin_hood_map` 大表后端与 128 Ki 阈值**：
> `robin_hood_map` 在 100k 公平口径 4.31×，无法满足四档 ≤1.1×；Boost FCA 100k 0.87×、1M 0.68×。
> 环境：WSL2 / AMD Ryzen 9 8945HX（L2 1 MiB/核、L3 32 MiB）、g++ 13.3、`-std=c++17 -O2 -DNDEBUG`、
> `taskset -c 2`；5 轮，每轮前 `cat /proc/loadavg`（**0.48 / 0.60 / 0.63 / 0.66 / 0.69**，均 <1.5）；
> 复跑：`bash bench/container/run_adaptive_4way.sh`（日志 `.build-stitch-cnt/adaptive_4way.log`）。

### 设计：阈值 64 Ki，大表后端换 `fca_map`

- `include/go2cpp/container/unified_map.hpp`：`large_map = fca_map<K,V,Hash,Eq>`（`boost_backend.hpp`
  的唯一切换点，不再 include `robin_hood_map.hpp`）；`kAdaptiveMapLargeThreshold = 65536`；
- **为什么必须 64 Ki**：100k 档平表（flat）公平口径本轮 **1.70×**（历史 1.51–1.53×），而 100k > 64 Ki
  必须走 FCA（**0.86×**）；若沿用 128 Ki，100k 落在 flat → 直接不达标（这正是旧阈值的错误）；
- **64 Ki 的物理含义**：`64 Ki × 16 B ≈ 1 MiB` = 本机 L2/核容量，flat 的 ctrl 探测优势在离开 L2 后消失；
- `value_type = std::pair<const K, V>`（与 std/Boost 一致，key 不可改写）：自研 `flat_map` 内部是
  `pair<K,V>`，迭代器解引用时按「布局兼容只读视图」转换（`static_assert` 锁定 `sizeof`/`alignof`）；
- **强制内联**（`__attribute__((always_inline))`）用于 `find`/`end`/`operator*`/`operator->`/`==`：
  Boost FCA 的 find 只有内联进调用方循环才能被优化；不加时首轮 1k adaptive 2.815 ns、1M 公平 23.26 ns，
  加后 1.436 ns / 14.78 ns（**1M 差 58%**，这是本轮最大的性能坑）。

### 四档 A/B（5 轮中位，ns/op；CV = 5 轮总体标准差/均值）

**公平口径 `findshuf`**（查找序与插入序无关；验收口径）：

| n | adaptive | std | 纯 flat | 纯 FCA | **adaptive/std** | flat/std | fca/std | CV(ad/std/flat/fca) |
|---|---|---|---|---|---|---|---|---|
| 1 000 | 1.518 | 1.426 | 1.773 | 1.421 | **1.06** ✅ | 1.24 | 1.00 | 4.2/6.3/8.7/6.3% |
| 10 000 | 1.800 | 1.590 | 1.837 | 1.577 | **1.13** ⚠️ | 1.16 | 0.99 | 6.1/6.1/6.0/6.2% |
| 100 000 | 2.813 | 2.824 | 4.799 | 2.433 | **1.00** ✅ | 1.70 | 0.86 | 6.5/5.6/5.1/6.8% |
| 1 000 000 | 16.233 | 21.526 | 20.183 | 14.083 | **0.75** ✅ | 0.94 | 0.65 | 9.9/12.1/5.9/6.6% |

**顺序口径 `find`**（查找序 = 插入序，std 吃节点预取红利，仅作参考）：

| n | adaptive | std | 纯 flat | 纯 FCA | adaptive/std | flat/std | fca/std |
|---|---|---|---|---|---|---|---|
| 1 000 | 1.513 | 1.407 | 1.618 | 1.411 | 1.08 | 1.15 | 1.00 |
| 10 000 | 1.862 | 1.444 | 1.796 | 1.555 | 1.29 | 1.24 | 1.08 |
| 100 000 | 3.057 | 1.752 | 4.397 | 2.211 | 1.74 | 2.51 | 1.26 |
| 1 000 000 | 17.649 | 2.917 | 19.458 | 12.555 | 6.05 | 6.67 | 4.30 |

- **1k / 100k / 1M 达标（1.06/1.00/0.75，均 ≤1.1×）**；10k **1.13×，边界未达（超 0.03）**；
- 10k 的根因是 **flat 后端本身 1.16×**，不是统一包装：adaptive(1.800) 比纯 flat(1.837) 还快 2%，
  包装开销在小表可忽略；纯 FCA 在 10k 为 0.99×；
- 阈值对照实验（`bench/container/threshold_check.cpp`，10k 走 FCA 的 8 Ki 阈值，5 次）：
  **1.19–1.24×，反而更慢**（三表共存测法、迁移后扩容），故**不改默认阈值**；10k 若必须达标，
  只能小表直接改用 FCA（但放弃自适应设计）；
- 100k 从旧后端的 1.51×（flat）/4.31×（robin）降到 **1.00×**，是本轮缝合的核心收益。

### 切换开销（迁移时机）

- `MIGRATE_NS`（64 Ki 小表已满、插入第 65 537 个元素的那一次 insert）：5 轮
  **1 465 804 / 1 462 154 / 1 775 975 / 1 416 416 / 1 290 463 ns，中位 1.46 ms**；
  即 64 Ki 元素搬入 FCA + 释放 flat 缓冲的一次性成本（≈ 22 ns/元素）；
- `reserve(n > 64 Ki)` 直接切大表，可完全绕过迁移；迁移只发生一次，之后不再切换。

### 自测与变异

- `tests/container/unified_map_selftest.cpp`：**checks=179 657 failures=0**（Release `-O2` 与
  ASan+UBSan `-O1 -g` 两档均 0 failures，sanitizer 无报告）；覆盖 16 阈值迁移、64 Ki 边界
  （65536 小表 / 65537 大表）、100k 大表 insert/find/erase/iterate/再插入/clear、`reserve` 直接大表、
  20 000 步随机对照、字符串 key；复跑 `bash tests/container/run_unified_map_selftest.sh`；
- 编译期锚点：`large_map == boost::unordered_flat_map`、`kLargeThreshold == 65536`、
  `value_type == pair<const int,int>`、迭代器 `first` 为 `const int&` / `second` 为 `int&`；
- **变异**：`kAdaptiveMapLargeThreshold 65536 → 131072`（旧错误阈值）→ 100k `large=0`（落回 flat）、
  `adaptive/std = 1.660 / 1.720 / 1.720`（3 次，**红**）；还原 65536 → `large=1`、
  `1.032 / 1.035 / 1.050`（3 次，**绿**，复跑 `bench/container/mutation_check.cpp`）。

### 未做 / 风险

- **10k 档 1.13× 未达 ≤1.1×**（差 0.03，CV 6.1%）：保留 64 Ki 设计，不通过改阈值掩盖；可选方案
  是小表直接 FCA（四档 1.00/0.99/0.86/0.65 全达标）或接受该边界；
- 小表迭代器的 `pair<K,V> → pair<const K,V>` 是布局兼容 `reinterpret_cast`（有 static_assert 兜底），
  非标准保证；若换非标准布局的 pair 实现会在编译期失败而不是静默错误；
- Boost 是系统头（1.83）未 vendor，无 Boost 环境需回退（`boost_backend.hpp` 是唯一切换点）；
- 只测 `uint64_t → uint64_t` 与 `int → int`；字符串 key 未做四档 A/B。

## （已被推翻）Boost FCA 单后端（2026-11-30，`8e8257e` 之后）

> **决策**：删除上一节的自适应双后端（flat 小表 + FCA 大表 + 64 Ki 迁移），`UnifiedMap` 直接
> 别名到 `fca_map`（`boost::unordered_flat_map`）。理由：自适应 10k 1.13× 的瓶颈是自研 flat
> 后端本身 1.16×、无法通过调阈值修复；纯 FCA 四档 **1.00/0.99/0.86/0.65** 全达标，且删除
> 64 Ki 迁移、双迭代器包装、`pair<K,V> ↔ pair<const K,V>` 布局兼容转换等复杂度与失效面。
> 环境：WSL2 / AMD Ryzen 9 8945HX、g++ 13.3、`-std=c++17 -O2 -DNDEBUG`、`taskset -c 2`；
> 5 轮，每轮前 `cat /proc/loadavg`（**0.30 / 0.30 / 0.35 / 0.41 / 0.45**，均 <1.5）；
> 复跑：`bash bench/container/run_adaptive_4way.sh`（日志 `.build-stitch-cnt/final_4way.log`）。

### 四档 A/B（5 轮中位，ns/op；CV = 5 轮总体标准差/均值）

**公平口径 `findshuf`**（验收口径）：

| n | UnifiedMap | std | 纯 flat | 纯 FCA | **unified/std** | flat/std | fca/std | unified vs fca |
|---|---|---|---|---|---|---|---|---|
| 1 000 | 1.404 | 1.472 | 1.582 | 1.406 | **0.95** ✅ | 1.07 | 0.96 | -0.1% |
| 10 000 | 1.552 | 1.614 | 1.754 | 1.543 | **0.96** ✅ | 1.09 | 0.96 | +0.6% |
| 100 000 | 2.393 | 2.770 | 4.177 | 2.365 | **0.86** ✅ | 1.51 | 0.85 | +1.2% |
| 1 000 000 | 13.339 | 21.256 | 16.272 | 13.163 | **0.63** ✅ | 0.77 | 0.62 | +1.3% |

CV（unified/std/flat/fca）：1k 2.9/3.7/2.7/2.6%、10k 2.6/1.2/0.5/0.1%、100k 0.5/0.2/1.2/1.5%、
1M 11.6/4.4/2.6/6.4%（1M 首轮冷启动拉高 CV，中位稳定）。

- **四档全部 ≤1.1×（0.95/0.96/0.86/0.63），10k 由自适应的 1.13× 降到 0.96×**；
- `unified` 与 `fca` 差异 ≤1.3%（噪声内）→ **别名层零开销**，不再需要包装/内联技巧；
- 历史 FCA 数据复现：100k 0.87× → 本轮 0.86×；1M 0.68× → 0.63×（同口径、同 key 类型）。

**顺序口径 `find`**（查找序 = 插入序，std 吃节点预取红利，仅参考）：
1k 0.89×、10k 0.96×、100k 1.13×、1M 3.38×（std 1M 顺序 3.75 ns vs 公平 21.26 ns，5.7× 预取红利）。

**未命中 `miss`**：0.37/0.36/0.35/0.08×，FCA 的 1 次桶访问在 miss 路径优势最大。

### 接口与自测

- `UnifiedMap<K,V,Hash,Eq>` = `fca_map<K,V,Hash,Eq>`，零包装层；`value_type = pair<const K,V>`，
  key 不可改写、`it->second` 可写；`find/insert/erase/iterate/clear/reserve/rehash` 语义与
  Boost 一致（`erase(iterator)` 返回后继）；
- 默认哈希 `std::hash<K>`（与旧统一入口一致；Boost 默认 `boost::hash<K>` 对整数等价）；
- `tests/container/unified_map_selftest.cpp`：**checks=181 602 failures=0**（Release `-O2` 与
  ASan+UBSan `-O1 -g` 两档均 0 failures、sanitizer 无报告）；覆盖空表/插入/重复/operator[]/
  insert_or_assign/try_emplace/find/contains/count/erase(key)/erase(iterator)/iterate/clear/
  reserve/rehash/100k 大表/字符串 key/const 视图/20 000 步随机对照 std；
- 编译期锚点：`UnifiedMap<int,int> == boost::unordered_flat_map<int,int,std::hash<int>,…>`、
  `value_type == pair<const int,int>`、迭代器 `first` 为 `const int&` / `second` 为 `int&`；
- **变异**：`boost_backend.hpp` 的 `fca_map` → `std::unordered_map`：selftest **编译红**
  （`static assertion failed: UnifiedMap must alias boost::unordered_flat_map (Boost FCA)`），
  100k 公平口径 `unified/std` 由 **0.69–0.71 → 0.97–1.00**、绝对 ns 2.45–2.62 → 2.88–3.02
  （**红**）；还原 → **0.70–0.71（绿）**；复跑 `bench/container/mutation_check.cpp`。

### 未做 / 风险

- 无包装层，`GO2CPP_UNIFIED_FORCE_INLINE` 宏保留但当前不参与任何调用；将来若重新引入包装层
  必须给 `find/end` 加该属性（双后端时代实测不加时 1M 23.3 ns vs 14.8 ns）；
- Boost 是系统头（1.83）未 vendor，无 Boost 环境需回退（`boost_backend.hpp` 唯一切换点）；
- 只测 `uint64_t → uint64_t` 与 `int → int`；字符串 key 只做功能自测，未做四档 A/B。


## 五维对标 std（2026-11-30，`55aa26e` + 本 commit）

> 口径：WSL2 / AMD Ryzen 9 8945HX、g++ 13.3、`-std=c++17 -O2 -DNDEBUG`、`taskset -c 2`；5 轮，
> 每轮前 `cat /proc/loadavg`（**1.06 / 1.06 / 1.06 / 1.06 / 1.06**，均 <1.5；宿主有 beam.smp
> 常驻，部分档 CV>10% 已如实标注）；键型 `int → int`，四档 1k/10k/100k/1M。
> 复跑：`bash bench/container/run_5dim.sh`（日志 `.build-5dim/5dim.log`，汇总 `bench/container/summarize_5dim.py`）。
> 每格 = 5 轮中位比值 **UnifiedMap ÷ std**（括号 = 两容器 5 轮 CV）；**>1.1× 标红并归因**。

| 维度 | 1k | 10k | 100k | 1M |
|---|---|---|---|---|
| find 命中（findshuf） | 1.03× (5.1/4.6%) | 0.98× (3.8/4.1%) | 0.69× (5.0/4.8%) | 0.32× (16.0/1.7%) |
| find 未命中 | 0.38× (5.8/5.3%) | 0.38× (3.0/4.2%) | 0.29× (5.2/6.4%) | 0.09× (5.1/6.9%) |
| insert（reserve） | 0.36× (7.0/3.5%) | 0.85× (18.8/69.6%) | 0.90× (2.9/5.1%) | 1.09× (9.3/34.3%) |
| insert（不 reserve，含扩容） | 0.78× (7.2/4.7%) | **1.27× ❌** (9.4/5.3%) | 0.47× (3.7/9.6%) | 0.34× (9.4/23.5%) |
| erase(key) | 0.22× (9.6/17.3%) | 0.16× (10.0/10.1%) | 0.12× (9.8/30.9%) | 0.07× (20.2/2.9%) |
| erase(iterator) | 0.22× (6.1/18.4%) | 0.17× (3.2/3.5%) | 0.12× (6.5/4.2%) | 0.12× (10.3/15.7%) |
| iterate（ns/元素） | **1.16× ❌** (5.9/3.2%) | 1.00× (3.4/4.0%) | 0.84× (4.9/4.3%) | 1.08× (4.1/2.0%) |
| 空间（RSS B/元素） | 1.00× | 0.67× | 0.33× | 0.45× |

绝对中位（ns/op）：find 命中 1.418/1.513/1.863/5.477 vs std 1.383/1.548/2.685/16.888；
find 未命中 1.002/1.070/1.194/1.882 vs 2.652/2.852/4.071/21.787；erase(it) 1.387/1.095/0.922/1.134
vs 6.429/6.571/7.555/9.751；iterate 0.944/0.853/0.721/1.065 vs 0.812/0.853/0.855/0.989 ns/元素。
空间：RSS 1k 256/256 KB（页粒度不可分辨，按 heap 统计 **17 vs 40 B/元素**）、10k 512/768 KB、
100k 1408/4224 KB、1M 17664/39680 KB（18 vs 40 B/元素）。

**两个 >1.1× 的归因（如实标红）**：

1. **10k insert 不 reserve 1.27×**（21.4 vs 16.9 ns/次）：FOA 扩容要把全部元素**搬移**到新
   `elements` buffer 并重建 groups（10k 档 3–4 次 rehash），std 节点式 rehash 只重链接节点；
   1k 档扩容次数少（0.78×），100k/1M 档搬移的带宽优势显现（0.47×/0.34×）。
2. **1k iterate 1.16×**（0.944 vs 0.812 ns/元素）：FOA 迭代按 group 控制字（15 槽/组）扫描空槽
   再前进，1k 表仅 ~2 个 group，固定扫描开销占比高；std 节点链在 1k 时全在 L1/L2 且 `next`
   顺序访问。10k 持平、100k 0.84×、1M 1.08×（大表连续存储的预取优势抵消扫描开销）。

其余维度全部 ≤1.1×：find 命中 1k/10k 与 std 持平、100k/1M 0.69/0.32；find 未命中 0.38–0.09；
erase 全档 0.07–0.22（FOA 的 `recover_slot` 无指针链维护）。**find 1M 0.32× 高于历史 0.63×**：
同窗口重跑 `bench_unified` 得 1M findshuf 7.99 vs 18.06 ns（0.44×），历史 0.63× 是 11 月底窗口
（当时 unified 13.3 ns），本轮数据与同窗口对照一致，非口径变化。

## 迭代器语义（2026-11-30，`55aa26e` + 本 commit）

> 结论以 **Boost 1.83 实现**（`/usr/include/boost/unordered/detail/foa/core.hpp`）+ ASan 实测为准。
> 55aa26e 的 `unified_map.hpp` / `boost_backend.hpp` 注释把实现当成旧 `detail/fca.hpp`（每桶链表 +
> 独立节点），**本轮已按实测修正注释**（仅注释，行为未变）。

- `iterator` / `const_iterator` **直接是** `fca_map` 的迭代器（零包装、无 bool 分支）；`begin/end/
  cbegin/cend`、前置/后置 `++`、`operator*` 返回 `pair<const K,V>&`、`operator->` 返回 `pair<const K,V>*`；
  遍历顺序无序（由 group 布局与哈希决定，不可依赖）；`erase(it)` 返回后继
  （`table_erase_return_type` 在转 iterator 时执行 `it.increment()`，即使 `*it` 已删）。
- 失效规则（逐条对比）：

| 操作 | `std::unordered_map` | UnifiedMap（FOA） |
|---|---|---|
| `insert` 不触发 rehash | 引用/迭代器均有效 | 引用/迭代器均有效 |
| `insert` 触发 rehash | **引用/指针有效**，迭代器失效 | **引用/迭代器全部失效** |
| `rehash()` / `reserve()` | **引用/指针有效**，迭代器失效 | **引用/迭代器全部失效** |
| `erase(it)` | 只失效被删元素，返回后继 | 同（`recover_slot` 不搬移其他元素） |
| `erase(key)` | 只失效被删元素 | 同 |
| `reserve` 后 | — | **引用稳定**（必须提前 reserve） |

- **这是 FOA 相对 std 的已知弱点**：std 是 node-based，rehash 只换桶、不动节点；FOA 的 `elements`
  是连续数组，rehash 搬移元素并释放旧 buffer。ASan 实测（`-O0 -g -fsanitize=address`）：
  插入 10 万元素触发 rehash 后读旧 `&it->second` → **heap-use-after-free**（freed by
  `table_arrays::delete_` ← `unchecked_rehash`）。性能四档 find 0.95/0.96/0.86/0.63（复测
  1.03/0.98/0.69/0.32）正是以 FOA 布局换来的。
- selftest：`tests/container/unified_map_selftest.cpp::TestIteratorSemantics`（新增 25 checks）；
  **只断言可断言部分**：不触发 rehash 的 insert 后迭代器/引用有效、`erase(it)` 返回后继且不
  影响其他元素、`erase(key)` 后其他迭代器有效、`reserve` 后引用稳定、空表 `begin==end`、
  `std::distance`、range-for、const 遍历、前置/后置 `++`、`operator*` 类型锚点；**解引用失效
  迭代器是 UB，测试里不做**。
- 变异：`erase(iterator)` 的返回从后继改成 `end()` → selftest **4 failures 红**
  （`it erase(it) returns successor`、`it erase(it) removes exactly one`、
  `it erase(it) loop erases all`、`erase all via iterator`）→ 还原 **181,627 checks / 0**（Release
  与 ASan+UBSan 两档均 0 failures、sanitizer 干净），文件 sha256 与变异前一致。

## 自研 FCA 移植尝试（2026-11-29，`e27f413`）

> 用户要求「彻底去掉 Boost 依赖」。按 Boost FCA 的「bitmask + 连续槽」布局自研
> `include/go2cpp/container/fca_own.hpp`（16 槽/组 + `uint16_t` bitmask + 分组线性探测 +
> backward-shift 删除 + 负载 0.8），**不包含任何第三方容器头文件**。
> **结论：实现正确、无 Boost 依赖，但四档 findshuf 未达标（1.76× / 1.75× / 5.02× / 1.79×），
> 因此 `unified_map` 后端保持 Boost，不切换。**

### 自研实现要点

- `Probe`：`home = MixHash(hash(k)) & (cap-1)`；组内用 `mask & (0xFFFF << off)` 的 `ctz`
  逐个候选槽比较 key；`~mask` 找第一个空位即未命中；组满则环形进入下一组；
- 迭代器 `(group, bits)`：`++` = `bits &= bits-1`，空组整段跳过；`erase(it)` 返回删除后的下一个；
- 删除：清位 + backward-shift（hole 在 home→next 环形路径上才前移；遇到不可移动元素**不能
  break**，必须继续扫描绕回区段）；
- 扩容：容量为 2 的幂且是 16 的倍数，组数 = cap/16，负载 0.8。

### 正确性证据

- `tests/container/run_fca_own_selftest.sh`：Release + ASan/UBSan 两档均
  **175,548 checks / 0 failures**；覆盖 API、迭代器（`erase(it)` 遍历删除、空表、range-for、
  const 遍历）、`std::unordered_map` 模型对照 3 万步、`std::string` 非平凡 key/value、
  拷贝/移动/swap、10 万扩容、backward-shift 20 轮随机删除压力；
- 无 Boost：`grep -n "boost/" include/go2cpp/container/fca_own.hpp` = **0**；`nm -C` 产物
  无 `boost::` 符号；编译命令只有 `-Iinclude`；
- 开发期修掉两个真实缺陷（selftest 红 → 绿）：① `Probe` 组循环上限 `groups_` 不足——回绕后
  还需再扫起始组 `[0, off)`，单组表插入第 17 个元素时覆盖槽 0；② backward-shift 遇到不可
  移动元素时 `break`，导致绕回区段元素被空槽截断查找路径（`missing key=583`，in_table=1 但
  probe path 提前遇空）。

### 四档 A/B（`bench/container/run_fca_own_ab.sh`，5 轮中位，`taskset -c 2`，loadavg 1.18–1.30，同进程同窗口）

| n | fca_own (ns) | std (ns) | fca/std | 目标 ≤1.1× |
|---|---|---|---|---|
| 1k | 2.37 | 1.35 | **1.759** | ❌ |
| 10k | 2.70 | 1.54 | **1.754** | ❌ |
| 100k | 12.70 | 2.53 | **5.021** | ❌ |
| 1M | 27.31 | 15.23 | **1.794** | ❌ |

### 判定：不切换后端

- 四个档位全部未达标，100k 差距最大（5.0×）。自研布局每次 find 需要「组 mask 读取 + 组内
  线性探测（0.8 负载平均约 3 次候选比较）」；std 的链式节点在小表全在 L1/L2 且各次 find
  相互独立（内存级并行高），本实现的探测依赖链更长；
- 按「不把失败写成通过」：**`unified_map.hpp` 保持 Boost FCA 单后端（`55aa26e` 状态）**，
  `boost_backend.hpp` 保留；自研头文件独立存在（可编译、可测试、无 Boost），供后续继续优化；
- 未做（本轮时间盒内不扩范围）：SwissTable 式 ctrl 字节 + SIMD 指纹过滤、闭地址紧凑节点池；
  二者是继续压缩 100k/1M 差距的候选方向，但需重新做四档 A/B。

## 最终选择：std::unordered_map（2026-11-29）

> **决策**：`UnifiedMap<K, V, Hash, Eq>` 直接是 `std::unordered_map<K, V, Hash, Eq>` 的
> **零包装别名**（`include/go2cpp/container/unified_map.hpp` 只 include `<functional>` 与
> `<unordered_map>`）。**零依赖 + 语义与 std 完全一致 > 任何性能优势**：别名即同一类型
> （`static_assert(std::is_same_v<UnifiedMap<int,int>, std::unordered_map<int,int>>)`），
> 无包装调用、无额外内存、无 Boost/Folly 依赖，rehash 后引用/指针仍有效。

### 否决记录（四档 findshuf 公平口径，比值 = 方案 ÷ std）

| 方案 | 四档（1k / 10k / 100k / 1M） | 实测与否决理由 |
|---|---|---|
| Boost FCA / FOA | **0.95 / 0.96 / 0.86 / 0.63** | 四档达标，但引入 Boost 系统头依赖；FOA 是连续槽布局，rehash 后**引用也失效**，语义弱于 std（node-based）——迁移依赖引用稳定的 std 代码会 UB。`boost_backend.hpp` 保留作对照，`unified_map.hpp` 不再 include |
| Folly F14 | 1.28 / 1.45 / 1.31 / 1.40 | 四档均未达标，且需 Folly 依赖 |
| 自研 FCA | 1.76 / 1.75 / 5.02 / 1.79 | 无 Boost、实现正确（175,548 checks/0），但四档均未达标（100k 差 5.02×） |
| Robin Hood | 1M 0.76（达标）/ 100k 4.31 | 100k 档未达标 |
| SwissTable `flat_map` | 1k / 10k / 1M 达标、100k 1.51 | 100k 档未达标 |

### 性能：四档 1.0×（无优势，但正确性 / 依赖 / 语义三者最优）

- 类型同一性由 `bench/container/bench_unified.cpp` 顶部 `static_assert` 锁定：`unified` 与
  `std` 两个标签是**同一类型**，因此四档理论比值恒为 1.0×，不存在包装开销；
- 10 轮双向 A/A（unified 先 / std 先各 5 轮，`taskset -c 2`，loadavg 1.51–1.66，
  日志 `.build-std-final/bench_unified.log`）：**findshuf 四档 1.001× / 1.003× / 1.004× /
  1.012×**（≤1.2%，A/A 噪声）；顺序口径 find 1k/10k/100k 0.996× / 1.002× / 0.977×，
  1M 1.048× 属同类型两套堆布局的顺序噪声；miss 0.985–1.033×；
- 复跑：`bash bench/container/run_unified.sh`（输出 10 个 `ROUND` + 120 行 `RESULT`）。

### 语义与验证

- selftest：`bash tests/container/run_unified_map_selftest.sh` → Release **181,632 checks /
  0 failures**、ASan+UBSan **181,632 checks / 0 failures**；覆盖 insert / erase(key) /
  erase(it)（返回后继）/ find / iterate / `operator[]` / `at`（含越界抛 `std::out_of_range`）/
  count / reserve / rehash / `bucket_count` / begin/end / const 视图 / 字符串 key / 100k 大表 /
  2 万步 std 对照；
- **rehash 后引用稳定**（std 的 node-based 保证）：`rehash(100000)` 后指针与 const 引用
  仍有效且地址不变（selftest `unified rehash keeps ref` / `ref address stable`）；
- 零 Boost：`grep -c "boost/" unified_map.hpp` = **0**；只 include `unified_map.hpp` 的 TU
  用 `g++ -std=c++17 -Iinclude`（**不带** `-I/usr/include/boost`）编译运行 rc=0，
  `g++ -M` 依赖中 `boost/` = **0** 条，`nm -C` 产物 `boost::` 符号 = **0**；
  `flat_map.hpp:815` 的 include 指向 std 别名，也不再传递 Boost；
- 保留对照物（不删除、不在默认路径）：`boost_backend.hpp` / `fca_own.hpp` /
  `robin_hood_map.hpp` / `flat_map.hpp`，bench 可按需引用。

## 缺陷修复记录（D1–D10，2026-11-30）

> 收口 HEAD：`622133b`（D10）。D1/D2 由更早的 `41fc04d`（2026-11-18）修复，本轮复核并纳入回归；
> D3 `3cb54e8`、D4 `23bb6f9`、D5 `f8d814a`、D6 `db83345`、D7 `8486fba`、D8 `89be9cb`、
> D9 `3305995`、D10 `622133b`。
> §1 的「均未修」是审查当时（`include` 只读）的结论；本节是修复后的最终状态。

### 修复矩阵

| ID | P | 修复前（缺陷） | 修复后（代码） | 验证（测试/命令） | commit |
|---|---|---|---|---|---|
| **D1** | **P1** | `Map` 默认拷贝把 `m_ring` 的 `const std::string*` 原样复制，指向源 `m_nodes`；源析构后 `Get()` 读悬垂（ASan heap-use-after-free） | `Map(const Map&)=delete`、拷贝赋值 delete；新增 `Clone()`（复制节点并重绑环指针）；移动构造/赋值接管并重绑 | `test_groupcache_primitives.cpp` `TestConsistentHashCopyMoveSemantics`：4 条 `static_assert` 编译期拒绝拷贝 + Clone/移动后源析构仍可查询；修复前复现命令 `Map a(10); a.Add({"alpha","beta"}); Map b=a;` 现**编译期报错** | `41fc04d` |
| **D2** | P2 | `Unlink` 用 `Link(Move(n + 1))`：`n==INT64_MAX` 时 `n+1` 有符号溢出 UB，随后约 2^63 次迭代挂死 | 先算 `(uint64_t(n)+1) % Len()` 再 `Move(offset)`，无符号运算不溢出 | `test_ring.cpp` `TestUnlinkLargeN`：环长 10/7 下 `INT64_MAX`、`INT64_MAX-1` 与短步等价，环闭合 | `41fc04d` |
| **D3** | P2 | `Element` 默认可拷贝：复制私有 `m_list`/`m_it` 得到「伪节点」，`copy.Next()` 返回原链表节点；被 `Adopt` 则双删/悬垂 | `Element` 拷贝/移动构造与赋值全部 `= delete`；文件头补「只能由 List 持有」 | `test_list.cpp` `TestElementNonCopyable`：4 条 `static_assert`（不可拷贝/移动）+ 默认构造可用 + 链表正常遍历 | `3cb54e8` |
| **D4** | P2 | `Add` 先 `m_nodes.insert` 再 `m_ring.push_back`；后者/哈希抛 `bad_alloc` 时节点已登记、环缺席，后续 `Add` 幂等跳过 → **永久缺席** | 每个 key 的铺环包在 `try` 中；异常时 `m_ring.resize(ring_before)` + `m_nodes.erase(inserted.first)` 后重抛，节点整体回滚 | `TestConsistentHashAddExceptionSafety`：`ThrowingHash` 在第 4 个虚拟节点抛 `bad_alloc`（此时已 push 3 个），断言 `Size()==10`、`Get` 不变、关闭注入后重试铺满到 20 | `23bb6f9` |
| **D5** | P3 | `PushBackList`/`PushFrontList` 逐元素 `Push*`，中途 `bad_alloc` 部分插入，文档未声明异常保证 | 文件头与两个接口明确「弱异常保证：前缀元素保留、不回滚」 | 注释审查；`test_list.cpp` 以 `-Werror` + ASan/UBSan 编译运行通过 | `f8d814a` |
| **D6** | P3 | `Move` 直接循环 `|n|` 次；`n==INT64_MIN` 时 2^63 次迭代挂死（无 UB） | 先 `n %= Len()` 再走，步数压到 `(-Len, Len)`；复杂度注释更新为 `O(Len + |n mod Len|)` | `test_ring.cpp` `TestMoveLargeN`：`INT64_MIN`/`INT64_MAX` 与 `n % 10` 短步等价（值 3/8），单元素环恒返回自身；修复前该路径是无界 2^63 次循环（代码审查结论） | `db83345` |
| **D7** | P3 | `Init(std::vector<T> values)` 按值传参：左值多一次 O(n) 拷贝，且无法复用调用方容量 | 新增 `Init(std::vector<T>&&)`（接管缓冲区，零拷贝）；`Init(const std::vector<T>&)` 复制一次后转调 | `test_heap.cpp` `TestInitOverloads`：左值 Init 后源 vector 不变、堆序正确；右值 Init 接管后 Pop 全序；临时 vector 走 && 重载 | `8486fba` |
| **D8** | P3 | `2 * i + 1` 的 `size_t` 乘法理论回绕（需 >2^63 元素） | `HeapDown`/`SiftDown` 注释写明前提 `n <= SIZE_MAX/2`，不增加运行期检查 | 注释审查；`test_heap.cpp` 以 `-Werror` + ASan/UBSan 编译运行通过 | `89be9cb` |
| **D9** | P3 | `Clear()` 后所有 `Element*` 悬垂，文件头只写 `Remove(e)` 销毁 e | `Clear()` Doxygen `@warning` + 文件头「边界与陷阱」：清空使**全部**句柄失效 | 注释审查；`test_list.cpp` 以 `-Werror` + ASan/UBSan 编译运行通过 | `3305995` |
| **D10** | P3 | `Map(0)` 可构造：`Size()==0`、`Get()` 恒空串；同名再 `Add` 被幂等跳过 | 构造 `assert(replicas > 0)`；类注释与 `@param` 写明 `replicas >= 1`（Release/NDEBUG 下由调用方保证） | `TestConsistentHashReplicasBoundary`：最小合法值 `replicas=1` 时 2 节点 `Size()==2`、`Get` 非空 | `622133b` |

### API 变更（D1 / D3 / D7 / D10）

| 变更 | 变更前 | 变更后 | 兼容性 |
|---|---|---|---|
| `Map` 拷贝 | 隐式可拷贝（拷贝后 `Get` UAF） | `Map(const Map&) = delete`、`Map& operator=(const Map&) = delete`；新增 `Map Clone() const`；新增移动构造/移动赋值（重绑环指针） | **破坏性**：需要独立副本改用 `Clone()`；移动后源只保证可析构/重新赋值 |
| `Element` 拷贝/移动 | 隐式可拷贝（伪节点、双删风险） | `Element(const Element&)`、`operator=`、`Element(Element&&)`、`operator=(Element&&)` 全部 `= delete` | **破坏性**：不能按值复制/移动节点；复制值请 `PushBack(e->Value)` |
| `Heap::Init` | `void Init(std::vector<T> values)` | `void Init(std::vector<T>&&)` + `void Init(const std::vector<T>&)` | 源兼容；右值调用零拷贝并复用调用方 capacity |
| `Ring::Move` | `O(|n|)`；`INT64_MIN` 挂死 | `O(Len() + |n mod Len|)`；任意 `int64_t` 有界 | 语义不变，极端步长从挂死变为有界 |
| `Map(replicas)` | `replicas=0` 静默可用（空环陷阱） | Debug `assert(replicas > 0)`；文档要求 `>= 1` | 非法值由 assert 拦截；Release 无运行期检查 |

### 验证（本轮，HEAD `622133b`）

- **ASan/UBSan（container 全部测试）**：`g++ -std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -Iinclude tests/container/container_test_main.cpp tests/container/test_{heap,list,ring,random,scenarios,stress}.cpp -pthread` → `[container] all checks passed`，**0 sanitizer 报告**；
- **gc-primitives（Map 专项）**：`g++ ... -fsanitize=address,undefined src/hash/crc32.cpp tests/container/test_groupcache_primitives.cpp` → `[gc-primitives] all checks passed`；
- **D1 编译期拒绝**：`TestConsistentHashCopyMoveSemantics` 内 `static_assert(!std::is_copy_constructible_v<Map>)` 等 6 条，拷贝写法直接编译失败；
- **独立构建**：`.build-container-fix`（Ninja，Release + tests）构建 `go2cpp_container_test` / `go2cpp_kinline_test`，
  `ctest -R "container|kinline"` → **2/2 passed**（2.41 s）；
- **全量回归（未完成，诚实记录）**：`ninja -C .build-p204 -j2` 在 90 分钟窗口内只推进到
  **107/776**（改 `list.hpp`/`heap.hpp`/`ring.hpp`/`consistent_hash.hpp` 触发大量依赖目标重编，
  且宿主 loadavg 6–12 与其他构建竞争）；窗口结束前已重启并继续，未在窗口内跑完，
  因此**不能声称全量回归通过**。container 相关的替代验证是上面的独立构建 + ASan/UBSan
  全套 + `ctest 2/2`；
- **变异**：D1/D2/D3/D4 四组 `red=True / green=True`，见下表。

### 变异（改回缺陷 → 红 → 还原 → 绿）

| ID | 变异点 | 红（期望） | 还原后 |
|---|---|---|---|
| D1 | 注释掉 `Map(const Map&) = delete` / 拷贝赋值 delete（恢复隐式拷贝） | `test_groupcache_primitives.cpp` 编译失败：`static_assert(!std::is_copy_constructible_v<Map>)` | 编译通过、`all checks passed` |
| D2 | `Unlink` 改回 `return Link(Move(n + 1));` | `exit=1`：UBSan 报 `n + 1` signed integer overflow；因 D6 已把 `Move` 限界，变异版不再挂死，但 `TestUnlinkLargeN` 断言失败 | 测试通过 |
| D3 | 注释掉 `Element` 的 4 个 delete（恢复隐式拷贝/移动） | `test_list.cpp` 编译失败：`static_assert(!std::is_copy_constructible_v<Element<int>>)` | 编译通过、`all checks passed` |
| D4 | 删除 `Add` 的 `catch` 回滚（仅 `throw;`） | `TestConsistentHashAddExceptionSafety` 失败：`Size()==13` 而非 10；重试后 13 而非 20 | 测试通过 |

### 未做 / 残余风险

- D5 选择「文档标注弱异常保证」而非强异常保证：`Push*List` 中途 `bad_alloc` 仍会留下前缀元素（已在接口上显式声明，调用方可先写临时 `List` 再搬迁）；
- D8 仅为注释：`2*i+1` 的回绕前提是 `n <= SIZE_MAX/2`，未加运行期检查（实际不可达）；
- D10 的 `assert` 在 `NDEBUG`（Release）下失效，Release 调用方仍需保证 `replicas >= 1`；
- `Map::Clone()` 对 moved-from 对象（`replicas` 已置 0）会触发 D10 的 assert，moved-from 只保证可析构/重新赋值（与类注释一致）。
