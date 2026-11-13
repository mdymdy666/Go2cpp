# minimal_json：单独使用 JSON 模块

一句话：只链接 `go2cpp_json`（及其依赖 `go2cpp_error`）完成「解析 → 序列化」，证明 JSON 不拖 network / fiber / scheduler。

## 编译与运行

```bash
cmake -S examples/minimal/json -B /tmp/minimal-json -G Ninja \
  -DGO2CPP_SOURCE_DIR="$(pwd)"
cmake --build /tmp/minimal-json --target minimal_json
/tmp/minimal-json/minimal_json
```

## 预期输出

```text
ok: parsed 87 bytes -> wrote 81 bytes
out={"name":"Go2Cpp","version":1,"ok":true,"tags":["json","minimal"],"note":"你好"}
```

## 依赖

- CMake ≥ 3.16、C++17 编译器（实测 CMake 3.28.3 + g++ 13.3.0）
- 仓库根：`GO2CPP_SOURCE_DIR` 指向它（示例 `add_subdirectory` 复用 `go2cpp_json` target）
- 零无关依赖（实测 0）：`ldd /tmp/minimal-json/minimal_json | grep -c 'libgo2cpp_network\|libgo2cpp_fiber\|libgo2cpp_scheduler'`
