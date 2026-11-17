# KV 示例

演示 `go2cpp::storage::KV` 的最小用法：

1. `KV::Open(path)` 打开（不存在则创建）目录；
2. `Put` / `Get` / `Delete` 基本读写；
3. `NewIterator()` + `SeekToFirst` / `Valid` / `key` / `value` / `Next` 有序遍历。

## 运行

```bash
BUILD_DIR=.build-p204 examples/kv/build_and_run.sh
```

预期输出：

```
get hello = world
iter hello -> world
iter lang -> cpp
lang exists after delete = 0
```

> 说明：示例用 `/tmp/go2cpp_kv_demo` 作为库目录，运行前会清空；生产代码请使用自己的路径与
> `Options`（参考 `docs/modules/kv.md`）。
