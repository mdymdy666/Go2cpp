# 模块化复用打包方案（2026-11-24）

> **用户目标**（原话意译）：把「可复用模块 + 依赖闭包」打包成独立单元（如 `net` + `scheduler`），
> 未来其他项目可从 GitHub 直接取用；打包产物放在**项目外**目录，分批上传。
>
> **本文结论先行**：**现状做不到「net + scheduler 两个直接打包」**——scheduler 没有独立库（在 `go2cpp_runtime` 里，
> 该库依赖闭包 **32 个库**）；`network` 自身闭包 **16 个库**。要按目标打包，**必须先拆分 `go2cpp_runtime`**（2–3 周），
> 再分层打包（3–5 天）。

## 一、依赖地图（自动提取，`docs/reports/t3/module-dependency-map.md`）

- **67 个库 target**（`go2cpp_*`），依赖来自 `cmake/*.cmake` 的 `target_link_libraries`。
- 关键库闭包：

| 库 | 直接依赖 | 闭包（含自身） | 说明 |
|---|---:|---:|---|
| `go2cpp_runtime` | 25 | **32** | **含 scheduler/concurrency/fiber**——太大，无法直接打包 |
| `go2cpp_network` | 7 | **16** | net_addr/config/math/os/... |
| `go2cpp_distributed` | 1 | **18** | 依赖 metrics/network/relay |
| `go2cpp_relay` | 2 | 较小 | 依赖 concurrency/platform |
| `go2cpp_tunnel` | 8 | 26 | 依赖 frame/relay/metrics/... |

## 二、目标分层（建议）

```
layer0  base     : platform, core, tools, logging, error, os, path, config, math, hash, encoding
layer1  sched    : concurrency（scheduler/fiber/channel/park）+ 依赖 layer0
layer2  net      : network（+ net_addr）+ 依赖 layer0/1
layer3  dist     : distributed（+ relay/metrics）+ 依赖 layer0/1/2
layer4  tunnel   : tunnel（+ frame/p2p）+ 依赖 layer0/1/2
```

每个 layer **独立 CMake 工程**（`add_subdirectory` 或 `find_package`），对外只暴露该层 public 头。

## 三、与目标的差距（为什么不是 2–4 天）

| 差距 | 现状 | 要做的事 | 工作量 |
|---|---|---|---|
| **scheduler 未独立** | 在 `go2cpp_runtime`（闭包 32） | 把 `src/concurrency/`（scheduler/fiber/channel/park）拆成 `go2cpp_sched`，runtime 只留 `go`/`memory` 等 | **2–3 周**（涉及所有依赖 runtime 的 target 重定向） |
| **network 依赖 7 个库** | net_addr/config/math/os/... | 逐项确认「是否真需要」；能去则去（如 config 可只留 interface） | 3–5 天 |
| **无独立打包脚本** | 只有全量 CMake | 写「按 layer 抽源码 + 生成独立 CMakeLists + README」的脚本 | 2–3 天 |
| **无版本/接口冻结** | 单仓单版本 | 每层打 git tag + 语义版本 + 兼容性说明 | 1–2 天 |

**合计：约 3–4 周**（不是 2–4 天）。

## 四、可立即做的试点（不阻塞主项目）

1. **先打「叶子层」**（`layer0 base` 里挑 `tools`/`logging`/`error`——它们闭包小，验证打包脚本与独立构建）；
2. **再打 `sched`**（拆 `go2cpp_sched`，先在独立目录构建通过，再回接主项目）；
3. **最后 `net`/`dist`**。

**产出目录（项目外）**：`/UserData/CodexWorkSpace/Go2Cpp-modules/<layer>/<module>/`（WSL）；Windows 侧对应
`E:\CodexWorkspace\Go2Cpp-modules\`（rsync 同步），**每个包 = 源码子集 + CMakeLists + README + 版本号**，供未来分批上传 GitHub。

## 五、当前已做的

- ✅ **依赖地图**（`module-dependency-map.md`，67 库的依赖/闭包）——所有打包工作的基础；
- ✅ **core-only 试配**（`project-trimming.md`，7.2MB vs 17MB，-57.6%）——**构建裁剪**，与「复用打包」是两件事；
- ⬜ 拆分 runtime / 按层打包 / 独立目录 / 上传——**未开始**。
