# examples/app

`app` 模块（应用层流表框架）的第一个示例：只依赖 `go2cpp::app::KvTable`，验证
有序 KV 表的**文本解析、覆盖语义、二进制往返**，不启动连接、不建帧、不碰网络。

> 与 `examples/kv/` 区分：那个示例演示 `go2cpp::storage::KV`（磁盘上的有序 KV
> 存储）；本示例演示 `go2cpp::app::KvTable`（内存里的有序元数据表，用于
> HEADERS / 资源元数据 / KV 流）。两者同名但模块与用途不同。

## 验证什么

1. **文本解析** `k1=v1;k2=v2;k3=`：3 行、顺序 `k1,k2,k3`、`k3` 存在且值为空串、
   不存在的键 `Find` 返回 `nullptr`；
2. **覆盖语义**：对已有键 `k2` 再 `Set` 返回 `false`（覆盖而非新增），行数仍为 3，
   `k2` 的位置仍在下标 1，其余键顺序不变；新增键 `k4` 返回 `true` 并追加到表尾；
3. **二进制编码 → 解码往返**：`ToBinary()` 的 31 字节经 `ParseBinary()` 还原后，
   键、值、顺序、空值、覆盖值全部一致（`decoded == table` 且 `ToText()` 相等）；
4. **失败路径**：空键文本 `=v` 解析返回 `false`，并写入可读 `error`（`empty key`）。

任一条断言失败都会打印 `MISMATCH: <原因>`，`main` 返回 1；全部通过才打印
`RESULT: PASS` 并返回 0。当前共 21 条断言。

## 依赖：app **不是** header-only，但本示例只需 2 个 `src/app/*.cpp`

`cmake/Go2CppApp.cmake:32-41` 的 `GO2CPP_APP_CORE_SOURCES` 列出 9 个核心源文件：

| 源文件 | 本示例是否链接 | 原因 |
| --- | --- | --- |
| `src/app/kv.cpp` | **是（必需）** | `KvTable` 全部成员函数实现 |
| `src/app/frame.cpp` | **是（必需）** | `kv.cpp` 的二进制编码调用 `PutVarint/GetVarint/PutString/GetString`，其定义在此 |
| `src/app/stream_table.cpp` | 否 | 流表，本示例未引用 |
| `src/app/transport.cpp` | 否 | 传输，本示例未引用 |
| `src/app/resource.cpp` | 否 | 资源分块，本示例未引用 |
| `src/app/kv_stream.cpp` | 否 | KV 流，本示例未引用 |
| `src/app/connection.cpp` | 否 | 连接/帧调度，本示例未引用 |
| `src/app/gateway.cpp` | 否 | 网关，本示例未引用 |
| `src/app/realtime_room.cpp` | 否 | 实时房间，本示例未引用 |

CMake 还会按目标存在性追加 `bento_bridge.cpp` / `bento_link_transport.cpp`
（`go2cpp_bento`）与 `http_tunnel.cpp`（`go2cpp_bento_http` + `go2cpp_network`），
并链接 `go2cpp_log` / `go2cpp_hash` / `go2cpp_network`；这些都不是 `KvTable` 的
依赖，单文件直编不需要。`frame.cpp` 只额外用到
`include/go2cpp/network/endian.hpp` 的 inline 原语，因此 `-Iinclude` 即可。

> 为什么示例选 `KvTable` 而不是 `Gateway`：`Gateway` 需要连接、流表、帧调度和
> 网络 socket，最小可跑形态要起服务端 + 客户端，示例会变成集成测试；
> `KvTable` 是 app 模块所有上层能力（HEADERS、资源元数据、KV 流）的公共数据
> 结构，纯内存、零依赖，能把「文本/二进制双编码 + 覆盖语义」讲清楚。

## 编译并运行（仓库根目录，无需 CMake）

```bash
mkdir -p .build-example-app && g++ -std=c++17 -O2 -Wall -Wextra -Werror -Iinclude examples/app/kv_demo.cpp src/app/kv.cpp src/app/frame.cpp -pthread -o .build-example-app/kv_demo
./.build-example-app/kv_demo
```

期望输出（逐字，退出码 0）：

```text
text: rows=3 order=[k1=v1,k2=v2,k3=] k3_len=0
overwrite: rows=4 order=[k1=v1,k2=v2-updated,k3=,k4=v4] inserted_existing=0 k2=v2-updated
binary: bytes=31 roundtrip=ok rows=4 text=[k1=v1;k2=v2-updated;k3=;k4=v4]
bad-input: parsed=0 error="empty key"
RESULT: PASS checks=21 failures=0
```

`31 = 1 字节条目数 varint + 4 条 (key_len + key + value_len + value)`：
`6 + 14 + 4 + 6 + 1`。空值 `k3` 仍占 1 字节 key 长度 + 2 字节 key，value 长度为 0。

## 变异：把「覆盖不改变位置」改成「位置变化」（红/绿）

```bash
sed -i 's/ok = Check(table.entries()\[1\].first == "k2", "覆盖/ok = Check(table.entries()[0].first == "k2", "覆盖/' examples/app/kv_demo.cpp
```

> 必须带上 `"覆盖` 这个上下文：只替换 `table.entries()[1].first == "k2"` 会同时命中
> 上面「文本解析保持顺序」的断言，产生两条 `MISMATCH`。下面只改覆盖断言行。

重新编译运行，覆盖位置断言失败，输出包含：

```text
MISMATCH: 覆盖不应改变 k2 的位置（仍在下标 1）
RESULT: FAIL checks=21 failures=1
```

退出码 1（用 `./.build-example-app/kv_demo; echo $?` 复核）。其余输出不变，
`binary` 行仍为 `roundtrip=ok`，因为变异只改断言、不改实现。

还原源码后**重新编译**，输出恢复为上面的期望输出、退出码 0：

```bash
git checkout -- examples/app/kv_demo.cpp
# 再执行「编译并运行」小节的 g++ 命令
```
