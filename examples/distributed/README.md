# distributed 最小示例：`MetadataStore` KV + Watch

`metadata_store_demo.cpp` 打开内存 `MetadataStore`，演示 `Put`/`Get`（单调 revision）、
`Watch("nodes/")` 异步事件 + `Flush()` 排空、`List` 前缀查询、`Delete` 与删除后
`Get` 返回 non-ok。示例只依赖 `src/distributed/metadata_store.cpp`，不需要协调者
或 relay 进程。

## 编译运行（单文件直编，不加入根 CMake）

```bash
cd /UserData/CodexWorkSpace/Go2cpp   # 仓库根目录
mkdir -p .build-example-distributed
g++ -std=c++17 -O2 -Iinclude examples/distributed/metadata_store_demo.cpp \
  src/distributed/metadata_store.cpp -pthread \
  -o .build-example-distributed/metadata_store_demo
./.build-example-distributed/metadata_store_demo
```

期望输出（rc=0）：

```
put nodes/a rev=1
get nodes/a value=alive revision=1
event rev=2 key=nodes/b value=alive deleted=0
list prefix=nodes/ count=2 revision=2
delete nodes/a rev=3
get after delete ok=0
```
