# 可裁剪性审计（第二版：`net_addr` 已拆分并实测）

> 目标：**每个模块能单独使用，不引入无关模块**。
> 方法：读 `cmake/Go2CppModules.cmake` 的 `target_link_libraries`（**真实链接**，不是文档声称）
> + 对已拆分的模块跑 `examples/minimal/<module>` 的 `ldd`/`nm` 验收。
> 状态：**`go2cpp_net_addr` 已从 `go2cpp_network` 拆出并实测通过（2026-11-08）**；
> 其余条目仍是只读审计结论。

---

## 一、已确认「干净可裁剪」的模块

| 模块 | 依赖 | 评价 |
|---|---|---|
| **`go2cpp_json`** | `go2cpp_error` | ✅ **干净**——只依赖错误基础设施，**可单独用** |
| **`go2cpp_platform`** | 无（仅标准库） | ✅ **零依赖**——`WakeEvent`/`LastError`/`SteadyClock`/`AtomicRename`/`SetReuseAddr` |
| **`go2cpp_error`** | 无（仅标准库） | ✅ **零依赖** |
| **`go2cpp_math`** | 无 | ✅ 零依赖 |
| **`go2cpp_rand`** | 无 | ✅ 零依赖 |
| **`go2cpp_net_addr`** | 无（仅 libc） | ✅ **零依赖**——`Address` 家族 / `ByteArray` / 字节序；**DNS 不在其中**（见 §二 network 行） |

**结论**：**`json` / `net_addr` 都已经可以单独用**（`target_link_libraries(xxx PRIVATE go2cpp_json|go2cpp_net_addr)` 即可，**不拖任何重组件**）。

**`net_addr` 的实测证据**（`examples/minimal/net_addr/`，只链接 `go2cpp_net_addr`）：

```bash
ldd /tmp/mna/minimal_net_addr | grep -c 'libgo2cpp_network\|libgo2cpp_fiber\|libgo2cpp_scheduler\|libgo2cpp_log'  # 0
nm -C /tmp/mna/go2cpp/libgo2cpp_net_addr.so | grep -c 'Scheduler\|BlockingRegion\|LogLine'                        # 0
```

`ldd` 全文只剩 `libgo2cpp_net_addr.so` + `libstdc++/libgcc_s/libc/libm`。

---

## 二、重依赖模块（需要评估能否拆）

| 模块 | 依赖 | 是否合理 |
|---|---|---|
| **`go2cpp_network`** | `io` + `context` + `scheduler` + `sync` + **`net_addr`** | ⚠️ **半合理，但地址层已拆走**：非阻塞 IO 确实需要事件循环（`io`/`scheduler`）；纯地址解析/`ByteArray` 现在是独立 target。**残留**：`src/network/address_resolve.cpp`（DNS 的 `getaddrinfo`）依赖 `scheduler`+`log`——它包 `BlockingRegion` 是 H-04 的必要行为，**不是可裁剪对象** |
| **`go2cpp_os`** | `config` + `io`（PRIVATE） | ⚠️ `config` 是 PUBLIC（`os` 的 API 暴露了 config 类型？**待验证**） |
| **`go2cpp_os_monitor`** | `network` + `scheduler` + `channel` | 🚩 **可疑**：采集器（CPU/内存/磁盘）**为什么要 scheduler**？ |

---

## 三、可裁剪性问题清单

| # | 问题 | 影响 |
|---|---|---|
| ~~**A1**~~ | ~~**`go2cpp_network` 把 `address`/`byte_array` 和 `socket`/`http` 捆在一个 target**~~ | ✅ **已修复（2026-11-08）**：拆出 `go2cpp_net_addr`；只想用 `Address`/`ByteArray` 的人不再拖 `scheduler`/`fiber`/`log` |
| **A2** | **`go2cpp_os_monitor` 依赖 `scheduler`** | 采集器是「定时读 `/proc`」，**不需要协程调度** |
| **A3** | **`go2cpp_runtime` 是 INTERFACE 聚合**（把所有模块捆一起） | 用 `go2cpp_runtime` 的人**无法只取一部分**——**但可以绕开它，直接链接单模块** |
| **A4** | **`GO2CPP_MODULE_TARGETS` 是整体列表** | 无法 `-DGO2CPP_MODULE_JSON=ON` 只建一个模块 |
| **A5** | **`go2cpp_json` 的 `parse/scan/escape` 是否 header-only** | 如果 `ParseJson` 需要 `.cpp`，那「只用头文件」不可能——**已验证：需要 `src/json/*.cpp`** |

---

## 四、建议的拆分（按优先级）

| 优先级 | 动作 | 收益 |
|---|---|---|
| ~~**P0**~~ | ~~**给 `go2cpp_network` 拆出 `go2cpp_net_addr`**~~ | ✅ **已完成**（`address.cpp` + `byte_array.cpp` → `go2cpp_net_addr`；DNS 留在 `address_resolve.cpp`）——验证命令见 §一 |
| **P0** | **`go2cpp_os_monitor` 去掉 `scheduler`/`channel`**（如果验证确实不需要） | 采集器**可独立用于简单进程** |
| **P1** | **`go2cpp_json` 增加 `examples/minimal/json/`** | **证明可单独用**（当前**已具备条件**） |
| **P1** | **`go2cpp_platform` 增加 `examples/minimal/platform/`** | **证明零依赖** |
| **P2** | **`GO2CPP_MODULE_<NAME>` 选项** | 只建需要的模块（**CI 时间 ↓**） |
| **P2** | **`go2cpp_runtime` 改为可选** | 不强制聚合 |

---

## 五、验收

| # | 标准 | 现状 |
|---|---|---|
| V1 | `json` 能单独链接 | ✅ **已具备**（只依赖 `error`） |
| V2 | `platform` 能单独链接 | ✅ **已具备**（零依赖） |
| V3 | `network` 拆出 `net_addr` | ✅ **已完成**（2026-11-08）：`ldd` 零命中 `network\|fiber\|scheduler\|log`；`ctest -R network` 全过 |
| V4 | `os_monitor` 去 scheduler | ❌ **待做** |
| V5 | 每个模块的最小示例 | ⚠️ **部分**：`json` / `platform` / `net_addr` 已有；其余模块待补 |

---

## 六、下一步

1. **验证 `os_monitor` 是否真不需要 `scheduler`**（看代码里调用了什么）——下一个 P0；
2. **给剩下的已裁剪模块补 `examples/minimal/`**（`error` / `math` / `rand` 最省事）；
3. **不要**把 `Address::Lookup*()` 挪进 `address.cpp`：DNS 必须声明 `BlockingRegion`（H-04），
   挪回去会让 `go2cpp_net_addr` 重新拖入 `scheduler`+`log`，§一 的两条验收命令立刻变成非 0；
4. **`GO2CPP_MODULE_<NAME>` 选项**（P2）——只建需要的模块，缩短 CI。
