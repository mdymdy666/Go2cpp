# container 最小示例

验证 `go2cpp::container::UnifiedMap<std::string, int>`：它是 `std::unordered_map`
的**零包装类型别名**（示例里 `static_assert(std::is_same<...>)` 成立），所以插入、
查找、遍历、`erase(key)` 的语义与 std 逐条相同。

示例覆盖：

- `try_emplace` 插入 4 个键；对已存在键再 `try_emplace` 不覆盖（`apple` 仍为 1）；
- `find("banana")` 命中且值为 2，`find("durian")` 返回 `end()`；
- `unordered_map` 的**遍历顺序不稳定**（哈希与桶数决定），示例先收集再排序打印；
- `erase("banana")` 返回删除个数 1，之后 `size = 3` 且再查未命中。

## 命令（仓库根目录）

```bash
mkdir -p .build-example-container && g++ -std=c++17 -O2 -Iinclude \
  examples/container/unified_map_demo.cpp \
  -pthread -o .build-example-container/unified_map_demo
./.build-example-container/unified_map_demo
```

## 期望输出

```
UnifiedMap<std::string,int> is std::unordered_map = true
size = 4
find("banana") = 2
find("durian") = not found
sorted entries = apple=1,banana=2,cherry=3,date=4
erase("banana") removed = 1, size = 3
find("banana") after erase = not found
OK
```

退出码 0；大小、查找结果或排序后的键值对不符会打印 `MISMATCH` 并返回 1。

## 编译依赖（为什么不需要额外 `.cpp`）

`UnifiedMap` 只是 `std::unordered_map` 的 `using` 别名，全部定义在
`include/go2cpp/container/unified_map.hpp` 里（header-only），所以命令中**不带任何
`src/` 源文件**也能编译链接通过。

`src/container/container.cpp` 是 `go2cpp_container` 这个 library target 的锚点 TU：
它只 include 汇总头 `container.hpp`（转发 heap/list/ring + KInline 容器）并加一个
`constexpr` 常量做自包含检查，不导出符号、不产生运行时代码，也没有引用
`unified_map.hpp`。把它加进命令只会多编译一次，对示例没有作用，所以最小命令不含它。

## 变异（红绿自检）

把 `kLookupKey` 从 `"banana"` 改成 `"bananax"`（其余不动），重新执行上面的 `g++`
与运行命令：`find("bananax")` 会打印 `-1`，并在末尾多打印
`MISMATCH: find(kLookupKey) 未命中或值与期望不一致`，退出码 1；改回 `"banana"`
重新编译后恢复 `OK` / 退出码 0。
