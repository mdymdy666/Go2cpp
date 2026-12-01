# error 最小示例

验证 `go2cpp` 遗留错误值层（`go2cpp/error/legacy.hpp`）的四条主路径：

- `NewError` 创建不可变错误值（`ErrorPtr = shared_ptr<const Error>`）；
- `Wrap` 在原因外叠两层描述，`Message()` 把同类型 `WrappedError` 链展平成
  `connect upstream: dial tcp 127.0.0.1:8080: connection refused`；
- `UnwrapAll` 只返回**直接**原因（单层，与 Go 的 `errors.Unwrap` 同粒度），
  示例逐层迭代到底并打印每一层，链深 3；
- `Is(chain, target)` 沿错误链按**对象身份**匹配：链底 `sentinel` 命中；文本相同
  但另一个 `NewError("connection refused")` **不命中**（不是文本比较）。

## 命令（仓库根目录）

```bash
mkdir -p .build-example-error && g++ -std=c++17 -O2 -Iinclude \
  examples/error/error_chain_demo.cpp src/error/legacy.cpp \
  -pthread -o .build-example-error/error_chain_demo
./.build-example-error/error_chain_demo
```

## 期望输出

```
unwrap[0] = connect upstream: dial tcp 127.0.0.1:8080: connection refused
unwrap[1] = dial tcp 127.0.0.1:8080: connection refused
unwrap[2] = connection refused
depth = 3
Is(chain, sentinel) = true
Is(chain, same-text new error) = false
OK
```

退出码 0；链深、展平文本或任一 `Is` 结果不符会打印 `MISMATCH` 并返回 1。

## 编译依赖（为什么必须显式链接）

`NewError`/`Wrap`/`Is`/`UnwrapAll`/`ErrorMessage` 都不是模板或 `inline`，实现在
`src/error/legacy.cpp`（`Error` 的默认 `UnwrapAll`、`WrappedError`/`JoinError` 的
析构与 `Message()` 展平也在其中），所以命令里必须带这个 `.cpp`。少了它，链接期会报：

```
undefined reference to `go2cpp::NewError(std::string)'
undefined reference to `go2cpp::Wrap(std::shared_ptr<go2cpp::Error const>, std::string)'
```

`-pthread` 沿用既有示例的命令形状；`legacy.cpp` 只有 `thread_local` 释放工作表、
不起线程，去掉也能链接。

## 变异（红绿自检）

把 `kExpectIsSentinel` 从 `true` 改成 `false`（其余不动），重新执行上面的 `g++`
与运行命令：会多打印 `MISMATCH: Is(chain, sentinel) 与期望不一致` 且退出码为 1；
改回 `true` 重新编译后恢复 `OK` / 退出码 0。
