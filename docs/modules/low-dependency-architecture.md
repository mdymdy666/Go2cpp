# 低依赖架构（给后续开发者）

> **核心目标**：让新模块**只依赖必要的下层**，让使用者**只链接需要的模块**。
> **现状**：`json` / `platform` / `error` / `math` / `rand` / **`net_addr`** **已经裁剪干净**——**可以单独用**。
> **这份文档是「架构契约」**：新增模块必须遵守分层规则；使用者按「已裁剪模块」的用法接入。

---

## 一、分层（L0 → L4，**只能依赖同层或下层**）

```
L0  零依赖（仅标准库）
    go2cpp_platform    WakeEvent / LastError / SteadyClock / AtomicRename / SetReuseAddr
    go2cpp_error       Error / ErrorPtr / Wrap / Join
    go2cpp_math        数学函数
    go2cpp_rand        随机数
    go2cpp_control_flow  Go 风格控制流
    go2cpp_net_addr    Address 家族 / ByteArray / 字节序（只依赖 libc）

L1  只依赖 L0
    go2cpp_json        Parser / Document / Writer / JsonBuilder / Pointer
                       → 只依赖 go2cpp_error
    go2cpp_log         日志（→ 只依赖 L0，待核实）
    go2cpp_config      配置（→ 只依赖 L0）
    go2cpp_sync        Mutex / WaitGroup（→ L0）
    go2cpp_context     Context（→ L0）

L2  依赖 L1
    go2cpp_io          IOManager / IOBackend（→ L0/L1）
    go2cpp_channel     ContextChannel（→ L1）
    go2cpp_scheduler   Scheduler（→ L1）
    go2cpp_fiber       Fiber（→ L1，**平台相关**）

L3  依赖 L2
    go2cpp_network     Socket / HTTP（→ L2）；**地址层已下沉到 L0 的 `go2cpp_net_addr`**。
                       只保留 DNS 解析 `Address::Lookup*()`（`address_resolve.cpp`），
                       因为它必须在受管 Fiber 里声明 BlockingRegion（H-04）
    go2cpp_os          Process / Env / Dir（→ L1/io）

L4  组合层
    go2cpp_runtime     INTERFACE 聚合（**可选**，不强制）
```

**规则**：
1. **新增模块只能依赖「同层或更低层」**——**禁止反向依赖**（如 `json` 不能依赖 `network`）；
2. **能在 L0/L1 解决的不许上抬**（如「字符串处理」不该依赖 scheduler）；
3. **CMake 加 `if(TARGET ...)` 守卫**——**不能假设 target 一定存在**（`BENTO=OFF` 的教训）。

---

## 二、已裁剪模块（**可以直接用**）

| 模块 | 依赖 | 用法 |
|---|---|---|
| **`go2cpp_platform`** | **无** | `target_link_libraries(app PRIVATE go2cpp_platform)` |
| **`go2cpp_error`** | **无** | 同上 |
| **`go2cpp_net_addr`** | **无（仅 libc）** | `target_link_libraries(app PRIVATE go2cpp_net_addr)` |
| **`go2cpp_json`** | **仅 `go2cpp_error`** | `target_link_libraries(app PRIVATE go2cpp_json)` |

### 最小示例（`json`）

```cpp
// main.cpp —— 只链接 go2cpp_json，不拖 network/fiber/scheduler
#include "go2cpp/json/parser.hpp"
#include "go2cpp/json/writer.hpp"

int main() {
    auto doc = go2cpp::json::Parse(R"({"a": 1, "b": "x"})");
    if (!doc) return 1;
    return go2cpp::json::Write(*doc).empty() ? 2 : 0;
}
```

```cmake
# CMakeLists.txt
cmake_minimum_required(VERSION 3.16)
project(minimal_json CXX)
add_subdirectory(<path-to-go2cpp> go2cpp)
add_executable(minimal_json main.cpp)
target_link_libraries(minimal_json PRIVATE go2cpp_json)  # 只这一个！
```

**验证**：`cmake --build` 通过，且 **`ldd`/`nm` 里没有 `libgo2cpp_network.so` / `libgo2cpp_fiber.so`**。

### 最小示例（`net_addr`，地址层）

`examples/minimal/net_addr/`（`main.cpp` 只做地址解析/格式化、子网运算、字节序往返）：

```cpp
#include "go2cpp/network/address.hpp"
#include "go2cpp/network/byte_array.hpp"
#include "go2cpp/network/endian.hpp"

int main() {
    auto v4 = go2cpp::net::IPv4Address::Create("192.168.1.10", 8080);
    if (!v4) return 1;
    const auto net = v4->network_address(24);            // 192.168.1.0:8080
    std::uint8_t raw[2]{};
    go2cpp::net::WriteBE16(raw, 0x1234);                 // 大端写
    return net && go2cpp::net::ReadBE16(raw) == 0x1234 ? 0 : 2;
}
```

