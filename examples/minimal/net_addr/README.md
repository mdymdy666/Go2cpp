# minimal_net_addr：单独使用地址层

一句话：只链接 `go2cpp_net_addr`，验证 IPv4/IPv6 解析与格式化、/24 子网运算、大端字节序往返，证明地址层不拖 network / fiber / scheduler / log。

## 编译与运行

```bash
cmake -S examples/minimal/net_addr -B /tmp/minimal-net-addr -G Ninja \
  -DGO2CPP_SOURCE_DIR="$(pwd)"
cmake --build /tmp/minimal-net-addr --target minimal_net_addr
/tmp/minimal-net-addr/minimal_net_addr
```

## 预期输出

```text
v4=192.168.1.10:8080 v6=[2001:db8::1%3]:443
net=192.168.1.0:8080 bcast=192.168.1.255:8080
```

## 依赖

- CMake ≥ 3.16、C++17 编译器（实测 CMake 3.28.3 + g++ 13.3.0）
- 仓库根：`GO2CPP_SOURCE_DIR` 指向它（示例 `add_subdirectory` 复用 `go2cpp_net_addr` target）
- 零 go2cpp 依赖（实测两条都为 0）：`ldd /tmp/minimal-net-addr/minimal_net_addr | grep -c 'libgo2cpp_network\|libgo2cpp_fiber\|libgo2cpp_scheduler\|libgo2cpp_log'`；`nm -C /tmp/minimal-net-addr/minimal_net_addr | grep -c 'Scheduler\|BlockingRegion\|LogLine'`
- DNS 解析（`Address::Lookup*`）不在本示例：它需要 `BlockingRegion` 与日志，属 `go2cpp_network`
