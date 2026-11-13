# minimal_platform：单独使用平台层

一句话：只链接 `go2cpp_platform`，验证 `WakeEvent` / `SteadyClock` / `LastError` / `AtomicRename` 四个跨平台原语，证明平台层零依赖。

## 编译与运行

```bash
cmake -S examples/minimal/platform -B /tmp/minimal-platform -G Ninja \
  -DGO2CPP_SOURCE_DIR="$(pwd)"
cmake --build /tmp/minimal-platform --target minimal_platform
/tmp/minimal-platform/minimal_platform
```

## 预期输出

```text
WakeEvent: ok (handle=3)
SteadyClock: slept 1.023 ms
LastError: code=0 is_would_block=0 is_interrupted=0
AtomicRename: ok (err=0)
```

`handle` 与 `slept` 随平台/机器变化，判读只看 `WakeEvent: ok` 与 `AtomicRename: ok (err=0)`。

## 依赖

- CMake ≥ 3.16、C++17 编译器（实测 CMake 3.28.3 + g++ 13.3.0）
- 仓库根：`GO2CPP_SOURCE_DIR` 指向它（示例 `add_subdirectory` 复用 `go2cpp_platform` target）
- 零依赖（实测 `ldd /tmp/minimal-platform/minimal_platform | grep -c libgo2cpp_` 为 1，只含它自己的 `libgo2cpp_platform.so`）
