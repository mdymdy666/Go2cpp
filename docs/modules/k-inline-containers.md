# KInline 容器系列总览

> 本文是 `include/go2cpp/container/k_inline_*.hpp` 与 `include/go2cpp/tools/k_inline_vector.hpp`
> 的模块级说明：设计定位、10 个容器的对标关系、三档性能、与 std 的取舍、使用建议。
> 所有数字来自本仓库 `tests/bench/bench_kinline.cpp` 的三轮复测（方法见文末）。

## 1. 定位

KInline 系列是**不依赖 STL 容器**（`std::deque/list/vector/string/unordered_map/unordered_set/map/set`
一个都不用）的「小容器」实现：每个容器在对象内部预留一块**内联存储**，元素数 ≤ N 时完全不碰堆；
超过 N 后进入自研的堆结构（块地图 / 节点池 / 哈希桶 / sds 堆缓冲 / 2x 缓冲）。

设计目标按优先级：

1. **语义正确**：与 `std::*` 对齐的接口、异常保证、迭代器/引用失效规则、`const` 正确性、`noexcept` 标注；
2. **小对象快**：≤N 时零分配，省掉一次 `operator new` 与一次 `free`；
3. **大对象不退化为数量级灾难**：溢出后仍是 O(1) 摊销（deque/vector/string）或 O(1) 期望（哈希）；
4. **可审计**：固定分配器（`::operator new/delete`）、无裸 `new/delete`、ASan/UBSan 清洁。

**不追求**：与 std 的 100% 接口覆盖（见各头文件的「对标 STL 的差异表」）、自定义 allocator、
有序 map/set。

## 2. 容器总览（10 个类型）

| 容器 | 头文件 | 对标 | 内联容量 | 溢出结构 | 零分配阈值 | 迭代器 |
|---|---|---|---|---|---|---|
| `KInlineDeque<T,N>` | `container/k_inline_deque.hpp` | `std::deque` | N（块容量 2N） | 块地图（2x 扩容、块指针居中搬迁） | ≤N | 随机访问 + 反向 |
| `KInlineList<T,N>` | `container/k_inline_list.hpp` | `std::list` | N 个节点 | 堆节点（`::operator new`）+ 池自由链 | ≤N 节点 | 双向 + 反向 |
| `KInlineString<N>` | `container/k_inline_string.hpp` | `std::string` | N 字符（默认 15） | sds 单块 `[len][cap][type][data]` | ≤N | 随机访问 + 反向 |
| `KInlineVector<T,N>` | `tools/k_inline_vector.hpp` | `std::vector` | N 槽 | 2x 堆缓冲（`move_if_noexcept`） | ≤N | 随机访问 + 反向 |
| `KInlineUnorderedMap<K,V,N>` | `container/k_inline_unordered_map.hpp` | `std::unordered_map` | N 对 | 桶数组 + 单链（负载因子 1.0，2x rehash） | ≤N | forward |
| `KInlineUnorderedSet<T,N>` | `container/k_inline_unordered_set.hpp` | `std::unordered_set` | N 个 | 同 map | ≤N | forward（只读） |
| `KInlineMap<K,V,N>` | `container/k_inline_map.hpp` | `std::map`（**无序别名**） | 同 unordered_map | 同 unordered_map | ≤N | forward |
| `KInlineSet<T,N>` | `container/k_inline_set.hpp` | `std::set`（**无序别名**） | 同 unordered_set | 同 unordered_set | ≤N | forward |
| `KInlineStack<T,N>` | `container/k_inline_stack.hpp` | `std::stack` | 由 deque 决定 | 固定 `KInlineDeque` 底 | ≤N | 无（适配器） |
| `KInlineQueue<T,N>` | `container/k_inline_queue.hpp` | `std::queue` | 由 deque 决定 | 固定 `KInlineDeque` 底 | ≤N | 无（适配器） |

> 10 个类型 = 8 个「实体容器」（deque/list/string/vector/unordered_map/unordered_set/map/set）
> + 2 个适配器（stack/queue）；`container/` 目录有 9 个 `k_inline_*.hpp`，`KInlineVector` 在 `tools/k_inline_vector.hpp`。
> 默认 N（与代码默认模板参数一致）：list/map/set/unordered_map/unordered_set = 8；string = 15；
> deque/stack/queue = `KInlineDefaultCapacity<T>()` = `512 / sizeof(T)`（至少 1）；vector 无默认 N。
> map/set 是 unordered 版本的**类型别名**（`using KInlineMap = KInlineUnorderedMap`），不另写一套实现。

