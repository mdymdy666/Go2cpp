# compress 最小示例

验证 `go2cpp::compress::Flate` 的写端与读端：`Writer`（`Write` + `Close`）压缩一段
重复文本，`Reader` 抽干到 EOF 后与原文逐字节比对，并断言压缩后更小（level=6）。

## 命令（仓库根目录）

```bash
mkdir -p .build-example-compress && g++ -std=c++17 -O2 -Iinclude \
  examples/compress/flate_demo.cpp src/compress/compress.cpp \
  src/compress/deflater.cpp src/compress/inflater.cpp \
  src/compress/errors.cpp src/error/legacy.cpp src/hash/crc32.cpp src/hash/hash.cpp -pthread \
  -o .build-example-compress/flate_demo
./.build-example-compress/flate_demo
```

## 期望输出

```
input=3730 compressed=320 ratio=0.086 decompressed=3730
OK
```

`compressed` 与 `ratio` 随实现不变（确定性输入），关键是 `decompressed == input`、
`compressed < input` 且退出码 0；任一不符会打印 `MISMATCH` 并返回 1。
