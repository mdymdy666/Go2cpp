# container 模块

> 位置：`include/go2cpp/container/`、`include/go2cpp/tools/k_inline_vector.hpp`、`src/container/`
> 目标：`go2cpp_container`（header-only 模板 + 一个头文件自包含检查 TU）；`GO2CPP_MODULE_CONTAINER=OFF` 可整体裁剪。
> 关联文档：[`k-inline-containers.md`](k-inline-containers.md)（KInline 系列的设计、三档性能、逐条限制）。

## 1 定位

`container` 模块提供两类容器：

1. **Go 标准库 `container/*` 适配**：`heap`、`list`、`ring`，语义逐条对齐 Go（`Ring.Link/Unlink`
   的指针级返回值、`List.Remove` 后 `Element*` 的失效规则等）。
2. **KInline 系列**：不依赖任何 STL 容器的「小容器」实现，元素数 ≤ N 时零堆分配，
   超过 N 后进入自研堆结构。共 8 个实体容器 + `KInlineStack/KInlineQueue` 两个适配器（10 个类型）。

模块内所有实现都是 header-only 模板；`src/container/container.cpp` 只做头文件自包含检查。

## 2 入口

| 入口 | 内容 | 使用建议 |
|---|---|---|
| `container.hpp` | 汇总入口：`heap.hpp`、`list.hpp`、`ring.hpp` + 9 个 KInline 头 | 一次需要多个容器时用 |
| `container/heap.hpp` | Go `container/heap` | 单独 include 可缩短编译 |
| `container/list.hpp` | Go `container/list` | 同上 |
| `container/ring.hpp` | Go `container/ring` | 同上 |
| `container/k_inline_*.hpp` | 9 个 KInline 容器头 | 同上 |
| `tools/k_inline_vector.hpp` | `KInlineVector`（位于 tools 模块目录） | 同上 |

## 3 API 概览

### Go 风格三件

- `heap`：`Init/Push/Pop/Remove/Fix`，要求底层容器实现 `Len/Less/Swap/Push/Pop`。
- `list`：`PushFront/PushBack/InsertBefore/InsertAfter/Remove/MoveToFront/MoveToBack/MoveBefore/MoveAfter`，
  节点为 `Element*`（`Next/Prev/Value`）。
- `ring`：`Next/Prev/Move/Link/Unlink/Do/Len`；`Link` 返回链接前的 `r.Next()`，`Unlink` 返回被摘下的子环。

### KInline 容器（8 实体 + 2 适配器；Stack/Queue 合并一行）

| 容器 | 对标 | 溢出结构 |
|---|---|---|
| `KInlineDeque<T,N>` | `std::deque` | 块地图（2x 扩容） |
| `KInlineList<T,N>` | `std::list` | 堆节点 + 池自由链 |
| `KInlineString<N>`（默认 N=15） | `std::string` | sds 单块 |
| `KInlineVector<T,N>` | `std::vector` | 2x 堆缓冲 |
| `KInlineUnorderedMap<K,V,N>` | `std::unordered_map` | 桶数组 + 单链 |
| `KInlineUnorderedSet<T,N>` | `std::unordered_set` | 桶数组 + 单链 |
| `KInlineMap<K,V,N>` | `std::map`（无序别名） | 同 unordered_map |
| `KInlineSet<T,N>` | `std::set`（无序别名） | 同 unordered_set |
| `KInlineStack/KInlineQueue<T,N>` | `std::stack/queue` | 固定 `KInlineDeque` 底 |

完整语义、三档性能与逐条限制见 [`k-inline-containers.md`](k-inline-containers.md)。

## 4 使用示例

```cpp
#include "go2cpp/container/container.hpp"

using go2cpp::container::KInlineUnorderedMap;

KInlineUnorderedMap<int, int, 8> cache;   // ≤8 个键时零分配
cache.emplace(1, 100);
if (auto it = cache.find(1); it != cache.end()) {
    it->second += 1;
}
cache.erase(cache.begin(), cache.end());  // 区间删除：先内联段、后哈希段
```

```cpp
#include "go2cpp/container/heap.hpp"

struct MinHeap {
    std::vector<int> data;
    std::size_t Len() const { return data.size(); }
    bool Less(std::size_t i, std::size_t j) const { return data[i] < data[j]; }
    void Swap(std::size_t i, std::size_t j) { std::swap(data[i], data[j]); }
    void Push(int v) { data.push_back(v); }
    int Pop() { int v = data.back(); data.pop_back(); return v; }
};

MinHeap h;
h.data = {3, 1, 2};
go2cpp::container::Init(h);
go2cpp::container::Push(h, 0);
while (h.Len() != 0) { (void)go2cpp::container::Pop(h); }
```

## 5 与其他模块的关系

- **无外部链接依赖**：只使用 `<cstddef>`、`<cstring>`、`<functional>`、`<new>` 等基础头，
  不引入 STL 容器；分配统一走 `::operator new/delete`（over-aligned 类型走 aligned new）。
- `tools/k_inline_vector.hpp` 虽然位于 `tools` 目录，但属于 KInline 家族；`KInlineVector`
  可直接作为 `std::priority_queue` 的底层容器。
- `KInlineMap/KInlineSet` 是 `KInlineUnorderedMap/Set` 的类型别名，不存在第二套实现。
- 无 allocator 参数，不能接 arena/内存池/PMR。

## 6 已知限制

1. **无自定义 allocator、无 `get_allocator()`**，所有容器固定全局 `::operator new/delete`。
2. **`KInlineMap/KInlineSet` 无序**：没有 `lower_bound/upper_bound`，不要依赖迭代顺序。
3. **接口是子集**：无 `rehash/reserve/bucket_*`、无 `insert/erase` 的 hint 版本；
   `KInlineVector` 无 `insert/erase`（设计子集）。
4. **`KInlineUnorderedMap` 的 `V` 必须可拷贝构造**：迁移路径按拷贝实现（强异常保证），
   move-only 值类型（`std::unique_ptr` 等）由 `static_assert` 在类定义处直接拒绝。
5. **大 N 的迁移临时数组走堆分配**（`::operator new` 裸内存块），不会因 `N` 取大值爆栈。
6. **迭代器失效**：迁移/rehash 使既有迭代器/引用失效；`swap` 为 O(n)，移动构造可能分配且不标 `noexcept`。

## 7 测试与验证

- `go2cpp_kinline_test`：**376,940 checks / 0 failures**；ASan+UBSan 独立构建下 **0 报告**
  （含新增的 `erase(first,last)` 空/全/中间/跨桶/跨内联-堆边界用例）。
- `go2cpp_container_test`：Go 风格 `heap/list/ring` 的语义与场景测试。
- 零 STL 容器依赖可用
  `grep -nE 'std::(deque|list|vector|string|unordered_map|unordered_set|map|set)' include/go2cpp/container/k_inline_*.hpp`
  复核（测试文件除外）。