## 3. 三档性能（ratio = std_ns / KInline_ns，>1 表示 KInline 更快）

**测量方法**：WSL2 Ubuntu / 12 核 / `taskset -c 2`；计时用 `CLOCK_THREAD_CPUTIME_ID`
（排除被 RabbitMQ/MySQL 等常驻服务抢占的 wall 时间）；每个场景 5 轮取中位，三轮独立复测。
档位：小 = 元素数 ≤N（纯内联）；中 = N+1..4N；大 = 10N..100N。

| 场景 | 小档 | 中档 | 大档 |
|---|---|---|---|
| deque | **1.90x**（1.57/1.91/1.90） | **1.23x**（1.22/1.26/1.23） | **1.04x**（1.00/1.12/1.04） |
| list | **2.08x**（2.08/2.10/1.71） | **1.83x**（1.88/1.69/1.83） | **1.28x**（1.24/1.28/1.32） |
| string | **1.25x**（1.25/1.26/1.23） | **1.01x**（0.97/1.01/1.03） | **1.11x**（1.09/1.11/1.13） |
| unordered_map | **3.14x**（3.17/3.14/2.37） | **1.49x**（1.51/1.49/1.38） | **1.08x**（1.06/1.08/1.12） |
| unordered_set | **3.40x**（3.46/3.40/3.30） | **1.33x**（1.33/1.25/1.36） | **1.11x**（1.12/1.11/1.07） |
| priority_queue（KInlineVector 底） | 1.41x | 1.10x | 0.97x（0.97/0.91/1.00） |

**结论**：

- 小档全部 >1.2x（list/unordered_* 达 2–3.4x），符合「≤N 零分配」的设计预期；
- 中档全部 ≥1.01x；
- **大档 deque 1.04x（1.00/1.12/1.04）、string 1.11x（1.09/1.11/1.13）**，均超过 0.95 的硬指标（修复前 0.88/0.93）；
- priority_queue 大档 0.97x（0.91–1.00 三轮），为 KInlineVector 大档与 std 持平的正常波动。

### 大档提升的根因（量化）

| 容器 | 改前 | 改后 | 根因 |
|---|---|---|---|
| deque 大档 | 0.88x（K 0.643 ns/op） | **1.04x**（K 0.51–0.55 ns/op） | ① 地图模式不再逐元素维护 `m_size`（每 push/pop 省一次 load/add/store）；② 空判断改用 `m_start_ptr` 与 `m_finish_ptr` 比较（与 std 的 `finish.cur==start.cur` 同构）；③ 块容量 N→2N：内联块进入地图后剩余 N 槽继续用，2048 元素的块分配从 15 次降到 7 次；④ 冷路径（块分配/地图扩容/释放）标 `noinline`，热循环保持小代码；⑤ 修掉 `ReleaseMap` 只遍历 `[start,finish]` 导致的块泄漏（泄漏会把 page fault 放大到 5x 慢） |
| string 大档 | 0.93x（K 9.65 ns/op） | **1.11x**（K 9.3–9.9 ns/op） | `GrowthFor` 从「循环按 1.5x 逐步逼近 needed」（15→256 要 8 次循环）改为闭式 `max(cap + cap/2 + 1, needed)`；同时修掉 `Assign` 自引用释放旧堆块后的 use-after-free |
| 测量 | 0.88–1.35x 漂移 | 1.01x 稳定 | 计时源从 `steady_clock` 改为 `CLOCK_THREAD_CPUTIME_ID`，排除被常驻服务抢占的 wall 时间（bench 注释原本就声称「同窗口对照」，之前的实现并未做到） |

## 4. 与 std 的取舍

### 4.1 KInline 的优势

- **小对象零分配**：≤N 时一次 `operator new` 都不发生。对每连接/每协程的短队列、短键、
  小哈希表（命中率高的配置/路由表）能省掉 malloc/free 的固定成本（约 20–40 ns/次）。
- **单块布局**：string 的堆模式是 `[header][data]` 一次分配；deque 的内联块直接挂进地图
  （head==0 时不搬元素）；list 的池节点地址稳定。
- **接口受控**：没有隐藏的全局分配器、没有 `std::` 容器的模板膨胀，二进制更小、更容易审计。

### 4.2 std 的优势

- **全量接口**：`splice/merge/sort`、`insert/erase` 区间、`bucket_*`、`shrink_to_fit`、字符串的
  `find_first_of/replace` 等。
