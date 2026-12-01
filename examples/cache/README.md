# cache 最小示例

验证 `go2cpp::cache::LruCache<std::string, int>`（容量 2）的基本语义：
`Put("a",1)`、`Put("b",2)` 填满；`Get("a")` 命中并把 `a` 提到 MRU；再
`Put("c",3)` 超出容量，淘汰最久未使用的 `b`；随后 `Get("b")` 未命中，
`Get("a")` / `Get("c")` 仍命中。最后打印 `CacheStats` 的 `hits` / `misses` /
`evictions` 三个累计计数。

淘汰只表示该条目**不再驻留缓存**（后续读取需要回源），不是数据丢失。

示例覆盖：

- `Get` 命中会刷新 LRU 次序：`a` 从 LRU 变成 MRU，所以 `Put("c")` 淘汰的是 `b`；
- 淘汰后缓存保持 `size = 2`，`Get("b")` 返回 false 并计入 `misses`；
- `CacheStats` 是自构造以来的累计值：`hits = 3`、`misses = 1`、`evictions = 1`；
- 任一断言不符就打印 `MISMATCH: ...` 并返回 1。

## 命令（仓库根目录）

```bash
mkdir -p .build-example-cache && g++ -std=c++17 -O2 -Iinclude \
  examples/cache/lru_demo.cpp -pthread -o .build-example-cache/lru_demo
./.build-example-cache/lru_demo
```

## 期望输出

```
Get("a") = hit, value = 1
Get("b") after Put("c") = miss
Get("a") = hit, value = 1
Get("c") = hit, value = 3
stats: hits = 3, misses = 1, evictions = 1
size = 2, capacity = 2
OK
```

退出码 0；命中/淘汰结果或统计计数不符会打印 `MISMATCH` 并返回 1。

## 编译依赖（为什么不需要 `src/*.cpp`）

cache 模块是 **header-only**：

- `cmake/Go2CppCache.cmake` 把 `go2cpp_cache` 定义为 `INTERFACE` target，
  只传 include 路径与 C++17 要求，不编译任何源文件；
- 源码树里**不存在** `src/cache/`，实现全部在 `include/go2cpp/cache/*.hpp`
  与 `include/go2cpp/cache/detail/*.hpp`。

因此上面的命令只带 `-Iinclude` 和示例源码，**不需要链接任何 cache 源文件**。
`-pthread` 与其他单文件直编示例保持一致；本示例只用单线程的裸 `LruCache`，
线程安全的 `ThreadSafeCache` 需要另加锁类型，示例未使用。

## 变异（红绿自检）

把 `examples/cache/lru_demo.cpp` 顶部的 `kCapacity` 从 `2` 改成 `3`（其余不动），
重新执行上面的 `g++` 与运行命令：容量 3 时 `Put("c",3)` 不会淘汰 `b`，
`Get("b")` 变成 `hit`，完整输出与退出码如下：

```
Get("a") = hit, value = 1
Get("b") after Put("c") = hit
Get("a") = hit, value = 1
Get("c") = hit, value = 3
stats: hits = 4, misses = 0, evictions = 0
size = 3, capacity = 3
MISMATCH: Get("b") 应在 Put("c") 后被淘汰（未命中）
MISMATCH: stats.hits 与期望不一致
MISMATCH: stats.misses 与期望不一致
MISMATCH: stats.evictions 与期望不一致
MISMATCH: 淘汰后 size 应等于容量
```

退出码 1；把 `kCapacity` 改回 `2` 重新编译后恢复 `OK` / 退出码 0。

## 为什么选 LRU

`cache` 的七种策略（LRU / LRU-K / 2Q / TinyLFU / GDSF / ARC / CLOCK）中，
LRU 是唯一能用 3 个键把「命中刷新次序 → 超容淘汰最久未使用项 → 统计计数」
在一屏内讲完的策略：`Get("a")` 提升 `a` 的次序，才能让「淘汰 b 而不是 a」
成为可观察的断言。其余策略需要额外参数（K、准入窗口、权重 cost/freq、
ghost 队列）才能体现差异，最小示例会把「演示接口」变成「解释调参」。
