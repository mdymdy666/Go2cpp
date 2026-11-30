# 模块化复用打包方案（2026-11-24）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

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

## 六、试点结果（2026-11-24，go2cpp_error）

**第一个复用包已产出并通过独立构建**：

- **目录**：`/UserData/CodexWorkSpace/Go2Cpp-modules/base/error/`（项目外；Windows 侧对应 `E:\CodexWorkspace\Go2Cpp-modules\`）；
- **内容**：`include/go2cpp/error/`（核心头）+ `include/go2cpp/platform/`（随包携带的平台头）+ `src/legacy.cpp` +
  `CMakeLists.txt` + `README.md`；
- **独立构建**：`cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release` + `ninja` → **0 error**，产出
  `libgo2cpp_error.a`（**81 KB**）；
- **闭包 = 1**（无项目内依赖，符合依赖地图）。

### 打包流程（可复用，后续模块照此）

1. 从 `module-dependency-map.md` 取模块闭包（只带**必要**依赖，不带全量）；
2. 复制 `src/<mod>/` + `include/go2cpp/<mod>/` + 闭包内头（platform 等）；
3. 写独立 `CMakeLists.txt`（`add_library(go2cpp_<mod> STATIC ...)` + install 规则）；
4. 写 `README.md`（依赖/构建/用法/来源/版本）；
5. **独立目录构建验证**（0 error + 产物存在）；
6. 记录到本文件（包名/闭包/体积/构建结果）。

### 叶子层待打包清单（按闭包从小到大）

> **第二批（2026-11-24）**：6 个包全部产出并通过**独立目录构建**（每包独立 `build/`，
> `cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release` + `ninja -j4`，均 **0 error**）。
> 另做两项加强验证：① 包内全部公开头 `g++ -std=c++20 -Iinclude -fsyntax-only` 自包含编译通过；
> ② `-Wl,--whole-archive` 整库链接通过（无未定义符号）。

| 模块 | 闭包 | 状态 | 源码包体积（不含 build） | 静态库 | 构建结果 |
|---|---|---:|---|---|---|
| `error` | 1 | ✅ 已完成（试点） | 335 KB | `libgo2cpp_error.a` 79 KB | 0 error |
| `hash` | 1 | ✅ **已完成** | 162 KB | `libgo2cpp_hash.a` 101 KB | 0 error + link OK |
| `log`（目录 `logging`，target `go2cpp_log`） | 1 | ✅ **已完成** | 475 KB | `libgo2cpp_log.a` 306 KB | 0 error + link OK |
| `math`（含 `math/rand`） | 1 | ✅ **已完成** | 105 KB | `libgo2cpp_math.a` 40 KB | 0 error + link OK |
| `path` | 1 | ✅ **已完成** | 95 KB | `libgo2cpp_path.a` 132 KB | 0 error + link OK |
| `platform`（被依赖底座） | 1 | ✅ **已完成** | 303 KB | `libgo2cpp_platform.a` 270 KB | 0 error + link OK |
| `encoding`（含 error 闭包） | 2 | ✅ **已完成** | 142 KB | `libgo2cpp_encoding.a` 277 KB | 0 error + link OK |

**包位置**：`/UserData/CodexWorkSpace/Go2Cpp-modules/base/<module>/`；每包 = `include/` + `src/` +
`CMakeLists.txt` + `README.md` + 独立 `build/`（构建产物）。

**闭包头文件说明**（依赖地图的**库闭包**之外，实际编译还需少量 header-only 工具头，已随包携带）：

- `hash`：`go2cpp/config/env.hpp`、`go2cpp/network/endian.hpp`、`go2cpp/platform/compiler.hpp`；
- `log`：核心 `logging/log.hpp` 零依赖；可选扩展 `rotate.hpp`/`redact.hpp` 随包携带
  compress/hash/encoding 声明头（对应 `.cpp` 不在包内，使用压缩归档/HMAC 时需另链对应实现）；
- `platform`：`go2cpp/error/` 类型链头（`error.hpp`/`code.hpp`/`error_local.hpp`）+
  `config/env.hpp`（`atomic_file`/`socket_option` 用 `ErrorPtr` 返回失败）；README 已写明其
  「被依赖底座」定位（bento/config/io/network/p2p/rpc/tunnel 等直接或间接依赖）；
- `encoding`：`error/legacy.hpp` + 主仓 `src/error/legacy.cpp`（复制为 `src/error_legacy.cpp`
  一起编译，包自包含）；
- `math`：`platform/compiler.hpp`；`path`：无外部头（零项目内依赖）。

**下一步**：叶子层 7/7 已完成 → 再打 `sched`（拆 runtime，2–3 周）→ `net`/`dist`。
