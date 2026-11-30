# container 模块工业实现调研（folly / absl / boost）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（`git rev-parse --show-toplevel` 核对，**不是** `E:\CodexWorkspace\Go2Cpp`），分支 `feat/isolated`，基线 `4cdd008`，2026-11-29。
> 方法：读官方仓库公开头文件与设计文档（URL 见各节）+ 本机 `boost/container/flat_map.hpp`（Boost 1.8x，`/usr/include`）实读；**未构建、未跑基准**。目的：为 `flat_map`（开放寻址）、`small_vector`（SSO）、迭代器零开销定实现口径。

## 1. folly `small_vector`

- 文件:符号：`folly/small_vector.h` → `class small_vector<T, MaxInline, Allocator>`、`small_vector_base`、`union { value_type* ptr_; value_type inlineStorage_[MaxInline]; }`。
- URL：<https://github.com/facebook/folly/blob/main/folly/small_vector.h>
- 机制：inline 与 heap 共用一段 `union`；`capacity()` 在 inline 态返回 `MaxInline`，超出后 `reserve` 迁移到堆；`emplace_back` 快路径在 inline 区原地构造；迁移时对元素做 move（`std::is_nothrow_move_constructible` 决定 move/copy）；`reserve` 只增不减、不缩容回 inline。
- **抄**：union 内联区 + 溢出指针；`capacity()` 双态；迁移用 move；`reserve` 只增；迭代器直接用 `T*`。
- **不抄**：`small_vector_allocator` 的 rebind/propagate 全家桶（allocator 泛化对 Go 语义无用）；异常安全全路径（项目容器走 abort/OOM 注入测试，不追求强异常保证）；`MaxInline=0` 退化与 `SBO` 特化。
- 落地：`small_vector<T,N>` 只保 `push_back/pop_back/reserve/shrink_to_fit/data/begin/end`；`N` ≤ 32，溢出走 `std::allocator`；`static_assert(sizeof(small_vector<int,8>) <= 64)`。

## 2. folly F14（`F14FastMap` / `F14ValueMap`）

- 文件:符号：`folly/container/F14Map.h`、`folly/container/detail/F14Table.h` → `F14Table`、`Chunk`（14 slot）、`F14FastMap`。
- URL：<https://github.com/facebook/folly/blob/main/folly/container/detail/F14Table.h>
- 机制：每 chunk **14 个 slot** + 14 个 tag 字节（7 位 hash tag + probe 状态：empty/erased/full）；查找用 SIMD（`_mm_cmpeq_epi8`/NEON）一次比 14 个 tag；cluster 溢出用 `overflow_` 指针数组挂二级 chunk；load factor 上限 **12/14 ≈ 0.857**；迭代器顺序遍历 slot 数组（内存连续）；erase 用 cluster 内后移/末元素回填。
- **抄**：定宽 chunk + tag 向量比较；cluster 溢出链；load ≤ 0.85；slot 连续遍历；迭代器 = `slot*` + `size_t index`。
- **不抄**：F14 的三种 value 存储策略（value/node/vector）与 `Policy` 编译期组合（体积换灵活，我们只要 value 版）；`Mask`/`SparseMask` 的 bitset 分支；mutation 计数（并发读用 seqlock 另行处理）。
- 落地：`flat_map` 用 16-slot group（SSE2 天然 16 字节），H2 = hash 低 7 位，load ≤ 0.8。

## 3. absl `flat_hash_map`

- 文件:符号：`absl/container/flat_hash_map.h` → `absl/container/internal/raw_hash_set.h` → `raw_hash_set`、`Group`、`ctrl_t`、`probe(seq)`。
- URL：<https://github.com/abseil/abseil-cpp/blob/master/absl/container/internal/raw_hash_set.h>
- 机制：control 字节数组每 slot 1 字节（`kEmpty=0x80`、`kDeleted=0xFE`、full 存 H2 = hash 高 7 位），末尾放 **16 字节哨兵组**（全 `kEmpty` 的复制），使 group 加载永不越界；`Group::Match(h2)` 用 SSE2 `cmpeq` 一次筛 16 个；探测序列 `probe(i)=i*(i+1)/2`（三角数）；`capacity` 取 **2^n−1**（实际分配 `capacity+1+16` 个 ctrl）；load factor **7/8**；`find_or_prepare_insert` 一次探测同时完成查/插；迭代器 = `ctrl_*` + `slot_*`。
- **抄**：ctrl 数组 + H2 分组匹配；末尾哨兵组免边界分支；三角数探测；`capacity=2^n−1`；load ≤ 0.875（我们取 0.8 更保守）；迭代器双指针。
- **不抄**：`absl::Hash`/`HashState` 抽象与 heterogeneous lookup（模板噪声大）；`node_hash_map` 节点策略；`PolicyTraits`/`container_internal` 的 traits 层；异常安全全路径。
- 落地：`flat_map<K,V,Hash>` 的 `ctrl_` 为 `std::unique_ptr<int8_t[]>`，size 为 `cap+1+16`；find 用 `Group::Load` 读 16 字节。

## 4. boost `container::flat_map`

- 文件:符号：`boost/container/flat_map.hpp` → `flat_map`、`flat_tree`（`boost/container/detail/flat_tree.hpp`）、`flat_multimap`。
- URL：<https://github.com/boostorg/container/blob/develop/include/boost/container/flat_map.hpp>
- 机制（本机实读）：底层是**有序 `vector`**，`insert` 先 `lower_bound` 再 `emplace`（O(n) 搬移），`find` 二分 O(log n)；迭代器就是 vector 迭代器（随机访问、连续）；`flat_map` 键唯一、`flat_multimap` 允许重复；`reserve` + 有序追加是构建期最优路径。
- **抄**：连续内存带来的遍历局部性（flat_map 的迭代/批量扫描应保留这一优势）；`lower_bound` + 尾部批量构建；迭代器零成本（`T*`）。
- **不抄**：写路径 O(n) 搬移（写多场景直接输给开放寻址）；`flat_tree` 的 `force_use_of_std_sort`/`allocator_traits` 策略开关；`flat_set` 的重复键语义分支。
- 落地：作为 ⑮ 的第 2 库对照（同接口、不同实现），只读/构建后查询场景保留「排序 vector」变体作为后续可选扩展。

## 5. 横向结论（决定 container 本轮架构）

1. **flat_map 选开放寻址而非排序 vector**：写路径 O(1) 摊还，读路径与 boost 同阶；folly F14 与 absl 均证明 16 字节 group 匹配是 ns 级关键。
2. **small_vector 的 SSO 必须用 union + 双态 capacity**，迁移只 move 不 copy；`N` 小（≤32）才能保证 `sizeof` 可控。
3. **迭代器零开销 = 裸指针/双指针**：绝不引入 `shared_ptr`、虚函数、`std::function`；`static_assert(std::is_trivially_copyable_v<iterator>)`。
4. **不引入第三方依赖**：项目容器零外部依赖；对照组只在 bench 侧编译（本机有 Boost，无 absl/folly，故 ⑮ 用 boost 两实现 + std 兜底）。
