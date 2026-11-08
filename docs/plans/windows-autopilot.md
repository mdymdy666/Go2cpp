# Windows 跨平台 + 公网自动驾驶计划

> 定时任务：每 30 分钟一轮（`schedule-81c3c114`）。真树 `/UserData/CodexWorkSpace/Go2cpp`。
> 本文是每轮的**唯一入口**：先读「当前轮次 / 下一步队列 / 无法实现清单」，再动手。
> 用户目标（2026-11-08）：**全模块跨平台 Windows，至少两轮三件套；跨平台高性能、多功能、自适应配置的公网设施**。

## 0. 决定性事实（2026-11-08 18:20 实测）

| 项 | 结论 | 证据 |
|---|---|---|
| **Windows 交叉编译** | ✅ **可行** | 无 root 装 MinGW-w64 13-posix（`apt-get download` + `dpkg -x`），`--sysroot ~/mingw-root` 编出 `pei-x86-64`，`<windows.h>/<thread>/<filesystem>` 全过 |
| **Windows 运行验证** | ❌ **不可行** | 无 wine（需 ~500 MB + X/运行库）、无 Windows 机器、MSVC 目录是空壳 |
| clang 直用 | ❌ | `clang++ --target=x86_64-w64-windows-gnu` 报 `stdio.h not found`（无 Windows sysroot） |
| `tc netem` 公网注入 | ❌ | `id -u=1000`、`CapEff=0`、`sudo` 要密码 → 改用 `include/go2cpp/net/simulated_network.hpp`（用户态，107,187 checks） |

## 1. 复现命令

```bash
# 1) 装交叉工具链（一次性，不需要 root，约 300 MB）
python3 scripts/windows/install_mingw_cross.py

# 2) 单文件语法检查（最快的全模块扫描方式）
~/mingw-root/usr/bin/x86_64-w64-mingw32-g++-posix --sysroot=$HOME/mingw-root \
  -std=c++17 -Wall -Wextra -Wpedantic -Iinclude -fsyntax-only src/xxx.cpp

# 3) 完整交叉构建（小 profile，先跑通工具链再扩）
cmake -S . -B .build-win \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/mingw-w64.cmake \
  -DCMAKE_BUILD_TYPE=Release \
  -DGO2CPP_WITH_BENTO=OFF -DGO2CPP_WITH_MCP=OFF -DGO2CPP_WITH_APP=OFF
cmake --build .build-win -j8
```

## 2. 轮次队列（每轮只做一项，做完更新本文件）

| 轮 | 任务 | 验收（可复跑） | 状态 |
|---|---|---|---|
| **R1** | 工具链 + CMake toolchain + 本计划 | 探针编译出 `pei-x86-64` | ✅ 2026-11-08 18:22 |
| **R2** | 全模块 `-fsyntax-only` 扫描（244 个 cpp） | 报告 `docs/reports/windows-syntax-scan.md`：**153 通过 / 91 失败** | ✅ 2026-11-08 18:35 |
| **R3** | **`platform/net_types.hpp` 统一 socket 头与类型**（架构级，覆盖 65/91 根因） | 替换后 A 类错误清零；`network`/`p2p` 模块 `-fsyntax-only` 通过 | ⏳ **下一轮** |
| **R4** | B 类符号：`platform/posix_compat`（`O_CLOEXEC`/`pread`/`S_ISLNK`/`SIGPIPE`/`uid_t`） | B 类清零 | ⏳ |
| **R5** | D 类真 bug：`context_backend_win32.cpp` 缺 `<new>`、`filepath.cpp` `detail`、`SplicePipe` | 5 处全修 | ⏳ |
| **R6** | C 类：第三方库 `#if` 排除 + 文档记「需 Windows 版」 | 相关文件不再因缺库失败 | ⏳ |
| **R7–R8** | 按模块收尾（os/bento/storage/tunnel/media），每轮 1–2 模块 | 各模块 0 error | ⏳ |
| **R9** | CMake 全量交叉构建（先小 profile 再扩到 bento/mcp） | `.build-win` 生成 exe/dll，0 error | ⏳ |
| **R10–R14** | **第一轮三件套**（代码/单测/文档）：每模块补 Windows 分支测试 + 文档 | 每模块三件齐；文档写清「哪些分支只在 Windows 编译」 | ⏳ |
| **R15–R18** | **第二轮三件套**（复查后的版本：边界 + 静态检查 + 文档对齐） | 二次报告 | ⏳ |
| **并行 A** | 公网 G2 重排直方图接线（`ReliableChannel` 判丢） | 模拟器矩阵：丢包 1/5/10% 重传率下降 | ⏳ |
| **并行 B** | 公网 G4 FEC 控制器接线（自适应冗余度） | 0%/10% 丢包冗余度自动匹配 | ⏳ |
| **并行 C** | G1 反馈通道 C1（`kCapArrivalTime` + ACK 时间表编解码） | 单测：往返一致 + 旧格式兼容 | ⏳ |

## 3. 无法实现清单（如实记录，不粉饰）

| # | 做不到的项 | 根因（实测） | 替代方案 / 后续 |
|---|---|---|---|
| W1 | **Windows 运行期验证**（跑 ctest、跑程序） | 无 wine；`apt-get download wine64` 需 ~500 MB 且依赖 X11/字体，容器内跑 GUI/Win32 程序不可行；无 Windows 机器 | ① 交叉编译 + 静态检查（`objdump -p` 看导入表、`--sysroot` 全量编译）；② 用户提供 Windows 机器时跑 `ctest`；③ 在 `docs/reports/` 记录「未运行验证」的模块清单 |
| W2 | **MSVC 专有行为**（`/W4`、`__declspec`、`#pragma warning`） | VS2022 目录是空壳（无 `cl.exe`） | MinGW 覆盖 `#if defined(_WIN32)` 分支；MSVC-only 差异写进文档，待真机验证 |
| W3 | **`tc netem` 内核级公网注入** | `CapEff=0`、`sudo` 需密码 | 已用 `include/go2cpp/net/simulated_network.hpp` 替代（丢包/延迟/抖动/乱序/限速，同种子可复现） |
| W4 | **SIGSEGV 增长栈在 Windows** | `fiber.cpp` 的 growable 栈依赖 Linux `SIGSEGV` + `sigaltstack`；Windows 用 `CreateFiber` 固定栈 | 文档标注「Windows 强制固定栈」；若需增长栈需改用 `VirtualAlloc` 保留 + `PAGE_GUARD`（独立任务） |

## 4. 每轮固定动作

1. 读本文件 §2 找到第一个 `⏳`；
2. 只做这一项；编码类拆给子 agent（prompt 必须含「简化中文思考」约束、授权路径、独立 build 目录、不 commit）；
3. 主 agent 验收（复跑命令 + 抽查 diff）→ 指名文件提交；
4. 更新 §2 状态与「轮次记录」；
5. 汇报五段式，≤10 行。

## 5. 轮次记录

- **2026-11-08 18:15–18:25（R1）**：确认 Windows 交叉编译可行（MinGW 13-posix + `--sysroot`），
  落地 `scripts/windows/install_mingw_cross.py`、`cmake/toolchains/mingw-w64.cmake`、本计划；
  探针 `pei-x86-64` 317 KB。运行验证不可行 → W1。
