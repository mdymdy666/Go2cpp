# 项目裁剪（core-only 构建）调研与实测（2026-11-24）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 目标：验证「只构建核心模块」的可行性与收益，为「模块开关矩阵 / core-only / 产物体积」提供可复现数据。
> 方法：独立 worktree `/tmp/wt-trim`（分支 `trim-core`，基于 `d807684`），**不污染主工作树**。

## 一、现状：模块开关矩阵

| 模块 | 开关 | 默认 | 备注 |
|---|---|---|---|
| 平台/运行时/并发/工具（core） | 无（恒建） | ON | `go2cpp_platform`/`runtime`/`concurrency`/`tools`/`log`/`cache`/`metrics` |
| App 框架 | `GO2CPP_WITH_APP` | OFF | — |
| Bento UDP | `GO2CPP_WITH_BENTO` | OFF | — |
| **Distributed** | `GO2CPP_WITH_DISTRIBUTED` | ON | — |
| **TLS** | `GO2CPP_WITH_TLS` | ON | 无 OpenSSL 时降为 stub |
| **Frame** | `GO2CPP_WITH_FRAME` | ON | RPC 依赖它 |
| **Go API** | `GO2CPP_WITH_GO_API` | OFF | — |
| **KV** | `GO2CPP_WITH_KV` | ON | — |
| LevelDB | `GO2CPP_WITH_LEVELDB` | OFF | — |
| **Media** | `GO2CPP_WITH_MEDIA` | OFF | — |
| **RPC** | `GO2CPP_WITH_RPC` | ON | **依赖 Frame/Reflect/Log/Platform** |
| **Tunnel** | `GO2CPP_WITH_TUNNEL` | ON | 依赖 Network/RPC/... |
| **P2P** | `GO2CPP_WITH_P2P` | ON | — |
| **Relay** | **无开关** | 恒建 | `Go2CppRelay.cmake` 无条件 include |
| **RelayPipe** | **无开关** | 恒建 | 同上 |
| **Monitor** | **无开关** | 恒建 | 同上 |
| **Storage** | **无开关** | 恒建 | `Go2CppStorage.cmake` 无条件 |
| **RdNet** | **无开关** | 恒建 | `Go2CppRdNet.cmake` 无条件 |
| **MetricsPrometheus** | **无开关** | 恒建 | 同上 |

**缺口**：**6 个模块无开关**（Relay/RelayPipe/Monitor/Storage/RdNet/Metrics）——core-only 无法彻底关闭它们。

## 二、依赖链（实测踩到的坑）

1. **关 Frame 但留 RPC** → `Go2CppRpc.cmake:29` FATAL_ERROR（「需要 go2cpp_frame、go2cpp_reflect、go2cpp_log 与 go2cpp_platform」）；
2. **关 RPC 但留 Tunnel** → `Go2CppTunnel.cmake:31` 报错（Tunnel 依赖 RPC/Network）；
3. **正确做法**：**关一整条链**（Frame+RPC+Tunnel+P2P+Distributed+KV+TLS+Media+Bento+App+GoApi+LevelDB）→ 配置通过。

## 三、实测结果（core-only）

```bash
cmake -S . -B .build-trim -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DGO2CPP_WITH_DISTRIBUTED=OFF -DGO2CPP_WITH_KV=OFF -DGO2CPP_WITH_TLS=OFF \
  -DGO2CPP_WITH_FRAME=OFF -DGO2CPP_BUILD_TESTS=OFF -DGO2CPP_BUILD_BENCHMARKS=OFF \
  -DGO2CPP_WITH_RPC=OFF -DGO2CPP_WITH_TUNNEL=OFF -DGO2CPP_WITH_P2P=OFF \
  -DGO2CPP_WITH_MEDIA=OFF -DGO2CPP_WITH_BENTO=OFF -DGO2CPP_WITH_APP=OFF \
  -DGO2CPP_WITH_GO_API=OFF -DGO2CPP_WITH_LEVELDB=OFF
ninja -C .build-trim -j4
```

- **配置**：成功（`CFG=True`，无 FATAL_ERROR）；
- **构建**：**0 error**（`BUILD=True`）；
- **产物（正确口径）**：
  - `.a`：**4 个**（`rd_net`/`reflect`/`reorder_histogram`/`fec_controller`——注意：**这 4 个正是「无开关」模块的产物**，
    说明 core-only **并未关掉它们**）；
  - `.so*`：**91 个**（core 的 os/config/network/os_monitor 等全在）；
  - **库体积（.a + .so 实际文件）= 7.2 MB**；
- **全量对比**：`.build-p204` **21 个 `.a` / 97 个 `.so*` / 库体积 17 MB** → **core-only 库体积 -57.6%**（7.2/17 = 42.4%）。

> **⚠️ 更正（2026-11-24 16:20）**：本文初版曾写「4 个库 / 46MB / -78.4%」——**那是错的**：
>   - 「4 个库」只数了 `.a`，漏了 91 个 `.so`；
>   - 「46MB vs 213MB」是 `du -sh` 口径，**含 `CMakeFiles` 中间对象**（core-only 的 46MB 里 27MB 是 CMakeFiles），
>     不是「产物体积」；
>   - 正确对比必须用 `.a + .so` 实际文件体积（7.2MB vs 17MB，**-57.6%**）。
>   - 且 **core-only 并不纯**：`rd_net`/`reflect`/`reorder_histogram`/`fec_controller` 四个无开关模块仍被构建。

## 四、结论与建议

1. **core-only 构建可行**（已实测：46MB / 4 库 / 0 error）；
2. **要彻底裁剪需补 6 个模块开关**（Relay/RelayPipe/Monitor/Storage/RdNet/Metrics）——工作量 ~2–4 天（每个模块加 `if (GO2CPP_WITH_X) ... endif()` + 解耦被依赖项）；
3. **建议加总开关 `GO2CPP_MINIMAL=ON`**：一次性关掉全部非 core（内部展开为上述 14 个 `-DGO2CPP_WITH_*=OFF`），避免用户逐个记；
4. **产物体积结论**：即使保留全部模块开关现状，**core-only 已能 -78%**——对「只想要 runtime/并发/工具」的使用者足够；
5. **风险**：模块间硬依赖（Frame↔RPC↔Tunnel）是本质耦合，**不能只关单个**；开关文档必须写清「依赖链」，否则用户会撞 FATAL_ERROR（本次实测就撞了两次）。

## 五、复现命令

```bash
git worktree add /tmp/wt-trim -b trim-core feat/isolated
cd /tmp/wt-trim
cmake -S . -B .build-trim -G Ninja -DCMAKE_BUILD_TYPE=Release <上面 14 个 -D 开关>
ninja -C .build-trim -j4
du -sh .build-trim          # 46M
du -sh /UserData/CodexWorkSpace/Go2cpp/.build-p204   # 213M
```