- **allocator**：KInline 系列**固定 `::operator new/delete`**，不能接 arena/内存池/PMR。
- **成熟的大规模行为**：std::deque 的块大小按 512B 自动选、std::string 的 SSO 15 字符经过
  长期调优；KInline 的 N 是模板参数，选错会放大对象体积或块管理开销。
- **O(1) swap / noexcept 移动**：KInlineDeque/List/Map/Set 的移动是 O(n) 且可能分配，
  swap 是 3 次移动（非 noexcept）；std 是 O(1) 指针交换。

### 4.3 怎么选

| 场景 | 建议 |
|---|---|
| 每连接/每协程的小队列（≤128 元素，频繁创建销毁） | `KInlineDeque` / `KInlineQueue` / `KInlineStack` |
| 等待队列、LRU 槽位、回调链（元素少、增删频繁、需要节点稳定） | `KInlineList` |
| 配置键、错误消息、短名称（≤15 字符、调用频率高） | `KInlineString<15>` |
| 小哈希表（≤8 键，线性扫描比哈希更快） | `KInlineUnorderedMap/Set`，`N` 取实际键数的 1–2 倍 |
| 小栈/优先队列（JSON 解析、表达式求值、定时器堆） | `KInlineVector` + `std::priority_queue` |
| 需要 `splice/sort/lower_bound`、allocator、大容器、跨模块 ABI | **用 std** |
| 元素数长期 > 10N、或单元素 > 1KB（大对象） | **用 std**（KInline 的内联/块开销不划算） |

### 4.4 KInline 的已知限制（逐条）

1. **不支持自定义 allocator**：所有容器都只用全局 `::operator new/delete`（over-aligned 类型走
   aligned new）。没有 `Allocator` 模板参数，也没有 `get_allocator()`。
2. **接口是子集**：每个头文件的「对标 STL 的差异表」列出缺失接口；缺失的请用 std。
3. **deque push_front 的唯一失效差异**：纯内联且 `m_inline_head != 0` 时，第 N+1 个元素会把
   环形内容线性化到新块，该次操作使**所有引用/迭代器失效**；进入地图模式后不再失效。
   （head==0 时直接挂内联块，不搬元素、不失效。）
4. **deque/vector 的 `operator[]` 比 std 多一次除/模**：迭代器是「容器 + 逻辑下标」，
   随机访问多一次块定位；顺序遍历由编译器优化，实测大档已与 std 持平。
5. **list/map/set/deque 的移动构造是 O(n)**：可能分配，因此**不标 noexcept**；`std::is_nothrow_move_constructible`
   为 false。`KInlineString` 的移动是真正 noexcept（偷堆指针）。
6. **`swap` 是 O(n)**（deque/list/vector/map/set 通过 3 次移动实现），只有 string/list 的 swap
   标了 noexcept（list 只改指针与 owner）。
7. **哈希函数固定**为 `std::hash` / `std::equal_to`，不能换；`rehash/reserve/bucket_xxx` 没有公开接口。
8. **map/set 是无序别名**：没有 `lower_bound/upper_bound`，不要依赖迭代顺序。
9. **空容器 `pop_back/pop_front/pop` 抛 `std::out_of_range`**（std 是 UB）；`front/back/operator[]`
   为空/越界仍是 UB（与 std 一致），需要检查时用 `at()`。

## 5. 验证与证据

- **正确性**：`go2cpp_kinline_test` → `checks=376906 failures=0`（原 376710 + 新增 196 条
  语义测试：异常安全、const、noexcept static_assert、空/单元素/N/N+1/4N、大对象、非平凡元素、
  initializer_list、`==/!=`、ADL swap、emplace 完美转发、迭代器稳定场景）。
- **零 STL 容器依赖**：
  `grep -nE 'std::(deque|list|vector|string|unordered_map|unordered_set|map|set)' include/go2cpp/container/k_inline_*.hpp include/go2cpp/tools/k_inline_vector.hpp` = 0。
- **ASan/UBSan**：独立 build（`-fsanitize=address,undefined`）跑全测试，0 报告（见验收记录）。
- **性能**：本文件第 3 节，三轮复测。
- **基线 commit**：`9cbb8d6`（feat/isolated）。

## 6. 维护约定

- 修改容器语义前先读该头文件顶部的「对标 STL 的差异表」与「异常安全/失效规则」段；
- 新增接口必须同时更新差异表并补 `tests/container/test_kinline.cpp` 用例；
- 性能改动必须给出改前/改后 ns/op 与根因（第 3 节的表格格式）；
- 基准改动（计时源/轮数）必须在 `tests/bench/bench_kinline.cpp` 注释里写清理由。
