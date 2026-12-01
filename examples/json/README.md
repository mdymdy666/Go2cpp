# json 最小示例（SAX + NDJSON 流式统计）

验证 `go2cpp::json::ParseNdjson` + `SaxHandler`：按 NDJSON（每行一个 JSON 值）
流式解析，**不建 DOM、不保存字符串**，只累计

- `records`：记录数（深度从 0 → 1 时进入一条新记录）；
- `keys`：对象字段名个数；
- `values`：标量值个数（字符串/整数/浮点/布尔/null）；
- `max_depth`：最大嵌套深度（数组与对象都计入）。

示例覆盖：标量字段、字符串数组、空数组、嵌套对象四种形态，且全部输入固定、
可逐字节复现。

## 命令（仓库根目录）

```bash
mkdir -p .build-example-json && g++ -std=c++17 -O2 -Iinclude \
  examples/json/sax_stream_demo.cpp \
  -o .build-example-json/sax_stream_demo
```

## 固定输入

3 行 NDJSON（内联，无需外部大文件）：

```ndjson
{"id":1,"tags":["a","b"]}
{"id":2,"tags":[]}
{"id":3,"nested":{"x":1}}
```

生成固定输入文件并运行（便于 `diff` 对拍）：

```bash
printf '%s\n' \
  '{"id":1,"tags":["a","b"]}' \
  '{"id":2,"tags":[]}' \
  '{"id":3,"nested":{"x":1}}' \
  > .build-example-json/input.ndjson
./.build-example-json/sax_stream_demo < .build-example-json/input.ndjson
```

示例也支持把路径作为第一个参数（`./.build-example-json/sax_stream_demo .build-example-json/input.ndjson`），输出与 stdin 相同。

## 期望输出

```
records=3 keys=7 values=6 max_depth=2
```

退出码 0（`rc=0`）。逐字段来源：

| 字段 | 值 | 来自 |
| --- | --- | --- |
| `records` | 3 | 3 行，每行一个顶层对象 |
| `keys` | 7 | 行1 `id,tags`=2；行2 `id,tags`=2；行3 `id,nested,x`=3 |
| `values` | 6 | 行1 `1,"a","b"`=3；行2 `2`=1；行3 `3,1`=2 |
| `max_depth` | 2 | 行1 `tags` 数组嵌套 2；行3 `nested` 对象嵌套 2 |

## 编译依赖（为什么不需要额外 `.cpp`）

`include/go2cpp/json/sax.hpp` 是 header-only，只 include 标准库
（`<charconv>/<cmath>/<cstddef>/<cstdint>/<cstdlib>/<cstring>/<istream>/<string>/<string_view>`），
所以命令里**不带任何 `src/` 源文件**、也不链接 `go2cpp_json`。

`ParseNdjson` 逐行读取：空行跳过、CRLF 兼容，单行上限 `kDefaultNdjsonLineBytes`
= 1 MiB（超限报 `parse error` 并返回 1）；缓冲区只保留单行，**内存与文件大小 /
行数无关**。深度上限固定 `kSaxMaxDepth` = 1024。

## 变异（红绿自检）

把期望输出里的 `records=3` 改成 `records=4`（其余不动），重新按上面命令运行并
与 README 期望行 `diff` → 输出仍为 `records=3 ...`，`diff` 报差异（红）；
改回 `records=3` 后再次 `diff` 无输出、`rc=0`（绿）。改输入同理：删掉第 2 行
会使 `records/keys/values` 同步变化，与期望不符。
