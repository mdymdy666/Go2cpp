# encoding 最小示例

验证 `go2cpp::encoding` 的三条路径：

- `Hex::EncodeToString` 恒小写、`Hex::DecodeString` 接受大小写混合；
- `StdEncoding` 带 `=` 填充的 base64 往返；
- `RawURLEncoding` 无填充的 URL 安全 base64 往返。

## 命令（仓库根目录）

```bash
mkdir -p .build-example-encoding && g++ -std=c++17 -O2 -Iinclude \
  examples/encoding/hex_base64_demo.cpp src/encoding/hex.cpp \
  src/encoding/base64.cpp src/error/legacy.cpp -pthread \
  -o .build-example-encoding/hex_base64_demo
./.build-example-encoding/hex_base64_demo
```

`src/error/legacy.cpp` 是 `hex/base64` 错误值（`NewError`/`Error::UnwrapAll`）的实现，
只编这两个编码源文件时必须一起链接。

## 期望输出

```
hex = abcdef
hex round-trip ok
base64 = aGVsbG8=
base64 round-trip ok
rawurl = -_8
rawurl round-trip ok
OK
```

退出码 0。