```cmake
add_subdirectory(<path-to-go2cpp> go2cpp)
add_executable(minimal_net_addr main.cpp)
target_link_libraries(minimal_net_addr PRIVATE go2cpp_net_addr)  # 只这一个！
```

**验证（两条都必须为 0）**：

```bash
cmake -S examples/minimal/net_addr -B /tmp/mna -DGO2CPP_SOURCE_DIR=$PWD
cmake --build /tmp/mna -j4 && /tmp/mna/minimal_net_addr

ldd /tmp/mna/minimal_net_addr | grep -c 'libgo2cpp_network\|libgo2cpp_fiber\|libgo2cpp_scheduler\|libgo2cpp_log'  # 0
nm -C /tmp/mna/go2cpp/libgo2cpp_net_addr.so | grep -c 'Scheduler\|BlockingRegion\|LogLine'                        # 0
```

**边界（重要）**：`Address::Lookup()/LookupAny()/LookupAnyIPAddress()` **不在** `go2cpp_net_addr` 里。
`getaddrinfo()` 是不可中断的同步调用，必须按 H-04 包一层 `Scheduler::BlockingRegion`（否则 DNS 慢时整块 P 停摆 5–20s），
失败还要打 WARN——所以这三个函数实现在 `src/network/address_resolve.cpp`，随 `go2cpp_network` 编译。
**想把 `Lookup*` 塞回 `address.cpp` 之前，先读 `src/network/address_resolve.cpp` 顶部的 H-04 注释**：
一旦塞回去，`go2cpp_net_addr` 就会重新拖入 `scheduler` + `log`，本页的验证命令会立刻变成非 0。

---

## 三、给新模块作者的四条规则

| # | 规则 | 理由 |
|---|---|---|
| **R1** | **先问「我能只依赖 L0/L1 吗？」** | 依赖 L3 的模块**无法被轻量场景使用** |
| **R2** | **public header 里不暴露下层实现类型** | 否则「只需 header」的人被迫链接实现库（PIMPL/前向声明） |
| **R3** | **`target_link_libraries` 用 `PRIVATE` 除非类型出现在 public API** | `PUBLIC` 会传染依赖 |
| **R4** | **新模块必须带 `examples/minimal/<module>/`** | **可裁剪性是验收项**，不是「有空再说」 |

---

## 四、待改善（按优先级）

> **已完成**：`go2cpp_network` 拆出 `go2cpp_net_addr`（2026-11-08；做法：把 DNS 解析
> 搬到 `address_resolve.cpp` 留在 network，纯地址函数进新 target；验证见 §二 的 net_addr 小节）。

| # | 事项 | 收益 |
|---|---|---|
| **P0** | **`go2cpp_os_monitor` 去掉 `scheduler`/`channel`**（待验证） | 采集器**可用于简单进程** |
| **P1** | **每个已裁剪模块的 `examples/minimal/`** | **可验证、可复制** |
| **P2** | **`GO2CPP_MODULE_<NAME>` 选项** | 只建需要的模块（CI 时间 ↓） |

---

## 五、如何验证「真的可裁剪」

**三步**（每个模块都要过）：

1. **写最小示例**（`examples/minimal/<module>/`，**只链接该模块**）；
2. **构建 + 运行**（`cmake --build` + `./minimal_<module>`）；
3. **检查链接产物**：
   ```bash
   ldd minimal_<module> | grep -c 'libgo2cpp_network\|libgo2cpp_fiber\|libgo2cpp_scheduler'  # 必须是 0
   ```
   **依赖 `log` 的模块**（如 `net_addr`）把 `libgo2cpp_log` 也加进 grep——「零依赖」就要**真的零**：
   ```bash
   ldd minimal_net_addr | grep -c 'libgo2cpp_network\|libgo2cpp_fiber\|libgo2cpp_scheduler\|libgo2cpp_log'  # 必须是 0
   ```

**任一不满足 → 该模块「未裁剪」**，不能写进本文档的「已裁剪模块」表。

---

## 六、与跨平台的关系

> **`platform/` 是这套架构的基石**——它把 `WakeEvent`/`LastError`/`SteadyClock`/`AtomicRename`/`SetReuseAddr` 的**平台差异**全部收口，
> **上层模块不用再写 `#if defined(_WIN32)`**。
>
> **所以「可裁剪」和「跨平台」是一体的**：**低依赖 = 少平台分支 = 好裁剪**。
